// Match overlay, batch m11: player state machines of the ball approach, written by hand.
// Hex offsets. Registers are written where the original leaves them (low 64 bits only, as the recompiled code does),
// including the scratch ones, because the callees and the state hash see them.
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

        // The general registers as the game's code leaves them: every setter returns the value it stored (as the
        // 32-bit or 64-bit quantity), so a computation and the register it ends in are one statement.
        struct Cpu
        {
            R5900Context *c;
            uint64_t u64(int r) const { return GPR_U64(c, r); }
            int64_t s64(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            // lw/addu/li/lui/slt...: the 32-bit result sign-extended into the low half of the register
            uint32_t put(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); return v; }
            // lbu/lhu/andi: zero-extended
            uint32_t putZ(int r, uint32_t v) { SET_GPR_ZE32(c, r, v); return v; }
            // daddu/move, slt (64-bit compares)
            uint64_t put64(int r, uint64_t v) { SET_GPR_U64(c, r, v); return v; }
            bool compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return condition;
            }
            float f(int i) const { return c->f[i]; }
            void setBits(int i, uint32_t bits) { c->f[i] = std::bit_cast<float>(bits); }
            uint32_t bits(int i) const { return std::bit_cast<uint32_t>(c->f[i]); }
        };

        // Contiguous saves: f20 upward at sp, s0 upward immediately below the saved ra.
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

        // A call through the table; the delay slot has already run.
