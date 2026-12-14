// Group h2 (overlay "game"): the player's planar distance to a point (9B33A0), the play reference point for the team's
// positioning (98EAD0), and the pad-cursor hold counters (BBB4F0). Hex offsets. Every register write follows the
// original instruction by instruction: 32-bit results are sign-extended into the low 64 bits and the high 64 bits of
// a GPR are kept, as SET_GPR_S32 does; branch delay slots run where the original runs them.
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

        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
        };

        // The stack frame of a function that makes guest calls: the saves are written at entry (as the original does
        // before its first call), the restore happens only on return. A scheduler stop leaves the frame live.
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

        // A guest call as JAL at `site` (the delay slot has already run); a stop returns the caller at once.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)

        // 9B33A0. Pes6Player_PlanarDistanceSqToPoint(player a0, x a1, z a2). The player's planar position (+E0 x, +E8 z,
        // in pitch units) against the point (integers in a1, a2); the offsets are truncated to integers first.
        // Leaves v0 = dx, v1 = dz as its last steps, then the squared distance: mult v0,v0 (3-operand form, v0 = dx*dx)
        // and maddu v0,v1,v1 in the delay slot of the return, so v0 = low 32 bits of dx*dx + dz*dz (unsigned dz words),
        // and LO:HI = the same 64-bit sum. A leaf: no stack, no guest calls.
        Result planarDistanceSqToPoint(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            // mtc1 a1,f1 / mtc1 a2,f0: the point's coordinates as integer bit patterns
            c->f[1] = std::bit_cast<float>(r.u32(a1));
            c->f[0] = std::bit_cast<float>(r.u32(a2));
            c->f[2] = ps2::fromInt(int32_t(r.u32(a1))); // cvt.s.w f2,f1
            const uint32_t player = r.u32(a0);
            c->f[3] = g.read<float>(player + 0xE0);     // lwc1 f3: player x
            c->f[0] = ps2::fromInt(int32_t(r.u32(a2))); // cvt.s.w f0,f0
            c->f[1] = g.read<float>(player + 0xE8);     // lwc1 f1: player z
            c->f[2] = ps2::sub(c->f[3], c->f[2]);       // dx = x - point.x
            c->f[0] = ps2::sub(c->f[1], c->f[0]);       // dz = z - point.z
            c->f[1] = std::bit_cast<float>(uint32_t(ps2::truncToInt(c->f[2]))); // trunc.w.s f1,f2
            c->f[0] = std::bit_cast<float>(uint32_t(ps2::truncToInt(c->f[0]))); // trunc.w.s f0,f0
            r.s32(v0, std::bit_cast<uint32_t>(c->f[1])); // mfc1 v0,f1: dx
            r.s32(v1, std::bit_cast<uint32_t>(c->f[0])); // mfc1 v1,f0: dz

            // mult v0,v0,v0 (rd = v0): the signed product into LO:HI, v0 = its low word
            const int64_t square = int64_t(int32_t(r.u32(v0))) * int64_t(int32_t(r.u32(v0)));
            c->lo = uint64_t(int64_t(int32_t(square)));
            c->hi = uint64_t(int64_t(int32_t(square >> 32)));
            r.s32(v0, uint32_t(square));

            // delay slot of jr ra: maddu v0,v1,v1 (unsigned dz*dz added to HI:LO)
            const uint64_t sum = Ps2HiLoToU64(c->hi, c->lo) + uint64_t(r.u32(v1)) * uint64_t(r.u32(v1));
            c->lo = Ps2SignExt32ToU64(uint32_t(sum));
            c->hi = Ps2SignExt32ToU64(uint32_t(sum >> 32));
            r.s32(v0, uint32_t(sum));

            c->branch_pc = 0x9B33DC;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // 98EAD0. Pes6Ai_GetPlayReferencePoint(player a0, float *x a1, float *z a2): where the team's positioning
        // refers to, written to x and z. Restart types 1, 2, 3 and 6 (Pes6Match_IsRestartType1236) take the restart's
        // own point through 0xB798F0 with the side byte at 0x591E4D. Otherwise, with the ball in action 1 (the player
        // stands for the team's own goal line: a base at 0x591F1C/20 shifted by 1536 per goal direction, or the plain
        // base when the team flag at 0x591E67+team is not 1); with the play coordinates not stored (0x591F38 = 32767),
        // the ball's predicted path at the current play index (ball +0x47C/+0xB7C); else the stored play point
        // 0x591F38/3C. The player's goal direction is at +0x14 (int16), its team at +0x12.
        Result playReferencePoint(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 64, 48, 3, 0};
            if (!frame.enter()) return Result::Declined;
            // move s2,a0 / move s1,a1 / move s0,a2 (the first two as sq saves above; s0 set in the delay slot)
            r.u64(s2, r(a0));
            r.u64(s1, r(a1));
            r.u64(s0, r(a2));
            // jal Pes6Match_IsRestartType1236: its own arguments are the ones we were given
            PES6_CALL(0xB79380, 0x98EAEC);
            if (r(v0) != 0)
                goto restartPoint;

            {
                // lh v1,20(s2): the goal direction (+1 / -1), as float in f0 and f3
                r.s32(v1, uint32_t(int32_t(g.read<int16_t>(r.u32(s2) + 0x14))));
                c->f[0] = std::bit_cast<float>(r.u32(v1)); // mtc1 v1,f0
                r.s32(a1, 1);
                r.s32(a2, g.read<uint32_t>(r.u32(gp) - 0x7DFC)); // ball pointer (gp-32252)
                c->f[3] = ps2::fromInt(int32_t(std::bit_cast<uint32_t>(c->f[0]))); // cvt.s.w f3,f0
                // lhu v1,132(a2): the ball's action (+0x84)
                r.s32(v1, g.read<uint16_t>(r.u32(a2) + 0x84));
                if (r(v1) != r(a1))
                    goto ballNotActionOne;

                // Ball action 1: team flag at 0x591E67 + team
                r.s32(a0, g.read<uint8_t>(r.u32(s2) + 0x12));
                r.s32(v1, 0x00590000u + 0x1E67u);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v1, g.read<uint8_t>(r.u32(v1)));
                if (r(v1) != r(a1))
                    goto teamFlagNotOne;

                r.s32(a0, 0x00590000u);
                r.s32(v1, 0x44C00000u); // 1536.0f
                c->f[1] = g.read<float>(r.u32(a0) + 0x1F1C); // lwc1 f1: base x (int)
                c->f[2] = std::bit_cast<float>(r.u32(v1));    // mtc1 v1,f2
                c->f[0] = std::bit_cast<float>(0u);           // mtc1 zero,f0
                r.s32(v1, 0x00590000u);
                c->f[1] = ps2::fromInt(int32_t(std::bit_cast<uint32_t>(c->f[1]))); // cvt.s.w f1,f1
                c->f_acc = ps2::add(c->f[0], c->f[1]);                              // adda.s f0,f1
                c->f[0] = ps2::sub(c->f_acc, ps2::mul(c->f[2], c->f[3]));           // msub.s f0,f2,f3: x - 1536*dir
                g.write<float>(r.u32(s1), c->f[0]);                                 // swc1 f0,0(s1)
                c->f[0] = g.read<float>(r.u32(v1) + 0x1F20);                        // base z (int)
                c->f[0] = ps2::fromInt(int32_t(std::bit_cast<uint32_t>(c->f[0])));
                g.write<float>(r.u32(s0), c->f[0]);                                 // delay slot swc1 f0,0(s0)
                goto finishReference;
            }

        teamFlagNotOne:
            {
                // Ball action 1, team flag not 1: the plain base point, no shift
                r.s32(a0, 0x00590000u);
                r.s32(v1, 0x00590000u);
                c->f[0] = g.read<float>(r.u32(a0) + 0x1F1C);
                c->f[0] = ps2::fromInt(int32_t(std::bit_cast<uint32_t>(c->f[0])));
                g.write<float>(r.u32(s1), c->f[0]);
                c->f[0] = g.read<float>(r.u32(v1) + 0x1F20);
                c->f[0] = ps2::fromInt(int32_t(std::bit_cast<uint32_t>(c->f[0])));
                g.write<float>(r.u32(s0), c->f[0]);
                goto finishReference;
            }

        ballNotActionOne:
            {
                // v1 = stored play point x (0x591F38); 32767 = none: use the ball's predicted path
                r.s32(v1, 0x00590000u);
                r.s32(a0, 32767);
                r.s32(v1, g.read<uint32_t>(r.u32(v1) + 0x1F38));
                if (r(v1) == r(a0))
                    goto predictedPath;
                c->f[0] = std::bit_cast<float>(r.u32(v1));
                c->f[0] = ps2::fromInt(int32_t(std::bit_cast<uint32_t>(c->f[0])));
                r.s32(v1, 0x00590000u);
                g.write<float>(r.u32(s1), c->f[0]);
                c->f[0] = g.read<float>(r.u32(v1) + 0x1F3C);
                c->f[0] = ps2::fromInt(int32_t(std::bit_cast<uint32_t>(c->f[0])));
                g.write<float>(r.u32(s0), c->f[0]);
                goto finishReference;
            }

        predictedPath:
            {
                // the ball's predicted path at the play index (byte 0x5926E6): ball +0x47C[i] and +0xB7C[i]
                r.s32(a0, 0x00590000u);
                r.s32(v1, 0x00590000u);
                r.s32(a0, g.read<uint8_t>(r.u32(a0) + 0x26E6));
                r.s32(a0, r.u32(a0) << 2);
                r.s32(a0, r.u32(a0) + r.u32(a2));
                c->f[0] = g.read<float>(r.u32(a0) + 0x47C);
                g.write<float>(r.u32(s1), c->f[0]);
                r.s32(v1, g.read<uint8_t>(r.u32(v1) + 0x26E6));
                r.s32(v1, r.u32(v1) << 2);
                r.s32(a0, g.read<uint32_t>(r.u32(gp) - 0x7DFC));
                r.s32(v1, r.u32(v1) + r.u32(a0));
                c->f[0] = g.read<float>(r.u32(v1) + 0xB7C);
                g.write<float>(r.u32(s0), c->f[0]);
                // 0x98EC18: b 0x98EBC4 is a backward branch (32 cycles, a checkpoint) to the shared exit trampoline
                c->branch_pc = 0x98EC18;
                c->in_delay_slot = false;
                if (g.backEdge(0x98EBC4))
                    return Result::Resumed;
                goto finishReference;
            }

        restartPoint:
            {
                // restart types 1, 2, 3, 6: 0xB798F0 (x, z, side byte at 0x591E4D)
                r.s32(v0, 0x00590000u);
                r.u64(a0, r(s1));
                r.s32(a2, g.read<uint8_t>(r.u32(v0) + 0x1E4D));
                r.u64(a1, r(s0));
                PES6_CALL(0xB798F0, 0x98EBD8);
                // 0x98EBE0: b 0x98EBC4, backward as well
                c->branch_pc = 0x98EBE0;
                c->in_delay_slot = false;
                if (g.backEdge(0x98EBC4))
                    return Result::Resumed;
                goto finishReference;
            }

        finishReference:
            return frame.restoreAndReturn(0x98EC2C);
        }

