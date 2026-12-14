// Match overlay, group w16: small match routines (record table selection, squad notification, HUD panel opacity,
// cached ball interception, offside cue gates, a two-slot refresh and a score-table delta). Names are inferred from
// what each routine reads, calls and returns; the role is stated in each comment where it is not certain.
// Arithmetic follows the R5900 operand order (ps2_math.h); mult/div set HI and LO as the original does.
#include "ps2_math.h"
#include "rewrite.h"

#include <cstdint>

namespace pes6::rewrite
{
    namespace
    {
        // MIPS register numbers used by the guest code.
        enum : int
        {
            at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7,
            s0 = 16, s1, s2, s3, s4, s5, s6, s7, t8, t9, gp = 28, spr, s8, ra = 31
        };

        // Guest register access with the 64-bit results the R5900 leaves behind.
        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
        };

        // A frame of the original: its size, where ra sits inside it, and how many s registers are saved as
        // quadwords just below ra (s0 at the bottom). enter() writes what the prologue writes; leave() is the epilogue.
        struct Frame
        {
            Guest &g;
            uint32_t size, raOffset;
            int saved;

            bool enter() const
            {
                const uint32_t sp = g.sp() - size;
                if ((sp & 15) || !Guest::isPlainRam(sp, size))
                    return false;
                SET_GPR_S32(g.ctx(), spr, int32_t(sp));
                g.write64(sp + raOffset, g.reg64(ra));
                for (int i = saved - 1; i >= 0; --i)
                    g.write128(sp + raOffset - 16 * (saved - i), g.reg128(s0 + i));
                return true;
            }

            // Restores ra and the saved s registers, pops the frame and returns to ra.
            Result leave() const
            {
                auto *c = g.ctx();
                const uint32_t sp = g.sp();
                SET_GPR_U64(c, ra, g.read<uint64_t>(sp + raOffset));
                for (int i = saved - 1; i >= 0; --i)
                    SET_GPR_VEC(c, s0 + i, g.read<__m128i>(sp + raOffset - 16 * (saved - i)));
                SET_GPR_S32(c, spr, int32_t(sp + size));
                g.ret();
                return Result::Done;
            }
        };

        // JAL at `site` (its delay slot has already run). False = the callee or the scheduler stopped; the
        // original then resumes at site + 8.
        bool callAt(Guest &g, uint32_t target, uint32_t site)
        {
            g.ctx()->branch_pc = site;
            g.ctx()->in_delay_slot = false;
            return g.call(target, site);
        }

        // A taken backward branch at `site` to `head`. True = the scheduler stopped here; the original resumes at head.
        bool loopBack(Guest &g, uint32_t head, uint32_t site)
        {
            g.ctx()->branch_pc = site;
            g.ctx()->in_delay_slot = false;
            return g.backEdge(head);
        }

        // mult: LO and HI are the sign-extended low and high words of the 64-bit product; rd (when not 0) gets LO.
        void multiply(R5900Context *c, int dest, int32_t lhs, int32_t rhs)
        {
            const int64_t product = int64_t(lhs) * int64_t(rhs);
            c->lo = uint64_t(int64_t(int32_t(product)));
            c->hi = uint64_t(int64_t(int32_t(product >> 32)));
            if (dest)
                SET_GPR_S32(c, dest, int32_t(product));
        }

        // div by a nonzero constant: LO = quotient, HI = remainder, both sign-extended.
        void divide(R5900Context *c, int32_t dividend, int32_t divisor)
        {
            c->lo = uint64_t(int64_t(dividend / divisor));
            c->hi = uint64_t(int64_t(dividend % divisor));
        }

