// Match overlay, batch "m2": heading turns, keeper ball handling, speed adjustment, bank motion mapping, ...
// Every function is written by hand with named fields; the temporaries the original leaves behind (including the
// 128-bit upper halves that a conditional move copies) are reproduced path by path, and the guest state is the
// original's at every call, so a scheduler stop resumes in the generated code.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <bit>
#include <cmath>
#include <cstring>

namespace pes6::rewrite
{
    namespace
    {
        enum : int
        {
            zero = 0, at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7, s0 = 16, s1, s2, s3, s4, s5, s6, s7, t8, t9, gp = 28, spr, s8, ra = 31
        };

        // A view of the general registers: 32-bit results are sign-extended into the low half, the upper 64 bits stay
        // as they are (only a conditional move copies all 128).
        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            // movn / movz: the whole 128-bit register is copied
            void moveVec(int dst, int src) { SET_GPR_VEC(c, dst, GPR_VEC(c, src)); }
            void product(int dest, int64_t value)
            {
                c->lo = uint64_t(int64_t(int32_t(value)));
                c->hi = uint64_t(int64_t(int32_t(value >> 32)));
                if (dest) SET_GPR_S32(c, dest, int32_t(value));
            }
            // div: the quotient in LO, the remainder in HI (MIPS results for a zero divisor and INT_MIN / -1)
            void divide(int32_t dividend, int32_t divisor)
            {
                if (divisor == 0)
                {
                    c->lo = dividend < 0 ? 1ull : ~0ull;
                    c->hi = uint64_t(int64_t(dividend));
                }
                else if (divisor == -1 && dividend == INT32_MIN)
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
            void setFlag(bool condition) { c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u; }
        };

        inline float floatOf(uint32_t bits) { return std::bit_cast<float>(bits); }
        inline uint32_t bitsOf(float f) { return std::bit_cast<uint32_t>(f); }

        // Saved registers as the compiler's prologue lays them out: ra at raOffset, s0.. in 16-byte slots below it,
        // f20.. at sp. enter() writes the frame, restoreAndReturn() reloads it and returns through jr ra.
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

        // The caller has already executed the delay slot.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        // ---------------------------------------------------------------------------------------------------------
        // Player fields used by the turning code
        // ---------------------------------------------------------------------------------------------------------
        namespace pl
        {
            constexpr uint32_t info = 0x04;        // animation record
            constexpr uint32_t turning = 0x1C;     // nonzero while a scripted turn is running
            constexpr uint32_t facing = 0x26;      // body heading, 0x10000 = full turn
            constexpr uint32_t travel = 0x28;      // travel heading
            constexpr uint32_t turnTarget = 0x34;  // heading the turn is heading for
            constexpr uint32_t turnStep = 0x38;    // heading change per frame of the turn
            constexpr uint32_t savedFacing = 0x42; // facing kept while no turn runs
        }
        namespace anim
        {
            constexpr uint32_t speed = 0x28;       // float, animation speed scale
            constexpr uint32_t motion = 0x30;      // u16 motion id
            constexpr uint32_t mirrored = 0x2D;    // u8 mirror flag (turn direction)
        }

        // ---------------------------------------------------------------------------------------------------------
        // 0xA11DD0 Pes6Player_UpdateTurnToHeading(player, heading, restart)
        // Continue a running turn animation (motions 897-899) or choose a new one from the angular error to
        // `heading`: a quick turn of the body (error < 6145 units, or < 16385 when allowed by the speed flag),
        // else a small, medium or large turn motion whose per-frame step is derived from the animation length.
        // Returns 1 when a turn motion was (re)started, 0 otherwise.
        // ---------------------------------------------------------------------------------------------------------
        Result updateTurnToHeading(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 80, 64, 4, 0};
            if (!frame.enter()) return Result::Declined;
            const uint32_t player = r.u32(a0);
            const uint32_t heading = r.u32(a1);
            const bool restart = r(a2) != 0;
            r.u64(s3, r(a0));
            r.u64(s2, r(a1));
            r.u64(s1, r(a2));
            auto done = [&] { return frame.restoreAndReturn(0xA121A8); };
            auto info = [&] { return g.read<uint32_t>(player + pl::info); };
            auto facingNow = [&] { return g.read<uint16_t>(player + pl::facing); };
            // CommitMotion(info, mode) and StartMotion(info, id, flags): a0 = info, and the arguments of the call
            auto commit = [&](uint32_t mode, uint32_t site) {
                r.s32(a0, info());
                r.s32(a1, mode);
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(0x207390, site);
            };
            auto start = [&](uint32_t motion, uint32_t flags, uint32_t site) {
                r.s32(a1, motion);
                r.s32(a2, flags);
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(0x209A00, site);
            };
            // turn length in frames: table entry of the current motion (gp-32420 -> +0x2FD8) minus 2, scaled by speed
            auto turnFrames = [&](uint32_t site) {
                const uint32_t a = info();
                r.s32(a0, a);
                r.s32(v0, g.read<uint32_t>(r.u32(gp) - 32420));
                r.u64(v1, g.read<uint16_t>(a + anim::motion));
                c->f[12] = g.read<float>(a + anim::speed);
                r.s32(v1, r.u32(v1) << 2);
                r.s32(v0, r.u32(v1) + r.u32(v0));
                r.s32(v0, g.read<uint32_t>(r.u32(v0) + 0x2FD8));
                r.s32(a0, r.u32(v0) - 2);
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(0x9F4DC0, site);
            };

            // --- gate: B29CB0() must be 0, or B2A340(0x5E3934) must be 4
            PES6_CALL(0xB29CB0, 0xA11DF0);
            if (r(v0) != 0)
            {
                r.s32(a0, 0x5E0000);
                r.s32(a0, r.u32(a0) + 14644);
                PES6_CALL(0xB2A340, 0xA11FC0);
                r.s32(v1, 4);
                if (r(v0) != r(v1))
                {
                    r.u64(v0, 0);
                    return done();
                }
            }

            // --- no turn running: remember the current facing
            r.s32(v0, g.read<uint32_t>(player + pl::turning));
            if (r(v0) == 0)
            {
                r.u64(v0, facingNow());
                g.write<uint16_t>(player + pl::savedFacing, uint16_t(r(v0)));
            }

            r.s32(a0, info());
            r.s32(v0, 897);
            r.u64(v1, g.read<uint16_t>(r.u32(a0) + anim::motion));
            bool inTurnMotion = true;
            if (r(v1) != 897)
            {
                r.s32(v0, 899);
                if (r(v1) != 899)
                {
                    r.s32(v0, 898);
                    if (r(v1) != 898) inTurnMotion = false;
                }
            }

            bool classify = true; // false: the turn motion decided the answer (return 1)
            if (!inTurnMotion)
            {
                r.u64(a0, facingNow());
            }
            else
            {
                // advance the running turn by one step in its direction
                r.u64(a1, g.read<uint8_t>(r.u32(a0) + anim::mirrored));
                r.s32(v1, uint32_t(-1));
                r.u64(v0, g.read<uint16_t>(player + pl::turnStep));
                r.s32(a0, 1);
                if (r(a1) != 0) r.moveVec(a0, v1);
                r.product(v1, int64_t(int32_t(r.u32(v0))) * int32_t(r.u32(a0)));
                r.u64(v0, facingNow());
                r.u64(v1, r(v1) & 0xFFFF);
                r.u64(a0, r(s3));
                r.s32(v0, r.u32(v0) - r.u32(v1));
                g.write<uint16_t>(player + pl::facing, uint16_t(r(v0)));
                PES6_CALL(0x930240, 0xA11E68); // ApplyMotionMovement(player)
                r.s32(a0, info());
                PES6_CALL(0x207D10, 0xA11E70); // IsMotionAtStart(info)
                if (r(v0) != 0)
                {
                    // the motion has reached its start: restart it and drop the turn flag
                    r.s32(a0, info());
                    r.u64(a1, 0);
                    r.u64(a2, 0);
                    PES6_CALL(0x209A00, 0xA11FE8);
                    if (!commit(4, 0xA11FF8)) return Result::Resumed;
                    g.write<uint32_t>(player + pl::turning, 0);
                }
                r.u64(a0, g.read<uint16_t>(player + pl::turnTarget));
                r.u64(a1, r(s2));
                PES6_CALL(0x9B30B0, 0xA11E84); // angular difference(turnTarget, heading)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 33);
                if (r(at) != 0)
                {
                    r.s32(v0, 1); // the turn has reached the requested heading
                    return done();
                }
                r.u64(a0, facingNow());
            }

            // --- angular error between the current facing and the heading
            r.u64(a1, r(s2));
            PES6_CALL(0x9B3070, 0xA11EA8);
            r.u64(s0, r(v0) & 0xFFFF);
            r.u64(at, r.s(s0) < 6145);
            r.u64(a0, 0);
            bool quickTurn = false;
            if (r(at) != 0)
            {
                r.u64(a0, 1);
                quickTurn = true;
            }
            else
            {
                // 591E4C: a mode flag; 5926E8 (u8) against the float limit 5926D8 allows turns up to 16384
                r.u64(v0, g.read<uint8_t>(0x591E4C));
                if (r(v0) == 0)
                {
                    r.s32(v0, 0x590000);
                    r.s32(v1, 0x590000);
                    r.u64(v0, g.read<uint8_t>(0x5926E8));
                    c->f[1] = g.read<float>(0x5926D8);
                    c->f[0] = float(int32_t(r.u32(v0)));
                    const bool withinLimit = c->f[1] <= c->f[0];
                    r.setFlag(withinLimit);
                    if (withinLimit)
                    {
                        r.u64(at, r.s(s0) < 16385);
                        if (r(at) != 0)
                        {
                            r.u64(a0, 1);
                            quickTurn = true;
                        }
                    }
                }
            }

