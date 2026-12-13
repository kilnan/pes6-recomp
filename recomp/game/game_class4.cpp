// Resident animation: 0x27AB50 visits actors -> 0x27ADB0 blends controllers ->
// 0x1314F0 advances a clip -> 0x130370 picks an interval -> 0x130BC0/0x1304E0
// decode keys -> 0x1316F0 interpolates the pose. In game.ovl, 0xACFAB0 sends
// classes 4 and 251 here. The kick at AD73B0 goes through AD2A20 to 284AB0.
//
// Actor 58E5B0 + id*240 (offsets hex): +04 info (+04 attributes, +30 motion,
// +38 float time), +11 slot, +12 team, +16 class, +18 u16 step, +1C speed,
// +26 facing, +4C aim mode, +4D charge, +4E ticks, +98 kick argument, +B0 input.
// s3 holds the actor. s1 = low byte of truncated time, s0 = low byte of twice
// attributes.u16[+08]. Both are sampled before dispatch, even for setup steps.
// Squad 592980 + team*6900 + slot*348: the low seven bits at +79 and +A5
// affect the kick. gp-7DFC points to the ball (+50 speed, +58 heading).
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

        void multiply(R5900Context *c, int32_t x, int32_t y)
        {
            const int64_t product = int64_t(x) * y;
            c->lo = int64_t(int32_t(product));
            c->hi = int64_t(int32_t(product >> 32));
        }

        // false propagates a scheduler stop. true joins the common charge update
        // at AD915C, including when a cancellation has already changed class.
