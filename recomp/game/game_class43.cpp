// Resident animation: 0x27AB50 visits actors -> 0x27ADB0 blends controllers ->
// 0x1314F0 advances a clip -> 0x130370 picks an interval -> 0x130BC0/0x1304E0
// load keys -> 0x1316F0 interpolates the pose. In game.ovl, 0xACFAB0 dispatches
// class 43 here. The first touch is tied to frame 14 of the taker's motion.
//
// Actor 58E5B0 + id*240 (offsets hex). +04 points to animation info (+04
// attributes, +2C active, +2D mirror, +30 motion, +38 frame). +16 class,
// +18 halfword step, +26 facing, +28 travel, +2A kick reference, +4E loop
// counter, +62 countdown, +B4 command word. The exit aim at +6C/+70 projects
// X/Z (+E0/+E8) along velocity (+F0/+F4) for the duration at 5926FC.
// The eight controller records at 592800 have stride 28 and actor ID at +10.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

namespace pes6::rewrite
{
    namespace
    {
        enum : int
        {
            at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7, s0 = 16, s1, s2, s3, s4, s5, s6, s7, gp = 28, spr, s8, ra = 31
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

        // Contiguous saves: f20 upward at sp, s0 upward immediately below the saved ra.
        // Restore explicitly only on return. A scheduler stop leaves the frame live.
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

            Result leafReturn(uint32_t jrPc) const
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

        // A nonempty delay slot records its branch PC. Keep the last such PC
        // visible at each stop, including calls and back edges with nop slots.
#define PES6_CALL_NOP(target, site) do { if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_CALL(target, site) do { delay(site); PES6_CALL_NOP(target, site); } while (0)
#define PES6_BACK(head) do { if (g.backEdge(head)) return Result::Resumed; } while (0)

        constexpr uint32_t actors = game::kMatchPlayers, stride = game::kMatchPlayerSize;
        constexpr uint32_t kickTimer = 0x591E14, duration = 0x5926FC;
        constexpr uint32_t setMotion = 0x209A00, atMotionStart = 0x207D10;

        struct Kickoff
        {
            Guest &g;
            R5900Context *c;
            Regs R;
            uint32_t player;

            void delay(uint32_t site)
            {
                c->branch_pc = site;
                c->in_delay_slot = false;
            }

            void loadInfo() { R.s32(a0, g.read<uint32_t>(player + 4)); }

            void resumeMovement()
            {
                R.s32(v1, 7);
                g.write<uint8_t>(player + 0x16, 7);
                g.write<uint16_t>(player + 0x18, 0);
            }

            // Step 0. Keep positioning until the restart signal releases the player.
            Result waitForSignal()
            {
                loadInfo();
                PES6_CALL(0x207BE0, 0x9F14D0);
                R.s32(a0, 1);
                PES6_CALL(0x9E1C90, 0x9F14D8);
                R.u64(v1, R(v0) & 0xFF);
                R.s32(a1, 1);
                if (R(v1) == 1)
                {
                    loadInfo();
                    PES6_CALL(0x207360, 0x9F1978);
                    resumeMovement();
                    delay(0x9F1988);
                    PES6_BACK(0x9F1970);
                }
                else
                {
                    R.u64(v1, g.read<uint8_t>(player + 0x62));
                    if (!R(v1))
                    {
                        R.u64(a0, R(s1));
                        PES6_CALL(0xB79550, 0x9F14FC);
                    }
                }
                return Result::Done;
            }