// a backward branch of the original where it can stop (taken): the cycles so far are charged, then a checkpoint
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        // BBB4F0. Pes6Match_UpdateCursorHoldCounters(player a0): the single-player pad cursors (mode < 2, pad not 8)
        // read the player under them. Step 1 copies those ids into an 8-byte list on the stack (255 for the others).
        // Step 2, for each cursor: the player is a candidate when he is not the ball owner or the feet owner, his team
        // flag (0x591E67+team) and side bytes are clear, he is the one under this cursor, his squad record byte
        // (team stride 0x6900, slot stride 840, +248) is clear, he is not 255 in the class byte, and his info record is
        // active (+0x2C). A candidate counts its hold counter (+0x214) up to 3 and then to 160 at the byte +0x21F, which
        // runs down once per tick; a player that is not a candidate, but is not in the list of the other cursors either,
        // has both counters cleared. The word at +0xB4 with bit 0x200 and the table at 0xCB62B0 (bit 0x100 of +8 per
        // cursor) decide when the counter goes up. Names are inferred from the code, not from the game's own names.
        Result cursorHoldCounters(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t player = r.u32(a0);
            if (!Guest::isPlainRam(player, 0x240)) return Result::Declined;
            const uint32_t sp = g.sp() - 96;
            if ((sp & 15) || !Guest::isPlainRam(sp, 96)) return Result::Declined;
            // addiu sp,sp,-96; the saves s4, s3, s2, s1, s0 at 64, 48, 32, 16, 0 (sq); t6 = the 8-byte list at sp+88
            SET_GPR_S32(c, spr, int32_t(sp));
            g.write128(sp + 64, g.reg128(s4));
            g.write128(sp + 48, g.reg128(s3));
            g.write128(sp + 32, g.reg128(s2));
            g.write128(sp + 16, g.reg128(s1));
            g.write128(sp, g.reg128(s0));
            r.s32(t6, sp + 88);
            r.u64(t0, 0);
            r.u64(a2, r(t6));
            r.s32(a3, 0x00592800u);  // the pad cursors (0x592800, 8 x 0x28)
            r.s32(a1, 255);

            // Step 1: the list of player ids under single-player cursors (255 otherwise)
        fillList:
            r.s32(v1, g.read<uint8_t>(r.u32(a3) + 3));   // cursor mode
            r.u64(at, r(v1) < 2);                        // sltiu at,v1,2
            if (!r(at)) goto fillNone;
            r.s32(v1, g.read<uint8_t>(r.u32(a3) + 16));  // the player under the cursor
            g.write<uint8_t>(r.u32(a2), uint8_t(r(v1)));
            goto fillNext;
        fillNone:
            g.write<uint8_t>(r.u32(a2), uint8_t(r(a1)));
        fillNext:
            r.s32(t0, r.u32(t0) + 1);
            r.u64(v1, r.s(t0) < 8);
            r.s32(a3, r.u32(a3) + 40);
            r.s32(a2, r.u32(a2) + 1); // delay slot of the loop branch: runs either way
            if (r(v1)) { PES6_BACK(0xBBB554, 0xBBB520); goto fillList; }

            // Step 2 setup: the bases of the tables and the constants of the loop
            r.s32(t7, 0x00592800u);
            r.s32(t1, 0x00591E00u);
            r.s32(a3, 0x00592980u);
            r.s32(s3, 0x00CB62B0u);
            r.u64(t9, 0);
            r.s32(v1, 160);
            r.s32(a1, 3);
            r.s32(s2, 60);
            r.s32(t4, 1);
            r.s32(s1, 0x00590000u);
            r.s32(s0, 0x00590000u);
            r.s32(a2, 255);
            r.s32(t5, 8);

            // one pad cursor per pass (t9 = 0..7, t7 = the cursor)
        cursorLoop:
            r.s32(t0, g.read<uint8_t>(r.u32(t7) + 3));   // mode
            r.u64(at, r(t0) < 2);
            if (!r(at)) goto cursorNext;
            r.s32(t0, g.read<uint8_t>(r.u32(t7)));       // pad (8 = the CPU)
            if (r(t0) == r(t5)) goto cursorNext;
            r.s32(t3, g.read<uint8_t>(player + 0));      // the player's id
            r.s32(t0, g.read<uint8_t>(r.u32(s1) + 7756)); // 0x591E4C: the player the ball is attached to
            r.u64(t8, r(t4));                             // delay slot of the branch below
            if (r(t0) == r(t3)) goto notCandidate;
            r.s32(t0, g.read<uint8_t>(r.u32(s0) + 7704)); // 0x591E18: the ball owner
            if (r(t0) == r(t3)) goto notCandidate;
            r.s32(t2, g.read<uint8_t>(player + 18));      // team
            r.s32(t0, r.u32(t1) + r.u32(t2));
            r.s32(t0, g.read<uint8_t>(r.u32(t0) + 103));  // 0x591E67 + team: flag must be clear
            if (r(t0) != 0) goto notCandidate;
            r.s32(s4, g.read<uint8_t>(player + 19));      // side
            r.s32(t0, r.u32(s4) << 1);
            r.s32(t0, r.u32(t1) + r.u32(t0));
            r.s32(t0, r.u32(s4) + r.u32(t0));
            r.s32(t0, g.read<uint8_t>(r.u32(t0) + 79));   // 0x591E4F + 3 * side
            if (r(t0) == r(t3)) goto notCandidate;
            r.s32(t0, g.read<uint8_t>(r.u32(t7) + 16));   // the player under this cursor
            if (r(t3) != r(t0)) goto notCandidate;
            r.s32(t0, g.read<uint8_t>(player + 17));      // squad slot
            // the squad record: team * 0x6900 + slot * 840, byte +248 (0x592980 + ...)
            r.s32(s4, r.u32(t2) << 4);
            r.s32(s4, r.u32(s4) - r.u32(t2));
            r.s32(t2, r.u32(s4) << 3);
            r.s32(t2, r.u32(t2) - r.u32(s4));
            r.s32(t2, r.u32(t2) << 8);
            r.s32(t2, r.u32(a3) + r.u32(t2));
            r.s32(s4, r.u32(t0) << 4);
            r.s32(s4, r.u32(s4) - r.u32(t0));
            r.s32(t0, r.u32(s4) << 3);
            r.s32(t0, r.u32(t0) - r.u32(s4));
            r.s32(t0, r.u32(t0) << 3);
            r.s32(t0, r.u32(t0) + r.u32(t2));
            r.s32(t0, g.read<uint8_t>(r.u32(t0) + 248));
            if (r(t0) != 0) goto notCandidate;
            r.s32(t0, g.read<uint8_t>(player + 22));      // class byte: 255 = never handed to a pad
            if (r(t0) == r(a2)) goto notCandidate;
            r.s32(t0, g.read<uint32_t>(player + 4));      // info record
            r.s32(t0, g.read<uint8_t>(r.u32(t0) + 44));   // +0x2C: active this tick
            if (r(t0) == 0) goto notCandidate;
            r.u64(t0, r(t4));
            goto passed;

        notCandidate:
            r.u64(t0, 0);
            if (r(t0) != 0) goto passed;

            // not a candidate: is he in the list of another cursor?
            r.u64(t2, 0);
            r.u64(s4, r(t6));
        scanList:
            if (r(t2) == r(t9)) goto scanNext;
            r.s32(t0, g.read<uint8_t>(r.u32(s4)));
            if (r(t3) != r(t0)) goto scanNext;
            r.u64(t8, 0);
        scanNext:
            r.s32(t2, r.u32(t2) + 1);
            r.u64(t0, r.s(t2) < 8);
            r.s32(s4, r.u32(s4) + 1); // delay slot of the loop branch
            if (r(t0)) { PES6_BACK(0xBBB6A8, 0xBBB688); goto scanList; }
            if (r(t8) == 0) goto cursorNext;
            g.write<uint32_t>(player + 532, 0);
            g.write<uint8_t>(player + 543, 0);
            goto cursorNext;

            // a candidate: the hold counter +0x214 and the byte +0x21F
        passed:
            r.s32(t0, g.read<uint32_t>(player + 532));
            if (r(t0) == 0)
            {
                g.write<uint8_t>(player + 543, uint8_t(r(s2)));  // beqzl: the delay slot runs only when taken
                goto decrement;
            }
            if (r(t0) != r(a1)) goto decrement;
            g.write<uint8_t>(player + 543, uint8_t(r(v1)));
        decrement:
            r.s32(t0, g.read<uint8_t>(player + 543));
            r.s32(t0, r.u32(t0) - 1);
            g.write<uint8_t>(player + 543, uint8_t(r(t0)));
            r.s32(t0, g.read<uint8_t>(player + 543));
            if (r.s(t0) <= 0) goto clearHold;
            r.s32(t0, g.read<uint32_t>(player + 180));
            r.u64(t0, r(t0) & 0x200);
            if (r(t0) == 0) goto cursorNext;
            r.s32(t0, r.u32(t9) << 1);
            r.s32(t0, r.u32(t0) + r.u32(t9));
            r.s32(t0, r.u32(t0) << 3);
            r.s32(t0, r.u32(s3) + r.u32(t0));
            r.s32(t0, g.read<uint32_t>(r.u32(t0) + 8));
            r.u64(t0, r(t0) & 0x100);
            if (r(t0) != 0) goto cursorNext;
            r.s32(v1, g.read<uint32_t>(player + 532));
            r.s32(v1, r.u32(v1) + 1);
            g.write<uint32_t>(player + 532, r.u32(v1));  // delay slot of the branch to the epilogue
            goto epilogue;

        clearHold:
            g.write<uint32_t>(player + 532, 0);
            g.write<uint8_t>(player + 543, 0);
            goto cursorNext;

        cursorNext:
            r.s32(t9, r.u32(t9) + 1);
            r.u64(t0, r.s(t9) < 8);
            r.s32(t7, r.u32(t7) + 40); // delay slot of the loop branch
            if (r(t0)) { PES6_BACK(0xBBB6C8, 0xBBB5A0); goto cursorLoop; }

        epilogue:
            // lq s4..s0 from the frame, addiu sp,sp,96 in the delay slot of jr ra
            {
                const uint32_t base = g.sp();
                SET_GPR_VEC(c, s4, g.read<__m128i>(base + 64));
                SET_GPR_VEC(c, s3, g.read<__m128i>(base + 48));
                SET_GPR_VEC(c, s2, g.read<__m128i>(base + 32));
                SET_GPR_VEC(c, s1, g.read<__m128i>(base + 16));
                SET_GPR_VEC(c, s0, g.read<__m128i>(base));
                SET_GPR_S32(c, spr, int32_t(base + 96));
            }
            c->branch_pc = 0xBBB774;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

#undef PES6_BACK
#undef PES6_CALL
    }

    void addH2Rewrites()
    {
        auto h2 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "h2", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        h2("Pes6Player_PlanarDistanceSqToPoint", 0x9B33A0, planarDistanceSqToPoint, 1u << v0);
        h2("Pes6Ai_GetPlayReferencePoint", 0x98EAD0, playReferencePoint, 1u << v0);
        h2("Pes6Match_UpdateCursorHoldCounters", 0xBBB4F0, cursorHoldCounters);
    }
}