#define PES6_TRY(expr) do { if (!(expr)) return false; } while (0)
#define PES6_CALL(target, site) PES6_TRY(call(target, site))
#define PES6_BACK(site, head) PES6_TRY(back(site, head))

        struct Shot
        {
            Guest &g;
            R5900Context *c;
            Regs R;

            uint32_t player() const { return R.u32(s3); }
            uint32_t info() const { return g.read<uint32_t>(player() + 4); }
            uint32_t ball() const { return g.read<uint32_t>(R.u32(gp) - 0x7DFC); }
            uint32_t byte(uint32_t offset) const { return g.read<uint8_t>(player() + offset); }
            void put(uint32_t offset, uint32_t value) { g.write<uint8_t>(player() + offset, value); }

            bool call(uint32_t target, uint32_t site)
            {
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(target, site);
            }

            bool back(uint32_t site, uint32_t head)
            {
                c->branch_pc = site;
                c->in_delay_slot = false;
                return !g.backEdge(head);
            }

            bool actorCall(uint32_t target, uint32_t site)
            {
                R.u64(a0, R(s3));
                return call(target, site);
            }

            void changeClass(uint32_t next)
            {
                R.s32(v0, next);
                put(0x16, next);
                g.write<uint16_t>(player() + 0x18, 0);
            }

            void addCharge()
            {
                R.s32(v0, byte(0x4D) + 8);
                put(0x4D, R.u32(v0));
            }

            bool held(uint32_t mask = 0x8000)
            {
                R.u64(v0, g.read<uint32_t>(player() + 0xB0) & mask);
                return R(v0) != 0;
            }

            // GCC's unsigned conversion. The negative arm also changes v0/v1.
            float timeAsFloat(int reg)
            {
                uint32_t ticks = R.u32(reg);
                if (int32_t(ticks) >= 0)
                    return ps2::fromInt(ticks);
                R.u64(v0, ticks & 1);
                R.s32(v1, (ticks >> 1) | (ticks & 1));
                const float half = ps2::fromInt(R.u32(v1));
                return ps2::add(half, half);
            }

            bool beforeContact()
            {
                c->f[2] = timeAsFloat(s1);
                c->f[1] = timeAsFloat(s0);
                R.s32(v0, 0x40000000);
                c->f[0] = ps2::sub(c->f[1], 2.0f);
                return R.compare(FPU_C_OLE_S(c->f[2], c->f[0]));
            }

            bool withinMargin(int margin)
            {
                c->f[2] = timeAsFloat(s1);
                R.s32(v0, margin == 2 ? 0x40000000 : 0x40800000);
                c->f[1] = ps2::fromInt(margin);
                c->f[0] = ps2::add(c->f[1], timeAsFloat(s0));
                return R.compare(FPU_C_OLE_S(c->f[2], c->f[0]));
            }

            bool followThrough(uint32_t site, int margin)
            {
                if (withinMargin(margin))
                    return true;
                R.u64(a1, 0);
                return actorCall(0xAD9D40, site);
            }

            bool inWindow()
            {
                R.u64(v1, R(s1) & 255);
                R.u64(v0, R(s0) & 255);
                R.u64(at, R(v0) < R(v1));
                return !R(at);
            }

            void chargeInWindow()
            {
                if (inWindow() && held())
                    addCharge();
            }

            // Input checks before contact. With a1=1 a successful
            // request ends the step immediately. With a1=0 both probes run.
            enum Checks { Full, Pair, Passive, PassiveOnly, PassiveCancel };
            bool checkInput(uint32_t site, Checks checks)
            {
                const bool active = checks == Full || checks == Pair;
                R.s32(a1, active);
                PES6_TRY(actorCall(0xADA450, site));
                if (active && R(v0)) return true;
                R.s32(a1, active);
                site += active ? 20 : 12;
                PES6_TRY(actorCall(0xADA530, site));
                if (active && R(v0)) return true;
                if (checks == Full)
                {
                    R.s32(a1, 1);
                    site += 20;
                    PES6_TRY(actorCall(0xADA3C0, site));
                    if (R(v0)) return true;
                }
                if (checks == PassiveOnly) return true;
                site += active ? 16 : 8;
                PES6_TRY(actorCall(0xADA380, site));
                if (R(v0) || checks == PassiveCancel) return true;
                return actorCall(0xAD11C0, site + 16);
            }

            bool contact(uint32_t site)
            {
                R.s32(a0, info());
                PES6_CALL(0x207E20, site);
                if (!R(v0)) return true;
                R.s32(a1, 1);
                return actorCall(0xA196E0, site + 20);
            }

            bool kick(uint32_t site, int kind)
            {
                R.s32(a3, kind);
                return actorCall(0xAD2A20, site);
            }

            bool aimedKick(uint32_t site, int spread, int kind)
            {
                R.s32(a2, g.read<uint32_t>(player() + 0x98));
                R.s32(a1, spread);
                PES6_TRY(actorCall(0xADB840, site));
                R.u64(a1, g.read<uint16_t>(player() + 0x98));
                R.u64(a2, R(v0) & 0xFFFF);
                return kick(site + 20, kind);
            }

            bool transition(uint32_t site, uint32_t target)
            {
                PES6_TRY(actorCall(0xAD21D0, site));
                return !R(v0) || actorCall(target, site + 16);
            }

            bool recover(uint32_t site)
            {
                R.u64(a1, 0);
                return actorCall(0xAD18C0, site);
            }

            // Steps 0 and 1 fall through into 2 on the same tick.
            bool prepare(uint32_t step)
            {
                if (step == 0)
                {
                    put(0x4D, 16);
                    R.u64(v0, byte(0x24));
                    const bool clearAim = !R(v0);
                    if (!clearAim)
                    {
                        R.u64(v0, byte(0x4C));
                        R.u64(at, R(v0) < 4);
                    }
                    if (clearAim || !R(at))
                    {
                        put(0x4C, 0);
                        PES6_BACK(0xAD919C, 0xAD7188);
                    }
                    put(0x221, 0);
                }
                if (step < 2)
                {
                    R.s32(a1, g.read<uint32_t>(player() + 0x58));
                    R.s32(a0, g.read<uint32_t>(player() + 0x1C));
                    PES6_CALL(0xA13E50, 0xAD7190);
                    g.write(player() + 0xA4, R.u32(v0));
                    R.s32(v0, g.read<uint32_t>(player() + 0x114));
                    g.write<uint16_t>(player() + 0x1CE, R.u32(v0));
                    PES6_TRY(actorCall(0xAD9C60, 0xAD71A4));
                    PES6_TRY(actorCall(0xA15250, 0xAD71AC));
                    PES6_TRY(actorCall(0xA97CC0, 0xAD71B4));
                    put(0x4E, 0);
                    R.s32(v0, 2);
                    g.write<uint16_t>(player() + 0x18, 2);
                }
                R.s32(a1, 7);
                PES6_TRY(actorCall(0x27A600, 0xAD71CC));
                R.s32(v0, 4);
                put(0x66, 4);
                if (held())
                {
                    addCharge();
                    PES6_BACK(0xAD91A8, 0xAD71EC);
                }
                if (held(0x4000))
                {
                    R.s32(v0, 3);
                    put(0x4C, 3);
                    PES6_BACK(0xAD91B0, 0xAD71FC);
                }
                R.u64(a1, 0);
                PES6_TRY(actorCall(0xADA450, 0xAD7200));
                R.u64(a1, 0);
                PES6_TRY(actorCall(0xADA530, 0xAD720C));
                R.u64(a1, 0);
                PES6_TRY(actorCall(0xADA3C0, 0xAD7218));
                R.s32(v0, byte(0x4E) + 1);
                put(0x4E, R.u32(v0));
                PES6_TRY(actorCall(0xA11500, 0xAD722C));
                if (R(v0))
                {
                    changeClass(24);
                    return true;
                }
                return selectMotion();
            }

            // AD91B8. s2 is the target heading, s0 the coarse angle to the
            // ball's travel. s1 records whether selection has already run.
            bool selectMotion()
            {
                PES6_TRY(actorCall(0xA9C660, 0xAD91B8));
                R.u64(s2, R(v0) & 0xFFFF);
                R.s32(v0, ball());
                R.u64(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.u64(a0, g.read<uint16_t>(player() + 0x26));
                PES6_CALL(0x9B30B0, 0xAD91CC);
                R.u64(s1, 0);
                R.u64(s0, R(v0) & 0xFFFF);
                PES6_TRY(actorCall(0xAD0E50, 0xAD91DC));
                if (R(v0))
                {
                    R.u64(a1, 0);
                    PES6_TRY(actorCall(0xA41BE0, 0xAD9314));
                    R.u64(v1, R(v0) & 255);
                    R.s32(v0, 255);
                    R.u64(s1, 1);
                    if (R(v1) != R(v0)) return back(0xAD9324, 0xAD915C);
                    PES6_BACK(0xAD932C, 0xAD91EC);
                }
                R.u64(v0, g.read<uint8_t>(0x591E4C));
                if (!R(v0) || R(s1) || !held() || !belowHalfCharge())
                {
                    R.u64(s1, 1);
                    PES6_TRY(actorCall(0xAE02D0, 0xAD9338));
                    if (R(v0)) return back(0xAD9340, 0xAD915C);
                    R.u64(a0, R(s3));
                    PES6_BACK(0xAD9348, 0xAD9228);
                }
                R.s32(a1, 1);
                PES6_TRY(actorCall(0xAAFFD0, 0xAD9228));
                if (R(v0)) return back(0xAD9230, 0xAD915C);
                R.u64(v1, byte(0));
                R.u64(v0, g.read<uint8_t>(0x591E18));
                if (R(v1) == R(v0))
                {
                    PES6_TRY(actorCall(0xA19FE0, 0xAD9350));
                    R.s32(a0, ball());
                    PES6_BACK(0xAD9358, 0xAD9250);
                }
                else R.s32(a0, ball());

                R.s32(v0, 1);
                R.u64(v1, g.read<uint16_t>(R.u32(a0) + 0x84));
                if (R(v1) == 1)
                {
                    R.u64(v0, g.read<uint16_t>(R.u32(a0) + 0x6E));
                    R.u64(at, R(v0) < 2);
                }
                if (R(v1) != 1 || R(at))
                {
                    R.u64(v0, byte(0x24));
                    if (!R(v0))
                    {
                        PES6_BACK(0xAD9364, 0xAD9270);
                    }
                    else if (g.read<uint8_t>(0x591E4C))
                    {
                        R.u64(v0, g.read<uint8_t>(0x591E4C));
                        PES6_BACK(0xAD9374, 0xAD9270);
                    }
                    else
                    {
                        R.u64(v0, 0);
                        PES6_TRY(actorCall(0xA1DB30, 0xAD937C));
                        R.u64(v0, R(v0) & 255);
                        if (!R(v0))
                        {
                            changeClass(24);
                            return back(0xAD9398, 0xAD915C);
                        }
                        PES6_BACK(0xAD9388, 0xAD9270);
                    }
                }
                R.u64(v0, g.read<uint8_t>(0x591E4C));
                if (!R(v0))
                {
                    R.u64(a0, g.read<uint16_t>(player() + 0x26));
                    R.u64(a1, R(s2));
                    PES6_CALL(0x9B30B0, 0xAD9284);
                    R.u64(v0, (R(v0) & 0xFFFF) < 96);
                    if (!R(v0))
                    {
                        R.u64(v0, R(s0) & 0xFFFF);
                        R.u64(at, R(v0) < 33);
                        if (R(at))
                        {
                            R.s32(v0, byte(0x4E) + 2);
                            put(0x4E, R.u32(v0));
                        }
                    }
                }
                PES6_TRY(actorCall(0xADA380, 0xAD92B8));
                if (R(v0)) return back(0xAD92C0, 0xAD915C);
                R.u64(v1, byte(0x4E));
                R.u64(v0, g.read<uint8_t>(0x591BE4));
                R.u64(at, R(v0) < R(v1));
                if (R(at))
                {
                    R.u64(v1, byte(0));
                    R.u64(v0, g.read<uint8_t>(0x591E4C));
                    if (R(v1) != R(v0))
                    {
                        R.s32(v0, g.read<uint32_t>(player() + 0x114));
                        R.u64(v0, R(v0) < 512);
                        if (!R(v0))
                        {
                            changeClass(1);
                            return back(0xAD930C, 0xAD915C);
                        }
                    }
                }
                if (R(s1)) return back(0xAD93A0, 0xAD915C);
                R.u64(v0, g.read<uint8_t>(0x591E4C));
                if (R(v0) && held())
                {
                    R.u64(v0, byte(0x4D) < 64);
                    if (R(v0)) return back(0xAD93D0, 0xAD915C);
                }
                PES6_TRY(actorCall(0xAE02D0, 0xAD93D8));
                return back(0xAD93E0, 0xAD915C);
            }

            bool belowHalfCharge()
            {
                R.u64(v0, byte(0x4D));
                R.u64(at, R(v0) < 64);
                return R(at);
            }

            bool standardShot() // 16
            {
                chargeInWindow();
                if (beforeContact())
                {
                    PES6_TRY(checkInput(0xAD72FC, Full));
                    if (R(v0)) return true;
                }
                PES6_TRY(contact(0xAD7354));
                if (R(v0))
                {
                    put(0x4C, 0);
                    R.s32(a2, g.read<uint32_t>(player() + 0x98));
                    R.s32(a1, 0x500);
                    PES6_TRY(actorCall(0xADB840, 0xAD7384));
                    R.u64(a2, R(v0) & 0xFFFF);
                    R.u64(v1, g.read<uint16_t>(info() + 0x30));
                    R.s32(v0, R(v1) == 587 ? 6 : 10);
                    R.u64(a1, g.read<uint16_t>(player() + 0x98));
                    PES6_TRY(kick(0xAD73B0, R.u32(v0)));
                }
                PES6_TRY(actorCall(0xAD0B40, 0xAD73B8));
                if (R(v0)) return true;
                PES6_TRY(followThrough(0xAD743C, 2));
                PES6_TRY(transition(0xAD7444, 0xA0C040));
                PES6_TRY(actorCall(0xAB3CB0, 0xAD745C));
                return true;
            }

            // 17 and 34 may request clip 692 and return to class 24.
            bool requestRecovery(uint32_t test, uint32_t request, uint32_t resume)
            {
                PES6_TRY(actorCall(0xBA8610, test));
                if (!R(v0)) return true;
                R.s32(a0, info());
                R.s32(a1, 692);
                R.u64(a2, 0);
                PES6_CALL(0x209540, request);
                changeClass(24);
                return back(request + 16, resume);
            }

            bool splitWindow(uint32_t site, uint32_t resume)
            {
                R.u64(s4, R(s0) & 255);
                R.u64(s2, R(s1) & 255);
                R.u64(v0, R(s2) < R(s4));
                if (R(v0))
                {
                    PES6_TRY(actorCall(0xAB47C0, site));
                    R.u64(at, R.s(s4) < R.s(s2));
                    PES6_BACK(site + 8, resume);
                }
                else R.u64(at, R(s4) < R(s2));
                if (!R(at) && held()) addCharge();
                return true;
            }

            bool recoveryShot(bool second) // 17, 34
            {
                if (second) PES6_TRY(splitWindow(0xAD97CC, 0xAD8814));
                else PES6_TRY(splitWindow(0xAD93E8, 0xAD748C));
                if (beforeContact())
                {
                    PES6_TRY(checkInput(second ? 0xAD88B0 : 0xAD7528, Full));
                    if (R(v0)) return true;
                }
                R.s32(a0, info());
                PES6_CALL(0x207E20, second ? 0xAD8908 : 0xAD7580);
                if (R(v0))
                {
                    R.s32(a1, 1);
                    PES6_TRY(actorCall(0xA196E0, second ? 0xAD891C : 0xAD7594));
                    if (R(v0))
                    {
                        put(0x4C, 0);
                        PES6_TRY(aimedKick(second ? 0xAD8938 : 0xAD9400, 0x400, second ? 2 : 8));
                        if (!second)
                        {
                            R.s32(v0, 3);
                            PES6_BACK(0xAD941C, 0xAD75A8);
                        }
                    }
                    if (!second)
                    {
                        R.s32(v0, 3);
                        put(0x66, 3);
                    }
                }
                if (second)
                {
                    PES6_TRY(actorCall(0xAD0B40, 0xAD8954));
                    if (R(v0)) return true;
                    PES6_TRY(requestRecovery(0xAD8964, 0xAD97E0, 0xAD8974));
                    PES6_TRY(transition(0xAD8974, 0xA0C040));
                    PES6_TRY(actorCall(0xAB3CB0, 0xAD898C));
                    return followThrough(0xAD8A08, 2);
                }
                PES6_TRY(actorCall(0xAD0B40, 0xAD75AC));
                if (R(v0)) return true;
                PES6_TRY(requestRecovery(0xAD75BC, 0xAD9428, 0xAD75CC));
                PES6_TRY(transition(0xAD75CC, 0xA0C040));
                PES6_TRY(actorCall(0xAB3CB0, 0xAD75E4));
                PES6_TRY(recover(0xAD75F0));
                return R(v0) || followThrough(0xAD7674, 2);
            }

            bool scaledShot() // 18
            {
                chargeInWindow();
                if (beforeContact())
                {
                    PES6_TRY(checkInput(0xAD7734, Pair));
                    if (R(v0)) return true;
                }
                PES6_TRY(contact(0xAD7778));
                if (R(v0))
                {
                    PES6_TRY(actorCall(0xA9B990, 0xAD779C));
                    const int32_t value = int32_t(R.u32(v0));
                    std::memcpy(&c->f[0], &value, 4);
                    c->f[12] = ps2::fromInt(value);
                    PES6_CALL(0x1CD9E0, 0xAD77A8);
                    const int32_t root = ps2::truncToInt(c->f[0]);
                    std::memcpy(&c->f[0], &root, 4);
                    multiply(c, 0x2AAAAAAB, root);
                    R.s32(a0, 212u + uint32_t(root / 192));
                    R.s32(v1, g.read<uint32_t>(player() + 0xA8));
                    R.s32(v0, int32_t(R.u32(v1)) / 256);
                    R.s32(s2, R.u32(a0) - R.u32(v0));
                    R.u64(at, R.s(s2) < 233);
                    if (!R(at)) R.s32(s2, 232);
                    R.u64(a1, 0);
                    R.s32(a2, 232);
                    PES6_TRY(actorCall(0xADB840, 0xAD7810));
                    R.u64(a1, R(s2) & 0xFFFF);
                    R.u64(a2, R(v0));
                    PES6_TRY(kick(0xAD7824, 4));
                }
                PES6_TRY(actorCall(0xAD0B40, 0xAD782C));
                if (R(v0)) return true;
                PES6_TRY(transition(0xAD783C, 0xA0BEF0));
                PES6_TRY(actorCall(0xAB3CB0, 0xAD7854));
                return followThrough(0xAD78D0, 2);
            }

            bool motion216() // 19
            {
                chargeInWindow();
                if (beforeContact())
                {
                    PES6_TRY(checkInput(0xAD7990, Pair));
                    if (R(v0)) return true;
                }
                PES6_TRY(contact(0xAD79D4));
                if (R(v0))
                {
                    R.s32(s2, g.read<uint32_t>(player() + 0x98));
                    R.s32(a1, 0x300);
                    R.u64(a2, R(s2));
                    PES6_TRY(actorCall(0xADB840, 0xAD7A04));
                    R.u64(a1, R(s2) & 0xFFFF);
                    R.u64(a2, R(v0));
                    PES6_TRY(kick(0xAD7A18, 6));
                }
                PES6_TRY(actorCall(0xAD0B40, 0xAD7A20));
                if (R(v0)) return true;
                R.s32(a0, info());
                PES6_CALL(0x207D10, 0xAD7A30);
                if (R(v0))
                {
                    R.s32(a0, info());
                    R.s32(v0, 216);
                    R.u64(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                    if (R(v1) == 216)
                    {
                        R.s32(a1, 707);
                        R.s32(a2, 8);
                        PES6_CALL(0x209A00, 0xAD9440);
                        R.s32(a0, info());
                        R.s32(a1, 8);
                        PES6_CALL(0x207390, 0xAD944C);
                        R.s32(v1, 1);
                        R.s32(v0, 24);
                        put(0x16, 1);
                        g.write<uint16_t>(player() + 0x18, 24);
                    }
                    else
                    {
                        PES6_TRY(actorCall(0xAB3CB0, 0xAD7A58));
                    }
                }
                PES6_TRY(transition(0xAD9468, 0xA0BEF0));
                PES6_TRY(recover(0xAD9484));
                if (R(v0)) return back(0xAD948C, 0xAD915C);
                if (withinMargin(4)) return back(0xAD94FC, 0xAD915C);
                R.u64(a1, 0);
                PES6_TRY(actorCall(0xAD9D40, 0xAD9508));
                return back(0xAD9510, 0xAD915C);
            }

            bool aimedShot(int step) // 20, 35, 37
            {
                const bool low = step == 20, high = step == 37;
                chargeInWindow();
                if (beforeContact())
                {
                    PES6_TRY(checkInput(low ? 0xAD7B18 : high ? 0xAD8EF4 : 0xAD8AC8, low ? Passive : Full));
                    if (R(v0)) return true;
                }
                PES6_TRY(contact(low ? 0xAD7B4C : high ? 0xAD8F4C : 0xAD8B20));
                if (R(v0))
                {
                    if (!low) put(0x4C, 0);
                    PES6_TRY(aimedKick(low ? 0xAD7B78 : high ? 0xAD8F7C : 0xAD8B50,
                                       low ? 0x600 : high ? 0x400 : 0x500, low ? 5 : high ? 14 : 8));
                }
                PES6_TRY(actorCall(0xAD0B40, low ? 0xAD7B94 : high ? 0xAD8F98 : 0xAD8B6C));
                if (R(v0)) return true;
                PES6_TRY(actorCall(0xAB3CB0, low ? 0xAD7BA4 : high ? 0xAD8FA8 : 0xAD8B7C));
                PES6_TRY(followThrough(low ? 0xAD7C20 : high ? 0xAD9024 : 0xAD8BF8, low ? 4 : 2));
                return low ? recover(0xAD7C2C) : transition(high ? 0xAD902C : 0xAD8C00, 0xA0C040);
            }

            // Signed multiply-high division, including the HI/LO left by mult.
            uint32_t percent(uint32_t power, int scale)
            {
                const int32_t product = int32_t(power * scale);
                multiply(c, 0x51EB851F, product);
                R.s32(v1, uint32_t(product) >> 31);
                R.s32(v0, product / 100);
                return R.u32(v0) & 255;
            }

            bool motion516() // 22: integer windows, s2 holds contact, s0 holds time
            {
                R.u64(s2, R(s0) & 255);
                R.u64(s0, R(s1) & 255);
                R.u64(at, R(s2) < R(s0));
                if (R(at))
                {
                    R.s32(v0, 3);
                    put(0x66, 3);
                    PES6_BACK(0xAD9518, 0xAD7C74);
                }
                else if (held()) addCharge();
                R.s32(v0, R.u32(s2) - 2);
                R.u64(at, R.s(v0) < R.s(s0));
                if (!R(at))
                {
                    PES6_TRY(checkInput(0xAD7C88, Passive));
                    if (R(v0)) return true;
                }
                R.s32(a0, info());
                PES6_CALL(0x207E20, 0xAD7CBC);
                if (R(v0))
                {
                    R.s32(a1, 1);
                    PES6_TRY(actorCall(0xA196E0, 0xAD9520));
                    if (!R(v0))
                    {
                        PES6_BACK(0xAD9528, 0xAD7CCC);
                    }
                    else
                    {
                        R.s32(a1, 0x400);
                        R.s32(a2, 208);
                        PES6_TRY(actorCall(0xADB840, 0xAD9538));
                        R.u64(s1, R(v0) & 0xFFFF);
                        R.s32(a0, 8);
                        PES6_CALL(0xBBB8C0, 0xAD9544);
                        R.u64(a0, (R.u32(v0) + 212) & 255);
                        R.s32(v0, 516);
                        R.u64(v1, g.read<uint16_t>(info() + 0x30));
                        if (R(v1) == 516) R.u64(a0, percent(R.u32(a0), 110));
                        R.u64(a1, R(a0) & 255);
                        R.u64(a2, R(s1));
                        PES6_TRY(kick(0xAD95B0, 4));
                        R.s32(v0, R.u32(s2) + 4);
                        PES6_BACK(0xAD95B8, 0xAD7CD0);
                    }
                }
                R.s32(v0, R.u32(s2) + 4);
                R.u64(at, R.s(v0) < R.s(s0));
                if (R(at))
                {
                    R.u64(a1, 0);
                    PES6_TRY(actorCall(0xAD9D40, 0xAD7CE0));
                }
                return transition(0xAD7CE8, 0xA0C040);
            }

            uint32_t squadRecord() const
            {
                return 0x592980 + byte(0x12) * 0x6900 + byte(0x11) * 0x348;
            }

            bool ratingBonus(uint32_t site, int base, int range, int dest)
            {
                PES6_CALL(0x288670, site);
                const int32_t rating = int32_t(R.u32(v0));
                multiply(c, 0x66666667, rating);
                R.s32(v1, uint32_t(rating) >> 31);
                R.s32(a0, range);
                R.s32(v0, rating / 10);
                R.s32(dest, base + R.u32(v0));
                PES6_CALL(0xBBB8C0, site + 44);
                R.s32(v0, R.u32(dest) + R.u32(v0));
                return true;
            }

            bool ratedKick() // 24
            {
                R.s32(a1, 0xA00);
                R.s32(a2, 216);
                PES6_TRY(actorCall(0xADB840, 0xAD7E1C));
                R.u64(s2, R(v0) & 0xFFFF);
                const uint32_t record = squadRecord();
                R.s32(v0, 0x592980);
                R.u64(v1, (g.read<uint8_t>(record + 0xA5) & 127) < 95);
                const bool boosted = !R(v1);
                if (boosted)
                {
                    R.s32(a2, byte(0x12) * 105);
                    R.s32(v1, byte(0x11) * 105);
                }
                R.s32(a1, 30);
                R.u64(v0, g.read<uint8_t>(record + 0x79));
                R.u64(a0, R(v0) & 127);
                PES6_TRY(ratingBonus(boosted ? 0xAD7EBC : 0xAD7F00, boosted ? 224 : 212, 4, s4));
                R.u64(s4, R(v0) & 255);
                const uint32_t motion = g.read<uint16_t>(info() + 0x30);
                R.u64(v1, motion);
                R.s32(v0, 690);
                if (motion == 260 || motion == 722 || motion == 275 || motion == 584 || motion == 690)
                {
                    const bool reduced = motion == 275 || motion == 584;
                    R.s32(a0, R.u32(s4) * (reduced ? 7 : 17));
                    R.u64(s4, percent(R.u32(s4), reduced ? 70 : 85));
                    if (motion == 690)
                    {
                        R.s32(a1, 0);
                        R.u64(a0, c->hi);
                        c->f[1] = g.read<float>(0x591E70);
                        c->f[0] = g.read<float>(ball() + 0x7FC);
                        R.s32(v0, ball() + 0x7FC);
                        if (!R.compare(FPU_C_OLE_S(c->f[0], c->f[1])))
                            g.write(R.u32(v0), c->f[1]);
                    }
                }
                R.s32(v1, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(v1) + 0x50));
                R.u64(at, R.s(v0) < 6145);
                if (!R(at))
                {
                    R.u64(a1, g.read<uint16_t>(R.u32(v1) + 0x58));
                    R.u64(a0, R(s2));
                    PES6_CALL(0x9B30B0, 0xAD8074);
                    R.u64(v0, R(v0) & 0xFFFF);
                    R.u64(at, R(v0) < 33);
                    if (R(at))
                    {
                        R.u64(a0, R(s4) & 255);
                        R.u64(s4, percent(R.u32(a0), 92));
                    }
                }
                R.u64(a1, R(s4) & 255);
                R.u64(a2, R(s2));
                return kick(0xAD80D4, 18);
            }

            bool ratedShot() // 24
            {
                R.u64(s4, R(s0) & 255);
                R.u64(s2, R(s1) & 255);
                R.u64(v0, R(s2) < R(s4));
                if (R(v0))
                {
                    PES6_TRY(actorCall(0xAB47C0, 0xAD95C0));
                    R.u64(v1, byte(0));
                    R.u64(v0, g.read<uint8_t>(0x591E4C));
                    if (R(v1) == R(v0))
                    {
                        PES6_BACK(0xAD95D4, 0xAD7D2C);
                    }
                    else
                    {
                        PES6_TRY(actorCall(0xA11500, 0xAD95DC));
                        if (R(v0))
                        {
                            changeClass(24);
                            return back(0xAD95F4, 0xAD915C);
                        }
                        PES6_BACK(0xAD95E4, 0xAD7D2C);
                    }
                }
                else
                {
                    R.s32(v0, 3);
                    put(0x66, 3);
                }
                R.u64(at, R.s(s4) < R.s(s2));
                if (!R(at) && held()) addCharge();
                if (beforeContact())
                {
                    PES6_TRY(checkInput(0xAD7DCC, PassiveCancel));
                    if (R(v0)) return true;
                }
                PES6_TRY(contact(0xAD7DF0));
                if (R(v0)) PES6_TRY(ratedKick());
                PES6_TRY(actorCall(0xAB3CB0, 0xAD80DC));
                PES6_TRY(followThrough(0xAD8158, 4));
                PES6_TRY(transition(0xAD8160, 0xA0C040));
                return recover(0xAD817C);
            }

            bool cancelWindow(uint32_t cancel, uint32_t edge, bool allow64)
            {
                if (held())
                {
                    addCharge();
                    PES6_BACK(edge, cancel);
                }
                PES6_TRY(actorCall(0xADA380, cancel));
                if (!R(v0) && allow64) PES6_TRY(actorCall(0xAD11C0, cancel + 16));
                return true;
            }

            bool ratingShot() // 27
            {
                if (inWindow())
                {
                    PES6_TRY(cancelWindow(0xAD81B8, 0xAD9600, false));
                    if (R(v0)) return true;
                }
                PES6_TRY(contact(0xAD81C8));
                if (R(v0))
                {
                    put(0x4C, 0);
                    const uint32_t record = squadRecord();
                    R.s32(a2, byte(0x12) * 105);
                    R.s32(v1, 0x592980 + byte(0x12) * 0x6900);
                    R.s32(a1, 30);
                    R.u64(v0, g.read<uint8_t>(record + 0x79));
                    R.u64(a0, R(v0) & 127);
                    PES6_TRY(ratingBonus(0xAD8238, 228, 8, s0));
                    R.u64(s0, R(v0) & 0xFFFF);
                    R.s32(a1, 0xA00);
                    R.s32(a2, 192);
                    PES6_TRY(actorCall(0xADB840, 0xAD827C));
                    R.u64(a1, R(s0));
                    R.u64(a2, R(v0));
                    PES6_TRY(kick(0xAD8290, 20));
                }
                PES6_TRY(actorCall(0xAB3CB0, 0xAD8298));
                return true;
            }

            bool randomKick(uint32_t site, int range, int base, int spread, int kind)
            {
                R.s32(a0, range);
                PES6_CALL(0xBBB8C0, site);
                R.s32(v0, R.u32(v0) + base);
                R.u64(s2, R(v0) & 0xFFFF);
                R.s32(a1, spread);
                R.s32(a2, base);
                PES6_TRY(actorCall(0xADB840, site + 24));
                R.u64(a1, R(s2));
                R.u64(a2, R(v0));
                return kick(site + 44, kind);
            }

            bool headingShot() // 28
            {
                chargeInWindow();
                if (beforeContact())
                {
                    PES6_TRY(checkInput(0xAD8358, Full));
                    if (R(v0)) return true;
                }
                PES6_TRY(contact(0xAD83B0));
                if (R(v0))
                {
                    PES6_TRY(randomKick(0xAD83D4, 8, 228, 0x600, 12));
                    R.s32(a2, ball());
                    R.u64(a1, g.read<uint16_t>(R.u32(a2) + 0x58));
                    R.s32(a0, R.u32(a1) - g.read<uint16_t>(player() + 0x26));
                    R.u64(v1, R(a0) & 0xFFFF);
                    R.u64(v0, R(v1) <= 0x8000);
                    g.write<uint8_t>(R.u32(a2) + 0x6C, R.u32(v0));
                }
                R.s32(v0, 0x40000000);
                c->f[1] = 2.0f;
                c->f[0] = timeAsFloat(s0);
                c->f[20] = ps2::add(c->f[1], c->f[0]);
                const int32_t end = ps2::truncToInt(c->f[20]);
                std::memcpy(&c->f[0], &end, 4);
                R.s32(a1, end);
                R.s32(a0, info());
                PES6_CALL(0x207D80, 0xAD8470);
                if (R(v0))
                {
                    R.u64(v0, byte(0x25));
                    if (!R(v0))
                    {
                        R.s32(v0, g.read<uint32_t>(player() + 0xA4));
                        R.u64(v0, R.s(v0) < 7424);
                        if (R(v0)) return finishHeading();
                    }
                    R.s32(a0, info());
                    R.s32(a1, 9);
                    R.u64(a2, 0);
                    PES6_CALL(0x209A00, 0xAD9610);
                    R.s32(a1, g.read<uint32_t>(player() + 0x1C) << 8);
                    multiply(c, int32_t(0xA16B312Fu), int32_t(R.u32(a1)));
                    R.s32(a0, R.u32(a1) >> 31);
                    R.s32(v0, 32);
                    R.s32(v1, uint32_t(c->hi) + R.u32(a1));
                    R.s32(v1, uint32_t(int32_t(R.u32(v1)) >> 7) + R.u32(a0));
                    g.write(player() + 0x20, R.u32(v1));
                    g.write<uint16_t>(player() + 0x18, 32);
                    return back(0xAD964C, 0xAD915C);
                }
                return finishHeading();
            }

            bool finishHeading()
            {
                PES6_TRY(actorCall(0xAB3CB0, 0xAD9654));
                c->f[0] = timeAsFloat(s1);
                if (R.compare(FPU_C_OLE_S(c->f[0], c->f[20])))
                    return back(0xAD968C, 0xAD915C);
                R.u64(a1, 0);
                PES6_TRY(actorCall(0xAD9D40, 0xAD9698));
                return back(0xAD96A0, 0xAD915C);
            }

            bool shortShot(bool reset) // 29, 30
            {
                if (inWindow())
                {
                    PES6_TRY(cancelWindow(reset ? 0xAD84D0 : 0xAD85D0, reset ? 0xAD96AC : 0xAD9704, true));
                    if (R(v0)) return true;
                }
                R.s32(a0, info());
                PES6_CALL(0x207E20, reset ? 0xAD84F0 : 0xAD85F0);
                if (R(v0))
                {
                    R.s32(a1, 1);
                    PES6_TRY(actorCall(0xA196E0, reset ? 0xAD96B4 : 0xAD970C));
                    const uint32_t resume = reset ? 0xAD8500 : 0xAD8600;
                    if (R(v0))
                    {
                        PES6_TRY(randomKick(reset ? 0xAD96C4 : 0xAD971C, 16, 168, 0x800, 2));
                        PES6_BACK(reset ? 0xAD96F8 : 0xAD9750, resume);
                    }
                    else PES6_BACK(reset ? 0xAD96BC : 0xAD9714, resume);
                }
                PES6_TRY(followThrough(reset ? 0xAD8574 : 0xAD8674, 4));
                if (reset)
                {
                    R.s32(a0, info());
                    PES6_CALL(0x207D10, 0xAD857C);
                    if (R(v0))
                    {
                        R.s32(a0, info());
                        PES6_CALL(0x208610, 0xAD858C);
                        changeClass(1);
                    }
                    return true;
                }
                PES6_TRY(transition(0xAD867C, 0xA0C040));
                return recover(0xAD8698);
            }

            bool possessionShot() // 33
            {
                R.u64(s4, R(s0) & 255);
                R.u64(s2, R(s1) & 255);
                R.u64(v0, R(s2) < R(s4));
                if (R(v0))
                {
                    PES6_TRY(actorCall(0xAB47C0, 0xAD9758));
                    R.u64(v1, byte(0));
                    R.u64(v0, g.read<uint8_t>(0x591E19));
                    if (R(v1) == R(v0))
                    {
                        PES6_BACK(0xAD976C, 0xAD86D4);
                    }
                    else
                    {
                        PES6_TRY(actorCall(0xA11500, 0xAD9774));
                        if (R(v0))
                        {
                            changeClass(24);
                            return back(0xAD978C, 0xAD915C);
                        }
                        PES6_BACK(0xAD977C, 0xAD86D4);
                    }
                }
                R.u64(at, R.s(s4) < R.s(s2));
                if (!R(at))
                {
                    PES6_TRY(cancelWindow(0xAD86F0, 0xAD9798, false));
                    if (R(v0)) return true;
                }
                R.s32(a0, info());
                PES6_CALL(0x207E20, 0xAD8700);
                if (R(v0))
                {
                    R.s32(a1, 1);
                    PES6_TRY(actorCall(0xA196E0, 0xAD8714));
                    if (R(v0))
                    {
                        put(0x4C, 0);
                        PES6_TRY(aimedKick(0xAD97A8, 0x500, 8));
                        R.s32(v0, 3);
                        PES6_BACK(0xAD97C4, 0xAD8728);
                    }
                    R.s32(v0, 3);
                    put(0x66, 3);
                }
                PES6_TRY(actorCall(0xAD0B40, 0xAD872C));
                if (R(v0)) return true;
                PES6_TRY(actorCall(0xAB3CB0, 0xAD873C));
                PES6_TRY(transition(0xAD8744, 0xA0BEF0));
                PES6_TRY(recover(0xAD8760));
                return R(v0) || followThrough(0xAD87E4, 2);
            }

            bool motion775() // 36
            {
                chargeInWindow();
                if (beforeContact()) PES6_TRY(checkInput(0xAD8CD0, PassiveOnly));
                PES6_TRY(contact(0xAD8CE4));
                if (R(v0))
                {
                    R.s32(v0, 775);
                    R.u64(v1, g.read<uint16_t>(info() + 0x30));
                    const bool strong = R(v1) == 775;
                    R.s32(a0, 16);
                    PES6_CALL(0xBBB8C0, strong ? 0xAD8D1C : 0xAD8D2C);
                    R.s32(s2, R.u32(v0) + (strong ? 228 : 212));
                    R.s32(a1, 0xA00);
                    R.s32(a2, 176);
                    PES6_TRY(actorCall(0xADB840, 0xAD8D40));
                    R.u64(a1, R(s2) & 0xFFFF);
                    R.u64(a2, R(v0));
                    PES6_TRY(kick(0xAD8D54, 8));
                }
                R.u64(v1, g.read<uint16_t>(info() + 0x30));
                switch (R(v1))
                {
                case 399: case 515: case 563: case 773:
                    PES6_TRY(followThrough(0xAD8E10, 2));
                    break;
                default:
                    R.s32(v0, 773);
                }
                PES6_TRY(transition(0xAD8E1C, 0xA0C040));
                PES6_TRY(actorCall(0xA09330, 0xAD8E34));
                return true;
            }

            bool fixedSpreadShot() // 39
            {
                chargeInWindow();
                if (beforeContact())
                {
                    PES6_TRY(checkInput(0xAD90FC, Passive));
                    if (R(v0)) return true;
                }
                R.s32(a0, info());
                PES6_CALL(0x207E20, 0xAD9130);
                if (!R(v0)) return true;
                R.s32(a1, 1);
                PES6_TRY(actorCall(0xA196E0, 0xAD9144));
                if (!R(v0))
                {
                    R.s32(v0, 3);
                    put(0x66, 3);
                    return true;
                }
                R.s32(a1, 0x800);
                R.s32(a2, 208);
                PES6_TRY(actorCall(0xADB840, 0xAD97FC));
                R.u64(s0, R(v0) & 0xFFFF);
                R.s32(a0, 4);
                PES6_CALL(0xBBB8C0, 0xAD9808);
                R.s32(v0, R.u32(v0) + 192);
                R.u64(a2, R(s0));
                R.u64(a1, R(v0) & 0xFFFF);
                PES6_TRY(kick(0xAD9820, 4));
                return back(0xAD9828, 0xAD915C);
            }

            bool dispatch()
            {
                R.s32(a1, 1);
                R.u64(s3, R(a0));
                PES6_CALL(0x27A600, 0xAD7024);
                R.s32(v0, info());
                R.s32(v1, 1);
                R.s32(a1, -400);
                g.write<uint8_t>(R.u32(v0) + 0x5B, 1);
                PES6_TRY(actorCall(0xA99360, 0xAD703C));

                const uint32_t step = g.read<uint16_t>(player() + 0x18);
                const uint32_t attributes = g.read<uint32_t>(info() + 4);
                const int32_t time = ps2::truncToInt(g.read<float>(info() + 0x38));
                std::memcpy(&c->f[0], &time, 4);
                R.s32(v0, step);
                R.s32(a1, time);
                R.u64(s1, R(a1) & 255);
                R.s32(a0, g.read<uint16_t>(attributes + 8) * 2);
                R.u64(s0, R(a0) & 255);

                // Step 16 compares against a0, leaving the previous test (17)
                // in v1. Unmatched steps fall through the test against 1.
                if (step < 16)
                {
                    R.s32(a0, 16);
                    R.s32(v1, step == 2 ? 2 : 1);
                    return step > 2 || prepare(step);
                }
                R.s32(v1, step == 16 ? 17 : step);
                switch (step)
                {
                case 16: PES6_TRY(actorCall(0x937180, 0xAD724C)); return standardShot();
                case 17: PES6_TRY(actorCall(0x937180, 0xAD746C)); return recoveryShot(false);
                case 18: PES6_TRY(actorCall(0x937180, 0xAD7684)); return scaledShot();
                case 19: PES6_TRY(actorCall(0x937180, 0xAD78E0)); return motion216();
                case 20: PES6_TRY(actorCall(0x937180, 0xAD7A68)); return aimedShot(20);
                case 22: PES6_TRY(actorCall(0x937180, 0xAD7C3C)); return motion516();
                case 24: PES6_TRY(actorCall(0x937180, 0xAD7D08)); return ratedShot();
                case 27: PES6_TRY(actorCall(0x937180, 0xAD818C)); return ratingShot();
                case 28: PES6_TRY(actorCall(0x937180, 0xAD82A8)); return headingShot();
                case 29: PES6_TRY(actorCall(0x937180, 0xAD84A4)); return shortShot(true);
                case 30: PES6_TRY(actorCall(0x937180, 0xAD85A4)); return shortShot(false);
                case 32: PES6_TRY(actorCall(0x937180, 0xAD86A8)); return true;
                case 33: PES6_TRY(actorCall(0x937180, 0xAD86B8)); return possessionShot();
                case 34: PES6_TRY(actorCall(0x937180, 0xAD87F4)); return recoveryShot(true);
                case 35: PES6_TRY(actorCall(0x937180, 0xAD8A18)); return aimedShot(35);
                case 36: PES6_TRY(actorCall(0x937180, 0xAD8C20)); return motion775();
                case 37: PES6_TRY(actorCall(0x937180, 0xAD8E44)); return aimedShot(37);
                case 39: PES6_TRY(actorCall(0x937180, 0xAD904C)); return fixedSpreadShot();
                default:
                    R.s32(a0, 16);
                    R.s32(v1, 1);
                    return true;
                }
            }

            bool finish()
            {
                R.u64(v0, byte(0x4D));
                R.u64(at, R(v0) <= 128);
                if (!R(at))
                {
                    R.s32(v0, 128);
                    put(0x4D, 128);
                    PES6_BACK(0xAD9830, 0xAD916C);
                }
                R.u64(a1, byte(0x4D));
                PES6_TRY(actorCall(0xADA160, 0xAD9170));
                PES6_TRY(actorCall(0xAABED0, 0xAD9178));
                R.u64(a1, 0);
                PES6_TRY(actorCall(0xA9E2C0, 0xAD9184));
                PES6_TRY(actorCall(0xAA1110, 0xAD918C));
                return true;
            }
        };

        Result shoot(Guest &g)
        {
            Frame frame{g, 112, 96, 5, 1};
            if (!Guest::isPlainRam(g.reg(a0), sizeof(game::MatchPlayer)) || !frame.enter())
                return Result::Declined;
            Shot shot{g, g.ctx(), {g.ctx()}};
            if (!shot.dispatch() || !shot.finish())
                return Result::Resumed;
            return frame.leafReturn(0xAD9850);
        }
#undef PES6_BACK
#undef PES6_CALL
#undef PES6_TRY
    }

    void addClass4Rewrites()
    {
        Rewrite r{"Pes6Player_Shoot", "class4", 0xAD7000, shoot,
                  false, 800000, 100000, 8192, 0, {}};
        r.image = "game";
        r.wholeRam = true;
        add(r);
    }
}
