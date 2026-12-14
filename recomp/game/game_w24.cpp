// Match overlay (game.ovl) rewrites, group "w24" (docs/REWRITE.md §4). Hand-written. Each function says what it does;
// where its role in the game is not clear the name describes the observable behaviour and the comment says "inferred".
// Every register the original leaves is reproduced (scratch and saved registers, FPU registers, FCR31, HI/LO), the
// stack bytes it writes are written, and the cycles are charged as the original does: 8 per call (by the dispatcher),
// 32 per taken backward branch (a checkpoint, with its target label).
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <bit>

namespace pes6::rewrite
{
    namespace
    {
        enum : int
        {
            at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7, s0 = 16, s1, s2, s3, s4, s5, s6, s7, t8, t9, gp = 28, spr, s8, ra = 31
        };

        // The general registers of the original, as 64-bit values. Writes keep the upper 64 bits of the 128-bit register
        // (SET_GPR_*), as the recompiled code does; the sign-extension of 32-bit results is the one of the MIPS64 ops.
        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            // c.lt.s and the like: bit 23 of FCR31 is the condition the next bc1t/bc1f reads
            bool compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return condition;
            }
        };

        // Return from a leaf at its jr ra (the cycles so far are charged by ret()).
        Result returnFrom(Guest &g, uint32_t jrPc)
        {
            auto *c = g.ctx();
            c->branch_pc = jrPc;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // div: LO = quotient, HI = remainder, both sign-extended 32-bit results.
        void divide32(R5900Context *c, int32_t value, int32_t divisor)
        {
            c->lo = int64_t(int32_t(int64_t(value) / divisor));
            c->hi = int64_t(value) % divisor;
        }

        // A taken backward branch of the original (32 cycles): a checkpoint where the original can stop.
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        // ---------------------------------------------------------------------------------------------------------------
        // BBD840. Bucket minima over the 23 match records (role inferred). The records are 576 bytes apart from 0x58E5B0.
        // A record is used when the byte at +44 of the sub-record its pointer at +4 gives is non-zero. Then a value f3 is
        // computed from the record's floats: f3 = (A < 8734 ? (8734 - A) * (X / 60) / C : 0), with A = record +232, C =
        // record +248, and X the float at the address held at gp-32420. The record's B = float +224 picks one of three
        // running minima, all started at 100.0 in 0xCBD250 (B < -5380), 0xCBD254 (-5380 <= B < 5380) and 0xCBD258 (B >=
        // 5380); each takes the smaller f3. The leaf's LO/HI come from its 23 divisions (index mod 23), and its FPU
        // registers and FCR31 are left as the original leaves them.
        Result trackBucketMinima(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            constexpr uint32_t kRecords = 0x58E5B0u, kStride = 576u;
            constexpr uint32_t kBucketLow = 0xCBD250u, kBucketMid = 0xCBD254u, kBucketHigh = 0xCBD258u;

            // Preconditions (plain RAM only): the X pointer, and every record and sub-record the loop reads.
            const uint32_t xSlot = r.u32(gp) - 32420u;
            if (!Guest::isPlainRam(xSlot, 4)) return Result::Declined;
            const uint32_t xAddr = g.read<uint32_t>(xSlot);
            if (!Guest::isPlainRam(xAddr, 4)) return Result::Declined;
            for (uint32_t k = 0; k < 23; ++k)
            {
                const uint32_t rec = kRecords + kStride * k;
                if (!Guest::isPlainRam(rec, 256) || !Guest::isPlainRam(g.read<uint32_t>(rec + 4) + 44u, 1))
                    return Result::Declined;
            }

            // setup
            r.s32(t0, g.read<uint32_t>(xSlot));                 // lw t0,-32420(gp)
            r.s32(v1, 0x42700000u);                             // lui v1,0x4270
            c->f[1] = std::bit_cast<float>(r.u32(v1));          // mtc1 v1,$f1: 60.0
            r.s32(a3, 0x42C80000u);                             // lui a3,0x42c8: 100.0
            r.s32(a2, 0x00CC0000u);                             // lui a2,0xcc
            r.s32(a0, 0x00CC0000u);                             // lui a0,0xcc
            r.s32(v1, 0x00CC0000u);                             // lui v1,0xcc
            r.u64(a1, 0);                                       // move a1,zero: record index
            c->f[0] = g.read<float>(r.u32(t0));                 // lwc1 f0,0(t0)
            c->f[6] = g.fdiv(c->f[0], c->f[1]);                 // div.s f6,f0,f1: X / 60
            g.write<uint32_t>(kBucketHigh, r.u32(a3));          // sw a3,-11688(a2)
            g.write<uint32_t>(kBucketMid, r.u32(a3));           // sw a3,-11692(a0)
            g.write<uint32_t>(kBucketLow, r.u32(a3));           // sw a3,-11696(v1)

            r.s32(a3, 0x46080000u);                             // lui a3,0x4608
            r.s32(t6, 0x590000u);                               // lui t6,0x59
            r.u64(t0, r(a3) | 0x6400u);                         // ori t0,a3,0x6400: 8734
            r.s32(a2, 0xC5A80000u);                             // lui a2,0xc5a8
            r.u64(a3, r(a2) | 0x5000u);                         // ori a3,a2,0x5000: -5380
            r.s32(v1, 1);                                       // li v1,1
            r.s32(a2, 0x45A80000u);                             // lui a2,0x45a8
            r.s32(a0, 23);                                      // li a0,23
            r.u64(a2, r(a2) | 0x5000u);                         // ori a2,a2,0x5000: 5380
            r.s32(t1, 0x00CC0000u);                             // lui t1,0xcc
            c->f[5] = std::bit_cast<float>(r.u32(t0));          // mtc1 t0,$f5
            r.s32(t2, 0x00CC0000u);                             // lui t2,0xcc
            c->f[2] = std::bit_cast<float>(r.u32(a3));          // mtc1 a3,$f2
            r.s32(t3, 0x00CC0000u);                             // lui t3,0xcc
            c->f[1] = std::bit_cast<float>(r.u32(a2));          // mtc1 a2,$f1
            r.s32(t0, 0x00CC0000u);                             // lui t0,0xcc
            c->f[4] = std::bit_cast<float>(0u);                 // mtc1 zero,$f4
            r.s32(t6, r.u32(t6) - 6736u);                       // addiu t6,t6,-6736: the first record
            r.s32(a3, 0x00CC0000u);                             // lui a3,0xcc
            r.s32(a2, 0x00CC0000u);                             // lui a2,0xcc
            r.s32(t7, 255);                                     // li t7,255

            for (;;) // loop head 0xBBD8C8
            {
                // record index in t5: HI of the division by 23 (the index itself while it is below 23)
                r.u64(t4, r(a1) & 0xFFu);                       // andi t4,a1,0xff
                if (r(t4) == r(t7))                             // beql t4,t7: delay slot runs when taken
                {
                    r.u64(t5, r(v1));                           // move t5,v1
                }
                else
                {
                    divide32(c, int32_t(r.u32(t4)), int32_t(r.u32(a0))); // div zero,t4,a0
                    r.u64(t5, c->hi);                           // mfhi t5
                }
                r.s32(t4, r.u32(t5) << 3);                      // sll t4,t5,3
                r.s32(t4, r.u32(t4) + r.u32(t5));               // addu t4,t4,t5: 9 * index
                r.s32(t4, r.u32(t4) << 6);                      // sll t4,t4,6: 576 * index
                r.s32(t5, r.u32(t6) + r.u32(t4));               // addu t5,t6,t4: the record
                const uint32_t rec = r.u32(t5);

                r.s32(t4, g.read<uint32_t>(rec + 4));           // lw t4,4(t5): the sub-record
                r.u64(t4, g.read<uint8_t>(r.u32(t4) + 44u));    // lbu t4,44(t4): the enable byte
                if (r(t4) != 0)                                 // beqz: zero skips the record
                {
                    c->f[0] = g.read<float>(rec + 232);         // lwc1 f0,232(t5): A
                    if (r.compare(c->f[0] < c->f[5]))           // c.lt.s f0,f5 ; bc1tl (delay runs when taken)
                    {
                        c->f[0] = ps2::sub(c->f[5], c->f[0]);   // sub.s f0,f5,f0
                        c->f[3] = ps2::mul(c->f[6], c->f[0]);   // mul.s f3,f6,f0
                        c->f[0] = g.read<float>(rec + 248);     // lwc1 f0,248(t5): C
                        c->f[3] = g.fdiv(c->f[3], c->f[0]);     // div.s f3,f3,f0
                    }
                    else
                    {
                        c->f[3] = c->f[4];                      // b ; mov.s f3,f4 (delay slot)
                    }
                    c->f[0] = g.read<float>(rec + 224);         // lwc1 f0,224(t5): B
                    if (r.compare(c->f[0] < c->f[2]))           // c.lt.s f0,f2 (B < -5380): bucket low
                    {
                        c->f[0] = g.read<float>(r.u32(a3) - 11696u); // lwc1 f0,-11696(a3) (delay slot)
                        if (r.compare(c->f[3] < c->f[0]))       // c.lt.s f3,f0
                            g.write<float>(r.u32(a2) - 11696u, c->f[3]); // swc1 f3,-11696(a2)
                    }
                    else if (!r.compare(c->f[0] < c->f[1]))     // c.lt.s f0,f1 (B >= 5380): bucket high
                    {
                        c->f[0] = g.read<float>(r.u32(t1) - 11688u); // lwc1 f0,-11688(t1) (delay slot, taken)
                        if (r.compare(c->f[3] < c->f[0]))       // c.lt.s f3,f0
                            g.write<float>(r.u32(t0) - 11688u, c->f[3]); // swc1 f3,-11688(t0)
                    }
                    else                                        // bucket mid
                    {
                        c->f[0] = g.read<float>(r.u32(t3) - 11692u); // lwc1 f0,-11692(t3)
                        if (r.compare(c->f[3] < c->f[0]))       // c.lt.s f3,f0
                            g.write<float>(r.u32(t2) - 11692u, c->f[3]); // swc1 f3,-11692(t2)
                    }
                }

                // next record: a1 = (a1 + 1) & 0xff, t4 = a1 < 23
                r.s32(a1, r.u32(a1) + 1u);                      // addiu a1,a1,1
                r.u64(a1, r(a1) & 0xFFu);                       // andi a1,a1,0xff
                r.u64(t4, r.s(a1) < 23 ? 1u : 0u);              // slti t4,a1,23
                if (r(t4) == 0)                                 // bnez: fall through to the exit
                    break;
                PES6_BACK(0xBBD970u, 0xBBD8C8u);                // loop back-edge
            }
            return returnFrom(g, 0xBBD994u);                    // b to jr ra
        }

        // The prologue's frame: ra at sp+raOffset, the saved s registers below it (16 bytes each), the saved f20.. at sp.
        // Restored explicitly on return only; a scheduler stop leaves the frame live.
        struct Frame
        {
            Guest &g;
            uint32_t size, raOffset;
            int saved, floats;

            bool enter() const
            {
                const uint32_t sp = g.sp() - size;
                if ((sp & 15) || !Guest::isPlainRam(sp, size))
                    return false;
                SET_GPR_S32(g.ctx(), spr, int32_t(sp));
                g.write64(sp + raOffset, g.reg64(ra));
                for (int i = saved - 1; i >= 0; --i)
                    g.write128(sp + raOffset - 16 * (saved - i), g.reg128(i == 8 ? s8 : s0 + i));
                for (int i = floats - 1; i >= 0; --i)
                    g.write(sp + 4 * i, g.fpr(20 + i));
                return true;
            }

            Result restoreAndReturn(uint32_t jrPc) const
            {
                auto *c = g.ctx();
                const uint32_t sp = g.sp();
                SET_GPR_U64(c, ra, g.read<uint64_t>(sp + raOffset));
                for (int i = saved - 1; i >= 0; --i)
                    SET_GPR_VEC(c, (i == 8 ? s8 : s0 + i), g.read<__m128i>(sp + raOffset - 16 * (saved - i)));
                for (int i = floats - 1; i >= 0; --i)
                    c->f[20 + i] = g.read<float>(sp + 4 * i);
                SET_GPR_S32(c, spr, int32_t(sp + size));
                c->branch_pc = jrPc;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }
        };

        // A guest call through the function table (the callee's own rewrites apply); a stop returns Resumed.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)

        // ---------------------------------------------------------------------------------------------------------------
        // A2D930. Pes6Ai_ClassifyDefensiveBallZone (name from docs/function_names.tsv). Returns a zone 0..4 for the
        // ball's predicted X, team-relative, and whether the ball is in the defensive penalty-area width. The ball is at
        // gp-32252. Its halfword +132 (action) = 1 sends the routine through a guest call (0xAB4460): when the result is
        // below 2 it runs the classification again, otherwise it takes the constant at 0x591F1C as the X and classifies
        // from the label after the table lookup. The X is the float at ball+1148+4*slot (slot = the byte at 0x5926E6),
        // mirrored (x * f0 - 1024) when the table byte of 0x59xxxx at (side ^ 1) is set. The player's halfword +20 is
        // the sign of the mirror (f0), and |trunc(Z)| with Z = ball+2940 decides between 3 and 4 when X < -9243.
        Result classifyDefensiveBallZone(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            // Preconditions (plain RAM): the ball and its fields read below, the player record, the side table.
            const uint32_t ball = g.read<uint32_t>(r.u32(gp) - 32252u);
            if (!Guest::isPlainRam(ball, 2944) || !Guest::isPlainRam(r.u32(a0), 24)) return Result::Declined;
            const uint32_t sideTable = g.read<uint32_t>(r.u32(gp) - 31080u);
            if (!Guest::isPlainRam(sideTable, 256) || !Guest::isPlainRam(0x5926E6u, 1)) return Result::Declined;

            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter()) return Result::Declined;

            r.s32(v0, 1);                                              // li v0,1
            r.s32(v1, g.read<uint32_t>(r.u32(gp) - 32252u));           // lw v1,-32252(gp): the ball
            r.u64(v1, g.read<uint16_t>(r.u32(v1) + 132u));             // lhu v1,132(v1): the ball's action
            r.u64(s0, r(a0));                                          // move s0,a0 (delay slot of the beq, always run)
            const bool actionIsOne = r(v1) == r(v0);
            bool startAtTableRead = true;                              // the normal path starts at 0xA2D950
            if (actionIsOne)
            {
                PES6_CALL(0xAB4460u, 0xA2DA58u);                       // jal 0xAB4460, a0 unchanged
                r.u64(at, r.s(v0) < 2 ? 1u : 0u);                      // slti at,v0,2
                if (r(at) != 0)
                {
                    c->branch_pc = 0xA2DA64u;
                    c->in_delay_slot = false;
                    if (g.backEdge(0xA2D950u)) return Result::Resumed; // bnez at: back to the table read
                }
                else
                {
                    r.s32(v0, 0x590000u);                              // lui v0,0x59
                    c->f[0] = g.read<float>(r.u32(v0) + 7964u);        // lwc1 f0,7964(v0)
                    c->f[2] = ps2::fromInt(int32_t(std::bit_cast<uint32_t>(c->f[0]))); // cvt.s.w f2,f0 (delay slot)
                    startAtTableRead = false;
                    c->branch_pc = 0xA2DA74u;
                    c->in_delay_slot = false;
                    if (g.backEdge(0xA2D968u)) return Result::Resumed; // b 0xA2D968
                }
            }
            if (startAtTableRead)
            {
                // the table byte picks the row of the float X (0x590000 is the table base)
                r.s32(v0, 0x590000u);                                  // lui v0,0x59
                r.s32(v1, g.read<uint32_t>(r.u32(gp) - 32252u));       // lw v1,-32252(gp)
                r.u64(v0, g.read<uint8_t>(r.u32(v0) + 9958u));         // lbu v0,9958(v0): the slot
                r.s32(v0, r.u32(v0) << 2);                             // sll v0,v0,2
                r.s32(v0, r.u32(v0) + r.u32(v1));                      // addu v0,v0,v1
                c->f[2] = g.read<float>(r.u32(v0) + 1148u);            // lwc1 f2,1148(v0): the predicted X
            }

            // 0xA2D968: the mirror of the X by the player's side
            r.u64(a0, uint64_t(int64_t(g.read<int16_t>(r.u32(s0) + 20u))));
            r.u64(v1, g.read<uint8_t>(r.u32(s0) + 19u));               // lbu v1,19(s0): the side
            r.s32(v0, g.read<uint32_t>(r.u32(gp) - 31080u));           // lw v0,-31080(gp): side table
            c->f[0] = ps2::fromInt(int32_t(r.u32(a0)));                // mtc1 a0,f0 ; cvt.s.w f0,f0
            r.u64(v1, r(v1) ^ 1u);                                     // xori v1,v1,1
            r.s32(v0, r.u32(v0) + r.u32(v1));                          // addu v0,v0,v1
            r.u64(v0, g.read<uint8_t>(r.u32(v0)));                     // lbu v0,0(v0): the mirror flag
            c->f[2] = ps2::mul(c->f[2], c->f[0]);                      // mul.s f2,f2,f0 (delay slot, always run)
            if (r(v0) != 0)                                            // beqz: a zero flag skips the offset
            {
                r.s32(v0, 0x44800000u);                                // lui v0,0x4480: 1024.0
                c->f[0] = std::bit_cast<float>(r.u32(v0));             // mtc1 v0,f0
                c->f[2] = ps2::sub(c->f[2], c->f[0]);                  // sub.s f2,f2,f0
            }

            // |trunc(Z)| as a float in f1
            r.s32(v0, g.read<uint32_t>(r.u32(gp) - 32252u));           // lw v0,-32252(gp): the ball
            c->f[0] = g.read<float>(r.u32(v0) + 2940u);                // lwc1 f0,2940(v0)
            c->f[0] = std::bit_cast<float>(uint32_t(ps2::truncToInt(c->f[0]))); // trunc.w.s f0,f0
            r.s32(v0, std::bit_cast<uint32_t>(c->f[0]));               // mfc1 v0,f0
            if (r.s(v0) <= 0)                                          // blez: negate
                r.s32(v0, 0u - r.u32(v0));                             // negu v0,v0
            c->f[0] = std::bit_cast<float>(r.u32(v0));                 // mtc1 v0,f0
            c->f[1] = ps2::fromInt(int32_t(r.u32(v0)));                // cvt.s.w f1,f0

            // the band of X: below -9243 (0xC6106400) it is 3 or 4 by |Z| < 5160 (0x45A14000); from -9243 up, 2 below
            // -4096 (0xC5800000), 1 below 0, else 0
            r.s32(v0, 0xC6100000u);                                    // lui v0,0xc610
            r.u64(v0, r(v0) | 0x6400u);                                // ori v0,v0,0x6400
            c->f[0] = std::bit_cast<float>(r.u32(v0));                 // mtc1 v0,f0
            if (r.compare(c->f[2] < c->f[0]))                          // c.lt.s f2,f0
            {
                r.s32(v0, 0x45A10000u);                                // lui v0,0x45a1
                r.u64(v0, r(v0) | 0x4000u);                            // ori v0,v0,0x4000
                c->f[0] = std::bit_cast<float>(r.u32(v0));             // mtc1 v0,f0
                if (r.compare(c->f[1] < c->f[0]))                      // c.lt.s f1,f0
                {
                    r.s32(v0, 4);                                      // li v0,4 (delay slot of the taken b)
                }
                else
                {
                    r.s32(v0, 3);                                      // li v0,3
                }
            }
            else
            {
                r.s32(v0, 0xC5800000u);                                // lui v0,0xc580
                c->f[0] = std::bit_cast<float>(r.u32(v0));             // mtc1 v0,f0
                if (r.compare(c->f[2] < c->f[0]))                      // c.lt.s f2,f0
                {
                    r.s32(v0, 2);                                      // li v0,2
                }
                else
                {
                    c->f[0] = std::bit_cast<float>(0u);                // mtc1 zero,f0
                    const bool below = r.compare(c->f[2] < c->f[0]);   // c.lt.s f2,f0
                    r.s32(v0, 1);                                      // li v0,1 (delay slot of bc1t, always run)
                    if (!below)
                        r.u64(v0, 0);                                  // move v0,zero
                }
            }
            return frame.restoreAndReturn(0xA2DA88u);
        }
        // ---------------------------------------------------------------------------------------------------------------
        // 9B6C40. Two-slot proximity probe (role inferred). a1 picks a float at ball+4*a1+2044; when it is below -480 the
        // routine returns 0. Otherwise it visits two slots (s2 = 0, 1) of the player table: each slot's index is the
        // byte at 0x591E00 + 2*(byte +19 of a0) + s2 + 79, reduced mod 23 unless it is 255 (then 1), and selects a record
        // at 0x58E5B0 + 576*index. For a record other than a0 it takes the planar distance (0x9B33A0) to the ball's
        // trunc'd X/Z and, when that distance is not below the record's word +344 (indexed by its byte), a second
        // distance (0x9B3480) and a halfword (0x9B30B0) decide: a result below 32 returns 1. The leaf leaves HI/LO of the
        // modulo 23 division and the FPU registers as the original does.
        Result probeTwoSlots(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            // Preconditions (plain RAM): the ball fields at the indexed offset, the argument record, the slot tables.
            const uint32_t ball = g.read<uint32_t>(r.u32(gp) - 32252u);
            const uint32_t indexed = ball + (r.u32(a1) << 2);
            if (!Guest::isPlainRam(indexed + 1148u, 1800) || !Guest::isPlainRam(r.u32(a0), 1400) ||
                !Guest::isPlainRam(0x58E5B0u, 576u * 23u) || !Guest::isPlainRam(0x591E00u, 1024))
                return Result::Declined;

            Frame frame{g, 80, 64, 4, 0};
            if (!frame.enter()) return Result::Declined;

            r.s32(v0, 0xC3C00000u);                                    // lui v0,0xc3c0
            c->f[0] = std::bit_cast<float>(r.u32(v0));                 // mtc1 v0,f0: -480.0
            r.s32(s1, r.u32(a1) << 2);                                 // sll s1,a1,2
            r.s32(v1, g.read<uint32_t>(r.u32(gp) - 32252u));           // lw v1,-32252(gp): the ball
            r.s32(v0, r.u32(s1) + r.u32(v1));                          // addu v0,s1,v1
            c->f[1] = g.read<float>(r.u32(v0) + 2044u);                // lwc1 f1,2044(v0)
            const bool tooFar = r.compare(c->f[1] < c->f[0]);          // c.lt.s f1,f0
            r.u64(s3, r(a0));                                          // move s3,a0 (delay slot of bc1t, always run)
            if (tooFar)
            {
                r.u64(v0, 0);                                          // move v0,zero (delay slot of b)
                return frame.restoreAndReturn(0x9B6D8Cu);
            }
            r.u64(s2, 0);                                              // move s2,zero

            for (;;) // loop head 0x9B6C80, two passes (s2 = 0, 1)
            {
                // the slot's index: 0..22 by the byte mod 23 (LO/HI of the division), or 1 for 255
                r.u64(a0, g.read<uint8_t>(r.u32(s3) + 19u));           // lbu a0,19(s3)
                r.s32(v1, 0x590000u);                                  // lui v1,0x59
                r.s32(v1, r.u32(v1) + 7680u);                          // addiu v1,v1,7680
                r.s32(v0, 255);                                        // li v0,255
                r.s32(a0, r.u32(a0) << 1);                             // sll a0,a0,1
                r.s32(v1, r.u32(v1) + r.u32(a0));                      // addu v1,v1,a0
                r.s32(v1, r.u32(v1) + r.u32(s2));                      // addu v1,v1,s2
                r.u64(v1, g.read<uint8_t>(r.u32(v1) + 79u));           // lbu v1,79(v1)
                if (r(v1) == r(v0))                                    // beql: delay slot runs when taken
                {
                    r.s32(a0, 1);                                      // li a0,1
                }
                else
                {
                    r.s32(v0, 23);                                     // li v0,23
                    divide32(c, int32_t(r.u32(v1)), int32_t(r.u32(v0))); // div zero,v1,v0
                    r.u64(a0, c->hi);                                  // mfhi a0
                }
                // the record at 0x58E5B0 + 576 * index
                r.s32(v1, r.u32(a0) << 3);                             // sll v1,a0,3
                r.s32(v0, 0x590000u);                                  // lui v0,0x59
                r.s32(v1, r.u32(v1) + r.u32(a0));                      // addu v1,v1,a0
                r.s32(v0, r.u32(v0) - 6736u);                          // addiu v0,v0,-6736
                r.s32(v1, r.u32(v1) << 6);                             // sll v1,v1,6
                r.s32(v0, r.u32(v0) + r.u32(v1));                      // addu v0,v0,v1
                if (r(s3) != r(v0))                                    // beq s3,v0: the argument record is skipped
                {
                    const uint32_t record = r.u32(v0);
                    r.u64(s0, g.read<uint8_t>(record));                // lbu s0,0(v0): the slot number
                    r.s32(v0, g.read<uint32_t>(r.u32(gp) - 32252u));   // lw v0,-32252(gp): the ball
                    r.s32(v0, r.u32(s1) + r.u32(v0));                  // addu v0,s1,v0
                    c->f[1] = g.read<float>(r.u32(v0) + 1148u);        // lwc1 f1,1148(v0)
                    c->f[0] = g.read<float>(r.u32(v0) + 2940u);        // lwc1 f0,2940(v0)
                    c->f[1] = std::bit_cast<float>(uint32_t(ps2::truncToInt(c->f[1]))); // trunc.w.s f1,f1
                    c->f[0] = std::bit_cast<float>(uint32_t(ps2::truncToInt(c->f[0]))); // trunc.w.s f0,f0
                    r.s32(a1, std::bit_cast<uint32_t>(c->f[1]));       // mfc1 a1,f1
                    r.s32(a2, std::bit_cast<uint32_t>(c->f[0]));       // mfc1 a2,f0
                    r.u64(a0, r(s3));                                  // move a0,s3 (delay slot of jal)
                    PES6_CALL(0x9B33A0u, 0x9B6CF8u);                   // jal 0x9B33A0: v0 = its result

                    r.s32(v1, r.u32(s0) << 2);                         // sll v1,s0,2
                    r.s32(v1, r.u32(s3) + r.u32(v1));                  // addu v1,s3,v1
                    r.s32(v1, g.read<uint32_t>(r.u32(v1) + 344u));     // lw v1,344(v1)
                    r.u64(v0, uint64_t(r(v0)) < uint64_t(r(v1)) ? 1u : 0u); // sltu v0,v0,v1
                    if (r(v0) == 0)                                    // bnez v0 skips the rest of the slot
                    {
                        r.s32(v0, g.read<uint32_t>(r.u32(gp) - 32252u)); // lw v0,-32252(gp)
                        r.s32(v0, r.u32(s1) + r.u32(v0));              // addu v0,s1,v0
                        c->f[12] = g.read<float>(r.u32(v0) + 1148u);   // lwc1 f12,1148(v0)
                        c->f[13] = g.read<float>(r.u32(v0) + 2940u);   // lwc1 f13,2940(v0)
                        r.u64(a0, r(s3));                              // move a0,s3 (delay slot of jal)
                        PES6_CALL(0x9B3480u, 0x9B6D28u);               // jal 0x9B3480: v0 = its result

                        r.s32(v1, r.u32(s0) << 1);                     // sll v1,s0,1
                        r.u64(a0, r(v0));                              // move a0,v0
                        r.s32(v0, r.u32(s3) + r.u32(v1));              // addu v0,s3,v1
                        r.u64(a1, g.read<uint16_t>(r.u32(v0) + 296u)); // lhu a1,296(v0) (delay slot of jal)
                        PES6_CALL(0x9B30B0u, 0x9B6D3Cu);               // jal 0x9B30B0: v0 = its result
                        r.u64(v0, r(v0) & 0xFFFFu);                    // andi v0,v0,0xffff
                        r.u64(at, r.s(v0) < 32 ? 1u : 0u);             // slti at,v0,32
                        if (r(at) != 0)                                // beqz at: a nonzero at returns 1
                        {
                            r.s32(v0, 1);                              // li v0,1 (delay slot of b)
                            return frame.restoreAndReturn(0x9B6D8Cu);
                        }
                    }
                }

                // 0x9B6D64: next slot
                r.s32(s2, r.u32(s2) + 1u);                             // addiu s2,s2,1
                r.u64(v0, r.s(s2) < 2 ? 1u : 0u);                      // slti v0,s2,2
                if (r(v0) == 0)                                        // bnez: fall through to the end
                    break;
                PES6_BACK(0x9B6D6Cu, 0x9B6C80u);                       // loop back-edge
            }
            r.u64(v0, 0);                                              // move v0,zero
            return frame.restoreAndReturn(0x9B6D8Cu);
        }
        // ---------------------------------------------------------------------------------------------------------------
        // A guest call through the function table, from a routine whose flow the caller keeps. false = the callee or the
        // scheduler stopped: the caller returns Resumed at once, the original resumes at site + 8.
        bool callGuest(Guest &g, uint32_t target, uint32_t site)
        {
            auto *c = g.ctx();
            c->branch_pc = site;
            c->in_delay_slot = false;
            return g.call(target, site);
        }

        // Signed 32 x 32 product into LO and HI, the two halves sign-extended, as the R5900 mult (no destination register).
        void multiply32(R5900Context *c, int32_t lhs, int32_t rhs)
        {
            const int64_t value = int64_t(lhs) * int64_t(rhs);
            c->lo = int64_t(int32_t(value));
            c->hi = int64_t(int32_t(value >> 32));
        }

        // ---------------------------------------------------------------------------------------------------------------
        // 9F4330. Per-player cooldown byte (role inferred). Byte +81 of the player counts down while the flag 0x8000 of
        // the word +180 is set and is re-set to a third of the table byte at 0x591BE4 (the multiply by 0x55555556 and the
        // shift are the signed division by 3) when the flag is set and a scan of two table probes passes. The routine
        // then calls 0x9A18050 and 0x9A06F90 with the player and returns the low byte of the last value, or the halfword
        // at +26 when the value is 255. The branch-likely of 0x9F4350, the HI/LO of the mult and the delay-slot stores are
        // reproduced.
        Result updateCooldownByte(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            // Preconditions (plain RAM): the player record the routine reads, and the table byte.
            const uint32_t player = r.u32(a0);
            if (!Guest::isPlainRam(player, 300) || !Guest::isPlainRam(0x591BE4u, 1)) return Result::Declined;

            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter()) return Result::Declined;

            r.u64(v1, g.read<uint8_t>(player + 81u));                  // lbu v1,81(a0): the cooldown byte
            r.u64(s0, r(a0));                                          // move s0,a0 (delay slot, always runs)

            enum class Route { Common, Scan, Set };
            Route route = Route::Common;
            bool countDown = false;                                    // 0x9F43C8: the beqzl of 0x9F4350 is taken
            if (r(v1) != 0)
            {
                r.s32(v0, g.read<uint32_t>(r.u32(s0) + 180u));         // lw v0,180(s0)
                r.u64(v0, r(v0) & 0x8000u);                            // andi v0,v0,0x8000
                countDown = r(v0) == 0;                                // beqzl: taken when the flag is clear
            }

            if (countDown)
            {
                r.s32(v0, r.u32(v1) - 1u);                             // addiu v0,v1,-1 (delay slot of the beqzl)
                g.write<uint8_t>(r.u32(s0) + 81u, uint8_t(r.u32(v0))); // sb v0,81(s0) (delay slot of the jal)
                if (!callGuest(g, 0xA9BA00u, 0x9F43C8u)) return Result::Resumed;
                r.s32(at, 0x06400000u);                                // lui at,0x640
                r.u64(at, r.s(v0) < r.s(at) ? 1u : 0u);               // slt at,v0,at
                route = r(at) == 0 ? Route::Common : Route::Scan;      // beqz: 0x9F4448 or 0x9F43E0
            }
            else
            {
                // 0x9F4358: a set flag asks 0x9A9BA00 first, and the byte is then re-set when the result is small
                r.s32(v0, g.read<uint32_t>(r.u32(s0) + 180u));         // lw v0,180(s0)
                r.u64(v0, r(v0) & 0x8000u);                            // andi v0,v0,0x8000
                if (r(v0) != 0)
                {
                    r.u64(a0, r(s0));                                  // move a0,s0 (delay slot of the jal)
                    if (!callGuest(g, 0xA9BA00u, 0x9F4368u)) return Result::Resumed;
                    r.s32(at, 0x02400001u);                            // lui at,0x240 ; ori at,at,1
                    r.u64(at, r.s(v0) < r.s(at) ? 1u : 0u);           // slt at,v0,at
                    if (r(at) != 0)
                    {
                        // 0x9F4384: the byte becomes a third of the table byte at 0x591BE4
                        r.s32(v0, 0x590000u);                          // lui v0,0x59
                        r.s32(v1, 0x55550000u);                        // lui v1,0x5555
                        r.u64(a0, g.read<uint8_t>(r.u32(v0) + 7140u)); // lbu a0,7140(v0)
                        r.u64(v0, r(v1) | 0x5556u);                    // ori v0,v1,0x5556
                        multiply32(c, int32_t(r.u32(v0)), int32_t(r.u32(a0))); // mult v0,a0
                        r.s32(v1, r.u32(a0) >> 31);                    // srl v1,a0,0x1f
                        r.u64(v0, c->hi);                              // mfhi v0
                        r.s32(v0, r.u32(v0) + r.u32(v1));              // addu v0,v0,v1
                        g.write<uint8_t>(r.u32(s0) + 81u, uint8_t(r.u32(v0))); // sb v0,81(s0)
                    }
                }
                route = Route::Common;                                 // 0x9F43AC
            }

            if (route == Route::Scan)
            {
                // 0x9F43E0: two probes through 0x9B30B0, with 0x9A9C660 between them
                r.u64(a1, g.read<uint16_t>(r.u32(s0) + 268u));         // lhu a1,268(s0)
                r.u64(a0, g.read<uint16_t>(r.u32(s0) + 38u));          // lhu a0,38(s0) (delay slot of the jal)
                if (!callGuest(g, 0x9B30B0u, 0x9F43E4u)) return Result::Resumed;
                r.u64(v0, r(v0) & 0xFFFFu);                            // andi v0,v0,0xffff
                r.u64(at, r.s(v0) < 97 ? 1u : 0u);                     // slti at,v0,97
                route = Route::Common;
                if (r(at) != 0)
                {
                    r.u64(a0, r(s0));                                  // move a0,s0 (delay slot of the jal)
                    if (!callGuest(g, 0xA9C660u, 0x9F43FCu)) return Result::Resumed;
                    r.u64(a0, g.read<uint16_t>(r.u32(s0) + 38u));      // lhu a0,38(s0)
                    r.u64(a1, r(v0));                                  // move a1,v0 (delay slot of the jal)
                    if (!callGuest(g, 0x9B30B0u, 0x9F4408u)) return Result::Resumed;
                    r.u64(v0, r(v0) & 0xFFFFu);                        // andi v0,v0,0xffff
                    r.u64(at, r.s(v0) < 97 ? 1u : 0u);                 // slti at,v0,97
                    if (r(at) != 0)
                        route = Route::Set;
                }
            }

            if (route == Route::Set)
            {
                // 0x9F4420: set the flag 0x8000 in +180 (stored in the delay slot), then 0x9A18050 and 0x9A06F90
                r.s32(v0, g.read<uint32_t>(r.u32(s0) + 180u));         // lw v0,180(s0)
                r.u64(a0, r(s0));                                      // move a0,s0
                r.u64(v0, r(v0) | 0x8000u);                            // ori v0,v0,0x8000
                g.write<uint32_t>(r.u32(s0) + 180u, r.u32(v0));        // sw v0,180(s0) (delay slot of the jal)
                if (!callGuest(g, 0xA18050u, 0x9F442Cu)) return Result::Resumed;
                r.u64(a1, r(v0) & 0xFFu);                              // andi a1,v0,0xff
                r.u64(a0, r(s0));                                      // move a0,s0
                if (!callGuest(g, 0xA06F90u, 0x9F4438u)) return Result::Resumed;
                r.u64(a0, r(v0) & 0xFFu);                              // andi a0,v0,0xff (delay slot of the b)
            }
            else
            {
                // 0x9F43AC (also the 0x9F4448 entry): 0x9A18050 then 0x9A06F90 with the player
                r.u64(a0, r(s0));                                      // move a0,s0 (delay slot of the jal)
                if (!callGuest(g, 0xA18050u, 0x9F43ACu)) return Result::Resumed;
                r.u64(a1, r(v0) & 0xFFu);                              // andi a1,v0,0xff
                r.u64(a0, r(s0));                                      // move a0,s0 (delay slot of the jal)
                if (!callGuest(g, 0xA06F90u, 0x9F43B8u)) return Result::Resumed;
                r.u64(a0, r(v0) & 0xFFu);                              // andi a0,v0,0xff (delay slot of the b)
            }

            // 0x9F4460: a result of 255 stays 255 only while the halfword at +26 is 255 too
            r.s32(v1, 255);                                            // li v1,255
            if (r(a0) != r(v1))                                        // bne: 0x9F4480
            {
                r.u64(v0, r(a0));                                      // move v0,a0
            }
            else
            {
                r.u64(v0, g.read<uint16_t>(r.u32(s0) + 26u));          // lhu v0,26(s0)
                if (r(v0) == r(v1))                                    // beq: 0x9F4480
                    r.u64(v0, r(a0));                                  // move v0,a0
            }
            return frame.restoreAndReturn(0x9F448Cu);
        }
        // ---------------------------------------------------------------------------------------------------------------
        // BA1DF0. Target point stepper (role inferred). a0 is an object whose floats +108 (X) and +112 (Z) are a target
        // point; a1 is a 16-bit value returned when nothing changes. When the object's byte at 0 equals the byte at
        // 0x591E4D the routine returns a1. Otherwise the byte at 0x591F24 = 1 sends it through 0xBAB6B0 (a nonzero result
        // returns a1). Then the target (truncated to integers) is measured by 0x9B33A0: a result below 0x64000 keeps the
        // target and goes to 0x96BF00, and maybe 0x9B3480 (the low 16 bits of its result are then the return value);
        // otherwise the target is moved by 640 units from the record's floats +224 and +232 (through 0xBBB990 and
        // 0xBBB9C0) and the routine loops back to the measurement. The two backward branches are checkpoints.
        Result stepTargetPoint(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            // Preconditions (plain RAM): the object's fields (0..236) and the two table bytes.
            if (!Guest::isPlainRam(r.u32(a0), 240) || !Guest::isPlainRam(0x591E4Du, 1) || !Guest::isPlainRam(0x591F24u, 1))
                return Result::Declined;

            Frame frame{g, 80, 64, 3, 2};
            if (!frame.enter()) return Result::Declined;

            r.s32(v0, 0x590000u);                                      // lui v0,0x59
            r.u64(s2, r(a0));                                          // move s2,a0
            r.u64(s1, r(a1));                                          // move s1,a1
            r.u64(v1, g.read<uint8_t>(r.u32(s2)));                     // lbu v1,0(a0)
            r.u64(v0, g.read<uint8_t>(r.u32(v0) + 7757u));             // lbu v0,7757(v0)
            r.u64(s0, r(s1) & 0xFFFFu);                                // andi s0,s1,0xffff (delay slot, always runs)
            if (r(v1) == r(v0))                                        // beq: 0xBA1EB8, the result is s1
            {
                r.u64(v0, r(s1));                                      // move v0,s1
                return frame.restoreAndReturn(0xBA1F2Cu);
            }

            r.s32(v0, 0x590000u);                                      // lui v0,0x59
            r.s32(v1, 1);                                              // li v1,1
            r.u64(v0, g.read<uint8_t>(r.u32(v0) + 7972u));             // lbu v0,7972(v0)
            if (r(v0) == r(v1))                                        // beq v0,v1: the call to 0xBAB6B0
            {
                if (!callGuest(g, 0xBAB6B0u, 0xBA1E44u)) return Result::Resumed; // jal (delay slot: nop)
                if (r(v0) != 0)                                        // beqz: a nonzero result returns s1
                {
                    r.u64(v0, r(s1));                                  // move v0,s1 (delay slot of the b)
                    return frame.restoreAndReturn(0xBA1F2Cu);
                }
            }
            c->f[20] = g.read<float>(r.u32(s2) + 108u);                // lwc1 f20,108(s2)

            // 0xBA1E60: the target as integers, measured through 0x9B33A0
            c->f[21] = g.read<float>(r.u32(s2) + 112u);                // lwc1 f21,112(s2)
            c->f[0] = std::bit_cast<float>(uint32_t(ps2::truncToInt(c->f[20]))); // trunc.w.s f0,f20
            r.s32(a1, std::bit_cast<uint32_t>(c->f[0]));               // mfc1 a1,f0
            c->f[0] = std::bit_cast<float>(uint32_t(ps2::truncToInt(c->f[21]))); // trunc.w.s f0,f21
            r.s32(a2, std::bit_cast<uint32_t>(c->f[0]));               // mfc1 a2,f0
            r.u64(a0, r(s2));                                          // move a0,s2 (delay slot of the jal)
            if (!callGuest(g, 0x9B33A0u, 0xBA1E74u)) return Result::Resumed;

            r.s32(v0, r.u32(v0));                                      // dsll32/dsra32: the sign-extended low word
            r.s32(at, 0x00064000u);                                    // lui at,6 ; ori at,at,0x4000
            r.u64(at, uint64_t(r(v0)) < uint64_t(r(at)) ? 1u : 0u);    // sltu at,v0,at
            if (r(at) == 0)                                            // beqzl taken: its delay slot runs
            {
                r.u64(a0, r(s1));                                      // move a0,s1 (delay slot)
                // 0xBA1EC0: the target moves 640 units from the record's +224 float (0xBBB990, 0xBBB9C0)
                r.s32(a1, 640u);                                       // li a1,640 (delay slot of the jal)
                if (!callGuest(g, 0xBBB990u, 0xBA1EC0u)) return Result::Resumed;
                c->f[1] = std::bit_cast<float>(r.u32(v0));             // mtc1 v0,f1
                r.u64(a0, r(s1));                                      // move a0,s1
                c->f[0] = g.read<float>(r.u32(s2) + 224u);             // lwc1 f0,224(s2)
                r.s32(a1, 640u);                                       // li a1,640
                c->f[1] = ps2::fromInt(int32_t(std::bit_cast<uint32_t>(c->f[1]))); // cvt.s.w f1,f1
                c->f[0] = ps2::add(c->f[0], c->f[1]);                  // add.s f0,f0,f1
                g.write<float>(r.u32(s2) + 108u, c->f[0]);             // swc1 f0,108(s2) (delay slot of the jal)
                if (!callGuest(g, 0xBBB9C0u, 0xBA1EE0u)) return Result::Resumed;
                c->f[1] = std::bit_cast<float>(r.u32(v0));             // mtc1 v0,f1
                c->f[0] = g.read<float>(r.u32(s2) + 232u);             // lwc1 f0,232(s2)
                c->f[1] = ps2::fromInt(int32_t(std::bit_cast<uint32_t>(c->f[1]))); // cvt.s.w f1,f1
                c->f[0] = ps2::add(c->f[0], c->f[1]);                  // add.s f0,f0,f1
                g.write<float>(r.u32(s2) + 112u, c->f[0]);             // swc1 f0,112(s2) (delay slot of the b)
                c->branch_pc = 0xBA1EF8u;                              // b 0xBA1E98: a backward branch
                c->in_delay_slot = false;
                if (g.backEdge(0xBA1E98u)) return Result::Resumed;
            }

            // 0xBA1E98: the call to 0x96BF00 with the object
            r.u64(a0, r(s2));                                          // move a0,s2 (delay slot of the jal)
            if (!callGuest(g, 0x96BF00u, 0xBA1E98u)) return Result::Resumed;
            if (r(v0) != 0)                                            // bnezl: taken runs the delay slot
            {
                c->f[12] = g.read<float>(r.u32(s2) + 108u);            // lwc1 f12,108(s2) (delay slot)
                c->f[13] = g.read<float>(r.u32(s2) + 112u);            // lwc1 f13,112(s2) (0xBA1F00)
                r.u64(a0, r(s2));                                      // move a0,s2 (delay slot of the jal)
                if (!callGuest(g, 0x9B3480u, 0xBA1F04u)) return Result::Resumed;
                r.u64(s0, r(v0) & 0xFFFFu);                            // andi s0,v0,0xffff (delay slot of the b)
                c->branch_pc = 0xBA1F0Cu;                              // b 0xBA1EA8: a backward branch
                c->in_delay_slot = false;
                if (g.backEdge(0xBA1EA8u)) return Result::Resumed;
            }

            // 0xBA1EA8: store the target, return s0
            g.write<float>(r.u32(s2) + 108u, c->f[20]);                // swc1 f20,108(s2)
            r.u64(v0, r(s0));                                          // move v0,s0
            g.write<float>(r.u32(s2) + 112u, c->f[21]);                // swc1 f21,112(s2) (delay slot of the b)
            return frame.restoreAndReturn(0xBA1F2Cu);
        }
        // ---------------------------------------------------------------------------------------------------------------
        // B84BA0. Contact-state refresh for a holder of two records (role inferred). The holder (a0) has the entity at +0
        // and a second record at +4; the routine calls four helpers (0xBF6270, 0xB2A420, 0xB84FD0, 0xB35E10 for the float
        // at sp+44), then a float test on the entity's +224 (with the sp+44 float) decides whether 0xBD3BA0 runs; it then
        // calls 0xBD3CF0 and branches on the second record's bytes +18 and +12. The result depends on those bytes: a
        // 5 clears the entity's +22 byte and +24 halfword, a 4 with a 1 may increment the byte +80 (bounded by half of
        // the table byte at 0x591BE4) and call 0xBD3BE0, anything else calls 0xB84E00 and 0xBD3BE0. The backward branch
        // of the 5 path is a checkpoint.
        Result refreshContactState(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            // Preconditions (plain RAM): the holder, and the entity and second record it points at on entry.
            if (!Guest::isPlainRam(r.u32(a0), 8))
                return Result::Declined;

            Frame frame{g, 48, 16, 1, 0};
            if (!frame.enter()) return Result::Declined;
            const uint32_t sp = g.sp();

            r.u64(s0, r(a0));                                          // move s0,a0 (delay slot of the jal)
            if (!callGuest(g, 0xBF6270u, 0xB84BACu)) return Result::Resumed;
            r.u64(a0, r(v0));                                          // move a0,v0 (delay slot of the jal)
            if (!callGuest(g, 0xB2A420u, 0xB84BB4u)) return Result::Resumed;
            r.u64(a0, r(s0));                                          // move a0,s0 (delay slot of the jal)
            if (!callGuest(g, 0xB84FD0u, 0xB84BBCu)) return Result::Resumed;
            r.u64(a0, r(s0));                                          // move a0,s0
            r.s32(a1, sp + 44u);                                       // addiu a1,sp,44
            r.s32(a2, sp + 40u);                                       // addiu a2,sp,40 (delay slot of the jal)
            if (!callGuest(g, 0xB35E10u, 0xB84BCCu)) return Result::Resumed;

            // the test: (sp+44 float) * entity +224 <= 0 skips 0xBD3BA0
            r.s32(v0, g.read<uint32_t>(r.u32(s0)));                    // lw v0,0(s0): the entity
            c->f[2] = g.read<float>(sp + 44u);                         // lwc1 f2,44(sp)
            c->f[0] = std::bit_cast<float>(0u);                        // mtc1 zero,f0
            c->f[1] = g.read<float>(r.u32(v0) + 224u);                 // lwc1 f1,224(v0)
            c->f[1] = ps2::mul(c->f[2], c->f[1]);                      // mul.s f1,f2,f1
            if (!r.compare(c->f[1] <= c->f[0]))                        // c.le.s f1,f0 ; bc1t: taken skips the call
            {
                r.u64(a0, r(s0));                                      // move a0,s0
                r.u64(a1, 0);                                          // move a1,zero
                r.s32(a2, 1);                                          // li a2,1 (delay slot of the jal)
                if (!callGuest(g, 0xBD3BA0u, 0xB84BFCu)) return Result::Resumed;
            }

            // 0xB84C04: the entity's float +108/+112 go to 0xBD3CF0, then the second record decides
            r.s32(v0, g.read<uint32_t>(r.u32(s0)));                    // lw v0,0(s0)
            c->f[12] = g.read<float>(r.u32(v0) + 108u);                // lwc1 f12,108(v0)
            c->f[13] = g.read<float>(r.u32(v0) + 112u);                // lwc1 f13,112(v0)
            r.u64(a0, r(s0));                                          // move a0,s0 (delay slot of the jal)
            if (!callGuest(g, 0xBD3CF0u, 0xB84C10u)) return Result::Resumed;
            r.s32(a0, g.read<uint32_t>(r.u32(s0) + 4u));               // lw a0,4(s0): the second record
            r.s32(v1, 5);                                              // li v1,5
            r.u64(a1, g.read<uint8_t>(r.u32(a0) + 18u));               // lbu a1,18(a0)
            if (r(a1) == r(v1))                                        // beq a1,v1: the 5 path
            {
                // 0xB84CBC: clear the entity's +22 byte and +24 halfword, then the shared exit
                r.s32(v1, g.read<uint32_t>(r.u32(s0)));                // lw v1,0(s0)
                g.write<uint8_t>(r.u32(v1) + 22u, 0);                  // sb zero,22(v1)
                r.s32(v1, g.read<uint32_t>(r.u32(s0)));                // lw v1,0(s0)
                g.write<uint16_t>(r.u32(v1) + 24u, 0);                 // sh zero,24(v1) (delay slot of the b)
                c->branch_pc = 0xB84CC8u;                              // b 0xB84CB4: a backward branch
                c->in_delay_slot = false;
                if (g.backEdge(0xB84CB4u)) return Result::Resumed;
                // 0xB84CB4: b 0xB84CF0, the exit
                return frame.restoreAndReturn(0xB84CF4u);
            }

            r.u64(a0, g.read<uint8_t>(r.u32(a0) + 12u));               // lbu a0,12(a0)
            r.s32(v1, 1);                                              // li v1,1
            if (r(a0) != r(v1))                                        // bne a0,v1: 0xB84CD0
            {
                // 0xB84CD0: 0xB84E00 on the holder, then 0xBD3BE0 with the low byte of its result
                r.u64(a0, r(s0));                                      // move a0,s0 (delay slot of the jal)
                if (!callGuest(g, 0xB84E00u, 0xB84CD0u)) return Result::Resumed;
                r.u64(a0, r(s0));                                      // move a0,s0
                r.u64(a1, r(v0) & 0xFFu);                              // andi a1,v0,0xff (delay slot of the jal)
                if (!callGuest(g, 0xBD3BE0u, 0xB84CDCu)) return Result::Resumed;
                c->branch_pc = 0xB84CE4u;                              // b 0xB84CB4: a backward branch
                c->in_delay_slot = false;
                if (g.backEdge(0xB84CB4u)) return Result::Resumed;
                return frame.restoreAndReturn(0xB84CF4u);
            }

            r.s32(v1, 4);                                              // li v1,4
            if (r(a1) != r(v1))                                        // bne a1,v1: the epilogue
                return frame.restoreAndReturn(0xB84CF4u);

            // 0xB84C48: the entity's +108/+112 truncated, the distance through 0x9B33A0
            r.s32(a0, g.read<uint32_t>(r.u32(s0)));                    // lw a0,0(s0)
            c->f[1] = g.read<float>(r.u32(a0) + 108u);                 // lwc1 f1,108(a0)
            c->f[0] = g.read<float>(r.u32(a0) + 112u);                 // lwc1 f0,112(a0)
            c->f[1] = std::bit_cast<float>(uint32_t(ps2::truncToInt(c->f[1]))); // trunc.w.s f1,f1
            c->f[0] = std::bit_cast<float>(uint32_t(ps2::truncToInt(c->f[0]))); // trunc.w.s f0,f0
            r.s32(a1, std::bit_cast<uint32_t>(c->f[1]));               // mfc1 a1,f1
            r.s32(a2, std::bit_cast<uint32_t>(c->f[0]));               // mfc1 a2,f0
            if (!callGuest(g, 0x9B33A0u, 0xB84C64u)) return Result::Resumed;
            r.s32(at, 0x03840001u);                                    // lui at,0x384 ; ori at,at,1
            r.u64(at, uint64_t(r(v0)) < uint64_t(r(at)) ? 1u : 0u);    // sltu at,v0,at
            if (r(at) != 0)                                            // bnez: the epilogue
                return frame.restoreAndReturn(0xB84CF4u);

            // the entity's +80 byte counts up, while below half the table byte at 0x591BE4 (signed)
            r.s32(a2, g.read<uint32_t>(r.u32(s0)));                    // lw a2,0(s0)
            r.s32(v1, 0x590000u);                                      // lui v1,0x59
            r.u64(a1, g.read<uint8_t>(r.u32(a2) + 80u));               // lbu a1,80(a2)
            r.s32(a0, r.u32(a1) + 1u);                                 // addiu a0,a1,1
            g.write<uint8_t>(r.u32(a2) + 80u, uint8_t(r.u32(a0)));     // sb a0,80(a2)
            r.u64(v1, g.read<uint8_t>(r.u32(v1) + 7140u));             // lbu v1,7140(v1)
            r.s32(v1, r.u32(v1) << 1);                                 // sll v1,v1,1
            r.u64(at, r.s(v1) < int64_t(r(a1)) ? 1u : 0u);             // slt at,v1,a1
            if (r(at) == 0)                                            // beqz: the epilogue
                return frame.restoreAndReturn(0xB84CF4u);
            r.u64(a0, r(s0));                                          // move a0,s0
            r.s32(a1, 2);                                              // li a1,2 (delay slot of the jal)
            if (!callGuest(g, 0xBD3BE0u, 0xB84CACu)) return Result::Resumed;
            return frame.restoreAndReturn(0xB84CF4u);                  // b 0xB84CF0
        }
        // ---------------------------------------------------------------------------------------------------------------
        // BFB240. Best-slot scan over the match records (role inferred). After 0xBF6800 (whose nonzero result enables the
        // scan), a record index is taken from the byte at 0x591E19 (255 = index 1) modulo 23 by a division by s5 = 23;
        // the record at 0x58E5B0 + 576*index is compared, in its words +344, for a run of 11 slots from a1 (a1 = the low
        // byte returned by 0xAFBAB0 for the slot, excluding the current one): the smallest unsigned word is kept as s4 with
        // its slot as s3, and s5 takes that slot at exit. Then the table byte at 0x591C09 selects between the call to
        // 0xB29C50 (a loop back-edge when nonzero) and the final call to 0xC01540 with (s1, s0, s5, s4, s2). The routine
        // returns s1. HI/LO of the division are reproduced.
        Result scanRecordsForBestSlot(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            // Preconditions (plain RAM): the record table and the two selector bytes.
            if (!Guest::isPlainRam(0x58E5B0u, 576u * 23u) || !Guest::isPlainRam(0x591E19u, 1) || !Guest::isPlainRam(0x591C09u, 1))
                return Result::Declined;

            Frame frame{g, 112, 96, 6, 0};
            if (!frame.enter()) return Result::Declined;

            r.s32(s4, 12);                                             // li s4,12 (delay-free: set before the call)
            r.s32(s2, 6);                                              // li s2,6
            r.s32(s1, 46);                                             // li s1,46
            r.s32(s0, 23);                                             // li s0,23
            r.u64(s5, r(s0));                                          // move s5,s0 (delay slot of the jal)
            if (!callGuest(g, 0xBF6800u, 0xBFB270u)) return Result::Resumed;

            if (r(v0) != 0)                                            // beqz v0: 0xBFB32C skips the scan
            {
                r.s32(v0, 0x590000u);                                  // lui v0,0x59
                r.s32(s1, 5);                                          // li s1,5
                r.u64(s0, g.read<uint8_t>(r.u32(v0) + 7705u));         // lbu s0,7705(v0): the selector
                r.s32(v0, 255);                                        // li v0,255
                r.s32(s4, -1);                                         // li s4,-1 (delay slot of the beq, always runs)
                if (r(s0) == r(v0))                                    // beq s0,v0: index 1
                {
                    r.s32(a0, 1);                                      // li a0,1
                }
                else
                {
                    r.u64(v0, r(s5));                                  // move v0,s5
                    divide32(c, int32_t(r.u32(s0)), int32_t(r.u32(v0))); // div zero,s0,v0
                    r.u64(a0, c->hi);                                  // mfhi a0 (delay slot of the b)
                }
                // the record: 0x58E5B0 + 576 * index
                r.s32(v1, r.u32(a0) << 3);                             // sll v1,a0,3
                r.s32(v0, 0x590000u);                                  // lui v0,0x59
                r.s32(v1, r.u32(v1) + r.u32(a0));                      // addu v1,v1,a0
                r.s32(v0, r.u32(v0) - 6736u);                          // addiu v0,v0,-6736
                r.s32(v1, r.u32(v1) << 6);                             // sll v1,v1,6
                r.u64(a0, r(s0) & 0xFFu);                              // andi a0,s0,0xff
                r.s32(s2, r.u32(v0) + r.u32(v1));                      // addu s2,v0,v1 (delay slot of the jal)
                if (!callGuest(g, 0xAFBAB0u, 0xBFB2C8u)) return Result::Resumed;
                r.u64(a1, r(v0) & 0xFFu);                              // andi a1,v0,0xff
                r.s32(v1, r.u32(a1) + 11u);                            // addiu v1,a1,11
                r.u64(at, r.s(a1) < r.s(v1) ? 1u : 0u);               // slt at,a1,v1
                if (r(at) != 0)                                        // beqz at: 0xBFB320 when zero
                {
                    r.s32(v0, r.u32(a1) << 2);                         // sll v0,a1,2
                    r.s32(a0, r.u32(s2) + r.u32(v0));                  // addu a0,s2,v0
                    for (;;) // loop head 0xBFB2EC
                    {
                        if (r(a1) != r(s0))                            // beq a1,s0: the selector's own slot is skipped
                        {
                            r.s32(v0, g.read<uint32_t>(r.u32(a0) + 344u)); // lw v0,344(a0)
                            r.u64(at, uint64_t(r(v0)) < uint64_t(r(s4)) ? 1u : 0u); // sltu at,v0,s4
                            if (r(at) != 0)                            // beqz at: a larger word is not kept
                            {
                                r.u64(s4, r(v0));                      // move s4,v0
                                r.u64(s3, r(a1) & 0xFFu);              // andi s3,a1,0xff
                            }
                        }
                        // 0xBFB310
                        r.s32(a1, r.u32(a1) + 1u);                     // addiu a1,a1,1
                        r.u64(v0, r.s(a1) < r.s(v1) ? 1u : 0u);       // slt v0,a1,v1
                        r.s32(a0, r.u32(a0) + 4u);                     // addiu a0,a0,4 (delay slot, always runs)
                        if (r(v0) == 0)                                // bnez: fall through to the exit of the scan
                            break;
                        PES6_BACK(0xBFB318u, 0xBFB2ECu);               // loop back-edge
                    }
                }
                // 0xBFB320: the chosen slot
                r.u64(s5, r(s3) & 0xFFu);                              // andi s5,s3,0xff
                r.s32(s4, 12);                                         // li s4,12
                r.s32(s2, 6);                                          // li s2,6
            }

            // 0xBFB32C: the table byte 5 calls 0xB29C50 (a loop while it returns nonzero), else nothing
            r.s32(v0, 0x590000u);                                      // lui v0,0x59
            r.s32(v1, 5);                                              // li v1,5
            r.u64(v0, g.read<uint8_t>(r.u32(v0) + 7177u));             // lbu v0,7177(v0)
            bool atLoopHead = false;                                   // the at of 0xBFB344 is ready
            if (r(v0) == r(v1))                                        // beq v0,v1: 0xBFB36C
            {
                if (!callGuest(g, 0xB29C50u, 0xBFB36Cu)) return Result::Resumed;
                if (r(v0) != 0)                                        // beqz: zero exits to 0xBFB364
                {
                    r.u64(at, r.s(s1) < 46 ? 1u : 0u);                // slti at,s1,46 (delay slot of the b)
                    c->branch_pc = 0xBFB37Cu;                          // b 0xBFB344: a backward branch
                    c->in_delay_slot = false;
                    if (g.backEdge(0xBFB344u)) return Result::Resumed;
                    atLoopHead = true;
                }
            }
            else
            {
                r.u64(at, r.s(s1) < 46 ? 1u : 0u);                    // slti at,s1,46 (0xBFB340)
                atLoopHead = true;
            }
            if (atLoopHead && r(at) != 0)                             // 0xBFB344: beqz at exits when zero
            {
                r.u64(a1, r(s0));                                      // move a1,s0
                r.u64(a2, r(s5));                                      // move a2,s5
                r.u64(a3, r(s4));                                      // move a3,s4
                r.u64(t0, r(s2));                                      // move t0,s2
                r.u64(a0, r(s1));                                      // move a0,s1 (delay slot of the jal)
                if (!callGuest(g, 0xC01540u, 0xBFB35Cu)) return Result::Resumed;
            }

            // 0xBFB364: return s1
            r.u64(v0, r(s1));                                          // move v0,s1
            return frame.restoreAndReturn(0xBFB3A0u);
        }