            // Step 0x10. The full scan runs even after finding the player's pad.
            Result awaitCommand()
            {
                R.u64(a0, R(s1));
                PES6_CALL(0x99EAE0, 0x9F150C);
                R.u64(v1, g.read<uint8_t>(player));
                R.s32(a0, 0x592800);
                R.s32(a1, 1);
                R.u64(a2, 0);
                for (;;)
                {
                    R.u64(v0, g.read<uint8_t>(R.u32(a0) + 0x10));
                    if (R(v1) == R(v0))
                        R.u64(a1, 0);
                    R.s32(a2, R.u32(a2) + 1);
                    R.u64(v0, R.s(a2) < 8);
                    R.s32(a0, R.u32(a0) + 0x28);
                    delay(0x9F1540);
                    if (!R(v0))
                        break;
                    PES6_BACK(0x9F1528);
                }

                R.s32(v1, g.read<uint32_t>(kickTimer) + 1);
                g.write(kickTimer, R.u32(v1));
                R.u64(v0, g.read<uint8_t>(player + 0x24));
                if (R(v0) || R(a1))
                {
                    R.s32(a0, g.read<uint32_t>(kickTimer));
                    R.s32(v1, 3 * g.read<uint8_t>(0x591BE4));
                    R.s32(v0, R.u32(v1) / 2);
                    delay(0x9F1588);
                    R.u64(at, R(v0) < R(a0));
                    if (R(at))
                        requestKick();
                }
                R.u64(v0, g.read<uint8_t>(0x591C09));
                R.s32(v1, 5);
                if (R(v0) == 5)
                {
                    PES6_CALL_NOP(0xB29E20, 0x9F15C0);
                    if (R(v0))
                        requestKick();
                }
                PES6_CALL_NOP(0x2DCA30, 0x9F15D8);
                if (R(v0))
                {
                    R.u64(a0, R(s1));
                    PES6_CALL(0x84B5B0, 0x9F1990);
                    R.s32(v1, g.read<uint32_t>(player + 0xB4));
                    delay(0x9F1998);
                    PES6_BACK(0x9F15EC);
                }
                else
                    R.s32(v1, g.read<uint32_t>(player + 0xB4));
                R.u64(v1, R(v1) & 0xF000);
                if (!R(v1))
                    return Result::Done;

                R.s32(a0, 50);
                PES6_CALL(0xBC13A0, 0x9F15F8);
                loadInfo();
                R.u64(a1, R(v0) & 0xFFFF);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0x9F1608);
                g.write<uint8_t>(player + 0x66, 0);
                R.s32(v0, 0x11);
                g.write<uint16_t>(player + 0x18, 0x11);
                R.s32(a0, 1);
                PES6_CALL(0x9B4450, 0x9F161C);
                R.u64(a0, R(s1));
                PES6_CALL(0xB790E0, 0x9F1624);
                return cueActorZero();
            }

            void requestKick()
            {
                R.s32(v0, 0x4000);
                g.write(player + 0xB4, R.u32(v0));
            }

            Result cueActorZero()
            {
                R.u64(v1, g.read<uint8_t>(g.read<uint32_t>(actors + 4) + 0x2C));
                R.s32(s0, actors);
                delay(0x9F163C);
                if (!R(v1))
                    return Result::Done;

                R.s32(a0, 57);
                PES6_CALL(0xBC13A0, 0x9F1644);
                R.u64(t0, g.read<uint16_t>(player + 0x2A));
                R.u64(a1, R(v0) & 0xFFFF);
                R.s32(v0, g.read<uint32_t>(actors + 4));
                R.s32(a3, R.u32(t0) - g.read<uint16_t>(actors + 0x26));
                R.u64(v1, (R(a3) & 0xFFFF) <= 0x8000);
                g.write<uint8_t>(R.u32(v0) + 0x2D, R.u32(v1));
                R.s32(a0, g.read<uint32_t>(actors + 4));
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0x9F167C);
                R.s32(a0, g.read<uint32_t>(actors + 4));
                R.s32(a1, 6);
                PES6_CALL(0x207390, 0x9F1688);
                R.u64(a0, R(s0));
                R.s32(a1, 90);
                PES6_CALL(0xA9DFF0, 0x9F1694);
                R.s32(v1, 52);
                g.write<uint16_t>(actors + 0x38, R.u32(v0));
                g.write<uint16_t>(actors + 0x18, 52);
                return Result::Done;
            }