        // 0x98EC40. Leaf. Two flag bytes at 0x591E67 and 0x591E68 pick the mode.
        // Equal flags: the record index is the byte at 0x591E19 (255 = none, read as 1, else modulo 23) and the
        // record is 0x58E5C3 + 576 * index. The result is 0x58EA30 when the record's first byte and the argument's
        // low byte are both zero or both nonzero, else 0x5902F0.
        // Different flags: the result is 0x58EA30 when the argument's low byte equals the byte at 0x591E67 + the byte
        // at 0x58EA42, else 0x5902F0.
        // Role inferred: selects one of two per-team record tables.
        Result Pes6Match_SelectRecordTableByFlags(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t arg = r.u32(a0) & 0xFF;
            const uint8_t flagA = g.read<uint8_t>(0x591E67);
            const uint8_t flagB = g.read<uint8_t>(0x591E68);

            if (flagA != flagB)
            {
                // andi v1 is the argument; the key byte picks the slot whose byte is compared with it
                r.u64(v1, arg);
                const uint32_t key = g.read<uint8_t>(0x58EA42);
                r.u64(a0, key);
                const uint32_t slot = 0x591E67u + key;
                r.s32(v0, slot);
                const uint8_t tag = g.read<uint8_t>(slot);
                r.u64(v0, tag);
                r.s32(v0, tag == arg ? 0x58EA30u : 0x5902F0u);
                g.ret();
                return Result::Done;
            }

            // Equal flags: index of the record from the byte at 0x591E19.
            const uint8_t sel = g.read<uint8_t>(0x591E19);
            r.s32(v1, 255);
            r.u64(a1, sel);
            if (sel == 255)
            {
                r.s32(a1, 1); // beql: the delay slot li a1,1 runs only when taken
            }
            else
            {
                r.s32(v0, 23);
                divide(c, int32_t(sel), 23); // div zero,a1,v0
                r.u64(a1, c->hi);            // mfhi a1
            }
            const uint32_t index = r.u32(a1);

            // record = 0x58E5C3 + 576 * index
            r.s32(v1, 576u * index);
            const uint32_t record = 0x58E5C3u + 576u * index;
            r.s32(v0, record);
            const uint8_t head = g.read<uint8_t>(record);
            r.u64(v0, head);
            r.u64(v0, arg);

            const bool headSet = head != 0, argSet = arg != 0;
            r.s32(v0, headSet == argSet ? 0x58EA30u : 0x5902F0u);
            g.ret();
            return Result::Done;
        }

        // 0x98A8B0. Takes the argument's low byte as a key (1..22 only, else returns at once), selects a record
        // index from 0xAFBA70 twice (255 = none, read as 1, else modulo 23), then walks the eleven records at stride 576
        // from 0x58E5B0 + 576 * index. Each live record (0xBDB8B0 != 0) whose byte at +0x1DD is 39 and whose word at
        // +0x1E8 equals the key gets the notification call 0x9143D0(record, 3, 1). Role inferred: a squad-wide notify.
        Result Pes6Team_NotifyMatchingSquadRecords(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 64, 48, 3};
            if (!frame.enter()) return Result::Declined;

            r.u64(s1, r(a0));                       // move s1,a0
            const uint32_t key = r.u32(s1) & 0xFF;  // andi s0,s1,0xff
            r.u64(s0, key);
            r.u64(at, key > 0);                     // slt at,zero,s0
            if (!r(at)) return frame.leave();
            r.u64(at, key < 23);                    // slti at,s0,23
            if (!r(at)) return frame.leave();

            // first selector query; 255 means "none" and the index is 1
            if (!callAt(g, 0xAFBA70, 0x98A8E4)) return Result::Resumed;
            const uint32_t first = r.u32(v0) & 0xFF;
            r.u64(v1, first);
            r.s32(v0, 255);
            if (first == 255)
            {
                r.s32(a0, 1); // beql delay slot, taken
            }
            else
            {
                r.u64(a0, r(s1)); // delay slot of the second query: move a0,s1
                if (!callAt(g, 0xAFBA70, 0x98A900)) return Result::Resumed;
                const uint32_t second = r.u32(v0) & 0xFF;
                r.u64(v1, second);
                r.s32(v0, 23);
                divide(c, int32_t(second), 23); // div zero,v1,v0
                r.u64(a0, c->hi);               // mfhi a0
            }

