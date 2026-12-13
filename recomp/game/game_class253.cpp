// The actor loop 0x27AB50 -> 0x27ADB0 blends controllers. 0x1314F0 advances a clip,
// 0x130370 picks the interval, 0x130BC0/0x1304E0 decode keys, 0x1316F0 interpolates.
// Upstream, game.ovl 0xACFAB0 -> 0xBA27F0 positions one player for a restart.
// Actors at 58E5B0, stride 240. +04 points to animation info (+30 motion, +38 time,
// +4C blend status). +16 class, +18 sub-action, +1C speed, +26 facing, +28 travel,
// +2C/+2E requested headings, +6C/+70 target X/Z, +E0/+E8 world X/Z. +201 selects
// the approach gait. +4E is a local wait, +62 a countdown maintained by ActionTick.
// s1 holds the player, s0 initially squared distance, s2 coarse heading error,
// s3 the entry motion. Offsets and addresses in hex.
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
            bool compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return condition;
            }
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

        // The caller has already executed the delay slot. A nop leaves branch_pc alone.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        constexpr uint32_t actors = 0x58E5B0, actorStride = 0x240, actorCount = 23;

        constexpr uint32_t id = 0, info = 4, role = 0x10, slot = 0x11, team = 0x12, side = 0x14;
        constexpr uint32_t action = 0x16, step = 0x18, speed = 0x1C, facing = 0x26, travel = 0x28;
        constexpr uint32_t aim = 0x2C, secondAim = 0x2E, stopHeading = 0x34, phase = 0x3C;
        constexpr uint32_t waitTicks = 0x4E, speedAdjustment = 0x5C, timer = 0x62, targetX = 0x6C, targetZ = 0x70;
        constexpr uint32_t posX = 0xE0, posZ = 0xE8, ballBearing = 0x10C, gait = 0x201;
        constexpr uint32_t timing = 0x591BE4, mode = 0x591C09, owner = 0x591E18, taker = 0x591E4D;
        constexpr uint32_t restart = 0x591F24, predictionIndex = 0x5926DC;

        struct Restart
        {
            Guest &g;
            R5900Context *c;
            Regs R;
            uint32_t player;

            uint8_t byte(uint32_t offset) const { return g.read<uint8_t>(player + offset); }
            uint16_t half(uint32_t offset) const { return g.read<uint16_t>(player + offset); }
            uint32_t word(uint32_t offset) const { return g.read<uint32_t>(player + offset); }
            float coord(uint32_t offset) const { return g.read<float>(player + offset); }
            void setByte(uint32_t offset, uint8_t value) { g.write(player + offset, value); }
            void setHalf(uint32_t offset, uint16_t value) { g.write(player + offset, value); }
            void clearWord(uint32_t offset) { g.write(player + offset, 0u); }
            void next(int n) { R.s32(v0, n); setHalf(step, n); }
            void global(int reg, uint32_t address) { R.u64(reg, g.read<uint8_t>(address)); }
            void loadInfo() { R.s32(a0, word(info)); }
            void motion(int reg) { R.u64(reg, g.read<uint16_t>(word(info) + 0x30)); }

            // mtc1/mfc1 and the integer bits left in an FPR by cvt.w.s.
            void bits(int f, uint32_t value) { std::memcpy(&c->f[f], &value, 4); }
            void truncate(int reg, int f, float value)
            {
                const int32_t n = ps2::truncToInt(value);
                bits(f, n);
                R.s32(reg, n);
            }
            void constant(int f, uint32_t value)
            {
                R.s32(v0, value);
                bits(f, value);
            }
            bool less(int a, int b) { return R.compare(FPU_C_OLT_S(c->f[a], c->f[b])); }
            bool atMost(int a, int b) { return R.compare(FPU_C_OLE_S(c->f[a], c->f[b])); }

            // abs((int)x), including the wrapping negation of INT_MIN.
            void magnitude(uint32_t n)
            {
                R.s32(v0, int32_t(n) > 0 ? n : 0u - n);
                c->f[1] = ps2::fromInt(int32_t(R.u32(v0)));
            }
            void absolutePosition(uint32_t axis, uint32_t limit)
            {
                magnitude(ps2::truncToInt(coord(axis)));
                constant(0, limit);
            }

            // Signed multiply by 0x66666667. Both 32-bit halves are sign extended.
            void tenths(int32_t value)
            {
                const int64_t product = int64_t(value) * 0x66666667;
                c->lo = int32_t(product);
                c->hi = int32_t(product >> 32);
            }

            Result targetDistance(uint32_t site)
            {
                truncate(a1, 1, coord(targetX));
                truncate(a2, 0, coord(targetZ));
                R.u64(a0, R(s1));
                PES6_CALL(0x9B33A0, site);
                return Result::Done;
            }

            Result targetAngle(uint32_t site)
            {
                c->f[12] = coord(targetX);
                c->f[13] = coord(targetZ);
                R.u64(a0, R(s1));
                PES6_CALL(0x9B3480, site);
                return Result::Done;
            }

            Result transition(uint32_t site)
            {
                bits(0, R.u32(s0));
                c->f[12] = ps2::fromInt(int32_t(R.u32(s0)));
                PES6_CALL(0x1CD9E0, site);
                truncate(a1, 0, c->f[0]);
                R.u64(a0, R(s1));
                R.s32(a2, 192);
                PES6_CALL(0xA0FC40, site + 0x14);
                return Result::Done;
            }

            Result brake(uint32_t site)
            {
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - 32420));
                R.s32(v1, 0x44800000);
                c->f[1] = 1024.0f;
                truncate(a1, 0, ps2::mul(c->f[1], g.read<float>(R.u32(v0))));
                R.u64(a0, R(s1));
                PES6_CALL(0xB00970, site);
                return Result::Done;
            }

            void predictedBall()
            {
                global(v1, predictionIndex);
                R.s32(v1, R.u32(v1) * 4);
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - 32252) + R.u32(v1));
                c->f[12] = g.read<float>(R.u32(v0) + 0x47C);
                c->f[13] = g.read<float>(R.u32(v0) + 0xB7C);
                R.u64(a0, R(s1));
            }

            // Five copies of the goal-mouth detour. The cold test for positive Z
            // rejoins at one of two backward branches, each a scheduler checkpoint.
            Result steer(uint32_t angleSite, uint32_t coldSite, bool saveBearing = false)
            {
                if (targetAngle(angleSite) == Result::Resumed)
                    return Result::Resumed;
                setHalf(aim, R.u32(v0));
                if (saveBearing)
                    R.u64(s2, R(v0) & 0xFFFF);
                R.u64(a0, half(aim));
                c->f[2] = coord(posZ);
                truncate(v1, 0, c->f[2]);
                magnitude(R.u32(v1));
                constant(0, 0x446AC000); // 939
                bool direct = false;
                if (less(1, 0))
                {
                    magnitude(ps2::truncToInt(coord(targetZ)));
                    constant(0, 0x446AC000);
                    direct = less(1, 0);
                }
                const uint32_t storeSite = angleSite + (saveBearing ? 0x1AC : 0x1A8);
                if (!direct)
                {
                    constant(1, 0x446AC000);
                    if (!atMost(2, 1))
                    {
                        c->f[0] = coord(targetZ);
                        if (atMost(0, 1))
                        {
                            c->branch_pc = storeSite - 0x184; // branch after taking |Z|
                            if (g.backEdge(storeSite - 0xE0)) return Result::Resumed;
                        }
                        else
                        {
                            R.u64(v0, R(a0) & 0xFFFF);
                            PES6_BACK(coldSite + 8, storeSite);
                            direct = true;
                        }
                    }
                    if (!direct)
                    {
                        constant(1, 0xC46AC000);
                        if (less(2, 1))
                        {
                            c->f[0] = coord(targetZ);
                            direct = less(0, 1);
                        }
                    }
                }
                if (!direct)
                {
                    // Across the mouth, inside |Z| < 2088, turn back from beyond X = 13465.
                    if (R.s(v1) <= 0)
                        R.s32(v1, 0u - R.u32(v1));
                    c->f[1] = ps2::fromInt(int32_t(R.u32(v1)));
                    constant(0, 0x45028000);
                    if (less(1, 0))
                    {
                        c->f[2] = coord(posX);
                        constant(0, 0x46526400);
                        c->f[1] = ps2::fromInt(ps2::truncToInt(c->f[2]));
                        R.s32(v1, atMost(1, 0) ? 0 : 1);
                        if (R(v1))
                        {
                            c->f[0] = 0.0f;
                            R.s32(v0, less(2, 0) ? 0 : 0x8000);
                            R.u64(a0, R(v0));
                        }
                    }
                }
                setHalf(aim, R.u32(a0));
                R.u64(a1, half(aim));
                R.u64(a0, R(s1));
                R.u64(v0, R(a1));
                PES6_CALL(0xBA1DF0, storeSite + 8);
                setHalf(aim, R.u32(v0));
                return Result::Done;
            }

            // Out-of-line paths with an empty delay slot still charge a backward branch.
            Result backToFinish()
            {
                return g.backEdge(0xBA3E48) ? Result::Resumed : finish();
            }

            // Both the transition check and the extra update have nop delay slots.
            // Preserve the last branch with a live delay slot across these calls.
            Result finish(uint32_t branch = 0)
            {
                if (branch) c->branch_pc = branch;
                R.u64(a0, R(s1));
                if (!g.call(0xBA26B0, 0xBA3E4C)) return Result::Resumed;
                R.u64(a0, half(step));
                R.s32(v1, 20);
                if (R(a0) != 20)
                {
                    R.u64(a0, R(s1));
                    c->branch_pc = 0xBA3E64;
                    if (!g.call(0xAA1110, 0xBA48B8)) return Result::Resumed;
                    loadInfo();
                    PES6_BACK(0xBA48C0, 0xBA3E70);
                }
                else
                    loadInfo();
                motion(v1);
                if (R(v1) != R(s3))
                {
                    R.u64(v1, g.read<uint8_t>(R.u32(a0) + 0x4C));
                    if (!R(v1))
                    {
                        R.s32(a1, 4);
                        PES6_CALL(0x207390, 0xBA3E88);
                    }
                }
                return Result::Done;
            }

            // Step 0. Refresh the target and choose an approach or a short stop.
            Result start()
            {
                setByte(0x66, 3);
                R.s32(v0, 3);
                R.u64(a0, R(s1));
                R.s32(a1, 1);
                PES6_CALL(0xBA1F40, 0xBA29E8);
                if (steer(0xBA29F8, 0xBA3EC8) == Result::Resumed) return Result::Resumed;
                loadInfo();
                PES6_CALL(0x209820, 0xBA2BB4);
                R.s32(a0, 5);
                global(v1, mode);
                if (R(v1) == 5)
                {
                    if (!g.call(0xB29CB0, 0xBA3ED8)) return Result::Resumed;
                    if (R(v0)) return Result::Done;
                    if (g.backEdge(0xBA2BD0)) return Result::Resumed;
                }
                R.s32(v1, 711);
                motion(a0);
                if (R(a0) == 711)
                {
                    R.u64(a0, R(s1));
                    PES6_CALL(0xA9EEC0, 0xBA3EF0);
                    R.s32(v1, 711);
                    motion(a0);
                    if (R(a0) == 711) return Result::Done;
                    if (g.backEdge(0xBA2BE4)) return Result::Resumed;
                }
                R.s32(a0, byte(id));
                global(v1, owner);
                if (R(a0) == R(v1))
                {
                    // Scale speed by 12/10, preserving the multiply's HI and LO.
                    const uint32_t scaled = word(speed) * 12;
                    tenths(int32_t(scaled));
                    R.s32(v1, scaled >> 31);
                    R.s32(v0, int32_t(c->hi) >> 2);
                    R.u64(a1, half(facing));
                    R.u64(a0, R(s1));
                    R.s32(a3, 0);
                    R.s32(a2, R.u32(v0) + R.u32(v1));
                    PES6_CALL(0x284E60, 0xBA3F4C);
                    R.s32(v1, byte(role));
                    PES6_BACK(0xBA3F54, 0xBA2BFC);
                }
                else
                    R.s32(v1, byte(role));
                if (!R(v1))
                {
                    R.s32(a1, byte(id));
                    global(a2, taker);
                    if (R(a1) != R(a2))
                    {
                        global(v1, restart);
                        R.s32(a0, int16_t(half(side)));
                        R.s32(v1, 0xC64E6400);
                        bits(0, R.u32(v1));
                        c->f[1] = ps2::fromInt(int32_t(R.u32(a0)));
                        c->f[0] = ps2::mul(c->f[0], c->f[1]);
                        g.write(player + targetX, c->f[0]);
                        clearWord(targetZ);
                    }
                }
                R.s32(v1, byte(role));
                R.s32(s0, 0);
                if (R(v1))
                {
                    R.s32(a0, 100);
                    PES6_CALL(0xBBB8C0, 0xBA3F5C);
                    R.s32(at, R.s(v0) < 75);
                    if (!R(at))
                    {
                        if (g.backEdge(0xBA2C70)) return Result::Resumed;
                    }
                    else
                    {
                        R.s32(v1, int32_t(word(speed)) < 1664);
                        if (R(v1))
                        {
                            if (g.backEdge(0xBA2C70)) return Result::Resumed;
                        }
                        else
                        {
                            R.u64(a1, half(facing));
                            R.u64(a0, half(travel));
                            PES6_CALL(0x9B30B0, 0xBA3F84);
                            R.u64(v1, R(v0) & 0xFFFF);
                            R.s32(at, R.s(v1) < 17);
                            if (!R(at))
                            {
                                if (g.backEdge(0xBA2C70)) return Result::Resumed;
                            }
                            else
                            {
                                R.s32(s0, 1);
                                PES6_BACK(0xBA3F9C, 0xBA2C70);
                            }
                        }
                    }
                }
                if (R(s0)) return alignedStart();
                R.s32(a0, byte(speedAdjustment));
                R.s32(a1, word(speed));
                R.s32(v1, R.u32(a0) * 12);
                R.s32(v0, 4864 - R.u32(v1));
                R.s32(at, R.s(v0) < R.s(a1));
                if (!R(at)) return pause();
                R.u64(a0, R(s1));
                PES6_CALL(0xA0BAC0, 0xBA2CA0);
                if (R(v0)) return pause();
                R.u64(a1, half(travel));
                R.u64(a0, half(facing));
                PES6_CALL(0x9B3070, 0xBA2CB4);
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(at, R.s(v0) < 512);
                if (!R(at)) return pause();
                R.s32(a0, 20);
                setHalf(phase, 0);
                PES6_CALL(0xBBB8C0, 0xBA2CD0);
                R.s32(v1, R.u32(v0) + 10);
                setByte(waitTicks, R.u32(v1));
                next(1);
                return finish(0xBA2CE4);
            }

            Result pause()
            {
                setHalf(phase, 0);
                R.u64(a1, half(facing));
                R.u64(a0, R(s1));
                PES6_CALL(0x97A6D0, 0xBA401C);
                next(4);
                R.s32(a0, 8);
                PES6_CALL(0xBBB8C0, 0xBA402C);
                R.s32(v0, R.u32(v0) + 1);
                setByte(timer, R.u32(v0));
                PES6_BACK(0xBA4038, 0xBA3E48);
                return finish();
            }

            Result alignedStart()
            {
                setHalf(phase, 0);
                R.s32(v1, word(speed));
                R.s32(at, R.s(v1) < 2561);
                if (!R(at))
                {
                    R.s32(a0, 100);
                    PES6_CALL(0xBBB8C0, 0xBA3FD8);
                    R.s32(a0, R.u32(v0) + 150);
                    R.s32(v1, 1);
                    setByte(0x1DA, R.u32(a0));
                    setByte(waitTicks, 0);
                    setHalf(step, 1);
                    PES6_BACK(0xBA3FF0, 0xBA3FD0);
                }
                else
                {
                    R.u64(v1, R(s2) & 0xFFFF);
                    R.s32(at, R.s(v1) < 64);
                    if (R(at))
                    {
                        R.s32(v1, 5);
                        setHalf(step, 5);
                    }
                    else
                    {
                        R.s32(a0, 20);
                        PES6_CALL(0xBBB8C0, 0xBA3FF8);
                        R.s32(a0, R.u32(v0) + 10);
                        R.s32(v1, 18);
                        setByte(waitTicks, R.u32(a0));
                        setHalf(step, 18);
                        PES6_BACK(0xBA400C, 0xBA3FD0);
                    }
                }
                return Result::Done;
            }

            // Step 1. When the taker is in 45 or 48, compare the target bearing
            // with the predicted ball. s4 selects the near or intermediate approach.
            Result approach()
            {
                R.s32(s4, 0);
                if (steer(0xBA2CF8, 0xBA4048) == Result::Resumed) return Result::Resumed;
                global(v1, restart);
                R.s32(v0, R(v1) == 1 ? 1 : 6);
                if (R(v1) == R(v0))
                {
                    R.s32(v1, 255);
                    global(a0, taker);
                    if (R(a0) == 255)
                    {
                        R.s32(v0, 0x590000);
                        R.s32(a0, 1);
                    }
                    else
                    {
                        c->lo = R(a0) / actorCount;
                        c->hi = R(a0) % actorCount;
                        R.s32(a0, c->hi);
                    }
                    R.s32(a0, R.u32(a0) * actorStride);
                    global(v1, actors + R.u32(a0) + action);
                    R.s32(v0, R(v1) == 48 ? 48 : 45);
                    if (R(v1) == R(v0))
                    {
                        if (targetAngle(0xBA2F4C) == Result::Resumed) return Result::Resumed;
                        R.u64(s2, R(v0) & 0xFFFF);
                        predictedBall();
                        PES6_CALL(0x9B3480, 0xBA2F74);
                        R.u64(a0, R(s2));
                        R.u64(a1, R(v0) & 0xFFFF);
                        PES6_CALL(0x9B30B0, 0xBA2F80);
                        R.u64(v0, (R(v0) & 0xFFFF) < 64);
                        if (!R(v0))
                        {
                            R.s32(v0, R.u32(s0));
                            R.s32(at, R(v0) < 0x100001);
                            if (R(at))
                            {
                                R.s32(s4, 2);
                                PES6_BACK(0xBA4058, 0xBA2FCC);
                            }
                            else
                            {
                                R.s32(at, R(v0) < 0x240001);
                                if (R(at))
                                    R.s32(s4, 1);
                            }
                        }
                    }
                }
                if (transition(0xBA2FD0) == Result::Resumed) return Result::Resumed;
                if (R(v0))
                {
                    next(8);
                    PES6_BACK(0xBA4064, 0xBA3E48);
                    return finish();
                }
                R.u64(s2, R(s4) & 0xFF);
                R.s32(v0, 2);
                if (R(s2) != 2)
                {
                    R.u64(a1, half(aim));
                    R.u64(a0, half(facing));
                    PES6_CALL(0x9B30B0, 0xBA4070);
                    R.u64(v0, (R(v0) & 0xFFFF) < 48);
                    if (!R(v0))
                    {
                        next(8);
                        PES6_BACK(0xBA408C, 0xBA3E48);
                        return finish();
                    }
                    if (g.backEdge(0xBA3004)) return Result::Resumed;
                }
                R.u64(s4, half(aim));
                predictedBall();
                PES6_CALL(0x9B3480, 0xBA3024);
                R.u64(a2, R(v0) & 0xFFFF);
                R.s32(v0, R(s2) == 2 ? 2 : 1);
                if (R(s2) == R(v0))
                {
                    R.u64(a1, R(s4));
                    R.u64(t0, R(s0));
                    R.u64(a0, R(s1));
                    R.s32(a3, 4352);
                    if (R(s2) == 2)
                    {
                        PES6_CALL(0xAA74B0, 0xBA30C8);
                    }
                    else
                    {
                        PES6_CALL(0xAF8870, 0xBA30A0);
                        R.u64(a0, R(s1));
                        R.s32(a1, 1);
                        PES6_CALL(0x27A600, 0xBA30AC);
                    }
                }
                else
                {
                    R.s32(v1, byte(gait));
                    R.s32(v0, 6);
                    if (R(v1) == 6) return fastApproach();
                    R.s32(v0, R.s(v1) < 4);
                    R.u64(a1, half(aim));
                    R.u64(a0, R(s1));
                    if (R(v0))
                    {
                        R.s32(a2, 701);
                        PES6_CALL(0xAA4A30, 0xBA3084);
                    }
                    else
                    {
                        R.s32(a2, 704);
                        PES6_CALL(0xAA4A30, 0xBA306C);
                        return finish(0xBA3074);
                    }
                }
                return finish();
            }


            Result fastApproach()
            {
                motion(v1);
                R.s32(v0, 17);
                if (R(v1) == 17) return sustainRun();
                R.s32(a2, 704);
                R.u64(a1, half(aim));
                R.u64(a0, R(s1));
                if (R(v1) != 704)
                {
                    if (!g.call(0xAA4A30, 0xBA40BC)) return Result::Resumed;
                    return backToFinish();
                }
                PES6_CALL(0xAA4A30, 0xBA40D0);
                R.s32(v1, 1);
                global(v0, restart);
                if (R(v0) == 1)
                {
                    R.s32(v1, byte(id));
                    global(v0, taker);
                    if (R(v0) == R(v1))
                    {
                        R.s32(v0, R.u32(s0));
                        R.s32(at, R(v0) < 0x90000);
                        if (R(at))
                        {
                            return backToFinish();
                        }
                        return tryRun();
                    }
                }
                R.s32(v1, R.u32(s0));
                R.s32(v0, R(v1) < 0x400000);
                if (R(v0))
                {
                    return backToFinish();
                }
                return tryRun();
            }

            Result tryRun()
            {
                R.s32(a0, 1);
                R.s32(s0, 0);
                PES6_CALL(0x9E1C90, 0xBA413C);
                R.u64(v1, R(v0) & 0xFF);
                if (R(v1) == 10 || (R(v1) == 14 && g.read<uint8_t>(0xCC0000 - 13214)))
                {
                    R.s32(s0, 1);
                }
                if (R(v1) == 10) c->branch_pc = 0xBA4168;
                R.s32(v0, 1);
                if (R(s0))
                {
                    return backToFinish();
                }
                R.u64(a0, half(facing));
                R.u64(a1, R(s4));
                PES6_CALL(0x9B30B0, 0xBA4194);
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(at, R.s(v0) < 5);
                if (!R(at))
                {
                    return backToFinish();
                }
                loadInfo();
                c->f[12] = g.read<float>(word(info) + 0x38);
                R.s32(a1, 17);
                PES6_CALL(0x208970, 0xBA41B4);
                return backToFinish();
            }

            // Motion 17 uses a squad attribute to adjust the running speed.
            Result sustainRun()
            {
                R.s32(v1, R.u32(s0));
                R.s32(v0, R(v1) < 0x100000);
                if (!R(v0))
                {
                    R.u64(a0, half(facing));
                    R.u64(a1, R(s4));
                    PES6_CALL(0x9B30B0, 0xBA41E0);
                    R.u64(v0, R(v0) & 0xFFFF);
                    R.s32(at, R.s(v0) < 5);
                    if (R(at))
                    {
                        const uint32_t squad = 0x592980 + byte(team) * 0x6900;
                        R.s32(a2, byte(team) * 105);
                        R.s32(v1, squad);
                        global(v0, squad + byte(slot) * 0x348 + 0x6F);
                        R.u64(a0, R(v0) & 0x7F);
                        R.s32(a1, 50);
                        PES6_CALL(0x288670, 0xBA4240);
                        tenths(int32_t(R.u32(v0)));
                        R.s32(v1, (int32_t(c->hi) >> 2) + (R.u32(v0) >> 31));
                        R.s32(v0, byte(0x5E) + 40);
                        R.s32(a1, word(0x58));
                        R.u64(a0, R(s1));
                        R.s32(a2, R.u32(v0) - R.u32(v1));
                        PES6_CALL(0xAFB7C0, 0xBA4278);
                        return backToFinish();
                    }
                }
                loadInfo();
                c->f[12] = g.read<float>(word(info) + 0x38);
                R.s32(a1, 704);
                PES6_CALL(0x208970, 0xBA4290);
                return backToFinish();
            }

            // Step 2. A displaced restart target sends the player back to step zero.
            Result faceBall()
            {
                loadInfo();
                PES6_CALL(0x209820, 0xBA30D8);
                R.s32(v1, 3);
                global(a0, restart);
                R.s32(v0, 0x590000);
                if (R(a0) != 3)
                    R.s32(v0, R(a0) == 2 ? 2 : 6);
                if (R(a0) == 3 || R(a0) == 2 || R(a0) == 6)
                {
                    R.u64(a0, R(s1));
                    R.s32(a1, 1);
                    PES6_CALL(0xBA1F40, 0xBA3118);
                    if (targetDistance(0xBA3138) == Result::Resumed) return Result::Resumed;
                    R.u64(v1, R.u32(v0));
                    R.s32(at, R(v1) < 0x90001);
                    if (!R(at))
                    {
                        setHalf(step, 0);
                        return Result::Done;
                    }
                }
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - 32252));
                c->f[12] = g.read<float>(R.u32(v0) + 0x10);
                c->f[13] = g.read<float>(R.u32(v0) + 0x18);
                R.u64(a0, R(s1));
                PES6_CALL(0x9B3480, 0xBA42AC);
                setHalf(aim, R.u32(v0));
                R.u64(a0, R(s1));
                R.u64(a1, half(aim));
                R.s32(a2, 8192);
                PES6_CALL(0xA11B40, 0xBA42C0);
                if (brake(0xBA42E4) == Result::Resumed) return Result::Resumed;
                return backToFinish();
            }

            // Step 4. Wait for the stop and countdown before resuming movement.
            Result waitForStop()
            {
                R.u64(a0, R(s1));
                R.s32(a1, 0);
                PES6_CALL(0x979270, 0xBA3168);
                if (!R(v0)) return finish();
                R.s32(v0, byte(timer));
                if (R(v0)) return finish();
                if (transition(0xBA3188) == Result::Resumed) return Result::Resumed;
                if (R(v0))
                {
                    next(9);
                    return finish(0xBA31B0);
                }
                else
                {
                    R.s32(a0, 2);
                    setHalf(phase, 0);
                    PES6_CALL(0xBBB8C0, 0xBA42F8);
                    if (!R(v0))
                    {
                        R.s32(v0, R.u32(s0));
                        R.s32(at, R(v0) < 0x1000000);
                        if (R(at))
                        {
                            R.s32(v1, byte(id));
                            global(v0, taker);
                            if (R(v1) != R(v0))
                            {
                                next(5);
                                PES6_BACK(0xBA4338, 0xBA3E48);
                                return finish();
                            }
                        }
                    }
                    next(1);
                    PES6_BACK(0xBA4344, 0xBA3E48);
                }
                return finish();
            }

            // Step 5. Turn toward the unadjusted bearing, then walk along the detour.
            Result walk()
            {
                loadInfo();
                PES6_CALL(0x209820, 0xBA31B8);
                if (steer(0xBA31C8, 0xBA4354, true) == Result::Resumed) return Result::Resumed;
                R.s32(v0, byte(waitTicks));
                if (R(v0))
                {
                    R.s32(v0, R.u32(v0) - 1);
                    setByte(waitTicks, R.u32(v0));
                    PES6_BACK(0xBA4368, 0xBA3394);
                }
                global(v1, restart);
                R.s32(v0, R(v1) ? 3 : 0x590000);
                if (R(v1) == 2 || R(v1) == 6 || R(v1) == 3)
                {
                    R.s32(v1, byte(id));
                    global(v0, taker);
                    if (R(v1) == R(v0)) return walkBearing();
                }
                R.u64(a0, R(s1));
                R.s32(a1, 768);
                PES6_CALL(0xA0C770, 0xBA33E8);
                if (R(v0))
                {
                    R.u64(a1, half(facing));
                    R.u64(a0, R(s2));
                    R.s32(a2, 512);
                    PES6_CALL(0x9B3220, 0xBA3400);
                    setHalf(facing, R.u32(v0));
                    R.u64(v1, half(facing));
                    setHalf(aim, R.u32(v1));
                    R.s32(v0, g.read<uint8_t>(timing) * 2);
                    setByte(waitTicks, R.u32(v0));
                }
                return walkBearing();
            }

            Result walkBearing()
            {
                if (targetAngle(0xBA342C) == Result::Resumed) return Result::Resumed;
                R.u64(a0, half(aim));
                R.u64(a1, R(v0) & 0xFFFF);
                PES6_CALL(0x9B30B0, 0xBA3438);
                R.u64(v0, (R(v0) & 0xFFFF) < 64);
                if (!R(v0))
                {
                    next(18);
                    return finish(0xBA3454);
                }
                R.u64(a1, half(aim));
                R.u64(a0, R(s1));
                PES6_CALL(0xAA6970, 0xBA4374);
                if (transition(0xBA4380) == Result::Resumed) return Result::Resumed;
                if (R(v0))
                {
                    next(8);
                    PES6_BACK(0xBA43F4, 0xBA3E48);
                    return finish();
                }
                R.s32(v0, byte(waitTicks));
                if (R(v0))
                {
                    return backToFinish();
                }
                R.u64(a1, half(aim));
                R.u64(a0, half(facing));
                PES6_CALL(0x9B3070, 0xBA43B4);
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(at, R.s(v0) < 512);
                if (!R(at))
                {
                    return backToFinish();
                }
                R.s32(v1, R.u32(s0));
                R.s32(v0, R(v1) < 0x100000);
                if (R(v0))
                {
                    return backToFinish();
                }
                next(1);
                PES6_BACK(0xBA43E8, 0xBA3E48);
                return finish();
            }

            // Step 7. Brake, then settle or retarget after the timer expires.
            Result slowDown()
            {
                loadInfo();
                PES6_CALL(0x209820, 0xBA345C);
                if (brake(0xBA3480) == Result::Resumed) return Result::Resumed;
                if (transition(0xBA348C) == Result::Resumed) return Result::Resumed;
                if (R(v0))
                {
                    clearWord(0xB8);
                    R.u64(v1, half(facing));
                    setHalf(aim, R.u32(v1));
                    R.u64(v1, half(ballBearing));
                    setHalf(secondAim, R.u32(v1));
                    next(8);
                    return finish(0xBA34C8);
                }
                R.u64(a0, R(s1));
                R.s32(a1, 1);
                PES6_CALL(0xBA1F40, 0xBA4400);
                if (steer(0xBA4410, 0xBA4628) == Result::Resumed) return Result::Resumed;
                R.s32(v0, byte(timer));
                if (R(v0))
                {
                    return backToFinish();
                }
                R.s32(v0, 0x590000);
                global(a0, timing);
                PES6_CALL(0xBBB8C0, 0xBA45DC);
                R.s32(v0, R.u32(v0) + 10);
                setByte(waitTicks, R.u32(v0));
                R.u64(a1, half(aim));
                R.u64(a0, half(facing));
                PES6_CALL(0x9B30B0, 0xBA45F0);
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(at, R.s(v0) < 65);
                if (R(at))
                {
                    next(5);
                    PES6_BACK(0xBA4618, 0xBA3E48);
                }
                else
                {
                    next(18);
                    PES6_BACK(0xBA460C, 0xBA3E48);
                }
                return finish();
            }

            // Step 8. The restart taker's X and Z come back in the caller's frame.
            Result settle()
            {
                R.s32(v1, 1);
                global(a0, restart);
                if (R(a0) == 1 || R(a0) == 6 || R(a0) == 3 || R(a0) == 2)
                {
                    R.s32(v0, 0x590000);
                    R.s32(a0, g.sp() + 108);
                    global(a2, taker);
                    R.s32(a1, g.sp() + 104);
                    PES6_CALL(0xB798F0, 0xBA4644);
                    c->f[12] = g.read<float>(g.sp() + 108);
                    c->f[13] = g.read<float>(g.sp() + 104);
                    R.u64(a0, R(s1));
                    PES6_CALL(0x9B3480, 0xBA4654);
                    R.u64(a1, R(v0) & 0xFFFF);
                    PES6_BACK(0xBA465C, 0xBA350C);
                }
                else
                {
                    R.s32(v0, 2);
                    R.u64(a1, half(facing));
                }
                setHalf(stopHeading, R.u32(a1));
                R.u64(a0, R(s1));
                PES6_CALL(0x97A6D0, 0xBA3510);
                next(9);
                return finish(0xBA351C);
            }

            // Step 9. Stop completely and check the new target.
            Result stopped()
            {
                R.u64(a0, R(s1));
                R.s32(a1, 0);
                PES6_CALL(0x979270, 0xBA3528);
                if (!R(v0)) return finish();
                clearWord(speed);
                R.u64(a0, R(s1));
                R.s32(a1, 1);
                setHalf(phase, 0);
                PES6_CALL(0xBA1F40, 0xBA3544);
                if (targetDistance(0xBA3564) == Result::Resumed) return Result::Resumed;
                R.s32(v1, R.u32(v0));
                R.s32(v0, R(v1) < 0x10000);
                if (R(v0))
                {
                    next(22);
                    PES6_BACK(0xBA4668, 0xBA3E48);
                    return finish();
                }
                R.u64(v0, R(s2) & 0xFFFF);
                R.s32(at, R.s(v0) < 65);
                if (R(at))
                {
                    next(5);
                    return finish(0xBA3598);
                }
                else
                {
                    R.s32(v0, 0x590000);
                    global(a0, timing);
                    PES6_CALL(0xBBB8C0, 0xBA4674);
                    R.s32(v1, R.u32(v0) + 10);
                    setByte(waitTicks, R.u32(v1));
                    next(18);
                    PES6_BACK(0xBA4688, 0xBA3E48);
                }
                return finish();
            }


            // Step 10. Face a goalpost on the player's side, then clear the motion.
            Result facePost()
            {
                loadInfo();
                PES6_CALL(0x209820, 0xBA35A0);
                R.u64(a0, R(s1));
                PES6_CALL(0x930240, 0xBA35A8);
                R.s32(v1, int16_t(half(side)));
                constant(2, 0xC6526400);
                c->f[3] = ps2::fromInt(int32_t(R.u32(v1)));
                c->f[12] = ps2::mul(c->f[2], c->f[3]);
                c->f[1] = coord(posZ);
                c->f[0] = 0.0f;
                c->f[1] = less(1, 0) ? -1.0f : 1.0f;
                constant(0, 0x446AC000);
                c->f[13] = ps2::mul(c->f[0], c->f[1]);
                R.u64(a0, R(s1));
                PES6_CALL(0x9B3480, 0xBA3604);
                R.u64(a0, half(travel));
                R.u64(a1, R(v0) & 0xFFFF);
                PES6_CALL(0x9B30B0, 0xBA3610);
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(at, R.s(v0) < 9);
                if (R(at))
                {
                    c->f[1] = coord(posZ);
                    c->f[0] = 0.0f;
                    R.s32(a0, atMost(1, 0) ? 0x4000 : 0xC000);
                    R.u64(a1, half(facing));
                    R.s32(a2, 512);
                    PES6_CALL(0x9B3220, 0xBA3650);
                    setHalf(facing, R.u32(v0));
                }
                loadInfo();
                PES6_CALL(0x207D10, 0xBA365C);
                if (!R(v0)) return finish();
                loadInfo();
                PES6_CALL(0x208610, 0xBA366C);
                setHalf(phase, 0);
                R.s32(v1, byte(role));
                if (!R(v1))
                {
                    R.s32(v1, R.u32(s0));
                    R.s32(at, R(v1) < 0x240000);
                    if (R(at))
                    {
                        R.s32(a0, 255);
                        R.s32(v1, 18);
                        setByte(waitTicks, 255);
                        setHalf(step, 18);
                        return Result::Done;
                    }
                }
                R.u64(v0, R(s2) & 0xFFFF);
                R.s32(at, R.s(v0) < 65);
                if (R(at))
                {
                    next(5);
                    return finish(0xBA36C4);
                }
                else
                {
                    R.s32(a0, 30);
                    PES6_CALL(0xBBB8C0, 0xBA4690);
                    R.s32(a0, 18);
                    global(v1, timing);
                    R.s32(v0, R.u32(v1) + R.u32(v0));
                    setByte(waitTicks, R.u32(v0));
                    setHalf(step, 18);
                    PES6_BACK(0xBA46AC, 0xBA3E48);
                }
                return finish();
            }

            // Step 18. Travel and facing can diverge. During the wait look at
            // the ball, or at the corner selected by the restart coordinates.
            Result independentFacing()
            {
                if (steer(0xBA36D4, 0xBA46BC) == Result::Resumed) return Result::Resumed;
                R.s32(v0, byte(waitTicks));
                if (R(v0))
                {
                    R.s32(v1, 3);
                    global(v0, restart);
                    if (R(v0) == 3)
                    {
                        c->f[1] = g.read<float>(0x591E60);
                        c->f[0] = 0.0f;
                        R.s32(a1, less(1, 0) ? -1 : 1);
                        c->f[1] = g.read<float>(0x591E58);
                        c->f[2] = less(1, 0) ? -1.0f : 1.0f;
                        R.s32(v1, 0x46526400);
                        bits(0, R.u32(v1));
                        constant(1, 0x46086400);
                        c->f[12] = ps2::mul(c->f[0], c->f[2]);
                        c->f[0] = ps2::fromInt(int32_t(R.u32(a1)));
                        c->f[13] = ps2::mul(c->f[1], c->f[0]);
                        R.u64(a0, R(s1));
                        PES6_CALL(0x9B3480, 0xBA4770);
                        R.u64(s2, R(v0) & 0xFFFF);
                        PES6_BACK(0xBA4778, 0xBA38E4);
                        R.u64(a1, half(aim));
                    }
                    else
                    {
                        R.u64(s2, half(ballBearing));
                        R.u64(a1, half(aim));
                        PES6_BACK(0xBA4784, 0xBA38E8);
                    }
                }
                else
                {
                    R.s32(v0, R.u32(s0));
                    R.s32(at, R(v0) < 0x64001);
                    R.u64(s2, half(aim));
                    if (R(at))
                    {
                        R.u64(a0, half(facing));
                        R.u64(a1, R(s2));
                        PES6_CALL(0x9B30B0, 0xBA38BC);
                        R.u64(v0, (R(v0) & 0xFFFF) < 72);
                        if (!R(v0))
                        {
                            R.u64(v0, half(facing) + 0x8000);
                            R.u64(s2, R(v0) & 0xFFFF);
                        }
                    }
                    R.u64(a1, half(aim));
                }
                R.u64(a0, R(s1));
                R.u64(a2, R(s2));
                PES6_CALL(0xAA5D60, 0xBA38EC);
                setHalf(secondAim, R.u32(s2));
                R.s32(v0, byte(waitTicks));
                if (R(v0))
                {
                    R.s32(v0, R.u32(v0) - 1);
                    setByte(waitTicks, R.u32(v0));
                    PES6_BACK(0xBA4790, 0xBA3904);
                }
                if (transition(0xBA3908) == Result::Resumed) return Result::Resumed;
                if (R(v0))
                {
                    next(8);
                    return finish(0xBA3930);
                }
                else
                {
                    R.u64(a1, half(facing));
                    R.u64(a0, half(aim));
                    PES6_CALL(0x9B30B0, 0xBA479C);
                    R.u64(v0, R(v0) & 0xFFFF);
                    R.s32(at, R.s(v0) < 16);
                    if (!R(at))
                    {
                        return backToFinish();
                    }
                    R.s32(a0, 10);
                    PES6_CALL(0xBBB8C0, 0xBA47B4);
                    R.s32(v1, R.u32(v0) + 10);
                    setByte(waitTicks, R.u32(v1));
                    next(5);
                    PES6_BACK(0xBA47C8, 0xBA3E48);
                }
                return finish();
            }

            // Step 19. Refresh the bearing when the local countdown runs out.
            Result waitAndTurn()
            {
                R.s32(v0, byte(waitTicks));
                if (R(v0))
                {
                    R.s32(v0, R.u32(v0) - 1);
                    setByte(waitTicks, R.u32(v0));
                    PES6_BACK(0xBA47D4, 0xBA3944);
                    R.s32(v0, byte(waitTicks));
                }
                if (R(v0)) return finish();
                R.u64(a0, R(s1));
                R.s32(a1, 1);
                PES6_CALL(0xBA1F40, 0xBA3954);
                setHalf(phase, 0);
                if (targetAngle(0xBA3968) == Result::Resumed) return Result::Resumed;
                setHalf(aim, R.u32(v0));
                R.u64(a1, half(aim));
                R.u64(a0, half(facing));
                PES6_CALL(0x9B30B0, 0xBA3978);
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(at, R.s(v0) < 48);
                if (R(at))
                {
                    next(5);
                    return finish(0xBA3994);
                }
                else
                {
                    R.s32(a0, 20);
                    PES6_CALL(0xBBB8C0, 0xBA47DC);
                    R.s32(a0, 18);
                    R.s32(v1, g.read<uint8_t>(timing) >> 1);
                    R.s32(v0, R.u32(v1) + R.u32(v0));
                    setByte(waitTicks, R.u32(v0));
                    setHalf(step, 18);
                    PES6_BACK(0xBA47FC, 0xBA3E48);
                }
                return finish();
            }

            // Step 20. Return from beyond the goal line. Outside the posts,
            // aim across the pitch, otherwise move sideways to clear the goal.
            Result returnFromGoal()
            {
                motion(v1);
                R.s32(v0, 913);
                if (R(v1) == 913)
                {
                    R.u64(a0, R(s1));
                    PES6_CALL(0x930240, 0xBA39B8);
                    loadInfo();
                    PES6_CALL(0x207D10, 0xBA39C0);
                    if (!R(v0)) return checkGoalLine();
                }
                c->f[13] = coord(posZ);
                c->f[12] = 0.0f;
                R.u64(a0, R(s1));
                PES6_CALL(0x9B3480, 0xBA39D8);
                setHalf(aim, R.u32(v0));
                c->f[12] = coord(posX);
                absolutePosition(posX, 0x4659BC00);
                if (!less(1, 0))
                {
                    c->f[2] = coord(posZ);
                    absolutePosition(posZ, 0x44896000);
                    if (atMost(1, 0))
                    {
                        c->f[0] = 0.0f;
                        c->f[1] = less(2, 0) ? -1.0f : 1.0f;
                        constant(0, 0x46086400);
                        c->f[13] = ps2::mul(c->f[0], c->f[1]);
                        R.u64(a0, R(s1));
                        PES6_CALL(0x9B3480, 0xBA3AB4);
                        setHalf(aim, R.u32(v0));
                    }
                }
                R.u64(a1, half(aim));
                R.u64(a0, R(s1));
                R.s32(a2, 701);
                PES6_CALL(0xAA4A30, 0xBA3AC8);
                return checkGoalLine();
            }

            Result checkGoalLine()
            {
                absolutePosition(posX, 0x464F6400);
                if (!atMost(1, 0)) return finish();
                global(v0, restart);
                if (!R(v0))
                {
                    R.u64(a1, half(aim));
                    R.u64(a0, R(s1));
                    PES6_CALL(0x97A6D0, 0xBA4808);
                    R.s32(v1, 7);
                    setByte(action, 7);
                    next(11);
                    PES6_BACK(0xBA481C, 0xBA3E48);
                }
                else
                {
                    const bool waiting = byte(waitTicks) != 0;
                    next(waiting ? 5 : 18);
                    return finish(waiting ? 0xBA3B48 : 0xBA3B3C);
                }
                return finish();
            }

            // Step 22. Release outfield players to 7, or hand the keeper's
            // truncated target to 163. The selected taker waits in motion 447.
            Result release()
            {
                R.s32(v1, 3);
                global(a0, restart);
                // v0 retains the last comparison operand until the target refresh.
                R.s32(v0, R(a0) == 3 ? 0x590000 : R.u32(a0));
                if (R(a0) != 3 && R(a0) != 6 && R(a0) != 2 && R(a0) != 1)
                {
                    R.s32(v0, 1);
                    if (R(a0)) return finish();
                    loadInfo();
                    R.s32(a1, 908);
                    motion(v0);
                    if (R(v0) != 908)
                    {
                        c->f[12] = g.read<float>(word(info) + 0x38);
                        PES6_CALL(0x208970, 0xBA4824);
                        R.s32(v1, 7);
                        PES6_BACK(0xBA482C, 0xBA3BB0);
                    }
                    else
                        R.s32(v1, 7);
                    setByte(action, 7);
                    next(28);
                    return finish(0xBA3BB8);
                }
                R.u64(a0, R(s1));
                R.s32(a1, 1);
                setByte(0x103, 0);
                PES6_CALL(0xBA1F40, 0xBA3BC8);
                R.s32(v1, byte(id));
                global(v0, taker);
                R.s32(s0, 0);
                if (R(v1) == R(v0))
                {
                    R.s32(s0, 1);
                }
                else
                {
                    R.s32(v1, 1);
                    global(v0, restart);
                    if (R(v0) == 1)
                    {
                        R.u64(a0, R(s1));
                        PES6_CALL(0xBAB6B0, 0xBA3C00);
                        if (R(v0))
                            R.s32(s0, 1);
                    }
                }
                if (R(s0))
                {
                    loadInfo();
                    R.s32(a1, 447);
                    R.s32(a2, 0);
                    PES6_CALL(0x209A00, 0xBA483C);
                    loadInfo();
                    R.s32(a1, 8);
                    PES6_CALL(0x207390, 0xBA4848);
                    next(25);
                    PES6_BACK(0xBA4854, 0xBA3E48);
                    return finish();
                }
                R.s32(v1, byte(action));
                R.s32(v0, 253);
                if (R(v1) != 253) return finish();
                R.u64(v1, half(step));
                if (R(v1) == 30 || R(v1) == 19 || R(v1) == 20)
                {
                    R.u64(v0, R(v1));
                    return finish();
                }
                R.s32(v0, byte(role));
                if (!R(v0))
                {
                    R.s32(v0, 163);
                    truncate(v1, 0, coord(targetX));
                    setHalf(0x1CE, R.u32(v1));
                    truncate(v1, 0, coord(targetZ));
                    setHalf(0x1D0, R.u32(v1));
                }
                else
                    R.s32(v0, 7);
                setByte(action, R.u32(v0));
                setHalf(step, 0);
                return finish(R(v0) == 163 ? 0xBA3C90 : 0xBA3CA0);
            }

            Result waitForRestart()
            {
                loadInfo();
                PES6_CALL(0x209820, 0xBA3CA8);
                loadInfo();
                PES6_CALL(0x207BE0, 0xBA3CB0);
                return finish();
            }

            // Step 30. Correct X then Z and test both boundaries again after moving.
            Result returnToPitch()
            {
                loadInfo();
                PES6_CALL(0x209820, 0xBA3CC0);
                absolutePosition(posX, 0x46526400);
                if (!atMost(1, 0))
                {
                    c->f[13] = coord(posZ);
                    c->f[12] = 0.0f;
                    R.u64(a0, R(s1));
                    PES6_CALL(0x9B3480, 0xBA4864);
                    setHalf(aim, R.u32(v0));
                    PES6_BACK(0xBA486C, 0xBA3D14);
                }
                absolutePosition(posZ, 0x46086400);
                if (!atMost(1, 0))
                {
                    c->f[12] = coord(posX);
                    c->f[13] = 0.0f;
                    R.u64(a0, R(s1));
                    PES6_CALL(0x9B3480, 0xBA487C);
                    setHalf(aim, R.u32(v0));
                    PES6_BACK(0xBA4884, 0xBA3D60);
                }
                R.u64(a1, half(aim));
                R.u64(a0, R(s1));
                PES6_CALL(0xAA6970, 0xBA3D64);
                R.u64(a0, R(s1));
                R.s32(a1, 256);
                PES6_CALL(0xA0C770, 0xBA3D70);
                if (R(v0))
                {
                    clearWord(speed);
                    PES6_BACK(0xBA488C, 0xBA3D80);
                }
                absolutePosition(posX, 0x46526400);
                if (!atMost(1, 0)) return finish();
                absolutePosition(posZ, 0x46086400);
                if (!atMost(1, 0)) return finish();
                global(v0, restart);
                if (!R(v0))
                {
                    R.u64(a1, half(aim));
                    R.u64(a0, R(s1));
                    PES6_CALL(0x97A6D0, 0xBA4898);
                    R.s32(v1, 7);
                    setByte(action, 7);
                    next(11);
                    PES6_BACK(0xBA48AC, 0xBA3E48);
                }
                else
                {
                    const bool waiting = byte(timer) != 0;
                    next(waiting ? 5 : 18);
                    return finish(waiting ? 0 : 0xBA3E38);
                }
                return finish();
            }


            Result dispatch()
            {
                R.u64(s1, R(a0));
                PES6_CALL(0x9A03A0, 0xBA280C);
                if (targetDistance(0xBA282C) == Result::Resumed) return Result::Resumed;
                R.u64(s0, R(v0));
                if (targetAngle(0xBA2840) == Result::Resumed) return Result::Resumed;
                R.u64(a0, half(facing));
                R.u64(a1, R(v0));
                PES6_CALL(0x9B30B0, 0xBA284C);
                R.u64(s2, R(v0) & 0xFFFF);
                R.u64(a0, R(s1));
                PES6_CALL(0xBA2490, 0xBA2858);
                R.s32(v0, word(info));
                motion(s3);
                R.u64(a0, R(s1));
                PES6_CALL(0xBA1BB0, 0xBA2868);
                if (R(v0)) return Result::Done;

                R.s32(v1, 1);
                global(a0, restart);
                if (R(a0) == 1)
                {
                    R.s32(v1, byte(id));
                    global(v0, taker);
                    if (R(v0) != R(v1))
                    {
                        R.u64(a0, R(s1));
                        PES6_CALL(0xBAB6B0, 0xBA3EA4);
                        if (R(v0))
                        {
                            if (g.backEdge(0xBA2910)) return Result::Resumed;
                            R.s32(v0, 6);
                        }
                        else
                        {
                            R.s32(v0, 4);
                            setByte(gait, 4);
                            PES6_BACK(0xBA3EB8, 0xBA2924);
                            return runStep();
                        }
                    }
                    else
                        R.s32(v0, 6);
                    c->branch_pc = 0xBA2914;
                }
                else if (R(a0) == 3 || R(a0) == 2 || R(a0) == 6)
                {
                    R.s32(v1, byte(id));
                    global(v0, taker);
                    if (R(v0) == R(v1))
                    {
                        R.s32(v0, 6);
                        setByte(gait, 6);
                        PES6_BACK(0xBA3E9C, 0xBA2924);
                        return runStep();
                    }
                    else
                    {
                        R.s32(v1, R.u32(s0));
                        R.s32(v0, R(v1) < 0x640000 ? 4 : 6);
                        c->branch_pc = R(v0) == 4 ? 0xBA28F4 : 0xBA28E8;
                    }
                }
                else
                {
                    R.s32(v0, 4);
                    c->branch_pc = 0xBA28B0;
                }
                setByte(gait, R.u32(v0));

                return runStep();
            }

            Result runStep()
            {
                R.u64(v1, half(step));
                R.s32(v0, R.u32(v1));
                switch (R(v1))
                {
                case 1: return approach();
                case 2: return faceBall();
                case 4: return waitForStop();
                case 5: return walk();
                case 7: return slowDown();
                case 8: return settle();
                case 9: return stopped();
                case 10: return facePost();
                case 18: return independentFacing();
                case 19: return waitAndTurn();
                case 20: return returnFromGoal();
                case 22: return release();
                case 25: return waitForRestart();
                case 30: return returnToPitch();
                default: setHalf(step, 0); [[fallthrough]];
                case 0: return start();
                }
            }
        };

        Result positionForRestart(Guest &g)
        {
            const uint32_t player = g.reg(a0);
            Frame frame{g, 112, 80, 5, 0};
            if (!Guest::isPlainRam(player, sizeof(game::MatchPlayer)) || !frame.enter())
                return Result::Declined;
            Restart state{g, g.ctx(), {g.ctx()}, player};
            if (state.dispatch() == Result::Resumed)
                return Result::Resumed;
            return frame.leafReturn(0xBA48E0);
        }
#undef PES6_CALL
#undef PES6_BACK
    }

    void addClass253Rewrites()
    {
        // The 112-byte frame stays live at checkpoints. Include callees in the verification budget.
        Rewrite r{"Pes6Player_PositionForRestart", "class253", 0xBA27F0, positionForRestart,
                  false, 400000, 50000, 4096, 0, {}};
        r.image = "game";
        r.wholeRam = true;
        add(r);
    }
}