            Result firstTouch()
            {
                R.s32(v0, g.read<uint16_t>(player + 0x2A) + 0x3800);
                R.u64(a0, R(s1));
                R.u64(a1, R(v0) & 0xFFFF);
                R.s32(a2, 5120);
                R.u64(a3, 0);
                PES6_CALL(0x284E60, 0x9F16D4);
                PES6_CALL_NOP(0x9945A0, 0x9F16DC);
                R.u64(a0, R(s1));
                PES6_CALL(0x287120, 0x9F16E4);
                R.s32(a0, 12);
                PES6_CALL(0x27D650, 0x9F16EC);
                c->f[0] = ps2::fromInt(g.read<uint8_t>(0x5926E0));
                g.write(0x5926D8, c->f[0]);

                // Cursor handoff. The sentinel skips DIV, preserving HI and LO.
                const auto id = g.read<uint8_t>(0x591E4E);
                if (id == 0xFF)
                    R.s32(a0, 1);
                else
                {
                    c->lo = id / 23;
                    c->hi = id % 23;
                    R.u64(a0, c->hi);
                }
                R.s32(v1, stride * R.u32(a0));
                R.s32(v0, actors);
                R.s32(a1, 1);
                R.s32(a0, actors + R.u32(v1));
                PES6_CALL(0x9983C0, 0x9F1778);
                R.s32(a0, 3);
                PES6_CALL(0x2562B0, 0x9F1780);
                PES6_CALL_NOP(0xB79DA0, 0x9F1788);
                R.s32(v0, 0x590000);
                g.write<uint16_t>(0x59274C, 0);
                return Result::Done;
            }

            // Step 0x11. A step change still runs the frame test on this tick.
            Result playKick()
            {
                loadInfo();
                R.s32(a1, 14);
                PES6_CALL(0x207D80, 0x9F16B0);
                if (R(v0) && firstTouch() == Result::Resumed)
                    return Result::Resumed;
                loadInfo();
                PES6_CALL(atMotionStart, 0x9F1798);
                if (R(v0))
                {
                    R.u64(v0, g.read<uint16_t>(player + 0x28));
                    g.write<uint16_t>(player + 0x42, R.u32(v0));
                    loadInfo();
                    PES6_CALL(0x2084C0, 0x9F19A8);
                    R.s32(a0, 0x12);
                    R.u64(v1, g.read<uint8_t>(duration));
                    g.write<uint8_t>(player + 0x62, R.u32(v1));
                    g.write<uint16_t>(player + 0x18, 0x12);
                    delay(0x9F19C0);
                    PES6_BACK(0x9F17A8);
                }

                loadInfo();
                const int32_t frame = ps2::truncToInt(g.read<float>(R.u32(a0) + 0x38));
                std::memcpy(&c->f[0], &frame, sizeof(frame));
                R.s32(v1, frame);
                R.u64(at, frame < 15);
                if (R(at))
                    return Result::Done;

                R.u64(a3, g.read<uint8_t>(R.u32(a0) + 0x2D));
                const uint16_t turn = R(a3) ? 0xFD00 : 0x0300;
                g.write<uint16_t>(player + 0x26, g.read<uint16_t>(player + 0x26) - turn);
                const auto adjustment = g.read<uint8_t>(player + 0x5C);
                R.u64(a0, R(s1));
                R.s32(v1, 6400);
                R.s32(v0, 12 * adjustment);
                R.s32(a2, adjustment + 32);
                R.s32(a1, 6400 - R.u32(v0));
                PES6_CALL(0xAFB7C0, 0x9F1810);
                return Result::Done;
            }

            // Step 0x12. ADDA.S and MADD.S leave the Z base in the scalar ACC.
            void projectAim(uint32_t pos, uint32_t velocity, uint32_t aim)
            {
                c->f[3] = g.read<float>(player + velocity);
                c->f[2] = ps2::fromInt(g.read<uint8_t>(duration));
                c->f[1] = g.read<float>(player + pos);
                FPU_SET_ACC(c, ps2::add(0.0f, c->f[1]));
                c->f[0] = ps2::add(c->f_acc, ps2::mul(c->f[3], c->f[2]));
                g.write(player + aim, c->f[0]);
            }

            Result followThrough()
            {
                R.s32(v0, 4864);
                R.s32(v1, 12 * g.read<uint8_t>(player + 0x5C));
                R.u64(a0, R(s1));
                R.u64(a1, g.read<uint16_t>(player + 0x28));
                R.u64(a2, g.read<uint16_t>(player + 0x10C));
                R.s32(t0, 1024);
                R.s32(a3, 4864 - R.u32(v1));
                PES6_CALL(0xAF8870, 0x9F1844);
                R.u64(v1, g.read<uint8_t>(player + 0x62));
                if (!R(v1))
                {
                    projectAim(0xE0, 0xF0, 0x6C);
                    projectAim(0xE8, 0xF4, 0x70);
                    resumeMovement();
                }
                return Result::Done;
            }

