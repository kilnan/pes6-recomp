// 0x27AB50 visits the actors -> 0x27ADB0 blends controllers -> 0x1314F0 advances
// the clip -> 0x130370 picks an interval -> 0x130BC0/0x1304E0 load the keys
// -> 0x1316F0 interpolates the pose. Upstream, 0xACFAB0 calls this game.ovl
// handler for class 24. It requests motions on the actor's info record (+04,
// info +04 attributes, +30 motion id, +38 sample time).
//
// Actors at 58E5B0, stride 240. +16 class (byte), +18 step and +1A queued
// action (halfwords), +1C speed, +20 saved speed, +26 facing, +28 travel,
// +5C speed adjustment, +62 countdown. +E0/E8 position X/Z, +F0/F8 velocity.
// +10C bearing to ball, +110/+114 ball distance measures, +128 halfword
// bearings and +158 word distances indexed by actor id. Ball at *(gp-32252),
// +58 heading, +84 state, +47C/B7C predicted X/Z arrays. Offsets in hex.
// s2 keeps the player, s1/s0 the entry bearing and distance across calls.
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

        constexpr uint32_t high59 = 0x590000, timing = 0x591BE4, mode = 0x591C09;
        constexpr uint32_t owner = 0x591E18, lastTouch = 0x591E19;
        constexpr uint32_t attached = 0x591E4C, keeperHolds = 0x591F14;
        constexpr uint32_t restart = 0x591F24, clockTicks = 0x5926D8, horizon = 0x5926EC;
        constexpr uint32_t infoPtr = 4, role = 0x10, action = 0x16, step = 0x18, queued = 0x1A;
        constexpr uint32_t speed = 0x1C, savedSpeed = 0x20, facing = 0x26, travel = 0x28;
        constexpr uint32_t adjustment = 0x5C, timer = 0x62, bearing = 0x10C, distance = 0x110;
        constexpr uint32_t ballRange = 0x114, actorBearings = 0x128, actorDistances = 0x158;
        constexpr uint32_t lengthLimit = 0x46526400, widthLimit = 0x46086400;

        struct Recovery
        {
            Guest &g;
            R5900Context *c;
            Regs R;
            uint32_t p;

            uint32_t byte(uint32_t field) const { return g.read<uint8_t>(p + field); }
            uint32_t half(uint32_t field) const { return g.read<uint16_t>(p + field); }
            uint32_t word(uint32_t field) const { return g.read<uint32_t>(p + field); }
            uint32_t info() const { return word(infoPtr); }
            uint32_t motion() const { return g.read<uint16_t>(info() + 0x30); }
            uint32_t ball() const { return g.read<uint32_t>(R.u32(gp) - 32252); }
            uint32_t ballState() const { return g.read<uint16_t>(ball() + 0x84); }
            void setStep(uint32_t n) { g.write<uint16_t>(p + step, n); }
            void changeAction(uint32_t id)
            {
                g.write<uint8_t>(p + action, id);
                setStep(0);
            }
            void slot(uint32_t site)
            {
                c->branch_pc = site;
                c->in_delay_slot = false;
            }
            bool call(uint32_t target, uint32_t site)
            {
                slot(site);
                return g.call(target, site);
            }
            bool playerCall(uint32_t target, uint32_t site)
            {
                R.u64(a0, R(s2));
                return call(target, site);
            }
            bool infoCall(uint32_t target, uint32_t site)
            {
                R.s32(a0, info());
                return call(target, site);
            }
            bool requestMotion(uint32_t id, uint32_t site, uint32_t blend = 0)
            {
                R.s32(a0, info());
                R.s32(a1, id);
                R.s32(a2, blend);
                return call(0x209A00, site);
            }
            bool randomDelay(uint32_t site)
            {
                R.s32(a0, 8);
                if (!call(0xBBB8C0, site))
                    return false;
                R.s32(a0, R.u32(v0) + 16);
                return call(0x2AE670, site + 8);
            }
            uint32_t actorIndex(uint32_t id)
            {
                c->lo = id / actorCount;
                c->hi = id % actorCount;
                return uint32_t(c->hi);
            }
            // The first result tests for 255. Only a second call supplies the index.
            bool findActor(uint32_t target, uint32_t site, bool byId)
            {
                if (byId)
                {
                    R.u64(a0, byte(0));
                    slot(site == 0xACD728 ? 0xACD080 : 0xACD050);
                    if (!g.call(target, site))
                        return false;
                }
                else if (!playerCall(target, site))
                    return false;
                R.u64(v1, R(v0) & 255);
                R.s32(v0, 255);
                if (R(v1) == 255)
                {
                    R.s32(a0, 1);
                    slot(site + 16);
                }
                else
                {
                    R.u64(a0, byId ? byte(0) : R(s2));
                    if (!call(target, site + 24))
                        return false;
                    R.u64(v1, R(v0) & 255);
                    R.s32(v0, 23);
                    R.u64(a0, actorIndex(R.u32(v1)));
                }
                return true;
            }

            // The field limits are applied after trunc.w.s and wrapping integer negation.
            bool inside(float value, uint32_t limit, uint32_t negateSite)
            {
                int32_t n = ps2::truncToInt(value);
                if (n <= 0)
                {
                    slot(negateSite);
                    n = int32_t(0u - uint32_t(n));
                }
                c->f[1] = ps2::fromInt(n);
                R.s32(v0, limit);
                std::memcpy(&c->f[0], &limit, 4);
                return R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
            }
            bool before(uint32_t threshold, uint32_t convertSite)
            {
                R.s32(v1, high59);
                R.u64(v0, g.read<uint8_t>(threshold));
                c->f[1] = g.read<float>(clockTicks);
                c->f[0] = ps2::fromInt(R.u32(v0));
                slot(convertSite);
                return R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
            }
            bool smallAngle(uint32_t limit)
            {
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R(v0) < limit);
                return R(at);
            }
            bool belowSpeed(uint32_t base)
            {
                R.u64(a0, byte(adjustment));
                R.s32(a1, word(speed));
                R.s32(v1, 12 * R.u32(a0));
                R.s32(v0, base - R.u32(v1));
                R.u64(at, R.s(a1) < R.s(v0));
                return R(at);
            }
            bool brake(uint32_t site)
            {
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - 32420));
                if (site != 0xACD718)
                    R.s32(v1, 0x44800000);
                c->f[1] = 1024;
                const int32_t amount = ps2::truncToInt(ps2::mul(c->f[1], g.read<float>(R.u32(v0))));
                std::memcpy(&c->f[0], &amount, 4);
                R.s32(a1, amount);
                return playerCall(0xB00970, site);
            }
            bool squadRating(uint32_t field, uint32_t base, uint32_t site)
            {
                R.s32(a2, 105 * byte(0x12));
                R.s32(v1, 0x592980 + 256 * R.u32(a2));
                R.u64(v0, g.read<uint8_t>(R.u32(v1) + 0x348 * byte(0x11) + field));
                R.s32(a1, base);
                R.u64(a0, R(v0) & 127);
                return call(0x288670, site);
            }
            int32_t ratingTenths()
            {
                const int32_t rating = int32_t(R.u32(v0));
                const int64_t product = int64_t(0x66666667) * rating;
                c->lo = int64_t(int32_t(product));
                c->hi = int64_t(int32_t(product >> 32));
                return rating / 10;
            }

            // Forward joins at DDE8 are free. The blocks laid out after the common
            // tail jump back to it, sometimes via an additional local checkpoint.
            Result backToReview(uint32_t site = 0)
            {
                if (site)
                    slot(site);
                return g.backEdge(0xACDDE8) ? Result::Resumed : review();
            }
            Result updateMovement()
            {
                if (!playerCall(0xA99850, 0xACE080))
                    return Result::Resumed;
                R.s32(v0, 3);
                g.write<uint8_t>(p + 0x66, 3);
                if (!playerCall(0x997EF0, 0xACE090))
                    return Result::Resumed;
                if (R(v0) && (!playerCall(0xAAC070, 0xACE0A0) || !playerCall(0xA1DB30, 0xACE0A8)))
                    return Result::Resumed;
                R.u64(v0, half(travel));
                g.write<uint16_t>(p + 0x42, R.u32(v0));
                return playerCall(0xAA1110, 0xACE0B8) ? Result::Done : Result::Resumed;
            }

            // DDE8: reconsider a still-active recovery after the sub-action.
            Result review()
            {
                R.u64(v1, byte(0));
                R.u64(v0, g.read<uint8_t>(attached));
                if (R(v1) == R(v0) && (!g.call(0xAB3390, 0xACF010) || g.backEdge(0xACDDFC)))
                    return Result::Resumed;
                R.u64(v1, g.read<uint8_t>(mode));
                R.s32(v0, 5);
                R.s32(s3, 1);
                slot(0xACDE08);
                if (R(v1) == 5)
                {
                    if (!g.call(0xB29CB0, 0xACF020))
                        return Result::Resumed;
                    if (R(v0))
                    {
                        R.u64(s3, 0);
                        slot(0xACF030);
                    }
                    if (g.backEdge(0xACDE24))
                        return Result::Resumed;
                }
                else if (g.read<uint8_t>(keeperHolds))
                    R.u64(s3, 0);

                R.u64(v1, byte(action));
                R.s32(v0, 24);
                if (R(v1) != 24)
                    return updateMovement();
                if (!g.call(0xA07B40, 0xACDE34))
                    return Result::Resumed;
                if (!R(v0))
                    return updateMovement();
                R.u64(v0, byte(0x46));
                if (R(v0))
                    return updateMovement();
                R.u64(v1, motion());
                R.s32(v0, R(v1) == 706 ? 706 : 36);
                if (R(v1) == R(v0))
                    return updateMovement();
                R.u64(v1, half(step));
                R.s32(v0, R(v1) == 3 ? 3 : 7);
                if (R(v1) == R(v0) || !R(s3))
                    return updateMovement();

                R.u64(v0, g.read<uint8_t>(attached));
                if (R(v0))
                {
                    R.u64(a0, R(s2));
                    slot(0xACDE9C);
                    if (!g.call(0xA09950, 0xACF038))
                        return Result::Resumed;
                    R.s32(v1, 1);
                    if (R(v0) == 1)
                    {
                        R.u64(a0, half(facing));
                        R.u64(a1, R(s1));
                        PES6_CALL(0x9B30B0, 0xACF050);
                        if (smallAngle(65))
                        {
                            R.u64(at, R.s(s0) < 0x90000);
                            if (R(at) && !before(0x5926E8, 0xACF090))
                                return approach();
                        }
                    }
                    if (g.backEdge(0xACDEA4))
                        return Result::Resumed;
                }
                const auto opponent = g.read<uint8_t>(0x591E4F + 2 * (byte(0x13) ^ 1));
                R.s32(a0, opponent == 255 ? actorStride : actorStride * actorIndex(opponent));
                R.s32(v1, actors);
                R.s32(s3, actors + R.u32(a0));
                R.u64(v0, g.read<uint8_t>(attached));
                slot(0xACDEF4);
                if (R(v0))
                {
                    R.s32(v0, 5);
                    R.u64(v1, ballState());
                }
                if (!R(v0) || R(v1) == 5)
                {
                    if (!playerCall(0x997EF0, 0xACF0D0))
                        return Result::Resumed;
                    if (!R(v0))
                        return retryLooseBall();
                    R.u64(v0, byte(0x46));
                    if (R(v0))
                        return retryLooseBall();
                    R.u64(v1, ballState());
                    R.s32(v0, 4);
                    if (R(v1) != 4 && belowSpeed(6400))
                    {
                        R.u64(v0, R.s(a1) < 2048);
                        bool nearer = R(v0);
                        if (!nearer)
                        {
                            R.s32(v1, g.read<uint32_t>(R.u32(s3) + distance));
                            R.s32(v0, word(distance));
                            R.u64(at, R(v0) < R(v1));
                            nearer = R(at);
                        }
                        if (nearer && !before(horizon, 0xACF160))
                        {
                            R.u64(a0, half(facing));
                            R.u64(a1, R(s1));
                            PES6_CALL(0x9B30B0, 0xACF194);
                            if (smallAngle(61))
                                return approach(false);
                        }
                    }
                    return retryLooseBall();
                }
                return looseBall();
            }
            Result retryLooseBall()
            {
                return g.backEdge(0xACDF10) ? Result::Resumed : looseBall();
            }
            Result approach(bool held = true)
            {
                R.s32(v0, 1);
                changeAction(1);
                PES6_BACK(held ? 0xACF0C8 : 0xACF1B4, 0xACE080);
                return updateMovement();
            }
            Result looseBall()
            {
                R.u64(v0, byte(timer));
                if (R(v0))
                    return updateMovement();
                R.s32(v0, 11);
                R.u64(v1, ballState());
                if (R(v1) != 11 || !belowSpeed(4352))
                    return updateMovement();
                if (!g.call(0xA07B40, 0xACDF58))
                    return Result::Resumed;
                if (!R(v0) || before(0x5926EE, 0xACDF80))
                    return updateMovement();
                R.u64(a0, half(facing));
                R.u64(a1, R(s1));
                PES6_CALL(0x9B30B0, 0xACDFB4);
                if (!smallAngle(57))
                    return updateMovement();
                R.u64(at, R.s(s0) < 0x40000);
                if (!R(at))
                    return updateMovement();
                if (belowSpeed(4352))
                {
                    R.u64(v0, byte(0x46));
                    if (!R(v0))
                    {
                        R.s32(v1, 27);
                        R.s32(v0, 255);
                        changeAction(27);
                        g.write<uint32_t>(p + 0xAC, 255);
                    }
                }
                else
                {
                    R.u64(v1, half(step));
                    if (R(v1) == 2 || R(v1) == 3)
                    {
                        R.u64(v0, R(v1));
                        return updateMovement();
                    }
                    R.s32(v0, 3);
                    R.u64(a0, R(s2));
                    R.u64(a1, 0);
                    PES6_CALL(0xA99F00, 0xACE044);
                    if (R(v0) && !requestMotion(0, 0xACE05C))
                        return Result::Resumed;
                    if (!randomDelay(0xACE064))
                        return Result::Resumed;
                    g.write<uint8_t>(p + timer, R.u32(v0));
                    R.s32(v0, 2);
                    setStep(2);
                }
                return updateMovement();
            }

            // Default entry. If this player owns the ball, update the trajectory first.
            Result chooseRecovery()
            {
                R.u64(v1, byte(0));
                R.u64(v0, g.read<uint8_t>(owner));
                if (R(v1) == R(v0))
                {
                    R.s32(v0, word(speed));
                    R.u64(a0, R(s2));
                    R.u64(a1, half(facing));
                    R.s32(a2, R.u32(v0) + 1024);
                    R.u64(a3, 0);
                    PES6_CALL(0x284E60, 0xACD118);
                    if (!playerCall(0x994EF0, 0xACD120))
                        return Result::Resumed;
                }
                if (!g.call(0xA07B40, 0xACD128))
                    return Result::Resumed;
                if (R(v0) && !before(0x5926E4, 0xACD150))
                {
                    R.u64(v0, g.read<uint8_t>(keeperHolds));
                    if (!R(v0))
                    {
                        R.u64(a1, half(facing));
                        R.u64(a0, half(bearing));
                        PES6_CALL(0x9B30B0, 0xACD194);
                        if (smallAngle(49))
                        {
                            R.u64(v0, word(distance)); // lwu
                            R.u64(at, R(v0) < 0x24000);
                            if (R(at))
                            {
                                R.s32(v0, 7);
                                changeAction(7);
                                slot(0xACD1CC);
                                return review();
                            }
                        }
                    }
                }
                R.u64(a1, half(travel));
                R.u64(a0, half(facing));
                PES6_CALL(0x9B30B0, 0xACE0CC);
                R.u64(a0, R(v0) & 0xFFFF);
                R.u64(at, R(a0) < 33);
                if (R(at))
                {
                    R.s32(v1, word(speed));
                    slot(0xACE0DC);
                    R.u64(v0, R.s(v1) < int32_t(word(0x54)));
                    if (!R(v0))
                    {
                        R.u64(v0, g.read<uint8_t>(keeperHolds));
                        if (R(v0))
                            return runningMotion(false);
                    }
                    if (g.backEdge(0xACE0E4))
                        return Result::Resumed;
                    // a0 survives the detour. The repeated test at E0E4 is always true.
                    R.u64(a0, byte(adjustment));
                    R.s32(a1, word(speed));
                    R.s32(v1, 12 * R.u32(a0));
                    R.s32(v0, 6912 - R.u32(v1));
                    R.u64(at, R.s(v0) < R.s(a1));
                    if (R(at))
                    {
                        if (!requestMotion(408, 0xACE120))
                            return Result::Resumed;
                        setStep(9);
                        R.s32(v0, word(speed));
                        g.write(p + savedSpeed, R.u32(v0));
                        R.s32(a0, info());
                        R.s32(a1, 4);
                        PES6_CALL(0x207390, 0xACE13C);
                        return backToReview();
                    }
                }
                return selectMotion();
            }

            Result selectMotion()
            {
                R.s32(a0, info());
                R.u64(v1, motion());
                switch (R(v1))
                {
                case 106: case 711: case 0: case 422: case 296: case 421: case 299:
                case 276: case 295: case 193: case 274: case 908: case 915:
                    R.s32(v0, R(v1) ? R.u32(v1) : 711);
                    return prepareTurn(0xACE254);
                case 189: case 188:
                    R.s32(v0, R.u32(v1));
                    R.u64(a0, R(s2));
                    R.u64(a1, 0);
                    PES6_CALL(0x979270, 0xACE240);
                    R.s32(v1, 18);
                    setStep(18);
                    return Result::Done;
                case 702: case 703:
                    R.s32(v0, R.u32(v1));
                    R.u64(a1, half(0x34));
                    R.u64(a0, R(s2));
                    R.s32(a2, 701);
                    PES6_CALL(0xAA4A30, 0xACE22C);
                    return Result::Done;
                }
                R.s32(v0, 1);
                R.u64(v1, g.read<uint8_t>(g.read<uint32_t>(R.u32(a0) + 4) + 13) >> 1);
                if (R(v1) == 1)
                    return prepareTurn(0xACE4BC);
                R.u64(a0, half(facing));
                R.u64(a1, half(travel));
                slot(0xACE21C);
                if (!g.call(0x9B30B0, 0xACE288))
                    return Result::Resumed;
                if (!smallAngle(64))
                    return prepareTurn(0xACE4D0);
                R.u64(v0, int32_t(word(speed)) < 3840);
                if (R(v0))
                    return prepareTurn(0xACE4D0);
                R.s32(a0, 1);
                PES6_CALL(0x9E1C90, 0xACE2B0);
                R.u64(v1, R(v0) & 255);
                R.s32(v0, 12);
                if (R(v1) == 12)
                {
                    if (!g.call(0xBF6280, 0xACE2C8))
                        return Result::Resumed;
                    if (!R(v0))
                    {
                        R.s32(v0, 16);
                        setStep(16);
                        return backToReview(0xACE2DC);
                    }
                }
                R.u64(a1, half(travel));
                R.u64(a0, half(facing));
                PES6_CALL(0x9B30B0, 0xACE2E8);
                if (!smallAngle(33))
                {
                    R.s32(v0, 16);
                    setStep(16);
                    return backToReview(0xACE4E4);
                }
                return startSlide();
            }
            Result prepareTurn(uint32_t site)
            {
                R.u64(a0, R(s2));
                slot(site == 0xACE4BC ? 0xACE278 : site);
                if (!g.call(0xA9EEC0, site))
                    return Result::Resumed;
                R.s32(v1, 16);
                setStep(16);
                return Result::Done;
            }

            // E300: duration from speed, squad rating and a random 0..3 adjustment.
            // Switching to 704 preserves the current sample time.
            Result startSlide()
            {
                R.s32(v1, word(speed));
                if (R.s(v1) < 2048)
                {
                    R.s32(v0, 1);
                    g.write<uint8_t>(p + timer, 1);
                    PES6_BACK(0xACE4EC, 0xACE32C);
                }
                else
                    g.write<uint8_t>(p + timer, 1 + (R.u32(v1) - 2048) / 512);
                if (!squadRating(0x6B, 20, 0xACE374))
                    return Result::Resumed;
                R.s32(a1, R.u32(v0) >> 31);
                R.s32(v1, ratingTenths());
                R.s32(v0, 16);
                R.s32(a0, 4);
                R.s32(s3, 16 - R.u32(v1));
                PES6_CALL(0xBBB8C0, 0xACE3A4);
                R.s32(a0, R.u32(s3) + R.u32(v0));
                PES6_CALL(0x2AE670, 0xACE3AC);
                R.u64(v1, R(v0) & 255);
                g.write<uint8_t>(p + timer, byte(timer) + R.u32(v1));
                R.s32(a1, 704);
                R.s32(a0, info());
                R.u64(v0, motion());
                if (R(v0) != 704)
                {
                    c->f[12] = g.read<float>(R.u32(a0) + 0x38);
                    slot(0xACE3D0);
                    if (!g.call(0x208970, 0xACE4F4))
                        return Result::Resumed;
                    R.s32(a0, info());
                    R.s32(a1, 8);
                    PES6_CALL(0x207390, 0xACE500);
                    R.u64(v0, half(step));
                    PES6_BACK(0xACE508, 0xACE3DC);
                }
                else
                    R.u64(v0, half(step));
                R.s32(v0, R.u32(v0) + 1);
                setStep(R.u32(v0));
                PES6_BACK(0xACE3E0, 0xACD1D4);
                return alignTravel();
            }

            // Step 1. A nearby player in the direction of travel can take us to step 7.
            Result alignTravel()
            {
                if (!infoCall(0x207BE0, 0xACD1D4))
                    return Result::Resumed;
                R.s32(v0, 2);
                R.u64(v1, ballState());
                if (R(v1) == 2)
                {
                    const auto id = g.read<uint8_t>(lastTouch);
                    R.s32(a1, id == 255 ? actorStride : actorStride * actorIndex(id));
                    R.s32(a0, actors + R.u32(a1));
                    R.s32(v1, high59);
                    R.u64(v0, g.read<uint8_t>(horizon));
                    c->f[1] = g.read<float>(clockTicks);
                    c->f[0] = ps2::fromInt(R.u32(v0));
                    slot(0xACD248);
                    if (R.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                    {
                        R.u64(v1, g.read<uint8_t>(R.u32(a0)));
                        R.s32(v0, word(actorDistances + 4 * R.u32(v1)));
                        R.u64(at, R(v0) < 0x64001);
                        if (R(at))
                        {
                            R.s32(v0, p + 2 * R.u32(v1));
                            R.u64(a1, g.read<uint16_t>(R.u32(v0) + actorBearings));
                            R.u64(a0, half(travel));
                            PES6_CALL(0x9B30B0, 0xACD2A8);
                            if (smallAngle(33))
                            {
                                g.write<uint8_t>(p + action, 24);
                                setStep(7);
                                R.u64(v0, g.read<uint8_t>(horizon));
                                R.s32(v1, 1);
                                g.write<uint8_t>(p + timer, R.u32(v0));
                                slot(0xACD2DC);
                                return review();
                            }
                        }
                    }
                }
                g.write<uint16_t>(p + travel, half(facing));
                R.s32(v0, 5376);
                R.s32(v1, 12 * byte(adjustment));
                R.u64(a0, R(s2));
                R.s32(a1, 5376 - R.u32(v1));
                R.s32(a2, 24);
                PES6_CALL(0xAFB7C0, 0xACD314);
                R.u64(a0, R(s2));
                R.s32(a1, 1);
                PES6_CALL(0xAD9D40, 0xACD320);
                if (R(v0))
                    return Result::Done;
                if (!g.call(0xA07B40, 0xACE510))
                    return Result::Resumed;
                if (!R(v0) || !projectedInside())
                    return extendTimer(0xACE70C, 16, 0xACE730);
                R.u64(v0, byte(timer));
                if (R(v0))
                    return backToReview();
                R.u64(v1, byte(0x24));
                R.s32(v0, 1);
                if (R(v1) == 1)
                {
                    R.u64(v0, g.read<uint8_t>(0x591BBC));
                    R.u64(at, R(v0) < 3);
                    if (R(at))
                        return extendTimer(0xACE74C, 2, 0xACE770);
                    if (g.backEdge(0xACE688))
                        return Result::Resumed;
                }
                return afterAlignment();
            }
            bool projectedInside()
            {
                if (!inside(g.read<float>(ball() + 0x47C), lengthLimit, 0xACE534))
                    return false;
                R.u64(a0, g.read<uint8_t>(0x5926FC));
                auto axis = [&](uint32_t offset, uint32_t limit, uint32_t site) {
                    c->f[3] = g.read<float>(p + offset + 16);
                    c->f[2] = ps2::fromInt(R.u32(a0));
                    slot(site);
                    c->f_acc = ps2::add(0.0f, g.read<float>(p + offset));
                    return inside(ps2::add(c->f_acc, ps2::mul(c->f[3], c->f[2])), limit, site + 0x44);
                };
                return axis(0xE0, lengthLimit, 0xACE578) && axis(0xE8, widthLimit, 0xACE5F8);
            }
            Result extendTimer(uint32_t site, uint32_t next, uint32_t branch)
            {
                if (!randomDelay(site))
                    return Result::Resumed;
                R.u64(a0, R(v0) & 255);
                R.s32(v0, next);
                R.s32(v1, byte(timer) + R.u32(a0));
                g.write<uint8_t>(p + timer, R.u32(v1));
                setStep(next);
                return backToReview(branch);
            }
            Result afterAlignment()
            {
                R.s32(v0, word(ballRange));
                R.u64(at, R(v0) < 384);
                if (R(at) && !before(0x5926E6, 0xACE6B0))
                {
                    R.u64(a1, half(bearing));
                    R.u64(a0, half(facing));
                    PES6_CALL(0x9B30B0, 0xACE6E4);
                    if (smallAngle(49))
                    {
                        R.s32(v0, 1);
                        changeAction(1);
                        return backToReview(0xACE704);
                    }
                }
                if (!playerCall(0xA09950, 0xACE778))
                    return Result::Resumed;
                R.s32(v1, 1);
                if (R(v0) == 1 && !before(0x5926E6, 0xACE7C0))
                {
                    R.u64(v0, g.read<uint8_t>(attached));
                    if (R(v0))
                    {
                        R.s32(v1, g.read<int16_t>(p + 0x14));
                        R.s32(v0, ball());
                        c->f[0] = 4096;
                        c->f[2] = ps2::fromInt(int32_t(R.u32(v1)));
                        c->f[1] = ps2::mul(c->f[2], g.read<float>(R.u32(v0) + 16));
                        if (R.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                        {
                            R.s32(v0, 1);
                            changeAction(1);
                            return backToReview(0xACE81C);
                        }
                    }
                }
                if (!randomDelay(0xACE824))
                    return Result::Resumed;
                R.u64(v1, R(v0) & 255);
                R.s32(v0, byte(timer) + R.u32(v1));
                g.write<uint8_t>(p + timer, R.u32(v0));
                R.u64(s3, byte(adjustment));
                R.s32(a0, 20);
                PES6_CALL(0x2AE670, 0xACE848);
                R.u64(v0, R.s(s3) < R.s(v0));
                if (R(v0))
                {
                    if (!squadRating(0x6B, 20, 0xACE8AC))
                        return Result::Resumed;
                    R.s32(a0, int16_t(R.u32(v0)));
                    PES6_CALL(0xBBB780, 0xACE8B8);
                    bool turn = R(v0);
                    if (!turn)
                    {
                        R.s32(a0, 3);
                        slot(0xACE8C0);
                        if (!g.call(0xBBB8C0, 0xACE8D4))
                            return Result::Resumed;
                        turn = !R(v0);
                        if (!turn)
                        {
                            if (g.backEdge(0xACE85C))
                                return Result::Resumed;
                        }
                        else
                        {
                            R.s32(v0, 16);
                            PES6_BACK(0xACE8E4, 0xACE8CC);
                        }
                    }
                    else
                        R.s32(v0, 16);
                    if (turn)
                    {
                        setStep(16);
                        return backToReview(0xACE8CC);
                    }
                }
                R.s32(v0, 2);
                setStep(2);
                return backToReview(0xACE860);
            }

            // Steps 2 and 19 share the stop / coast decision at the pitch boundary.
            Result coastOrStop(uint32_t base)
            {
                bool coast = inside(g.read<float>(p + 0xE0), lengthLimit, base + 16);
                if (coast)
                {
                    R.u64(v0, int32_t(word(speed)) < 1024);
                    coast = !R(v0) && inside(g.read<float>(p + 0xE8), widthLimit, base + 96);
                }
                if (coast)
                {
                    R.u64(v0, byte(role));
                    coast = R(v0);
                }
                if (coast)
                {
                    R.s32(v1, 8);
                    R.s32(v0, g.read<uint8_t>(timing) / 2);
                    g.write<uint8_t>(p + timer, R.u32(v0));
                    setStep(8);
                }
                else
                    changeAction(0);
                if (base == 0xACDC14)
                {
                    slot(coast ? 0xACDCC4 : 0xACDCD0);
                    return review();
                }
                return backToReview(coast ? 0xACEA9C : 0xACEAA8);
            }
            Result brakeAndFace()
            {
                if (!g.call(0xA07B40, 0xACD338))
                    return Result::Resumed;
                R.s32(a1, 2);
                R.u64(a0, R(s2));
                if (!R(v0))
                    SET_GPR_VEC(c, a1, GPR_VEC(c, 0)); // movz copies both halves
                PES6_CALL(0xA99F00, 0xACD348);
                if (!R(v0))
                {
                    g.write<uint8_t>(p + timer, 0);
                    slot(0xACD358);
                    return review();
                }
                if (!brake(0xACE904))
                    return Result::Resumed;
                bool slide = before(0x5926F4, 0xACE924);
                if (slide)
                {
                    R.u64(v0, g.read<uint8_t>(attached));
                    slide = !R(v0);
                }
                if (slide)
                {
                    R.s32(a0, info());
                    R.u64(v1, motion());
                    R.s32(v0, 447);
                    slide = R(v1) && R(v1) != 447;
                }
                if (slide)
                {
                    R.s32(v0, word(speed));
                    if (R(v0))
                        R.s32(v0, R(v1) == 274 ? 274 : 897);
                    slide = R(v0) && R(v1) != 274 && R(v1) != 897;
                }
                if (slide)
                {
                    c->f[12] = g.read<float>(R.u32(a0) + 56);
                    R.s32(a1, 704);
                    PES6_CALL(0x208970, 0xACE9A8);
                    g.write<uint16_t>(p + travel, half(facing));
                    R.u64(v0, byte(timer));
                }
                else
                {
                    if (!g.call(0xA07B40, 0xACEAB0))
                        return Result::Resumed;
                    if (R(v0))
                    {
                        R.u64(a0, R(s2));
                        R.u64(a1, R(s1));
                        R.s32(a2, 1);
                        PES6_CALL(0xA11DD0, 0xACEAC8);
                        R.u64(v0, byte(timer));
                        PES6_BACK(0xACEAD0, 0xACE9BC);
                    }
                    else
                    {
                        if (g.backEdge(0xACE9B8))
                            return Result::Resumed;
                        R.u64(v0, byte(timer));
                    }
                }
                if (R(v0))
                    return backToReview();
                if (!g.call(0xA07B40, 0xACE9C4))
                    return Result::Resumed;
                if (!R(v0))
                    return coastOrStop(0xACE9EC);
                R.s32(a0, info());
                R.u64(v0, motion());
                if (R(v0))
                {
                    R.s32(a1, 4);
                    slot(0xACE9DC);
                    if (!g.call(0x207390, 0xACEAD8))
                        return Result::Resumed;
                    g.write<uint8_t>(p + action, 0);
                    PES6_BACK(0xACEAE0, 0xACE9E8);
                }
                else
                    g.write<uint8_t>(p + action, 0);
                setStep(0);
                return backToReview(0xACE9E8);
            }

            // Steps 3 and 80: wait on 408 or stop and track the player on the ball.
            Result trackPossession(bool waiting)
            {
                R.u64(v0, g.read<uint8_t>(keeperHolds));
                if (!R(v0))
                {
                    R.u64(v0, g.read<uint8_t>(attached));
                    if (R(v0))
                    {
                        if (!playerCall(0xA09950, waiting ? 0xACD6AC : 0xACEB80))
                            return Result::Resumed;
                        R.s32(v1, 1);
                        if (R(v0) == 1)
                        {
                            if (!playerCall(0xA0C040, waiting ? 0xACD6C0 : 0xACEB94))
                                return Result::Resumed;
                            return waiting ? review() : backToReview();
                        }
                    }
                }
                if (waiting)
                    return review();
                if (!playerCall(0xA9BB70, 0xACEBB4))
                    return Result::Resumed;
                return backToReview();
            }
            Result finishRun()
            {
                if (!g.call(0x207D10, 0xACD624))
                    return Result::Resumed;
                if (!R(v0))
                {
                    R.u64(a0, R(s2));
                    slot(0xACD62C);
                    if (!g.call(0x937180, 0xACEBA4) || g.backEdge(0xACEB60))
                        return Result::Resumed;
                }
                else
                {
                    R.s32(a0, info());
                    R.s32(v0, 408);
                    R.u64(v1, motion());
                    if (R(v1) == 408)
                    {
                        if (!g.call(0x2084C0, 0xACD648))
                            return Result::Resumed;
                        R.s32(v0, 16);
                        setStep(16);
                        slot(0xACD654);
                        return review();
                    }
                    R.s32(v0, high59);
                    R.u64(a0, g.read<uint8_t>(timing));
                    PES6_CALL(0xBBB8C0, 0xACEB1C);
                    R.s32(v1, g.read<uint8_t>(timing) / 2);
                    R.s32(v0, R.u32(v1) + R.u32(v0));
                    g.write<uint8_t>(p + timer, R.u32(v0));
                    g.write<uint32_t>(p + speed, 0);
                    if (!requestMotion(0, 0xACEB44))
                        return Result::Resumed;
                    R.s32(a0, info());
                    R.s32(a1, 4);
                    PES6_CALL(0x207390, 0xACEB50);
                    setStep(80);
                }
                return trackPossession(false);
            }

            // Step 4. Motion 704 can continue while the timer and both positions
            // allow it. The Z limit here is narrower than in the other tests.
            Result recover704()
            {
                R.u64(v1, motion());
                R.s32(v0, 704);
                if (R(v1) != 704)
                {
                    R.u64(a0, R(s2));
                    slot(0xACD39C);
                    if (!g.call(0x930240, 0xACD53C) || !g.call(0xA07B40, 0xACD544))
                        return Result::Resumed;
                    if (R(v0))
                    {
                        R.s32(v1, info());
                        R.s32(v0, 2 * g.read<uint8_t>(g.read<uint32_t>(R.u32(v1) + 4) + 3));
                        c->f[0] = g.read<float>(R.u32(v1) + 56);
                        c->f[1] = ps2::fromInt(R.u32(v0));
                        if (!R.compare(FPU_C_OLE_S(c->f[0], c->f[1])))
                        {
                            R.s32(v0, 1);
                            changeAction(1);
                            slot(0xACD588);
                            return review();
                        }
                    }
                    if (!infoCall(0x207D10, 0xACEAE8))
                        return Result::Resumed;
                    if (!R(v0))
                        return backToReview();
                    if (!infoCall(0x208610, 0xACEAF8))
                        return Result::Resumed;
                    R.s32(v1, 8);
                    R.u64(v0, g.read<uint8_t>(timing));
                    g.write<uint8_t>(p + timer, R.u32(v0));
                    setStep(8);
                    return backToReview(0xACEB10);
                }
                R.u64(s3, byte(adjustment));
                if (!squadRating(0x6F, 50, 0xACD3F0))
                    return Result::Resumed;
                R.s32(a3, ratingTenths());
                R.s32(v0, 12 * R.u32(s3));
                R.s32(v1, 4864);
                R.u64(a0, R(s2));
                R.s32(a1, 4864 - R.u32(v0));
                R.s32(a2, R.u32(s3) + 28 - R.u32(a3));
                PES6_CALL(0xAFB7C0, 0xACD434);
                R.u64(v0, byte(timer));
                if (R(v0) && inside(g.read<float>(ball() + 0x47C), lengthLimit, 0xACD45C) &&
                    inside(g.read<float>(p + 0xE0), lengthLimit, 0xACD49C) &&
                    inside(g.read<float>(p + 0xE8), 0x46066400, 0xACD4DC))
                    return review();
                if (!requestMotion(709, 0xACD514))
                    return Result::Resumed;
                R.s32(a0, 8);
                PES6_CALL(0xBBB7F0, 0xACD51C);
                R.s32(a0, info());
                R.u64(a1, R(v0));
                PES6_CALL(0x2096E0, 0xACD528);
                R.s32(v0, word(speed));
                g.write(p + savedSpeed, R.u32(v0));
                slot(0xACD534);
                return review();
            }

            // D7D4 and E408: same comparison, different JAL sites. The fallback
            // motion joins the blend call via a backward branch in both copies.
            Result runningMotion(bool fromSeven)
            {
                if (!findActor(0xAA00C0, fromSeven ? 0xACD7D4 : 0xACE408, false))
                    return Result::Resumed;
                R.s32(a0, actors + actorStride * R.u32(a0));
                R.s32(v1, word(ballRange));
                R.s32(v0, g.read<uint32_t>(R.u32(a0) + ballRange));
                R.u64(at, R(v1) < R(v0));
                if (R(at))
                {
                    R.s32(a1, 36);
                    R.u64(v0, g.read<uint16_t>(g.read<uint32_t>(R.u32(a0) + 4) + 48));
                }
                const uint32_t blendSite = fromSeven ? 0xACD854 : 0xACE488;
                if (R(at) && R(v0) != 36)
                {
                    if (!requestMotion(36, fromSeven ? 0xACD848 : 0xACE47C, 4))
                        return Result::Resumed;
                    R.s32(a0, info());
                }
                else
                {
                    if (!requestMotion(408, fromSeven ? 0xACEBF8 : 0xACE4AC))
                        return Result::Resumed;
                    R.s32(a0, info());
                    PES6_BACK(fromSeven ? 0xACEC00 : 0xACE4B4, blendSite);
                }
                R.s32(a1, 4);
                PES6_CALL(0x207390, blendSite);
                R.s32(v1, word(speed));
                g.write(p + savedSpeed, R.u32(v1));
                R.s32(v0, 3);
                setStep(3);
                if (!fromSeven)
                    return backToReview(0xACE49C);
                slot(0xACD868);
                return review();
            }

            // Step 7: follow the nearby actor, then either pick a running motion
            // or turn toward the ball and check who is better placed.
            Result followActor()
            {
                if (!findActor(0xAFBA70, 0xACD728, true))
                    return Result::Resumed;
                R.s32(v1, actorStride * R.u32(a0));
                R.u64(a1, g.read<uint8_t>(actors + R.u32(v1)));
                R.s32(v0, word(actorDistances + 4 * R.u32(a1)));
                R.u64(at, R(v0) < 0x400001);
                R.u64(a0, R(s2));
                if (R(at))
                {
                    PES6_CALL(0x27A5B0, 0xACD794);
                    slot(0xACD79C);
                }
                else
                {
                    R.s32(a1, 1);
                    PES6_CALL(0x27A600, 0xACD7A4);
                }
                R.s32(a0, 40);
                if (!g.call(0xBBB7F0, 0xACD7B0))
                    return Result::Resumed;
                R.s32(a0, info());
                R.u64(a1, R(v0));
                PES6_CALL(0x2096E0, 0xACD7BC);
                R.u64(v0, int32_t(word(speed)) < 6656);
                if (!R(v0))
                    return runningMotion(true);
                R.u64(v0, half(bearing));
                R.u64(a0, R(s2));
                R.u64(a1, 0);
                g.write<uint16_t>(p + 0x2C, R.u32(v0));
                PES6_CALL(0xA99EE0, 0xACEC10);
                if (R(v0))
                {
                    R.u64(a1, half(0x2C));
                    R.u64(a0, R(s2));
                    R.s32(a2, 1);
                    PES6_CALL(0xA11DD0, 0xACEC28);
                }
                if (!playerCall(0xA0E070, 0xACEC30))
                    return Result::Resumed;
                if (!R(v0))
                {
                    R.u64(a0, R(s2));
                    slot(0xACEC38);
                    if (!g.call(0xA0DF40, 0xACEC50))
                        return Result::Resumed;
                    if (!R(v0))
                        return compareRival();
                    if (g.backEdge(0xACEC40))
                        return Result::Resumed;
                }
                R.s32(v0, 1);
                changeAction(1);
                return backToReview(0xACEC48);
            }
            Result compareRival()
            {
                R.u64(a0, byte(0));
                PES6_CALL(0xAFBAB0, 0xACEC60);
                R.u64(a0, R(v0) & 255);
                R.s32(v1, 255);
                uint32_t offset = actorStride;
                if (R(a0) != 255)
                {
                    R.u64(a0, byte(0));
                    PES6_CALL(0xAFBAB0, 0xACEC78);
                    offset = actorStride * actorIndex(R.u32(v0) & 255);
                }
                else
                    slot(0xACEC70);
                R.s32(a0, actors);
                R.s32(s3, actors + offset);
                const uint32_t rival = R.u32(s3);
                R.s32(v1, 157);
                R.u64(a1, g.read<uint8_t>(rival + action));
                if (R(a1) == 157)
                {
                    R.s32(v1, word(actorDistances + 4 * g.read<uint8_t>(rival)));
                    R.u64(at, R(v1) < 0x10001);
                    if (R(at))
                        return Result::Done;
                }
                R.u64(a0, byte(timer));
                if (!R(a0))
                {
                    R.s32(v0, 7);
                    changeAction(7);
                    return backToReview(0xACEE0C);
                }
                R.u64(v1, ballState());
                if (R(v1) == 11)
                {
                    R.u64(v1, g.read<uint8_t>(rival));
                    if (g.read<uint8_t>(lastTouch) == R(v1) && R(a1) != 130 && R(a1) != 157)
                    {
                        R.s32(v1, word(distance));
                        R.s32(v0, g.read<uint32_t>(rival + distance));
                        R.u64(at, R(v1) < R(v0));
                        if (R(at))
                        {
                            R.s32(v0, 1);
                            changeAction(1);
                            return backToReview(0xACED44);
                        }
                    }
                }
                R.s32(v0, g.read<uint8_t>(timing) - 10);
                R.u64(at, R.s(a0) < R.s(v0));
                if (R(at))
                {
                    R.u64(v0, g.read<uint8_t>(attached));
                    if (R(v0))
                    {
                        if (!playerCall(0xA09950, 0xACED74))
                            return Result::Resumed;
                        R.s32(v1, 1);
                        if (R(v0) == 1)
                        {
                            changeAction(1);
                            return backToReview(0xACED8C);
                        }
                    }
                }
                R.u64(v1, byte(timer));
                R.s32(v0, g.read<uint8_t>(timing) - 10);
                R.u64(at, R.s(v1) < R.s(v0));
                if (!R(at))
                    return backToReview();
                R.s32(v0, g.read<uint32_t>(rival + distance));
                R.s32(v1, word(distance));
                R.u64(at, R(v1) < R(v0));
                if (!R(at))
                    return backToReview();
                R.s32(v0, ball());
                R.u64(a1, g.read<uint16_t>(R.u32(v0) + 88));
                R.u64(a0, half(bearing));
                PES6_CALL(0x9B30B0, 0xACEDCC);
                R.u64(v0, (R(v0) & 0xFFFF) < 96);
                if (R(v0))
                    return backToReview();
                R.s32(v0, word(distance));
                R.u64(at, R(v0) < 0x40000);
                if (!R(at))
                    return backToReview();
                R.s32(v0, 1);
                changeAction(1);
                return backToReview(0xACEE00);
            }

            // Steps 16/17. During selected restarts the target is supplied as
            // two floats in the caller's frame. Step 17 keeps the current facing.
            Result turnToTarget(bool keepFacing)
            {
                if (keepFacing)
                    R.u64(s3, half(facing));
                else
                {
                    R.u64(a0, g.read<uint8_t>(restart));
                    R.s32(v1, 1);
                    if ((R(a0) >= 1 && R(a0) <= 3) || R(a0) == 6)
                    {
                        R.u64(v0, g.read<uint8_t>(0xCBCC62));
                        if (!R(v0))
                        {
                            R.s32(v0, high59);
                            R.s32(a0, g.sp() + 92);
                            R.u64(a2, g.read<uint8_t>(0x591E4D));
                            R.s32(a1, g.sp() + 88);
                            PES6_CALL(0xB798F0, 0xACD978);
                            c->f[12] = g.read<float>(g.sp() + 92);
                            c->f[13] = g.read<float>(g.sp() + 88);
                            if (!playerCall(0x9B3480, 0xACD988))
                                return Result::Resumed;
                            R.u64(s3, R(v0) & 0xFFFF);
                        }
                        else
                            R.u64(s3, half(bearing));
                    }
                    else
                    {
                        R.s32(v0, 6);
                        R.u64(s3, half(bearing));
                    }
                }
                if (!randomDelay(keepFacing ? 0xACDA04 : 0xACD99C))
                    return Result::Resumed;
                if (int32_t(R.u32(v0)) < 0)
                    R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);
                g.write<uint8_t>(p + timer, R.u32(v1));
                R.u64(a1, R(s3));
                if (!playerCall(0x97A6D0, keepFacing ? 0xACDA2C : 0xACD9C4))
                    return Result::Resumed;
                if (!byte(0x46) && !byte(role) && !motion())
                {
                    R.u64(v0, 0);
                    if (!playerCall(0xC1EE80, keepFacing ? 0xACDA5C : 0xACD9F4))
                        return Result::Resumed;
                    return review();
                }
                R.s32(v0, 18);
                setStep(18);
                return backToReview(keepFacing ? 0xACEE24 : 0xACEE18);
            }

            Result finishTurn()
            {
                if (!findActor(0xAFBA70, 0xACDA6C, true))
                    return Result::Resumed;
                R.s32(v1, actorStride * R.u32(a0));
                R.s32(v0, actors + R.u32(v1));
                if (R(s2) != R(v0))
                {
                    R.u64(a1, g.read<uint8_t>(R.u32(v0)));
                    R.s32(v0, word(actorDistances + 4 * R.u32(a1)));
                    R.u64(at, R(v0) < 0x24001);
                    if (R(at) && !playerCall(0x27A5B0, 0xACDAE0))
                        return Result::Resumed;
                }
                R.u64(a0, R(s2));
                R.u64(a1, 0);
                PES6_CALL(0x979270, 0xACDAEC);
                R.s32(v0, word(speed));
                if (!R(v0))
                {
                    if (!g.call(0xA07B40, 0xACEE2C))
                        return Result::Resumed;
                    if (R(v0))
                        return returnToPlay(false);
                    R.s32(v0, half(step) + 1);
                    setStep(R.u32(v0));
                    PES6_BACK(0xACEEB8, 0xACDB00);
                }
                R.u64(a0, R(s2));
                R.s32(a1, 22);
                PES6_CALL(0xA02250, 0xACDB04);
                if (!playerCall(0xA01560, 0xACDB0C))
                    return Result::Resumed;
                return R(v0) ? Result::Done : review();
            }

            // EE3C and EF5C. Only the step-18 copy clears the queued action.
            Result returnToPlay(bool fromPrediction)
            {
                R.s32(v0, 1);
                g.write<uint8_t>(p + 0x66, 1);
                R.u64(v1, byte(0));
                R.s32(v0, R(v1) == 1 ? 1 : 12);
                if (R(v1) == 1 || R(v1) == 12)
                {
                    if (!playerCall(0xC1EE80, fromPrediction ? 0xACEF94 : 0xACEEC0))
                        return Result::Resumed;
                    if (fromPrediction)
                        return backToReview();
                    R.s32(v0, 255);
                    PES6_BACK(0xACEEC8, 0xACEEAC);
                }
                else
                {
                    R.s32(a0, info());
                    R.u64(v0, motion());
                    if (R(v0))
                    {
                        R.u64(a1, 0);
                        R.u64(a2, 0);
                        PES6_CALL(0x209A00, fromPrediction ? 0xACEFA4 : 0xACEED0);
                        if (fromPrediction)
                        {
                            g.write<uint8_t>(p + action, 0);
                            PES6_BACK(0xACEFAC, 0xACEF8C);
                        }
                        else
                        {
                            R.u64(v0, byte(0x24));
                            PES6_BACK(0xACEED8, 0xACEE70);
                        }
                    }
                    else if (fromPrediction)
                        g.write<uint8_t>(p + action, 0);
                    else
                        R.u64(v0, byte(0x24));
                    if (fromPrediction)
                    {
                        setStep(0);
                        return backToReview(0xACEF8C);
                    }
                    bool approachBall = false;
                    if (!R(v0))
                    {
                        R.u64(v0, g.read<uint8_t>(keeperHolds));
                        if (R(v0))
                        {
                            if (!playerCall(0x997EB0, 0xACEE88))
                                return Result::Resumed;
                            approachBall = R(v0);
                        }
                    }
                    if (approachBall)
                    {
                        R.s32(v1, 1);
                        g.write<uint8_t>(p + action, 1);
                        setStep(48);
                    }
                    else
                    {
                        R.s32(v0, 7);
                        changeAction(7);
                        PES6_BACK(0xACEEE8, 0xACEEA8);
                    }
                    R.s32(v0, 255);
                }
                g.write<uint16_t>(p + queued, 255);
                return backToReview(0xACEEAC);
            }

            // Step 19. Turn from the predicted ball bearing toward the player's
            // facing by at most an eighth of a turn. Network play can reset the wait.
            Result facePrediction()
            {
                R.s32(v1, ball());
                R.s32(v0, R.u32(v1) + 4 * g.read<uint8_t>(horizon));
                c->f[12] = g.read<float>(R.u32(v0) + 0x47C);
                c->f[13] = g.read<float>(R.u32(v0) + 0xB7C);
                if (!playerCall(0x9B3480, 0xACDB40))
                    return Result::Resumed;
                R.u64(a0, half(facing));
                R.u64(a1, R(v0) & 0xFFFF);
                R.s32(a2, 8192);
                PES6_CALL(0x9B32D0, 0xACDB50);
                R.u64(s3, R(v0) & 0xFFFF);
                R.u64(v0, g.read<uint8_t>(attached));
                bool network = !R(v0);
                if (network)
                {
                    R.s32(v1, 5);
                    R.u64(v0, g.read<uint8_t>(mode));
                    network = R(v0) == 5;
                }
                if (network)
                {
                    R.u64(v1, byte(0));
                    R.u64(v0, g.read<uint8_t>(0x591E4E));
                    network = R(v1) == R(v0);
                }
                if (network)
                {
                    if (!g.call(0xB29B50, 0xACDB94))
                        return Result::Resumed;
                    network = R(v0);
                }
                if (network)
                {
                    R.u64(v0, g.read<uint8_t>(0x5926E4));
                    g.write<uint8_t>(p + timer, R.u32(v0));
                }
                else
                {
                    if (!g.call(0xA07B40, 0xACEEF0))
                        return Result::Resumed;
                    if (R(v0))
                    {
                        R.u64(a1, half(bearing));
                        R.u64(a0, half(facing));
                        PES6_CALL(0x9B30B0, 0xACEF04);
                        if (smallAngle(33))
                        {
                            R.s32(v0, word(distance));
                            R.u64(at, R(v0) < 0x19000);
                            if (R(at))
                            {
                                g.write<uint8_t>(p + timer, 0);
                                slot(0xACEF34);
                            }
                        }
                    }
                    if (g.backEdge(0xACDBB0))
                        return Result::Resumed;
                }
                if (!playerCall(0xC26720, 0xACDBB0))
                    return Result::Resumed;
                if (R(v0))
                    g.write<uint8_t>(p + timer, 0);
                R.u64(a1, R(s3));
                R.u64(a0, R(s2));
                R.s32(a2, 1);
                PES6_CALL(0xA11DD0, 0xACDBC8);
                if (R(v0))
                {
                    if (!g.call(0xA07B40, 0xACEF3C))
                        return Result::Resumed;
                    if (!R(v0))
                    {
                        R.s32(v0, byte(timer) + 1);
                        g.write<uint8_t>(p + timer, R.u32(v0));
                        slot(0xACEF54);
                    }
                    if (g.backEdge(0xACDBD8))
                        return Result::Resumed;
                }
                R.s32(v0, word(speed));
                if (R(v0))
                    return review();
                R.u64(v0, byte(timer));
                if (R(v0))
                    return review();
                if (!g.call(0xA07B40, 0xACDBF0))
                    return Result::Resumed;
                if (R(v0))
                    return returnToPlay(true);
                R.s32(v1, 2);
                R.u64(v0, g.read<uint8_t>(restart));
                if (R(v0) != 2)
                    return coastOrStop(0xACDC14);
                R.s32(v0, 7);
                changeAction(7);
                return backToReview(0xACEFB8);
            }

            // Steps 6, 96 and 97 finish in the restart positioning action.
            Result enterStoppage(bool request913)
            {
                if (request913)
                {
                    if (!requestMotion(913, 0xACEBC8))
                        return Result::Resumed;
                }
                else
                {
                    R.s32(a0, info());
                    slot(0xACDCF0);
                    if (!g.call(0x208610, 0xACEFC0))
                        return Result::Resumed;
                }
                R.s32(a0, info());
                R.s32(a1, 8);
                PES6_CALL(0x207390, request913 ? 0xACEBD4 : 0xACEFCC);
                R.s32(a0, 253);
                R.s32(v1, 20);
                g.write<uint8_t>(p + action, 253);
                setStep(20);
                return Result::Done;
            }
            Result stoppageMotion()
            {
                if (!infoCall(0x209820, 0xACDCD8) || !playerCall(0xACBF70, 0xACDCE0) ||
                    !infoCall(0x207D10, 0xACDCE8))
                    return Result::Resumed;
                if (R(v0))
                    return enterStoppage(false);
                R.s32(a0, g.read<uint32_t>(info() + 4));
                R.s32(v0, 2 * g.read<uint16_t>(R.u32(a0) + 8));
                c->f[0] = g.read<float>(info() + 56);
                c->f[1] = ps2::fromInt(R.u32(v0));
                if (!R.compare(FPU_C_OLT_S(c->f[0], c->f[1])))
                {
                    R.u64(v1, half(step));
                    R.s32(v0, R(v1) == 96 ? 2304 : g.read<uint16_t>(R.u32(a0) + 10));
                    g.write(p + savedSpeed, R.u32(v0));
                }
                return playerCall(0x930240, 0xACDD44) ? Result::Done : Result::Resumed;
            }
            Result reverseTurn()
            {
                R.u64(a1, half(travel));
                R.s32(v0, (R.u32(s1) & 0xFFFF) + 32768);
                R.s32(a2, 16384);
                R.u64(a0, R(v0) & 0xFFFF);
                PES6_CALL(0x9B32D0, 0xACDD64);
                R.u64(a1, R(v0) & 0xFFFF);
                R.s32(v0, 6400);
                R.u64(a0, R(s2));
                R.u64(a2, R(s1));
                R.s32(t0, 2048);
                R.s32(v1, 12 * byte(adjustment));
                R.s32(a3, 6400 - R.u32(v1));
                PES6_CALL(0xAA8B90, 0xACDD90);
                R.s32(v0, ball());
                R.u64(a1, g.read<uint16_t>(R.u32(v0) + 88));
                R.u64(a0, R(s1));
                PES6_CALL(0x9B30B0, 0xACDDA0);
                if (!smallAngle(65) && !g.read<uint8_t>(attached))
                    return review();
                R.s32(v0, 1);
                changeAction(1);
                return backToReview(0xACEFF0);
            }

            // Done leaves the common frame live for the epilogue. Resumed leaves
            // the entire guest state at the call or backward branch that stopped.
            Result dispatch()
            {
                R.s32(a1, 1);
                R.u64(s2, R(a0));
                PES6_CALL(0x27A600, 0xACCFEC);
                R.u64(s1, half(bearing));
                R.u64(a0, R(s2));
                R.s32(s0, word(distance));
                R.s32(a1, -200);
                PES6_CALL(0xA99360, 0xACD000);
                g.write<uint8_t>(p + 0x4D, 0);
                R.u64(v0, half(step));
                R.u64(v1, R(v0)); // last matching li in the compare chain
                switch (R(v0))
                {
                case 1: return alignTravel();
                case 2: return brakeAndFace();
                case 3:
                    R.s32(a0, info());
                    slot(0xACD0A4);
                    return finishRun();
                case 4: return recover704();
                case 5:
                    R.s32(a0, info());
                    slot(0xACD0BC);
                    if (!g.call(0x209820, 0xACD590) || !brake(0xACD5B4))
                        return Result::Resumed;
                    R.s32(v0, word(speed));
                    R.u64(at, R.s(v0) < 1024);
                    if (R(at))
                    {
                        if (!requestMotion(0, 0xACD5D4))
                            return Result::Resumed;
                        changeAction(0);
                        slot(0xACD5E0);
                    }
                    break;
                case 6:
                    R.s32(a0, info());
                    slot(0xACD08C);
                    if (!g.call(0x209820, 0xACD6D0))
                        return Result::Resumed;
                    R.s32(v0, 0xC3C00000);
                    c->f[14] = g.read<float>(p + 0xE8);
                    c->f[13] = -384;
                    c->f[12] = g.read<float>(p + 0xE0);
                    PES6_CALL(0x9A6DC0, 0xACD6E4);
                    if (!infoCall(0x207D10, 0xACD6EC))
                        return Result::Resumed;
                    if (R(v0))
                        return enterStoppage(true);
                    return brake(0xACD718) ? Result::Done : Result::Resumed;
                case 7: return followActor();
                case 8:
                    R.s32(a0, info());
                    slot(0xACD074);
                    if (!g.call(0x209820, 0xACD870))
                        return Result::Resumed;
                    R.u64(a1, half(facing));
                    if (!playerCall(0xAA6970, 0xACD87C))
                        return Result::Resumed;
                    R.u64(v0, byte(timer));
                    if (!R(v0) || !inside(g.read<float>(p + 0xE0), lengthLimit, 0xACD8A0) ||
                        !inside(g.read<float>(p + 0xE8), widthLimit, 0xACD8E0))
                    {
                        changeAction(0);
                        slot(0xACD914);
                    }
                    break;
                case 9:
                    R.s32(a0, info());
                    slot(0xACD0D4);
                    if (!g.call(0x209820, 0xACD360) || !playerCall(0x930240, 0xACD368) ||
                        !infoCall(0x207D10, 0xACD370))
                        return Result::Resumed;
                    if (R(v0))
                    {
                        if (!infoCall(0x208610, 0xACD380))
                            return Result::Resumed;
                        R.s32(v0, 16);
                        setStep(16);
                        slot(0xACD38C);
                    }
                    break;
                case 16: return turnToTarget(false);
                case 17: return turnToTarget(true);
                case 18: return finishTurn();
                case 19: return facePrediction();
                case 32:
                    R.s32(a0, info());
                    slot(0xACD0B0);
                    if (!g.call(0x209820, 0xACD5E8) || !infoCall(0x207D10, 0xACD5F0))
                        return Result::Resumed;
                    if (R(v0))
                    {
                        g.write<uint32_t>(p + speed, 0);
                        R.s32(a0, info());
                        R.u64(a1, 0);
                        R.u64(a2, 0);
                        R.s32(a3, 4);
                        PES6_CALL(0x207780, 0xACD610);
                        changeAction(0);
                        slot(0xACD61C);
                    }
                    break;
                case 48: return reverseTurn();
                case 64:
                    R.s32(a0, info());
                    slot(0xACD014);
                    if (!g.call(0x207D10, 0xACDDD0))
                        return Result::Resumed;
                    if (R(v0))
                    {
                        R.s32(a0, info());
                        R.s32(a1, 908);
                        R.s32(a2, 4411);
                        PES6_CALL(0x209540, 0xACEFFC);
                        R.s32(v0, 16);
                        setStep(16);
                        return backToReview(0xACF008);
                    }
                    if (!playerCall(0x937180, 0xACDDE0))
                        return Result::Resumed;
                    break;
                case 80:
                    R.u64(a1, half(bearing));
                    R.u64(a0, R(s2));
                    R.s32(a2, 1);
                    PES6_CALL(0xA11DD0, 0xACD660);
                    if (!motion() && !byte(timer))
                        changeAction(0);
                    return trackPossession(true);
                case 96: case 97: return stoppageMotion();
                default: return chooseRecovery();
                }
                return review();
            }
        };

        Result recoverToPlay(Guest &g)
        {
            const uint32_t player = g.reg(a0);
            Frame frame{g, 96, 64, 4, 0};
            if (!Guest::isPlainRam(player, sizeof(game::MatchPlayer)) || !frame.enter())
                return Result::Declined;
            Recovery recovery{g, g.ctx(), {g.ctx()}, player};
            if (recovery.dispatch() == Result::Resumed)
                return Result::Resumed;
            return frame.leafReturn(0xACF1D0);
        }
#undef PES6_CALL
#undef PES6_BACK
    }

    void addClass24Rewrites()
    {
        // Windowed verification. The frame is 96 bytes, the budget includes callees.
        Rewrite r{"Pes6Player_RecoverToPlay", "class24", 0xACCFD0, recoverToPlay,
                  false, 400000, 50000, 4096, 0, {}};
        r.image = "game";
        r.wholeRam = true;
        add(r);
    }
}