#define M11_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)
#define M11_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        // Guest functions called from several of the rewrites below.
        constexpr uint32_t kScaleRating = 0x288670;       // (rating, range) -> rating scaled to the range
        constexpr uint32_t kPlayerShortAngle = 0x9B30B0;  // (a, b) -> |a - b| on a 16-bit circle
        constexpr uint32_t kBearingToPoint = 0x9B34C0;    // (x, z, tx, tz) floats -> heading
        constexpr uint32_t kDistanceSquared = 0x9B33A0;   // (player, x, z) -> squared distance to the point
        constexpr uint32_t kGoalAngleError = 0x9B9AE0;    // Pes6Player_GetOpponentGoalAngleError
        constexpr uint32_t kSquads = 0x592980;            // squad records: team * 26880 + slot * 840, rating bytes inside
        constexpr uint32_t kBallPointer = 0x3E7574;       // gp - 32252 in the overlay's code

        // 9DD940. The player (a0) is running at a ball that is in the other player's reach (a1): decide, from the ball's
        // height, the player's rating and the bearing to the ball, whether he keeps approaching (-> 9D9C50), drops the
        // approach (+0x4A = 0) or switches to the sprint/challenge state 11 (+0xB0 = 0x10000, +0x4A = 11).
        // a2 = approach flag, a3 = pace, t0/t1 = the two ball height samples' owners (+0x10), t2 = ball position.
        Result updateBallApproachState(Guest &g)
        {
            auto *c = g.ctx();
            Cpu r{c};
            Frame frame{g, 160, 144, 8, 1};
            if (!frame.enter()) return Result::Declined;

            // Keep the arguments in the callee-saved registers.
            const uint32_t player = uint32_t(r.put64(s4, r.u64(a0)));
            const uint32_t target = uint32_t(r.put64(s3, r.u64(a1)));
            const uint64_t approachFlag = r.put64(s5, r.u64(a2));
            const uint64_t pace = r.put64(s6, r.u64(a3));
            const uint32_t ownerLow = uint32_t(r.put64(s2, r.u64(t0)));
            const uint32_t ownerHigh = uint32_t(r.put64(s1, r.u64(t1)));
            const uint32_t pos = uint32_t(r.put64(s0, r.u64(t2)));

            // The player's rating (+0x81 of his squad record), scaled to 0..40.
            r.put(a2, kSquads);
            r.put(a1, 40);
            const uint32_t team = r.putZ(a3, g.read<uint8_t>(player + 0x12));
            const uint32_t slot = g.read<uint8_t>(player + 0x11);
            r.put(v1, kSquads + 26880 * team);
            const uint32_t rating = r.putZ(v0, g.read<uint8_t>(kSquads + 26880 * team + 840 * slot + 0x81));
            r.putZ(a0, rating & 0x7F);
            M11_CALL(kScaleRating, 0x9DD9D0);
            const int64_t scaled = int64_t(r.put64(s7, r.u64(v0)));

            const uint32_t ball = r.put(v1, g.read<uint32_t>(r.u32(gp) - 0x7DFC));
            r.put(v0, 11);
            c->f[20] = g.read<float>(ball + 0x1458);
            const uint32_t ballAction = r.putZ(v1, g.read<uint16_t>(ball + 0x84));

            // done: the original's common exit with +0x4A already stored
            bool done = false;

            // Stage 1: a ball the player has not yet lost to the other one (lower sample): ask 0xA09950 whether the
            // player can still reach it; if not, or if the height margin is gone, give the approach up.
            if (ballAction != 11)
            {
                const uint32_t highY = r.put(v1, g.read<uint32_t>(ownerLow + 0x10));
                const uint32_t lowY = r.put(v0, g.read<uint32_t>(ownerHigh + 0x10));
                if (r.put64(at, int32_t(lowY) < int32_t(highY)))
                {
                    r.put64(a0, r.u64(s4));
                    M11_CALL(0xA09950, 0x9DDA08);
                    if (r.u64(v0) == 0)
                    {
                        g.write<uint8_t>(player + 0x4A, 0);
                        done = true;
                    }
                    else
                    {
                        r.put(v1, 0x590000);
                        const uint32_t ownY = r.put(a1, g.read<uint32_t>(ownerHigh + 0x10));
                        const uint32_t margin = r.putZ(v1, g.read<uint8_t>(0x5926E4));
                        const uint32_t otherY = r.put(a0, g.read<uint32_t>(ownerLow + 0x10));
                        const uint32_t reach = r.put(v1, ownY + margin);
                        if (r.put64(at, int32_t(reach) < int32_t(otherY)))
                        {
                            r.put(v1, 0x590000);
                            const uint32_t minY = r.putZ(v1, g.read<uint8_t>(0x5926EC));
                            if (r.put64(v1, int64_t(int32_t(ownY)) < int64_t(minY)))
                            {
                                g.write<uint8_t>(player + 0x4A, 0);
                                done = true;
                            }
                        }
                    }
                }
            }

            // Stage 2: with the approach flag set, a goalkeeper-like challenge (0xB27740) can switch to state 11
            // when the ball is fast and high enough and the bearing to it is wide.
            if (!done && approachFlag != 0)
            {
                r.putZ(a0, g.read<uint8_t>(player + 0x12));
                r.put(v1, 0x590000);
                r.put(v1, 0x591E67);
                r.put(v0, 1);
                const uint32_t flagged = r.putZ(v1, g.read<uint8_t>(0x591E67 + r.u32(a0)));
                bool challenge = flagged == 1;
                if (!challenge)
                {
                    const uint32_t ball2 = r.put(v1, g.read<uint32_t>(r.u32(gp) - 0x7DFC));
                    r.put(v0, 11);
                    challenge = r.putZ(v1, g.read<uint16_t>(ball2 + 0x84)) == 11;
                }
                if (challenge)
                {
                    r.put64(a0, r.u64(s4));
                    M11_CALL(0xB27740, 0x9DDA9C);
                    if (r.u64(v0) != 0)
                    {
                        const uint32_t ball3 = r.put(a1, g.read<uint32_t>(r.u32(gp) - 0x7DFC));
                        const uint32_t speed = r.put(v0, g.read<uint32_t>(ball3 + 0x50));
                        if (!r.put64(at, int32_t(speed) < 8193))
                        {
                            if (!r.put64(v0, scaled < 95))
                            {
                                r.put(v0, 0x590000);
                                const uint32_t kind = r.putZ(a0, g.read<uint8_t>(player + 0x13));
                                r.setBits(0, uint32_t(pace));
                                const uint32_t selector = r.putZ(v0, g.read<uint8_t>(0x5926F0));
                                r.put(v1, 0x590000);
                                c->f[2] = FPU_CVT_S_W(int32_t(r.bits(0)));
                                r.put(v1, 0x591E90);
                                r.put(a0, kind << 2);
                                r.put(v0, selector << 2);
                                const uint32_t ownTable = r.put(v1, 0x591E90 + (kind << 2));
                                const uint32_t ballTable = r.put(v0, (selector << 2) + ball3);
                                c->f[1] = g.read<float>(ownTable);
                                c->f[0] = g.read<float>(ballTable + 0x47C);
                                c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
                                c->f[0] = FPU_MUL_S(c->f[2], c->f[0]);
                                if (!r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                                {
                                    // Bearing from the ball position to a point 13465 units (scaled by the pace) away.
                                    r.put(v0, 0xC6520000);
                                    r.put64(v0, r.u64(v0) | 0x6400);
                                    r.setBits(0, uint32_t(r.u64(v0)));
                                    c->f[12] = g.read<float>(pos);
                                    c->f[13] = g.read<float>(pos + 8);
                                    r.setBits(15, 0);
                                    c->f[14] = FPU_MUL_S(c->f[0], c->f[2]);
                                    M11_CALL(kBearingToPoint, 0x9DDB2C);
                                    r.putZ(a1, g.read<uint16_t>(player + 0x2A));
                                    r.put64(a0, r.u64(v0));
                                    M11_CALL(kPlayerShortAngle, 0x9DDB38);
                                    const uint32_t diff = r.putZ(v1, r.u32(v0) & 0xFFFF);
                                    if (!r.put64(v1, int32_t(diff) < 88))
                                    {
                                        r.put(a0, 0x10000);
                                        r.put(v1, 11);
                                        g.write<uint32_t>(player + 0xB0, 0x10000);
                                        g.write<uint8_t>(player + 0x4A, 11);
                                        done = true;
                                    }
                                }
                            }
                        }
                    }
                }
            }

            // Stage 3: the angle between the other player's bearing and the goal decides between the
            // distance test, a keep-approaching call and giving up.
            if (!done)
            {
                r.put64(a0, r.u64(s4));
                r.put64(a1, r.u64(s3));
                M11_CALL(kGoalAngleError, 0x9DDB68);
                r.put(v1, 0xC3C00000);
                r.setBits(0, 0xC3C00000);
                const bool farBehind = r.compare(FPU_C_OLT_S(c->f[20], c->f[0]));
                const uint32_t angle = uint32_t(r.put64(s1, r.u64(v0) & 0xFFFF));
                bool toPointTest = false;
                if (farBehind)
                {
                    r.putZ(v1, angle & 0xFFFF);
                    toPointTest = r.put64(at, int32_t(angle) < 24) != 0;
                }
                if (toPointTest)
                {
                    c->f[1] = g.read<float>(pos);
                    c->f[0] = g.read<float>(pos + 8);
                    c->f[1] = std::bit_cast<float>(FPU_CVT_W_S(c->f[1]));
                    c->f[0] = std::bit_cast<float>(FPU_CVT_W_S(c->f[0]));
                    r.put(a1, r.bits(1));
                    r.put(a2, r.bits(0));
                    r.put64(a0, r.u64(s4));
                    M11_CALL(kDistanceSquared, 0x9DDBB0);
                    r.put(v1, 0x90000);
                    if (!r.put64(v1, r.u64(v0) < uint64_t(0x90000)))
                    {
                        g.write<uint8_t>(player + 0x4A, 0);
                        done = true;
                    }
                }
                if (!done)
                {
                    // Stage 4: by the angle class, either keep approaching or give up.
                    const uint32_t cls = uint32_t(r.put64(s0, uint64_t(angle & 0xFFFF)));
                    bool keep = true;
                    if (!r.put64(at, int32_t(cls) < 24))
                    {
                        g.write<uint8_t>(player + 0x4A, 0);
                        keep = false;
                    }
                    else
                    {
                        bool gate = r.put64(v1, int32_t(cls) < 16) != 0;
                        if (!gate)
                        {
                            const uint32_t action = r.putZ(a0, g.read<uint8_t>(player + 0x16));
                            if (action == 130 || action == 157)
                            {
                                r.put(v1, action == 130 ? 130 : 157);
                                gate = true;
                            }
                            else
                            {
                                r.put(v1, 157);
                                const uint32_t dist = r.put(v1, g.read<uint32_t>(player + 0x1C));
                                if (r.put64(v1, int32_t(dist) < 2048))
                                {
                                    g.write<uint8_t>(player + 0x4A, 0);
                                    keep = false;
                                }
                                else
                                    gate = true;
                            }
                        }
                        if (keep && gate)
                        {
                            // A standing keeper (action 130, no timer) checks the heading error and the distance.
                            const uint32_t action = r.putZ(v1, g.read<uint8_t>(player + 0x16));
                            r.put(v0, 130);
                            bool keepApproach = true;
                            if (action == 130 && r.putZ(v0, g.read<uint16_t>(player + 0x30)) == 0)
                            {
                                const uint32_t ball4 = r.put(v0, g.read<uint32_t>(r.u32(gp) - 0x7DFC));
                                r.putZ(a1, g.read<uint16_t>(ball4 + 0x58));
                                r.putZ(a0, g.read<uint16_t>(target + 0x26));
                                M11_CALL(kPlayerShortAngle, 0x9DDC3C);
                                const uint32_t err = r.putZ(v1, r.u32(v0) & 0xFFFF);
                                if (!r.put64(v1, int32_t(err) < 32))
                                {
                                    const uint32_t d = r.put(v1, g.read<uint32_t>(player + 0x114));
                                    bool lowTest;
                                    if (!r.put64(at, uint64_t(int64_t(int32_t(d))) < 4609))
                                        lowTest = true; // beyond 4608: only the class matters
                                    else if (r.put64(at, uint64_t(int64_t(int32_t(d))) < 2049))
                                        lowTest = false;
                                    else
                                    {
                                        const uint32_t kind = r.putZ(a0, g.read<uint8_t>(player + 0x13));
                                        r.put(v1, 0x590000);
                                        r.put(v1, 0x591EFD);
                                        r.put(v1, 0x591EFD + kind);
                                        if (r.putZ(v1, g.read<uint8_t>(0x591EFD + kind)) != 0)
                                            lowTest = false;
                                        else
                                            lowTest = true;
                                    }
                                    if (lowTest)
                                    {
                                        if (!r.put64(v1, int32_t(cls) < 8))
                                        {
                                            g.write<uint8_t>(player + 0x4A, 0);
                                            keepApproach = false;
                                        }
                                    }
                                }
                            }
                            keep = keepApproach;
                        }
                    }
                    if (keep)
                    {
                        r.put64(a0, r.u64(s4));
                        r.put64(a1, r.u64(s3));
                        M11_CALL(0x9D9C50, 0x9DDCB4);
                    }
                }
            }
            return frame.restoreAndReturn(0x9DDCE4);
        }

        // BF08C0. Aim the player at the ball's predicted position and run the handler of his current motion class
        // (0xBC03A0 of his animation's id): a keeper-like dive (34/35), the turn-and-step family (36/37/69/71/75), the
        // idle recovery (11), the ordinary running family (listed in kRunningClasses) or, for everything else, the
        // run-to-ball steering with the optional animation restart (0xAAE520).
        Result steerTowardsPredictedBall(Guest &g)
        {
            auto *c = g.ctx();
            Cpu r{c};
            Frame frame{g, 48, 32, 2, 0};
            if (!frame.enter()) return Result::Declined;

            // The prediction horizon (an index into the ball's predicted positions): 0 when the ball is still,
            // else one of two settings by how far the player is from it (+0x110 below 0x40000).
            const uint32_t ball = r.put(v0, g.read<uint32_t>(r.u32(gp) - 0x7DFC));
            const uint32_t ballSpeed = r.put(v0, g.read<uint32_t>(ball + 0x50));
            const uint32_t player = uint32_t(r.put64(s1, r.u64(a0)));
            uint32_t horizon;
            if (ballSpeed != 0)
            {
                const uint32_t distance = r.put(v1, g.read<uint32_t>(player + 0x110));
                r.put(v0, 0x40000);
                const bool near = r.put64(v0, uint64_t(int64_t(int32_t(distance))) < 0x40000) != 0;
                r.put(v0, 0x590000);
                horizon = r.putZ(v0, g.read<uint8_t>(near ? 0x5926E4 : 0x5926EC));
            }
            else
                horizon = uint32_t(r.put64(v0, 0));
            const uint32_t offset = r.put(s0, horizon << 2);
            const uint32_t ball1 = r.put(v0, g.read<uint32_t>(r.u32(gp) - 0x7DFC));
            const uint32_t entry = r.put(v0, offset + ball1);
            c->f[12] = g.read<float>(entry + 0x47C);
            c->f[13] = g.read<float>(entry + 0xB7C);
            r.put64(a0, r.u64(s1));
            M11_CALL(0x9B3480, 0xBF0924);
            g.write<uint16_t>(player + 0x10C, uint16_t(r.u32(v0)));

            // The motion class of the player's current animation.
            const uint32_t anim = r.put(v0, g.read<uint32_t>(player + 4));
            r.putZ(a0, g.read<uint16_t>(anim + 0x30));
            M11_CALL(0xBC03A0, 0xBF0934);
            const uint64_t motion = r.u64(v0);

            enum class Handler { DiveRecover, TurnStep, Idle, Running, Steer } handler = Handler::Steer;
            static constexpr uint8_t kDiveClasses[] = {35, 34};
            static constexpr uint8_t kTurnClasses[] = {37, 36, 71, 75, 69};
            static constexpr uint8_t kRunningClasses[] = {87, 83, 82, 81, 80, 79, 85, 84, 78, 33, 32, 31, 3, 2, 1, 23, 22,
                                                          24, 20, 19, 27, 26, 25, 73, 6, 18, 7, 21, 8};
            uint32_t lastTested = 8; // v1 holds the last constant the original compared with
            for (auto k : kDiveClasses)
                if (motion == k) { handler = Handler::DiveRecover; lastTested = k; }
            if (handler == Handler::Steer)
                for (auto k : kTurnClasses)
                    if (motion == k) { handler = Handler::TurnStep; lastTested = k; }
            if (handler == Handler::Steer && motion == 11)
            {
                handler = Handler::Idle;
                lastTested = 11;
            }
            if (handler == Handler::Steer)
                for (auto k : kRunningClasses)
                    if (motion == k) { handler = Handler::Running; lastTested = k; }
            r.put(v1, lastTested);

            switch (handler)
            {
            case Handler::Running:
                r.put64(a0, r.u64(s1));
                M11_CALL(0x937180, 0xBF0B00);
                break;
            case Handler::Idle:
                r.put(a0, g.read<uint32_t>(player + 4));
                M11_CALL(0x209820, 0xBF0B10);
                r.put(a0, g.read<uint32_t>(player + 4));
                M11_CALL(0x207BE0, 0xBF0B18);
                r.put64(a0, r.u64(s1));
                M11_CALL(0x930240, 0xBF0B20);
                r.put(a0, g.read<uint32_t>(player + 4));
                M11_CALL(0x207D10, 0xBF0B28);
                if (r.u64(v0) != 0)
                {
                    r.put(a0, g.read<uint32_t>(player + 4));
                    M11_CALL(0x208610, 0xBF0B38);
                }
                break;
            case Handler::TurnStep:
            {
                r.put(a0, g.read<uint32_t>(player + 4));
                M11_CALL(0x209820, 0xBF0B48);
                r.put(v0, 0x590000);
                r.put(v1, 3);
                if (r.putZ(v0, g.read<uint8_t>(0x591F24)) != 3)
                {
                    r.put64(a0, r.u64(s1));
                    r.put(a1, 2048);
                    r.put(a2, 1024);
                    M11_CALL(0xA9EE60, 0xBF0CA4);
                    M11_BACK(0xBF0CAC, 0xBF0B70); // b 0xBF0B70
                }
                else
                {
                    // Copy the stored heading into both turn targets.
                    const uint32_t heading = r.putZ(v0, g.read<uint16_t>(player + 0x10C));
                    g.write<uint16_t>(player + 0x26, uint16_t(heading));
                    g.write<uint16_t>(player + 0x28, uint16_t(heading));
                }
                r.put64(a0, r.u64(s1));
                M11_CALL(0x930240, 0xBF0B70);
                break;
            }
            case Handler::DiveRecover:
                r.put(a0, g.read<uint32_t>(player + 4));
                M11_CALL(0x209820, 0xBF0B80);
                r.put64(a0, r.u64(s1));
                r.put(a1, 2048);
                r.put(a2, 256);
                M11_CALL(0xA9EE60, 0xBF0B90);
                r.put64(a0, r.u64(s1));
                M11_CALL(0x930240, 0xBF0B98);
                r.put(a0, g.read<uint32_t>(player + 4));
                M11_CALL(0x207D10, 0xBF0BA0);
                if (r.u64(v0) != 0)
                {
                    r.put(a0, g.read<uint32_t>(player + 4));
                    M11_CALL(0x208610, 0xBF0BB0);
                }
                break;
            case Handler::Steer:
            {
                // Publish the predicted ball position as the shared meeting point (ball +0x1454/0x145C).
                r.put(a0, g.read<uint32_t>(player + 4));
                M11_CALL(0x209820, 0xBF0BC4);
                uint32_t b = r.put(a0, g.read<uint32_t>(r.u32(gp) - 0x7DFC));
                r.put(v0, 6);
                uint32_t p = r.put(v1, offset + b);
                c->f[0] = g.read<float>(p + 0x47C);
                g.write<float>(b + 0x1454, c->f[0]);
                b = r.put(a0, g.read<uint32_t>(r.u32(gp) - 0x7DFC));
                p = r.put(v1, offset + b);
                c->f[0] = g.read<float>(p + 0xB7C);
                g.write<float>(b + 0x145C, c->f[0]);
                const uint32_t anim2 = r.put(a0, g.read<uint32_t>(player + 4));
                const uint32_t mode = r.put(v1, g.read<uint32_t>(player + 0x90));
                r.putZ(s0, g.read<uint16_t>(anim2 + 0x30));
                r.put(a1, mode == 6 ? 3840 : 6400);

                // Restart the animation only while the input mode (0xCBBE38) is 1 or 2 and 0xCBBE3B is clear.
                r.put(v0, 0xCC0000);
                r.put(v1, 2);
                const uint32_t inputMode = r.putZ(a0, g.read<uint8_t>(0xCBBE38));
                r.put(v0, (inputMode == 1 || inputMode == 2) ? 1 : 0);
                bool restart = false;
                if (inputMode == 1 || inputMode == 2)
                {
                    r.put(v0, 0xCC0000);
                    restart = r.putZ(v0, g.read<uint8_t>(0xCBBE3B)) == 0;
                }
                r.put64(a0, r.u64(s1));
                if (restart)
                {
                    r.put(a2, 1);
                    r.put64(a3, 0);
                    M11_CALL(0xAAE520, 0xBF0C68);
                    r.put(a0, g.read<uint32_t>(player + 4));
                }
                else
                {
                    r.put64(a2, 0);
                    r.put64(a3, 0);
                    M11_CALL(0xAAE520, 0xBF0CBC);
                    r.put(a0, g.read<uint32_t>(player + 4)); // delay slot of the backward jump
                    M11_BACK(0xBF0CC4, 0xBF0C74);            // b 0xBF0C74
                }
                // Back at the animation test: the animation id changed and is not locked (+0x4C == 0) -> start it with mode 4.
                const uint32_t animNow = r.u32(a0);
                if (r.putZ(v1, g.read<uint16_t>(animNow + 0x30)) != r.u64(s0))
                {
                    if (r.putZ(v1, g.read<uint8_t>(animNow + 0x4C)) == 0)
                    {
                        r.put(a1, 4);
                        M11_CALL(0x207390, 0xBF0C8C);
                    }
                }
                break;
            }
            }
            return frame.restoreAndReturn(0xBF0CD8);
        }

        // A21680. Can the player (a0) go for the ball that is still in the air (a1 = the other player, a2 = the ball
        // prediction slot)? The answer is cached in the player's flags (+0x238: 0x10 = evaluated, 0x20 = yes) and
        // comes back in v0. It looks at the ball's predicted height and horizontal distance, the angles between the
        // two players' headings and the ball's direction, and the player's own rating (+0x8C of his squad record).
        Result testAerialBallReach(Guest &g)
        {
            auto *c = g.ctx();
            Cpu r{c};
            Frame frame{g, 112, 96, 6, 0};
            if (!frame.enter()) return Result::Declined;
            constexpr uint32_t flagsOffset = 0x238;
            auto ballPointer = [&] { return g.read<uint32_t>(r.u32(gp) - 0x7DFC); };

            r.put(v0, 0x40000000);
            r.setBits(0, 0x40000000);
            const uint32_t player = uint32_t(r.put64(s4, r.u64(a0)));
            const uint32_t other = uint32_t(r.put64(s3, r.u64(a1)));
            const uint32_t ball = r.put(v1, ballPointer());
            r.put64(s0, r.u64(a2));
            const uint32_t slot = r.put(s1, r.u32(s0) << 2); // byte offset of the prediction slot
            uint32_t entry = r.put(v0, slot + ball);

            // Time to the ground (height / vertical speed) under 2: the ball is about to land.
            c->f[2] = FPU_CVT_S_W(std::bit_cast<int32_t>(g.read<uint32_t>(entry + 0xFC)));
            c->f[1] = g.read<float>(ball + 0x30);
            c->f[1] = g.fdiv(c->f[2], c->f[1]);
            if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
            {
                r.put(a1, 778);
                r.put64(a2, 0);
                M11_CALL(0x9B3500, 0xA21898);
                r.put(v0, 0x590000);
                const uint32_t ball1 = r.put(v1, ballPointer());
                c->f[1] = g.read<float>(0x591E70);
                r.put(v0, 0x41800000);
                r.setBits(0, 0x41800000);
                c->f[0] = FPU_SUB_S(c->f[1], c->f[0]);
                entry = r.put(v0, slot + ball1);
                c->f[1] = g.read<float>(entry + 0x7FC);
                if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                {
                    r.put64(v0, 0);
                    return frame.restoreAndReturn(0xA21A7C);
                }
                M11_BACK(0xA218C8, 0xA216E4);
            }

            // Cached answer.
            r.put(v1, g.read<uint32_t>(player + flagsOffset));
            if (r.put64(v0, r.u64(v1) & 0x10) != 0)
            {
                r.put64(v0, r.u64(v1) & 0x20);
                r.put64(v0, r.u64(v0) != 0 ? 1 : 0);
                return frame.restoreAndReturn(0xA21A7C);
            }
            r.put64(v1, r.u64(v1) | 0x10);
            r.put(v0, 0x590000);
            g.write<uint32_t>(player + flagsOffset, r.u32(v1));

            // "Yes": set the flag and answer 1.
            auto answerYes = [&] {
                r.put(v1, g.read<uint32_t>(player + flagsOffset));
                r.put(v0, 1);
                r.put64(v1, r.u64(v1) | 0x20);
                g.write<uint32_t>(player + flagsOffset, r.u32(v1));
            };
            const uint32_t finish = 0xA21A7C;

            // Predicted ground distance beyond 13465: only the player's bearing to the ball has to be small.
            const uint32_t horizon = r.putZ(v0, g.read<uint8_t>(0x5926E4));
            const uint32_t ball2 = r.put(v1, ballPointer());
            r.put(v0, r.u32(s0) + horizon);
            r.put(v0, r.u32(v0) << 2);
            const uint32_t predicted = r.put(v0, r.u32(v0) + ball2);
            c->f[0] = g.read<float>(predicted + 0x47C);
            c->f[0] = std::bit_cast<float>(FPU_CVT_W_S(c->f[0]));
            int32_t distance = int32_t(r.put(v0, r.bits(0)));
            if (distance <= 0) r.put(v0, 0u - uint32_t(distance));
            r.setBits(0, r.u32(v0));
            c->f[1] = FPU_CVT_S_W(int32_t(r.u32(v0)));
            r.put(v0, 0x46520000);
            r.put64(v0, r.u64(v0) | 0x6400);
            r.setBits(0, r.u32(v0));
            if (!r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
            {
                r.putZ(a1, g.read<uint16_t>(ball2 + 0x58));
                r.put64(a0, r.u64(s3));
                M11_CALL(kPlayerShortAngle, 0xA21760);
                r.put64(v0, r.u64(v0) & 0xFFFF);
                if (r.put64(at, int32_t(r.u32(v0)) < 49))
                {
                    answerYes();
                    return frame.restoreAndReturn(finish);
                }
            }

            // Bearing from the player to the predicted ball position against the ball's direction.
            r.put(v0, ballPointer());
            entry = r.put(v0, slot + r.u32(v0));
            c->f[12] = g.read<float>(entry + 0x47C);
            c->f[13] = g.read<float>(entry + 0xB7C);
            r.put64(a0, r.u64(s4));
            M11_CALL(kBearingToPoint, 0xA2179C);
            r.put64(s0, r.u64(v0) & 0xFFFF);
            r.put(v0, ballPointer());
            r.putZ(a1, g.read<uint16_t>(r.u32(v0) + 0x58));
            r.put64(a0, r.u64(s0));
            M11_CALL(kPlayerShortAngle, 0xA217B0);
            r.put64(v0, r.u64(v0) & 0xFFFF);
            if (r.put64(at, int32_t(r.u32(v0)) < 49))
            {
                r.put(v0, ballPointer());
                entry = r.put(v0, slot + r.u32(v0));
                r.put(v1, g.read<uint32_t>(entry + 0xFC));
                if (!r.put64(at, int32_t(r.u32(v1)) < 8193))
                {
                    r.put(v1, g.read<uint32_t>(entry + 0x10BC));
                    if (r.put64(v1, int32_t(r.u32(v1)) < -4512))
                    {
                        answerYes();
                        return frame.restoreAndReturn(finish);
                    }
                    // The player's rating (the top six bits of +0x8C) scaled by a fixed-point division
                    // (0xB30F6353 is the reciprocal that divides by 128 after the high multiply).
                    const uint32_t team = r.putZ(a3, g.read<uint8_t>(player + 0x12));
                    const uint32_t member = g.read<uint8_t>(player + 0x11);
                    r.put(a2, kSquads);
                    r.put64(v1, 0xFFFFFFFFB30F6353ull);
                    r.put(a3, 105 * team);
                    const uint32_t rating = g.read<uint8_t>(kSquads + 26880 * team + 840 * member + 0x8C) >> 2;
                    const uint32_t k = rating + 148;
                    const uint32_t scaled = r.put(a1, uint32_t(-9 * int32_t(k)) << 4);
                    const int64_t product = int64_t(int32_t(0xB30F6353u)) * int64_t(int32_t(scaled));
                    c->lo = uint64_t(int64_t(int32_t(product)));
                    c->hi = uint64_t(int64_t(int32_t(product >> 32)));
                    r.put(a0, scaled >> 31);
                    r.put64(v1, c->hi);
                    c->f[0] = g.read<float>(entry + 0x7FC);
                    r.put(v0, r.u32(v1) + scaled);
                    r.put(v0, uint32_t(int32_t(r.u32(v0)) >> 7));
                    r.put(v0, r.u32(v0) + r.u32(a0));
                    c->f[1] = FPU_CVT_S_W(int32_t(r.u32(v0)));
                    if (r.compare(FPU_C_OLT_S(c->f[0], c->f[1])))
                    {
                        answerYes();
                        return frame.restoreAndReturn(finish);
                    }
                }
            }

            // Angles of the other player against the bearing and the ball's direction.
            r.put64(a1, r.u64(s0));
            r.put64(a0, r.u64(s3));
            M11_CALL(kPlayerShortAngle, 0xA218F0);
            r.put64(s5, r.u64(v0) & 0xFFFF);
            r.put(v0, ballPointer());
            r.putZ(a1, g.read<uint16_t>(r.u32(v0) + 0x58));
            r.put64(a0, r.u64(s3));
            M11_CALL(kPlayerShortAngle, 0xA21904);
            r.put64(s0, r.u64(v0) & 0xFFFF);
            const bool belowCone = r.put64(v0, r.s64(s0) < 32) != 0;
            r.put(s2, 12288); // the reach limit; tighter when the other player is at an angle and the player is fast
            if (!belowCone && r.put64(at, r.s64(s0) < 65))
            {
                const uint32_t speed = r.put(v0, g.read<uint32_t>(player + 0x1C));
                if (!r.put64(at, int32_t(speed) < 6401))
                    r.put(s2, 6144);
            }

            // Bearing to the ball's far prediction against the other player.
            r.put(v0, ballPointer());
            entry = r.put(v0, slot + r.u32(v0));
            c->f[12] = g.read<float>(entry + 0x480);
            c->f[13] = g.read<float>(entry + 0xB80);
            r.put64(a0, r.u64(s4));
            M11_CALL(kBearingToPoint, 0xA219F0);
            r.put64(a0, r.u64(s3));
            r.put64(a1, r.u64(v0));
            M11_CALL(kPlayerShortAngle, 0xA219FC);
            r.put64(v0, r.u64(v0) & 0xFFFF);
            if (!r.put64(at, int32_t(r.u32(v0)) < 9))
                M11_BACK(0xA21A0C, 0xA2196C);
            else
            {
                // Close: the other player must be both nearer in angle and below the reach limit to rule it out.
                r.put(v1, ballPointer());
                M11_BACK(0xA21A14, 0xA21940);
                r.put(v1, slot + r.u32(v1));
                r.put(v1, g.read<uint32_t>(r.u32(v1) + 0xFC));
                if (r.put64(at, r.s64(v1) < r.s64(s2)))
                {
                    r.put64(v1, r.u64(s5) & 0xFFFF);
                    if (r.put64(at, r.s64(v0) < r.s64(v1)))
                    {
                        r.put64(v0, 0);
                        return frame.restoreAndReturn(finish);
                    }
                }
            }

            // The height limit test (a2196c).
            r.put(v1, ballPointer());
            r.put(v0, r.u32(s2) - 2048);
            r.put(v1, slot + r.u32(v1));
            r.put(v1, g.read<uint32_t>(r.u32(v1) + 0xFC));
            if (!r.put64(at, r.s64(v0) < r.s64(v1)))
            {
                r.put64(v0, 0);
                return frame.restoreAndReturn(finish);
            }
            if (r.put64(at, r.s64(s0) < 33))
            {
                r.put(v0, r.u32(s2) - 1024);
                if (!r.put64(at, r.s64(v0) < r.s64(v1)))
                {
                    r.put64(v0, 0);
                    return frame.restoreAndReturn(finish);
                }
            }

            // The rating of the other player's approach (s5) decides between a refusal and the last gates.
            r.put64(v0, r.u64(s5) & 0xFFFF);
            bool lastGates = false;
            if (r.put64(at, r.s64(v0) < 41))
                lastGates = true;
            else if (r.put64(at, r.s64(v0) < 57))
            {
                const uint32_t speed = r.put(v0, g.read<uint32_t>(player + 0x1C));
                lastGates = r.put64(v0, int32_t(speed) < 3840) != 0;
            }
            if (!lastGates)
            {
                r.put64(v0, 0);
                return frame.restoreAndReturn(finish);
            }
            if (!r.put64(at, r.s64(s2) < r.s64(v1)))
            {
                const uint32_t speed = r.put(v0, g.read<uint32_t>(player + 0x1C));
                if (r.put64(at, int32_t(speed) < 5377))
                {
                    M11_BACK(0xA21A30, 0xA219D8);
                    r.put64(v0, 0);
                    return frame.restoreAndReturn(finish);
                }
            }
            if (!r.put64(at, r.s64(s0) < 89))
            {
                M11_BACK(0xA21A3C, 0xA219D8);
                r.put64(v0, 0);
                return frame.restoreAndReturn(finish);
            }
            if (r.put64(v0, r.s64(s0) < 16))
            {
                M11_BACK(0xA21A48, 0xA219D8);
                r.put64(v0, 0);
                return frame.restoreAndReturn(finish);
            }
            answerYes();
            return frame.restoreAndReturn(finish);
        }

        // AED7F0. Decide whether the player (a0) goes for the loose-ball action described by the record in a1
        // (+1 slot id or 0xFF, +4 a time/distance, +0xE/+0xF/+0x10 flags) and, if so, start it: 0xAECD00 or 0xAEC650.
        // Returns 0 in v0 when he refuses; otherwise whatever the started action returns. A random horizon slot
        // (0xAE670(10)) picks the predicted ball position the headings are measured against.
        constexpr uint32_t kHeadingDelta = 0x9B3070; // (a, b) -> a - b on the 16-bit circle
        constexpr uint32_t kFramesToTicks = 0x2AE670;  // frames -> ticks, not a random number (GAME_AI.md, correction 6/12)
        Result tryStartChaseAction(Guest &g)
        {
            auto *c = g.ctx();
            Cpu r{c};
            Frame frame{g, 96, 80, 5, 0};
            if (!frame.enter()) return Result::Declined;
            const uint32_t finish = 0xAEDC48;
            auto lhu = [&](uint32_t address) { return uint32_t(g.read<uint16_t>(address)); };
            auto ballPointer = [&] { return g.read<uint32_t>(r.u32(gp) - 0x7DFC); };

            // Which of the 23 reference rows (576 bytes each, from 0x58E5B0) applies to the record's slot.
            r.put(v0, 255);
            const uint32_t player = uint32_t(r.put64(s1, r.u64(a0)));
            const uint32_t slotId = r.putZ(v1, g.read<uint8_t>(r.u32(a1) + 1));
            const uint32_t record = uint32_t(r.put64(s0, r.u64(a1)));
            uint32_t row;
            if (slotId == 255)
                row = r.put(a0, 1);
            else
            {
                r.put(v0, 23);
                c->lo = uint64_t(int64_t(slotId / 23));
                c->hi = uint64_t(int64_t(slotId % 23));
                row = uint32_t(r.put64(a0, c->hi));
            }
            r.put(v0, row << 3);
            r.put(v1, 0x590000);
            r.put(a0, r.u32(v0) + row);
            r.put(v1, 0x590000 - 6736);
            const uint32_t stamina = r.put(v0, g.read<uint32_t>(player + 0x114));
            r.put(a0, r.u32(a0) << 6);
            const bool tooTired = r.put64(v0, uint64_t(int64_t(int32_t(stamina))) < 128) != 0;
            const uint32_t reference = r.put(s3, r.u32(v1) + r.u32(a0)); // the row's record (+0x26/+0x28 headings)
            if (tooTired)
            {
                r.put64(v0, 0);
                return frame.restoreAndReturn(finish);
            }

            // The player's rating (+0x97 of his squad record) against a threshold.
            const uint32_t team = r.putZ(a2, g.read<uint8_t>(player + 0x12));
            r.put(a1, 0x590000);
            r.put(v0, 0x66660000);
            const uint32_t member = g.read<uint8_t>(player + 0x11);
            r.put(a1, kSquads);
            r.put64(v0, r.u64(v0) | 0x6667);
            r.put(a2, 105 * team);
            const uint32_t rating = g.read<uint8_t>(kSquads + 26880 * team + 840 * member + 0x97) & 0x7F;
            r.put64(v1, rating);
            const int64_t product = int64_t(int32_t(0x66666667)) * int64_t(int32_t(rating));
            c->lo = uint64_t(int64_t(int32_t(product)));
            c->hi = uint64_t(int64_t(int32_t(product >> 32)));
            r.put(a1, rating >> 31);
            r.put64(a0, c->hi);
            r.put(v0, 0x590000);
            r.putZ(v1, g.read<uint8_t>(0x5926E8));
            r.put(v0, 0x590000);
            c->f[0] = g.read<float>(0x5926D8);
            r.put(v0, uint32_t(int32_t(r.u32(a0)) >> 3));
            r.put(v0, r.u32(v0) + r.u32(a1));
            r.put(v0, r.u32(v1) - r.u32(v0));
            r.setBits(1, r.u32(v0));
            c->f[1] = FPU_CVT_S_W(int32_t(r.bits(1)));
            if (r.compare(FPU_C_OLT_S(c->f[0], c->f[1])))
            {
                r.put64(v0, 0);
                return frame.restoreAndReturn(finish);
            }

            // A random predicted-ball slot, and the headings against it.
            r.put(a0, 10);
            M11_CALL(kFramesToTicks, 0xAED900);
            r.put64(s2, r.u64(v0));
            r.put(v0, ballPointer());
            r.putZ(a1, lhu(r.u32(v0) + 0x58));
            r.putZ(a0, lhu(reference + 0x26));
            M11_CALL(kPlayerShortAngle, 0xAED914);
            r.put64(v0, r.u64(v0) & 0xFFFF);
            // Ball direction against the reference heading: within 80 use the ball's direction, else the reference's.
            if (r.put64(v0, int32_t(r.u32(v0)) < 80))
            {
                r.put(v0, ballPointer());
                r.putZ(a1, lhu(r.u32(v0) + 0x58));
                r.putZ(a0, lhu(player + 0x10C));
                M11_CALL(kHeadingDelta, 0xAED944);
            }
            else
            {
                r.putZ(a1, lhu(reference + 0x26));
                r.putZ(a0, lhu(player + 0x10C));
                M11_CALL(kHeadingDelta, 0xAED930);
            }
            r.put64(s4, r.u64(v0) & 0xFFFF);
            r.putZ(a1, lhu(reference + 0x26));
            r.putZ(a0, lhu(player + 0x26));
            M11_CALL(kHeadingDelta, 0xAED954);
            r.put64(v0, r.u64(v0) & 0xFFFF);
            if (r.put64(at, r.s64(v0) < r.s64(s4)))
                r.put64(s4, r.u64(v0)); // the smaller of the two angles
            const uint32_t slotOffset = r.put(v1, r.u32(s2) << 2);
            r.put(v0, ballPointer());
            const uint32_t predicted = r.put(v0, slotOffset + r.u32(v0));
            c->f[12] = g.read<float>(predicted + 0x47C);
            c->f[13] = g.read<float>(predicted + 0xB7C);
            r.put64(a0, r.u64(s1));
            M11_CALL(kBearingToPoint, 0xAEDA2C);
            const bool narrow = r.put64(at, r.s64(s4) < 8193) != 0;
            r.put64(s2, r.u64(v0) & 0xFFFF); // s2 is now the heading to the predicted position

            if (narrow)
            {
                M11_BACK(0xAEDA40, 0xAED974);
                // Is the other player (0xA9C640) in the way? Both angles under 8193 rule the action out.
                r.put64(a0, r.u64(s1));
                M11_CALL(0xA9C640, 0xAED974);
                r.put64(a0, r.u64(s2));
                r.put64(a1, r.u64(v0));
                M11_CALL(kHeadingDelta, 0xAED980);
                r.put64(v0, r.u64(v0) & 0xFFFF);
                if (r.put64(at, int32_t(r.u32(v0)) < 8193))
                {
                    r.putZ(a1, lhu(reference + 0x26));
                    r.putZ(a0, lhu(player + 0x26));
                    M11_CALL(kHeadingDelta, 0xAED99C);
                    r.put64(v0, r.u64(v0) & 0xFFFF);
                    if (r.put64(at, int32_t(r.u32(v0)) < 8193))
                    {
                        r.put64(v0, 0);
                        return frame.restoreAndReturn(finish);
                    }
                }
            }
            else
                M11_BACK(0xAEDA38, 0xAED9BC);

            // Turn error to the predicted position; a large one falls back to the stored heading.
            r.putZ(a1, lhu(player + 0x26));
            r.put64(a0, r.u64(s2));
            M11_CALL(kPlayerShortAngle, 0xAED9C0);
            r.put64(v0, r.u64(v0) & 0xFFFF);
            if (!r.put64(v0, int32_t(r.u32(v0)) < 48))
                r.putZ(s2, lhu(player + 0x10C));
            r.putZ(a0, lhu(player + 0x26));
            r.put64(a1, r.u64(s2));
            M11_CALL(kHeadingDelta, 0xAED9E0);
            const uint32_t turn = uint32_t(r.put64(v1, r.u64(v0) & 0xFFFF));
            const uint32_t flagC = r.putZ(v0, g.read<uint8_t>(record + 0x10));
            bool decide = true; // go on to the flag checks (aed9f8)
            if (flagC == 0)
            {
                // beqzl: its delay slot runs when taken
                if (!r.put64(at, int32_t(turn) < 12289))
                    M11_BACK(0xAEDA48, 0xAED9F8);
                else
                {
                    decide = false;
                    r.put(v0, 1);
                }
            }
            if (decide)
            {
                if (r.putZ(v0, g.read<uint8_t>(record + 0xE)) != 0)
                {
                    r.put64(v0, 0);
                    return frame.restoreAndReturn(finish);
                }
                if (r.putZ(v0, g.read<uint8_t>(record + 0xF)) != 0)
                {
                    r.put64(v0, 0);
                    return frame.restoreAndReturn(finish);
                }
                // The other flag clear: a rating-scaled chance (0x288670 of squad +0x6B, a fraction of 8) decides.
                r.putZ(a2, g.read<uint8_t>(player + 0x12));
                r.put(a0, 0x590000);
                const uint32_t member2 = r.putZ(v1, g.read<uint8_t>(player + 0x11));
                const uint32_t team2 = r.u32(a2);
                r.put(a0, kSquads);
                r.put(a1, 20);
                r.put(a2, 105 * team2);
                r.put(v1, kSquads + 26880 * team2);
                const uint32_t byte = r.putZ(v0, g.read<uint8_t>(kSquads + 26880 * team2 + 840 * member2 + 0x6B));
                r.putZ(a0, byte & 0x7F);
                M11_CALL(kScaleRating, 0xAEDB08);
                r.put64(v1, 0xFFFFFFFF88888889ull);
                const uint32_t scaledRating = r.u32(v0);
                const int64_t product2 = int64_t(int32_t(0x88888889u)) * int64_t(int32_t(scaledRating));
                c->lo = uint64_t(int64_t(int32_t(product2)));
                c->hi = uint64_t(int64_t(int32_t(product2 >> 32)));
                r.put(a1, scaledRating >> 31);
                r.put64(a0, c->hi);
                r.put(v1, 8);
                r.put(v0, r.u32(a0) + scaledRating);
                r.put(v0, uint32_t(int32_t(r.u32(v0)) >> 4));
                r.put(v0, r.u32(v0) + r.u32(a1));
                r.put(a0, r.u32(v1) - r.u32(v0));
                M11_CALL(kFramesToTicks, 0xAEDB38);
                r.setBits(1, r.u32(v0));
                r.put(v0, 0x590000);
                c->f[0] = g.read<float>(0x5926D8);
                c->f[1] = FPU_CVT_S_W(int32_t(r.bits(1)));
                if (r.compare(FPU_C_OLT_S(c->f[0], c->f[1])))
                {
                    r.put64(v0, 0);
                    return frame.restoreAndReturn(finish);
                }
                r.putZ(a0, lhu(player + 0x10C));
                r.putZ(a1, lhu(player + 0x26));
                M11_CALL(kPlayerShortAngle, 0xAEDB64);
                r.put64(v0, r.u64(v0) & 0xFFFF);
                if (!r.put64(at, int32_t(r.u32(v0)) < 65))
                {
                    r.put64(v0, 0);
                    return frame.restoreAndReturn(finish);
                }
                r.putZ(a0, lhu(player + 0x26));
                r.put64(a1, r.u64(s2));
                M11_CALL(kHeadingDelta, 0xAEDB84);
                r.put64(v0, r.u64(v0) & 0xFFFF);
                if (!r.put64(at, int32_t(r.u32(v0)) < 12289))
                {
                    r.put64(v0, 0);
                    return frame.restoreAndReturn(finish);
                }
                r.putZ(a0, lhu(player + 0x28));
                r.putZ(a1, lhu(reference + 0x28));
                M11_CALL(kPlayerShortAngle, 0xAEDBA4);
                r.put64(v0, r.u64(v0) & 0xFFFF);
                if (r.put64(v0, int32_t(r.u32(v0)) < 32))
                {
                    const uint32_t facing = r.putZ(v0, g.read<uint8_t>(reference + 0));
                    r.put(v0, facing << 1);
                    r.put(v0, r.u32(v0) + player);
                    r.putZ(a1, lhu(r.u32(v0) + 0x128));
                    r.put64(a0, r.u64(s2));
                    M11_CALL(kPlayerShortAngle, 0xAEDC00);
                    r.put64(v0, r.u64(v0) & 0xFFFF);
                    if (r.put64(at, int32_t(r.u32(v0)) < 32))
                    {
                        r.put64(v0, 0);
                        return frame.restoreAndReturn(finish);
                    }
                    M11_BACK(0xAEDC10, 0xAEDBBC);
                }
                // aedbbc: the player's own angle limits.
                if (r.put64(at, r.s64(s4) < 20480))
                {
                    if (!r.put64(v0, r.s64(s4) < 18432))
                    {
                        const uint32_t window = r.put(v0, g.read<uint32_t>(record + 4));
                        r.put(at, 0x10000);
                        r.put64(at, r.u64(at) | 0xB901);
                        if (!r.put64(at, uint64_t(int64_t(int32_t(window))) < r.u64(at)))
                        {
                            r.put64(v0, 0);
                            return frame.restoreAndReturn(finish);
                        }
                    }
                }
                r.put(v0, 1); // delay slot of the jump back
                M11_BACK(0xAEDC20, 0xAEDA54);
            }

            // aeda5c: speed bands pick the action variant.
            const uint32_t speed = r.put(v0, g.read<uint32_t>(player + 0x1C));
            if (r.put64(at, int32_t(speed) < 6401))
            {
                r.put(v1, 1); // 0 in the bnez delay slot, then 1 in the delay slot of the jump back
                M11_BACK(0xAEDC28, 0xAEDA94);
            }
            else if (r.put64(at, int32_t(speed) < 6912))
            {
                r.put64(v1, 0);
                const uint32_t window = r.put(v0, g.read<uint32_t>(record + 4));
                r.put(at, 0x10000);
                r.put64(at, r.u64(at) | 0xB901);
                if (!r.put64(at, uint64_t(int64_t(int32_t(window))) < r.u64(at)))
                    r.put(v1, 1);
            }
            else
                r.put64(v1, 0);
            r.put(v0, 1);
            if (r.u64(v1) != r.u64(v0))
            {
                r.put64(a0, r.u64(s1));
                r.put64(a1, r.u64(s0));
                M11_CALL(0xAEC650, 0xAEDAB4);
            }
            else
            {
                r.put64(a0, r.u64(s1));
                r.put64(a1, r.u64(s0));
                M11_CALL(0xAECD00, 0xAEDAA4);
            }
            return frame.restoreAndReturn(finish);
        }

#undef M11_CALL
#undef M11_BACK
    }

    void addM11Rewrites()
    {
        auto m11 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "m11", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        m11("Pes6Player_UpdateBallApproachState", 0x9DD940, updateBallApproachState);
        m11("Pes6Player_SteerTowardsPredictedBall", 0xBF08C0, steerTowardsPredictedBall);
        // excluded 14/12: the match with a human player diverges with it at vb4.850 (REWRITE.md §47)
        // m11("Pes6Player_TestAerialBallReach", 0xA21680, testAerialBallReach, 1u << v0);
        // excluded 14/12: the match with a human player diverges with it at vb4.850 (REWRITE.md §47)
        // m11("Pes6Ai_TryStartChaseAction", 0xAED7F0, tryStartChaseAction, 1u << v0);
    }
}