            if (quickTurn)
            {
                // quick turn: restart the idle/step motion unless it already is one, then let the sampler move
                if (restart)
                {
                    r.s32(a0, info());
                    r.s32(v0, 274);
                    r.u64(v1, g.read<uint16_t>(r.u32(a0) + anim::motion));
                    bool skip = r(v1) == r(v0);
                    if (!skip) skip = r(v1) == 0;
                    if (!skip)
                    {
                        r.s32(v0, 25);
                        skip = r(v1) == r(v0);
                    }
                    if (!skip)
                    {
                        r.u64(a1, 0);
                        r.u64(a2, 0);
                        PES6_CALL(0x209A00, 0xA11F70);
                        if (!commit(6, 0xA11F7C)) return Result::Resumed;
                    }
                }
                r.s32(v0, g.read<uint32_t>(r.u32(gp) - 32420));
                r.s32(v1, 0x44800000);
                c->f[1] = floatOf(r.u32(v1));
                c->f[0] = g.read<float>(r.u32(v0));
                c->f[0] = ps2::mul(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                SET_GPR_U32(c, a1, bitsOf(c->f[0]));
                r.u64(a0, r(s3));
                c->f[2] = float(std::bit_cast<int32_t>(c->f[1]));
                PES6_CALL(0xB00970, 0xA11FA0);
                r.s32(v0, g.read<uint32_t>(player + pl::turning));
                if (r(v0) == 0)
                {
                    r.u64(v0, facingNow());
                    g.write<uint16_t>(player + pl::travel, uint16_t(r(v0)));
                }
                r.u64(v0, 0);
                return done();
            }

            // --- slow turn: remember the direction (is the target within a half turn to the left?)
            r.u64(a2, facingNow());
            r.s32(v0, info());
            r.s32(a0, 0x10000);
            r.s32(v1, 0x8001);
            r.u64(at, r.s(s0) < 24576);
            r.u64(a1, r(s2) & 0xFFFF);
            r.s32(a1, r.u32(a1) - r.u32(a2));
            r.s32(a0, r.u32(a1) + r.u32(a0));
            r.u64(a0, r(a0) & 0xFFFF);
            r.u64(v1, r.s(a0) < r.s(v1));
            g.write<uint8_t>(r.u32(v0) + anim::mirrored, uint8_t(r(v1)));
            g.write<uint16_t>(player + pl::turnTarget, uint16_t(r(s2)));

            if (r(at) == 0)
            {
                // large turn (>= 24576): motion 898, 5 << 11 units per frame against the mirror direction
                r.s32(a0, info());
                r.s32(a1, 898);
                r.s32(a2, 8);
                PES6_CALL(0x209A00, 0xA120A8);
                r.s32(a2, info());
                r.s32(a0, 1);
                r.s32(v1, uint32_t(-1));
                r.u64(v0, facingNow());
                r.u64(a2, g.read<uint8_t>(r.u32(a2) + anim::mirrored));
                if (r(a2) != 0) r.moveVec(a0, v1);
                r.s32(v1, r.u32(a0) << 2);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v1, r.u32(v1) << 11);
                r.u64(v1, r(v1) & 0xFFFF);
                r.s32(v0, r.u32(v0) - r.u32(v1));
                g.write<uint16_t>(player + pl::facing, uint16_t(r(v0)));
                if (!commit(4, 0xA120E0)) return Result::Resumed;
                r.u64(a0, r(s3));
                r.s32(a1, 180);
                PES6_CALL(0xA9DFF0, 0xA120EC);
                g.write<uint16_t>(player + pl::turnStep, uint16_t(r(v0)));
                r.s32(v0, 1);
                return done();
            }

            r.s32(v0, r.s(s0) < 12288);
            if (r(v0) == 0)
            {
                // medium turn (12288..24575): motion 899, step = error / turn frames
                r.s32(a0, info());
                r.s32(a1, 899);
                r.u64(a2, 0);
                PES6_CALL(0x209A00, 0xA12050);
                if (!commit(4, 0xA1205C)) return Result::Resumed;
                if (!turnFrames(0xA12080)) return Result::Resumed;
                r.divide(int32_t(r.u32(s0)), int32_t(r.u32(v0)));
                r.s32(v0, uint32_t(c->lo));
                g.write<uint16_t>(player + pl::turnStep, uint16_t(r(v0)));
                r.s32(v0, 1);
                return done();
            }

            // small turn (< 12288): motion 897 with the animation speed randomised by 100..149 percent
            r.s32(a0, info());
            r.s32(a1, 897);
            r.u64(a2, 0);
            PES6_CALL(0x209A00, 0xA12100);
            if (!commit(4, 0xA1210C)) return Result::Resumed;
            r.s32(v0, info());
            r.s32(a0, 50);
            r.s32(s0, r.u32(v0) + anim::speed);
            PES6_CALL(0xBBB8C0, 0xA1211C); // random(50)
            r.s32(v1, r.u32(v0) + 100);
            c->f[1] = floatOf(r.u32(v1));
            r.s32(v0, 0x42C80000);
            c->f[0] = floatOf(r.u32(v0));
            c->f[2] = float(int32_t(r.u32(v1)));
            c->f[1] = g.read<float>(r.u32(s0));
            c->f[1] = ps2::mul(c->f[1], c->f[2]);
            c->f[0] = g.fdiv(c->f[1], c->f[0]);
            g.write<float>(r.u32(s0), c->f[0]);
            if (!turnFrames(0xA12168)) return Result::Resumed;
            r.u64(a0, facingNow());
            r.u64(a1, r(s2));
            r.u64(s0, r(v0));
            PES6_CALL(0x9B3070, 0xA12178);
            r.u64(v0, r(v0) & 0xFFFF);
            r.divide(int32_t(r.u32(v0)), int32_t(r.u32(s0)));
            r.s32(v0, uint32_t(c->lo));
            g.write<uint16_t>(player + pl::turnStep, uint16_t(r(v0)));
            r.s32(v0, 1);
            return done();
        }


        // ---------------------------------------------------------------------------------------------------------
        // Ball and match globals used by the keeper code
        // ---------------------------------------------------------------------------------------------------------
        namespace ballf
        {
            constexpr uint32_t state = 0x84;        // u16 ball action
            constexpr uint32_t lastKind = 0x8C;     // u8 kind of the last touch (touch history, newest first)
            constexpr uint32_t prevKind = 0x8D;     // u8 kind of the touch before
            constexpr uint32_t toucher = 0x96;      // u8[10] player ids of the recent touches, newest first (255 = none)
            constexpr uint32_t prevToucher = 0x97;  // second entry of the same list
            constexpr uint32_t restartA = 0xA4;     // u16
            constexpr uint32_t restartB = 0xA6;     // u16
            constexpr uint32_t reach = 0xFC;        // int per prediction slot (+4 * slot)
            constexpr uint32_t predictX = 0x47C;    // float per prediction slot
            constexpr uint32_t predictZ = 0xB7C;    // float per prediction slot
        }
        constexpr uint32_t kPlayerRecords = 0x58E5B0; // 23 match player records of 0x240 bytes (teamOf at +0x13)
        constexpr uint32_t kRestartTaker = 0x591E19;   // id of the player taking the restart, 255 = none
        constexpr uint32_t kSideFlag = 0x591E4C;
        constexpr uint32_t kPredictSlot = 0x5926E4;    // u8 index of the current ball prediction
        constexpr uint32_t kMatchFloatLimit = 0x5926D8;

        // ---------------------------------------------------------------------------------------------------------
        // 0x9BF770 Pes6Player_CanKeeperHandleBall(keeper, checkPosition)
        // Is the keeper allowed to claim the ball? No while the restart rules or the touch history forbid it
        // (the keeper played it last with a kick of kind 16, a team mate passed it back, ...), yes when the last
        // touches came from the opponents. With checkPosition the predicted ball must also lie in the keeper's
        // penalty area (direction-adjusted X <= -9241, |Z| <= 5160).
        // ---------------------------------------------------------------------------------------------------------
        Result canKeeperHandleBall(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 80, 64, 4, 0};
            if (!frame.enter()) return Result::Declined;
            auto done = [&](uint32_t value) {
                r.u64(v0, value);
                return frame.restoreAndReturn(0x9BFE9C);
            };
            auto ball = [&] { return g.read<uint32_t>(r.u32(gp) - 32252); };
            auto call = [&](uint32_t target, uint32_t site) {
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(target, site);
            };
            // roster index of a touch entry (255 = none -> 1, else id % 23), and the address of its record
            auto rosterIndex = [&](int idReg) {
                r.s32(v1, 255);
                if (r(idReg) == r(v1))
                    r.u64(a1, 1);
                else
                {
                    r.s32(v1, 23);
                    r.divide(int32_t(r.u32(idReg)), 23);
                    r.u64(a1, c->hi);
                }
            };
            auto recordAddress = [&](int idx, int tmp, int sum) {
                r.s32(tmp, r.u32(idx) << 3);
                r.s32(v1, 0x590000);
                r.s32(sum, r.u32(tmp) + r.u32(idx));
                r.s32(v1, r.u32(v1) - 6736);
                r.s32(sum, r.u32(sum) << 6);
            };