            // first record: 0x58E5B0 + 576 * index
            const uint32_t index = r.u32(a0);
            r.s32(v1, 576u * index);
            r.s32(v0, 0x58E5B0);
            r.u64(s1, 0);
            r.s32(s2, 0x58E5B0u + 576u * index);

            for (;;)
            {
                // is the record live? (0xBDB8B0 returns nonzero)
                r.u64(a0, r(s2));
                if (!callAt(g, 0xBDB8B0, 0x98A930)) return Result::Resumed;
                if (r(v0) != 0)
                {
                    r.u64(a0, g.read<uint8_t>(r.u32(s2) + 477)); // lbu a0,477(s2)
                    r.s32(v1, 39);
                    if (r(a0) == r(v1))
                    {
                        r.s32(v1, g.read<int32_t>(r.u32(s2) + 488)); // lw v1,488(s2)
                        if (r(v1) == r(s0))
                        {
                            // notify this squad record: (record, 3, 1)
                            r.u64(a0, r(s2));
                            r.s32(a1, 3);
                            r.s32(a2, 1); // delay slot of the call
                            if (!callAt(g, 0x9143D0, 0x98A964)) return Result::Resumed;
                        }
                    }
                }

                // next record
                r.s32(s1, r.u32(s1) + 1);
                r.u64(v1, r.s(s1) < 11);
                r.s32(s2, r.u32(s2) + 576); // delay slot: runs before the branch
                if (!r(v1)) break;
                if (loopBack(g, 0x98A930, 0x98A978)) return Result::Resumed;
            }
            return frame.leave();
        }

        // 0xC73390. Advances the opacity cache of the selected HUD panel. The panel is 0xCCBD30 + 80 * index (index in
        // the word at gp-19280). Calls 0x2D58A0(panel + 4) for the fade value; when the fade value's scaled result
        // (fade * word at panel+0x10 >> 7, with the sign bit added) differs from the cached word at panel+0xC, it calls
        // 0xC73650(0, result) and stores the result in the cache. Role inferred from the names in the overlay.
        Result Pes6Hud_UpdatePlayerPanelOpacity(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 32, 16, 1};
            if (!frame.enter()) return Result::Declined;

            const int32_t index = g.read<int32_t>(r.u32(gp) - 19280);
            r.s32(a0, uint32_t(index));
            const uint32_t panel = 0xCCBD30u + 80u * uint32_t(index);
            r.s32(v1, 80u * uint32_t(index));
            r.s32(v0, panel);
            r.s32(a0, panel + 4); // delay slot of the call
            if (!callAt(g, 0x2D58A0, 0xC733B8)) return Result::Resumed;

            // the panel's cached word and the scale factor word of the same index
            const int32_t index2 = g.read<int32_t>(r.u32(gp) - 19280);
            r.s32(a3, uint32_t(index2));
            const uint32_t off = 80u * uint32_t(index2);
            r.s32(a2, off);
            r.s32(a1, 0xCCBD40u + off);
            r.s32(v1, 0xCCBD3Cu + off);
            r.u64(a0, 0xFFFFFFFF80808081ull); // lui a0,0x8080 / ori: a0 = 0x80808081 (low word)
            const int32_t fadeWord = g.read<int32_t>(r.u32(a1));
            r.s32(a1, uint32_t(fadeWord));
            const int32_t cached = g.read<int32_t>(r.u32(v1));
            r.s32(v1, uint32_t(cached));

            // result = ((fade * v0) product high word + LO) >> 7 + rounding term for a negative LO
            multiply(c, a2, int32_t(r.u32(v0)), int32_t(r.u32(a1))); // mult a2,v0,a1
            multiply(c, 0, int32_t(r.u32(a0)), int32_t(r.u32(a2))); // mult a0,a2
            r.s32(a1, r.u32(a2) >> 31);                              // srl a1,a2,31
            r.u64(a0, c->hi);                                        // mfhi a0
            r.s32(a0, r.u32(a0) + r.u32(a2));                        // addu a0,a0,a2
            r.s32(a0, uint32_t(int32_t(r.u32(a0)) >> 7));            // sra a0,a0,7
            r.s32(s0, r.u32(a0) + r.u32(a1));                        // addu s0,a0,a1

            if (r(s0) == r(v1))
                return frame.leave(); // unchanged: nothing to store

            // changed: 0xC73650(0, result), then store the result in the cache word
            r.u64(a0, 0);
            r.u64(a1, r(s0));
            if (!callAt(g, 0xC73650, 0xC73424)) return Result::Resumed;

            const int32_t index3 = g.read<int32_t>(r.u32(gp) - 19280);
            r.s32(a1, uint32_t(index3));
            r.s32(v1, 0xCCBD3Cu);
            r.s32(a0, 80u * uint32_t(index3));
            r.s32(v1, 0xCCBD3Cu + r.u32(a0));
            g.write<uint32_t>(r.u32(v1), r.u32(s0)); // sw s0,0(v1)
            return frame.leave();
        }

        // 0xAAC070. Returns the cached interception prediction of a player when it is still usable. Calls 0xA14EC0(player)
        // for the validity test and, when the cached value at +0x114 is below 289 or the test fails, recomputes the
        // prediction: the cell at 0x592980 + 26880 * byte(+0x12) + 840 * byte(+0x11) + 140 gives a height class that
        // is combined into 0xAABA00(player, value, 1). Then it returns through the backward branch at 0xAAC13C.
        // Role inferred: a cached ball-interception lookup for one player.
        Result Pes6Ball_GetCachedPlayerIntercept(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 32, 16, 1};
            if (!frame.enter()) return Result::Declined;

            r.u64(s0, r(a0));                      // move s0,a0
            r.u64(a1, r(s0));                      // delay slot: move a1,s0
            if (!callAt(g, 0xA14EC0, 0xAAC080)) return Result::Resumed;

            if (r(v0) != 0)
            {
                r.s32(v1, g.read<int32_t>(r.u32(s0) + 276)); // lw v1,276(s0)
                r.u64(at, r(v1) < 289);                      // sltiu at,v1,289
                if (!r(at))
                    return frame.leave(); // the cache is good: b 0xAAC144
            }

            // recompute: the height class from the two bytes of the player record
            const uint32_t pos2 = g.read<uint8_t>(r.u32(s0) + 18); // lbu a2,18(s0)
            const uint32_t pos1 = g.read<uint8_t>(r.u32(s0) + 17); // lbu a0,17(s0)
            r.u64(a2, pos2);
            r.u64(a0, pos1);
            const uint32_t cellAddress = 0x592980u + 140u + 26880u * pos2 + 840u * pos1;
            const uint32_t cell = g.read<uint8_t>(cellAddress); // lbu v1,140(v1)
            const uint32_t classIndex = cell >> 2;               // dsll32/dsrl32: the top six bits
            const uint32_t q = classIndex + 148;                // addiu a0,v1,148
            r.s32(a0, q);
            const int32_t a1Value = int32_t(-420 * int32_t(q)); // sll v1,a0,4 ... sll a1,v1,2: -420 * q
            r.s32(a1, uint32_t(a1Value));
            r.u64(v0, 0xFFFFFFFFB30F6353ull); // lui/ori: low word 0xB30F6353
            multiply(c, 0, int32_t(r.u32(v0)), int32_t(r.u32(a1))); // mult v0,a1
            r.s32(v1, r.u32(a1) >> 31);                              // srl v1,a1,31
            r.u64(v0, c->hi);                                        // mfhi v0
            r.u64(a0, r(s0));                                        // move a0,s0
            r.s32(a2, 1);                                            // li a2,1
            r.s32(v0, r.u32(v0) + r.u32(a1));                        // addu v0,v0,a1
            r.s32(v0, uint32_t(int32_t(r.u32(v0)) >> 7));            // sra v0,v0,7
            r.s32(a1, r.u32(v0) + r.u32(v1));                        // delay slot: addu a1,v0,v1
            if (!callAt(g, 0xAABA00, 0xAAC134)) return Result::Resumed;

            // b 0xAAC0A0: a backward branch back to the epilogue
            if (loopBack(g, 0xAAC0A0, 0xAAC13C)) return Result::Resumed;
            return frame.leave();
        }

        // 0xBD9CA0. Offside gate: the player index comes from the byte at 0xCBD269 (255 = none, read as 1, else
        // modulo 23); the first query 0x9E1C90(0) on that record must return 4, then the bytes at 0x5926FD and 0x5926FE
        // must be 1 and 5, then the second query 0x9E1C90(1) must return 10, and finally either the word at 0x591E14 is
        // below half the byte at 0x591BE4 (unsigned) or the record's byte at +0x16 is 71. Result 1 when all hold.
        // Role inferred from the offside sound cue (0x3468C0 / 0x301670 callers).
        Result Pes6Match_IsOffsideCauseActive(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 32, 16, 1};
            if (!frame.enter()) return Result::Declined;

            const uint8_t who = g.read<uint8_t>(0xCBD269);
            r.u64(v1, who);
            r.s32(v0, 255);
            if (who == 255)
            {
                r.s32(a0, 1); // beql delay slot, taken
            }
            else
            {
                r.s32(v0, 23);
                divide(c, int32_t(who), 23); // div zero,v1,v0
                r.u64(a0, c->hi);            // mfhi a0
            }
            const uint32_t index = r.u32(a0);

            // the record of that player: 0x58E5B0 + 576 * index, queried with 0 first
            r.s32(v1, 576u * index);
            r.s32(v0, 0x58E5B0);
            r.u64(a0, 0);
            r.s32(s0, 0x58E5B0u + 576u * index); // delay slot of the call
            if (!callAt(g, 0x9E1C90, 0xBD9CE4)) return Result::Resumed;

            const uint32_t first = r.u32(v0) & 0xFF;
            r.u64(v1, first);
            r.s32(v0, 4);
            if (first != 4)
            {
                r.u64(v0, 0); // bnel delay slot, taken
                return frame.leave();
            }

            r.s32(v0, 0x590000);
            r.s32(a0, 1);
            const uint8_t gateA = g.read<uint8_t>(0x5926FD);
            r.u64(v0, gateA);
            if (gateA != 1)
            {
                r.u64(v0, 0);
                return frame.leave();
            }

            r.s32(v0, 0x590000);
            r.s32(v1, 5);
            const uint8_t gateB = g.read<uint8_t>(0x5926FE);
            r.u64(v0, gateB);
            if (gateB != 5)
            {
                r.u64(v0, 0);
                return frame.leave();
            }

            // second query: 0x9E1C90(1)
            if (!callAt(g, 0x9E1C90, 0xBD9D24)) return Result::Resumed;
            const uint32_t second = r.u32(v0) & 0xFF;
            r.u64(v1, second);
            r.s32(v0, 10);
            if (second != 10)
            {
                r.u64(v0, 0);
                return frame.leave();
            }

            // the timing test: 0x591E14 (signed word) unsigned-below half of the byte at 0x591BE4
            r.s32(v0, 0x590000);
            r.s32(v1, 0x590000);
            const uint32_t limit = g.read<uint8_t>(0x591BE4);
            r.u64(v0, limit);
            const int32_t word = g.read<int32_t>(0x591E14);
            r.s32(v1, uint32_t(word));
            r.s32(v0, limit >> 1); // srl v0,v0,1
            r.u64(v0, r(v1) < r(v0) ? 1 : 0); // sltu v0,v1,v0
            if (r(v0) != 0)
            {
                r.s32(v0, 1);
                return frame.leave();
            }

            // otherwise the record's byte at +0x16 must be 71
            const uint32_t tag = g.read<uint8_t>(r.u32(s0) + 22);
            r.u64(v1, tag);
            r.s32(v0, 71);
            if (r(v1) != r(v0))
            {
                r.u64(v0, 0);
                return frame.leave();
            }
            r.s32(v0, 1);
            return frame.leave();
        }

        // 0xC6F180. Two passes over the slot pair at 0xCCBBF0 (enable word) and 0xCCBC00 (records of 64 bytes). For each
        // enabled slot: 0x2F9370(record word) then 0x1D76B0(result, s3 & 0xFF), then 0x2F9320(word of the slot, 1), then
        // 0xC6F720(index) and 0x2F96F0(s4, result), then 0x1DF420(word at +12 of that result, s3 & 0xFF). The slot index
        // is stored at gp-19292 before each pass. Role inferred: refreshes the two team slots of the match.
        Result Pes6Match_RefreshEnabledSlotPair(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 96, 80, 5};
            if (!frame.enter()) return Result::Declined;

            r.u64(s3, r(a0));    // move s3,a0
            r.u64(s2, 0);        // move s2,zero: the slot index
            r.s32(s1, 0xCCBBF0); // enable words, stride 4
            r.s32(s0, 0xCCBC00); // records, stride 64

            for (;;)
            {
                const int32_t enabled = g.read<int32_t>(r.u32(s1));
                r.s32(v1, uint32_t(enabled));
                g.write<uint32_t>(r.u32(gp) - 19292, r.u32(s2)); // sw s2 (delay slot of the test, always)
                if (enabled != 0)
                {
                    r.s32(a0, uint32_t(g.read<int32_t>(r.u32(s0)))); // delay slot of the call: lw a0,0(s0)
                    if (!callAt(g, 0x2F9370, 0xC6F1C0)) return Result::Resumed;
                    r.u64(a0, r(v0));                                // move a0,v0
                    r.u64(a1, r(s3) & 0xFF);                         // delay slot: andi a1,s3,0xff
                    if (!callAt(g, 0x1D76B0, 0xC6F1CC)) return Result::Resumed;

                    const int32_t slot = g.read<int32_t>(r.u32(gp) - 19292);
                    r.s32(v1, uint32_t(slot));
                    r.s32(v0, 0xCCBC00);
                    r.s32(v1, uint32_t(slot) << 6);
                    r.s32(v0, 0xCCBC00u + r.u32(v1));
                    r.s32(a0, uint32_t(g.read<int32_t>(r.u32(v0)))); // lw a0,0(v0)
                    r.s32(a1, 1);                                    // delay slot: li a1,1
                    if (!callAt(g, 0x2F9320, 0xC6F1EC)) return Result::Resumed;

                    r.s32(a0, uint32_t(g.read<int32_t>(r.u32(gp) - 19292))); // lw a0,-19292(gp)
                    r.u64(s4, r(v0));                                         // delay slot: move s4,v0
                    if (!callAt(g, 0xC6F720, 0xC6F1F8)) return Result::Resumed;

                    r.u64(a0, r(s4)); // move a0,s4
                    r.u64(a1, r(v0)); // delay slot: move a1,v0
                    if (!callAt(g, 0x2F96F0, 0xC6F204)) return Result::Resumed;

                    r.s32(a0, uint32_t(g.read<int32_t>(r.u32(v0) + 12))); // lw a0,12(v0)
                    r.u64(a1, r(s3) & 0xFF);                              // delay slot: andi a1,s3,0xff
                    if (!callAt(g, 0x1DF420, 0xC6F210)) return Result::Resumed;
                }

                // next slot (the delay slot of the loop branch runs before it)
                r.s32(s2, r.u32(s2) + 1);
                r.u64(v1, r.s(s2) < 2);
                r.s32(s1, r.u32(s1) + 4);
                r.s32(s0, r.u32(s0) + 64);
                if (!r(v1)) break;
                if (loopBack(g, 0xC6F1B4, 0xC6F224)) return Result::Resumed;
            }
            return frame.leave();
        }

        // 0xA07A50. Leaf-like gate with two calls. Returns 1 unless the cue state of the match passes the checks: the
        // latch byte at 0x591F14 (nonzero = 1 at once); the byte at 0x5926FD = 1 with the byte at 0xCBCC62 = 0 and the byte
        // at 0x5926FE = 5, then 0xBC2B50(record, 2, 0) nonzero and 0xBD9570 nonzero. Otherwise 0x9E1C90(1) must not equal 5
        // for the final 0xBD9570 test. Role inferred: a cue precondition check.
        Result Pes6Match_CheckCueGate(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0};
            if (!frame.enter()) return Result::Declined;

            // latch set: the answer is 1 at once
            const uint8_t latch = g.read<uint8_t>(0x591F14);
            r.u64(v0, latch);
            if (latch != 0)
            {
                r.s32(v0, 1); // bnezl delay slot, taken
                return frame.leave();
            }

            r.s32(v0, 0x590000);
            r.s32(a0, 1);
            const uint8_t cueA = g.read<uint8_t>(0x5926FD);
            r.u64(v0, cueA);

            if (cueA == 1)
            {
                // busy byte at 0xCBCC62 set: answer 1
                r.s32(v0, 0xCC0000);
                const uint8_t busy = g.read<uint8_t>(0xCBCC62);
                r.u64(v0, busy);
                if (busy != 0)
                {
                    r.s32(v0, 1);
                    return frame.leave();
                }

                r.s32(v0, 0x590000);
                r.s32(v1, 5);
                const uint8_t cueB = g.read<uint8_t>(0x5926FE);
                r.u64(v0, cueB);
                if (cueB != 5)
                {
                    r.s32(v0, 1);
                    return frame.leave();
                }

                // record query: 0xBC2B50(record, 2, 0)
                r.s32(v0, 0xCC0000);
                r.s32(v1, 255);
                const uint8_t who = g.read<uint8_t>(0xCBD269);
                r.u64(a1, who);
                if (who != 255)
                {
                    r.s32(v0, 23);
                    divide(c, int32_t(who), 23); // div zero,a1,v0
                    r.u64(a0, c->hi);            // mfhi a0
                }
                const uint32_t index = r.u32(a0);
                r.s32(v1, 576u * index);
                r.s32(v0, 0x58E5B0);
                r.s32(a1, 2);
                r.u64(a2, 0);
                r.s32(a0, 0x58E5B0u + 576u * index); // delay slot
                if (!callAt(g, 0xBC2B50, 0xA07ADC)) return Result::Resumed;

                if (r(v0) == 0)
                {
                    r.s32(v0, 1);
                    return frame.leave();
                }
                r.s32(v0, 1); // delay slot of the taken branch: li v0,1
            }
            else
            {
                // other state: 0x9E1C90(1) must answer something other than 5
                if (!callAt(g, 0x9E1C90, 0xA07B08)) return Result::Resumed;
                const uint32_t answer = r.u32(v0) & 0xFF;
                r.u64(v1, answer);
                r.s32(v0, 5);
                if (answer == 5)
                {
                    r.s32(v0, 1);
                    return frame.leave();
                }
                r.s32(v0, 1); // delay slot of the taken branch
            }

            // final test: 0xBD9570 (its nonzero result is the answer)
            if (!callAt(g, 0xBD9570, 0xA07B28)) return Result::Resumed;
            r.u64(v0, r(v0) != 0 ? 1 : 0); // sltu v0,zero,v0
            return frame.leave();
        }

        // 0x991380. Reads a signed halfword table entry for the team index in the low byte of the argument (stride
        // 756 per index, base from the word at 0xCB3300 + 8), then: if 0x292B10 returns zero, the answer is that halfword;
        // else 0x292AA0 must return 1 for the table to be used; the entry for the complementary index must match, and
        // the halfword returned by 0x2928B0 (doubled when the key is not 1) is added to it. The answer is the total.
        // Role inferred: accumulates a per-team score delta from a table.
        Result Pes6Match_AddTableDeltaWhenTagged(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 64, 48, 3};
            if (!frame.enter()) return Result::Declined;

            r.u64(s2, r(a0));                      // move s2,a0
            const uint32_t key = r.u32(s2) & 0xFF; // andi v1,s2,0xff
            const int32_t table = g.read<int32_t>(0xCB3300);
            r.s32(a0, uint32_t(table));
            r.s32(s0, uint32_t(table) + 8);
            r.s32(v1, 63u * key);                  // v1 = 63 * key (the scaled index)
            const uint32_t cell = r.u32(s0) + 756u * key;
            r.s32(v0, cell);
            r.s32(s1, uint32_t(int32_t(g.read<int16_t>(cell)))); // delay slot: lh s1,0(v0)
            if (!callAt(g, 0x292B10, 0x9913C0)) return Result::Resumed;

            if (r(v0) == 0)
            {
                r.u64(v0, r(s1)); // move v0,s1 at the exit label
                return frame.leave();
            }

            if (!callAt(g, 0x292AA0, 0x9913D8)) return Result::Resumed;
            r.s32(a1, 1);
            if (r(v0) != r(a1))
            {
                if (loopBack(g, 0x9913D0, 0x9913E4)) return Result::Resumed;
                r.u64(v0, r(s1));
                return frame.leave();
            }

            // the complementary index: 1 - key, i.e. key ^ 1 in the low byte
            const uint32_t key2 = key ^ 1u;
            r.u64(a0, key);
            r.u64(v0, key2);
            const uint32_t other = key2 & 0xFF;
            r.u64(v1, other);
            r.s32(v1, 63u * other);
            const uint32_t cell2 = r.u32(s0) + 756u * other;
            r.s32(v0, cell2);
            r.s32(v0, uint32_t(int32_t(g.read<int16_t>(cell2))));
            if (r(s1) != r(v0))
            {
                if (loopBack(g, 0x9913D0, 0x991414)) return Result::Resumed;
                r.u64(v0, r(s1));
                return frame.leave();
            }

            if (key == 1)
            {
                if (!callAt(g, 0x2928B0, 0x991424)) return Result::Resumed;
                const int32_t term = int32_t(int16_t(r.u32(v0)));
                r.s32(v0, uint32_t(term));
                r.s32(s1, r.u32(s1) + r.u32(v0)); // delay slot of the branch: addu s1,s1,v0
                if (loopBack(g, 0x9913D0, 0x991434)) return Result::Resumed;
            }
            else
            {
                if (!callAt(g, 0x2928B0, 0x99143C)) return Result::Resumed;
                const int32_t term = int32_t(int16_t(r.u32(v0)));
                r.s32(v0, uint32_t(term) << 1); // sll v0,v0,1
                r.s32(s1, r.u32(s1) + r.u32(v0)); // delay slot of the branch
                if (loopBack(g, 0x9913D0, 0x991450)) return Result::Resumed;
            }
            r.u64(v0, r(s1));
            return frame.leave();
        }
    }

    void addW16Rewrites()
    {
        auto w16 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "w16", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        };
        w16("Pes6Match_SelectRecordTableByFlags", 0x98EC40, Pes6Match_SelectRecordTableByFlags, 1u << v0);
        w16("Pes6Team_NotifyMatchingSquadRecords", 0x98A8B0, Pes6Team_NotifyMatchingSquadRecords);
        w16("Pes6Hud_UpdatePlayerPanelOpacity", 0xC73390, Pes6Hud_UpdatePlayerPanelOpacity);
        w16("Pes6Ball_GetCachedPlayerIntercept", 0xAAC070, Pes6Ball_GetCachedPlayerIntercept);
        w16("Pes6Match_IsOffsideCauseActive", 0xBD9CA0, Pes6Match_IsOffsideCauseActive, 1u << v0);
        w16("Pes6Match_RefreshEnabledSlotPair", 0xC6F180, Pes6Match_RefreshEnabledSlotPair);
        // excluded 14/12: the match with a human player diverges with it alone (bisection to vb5200, 14/12)
        // w16("Pes6Match_CheckCueGate", 0xA07A50, Pes6Match_CheckCueGate, 1u << v0);
        w16("Pes6Match_AddTableDeltaWhenTagged", 0x991380, Pes6Match_AddTableDeltaWhenTagged, 1u << v0);
    }
}