#undef PES6_CALL
#undef PES6_BACK
    }

    void addW24Rewrites()
    {
        // wholeRam: the check compares all RAM at every call (for writes through pointers taken from the arguments or
        // from structures, and for functions with guest calls); the leaf that writes only its globals declares them.
        auto game = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns, uint32_t stackBytes,
                       std::vector<Region> writes, bool wholeRam = true) {
            Rewrite r{.name = name, .group = "w24", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = stackBytes, .returns = returns, .writes = std::move(writes)};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = wholeRam;
            add(r);
        };
        game("Pes6Ai_ClassifyDefensiveBallZone", 0xA2D930, classifyDefensiveBallZone, 1u << v0, 4096, {});
        game("Pes6Match_ProbeTwoSlotsByDistance", 0x9B6C40, probeTwoSlots, 1u << v0, 4096, {});
        game("Pes6Player_UpdateCooldownByte", 0x9F4330, updateCooldownByte, 1u << v0, 4096, {});
        game("Pes6Ai_StepTargetPoint", 0xBA1DF0, stepTargetPoint, 1u << v0, 4096, {});
        game("Pes6Player_RefreshContactState", 0xB84BA0, refreshContactState, 0, 4096, {});
        game("Pes6Match_PickBestRecordSlot", 0xBFB240, scanRecordsForBestSlot, 1u << v0, 4096, {});
        game("Pes6Match_TrackBucketMinima", 0xBBD840, trackBucketMinima, 0, 0, {{0xCBD250u, 12u}}, false);
    }
}
