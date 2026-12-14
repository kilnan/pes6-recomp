// Match overlay, group w07: small helpers of the match (actor records, the two-slot pair table, the
// per-player distance pass, the team squad table, flag tests). Names are inferred from what each routine
// reads and returns; the role is stated in each comment where it is not certain.
#include "ps2_math.h"
#include "rewrite.h"

#include <bit>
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
            // c.xx.s and friends: the condition bit of FCR31 follows the comparison
            bool compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return condition;
            }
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

        // A routine without a frame and without calls: return to ra.
        Result returnLeaf(Guest &g)
        {
            g.ret();
            return Result::Done;
        }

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

        // div / divu as the R5900 does them (LO = quotient, HI = remainder, both sign-extended to 64 bits).
        void divideSigned(R5900Context *c, int32_t dividend, int32_t divisor)
        {
            if (divisor != 0)
            {
                if (divisor == -1 && dividend == INT32_MIN)
                {
                    c->lo = uint64_t(int64_t(INT32_MIN));
                    c->hi = 0;
                }
                else
                {
                    c->lo = uint64_t(int64_t(dividend / divisor));
                    c->hi = uint64_t(int64_t(dividend % divisor));
                }
            }
            else
            {
                c->lo = dividend < 0 ? 1ull : ~uint64_t(0);
                c->hi = uint64_t(int64_t(dividend));
            }
        }

        void divideUnsigned(R5900Context *c, uint32_t dividend, uint32_t divisor)
        {
            if (divisor != 0)
            {
                c->lo = uint64_t(int64_t(int32_t(dividend / divisor)));
                c->hi = uint64_t(int64_t(int32_t(dividend % divisor)));
            }
            else
            {
                c->lo = ~uint64_t(0);
                c->hi = uint64_t(int64_t(int32_t(dividend)));
            }
        }

        // The eight-ish fixed RAM addresses of the match overlay used below.
        constexpr uint32_t pairTable = 0xCCBDE0; // two word slots at +4 and +8, -1 = empty
        constexpr uint32_t actorRecords = 0x58E7F0; // 22 player records, 576 bytes apart
        constexpr uint32_t actorStride = 576;

        // 0xA0D0F0. Leaf. Tests whether the byte at +0 of the record equals one of the two bytes of the
        // 2-byte table at 0x591F16 selected by the byte at +0x13 (2 bytes per slot). Result 1 or 0 in v0.
        // Role inferred: a player-id against a per-slot pair of accepted ids.
        Result Pes6Player_IdMatchesSlotPair(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t record = r.u32(a0);
            const uint32_t slot = g.read<uint8_t>(record + 0x13);
            const uint32_t id = g.read<uint8_t>(record);
            const uint32_t offset = 2 * slot;
            r.u64(a1, slot);
            r.s32(a0, offset);
            r.u64(v1, id);

            const uint32_t first = g.read<uint8_t>(0x591F16 + offset);
            bool match = id == first;
            if (!match)
            {
                const uint32_t second = g.read<uint8_t>(0x591F17 + offset);
                match = id == second;
            }
            r.u64(v0, match ? 1 : 0);
            return returnLeaf(g);
        }

        // 0xBDA3E0. Two queries of 0x9E1C90 (first with a0 = 0, then with a0 = 1 when the first answer is 4):
        // the result is 1 when the second answer is 5. Role inferred: a two-step state check.
        Result Pes6Match_IsPhase5AfterQuery(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0};
            if (!frame.enter()) return Result::Declined;

            r.u64(a0, 0);
            if (!callAt(g, 0x9E1C90, 0xBDA3E8)) return Result::Resumed;
            const uint32_t first = r.u32(v0) & 0xFF;
            r.u64(v1, first);
            r.u64(v0, 4);
            if (first != 4)
            {
                r.u64(v0, 0);
                return frame.leave();
            }
            r.u64(a0, 1);
            if (!callAt(g, 0x9E1C90, 0xBDA408)) return Result::Resumed;
            const uint32_t second = r.u32(v0) & 0xFF;
            r.u64(v0, (second ^ 5u) < 1 ? 1 : 0);
            return frame.leave();
        }

        // 0xC68BF0. Calls 0x96E120 with the same argument, then calls 0xC6A440 with the same argument unless
        // the byte at 0x591F24 is 2. Role inferred: a service step gated by a mode byte.
        Result Pes6Match_ServiceHandlerUnlessMode2(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 32, 16, 1};
            if (!frame.enter()) return Result::Declined;

            r.u64(s0, r(a0));
            if (!callAt(g, 0x96E120, 0xC68BFC)) return Result::Resumed;

            const uint32_t mode = g.read<uint8_t>(0x591F24);
            r.u64(v1, mode);
            r.u64(a0, 2);
            if (mode != 2)
            {
                r.u64(a0, r(s0));
                if (!callAt(g, 0xC6A440, 0xC68C20)) return Result::Resumed;
                // the original jumps back to its epilogue through a backward branch
                if (loopBack(g, 0xC68C18, 0xC68C28)) return Result::Resumed;
            }
            return frame.leave();
        }

        // Shared prologue of 0xC76BC0 and 0xC76A40: the pair table at 0xCCBDE0. Both slots (+4, +8) must hold
        // a valid index (not -1). Leaves a0 = -1, a1 = table, v1 = 1, v0 = 0 and a2 = 1 when both are valid.
        bool pairSlotsFilled(Guest &g)
        {
            Regs r{g.ctx()};
            const int32_t first = g.read<int32_t>(0xCCBDE8);
            r.s32(v1, uint32_t(first));
            r.s32(a0, 0xFFFFFFFFu);
            r.u64(v0, 0);
            r.u64(a2, 0);
            r.s32(a1, pairTable);
            if (first == -1)
            {
                r.u64(v1, 1);
            }
            else
            {
                const int32_t second = g.read<int32_t>(pairTable + 4);
                r.s32(v1, uint32_t(second));
                if (second != -1)
                    r.u64(a2, 1); // the other branch is taken on -1 and keeps a2 = 0
                r.u64(v1, 1);
            }
            return r(a2) == 1;
        }

        // 0xC76BC0. Returns the word at 0xCCBDE4 when both pair slots are filled, else 0. Role inferred.
        Result Pes6Match_ReadPairWordIfBothValid(Guest &g)
        {
            Regs r{g.ctx()};
            if (pairSlotsFilled(g))
                r.s32(v0, uint32_t(g.read<int32_t>(0xCCBDE4)));
            return returnLeaf(g);
        }

        // 0xC76A40. Returns the byte at +0x12 of the record whose pointer is at 0xCCBDEC, when both pair slots
        // are filled, else 0. Role inferred.
        Result Pes6Match_ReadPairByteIfBothValid(Guest &g)
        {
            Regs r{g.ctx()};
            if (pairSlotsFilled(g))
            {
                const uint32_t record = uint32_t(g.read<int32_t>(0xCCBDEC));
                r.s32(v0, record);
                r.u64(v0, g.read<uint8_t>(record + 0x12));
            }
            return returnLeaf(g);
        }

        // 0xC76900. Like the pair test above but the first slot alone is checked against -1 before the
        // second, and the result is a byte of the 40-byte record selected by the first slot's index:
        // record = 0x592810 + 40 * index. Role inferred.
        Result Pes6Match_ReadPairRecordByteIfFirstValid(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const int32_t first = g.read<int32_t>(0xCCBDE8);
            r.s32(v1, uint32_t(first));
            r.s32(a0, 0xFFFFFFFFu);
            r.u64(v0, 0);
            r.s32(a1, pairTable);
            if (first == -1)
                return returnLeaf(g);
            const int32_t second = g.read<int32_t>(pairTable + 4);
            r.s32(v1, uint32_t(second));
            if (second == -1)
                return returnLeaf(g);
            const int32_t index = g.read<int32_t>(pairTable);
            r.s32(a0, uint32_t(index));
            const uint32_t recordBase = 0x592810;
            const uint32_t scaled = uint32_t(index) * 40u; // (4x + x) << 3
            r.s32(v1, scaled);
            r.s32(v0, recordBase + scaled);
            r.u64(v0, g.read<uint8_t>(recordBase + scaled));
            return returnLeaf(g);
        }

        // 0xC89690. Copies the 16-byte record at a1 into the frame at sp+16; when a0 < 127 (unsigned), calls the
        // handler at 0x1EF860 with a0 = table[a0] (table at 0xCDCE4C) and a1 = the copy. The copy's first word
        // is loaded into f0. Role inferred: a dispatch on a small id with a message record.
        Result Pes6Match_CopyRecordAndDispatch(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t id = r.u32(a0);
            const bool small = r(a0) < 127;
            Frame frame{g, 32, 0, 0};
            if (!frame.enter()) return Result::Declined;

            const uint32_t sp = g.sp();
            const __m128i record = g.read<__m128i>(r.u32(a1));
            SET_GPR_VEC(c, v1, record);
            g.write128(sp + 16, record);
            r.s32(a1, sp + 16);
            c->f[0] = g.read<float>(sp + 16);
            r.u64(at, small ? 1 : 0);
            if (!small)
                return frame.leave();

            // table of handler pointers at 0xCCCE4C, 4 bytes each
            r.s32(v1, id << 2);
            const uint32_t entry = 0xCCCE4C + (id << 2);
            r.s32(v0, entry);
            r.s32(a0, g.read<int32_t>(entry));
            if (!callAt(g, 0x1EF860, 0xC896C4)) return Result::Resumed;
            return frame.leave();
        }

        // 0x9B33F0. Calls 0x1CD6B0 with (-dz, dx) truncated to integers, where dx and dz are the differences
        // of the records' X (+0xE0) and Z (+0xE8) positions (a1 minus a0). Returns the call's result & 0xFFFF.
        // Role inferred: a heading/bearing lookup between two actors.
        Result Pes6Actor_HeadingByTruncatedOffsets(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0};
            if (!frame.enter()) return Result::Declined;

            auto &f = c->f;
            const uint32_t from = r.u32(a0), to = r.u32(a1);
            f[3] = g.read<float>(to + 0xE8);
            f[2] = g.read<float>(from + 0xE8);
            f[2] = ps2::sub(f[3], f[2]); // dz
            f[1] = g.read<float>(to + 0xE0);
            f[0] = g.read<float>(from + 0xE0);
            f[0] = ps2::sub(f[1], f[0]); // dx
            const int32_t dz = ps2::truncToInt(f[2]);
            const int32_t dx = ps2::truncToInt(f[0]);
            f[1] = std::bit_cast<float>(dz);
            f[0] = std::bit_cast<float>(dx);
            r.s32(v0, uint32_t(dz));
            r.s32(a1, uint32_t(dx));
            r.s32(a0, 0u - uint32_t(dz)); // negu
            if (!callAt(g, 0x1CD6B0, 0x9B3420)) return Result::Resumed;
            r.u64(v0, r.u32(v0) & 0xFFFF);
            return frame.leave();
        }

        // 0xA07A00. Leaf. Byte from a table of 26880-byte team blocks and 840-byte slot blocks, starting at
        // 0x592A55: index = 26880 * team(+0x12) + 840 * slot(+0x11). Role inferred: a per-squad lookup.
        Result Pes6Team_SquadSlotByte(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t team = g.read<uint8_t>(r.u32(a0) + 0x12);
            const uint32_t slot = g.read<uint8_t>(r.u32(a0) + 0x11);
            const uint32_t team15 = team * 15u;
            const uint32_t slot15 = slot * 15u;
            const uint32_t teamScaled = team15 * 8u - team15; // 105 * team
            const uint32_t slotScaled = slot15 * 8u - slot15; // 105 * slot
            const uint32_t base = 0x592A55;
            r.s32(a0, base);
            r.s32(a1, teamScaled);
            r.s32(v1, base + (teamScaled << 8));
            r.s32(v0, (slotScaled << 3) + r.u32(v1));
            r.u64(v0, g.read<uint8_t>(r.u32(v0)));
            return returnLeaf(g);
        }

        // 0xA0CC40. Leaf. Counts the 22 actor records whose owner (pointer at +4) has a non-zero byte at +44,
        // whose byte at +0x13 equals a0 and whose byte at +0x16 equals a1. Role inferred: count of active
        // players in a given slot and action class.
        Result Pes6Match_CountLiveRecordsMatching(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            r.u64(v0, 0);
            r.u64(a3, 0);
            for (uint32_t i = 0;; ++i)
            {
                const uint32_t record = actorRecords + actorStride * i;
                r.s32(a2, record);
                const uint32_t owner = g.read<uint32_t>(record + 4);
                r.s32(v1, owner);
                const uint8_t live = g.read<uint8_t>(owner + 44);
                r.u64(v1, live);
                if (live != 0)
                {
                    r.u64(v1, g.read<uint8_t>(record + 0x13));
                    if (r(v1) == r(a0))
                    {
                        r.u64(v1, g.read<uint8_t>(record + 0x16));
                        if (r(v1) == r(a1))
                            r.s32(v0, r.u32(v0) + 1);
                    }
                }
                r.s32(a3, i + 1);
                const bool more = i + 1 < 22;
                r.u64(v1, more ? 1 : 0);
                r.s32(a2, record + actorStride); // delay slot of the loop branch
                if (!more) break;
                if (loopBack(g, 0xA0CC50, 0xA0CC88)) return Result::Resumed;
            }
            return returnLeaf(g);
        }

        // 0xAB47C0. Calls 0xAB44C0 when the float at +0x38 of the first record is below twice the 16-bit count
        // at +8 of its second record (count * 2 as a float), then loops back once. Role inferred: a timer
        // retrigger against a doubled count.
        Result Pes6Motion_RetriggerIfBelowDoubleCount(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0};
            if (!frame.enter()) return Result::Declined;

            const uint32_t first = g.read<uint32_t>(r.u32(a0) + 4);
            r.s32(a1, first);
            const uint32_t second = g.read<uint32_t>(first + 4);
            r.s32(v1, second);
            c->f[1] = g.read<float>(first + 0x38);
            const uint16_t count = g.read<uint16_t>(second + 8);
            r.u64(v1, count);
            r.s32(a1, uint32_t(count) << 1);
            c->f[0] = ps2::fromInt(int32_t(r.u32(a1)));
            if (r.compare(c->f[1] < c->f[0]))
            {
                if (!callAt(g, 0xAB44C0, 0xAB47FC)) return Result::Resumed;
                if (loopBack(g, 0xAB47F4, 0xAB4804)) return Result::Resumed;
            }
            return frame.leave();
        }

        // 0xC01090. Leaf. Tests bit a0 of a 46-entry bitmask held in two words: bits 0..31 at 0xCBD890 and
        // bits 32..45 at 0xCBD894. Result (the masked word) in v0; 0 for a0 >= 46. Role inferred: a flag table.
        Result Pes6Match_TestFlagBit(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const int64_t id = r.s(a0);
            if (!(id < 46))
            {
                r.u64(at, 0);
                r.u64(v0, 0);
                return returnLeaf(g);
            }
            r.u64(at, id < 32 ? 1 : 0);
            if (id < 32)
            {
                r.s32(v0, g.read<uint32_t>(0xCBD890));
                r.s32(v1, 1u << (r.u32(a0) & 31));
            }
            else
            {
                r.s32(v1, r.u32(a0) - 32);
                r.u64(v0, 1);
                r.s32(v1, 1u << (r.u32(v1) & 31));
                r.s32(v0, g.read<uint32_t>(0xCBD894));
            }
            r.u64(v0, r(v0) & r(v1));
            return returnLeaf(g);
        }

        // 0x96D040. Compares the modulus of a tick counter with the modulus of a byte of the record:
        // (byte at a0 % divisor) == (word at 0x591DC4 % divisor), with divisor = byte at 0x5926F2. Equal gives 1;
        // else the result is the nonzero test of 0x9142F0(a0, divisor). Role inferred.
        Result Pes6Match_TickModuloMatchesOrQuery(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0};
            if (!frame.enter()) return Result::Declined;

            const uint32_t record = r.u32(a0);
            r.u64(a1, g.read<uint8_t>(0x5926F2));
            r.u64(v0, g.read<uint8_t>(record));
            divideSigned(c, int32_t(r.u32(v0)), int32_t(r.u32(a1)));
            r.u64(v1, c->hi);
            r.s32(v0, g.read<uint32_t>(0x591DC4));
            divideUnsigned(c, r.u32(v0), r.u32(a1));
            r.u64(v0, c->hi);
            if (r(v1) == r(v0))
            {
                r.u64(v0, 1);
            }
            else
            {
                if (!callAt(g, 0x9142F0, 0x96D07C)) return Result::Resumed;
                r.u64(v0, r(v0) != 0 ? 1 : 0);
            }
            return frame.leave();
        }

        // 0x973E70. Runs 0x973EC0 (the distance pass of one player) for the 22 records at 0x58E7F0, 576 bytes
        // apart, with a1 = 1. Role inferred: a per-frame update of every player.
        Result Pes6Match_UpdateAllPlayerDistances(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 32, 2};
            if (!frame.enter()) return Result::Declined;

            uint32_t record = actorRecords;
            r.s32(s1, record);
            r.u64(s0, 0);
            for (uint32_t i = 0;; ++i)
            {
                r.u64(a0, r(s1));
                r.s32(a1, 1);
                if (!callAt(g, 0x973EC0, 0x973E90)) return Result::Resumed;
                r.s32(s0, i + 1);
                const bool more = i + 1 < 22;
                r.u64(v1, more ? 1 : 0);
                record += actorStride;
                r.s32(s1, record); // delay slot of the loop branch
                if (!more) break;
                if (loopBack(g, 0x973E8C, 0x973EA0)) return Result::Resumed;
            }
            return frame.leave();
        }

        // 0x983610. Leaf. Float interpolation: f0 = a + (b - a) * x / 10, with a = f12, b = f13, x = f14 clamped
        // to [0, 10] (f0 = a at x <= 0, f0 = b at x >= 10); the 10 is held in f1 and the product goes
        // through the accumulator (mula / madd). Role inferred: a 0..10 blend.
        Result Pes6Math_LerpOverTenUnits(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            auto &f = c->f;
            f[0] = 0.0f;
            const float a = f[12], b = f[13], x = f[14];
            if (r.compare(x <= f[0]))
            {
                f[0] = a;
                return returnLeaf(g);
            }
            r.s32(v0, 0x41200000u);
            f[1] = std::bit_cast<float>(0x41200000u); // 10.0f
            if (!r.compare(x < f[1]))
            {
                f[0] = b;
                return returnLeaf(g);
            }
            f[0] = ps2::sub(f[1], x);                                    // 10 - x
            c->f_acc = ps2::mul(a, f[0]);                                // mula.s f12, f0
            f[0] = ps2::add(c->f_acc, ps2::mul(b, x));                   // madd.s f0, f13, f14
            f[0] = g.fdiv(f[0], f[1]);                                   // div.s f0, f0, f1
            return returnLeaf(g);
        }

        // 0x9A3520. Returns 0 when the byte at 0x591DD6 is 0; 1 when the record at gp-19552 has a non-zero word at
        // +36; else the nonzero test of 0xB2A3B0(). s0 holds the result and is restored on return. Role inferred.
        Result Pes6Match_ProbeReadyFlag(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 32, 16, 1};
            if (!frame.enter()) return Result::Declined;

            r.u64(s0, 0);
            const uint8_t flag = g.read<uint8_t>(0x591DD6);
            r.u64(v0, flag);
            if (flag != 0)
            {
                const uint32_t record = g.read<uint32_t>(r.u32(gp) - 19552);
                r.s32(v0, record);
                const uint32_t ready = g.read<uint32_t>(record + 0x24);
                r.s32(v0, ready);
                if (ready != 0)
                {
                    r.u64(s0, 1);
                }
                else
                {
                    if (!callAt(g, 0xB2A3B0, 0x9A3554)) return Result::Resumed;
                    if (r(v0) != 0)
                        r.u64(s0, 1);
                }
            }
            r.u64(v0, r(s0));
            return frame.leave();
        }

        // 0x9B9AE0. Calls 0xA9C650(a1), then 0x9B30B0 with a1 = its result and a0 = the halfword at
        // 0x128 + 2 * byte(a0) + a1 (the table is at the a1 argument's record). Role inferred: a two-level
        // table lookup feeding a handler.
        Result Pes6Player_ChainedSkillLookup(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 32, 2};
            if (!frame.enter()) return Result::Declined;

            r.u64(s1, r(a0));
            r.u64(s0, r(a1));
            r.u64(a0, r(s0));
            if (!callAt(g, 0xA9C650, 0x9B9AF8)) return Result::Resumed;
            const uint32_t kind = g.read<uint8_t>(r.u32(s1));
            r.u64(v1, kind);
            r.u64(a1, r(v0));
            r.s32(v0, 2 * kind + r.u32(s0));
            SET_GPR_ZE32(c, a0, g.read<uint16_t>(r.u32(v0) + 0x128));
            if (!callAt(g, 0x9B30B0, 0x9B9B10)) return Result::Resumed;
            return frame.leave();
        }

        // 0xB78E60. Calls 0xB7A8A0 unless the request is quiet: with a0 = 0, the byte at 0x5926FF decides
        // (5 or 0 = quiet). Role inferred: a conditional refresh.
        Result Pes6Match_MaybeRunCallback(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0};
            if (!frame.enter()) return Result::Declined;

            r.u64(a1, 0);
            if (r(a0) != 0)
            {
                r.u64(a1, 1);
            }
            else
            {
                r.u64(a0, 5);
                const uint8_t mode = g.read<uint8_t>(0x5926FF);
                r.u64(v1, mode);
                if (mode != 5 && mode != 0)
                    r.u64(a1, 1);
            }
            if (r(a1) != 0)
            {
                if (!callAt(g, 0xB7A8A0, 0xB78EA8)) return Result::Resumed;
                if (loopBack(g, 0xB78EA0, 0xB78EB0)) return Result::Resumed;
            }
            return frame.leave();
        }

        // 0xBD9770. Checks a three-step state sequence: 0x9E1C90(1) must return 12, then 0xBF6280 must return 2
        // and 0xB5C480 must return 1 (the two failures are backward branches to the return). v0 = 1 when the
        // whole sequence holds, else 0. Role inferred.
        Result Pes6Match_CheckSequenceStates(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0};
            if (!frame.enter()) return Result::Declined;

            r.u64(a0, 1);
            if (!callAt(g, 0x9E1C90, 0xBD9778)) return Result::Resumed;
            const uint32_t first = r.u32(v0) & 0xFF;
            r.u64(v1, first);
            r.u64(v0, 12);
            if (first != 12)
            {
                r.u64(v0, 0);
                return frame.leave();
            }
            if (!callAt(g, 0xBF6280, 0xBD9798)) return Result::Resumed;
            r.u64(v1, 2);
            if (r(v0) != r(v1))
            {
                // the backward branch to bd9790 is taken with v0 still holding the call's result
                if (loopBack(g, 0xBD9790, 0xBD97A4)) return Result::Resumed;
                r.u64(v0, 0);
                return frame.leave();
            }
            if (!callAt(g, 0xB5C480, 0xBD97AC)) return Result::Resumed;
            const uint32_t third = r.u32(v0) & 0xFF;
            r.u64(v1, third);
            r.u64(v0, 1);
            if (third != 1)
            {
                if (loopBack(g, 0xBD9790, 0xBD97BC)) return Result::Resumed;
                r.u64(v0, 0);
            }
            return frame.leave();
        }

        // 0xC76AE0. Leaf. Reads a direction pair from the record at 0xCCBDF4 (floats at +0x1CC, +0x1D0, +0x1D4)
        // and stores its x into *a0 and y into *a1 (both when non-null): y = f2 negated when f0 < 0, and
        // both zero when the record is absent. Role inferred.
        Result Pes6Match_ReadDirectionPair(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            auto &f = c->f;
            r.s32(v1, g.read<uint32_t>(0xCCBDF4));
            f[1] = 0.0f;
            f[3] = f[1];
            f[2] = f[1];
            if (r(v1) != 0)
            {
                const uint32_t record = r.u32(v1);
                f[0] = g.read<float>(record + 0x1D4);
                f[2] = g.read<float>(record + 0x1D0);
                const bool negative = r.compare(f[0] < f[1]);
                f[3] = g.read<float>(record + 0x1CC);
                if (negative)
                {
                    f[3] = ps2::neg(f[3]);
                    f[2] = ps2::neg(f[2]);
                }
            }
            if (r(a0) != 0)
                g.write<float>(r.u32(a0), f[3]);
            if (r(a1) != 0)
                g.write<float>(r.u32(a1), f[2]);
            return returnLeaf(g);
        }

        // 0xC8B2C0. Calls 0x1BB370; when it returns a record with a non-zero pointer at +0x18, calls that
        // pointer with a0 = bit 2 of the byte at 0xCDD074. Always returns 0. Role inferred: a callback
        // dispatch gated by a flag byte.
        Result Pes6Match_InvokeRecordCallbackIfFlagged(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0};
            if (!frame.enter()) return Result::Declined;

            if (!callAt(g, 0x1BB370, 0xC8B2C8)) return Result::Resumed;
            if (r(v0) == 0)
            {
                r.u64(v0, 0);
                return frame.leave();
            }
            const uint32_t record = r.u32(v0);
            r.s32(v1, g.read<uint32_t>(record + 0x18));
            if (r(v1) == 0)
            {
                r.u64(v0, 0);
                return frame.leave();
            }
            const uint8_t flags = g.read<uint8_t>(0xCDD074);
            r.u64(v0, uint64_t(flags) << 61);   // dsll32 v0, v0, 29
            r.u64(a0, r(v0) >> 63);             // dsrl32 a0, v0, 31 (delay slot of jalr)
            if (!callAt(g, r.u32(v1), 0xC8B2F0)) return Result::Resumed;
            r.u64(v0, 0);
            return frame.leave();
        }
    }

    void addW07Rewrites()
    {
        auto w07 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "w07", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        };
        w07("Pes6Player_IdMatchesSlotPair", 0xA0D0F0, Pes6Player_IdMatchesSlotPair, 1u << v0);
        w07("Pes6Match_IsPhase5AfterQuery", 0xBDA3E0, Pes6Match_IsPhase5AfterQuery, 1u << v0);
        w07("Pes6Match_ServiceHandlerUnlessMode2", 0xC68BF0, Pes6Match_ServiceHandlerUnlessMode2);
        w07("Pes6Match_ReadPairWordIfBothValid", 0xC76BC0, Pes6Match_ReadPairWordIfBothValid, 1u << v0);
        w07("Pes6Actor_HeadingByTruncatedOffsets", 0x9B33F0, Pes6Actor_HeadingByTruncatedOffsets, 1u << v0);
        w07("Pes6Team_SquadSlotByte", 0xA07A00, Pes6Team_SquadSlotByte, 1u << v0);
        w07("Pes6Match_CountLiveRecordsMatching", 0xA0CC40, Pes6Match_CountLiveRecordsMatching, 1u << v0);
        w07("Pes6Motion_RetriggerIfBelowDoubleCount", 0xAB47C0, Pes6Motion_RetriggerIfBelowDoubleCount);
        w07("Pes6Match_TestFlagBit", 0xC01090, Pes6Match_TestFlagBit, 1u << v0);
        w07("Pes6Match_ReadPairRecordByteIfFirstValid", 0xC76900, Pes6Match_ReadPairRecordByteIfFirstValid, 1u << v0);
        w07("Pes6Match_ReadPairByteIfBothValid", 0xC76A40, Pes6Match_ReadPairByteIfBothValid, 1u << v0);
        w07("Pes6Match_CopyRecordAndDispatch", 0xC89690, Pes6Match_CopyRecordAndDispatch);
        w07("Pes6Match_TickModuloMatchesOrQuery", 0x96D040, Pes6Match_TickModuloMatchesOrQuery, 1u << v0);
        w07("Pes6Match_UpdateAllPlayerDistances", 0x973E70, Pes6Match_UpdateAllPlayerDistances);
        w07("Pes6Math_LerpOverTenUnits", 0x983610, Pes6Math_LerpOverTenUnits);
        w07("Pes6Match_ProbeReadyFlag", 0x9A3520, Pes6Match_ProbeReadyFlag, 1u << v0);
        w07("Pes6Player_ChainedSkillLookup", 0x9B9AE0, Pes6Player_ChainedSkillLookup);
        w07("Pes6Match_MaybeRunCallback", 0xB78E60, Pes6Match_MaybeRunCallback);
        w07("Pes6Match_CheckSequenceStates", 0xBD9770, Pes6Match_CheckSequenceStates, 1u << v0);
        w07("Pes6Match_ReadDirectionPair", 0xC76AE0, Pes6Match_ReadDirectionPair);
        // excluded 14/12: the windowed differential check finds scratch registers and RAM different (indirect call)
        // w07("Pes6Match_InvokeRecordCallbackIfFlagged", 0xC8B2C0, Pes6Match_InvokeRecordCallbackIfFlagged, 1u << v0);
    }
}