            // --- 1. no restart taker -> no; set-piece states
            r.s32(v0, 0x590000);
            r.u64(s1, r(a1));
            r.u64(v1, g.read<uint8_t>(kRestartTaker));
            r.s32(v0, 255);
            r.u64(s0, r(a0));
            if (r(v1) == r(v0)) return done(0);
            r.s32(v0, 0x590000);
            r.s32(v1, 7);
            r.u64(v0, g.read<uint8_t>(0x591C09));
            if (r(v0) != r(v1))
            {
                r.s32(a0, 1);
                PES6_CALL(0x9E1C90, 0x9BF7E4);
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 5);
                r.u64(v0, r(v1) == r(v0) ? 1 : 0);
            }
            else
                r.u64(v0, 1);
            if (r(v0) != 0)
            {
                // a dead-ball state: only while the ball is in state 9, and then by a random roll
                r.s32(v1, ball());
                r.s32(v0, 9);
                r.u64(v1, g.read<uint16_t>(r.u32(v1) + ballf::state));
                if (r(v1) != r(v0)) return done(0);
                r.s32(a0, 64);
                PES6_CALL(0x2AE670, 0x9BF804);
                c->f[1] = floatOf(r.u32(v0));
                r.s32(v0, 0x590000);
                c->f[0] = g.read<float>(kMatchFloatLimit);
                c->f[1] = float(std::bit_cast<int32_t>(c->f[1]));
                const bool pass = c->f[0] <= c->f[1];
                r.setFlag(pass);
                return done(pass ? 1 : 0);
            }
            r.s32(a0, 1);
            PES6_CALL(0x9E1C90, 0x9BF830);
            r.u64(v1, r(v0) & 0xFF);
            r.s32(a0, 1);
            bool refused = false;
            if (r(v1) == 1)
            {
                r.s32(v0, 0xCC0000);
                r.u64(v0, g.read<uint16_t>(0xCBCDE8));
                r.u64(at, r.s(v0) > 0);
                if (r(at) != 0)
                {
                    r.s32(v0, 0xCC0000);
                    r.u64(v1, g.read<uint8_t>(r.u32(s0)));
                    r.u64(v0, g.read<uint8_t>(0xCBCDE2));
                    refused = r(v1) == r(v0);
                }
            }
            else
            {
                r.s32(v0, 10);
                if (r(v1) == r(v0))
                {
                    r.s32(v0, 0x590000);
                    r.s32(v1, 4);
                    r.u64(v0, g.read<uint8_t>(0x5926FE));
                    if (r(v0) == r(v1))
                    {
                        r.s32(v0, 0x590000);
                        r.u64(v0, g.read<uint8_t>(0x5926FD));
                        if (r(v0) == r(a0))
                        {
                            r.s32(v0, 0xCC0000);
                            r.u64(v1, g.read<uint8_t>(r.u32(s0)));
                            r.u64(v0, g.read<uint8_t>(0xCBCDE2));
                            refused = r(v1) == r(v0);
                        }
                    }
                }
                else
                {
                    r.s32(v0, 0x590000);
                    r.s32(v1, 3);
                    r.u64(v0, g.read<uint8_t>(0x591F24));
                    refused = r(v0) == r(v1) || r(v0) == r(a0);
                }
            }
            if (refused) return done(0);

            // --- 2. optional position test: the predicted ball must be deep in the keeper's own area
            if (r(s1) != 0)
            {
                r.u64(a0, r(s0));
                PES6_CALL(0x98F150, 0x9BF900);
                if (r(v0) == 0) return done(0);
                r.s32(v0, 0x590000);
                r.s32(v1, uint32_t(int32_t(int16_t(g.read<uint16_t>(r.u32(s0) + 0x14)))));
                r.u64(a1, g.read<uint8_t>(kPredictSlot));
                r.s32(a0, ball());
                c->f[2] = floatOf(r.u32(v1));
                r.s32(v0, 0xC6106400);
                c->f[0] = floatOf(r.u32(v0));
                c->f[2] = float(std::bit_cast<int32_t>(c->f[2]));
                r.s32(v0, r.u32(a1) << 2);
                r.s32(v0, r.u32(v0) + r.u32(a0));
                c->f[1] = g.read<float>(r.u32(v0) + ballf::predictX);
                c->f[1] = ps2::mul(c->f[2], c->f[1]);
                r.setFlag(c->f[1] <= c->f[0]);
                if (!(c->f[1] <= c->f[0])) return done(0);
                c->f[0] = g.read<float>(r.u32(v0) + ballf::predictZ);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                SET_GPR_U32(c, v0, bitsOf(c->f[0]));
                if (int32_t(r.u32(v0)) <= 0) r.s32(v0, 0u - r.u32(v0));
                c->f[0] = floatOf(r.u32(v0));
                c->f[1] = float(std::bit_cast<int32_t>(c->f[0]));
                r.s32(v0, 0x45A14000);
                c->f[0] = floatOf(r.u32(v0));
                r.setFlag(c->f[1] <= c->f[0]);
                if (!(c->f[1] <= c->f[0])) return done(0);
            }

            // --- 3. the touch history: how many of the newest touches are this player's, and what they were
            r.s32(s1, ball());
            r.u64(a2, 0);
            r.u64(v0, g.read<uint8_t>(r.u32(s0)));
            r.s32(a0, 16);
            r.u64(a1, r(s1));
            for (;;)
            {
                r.u64(v1, g.read<uint8_t>(r.u32(a1) + ballf::toucher));
                if (r(v1) != r(v0)) break;
                r.u64(v1, g.read<uint8_t>(r.u32(a1) + ballf::lastKind));
                if (r(v1) == r(a0)) return done(0); // he already kicked it with kind 16
                r.s32(a2, r.u32(a2) + 1);
                r.u64(v1, r.s(a2) < 10);
                r.s32(a1, r.u32(a1) + 1);
                if (!r(v1)) break;
                PES6_BACK(0x9BF9D8, 0x9BF9B8);
            }
            r.s32(v1, 10);
            if (r(a2) == r(v1)) return done(0); // all ten touches are his
            r.s32(a0, r.u32(a2) + r.u32(s1));
            r.s32(v1, 255);
            r.u64(a0, g.read<uint8_t>(r.u32(a0) + ballf::toucher));
            rosterIndex(a0);
            recordAddress(a1, a0, a1);
            r.u64(a0, g.read<uint8_t>(r.u32(s0) + 0x13));
            r.s32(v1, r.u32(v1) + r.u32(a1));
            r.u64(v1, g.read<uint8_t>(r.u32(v1) + 0x13));
            if (r(a0) == r(v1))
            {
                // the first foreign touch came from his own team: a pass back (kinds 1 and 2) is refused
                r.s32(a0, r.u32(a2) + r.u32(s1));
                r.s32(v1, 2);
                r.u64(a0, g.read<uint8_t>(r.u32(a0) + ballf::lastKind));
                if (r(a0) == r(v1)) return done(0);
                r.s32(v1, 1);
                if (r(a0) == r(v1)) return done(0);
            }
            r.u64(a1, g.read<uint16_t>(r.u32(s1) + ballf::state));

            // --- 4. the ball's own state
            r.s32(v1, 16);
            if (r(a1) == r(v1)) return done(0);
            r.s32(a0, 11);
            if (r(a1) == r(a0))
            {
                r.u64(v1, g.read<uint16_t>(r.u32(s1) + ballf::restartA));
                if (r(v1) == 0)
                {
                    r.u64(v1, g.read<uint16_t>(r.u32(s1) + ballf::restartB));
                    if (r(v1) == r(a0)) return done(1);
                }
            }

            // --- 5. the keeper is the restart taker (or the ball is in state 13): compare the sides of the two newest
            // touchers when no touch kind is recorded; refusals and fall-throughs share the check of the kinds
            r.s32(v1, 0x590000);
            r.u64(v1, g.read<uint8_t>(kSideFlag));
            bool direct = r(v0) == r(v1);
            if (!direct)
            {
                r.s32(v0, 13);
                direct = r(a1) == r(v0);
            }
            if (direct)
            {
                r.u64(v0, g.read<uint8_t>(r.u32(s1) + ballf::lastKind));
                bool kindRecorded = r(v0) != 0;
                if (!kindRecorded)
                {
                    r.u64(v0, g.read<uint8_t>(r.u32(s1) + ballf::prevKind));
                    kindRecorded = r(v0) != 0;
                }
                if (!kindRecorded)
                {
                    r.s32(v0, ball());
                    r.u64(a0, g.read<uint8_t>(r.u32(v0) + ballf::toucher));
                    if (!call(0xAFBAB0, 0x9BFAE4)) return Result::Resumed;
                    r.u64(a0, g.read<uint8_t>(r.u32(s1) + ballf::prevToucher));
                    r.u64(s1, r(v0) & 0xFF);
                    if (!call(0xAFBAB0, 0x9BFAF0)) return Result::Resumed;
                    r.u64(v0, r(v0) & 0xFF);
                    if (r(s1) == r(v0)) return done(0); // both touches by the same side
                }
                // the previous touch kind decides: 16 no; 15, 8, 11 yes; else go on
                r.s32(s1, ball());
                r.s32(v0, 16);
                r.u64(v1, g.read<uint8_t>(r.u32(s1) + ballf::prevKind));
                if (r(v1) == r(v0)) return done(0);
                for (uint32_t kind : {15u, 8u, 11u})
                {
                    r.s32(v0, kind);
                    if (r(v1) == r(v0)) return done(1);
                }
            }

            // --- 6. the keeper is not the restart taker: ball states in which he may always take it
            r.s32(v0, 0x590000);
            r.u64(v1, g.read<uint8_t>(r.u32(s0)));
            r.u64(a0, g.read<uint8_t>(kRestartTaker));
            if (r(v1) != r(a0))
            {
                r.u64(v1, g.read<uint16_t>(r.u32(s1) + ballf::state));
                r.s32(v0, 5);
                if (r(v1) == r(v0))
                {
                    // state 5: nearer to the predicted point than the last toucher, and the ball not too slow
                    r.s32(v0, 255);
                    if (r(a0) == r(v0))
                        r.u64(a0, 1);
                    else
                    {
                        r.s32(v0, 23);
                        r.divide(int32_t(r.u32(a0)), 23);
                        r.u64(a0, c->hi);
                    }
                    recordAddress(a0, v0, a0);
                    r.s32(s2, ball());
                    r.s32(v0, 0x590000);
                    r.u64(v0, g.read<uint8_t>(kPredictSlot));
                    r.s32(s1, r.u32(v1) + r.u32(a0));
                    r.s32(s3, r.u32(v0) << 2);
                    r.s32(v0, r.u32(s3) + r.u32(s2));
                    auto predicted = [&](uint32_t base) {
                        c->f[1] = g.read<float>(base + ballf::predictX);
                        c->f[0] = g.read<float>(base + ballf::predictZ);
                        c->f[1] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                        c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                        SET_GPR_U32(c, a1, bitsOf(c->f[1]));
                        SET_GPR_U32(c, a2, bitsOf(c->f[0]));
                    };
                    predicted(r.u32(v0));
                    r.u64(a0, r(s0));
                    if (!call(0x9B33A0, 0x9BFBE4)) return Result::Resumed;
                    r.s32(v1, r.u32(s3) + r.u32(s2));
                    r.u64(a0, r(s1));
                    predicted(r.u32(v1));
                    r.u64(s1, r(v0));
                    if (!call(0x9B33A0, 0x9BFC0C)) return Result::Resumed;
                    r.u64(at, r(s1) < r(v0));
                    if (r(at) != 0)
                    {
                        r.s32(v0, 0x590000);
                        r.s32(v1, ball());
                        r.u64(v0, g.read<uint8_t>(kPredictSlot));
                        r.s32(v0, r.u32(v0) << 2);
                        r.s32(v0, r.u32(v0) + r.u32(v1));
                        r.s32(v0, g.read<uint32_t>(r.u32(v0) + ballf::reach));
                        r.u64(at, r.s(v0) < 4353);
                        if (r(at) == 0) return done(1);
                    }
                }
                else
                {
                    for (uint32_t st : {11u, 14u, 15u, 8u, 10u})
                    {
                        r.s32(v0, st);
                        if (r(v1) == r(v0)) return done(1);
                    }
                }
            }

            // --- 7. open play: look at who touched the ball before the keeper's own touches
            r.s32(v0, 0x590000);
            r.u64(v0, g.read<uint8_t>(kSideFlag));
            if (r(v0) != 0)
            {
                r.u64(a0, r(s0));
                if (!call(0xA09950, 0x9BFDF4)) return Result::Resumed;
                if (r(v0) != 0) return done(1);
                r.s32(v0, 0x590000);
                r.u64(v1, g.read<uint8_t>(r.u32(s0)));
                r.u64(v0, g.read<uint8_t>(kSideFlag));
                if (r(v0) != r(v1)) return done(0);
            }
            r.s32(v0, ball());
            r.u64(a0, 0);
            r.u64(t0, g.read<uint8_t>(r.u32(s0)));
            r.u64(a1, r(v0));
            for (;;)
            {
                r.u64(v1, g.read<uint8_t>(r.u32(a1) + ballf::toucher));
                if (r(v1) != r(t0)) break;
                r.s32(a0, r.u32(a0) + 1);
                r.u64(v1, r.s(a0) < 9);
                r.s32(a1, r.u32(a1) + 1);
                if (!r(v1)) break;
                PES6_BACK(0x9BFC80, 0x9BFC6C);
            }
            r.s32(a3, r.u32(v0) + ballf::toucher);
            r.s32(a0, r.u32(a3) + r.u32(a0));
            r.s32(v1, 255);
            r.u64(a0, g.read<uint8_t>(r.u32(a0)));
            rosterIndex(a0);
            recordAddress(a1, a0, a0);
            r.u64(a2, g.read<uint8_t>(r.u32(s0) + 0x13));
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.u64(v1, g.read<uint8_t>(r.u32(v1) + 0x13));
            if (r(a2) != r(v1)) return done(1); // the first foreign touch was an opponent's
            r.u64(a0, g.read<uint8_t>(r.u32(a3)));
            if (r(a0) == r(t0))
            {
                // the newest touch is his own (ten in a row cannot be here): use the second entry
                r.u64(a0, g.read<uint8_t>(r.u32(v0) + ballf::prevToucher));
                r.s32(v1, 255);
                if (r(a0) != r(v1))
                {
                    r.s32(v1, 23);
                    r.divide(int32_t(r.u32(a0)), 23);
                    r.u64(a1, c->hi);
                    recordAddress(a1, a0, a0);
                    r.s32(s0, r.u32(v1) + r.u32(a0));
                }
            }
            else
            {
                r.s32(v1, 255);
                rosterIndex(a0);
                recordAddress(a1, a0, a0);
                r.s32(s0, r.u32(v1) + r.u32(a0));
            }
            r.u64(v1, g.read<uint8_t>(r.u32(s0) + 0x13));
            if (r(a2) != r(v1)) return done(1);
            r.u64(a0, g.read<uint8_t>(r.u32(v0) + ballf::prevToucher));
            r.s32(v1, 255);
            if (r(a0) == r(v1)) return done(0);
            r.u64(v1, g.read<uint8_t>(r.u32(v0) + ballf::prevKind));
            for (uint32_t kind : {15u, 8u, 11u})
            {
                r.s32(v0, kind);
                if (r(v1) == r(v0)) return done(1);
            }
            return done(0);
        }

        // ---------------------------------------------------------------------------------------------------------
        // 0xA9B270 Pes6Player_AdjustSpeedForOpponent(player, speed) -> speed
        // Scales a requested running speed by the nearest opponent: a close opponent running at us slows the player
        // down, the attribute difference (stat byte 108 of the two players' records, mapped by 0x288670) shifts the
        // limit up or down, user-controlled sides get an extra bias, and in the tackle motions (39-42, 558) the
        // opponent's counter at +0x61 is wound down and a contact check may start a challenge (0xC01A40).
        // ---------------------------------------------------------------------------------------------------------
        Result adjustSpeedForOpponent(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 96, 80, 5, 0};
            if (!frame.enter()) return Result::Declined;
            auto done = [&] { return frame.restoreAndReturn(0xA9B96C); };
            auto call = [&](uint32_t target, uint32_t site) {
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(target, site);
            };
            auto back = [&](uint32_t site, uint32_t head) {
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.backEdge(head);
            };
            auto u8 = [&](uint32_t addr) { return uint64_t(g.read<uint8_t>(addr)); };
            auto u16 = [&](uint32_t addr) { return uint64_t(g.read<uint16_t>(addr)); };
            // the divide-unsigned and the multiply of the original (results in HI/LO)
            auto divu = [&](uint32_t dividend, uint32_t divisor) {
                if (divisor != 0)
                {
                    c->lo = uint64_t(int64_t(int32_t(dividend / divisor)));
                    c->hi = uint64_t(int64_t(int32_t(dividend % divisor)));
                }
                else
                {
                    c->lo = ~0ull;
                    c->hi = uint64_t(int64_t(int32_t(dividend)));
                }
            };
            // 9B30B0(a, b) & 0xFFFF: the angular distance, left in v0
            auto angle = [&](uint32_t site) {
                if (!call(0x9B30B0, site)) return false;
                r.u64(v0, r(v0) & 0xFFFF);
                return true;
            };
            // the stat byte of a player record (slot +0x11, team +0x12 of the 840-byte records at 0x592980), then
            // call 0x288670(stat & 0x7F, scale)
            auto statValue = [&](uint32_t record, uint32_t offset, uint32_t scale, uint32_t site) {
                r.u64(a2, g.read<uint8_t>(record + 0x12));
                r.s32(a0, 0x590000);
                r.u64(v1, g.read<uint8_t>(record + 0x11));
                r.s32(a0, r.u32(a0) + 10624);
                r.s32(a1, scale);
                r.s32(v0, r.u32(a2) << 4);
                r.s32(a2, r.u32(v0) - r.u32(a2));
                r.s32(v0, r.u32(v1) << 4);
                r.s32(v1, r.u32(v0) - r.u32(v1));
                r.s32(v0, r.u32(a2) << 3);
                r.s32(a2, r.u32(v0) - r.u32(a2));
                r.s32(v0, r.u32(v1) << 3);
                r.s32(v0, r.u32(v0) - r.u32(v1));
                r.s32(v1, r.u32(a2) << 8);
                r.s32(v0, r.u32(v0) << 3);
                r.s32(v1, r.u32(a0) + r.u32(v1));
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v0, g.read<uint8_t>(r.u32(v0) + offset));
                r.u64(a0, r(v0) & 0x7F);
                return call(0x288670, site);
            };

            r.s32(v0, 255);
            r.u64(s2, r(a0));
            r.u64(s1, r(a1));
            const uint32_t player = r.u32(s2);
            r.u64(v1, u8(player + 0x13));
            r.u64(a0, r(v1) ^ 1);
            r.s32(v1, r.u32(a0) << 2);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.s32(v1, r.u32(v1) << 1);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.s32(v1, r.u32(v1) + player);
            r.u64(v1, u8(r.u32(v1) + 0x1B4)); // nearest opponent in the opposing team's list
            r.u64(s4, r(s1));
            if (r(v1) == r(v0))
                r.u64(a0, 1);
            else
            {
                r.s32(v0, 23);
                r.divide(int32_t(r.u32(v1)), 23);
                r.u64(a0, c->hi);
            }
            r.s32(v1, r.u32(a0) << 3);
            r.s32(v0, 0x590000);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.s32(v0, r.u32(v0) - 6736);
            r.s32(v1, r.u32(v1) << 6);
            r.s32(s0, r.u32(v0) + r.u32(v1)); // the opponent's record
            const uint32_t opp = r.u32(s0);
            // heading of the opponent against ours: a head-on opponent that is near and fast caps the speed
            r.s32(v0, u8(opp) << 1);
            r.s32(v0, r.u32(v0) + player);
            r.u64(a1, u16(r.u32(v0) + 0x128));
            r.u64(a0, u16(player + 0x28));
            if (!angle(0xA9B300)) return Result::Resumed;
            r.u64(at, r.s(v0) < 17);
            if (r(at) != 0)
            {
                r.u64(v0, u8(opp));
                r.s32(at, 0x9C40);
                r.s32(v0, r.u32(v0) << 2);
                r.s32(v0, r.u32(v0) + player);
                r.s32(v0, g.read<uint32_t>(r.u32(v0) + 0x158));
                r.u64(at, r(v0) < r(at));
                if (r(at) != 0)
                {
                    r.s32(v0, g.read<uint32_t>(opp + 0x1C));
                    r.u64(at, r.s(v0) < 5889);
                    if (r(at) == 0)
                    {
                        r.u64(a1, u16(opp + 0x28));
                        r.u64(a0, u16(player + 0x28));
                        if (!angle(0xA9B34C)) return Result::Resumed;
                        r.u64(at, r.s(v0) < 33);
                        if (r(at) != 0)
                        {
                            r.s32(v0, g.read<uint32_t>(opp + 0x1C));
                            r.u64(a0, r(s1));
                            r.s32(a1, r.u32(v0) - 1024);
                            if (!call(0xA13E50, 0xA9B36C)) return Result::Resumed;
                            r.u64(s1, r(v0));
                        }
                    }
                }
            }

            // a distant opponent leaves the speed alone
            r.u64(v0, u8(opp));
            r.s32(v0, r.u32(v0) << 2);
            r.s32(v0, r.u32(v0) + player);
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 0x158));
            r.u64(at, r(v0) < 30977);
            if (r(at) == 0)
            {
                r.u64(v0, r(s1));
                return done();
            }
            r.u64(a2, u8(player + 0x12));

            // --- the attribute difference of player and opponent: s3 > 0 favours the player
            if (!statValue(player, 108, 50, 0xA9B3E0)) return Result::Resumed;
            r.u64(s3, r(v0));
            r.u64(a2, u8(opp + 0x12));
            if (!statValue(opp, 108, 50, 0xA9B434)) return Result::Resumed;
            r.s32(s3, r.u32(s3) - r.u32(v0));

            // --- the user-controlled side: another stat (114) shifts the difference, a pressure stage raises it
            r.u64(v1, u8(player));
            r.s32(v0, 0x590000);
            r.u64(v0, u8(0x591E4C));
            const bool userControlled = r(v1) == r(v0);
            if (userControlled)
            {
                r.u64(a2, u8(player + 0x12));
                if (!statValue(player, 114, 40, 0xA9B780)) return Result::Resumed;
                r.s32(a0, 99);
                r.s32(v1, 0x66660000);
                r.s32(a0, r.u32(a0) - r.u32(v0));
                r.u64(v0, r(v1) | 0x6667);
                r.product(0, int64_t(int32_t(r.u32(v0))) * int32_t(r.u32(a0)));
                r.s32(v1, r.u32(a0) >> 31);
                r.u64(v0, c->hi);
                r.s32(v0, uint32_t(int32_t(r.u32(v0)) >> 1));
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.s32(s3, r.u32(s3) - r.u32(v0));
                if (back(0xA9B7B0, 0xA9B454)) return Result::Resumed;
            }
            bool skipOpponentSide = false;
            r.s32(v0, 0x590000);
            r.u64(v1, u8(player));
            r.u64(a0, u8(0x591E4C));
            // the float limit at 5926D8 against a byte (as an unsigned int converted to float)
            auto byteBelowLimit = [&](uint32_t byteAddr) {
                r.s32(v0, 0x590000);
                r.s32(v1, 0x590000);
                r.u64(v0, u8(byteAddr));
                c->f[1] = g.read<float>(0x5926D8);
                c->f[0] = float(int32_t(r.u32(v0)));
                const bool pass = c->f[1] <= c->f[0];
                r.setFlag(pass);
                return pass;
            };
            if (r(v1) == r(a0))
            {
                if (byteBelowLimit(0x5926FC))
                {
                    r.u64(a0, r(s3));
                    r.s32(a1, 10);
                    if (!call(0xA1FE80, 0xA9B804)) return Result::Resumed;
                    r.u64(s3, r(v0));
                    if (back(0xA9B80C, 0xA9B4EC)) return Result::Resumed;
                    skipOpponentSide = true;
                }
                else if (back(0xA9B7F8, 0xA9B468))
                    return Result::Resumed;
            }
            if (!skipOpponentSide)
            {
                // the opponent is the user's player: a close ball (heading < 48) lowers the difference by 10
                r.u64(v0, u8(opp));
                if (r(v0) == r(a0) && byteBelowLimit(0x5926F4))
                {
                    r.s32(v0, g.read<uint32_t>(r.u32(gp) - 32252));
                    r.u64(a1, u16(r.u32(v0) + 0x58));
                    r.u64(a0, u16(player + 0x10C));
                    if (!angle(0xA9B4C4)) return Result::Resumed;
                    r.u64(v0, r.s(v0) < 48);
                    if (r(v0) == 0)
                    {
                        r.u64(a0, r(s3));
                        r.s32(a1, uint32_t(-10));
                        if (!call(0xA13E50, 0xA9B4E0)) return Result::Resumed;
                        r.u64(s3, r(v0));
                    }
                }
            }

            // --- 4EC: motion 558 (a run-up) with the animation past frame 16: heading of the opponent decides
            r.s32(a0, g.read<uint32_t>(player + 4));
            r.s32(v0, 558);
            r.u64(v1, u16(r.u32(a0) + 0x30));
            if (r(v1) == r(v0))
            {
                c->f[1] = g.read<float>(r.u32(a0) + 0x38);
                r.s32(v0, 0x41800000);
                c->f[0] = floatOf(r.u32(v0));
                const bool early = c->f[1] < c->f[0];
                r.setFlag(early);
                if (!early)
                {
                    r.u64(v0, u8(opp));
                    r.s32(v0, r.u32(v0) << 1);
                    r.s32(v0, r.u32(v0) + player);
                    r.u64(a1, u16(r.u32(v0) + 0x128));
                    r.u64(a0, u16(player + 0x28));
                    if (!angle(0xA9B52C)) return Result::Resumed;
                    r.u64(v0, r.s(v0) < 104);
                    if (r(v0) != 0)
                        r.u64(s3, 0);
                    else
                    {
                        if (int32_t(r.u32(s3)) <= 0)
                        {
                            // s1 * 98 / 100 (multiplication by 0x51EB851F)
                            r.s32(v1, r.u32(s1) << 3);
                            r.s32(v0, 0x51EB0000);
                            r.s32(a0, r.u32(v1) - r.u32(s1));
                            r.u64(v0, r(v0) | 0x851F);
                            r.s32(v1, r.u32(a0) << 3);
                            r.s32(v1, r.u32(v1) - r.u32(a0));
                            r.s32(v1, r.u32(v1) << 1);
                            r.product(0, int64_t(int32_t(r.u32(v0))) * int32_t(r.u32(v1)));
                            r.s32(v1, r.u32(v1) >> 31);
                            r.u64(v0, c->hi);
                            r.s32(v0, uint32_t(int32_t(r.u32(v0)) >> 5));
                            r.s32(s1, r.u32(v0) + r.u32(v1));
                        }
                        r.u64(v0, r(s1));
                        return done();
                    }
                }
            }

            // --- 590: the opponent is in a challenge motion (39-42, 558): limit the speed against him
            auto inChallengeMotion = [&](uint32_t who) {
                r.s32(v1, g.read<uint32_t>(who + 4));
                r.s32(v0, 41);
                r.u64(v1, u16(r.u32(v1) + 0x30));
                for (uint32_t m : {41u, 40u, 39u, 42u, 558u})
                {
                    r.s32(v0, m);
                    if (r(v1) == r(v0)) return true;
                }
                return false;
            };
            if (inChallengeMotion(opp))
            {
                if (int32_t(r.u32(s3)) >= 0)
                {
                    r.s32(v1, g.read<uint32_t>(opp + 0x1C));
                    r.s32(v0, r.u32(s3) << 4);
                    r.u64(a0, r(s1));
                    r.s32(v1, r.u32(v1) + 512);
                    r.s32(a1, r.u32(v1) + r.u32(v0));
                    if (!call(0xA13E50, 0xA9B608)) return Result::Resumed;
                }
                else
                {
                    r.s32(v0, g.read<uint32_t>(opp + 0x1C));
                    r.u64(a0, r(s1));
                    r.s32(a1, r.u32(v0) + 128);
                    if (!call(0xA13E50, 0xA9B5EC)) return Result::Resumed;
                }
                r.s32(a1, r.u32(s4) - 2048);
                r.u64(a0, r(v0));
                if (!call(0xA1FE80, 0xA9B614)) return Result::Resumed;
                r.u64(a0, r(v0));
                r.s32(a1, 4864);
                if (!call(0xA1FE80, 0xA9B620)) return Result::Resumed;
                r.u64(a1, r(s4));
                r.u64(a0, r(v0));
                if (!call(0xA13E50, 0xA9B62C)) return Result::Resumed;
                r.u64(s1, r(v0));
            }
            r.u64(v1, u8(player + 0x16));
            r.s32(v0, 16);
            if (r(v1) == r(v0))
            {
                // action 16 (a tackle in progress): a recovery check may lower the difference by 20
                r.u64(a0, r(s0));
                if (!call(0xA07FC0, 0xA9B814)) return Result::Resumed;
                if (r(v0) != 0)
                {
                    r.u64(a0, r(s3));
                    r.s32(a1, uint32_t(-20));
                    if (!call(0xA13E50, 0xA9B828)) return Result::Resumed;
                    r.u64(s3, r(v0));
                    if (back(0xA9B830, 0xA9B648)) return Result::Resumed;
                }
                else if (back(0xA9B81C, 0xA9B648))
                    return Result::Resumed;
            }

            // --- 648: the difference moves the speed and winds down the opponent's counter at +0x61
            auto frameModulo = [&] {
                r.s32(v1, 0x590000);
                r.s32(v0, 0x590000);
                r.s32(v1, g.read<uint32_t>(r.u32(v1) + 7620));
                r.u64(v0, u8(r.u32(v0) + 9956));
                divu(r.u32(v1), r.u32(v0));
                r.u64(v0, c->hi);
            };
            if (int32_t(r.u32(s3)) <= 0)
            {
                r.s32(a0, 0u - r.u32(s3));
                r.s32(a1, 50);
                if (!call(0xA13E50, 0xA9B838)) return Result::Resumed;
                r.s32(v0, r.u32(v0) << 4);
                r.u64(at, r.s(v0) < r.s(s1));
                if (r(at) == 0)
                    r.u64(s1, 0);
                else
                    r.s32(s1, r.u32(s1) - r.u32(v0));
                frameModulo();
                if (r(v0) != 0)
                {
                    if (back(0xA9B86C, 0xA9B6E0)) return Result::Resumed;
                }
                else
                {
                    r.u64(v0, u8(opp + 0x61));
                    if (r(v0) == 0)
                    {
                        g.write<uint8_t>(opp + 0x61, 0);
                        if (back(0xA9B878, 0xA9B6E0)) return Result::Resumed;
                    }
                    else
                    {
                        r.u64(v0, u8(opp + 0x61));
                        r.s32(v0, r.u32(v0) - 1);
                        g.write<uint8_t>(opp + 0x61, uint8_t(r(v0)));
                        if (back(0xA9B888, 0xA9B6E0)) return Result::Resumed;
                    }
                }
            }
            else
            {
                r.u64(a0, r(s3));
                r.s32(a1, 50);
                if (!call(0xA13E50, 0xA9B654)) return Result::Resumed;
                r.s32(a0, r.u32(v0) << 2);
                r.u64(at, r.s(a0) < 80);
                if (r(at) != 0)
                {
                    r.s32(v0, g.read<uint32_t>(player + 0x1C));
                    r.u64(at, r.s(a0) < r.s(v0));
                    if (r(at) != 0) r.s32(s1, r.u32(s1) - r.u32(a0));
                }
                frameModulo();
                if (r(v0) == 0)
                {
                    // every n-th frame the counter drops by a tenth of the speed cut
                    r.s32(v0, 0x66660000);
                    r.u64(v0, r(v0) | 0x6667);
                    r.product(0, int64_t(int32_t(r.u32(v0))) * int32_t(r.u32(a0)));
                    r.s32(a0, r.u32(a0) >> 31);
                    r.u64(v1, c->hi);
                    r.u64(v0, u8(opp + 0x61));
                    r.s32(v1, uint32_t(int32_t(r.u32(v1)) >> 2));
                    r.s32(v1, r.u32(v1) + r.u32(a0));
                    r.u64(at, r.s(v1) < r.s(v0));
                    if (r(at) == 0)
                        g.write<uint8_t>(opp + 0x61, 0);
                    else
                    {
                        r.u64(v0, r(v1) & 0xFF);
                        r.u64(v1, u8(opp + 0x61));
                        r.s32(v0, r.u32(v1) - r.u32(v0));
                        g.write<uint8_t>(opp + 0x61, uint8_t(r(v0)));
                    }
                }
            }

            // --- 6E0: not in action 12; while the opponent is in a challenge motion, test for contact
            r.u64(v1, u8(player + 0x16));
            r.s32(v0, 12);
            if (r(v1) == r(v0))
            {
                r.u64(v0, r(s1));
                return done();
            }
            if (!inChallengeMotion(player))
            {
                r.u64(v0, r(s1));
                return done();
            }
            // 890
            r.u64(a0, r(s0));
            if (!call(0xA1B4A0, 0xA9B890)) return Result::Resumed;
            if (r(v0) != 0)
            {
                if (back(0xA9B898, 0xA9B734)) return Result::Resumed;
                r.u64(v0, r(s1));
                return done();
            }
            r.u64(a1, u16(opp + 0x28));
            r.u64(a0, u16(player + 0x28));
            if (!angle(0xA9B8A4)) return Result::Resumed;
            r.u64(at, r.s(v0) < 33);
            // the counter test shared by 8BC and the late exits: a fresh counter ends the check, else a contact starts
            auto counterCheck = [&](bool reload) {
                if (reload) r.u64(v0, u8(opp + 0x61));
                if (r(v0) != 0)
                {
                    if (back(0xA9B8C0, 0xA9B734)) return Result::Resumed;
                    r.u64(v0, r(s1));
                    return done();
                }
                r.u64(a0, r(s2));
                r.u64(a1, r(s0));
                r.u64(a2, 0);
                r.s32(a3, 1);
                if (!call(0xC01A40, 0xA9B8D4)) return Result::Resumed;
                if (back(0xA9B8DC, 0xA9B734)) return Result::Resumed;
                r.u64(v0, r(s1));
                return done();
            };
            if (r(at) == 0) return counterCheck(true);
            r.u64(v0, u8(opp));
            r.s32(v0, r.u32(v0) << 1);
            r.s32(v0, r.u32(v0) + player);
            r.u64(a0, u16(r.u32(v0) + 0x128));
            r.u64(a1, u16(player + 0x10C));
            if (!angle(0xA9B8F0)) return Result::Resumed;
            r.u64(at, r.s(v0) < 33);
            if (r(at) != 0)
            {
                if (back(0xA9B900, 0xA9B734)) return Result::Resumed;
                r.u64(v0, r(s1));
                return done();
            }
            r.u64(a1, u16(opp + 0x26));
            r.u64(a0, u16(player + 0x28));
            if (!angle(0xA9B90C)) return Result::Resumed;
            r.u64(at, r.s(v0) < 33);
            if (r(at) == 0)
            {
                if (back(0xA9B91C, 0xA9B8BC)) return Result::Resumed;
                return counterCheck(true);
            }
            r.u64(v0, u8(player));
            r.s32(v0, r.u32(v0) << 1);
            r.s32(v0, r.u32(v0) + opp);
            r.u64(a1, u16(r.u32(v0) + 0x128));
            r.u64(a0, u16(opp + 0x26));
            if (!angle(0xA9B934)) return Result::Resumed;
            r.u64(at, r.s(v0) < 96);
            if (r(at) == 0)
            {
                if (back(0xA9B944, 0xA9B734)) return Result::Resumed;
                r.u64(v0, r(s1));
                return done();
            }
            r.u64(v0, u8(opp + 0x61));
            if (back(0xA9B94C, 0xA9B8C0)) return Result::Resumed;
            return counterCheck(false); // the head 8C0 tests the counter already in v0
        }

        // ---------------------------------------------------------------------------------------------------------
        // 0xBC03A0 Pes6Anim_MapBankMotion(motion) -> common movement class
        // The current animation bank (0x208210(0x1A5F20(4)), banks 107..130) selects how the motion id (base 1482) is
        // classified: through a small per-bank table (classes 2-95), a short comparison chain, or one of twelve bank
        // specific mappers. 0xFFFF = unknown combination.
        // ---------------------------------------------------------------------------------------------------------
        struct BankTable
        {
            uint32_t table;        // address of the jump table the original indexes (motion - 1482)
            uint32_t count;
            const uint16_t *classes;
        };
        constexpr uint16_t kClassesBank123[] = {93, 92, 89, 94, 95, 88, 90, 91};
        constexpr uint16_t kClassesBank122[] = {66, 62, 68, 67, 71, 72, 65, 64, 63, 70};
        constexpr uint16_t kClassesBank121[] = {66, 62, 68, 67, 75, 76, 65, 64, 63, 70};
        constexpr uint16_t kClassesBank120[] = {66, 62, 68, 67, 17, 69, 65, 64, 63, 70};
        constexpr uint16_t kClassesBank119[] = {66, 62, 68, 67, 74, 73, 65, 64, 63, 70};
        constexpr uint16_t kClassesBank118[] = {66, 62, 68, 67, 16, 36, 37, 65, 64, 63, 70};
        constexpr uint16_t kClassesBank117[] = {50, 55, 51, 52, 53, 54, 61, 60, 59, 58, 56, 57};
        constexpr uint16_t kClassesBank116[] = {16, 17, 32, 28, 29, 31, 33};
        constexpr uint16_t kClassesBank115[] = {16, 17, 32, 28, 30, 31, 33};
        constexpr uint16_t kClassesBank1[] = {77, 17, 6, 36, 35, 2, 3};
        struct MapperCall
        {
            uint32_t target, site;
        };
        constexpr MapperCall kBankMappers[] = {
            {0xBC0A60, 0xBC0960}, {0xBC0B30, 0xBC0950}, {0xBC0BF0, 0xBC0940}, {0xBC0CB0, 0xBC0930},
            {0xBC0D70, 0xBC0920}, {0xBC0E30, 0xBC0910}, {0xBC0EF0, 0xBC0900}, {0xBC0FC0, 0xBC08F0},
            {0xBC1080, 0xBC08E0}, {0xBC1150, 0xBC08D0}, {0xBC12E0, 0xBC08B0}, {0xBC1210, 0xBC08C0},
        };

        Result mapBankMotion(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter()) return Result::Declined;
            auto done = [&] { return frame.restoreAndReturn(0xBC0A58); };
            r.u64(s0, r(a0));
            r.s32(a0, 4);
            PES6_CALL(0x1A5F20, 0xBC03B0);
            r.u64(a0, r(v0));
            PES6_CALL(0x208210, 0xBC03B8);
            r.s32(v0, r.u32(v0) - 107);
            r.u64(at, r(v0) < 24);
            if (r(at) == 0)
            {
                r.s32(v0, 0xFFFF);
                return done();
            }
            const uint32_t bank = r.u32(v0); // 0..23, the order of the original's jump table at 0xCB1D90
            r.s32(v1, 0xCB0000);
            r.s32(v1, r.u32(v1) + 7568);

            // classify motion - 1482 through the table of a bank
            auto byTable = [&](const BankTable &t) {
                r.u64(v0, r(s0) & 0xFFFF);
                r.s32(v0, r.u32(v0) - 1482);
                r.u64(at, r(v0) < t.count);
                if (r(at) == 0)
                {
                    r.s32(v0, 0xFFFF);
                    return;
                }
                const uint32_t index = r.u32(v0);
                r.s32(v1, t.table); // lui 0xCB + addiu
                r.s32(v0, t.classes[index]);
            };
            // a chain of "motion == id" tests (branch likely: the value is loaded when the test succeeds)
            auto byChain = [&](std::initializer_list<std::pair<uint32_t, uint32_t>> chain) {
                r.u64(v1, r(s0) & 0xFFFF);
                for (const auto &entry : chain)
                {
                    r.s32(v0, entry.first);
                    if (r(v1) == r(v0))
                    {
                        r.s32(v0, entry.second);
                        return;
                    }
                }
                r.s32(v0, 0xFFFF);
            };

            switch (bank)
            {
            case 0: // restart banks: 1482..1486 -> 77, 4, 1, 2, 3
                byChain({{1486, 3}, {1485, 2}, {1484, 1}, {1483, 4}, {1482, 77}});
                break;
            case 1:
                byTable({0xCB1BF0, 7, kClassesBank1});
                break;
            case 2:
                byChain({{1482, 5}});
                break;
            case 3: case 4: case 5: case 6: case 7: case 8: case 9: case 10: case 11: case 12: case 13: case 14:
            {
                // twelve bank specific mappers, handed the motion through the table
                const MapperCall &m = kBankMappers[bank - 3];
                r.u64(a0, r(s0));
                PES6_CALL(m.target, m.site);
                break;
            }
            case 15: byTable({0xCB1C10, 7, kClassesBank115}); break;
            case 16: byTable({0xCB1C30, 7, kClassesBank116}); break;
            case 17: byTable({0xCB1C50, 12, kClassesBank117}); break;
            case 18: byTable({0xCB1C80, 11, kClassesBank118}); break;
            case 19: byTable({0xCB1CB0, 10, kClassesBank119}); break;
            case 20: byTable({0xCB1CE0, 10, kClassesBank120}); break;
            case 21: byTable({0xCB1D10, 10, kClassesBank121}); break;
            case 22: byTable({0xCB1D40, 10, kClassesBank122}); break;
            default: byTable({0xCB1D70, 8, kClassesBank123}); break; // 23
            }
            return done();
        }

        // ---------------------------------------------------------------------------------------------------------
        // 0xC17EB0 Pes6Match_UpdateSquadEventTracker()
        // Keeps the squad-slot tables at 0xCCAE40 (2 teams x 32 slots, player id per slot, 255 = empty) in step with the
        // 22 active player records (0x58E7F0, 0x240 each): the formation bytes and their change counters, then, when
        // any active player no longer matches the slot table, the table is rebuilt and the changes (0xC174C0 per team)
        // are reported to the listeners (0xC17800, 0xC176D0, 0xC13AB0).
        // ---------------------------------------------------------------------------------------------------------
        Result updateSquadEventTracker(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 160, 80, 5, 0};
            if (!frame.enter()) return Result::Declined;
            auto done = [&] { return frame.restoreAndReturn(0xC181F4); };
            auto u8 = [&](uint32_t addr) { return uint64_t(g.read<uint8_t>(addr)); };
            constexpr uint32_t kSquad = 0xCCAE40;
            constexpr uint32_t kEventsOffset = 96;   // two 28-byte event lists on the stack (+24: count)
            r.s32(s1, 0xCD0000);
            r.s32(s1, r.u32(s1) - 20928);
            PES6_CALL(0xBF6280, 0xC17ED0);
            r.s32(v1, 15);
            if (r(v0) == r(v1)) return done();

            // --- conditions: match phase flags 5926FD/5926FE, 0xC01090(41), and 5922E8
            r.s32(v1, 0x590000);
            r.s32(a0, 1);
            r.u64(v1, u8(0x5926FD));
            if (r(v1) == r(a0))
            {
                r.s32(v1, 0x590000);
                r.u64(v1, u8(0x5926FE));
                if (r(v1) == r(a0)) return done();
                r.s32(a0, 41);
                PES6_CALL(0xC01090, 0xC18144);
                if (r(v0) != 0) return done();
                PES6_BACK(0xC1814C, 0xC17F10);
            }
            r.s32(v1, 0x590000);
            r.u64(v1, u8(0x5922E8));
            if (r(v1) != 0) return done();

            // --- the two team formation bytes: remember a change and count it
            r.s32(v1, 0x590000);
            r.s32(a2, 0xCD0000);
            r.u64(a1, u8(0x58E802));
            r.s32(a2, r.u32(a2) - 20928);
            r.s32(t1, 0x590000);
            r.s32(a3, 1);
            r.s32(a0, 12);
            r.u64(t2, 0);
            r.s32(t1, r.u32(t1) + 6800);
            r.u64(t0, r(a2));
            r.s32(v1, 0x590000);
            r.s32(a1, r.u32(a1) + r.u32(s1));
            r.u64(v1, u8(0x5900C2));
            g.write<uint8_t>(r.u32(a1) + 228, uint8_t(r(a3)));
            r.s32(v1, r.u32(v1) + r.u32(s1));
            g.write<uint8_t>(r.u32(v1) + 228, uint8_t(r(a0)));
            for (;;)
            {
                r.s32(v1, r.u32(a2) + r.u32(t2));
                r.u64(a1, u8(r.u32(t1) + 6));
                r.s32(a0, r.u32(v1) + 86);
                r.u64(v1, u8(r.u32(v1) + 86));
                if (r(v1) != r(a1))
                {
                    // the formation of team t2 changed: store it and bump the counter of the new value
                    g.write<uint8_t>(r.u32(a0), uint8_t(r(a1)));
                    r.u64(v1, u8(r.u32(a0)));
                    r.s32(a0, r.u32(t0) + r.u32(v1));
                    r.u64(v1, u8(r.u32(a0) + 88));
                    r.s32(v1, r.u32(v1) + 1);
                    g.write<uint8_t>(r.u32(a0) + 88, uint8_t(r(v1)));
                    PES6_BACK(0xC18170, 0xC17F78);
                }
                r.s32(t2, r.u32(t2) + 1);
                r.u64(v1, r.s(t2) < 2);
                r.s32(t1, r.u32(t1) + 139);
                r.s32(t0, r.u32(t0) + 18);
                if (!r(v1)) break;
                PES6_BACK(0xC17F84, 0xC17F60);
            }

            // --- does every active player still match its slot table entry?
            r.s32(t0, 0x590000);
            r.s32(a2, 0xCD0000);
            r.s32(t0, r.u32(t0) - 6160);
            r.u64(a3, 0);
            r.u64(a1, 255);
            r.s32(a2, r.u32(a2) - 20928);
            for (;;)
            {
                r.u64(v1, u8(r.u32(t0) + 18)); // team
                r.u64(at, r.s(v1) < 2);
                r.u64(a0, u8(r.u32(t0) + 17)); // slot
                if (r(at) == 0)
                    r.u64(v1, r(a1));
                else
                {
                    r.u64(a0, r(a0) & 0xFF);
                    r.u64(at, r.s(a0) < 32);
                    if (r(at) == 0)
                        r.u64(v1, r(a1));
                    else
                    {
                        r.s32(v1, r.u32(v1) << 5);
                        r.s32(v1, r.u32(a2) + r.u32(v1));
                        r.s32(v1, r.u32(v1) + r.u32(a0));
                        r.u64(v1, u8(r.u32(v1) + 128)); // the id the table holds for that slot
                    }
                }
                r.u64(a0, u8(r.u32(t0)));
                r.u64(v1, r(v1) & 0xFF);
                if (r(a0) != r(v1))
                {
                    r.u64(v1, 0); // a mismatch: go on to rebuild
                    PES6_BACK(0xC18178, 0xC18004);
                    break;
                }
                r.s32(a3, r.u32(a3) + 1);
                r.u64(v1, r.s(a3) < 22);
                r.s32(t0, r.u32(t0) + 576);
                if (!r(v1))
                {
                    r.s32(v1, 1); // all 22 match: nothing to report
                    return done();
                }
                PES6_BACK(0xC17FF8, 0xC17FA4);
            }

            // --- rebuild: state 5 of the match flow only resets the lists, else collect the events of both teams
            r.s32(v1, 0x590000);
            r.s32(a0, 5);
            r.u64(v1, u8(0x591C09));
            if (r(v1) == r(a0))
            {
                g.write<uint32_t>(r.u32(spr) + kEventsOffset + 52, 0);
                g.write<uint32_t>(r.u32(spr) + kEventsOffset + 24, 0);
                PES6_CALL(0xC178E0, 0xC18184);
                PES6_BACK(0xC1818C, 0xC18114);
            }
            else
            {
                r.u64(s4, 0);
                r.s32(s3, r.u32(spr) + kEventsOffset);
                for (;;)
                {
                    // count the occupied slots of team s4
                    r.u64(v0, r(s4) & 0xFF);
                    r.u64(a2, 0);
                    r.s32(s0, r.u32(v0) << 5);
                    r.u64(a1, 0);
                    r.s32(v0, 0xCD0000);
                    r.s32(v1, 255);
                    r.s32(v0, r.u32(v0) - 20928);
                    r.s32(a0, r.u32(v0) + r.u32(s0));
                    for (;;)
                    {
                        r.s32(v0, r.u32(a0) + r.u32(a1));
                        r.u64(v0, u8(r.u32(v0)));
                        if (r(v0) != r(v1))
                        {
                            r.s32(v0, r.u32(a2) + 1);
                            r.u64(a2, r(v0) & 0xFF);
                        }
                        r.s32(a1, r.u32(a1) + 1);
                        r.u64(v0, r.s(a1) < 32);
                        if (!r(v0)) break;
                        PES6_BACK(0xC18068, 0xC18048);
                    }
                    r.u64(s2, r(a2) & 0xFF);
                    r.u64(a1, r(s4) & 0xFF);
                    r.u64(a0, r(s3));
                    PES6_CALL(0xC174C0, 0xC18078); // collect the squad changes of team s4 into the list at s3
                    r.s32(a0, g.read<uint32_t>(r.u32(s3) + 24));
                    r.u64(at, r.s(a0) > 0);
                    r.u64(t0, 0);
                    if (r(at) != 0)
                    {
                        // write the new occupancy numbers (capped at 17) into the table slots named by the events
                        r.s32(v1, 0xCD0000);
                        r.u64(at, r.s(a0) > 0);
                        r.s32(v1, r.u32(v1) - 20928);
                        r.s32(a2, r.u32(v1) + r.u32(s0));
                        r.u64(a3, r(s4) & 0xFF);
                        r.s32(a1, 17);
                        for (;;)
                        {
                            r.u64(v1, r(s2) & 0xFF);
                            r.u64(at, r.s(v1) < 17);
                            if (r(at) == 0) r.moveVec(v1, a1);
                            r.u64(a0, r(v1) & 0xFF);
                            r.u64(at, r.s(a3) < 2);
                            r.s32(v1, r.u32(s3) + r.u32(t0));
                            r.u64(v1, u8(r.u32(v1)));
                            r.u64(v1, r(v1) & 0x1F);
                            if (r(at) != 0)
                            {
                                r.u64(v1, r(v1) & 0xFF);
                                r.u64(at, r.s(v1) < 32);
                                if (r(at) != 0)
                                {
                                    r.s32(v1, r.u32(a2) + r.u32(v1));
                                    g.write<uint8_t>(r.u32(v1), uint8_t(r(a0)));
                                }
                            }
                            r.s32(v1, r.u32(s2) + 1);
                            r.s32(t0, r.u32(t0) + 1);
                            r.u64(s2, r(v1) & 0xFF);
                            r.s32(v1, g.read<uint32_t>(r.u32(s3) + 24));
                            r.u64(v1, r.s(t0) < r.s(v1));
                            if (!r(v1)) break;
                            PES6_BACK(0xC180FC, 0xC180AC);
                        }
                    }
                    r.s32(s4, r.u32(s4) + 1);
                    r.u64(v1, r.s(s4) < 2);
                    r.s32(s3, r.u32(s3) + 28);
                    if (!r(v1)) break;
                    PES6_BACK(0xC1810C, 0xC18028);
                }
            }

            // --- report: 0xC17800 and 0xC176D0, then each team's event list (count at +24) to the listeners
            PES6_CALL(0xC17800, 0xC18114);
            PES6_CALL(0xC176D0, 0xC1811C);
            r.s32(v1, g.read<uint32_t>(r.u32(spr) + kEventsOffset + 24));
            if (r(v1) != 0)
            {
                r.s32(a0, 0xCD0000);
                r.u64(a1, 0);
                r.s32(a0, r.u32(a0) - 20696);
                r.s32(a2, r.u32(spr) + kEventsOffset);
                PES6_CALL(0xC13AB0, 0xC181A0);
                r.s32(v1, uint32_t(int32_t(int16_t(g.read<uint16_t>(r.u32(s1) + 124)))));
                r.s32(v1, r.u32(v1) + 1);
                g.write<uint16_t>(r.u32(s1) + 124, uint16_t(r(v1)));
                PES6_BACK(0xC181B0, 0xC18130);
            }
            r.s32(v1, g.read<uint32_t>(r.u32(spr) + kEventsOffset + 52));
            if (r(v1) != 0)
            {
                r.s32(a0, 0xCD0000);
                r.s32(a1, 1);
                r.s32(a0, r.u32(a0) - 20696);
                r.s32(a2, r.u32(spr) + kEventsOffset + 28);
                PES6_CALL(0xC13AB0, 0xC181C4);
                r.s32(v1, uint32_t(int32_t(int16_t(g.read<uint16_t>(r.u32(s1) + 126)))));
                r.s32(v1, r.u32(v1) + 1);
                g.write<uint16_t>(r.u32(s1) + 126, uint16_t(r(v1)));
                PES6_BACK(0xC181D4, 0xC1813C);
            }
            return done();
        }

        // ---------------------------------------------------------------------------------------------------------
        // 0x9ACFE0 Pes6Match_UpdateGoalNetBallState(net)
        // Refreshes the goal-net tracker (state block 0xCBA918): the replay and pad flags, the ball's current and
        // previous positions and its velocity in pitch units (0x2871C0 mirrors the negative goal side), and whether
        // the ball is inside the goal mouth box. Returns 1 when an event of the net (+3 / +0) is pending.
        // ---------------------------------------------------------------------------------------------------------
        Result updateGoalNetBallState(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 128, 64, 3, 2};
            if (!frame.enter()) return Result::Declined;
            auto done = [&](uint32_t value) {
                r.u64(v0, value);
                return frame.restoreAndReturn(0x9AD3F4);
            };
            auto i8 = [&](uint32_t addr) { return uint32_t(int32_t(int8_t(g.read<uint8_t>(addr)))); };
            auto u8 = [&](uint32_t addr) { return uint64_t(g.read<uint8_t>(addr)); };
            constexpr uint32_t kGoalNetState = 0xCBA918;
            constexpr uint32_t kFlag = 0xCBA9ED; // a byte raised when the net state is restarted
            r.u64(s2, r(a0));
            const uint32_t net = r.u32(s2);
            const uint32_t sp = r.u32(spr);

            PES6_CALL(0x270570, 0x9ACFFC);
            r.u64(v1, r(v0) & 0xFF);
            r.u64(v0, u8(net + 5));
            r.u64(s1, r(v0) ^ r(v1));
            g.write<uint8_t>(net + 4, 0);
            r.u64(s1, r(s1) != 0 ? 1 : 0);
            PES6_CALL(0x270570, 0x9AD014);
            g.write<uint8_t>(net + 5, uint8_t(r(v0)));
            PES6_CALL(0x9A3520, 0x9AD01C);
            g.write<uint8_t>(net + 2, uint8_t(r(v0)));
            PES6_CALL(0x1520F0, 0x9AD024);
            r.u64(s0, r(v0));
            PES6_CALL(0x1520C0, 0x9AD02C);
            if (r(s0) == 0)
            {
                r.s32(v1, g.read<uint32_t>(r.u32(gp) - 31068));
                if (r(v1) != 0)
                {
                    r.s32(v1, g.read<uint32_t>(r.u32(gp) - 31064));
                    if (r(v1) == 0)
                    {
                        r.s32(a0, 1);
                        r.s32(v1, 0xCC0000);
                        g.write<uint8_t>(kFlag, uint8_t(r(a0)));
                    }
                }
            }
            g.write<uint32_t>(r.u32(gp) - 31064, uint32_t(r(v0)));
            r.u64(v0, u8(net + 2));
            g.write<uint32_t>(r.u32(gp) - 31068, uint32_t(r(s0)));

            // the tail shared by the early ends: the event bytes at +3 / +0 decide the result
            auto eventResult = [&]() {
                r.u64(v0, u8(net + 3));
                if (r(v0) != 0) return done(1);
                r.s32(v0, i8(net + 0));
                if (r(v0) != 0) return done(1);
                g.write<uint8_t>(net + 1, 0);
                return done(0);
            };

            if (r(v0) != 0)
            {
                // pad flag at +2 set: restart the tracker
                r.s32(v1, 1);
                r.s32(v0, 0xCC0000);
                g.write<uint8_t>(kFlag, uint8_t(r(v1)));
                g.write<uint8_t>(net + 4, uint8_t(r(v1)));
                g.write<uint32_t>(net + 216, 0);
                return eventResult();
            }

            r.u64(v0, u8(net + 5));
            if (r(v0) != 0)
            {
                // replay playback: the net strength comes from the replay (0x9B6310), clamped to 0..1
                if (r(s1) != 0)
                {
                    r.s32(v0, i8(net + 0));
                    g.write<uint8_t>(net + 6, uint8_t(r(v0)));
                    PES6_BACK(0x9AD32C, 0x9AD084);
                }
                PES6_CALL(0x9B0870, 0x9AD084);
                PES6_CALL(0x9B6310, 0x9AD08C);
                g.write<float>(net + 216, c->f[0]);
                c->f[1] = std::fabs(c->f[0]);
                r.s32(v0, 0x3F800000);
                c->f[0] = floatOf(r.u32(v0));
                const bool inRange = c->f[1] <= c->f[0];
                r.setFlag(inRange);
                if (!inRange)
                {
                    g.write<float>(net + 216, c->f[0]);
                    r.s32(v0, 1);
                    g.write<uint8_t>(net + 4, uint8_t(r(v0)));
                    PES6_BACK(0x9AD33C, 0x9AD0B4);
                }
                c->f[1] = g.read<float>(net + 216);
                c->f[0] = floatOf(0);
                const bool nonPositive = c->f[1] <= c->f[0];
                r.setFlag(nonPositive);
                if (nonPositive)
                {
                    r.s32(v0, 1);
                    g.write<uint8_t>(net + 4, uint8_t(r(v0)));
                    PES6_BACK(0x9AD348, 0x9AD0CC);
                }
                return eventResult();
            }

            // live play: shift the ball positions and take the velocity
            if (r(s1) != 0)
            {
                r.s32(v0, i8(net + 6));
                g.write<uint8_t>(net + 0, uint8_t(r(v0)));
                PES6_BACK(0x9AD35C, 0x9AD0F8);
            }
            c->f[2] = g.read<float>(net + 12);
            r.s32(a0, sp + 112);
            c->f[1] = g.read<float>(net + 16);
            c->f[0] = g.read<float>(net + 20);
            g.write<float>(net + 36, c->f[2]);
            g.write<float>(net + 40, c->f[1]);
            g.write<float>(net + 44, c->f[0]);
            PES6_CALL(0x2871C0, 0x9AD110); // ball position -> sp+112
            c->f[2] = g.read<float>(sp + 120);
            r.s32(a0, sp + 96);
            c->f[1] = g.read<float>(sp + 116);
            r.s32(s0, net + 20);
            c->f[0] = g.read<float>(sp + 112);
            g.write<float>(net + 12, c->f[0]);
            g.write<float>(net + 16, c->f[1]);
            g.write<float>(net + 20, c->f[2]);
            PES6_CALL(0x2871C0, 0x9AD134); // the position again, in the net's frame -> sp+96
            c->f[1] = g.read<float>(sp + 96);
            c->f[0] = floatOf(0);
            const bool negativeSide = c->f[1] < c->f[0];
            r.setFlag(negativeSide);
            if (negativeSide)
            {
                // mirror the position of the negative goal
                c->f[0] = g.read<float>(net + 12);
                r.s32(v0, 0xBF800000);
                c->f[1] = floatOf(r.u32(v0));
                c->f[0] = ps2::mul(c->f[0], c->f[1]);
                g.write<float>(net + 12, c->f[0]);
                c->f[0] = g.read<float>(r.u32(s0));
                c->f[0] = ps2::mul(c->f[0], c->f[1]);
                g.write<float>(r.u32(s0), c->f[0]);
                PES6_BACK(0x9AD384, 0x9AD154);
            }

            // velocity in pitch units: the ball's components over the time scale at 0x591BEC
            const uint32_t timeScale = 0x591BEC;
            r.s32(v1, g.read<uint32_t>(r.u32(gp) - 32252));
            r.s32(v0, 0x590000);
            r.u64(a0, uint64_t(g.read<uint16_t>(r.u32(v1) + 88)));
            r.s32(a1, g.read<uint32_t>(r.u32(v1) + 80));
            c->f[20] = g.read<float>(timeScale);
            PES6_CALL(0xBBB9C0, 0x9AD164);
            c->f[0] = floatOf(r.u32(v0));
            c->f[0] = float(std::bit_cast<int32_t>(c->f[0]));
            r.s32(v0, g.read<uint32_t>(r.u32(gp) - 32252));
            c->f[21] = g.fdiv(c->f[0], c->f[20]);
            r.u64(a0, uint64_t(g.read<uint16_t>(r.u32(v0) + 88)));
            r.s32(a1, g.read<uint32_t>(r.u32(v0) + 80));
            c->f[0] = g.read<float>(r.u32(v0) + 48);
            c->f[20] = g.fdiv(c->f[0], c->f[20]);
            PES6_CALL(0xBBB990, 0x9AD19C);
            c->f[1] = floatOf(r.u32(v0));
            r.s32(s1, net + 48);
            r.s32(a0, sp + 80);
            r.s32(s0, r.u32(s1) + 8);
            r.s32(v0, 0x590000);
            c->f[0] = g.read<float>(timeScale);
            c->f[1] = float(std::bit_cast<int32_t>(c->f[1]));
            c->f[0] = g.fdiv(c->f[1], c->f[0]);
            g.write<float>(net + 48, c->f[0]);
            g.write<float>(net + 52, c->f[20]);
            g.write<float>(net + 56, c->f[21]);
            PES6_CALL(0x2871C0, 0x9AD1CC);
            c->f[1] = g.read<float>(sp + 80);
            c->f[0] = floatOf(0);
            const bool negativeVelocity = c->f[1] < c->f[0];
            r.setFlag(negativeVelocity);
            if (negativeVelocity)
            {
                c->f[0] = g.read<float>(r.u32(s1));
                r.s32(v0, 0xBF800000);
                c->f[1] = floatOf(r.u32(v0));
                c->f[0] = ps2::mul(c->f[0], c->f[1]);
                g.write<float>(r.u32(s1), c->f[0]);
                c->f[0] = g.read<float>(r.u32(s0));
                c->f[0] = ps2::mul(c->f[0], c->f[1]);
                g.write<float>(r.u32(s0), c->f[0]);
                PES6_BACK(0x9AD3AC, 0x9AD1EC);
            }
            g.write<uint32_t>(net + 60, 0);
            r.s32(v1, 0xCC0000);
            g.write<uint32_t>(net + 64, 0);
            r.s32(v1, r.u32(v1) - 22248);
            g.write<uint32_t>(net + 68, 0);
            r.s32(v0, i8(r.u32(v1)));
            bool keepCounter = false;
            if (r(v0) != 0)
            {
                r.s32(v0, g.read<uint32_t>(r.u32(v1) + 24));
                keepCounter = int32_t(r.u32(v0)) > 0;
            }
            if (!keepCounter) g.write<uint32_t>(r.u32(v1) + 24, 0);
            r.s32(v0, 0x3F800000);
            r.u64(a0, r(s2));
            g.write<uint32_t>(net + 216, r.u32(v0));
            r.s32(a1, net + 12);
            PES6_CALL(0x9B03C0, 0x9AD228);

            // is the ball inside the goal mouth box? (x <= 14430, y >= -960, |z| <= 1902; only on the first side)
            r.s32(v0, i8(net + 0));
            r.s32(v1, 1);
            if (r(v0) == r(v1))
            {
                // each failing test leaves through a backward branch whose delay slot clears v1
                c->f[1] = g.read<float>(net + 12);
                r.s32(v0, 0x46617800);
                c->f[0] = floatOf(r.u32(v0));
                r.setFlag(c->f[1] <= c->f[0]);
                if (!(c->f[1] <= c->f[0]))
                {
                    r.u64(v1, 0);
                    PES6_BACK(0x9AD3B4, 0x9AD2BC);
                }
                else
                {
                    c->f[1] = g.read<float>(net + 16);
                    r.s32(v0, 0xC4700000);
                    c->f[0] = floatOf(r.u32(v0));
                    r.setFlag(c->f[1] < c->f[0]);
                    if (c->f[1] < c->f[0])
                    {
                        r.u64(v1, 0);
                        PES6_BACK(0x9AD3BC, 0x9AD2BC);
                    }
                    else
                    {
                        c->f[1] = g.read<float>(net + 20);
                        r.s32(v0, 0x44EDC000);
                        c->f[0] = floatOf(r.u32(v0));
                        r.setFlag(c->f[1] <= c->f[0]);
                        if (!(c->f[1] <= c->f[0]))
                        {
                            r.u64(v1, 0);
                            PES6_BACK(0x9AD3C4, 0x9AD2BC);
                        }
                        else
                        {
                            r.s32(v0, 0xC4EDC000);
                            c->f[0] = floatOf(r.u32(v0));
                            r.setFlag(c->f[1] < c->f[0]);
                            if (c->f[1] < c->f[0]) r.u64(v1, 0);
                        }
                    }
                }
            }
            if (r(v1) == 0)
            {
                r.s32(v0, 1);
                g.write<uint8_t>(net + 4, uint8_t(r(v0)));
                PES6_BACK(0x9AD3D0, 0x9AD2C4);
            }
            return eventResult();
        }
    }

    void addM2Rewrites()
    {
        auto m2 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "m2", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        // excluded 14/12: the whole match diverges with it (REWRITE.md §47)
        // m2("Pes6Player_UpdateTurnToHeading", 0xA11DD0, updateTurnToHeading, 1u << v0);
        // excluded 14/12: the whole match diverges with it (REWRITE.md §47)
        // m2("Pes6Player_CanKeeperHandleBall", 0x9BF770, canKeeperHandleBall, 1u << v0);
        m2("Pes6Player_AdjustSpeedForOpponent", 0xA9B270, adjustSpeedForOpponent, 1u << v0);
        m2("Pes6Anim_MapBankMotion", 0xBC03A0, mapBankMotion, 1u << v0);
        m2("Pes6Match_UpdateSquadEventTracker", 0xC17EB0, updateSquadEventTracker);
        m2("Pes6Match_UpdateGoalNetBallState", 0x9ACFE0, updateGoalNetBallState, 1u << v0);
    }
}