            // Step 0x20. Motion 59 loops from twice the attribute byte three
            // times, then from frame zero. All three paths rejoin at 0x9F1928.
            Result waitInPosition()
            {
                loadInfo();
                PES6_CALL(0x209820, 0x9F1908);
                R.s32(v0, g.read<uint32_t>(player + 4));
                R.u64(a0, g.read<uint16_t>(R.u32(v0) + 0x30));
                PES6_CALL(0xBC03A0, 0x9F1914);
                R.s32(v1, 59);
                if (R(v0) == 59)
                {
                    loadInfo();
                    PES6_CALL(atMotionStart, 0x9F19C8);
                    if (R(v0))
                    {
                        R.u64(a0, g.read<uint8_t>(player + 0x4E));
                        if (R(a0) == 3)
                        {
                            R.s32(v1, g.read<uint32_t>(player + 4));
                            g.write<uint32_t>(R.u32(v1) + 0x38, 0);
                            g.write<uint8_t>(player + 0x4E, 0);
                            delay(0x9F19F0);
                        }
                        else
                        {
                            loadInfo();
                            const auto attributes = g.read<uint32_t>(R.u32(a0) + 4);
                            c->f[0] = ps2::fromInt(2 * g.read<uint8_t>(attributes + 1));
                            g.write(R.u32(a0) + 0x38, c->f[0]);
                            R.s32(v1, g.read<uint8_t>(player + 0x4E) + 1);
                            g.write<uint8_t>(player + 0x4E, R.u32(v1));
                            delay(0x9F1A20);
                        }
                    }
                    // BEQZ at 0x9F19D0 has a nop slot when the motion continues.
                    PES6_BACK(0x9F1928);
                }
                R.u64(v1, g.read<uint8_t>(0x591E4C));
                if (R(v1))
                    return Result::Done;
                loadInfo();
                R.s32(a1, 447);
                R.u64(v0, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v0) != 447)
                {
                    R.u64(a2, 0);
                    PES6_CALL(setMotion, 0x9F194C);
                    loadInfo();
                    R.s32(a1, 8);
                    PES6_CALL(0x207390, 0x9F1958);
                }
                R.s32(v0, 0x590000);
                R.u64(a0, R(s1));
                g.write<uint32_t>(0x591E7C, 0);
                PES6_CALL(0xB17570, 0x9F1968);
                return Result::Done;
            }

            Result dispatch()
            {
                R.u64(a1, 0);
                R.u64(s1, R(a0));
                PES6_CALL(0x27A600, 0x9F1484);
                const auto step = g.read<uint16_t>(player + 0x18);
                R.u64(a0, step);
                // v1 retains the last comparison constant for zero and unknown steps.
                R.s32(v1, step == 0x20 || step == 0x12 || step == 0x11 ? step : 0x10);
                switch (step)
                {
                case 0: return waitForSignal();
                case 0x10: return awaitCommand();
                case 0x11: return playKick();
                case 0x12: return followThrough();
                case 0x20: return waitInPosition();
                default: return Result::Done;
                }
            }
        };

        Result kickoff(Guest &g)
        {
            const uint32_t player = g.reg(a0);
            Frame frame{g, 48, 32, 2, 0};
            if (!Guest::isPlainRam(player, sizeof(game::MatchPlayer)) || !frame.enter())
                return Result::Declined;
            Kickoff action{g, g.ctx(), {g.ctx()}, player};
            if (action.dispatch() == Result::Resumed)
                return Result::Resumed;
            return frame.leafReturn(0x9F1A34);
        }
#undef PES6_BACK
#undef PES6_CALL
#undef PES6_CALL_NOP
    }

    void addClass43Rewrites()
    {
        // The 48-byte frame stays live across guest calls and scheduler stops.
        Rewrite r{"Pes6Player_Kickoff", "class43", 0x9F1470, kickoff,
                  false, 800000, 100000, 8192, 0, {}};
        r.image = "game";
        r.wholeRam = true;
        add(r);
    }
}
