// Phase 4, the first block of the game logic: the ball's physics (docs/GAME_BALL.md, docs/REWRITE.md §22).
//   0x286A60  Pes6Ball_Update: once per match tick. Keeps last tick's position/direction/state, counts the ticks,
//             works out whether the owner stands ready (0x591F14), the last toucher, runs the integration step
//             (0x285100) and then the ball's other per-tick jobs (goal angle 0x9B34C0, countdowns, overlay callbacks)
//   0x285100  Pes6Ball_IntegratePhysics: the state machine of docs/GAME_BALL.md §3
// Written in the style of the HUD and scene groups (Regs, every call through the function table, every backward
// branch a real checkpoint): each line leaves a register as the original does (REWRITE.md §1, §11).
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace pes6::rewrite
{
    namespace
    {
        using namespace ps2;
        using game::Pes6Ball;

        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void ze32(int r, uint32_t v) { SET_GPR_ZE32(c, r, v); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            // div rs, rt (signed, as the recompiled code: a zero divisor gives the MIPS result)
            void div(int rs, int rt)
            {
                const int32_t divisor = int32_t(u32(rt)), dividend = int32_t(u32(rs));
                if (divisor != 0)
                {
                    if (divisor == -1 && dividend == INT32_MIN)
                        c->lo = uint64_t(int64_t(INT32_MIN)), c->hi = 0;
                    else
                        c->lo = uint64_t(int64_t(dividend / divisor)), c->hi = uint64_t(int64_t(dividend % divisor));
                }
                else
                    c->lo = dividend < 0 ? 1ull : ~0ull, c->hi = uint64_t(int64_t(dividend));
            }
            void fbits(int f, uint32_t b) { std::memcpy(&c->f[f], &b, 4); } // lwc1 / mtc1
            uint32_t fbits(int f) const
            {
                uint32_t b;
                std::memcpy(&b, &c->f[f], 4);
                return b;
            }
        };
        enum : int
        {
            at = 1, v0 = 2, v1 = 3, a0 = 4, a1 = 5, a2 = 6, a3 = 7, t0 = 8, t1 = 9, t2 = 10, t3 = 11,
            s0 = 16, s1 = 17, s2 = 18, s3 = 19, s4 = 20, s5 = 21, s6 = 22, s7 = 23, gp = 28, spr = 29, s8 = 30, ra = 31
        };
#define PES6_CALL(target, site)                                                                                        \
    do                                                                                                                 \
    {                                                                                                                  \
        c->branch_pc = (site);                                                                                         \
        c->in_delay_slot = false;                                                                                      \
        if (!g.call((target), (site)))                                                                                 \
            return Result::Resumed;                                                                                    \
    } while (0)
#define PES6_BACK(branchPc, head)                                                                                      \
    do                                                                                                                 \
    {                                                                                                                  \
        c->branch_pc = (branchPc);                                                                                     \
        c->in_delay_slot = false;                                                                                      \
        if (g.backEdge(head))                                                                                          \
            return Result::Resumed;                                                                                    \
    } while (0)

        constexpr uint32_t kGp = 0x003EF370u; // (0x100198)
        inline uint32_t ballPtr(const Guest &g) { return g.read<uint32_t>(game::kBallPtr); }

        // the match player record of a player id: Pes6MatchPlayers + (id == 0xFF ? 1 : id % 23) * 0x240, with the
        // original's registers (v1 = id & 0xFF on entry; a0 = index, v0/v1 as left by the address computation)
        void playerIndex(Regs &R)
        {
            R.u64(v1, R(v1) & 0xFFu);
            R.s32(v0, 255);
            if (R(v1) == R(v0))
                R.s32(a0, 1);
            else
            {
                R.s32(v0, 23);
                R.div(v1, v0);
                R.u64(a0, R.c->hi);
            }
        }

        // =============================================================================================================
        // 0x286A60 Pes6Ball_Update (pes6decomp src/game/match/ball/unit_0027A880/Pes6Ball_Update.c).
        Result ballUpdate(Guest &g)
        {
            const uint32_t sp = g.sp() - 48u;
            if (!Guest::isPlainRam(sp, 48u) || !Guest::isPlainRam(ballPtr(g), sizeof(Pes6Ball)))
                return Result::Declined;
            R5900Context *c = g.ctx();
            Regs R{c};
            R.s32(spr, sp);
            R.s32(a2, 0x00590000u);
            g.write64(sp + 32, R(ra));
            R.s32(a1, 0x00590000u);
            R.s32(v1, 0x00590000u);
            R.s32(a0, 0x00590000u);
            R.u64(v0, 0);
            // last tick's position, direction and state
            for (uint32_t k = 0; k < 3; ++k)
            {
                R.s32(a3, ballPtr(g));
                R.fbits(0, g.read<uint32_t>(R.u32(a3) + 16u + 4u * k));
                g.write<uint32_t>(R.u32(a3) + 32u + 4u * k, R.fbits(0));
            }
            R.s32(t0, ballPtr(g));
            R.ze32(a3, g.read<uint16_t>(R.u32(t0) + 0x58u));
            g.write<uint16_t>(R.u32(t0) + 0x5Au, uint16_t(R.u32(a3)));
            R.s32(t0, ballPtr(g));
            R.ze32(a3, g.read<uint8_t>(R.u32(t0) + 0x62u));
            g.write<uint8_t>(R.u32(t0) + 0x63u, uint8_t(R.u32(a3)));
            // the tick counters: ticks since the last touch, the ball's action ticks
            R.s32(a3, g.read<uint32_t>(game::kMatchTouchFrames));
            R.s32(a2, ballPtr(g));
            R.s32(a3, R.u32(a3) + 1u);
            g.write<uint32_t>(game::kMatchTouchFrames, R.u32(a3));
            R.s32(a1, g.read<uint32_t>(R.u32(a2) + 0x88u));
            R.s32(a1, R.u32(a1) + 1u);
            g.write<uint32_t>(R.u32(a2) + 0x88u, R.u32(a1));
            // the owner stands ready: his record +0x10 == 0 and +0x16 >= 0x80
            R.ze32(v1, g.read<uint8_t>(game::kMatchOwner));
            g.write<uint8_t>(game::kMatchOwnerReady, 0);
            if (R(v1) != 0u)
            {
                playerIndex(R);
                R.s32(v1, R.u32(a0) << 3);
                R.s32(v0, 0x00590000u);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v0, game::kMatchPlayers);
                R.s32(v1, R.u32(v1) << 6);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.ze32(v1, g.read<uint8_t>(R.u32(v0) + 16u));
                if (R(v1) == 0u)
                {
                    R.ze32(v1, g.read<uint8_t>(R.u32(v0) + 22u));
                    R.u64(v1, R.u32(v1) < 128u ? 1u : 0u);
                    if (R(v1) == 0u)
                    {
                        R.s32(a0, 1);
                        R.s32(v1, 0x00590000u);
                        g.write<uint8_t>(game::kMatchOwnerReady, 1);
                    }
                }
            }
            // +0x6E: counts down while the action is 1 or 2, else held at 1
            R.s32(v1, ballPtr(g));
            R.ze32(a0, g.read<uint16_t>(R.u32(v1) + 0x6Eu));
            R.u64(at, int64_t(R(a0)) < 2 ? 1u : 0u);
            R.s32(a1, R.u32(v1) + 0x6Eu);
            bool held = R(at) != 0u;
            if (!held)
            {
                R.ze32(v1, g.read<uint16_t>(R.u32(v1) + 0x84u));
                R.s32(v1, R.u32(v1) - 1u);
                R.u64(at, R(v1) < 2u ? 1u : 0u);
                held = R(at) == 0u;
                if (!held)
                {
                    R.s32(v1, R.u32(a0) - 1u);
                    g.write<uint16_t>(R.u32(a1), uint16_t(R.u32(v1)));
                }
            }
            if (held)
            {
                R.s32(v1, 1);
                g.write<uint16_t>(R.u32(a1), 1);
                PES6_BACK(0x00286D38u, 0x00286B6Cu);
            }
            // the last toucher and the side's three touches
            R.s32(v1, 0x00590000u);
            R.ze32(v1, g.read<uint8_t>(game::kTouchSuppress));
            if (R(v1) == 0u)
            {
                R.s32(a0, 0x00590000u);
                R.s32(v1, 0x00590000u);
                R.ze32(a0, g.read<uint8_t>(game::kMatchTouchActors));
                R.ze32(v1, g.read<uint8_t>(game::kTouchReference));
                if (R(a0) == R(v1))
                {
                    R.s32(v1, 0x00590000u);
                    R.u64(t1, 0);
                    g.write<uint8_t>(game::kMatchLastTouch, uint8_t(R.u32(a0)));
                }
                else
                {
                    R.s32(a0, 0x00590000u);
                    R.s32(v1, 0x00590000u);
                    R.ze32(a0, g.read<uint8_t>(game::kMatchTouchActors + 1u));
                    R.s32(t1, 1);
                    g.write<uint8_t>(game::kMatchLastTouch, uint8_t(R.u32(a0)));
                    PES6_BACK(0x00286D50u, 0x00286BA0u);
                }
                R.s32(a2, 0x00590000u);
                R.s32(a1, 0x00590000u);
                R.s32(a2, game::kMatchTouchActors);
                R.s32(v1, R.u32(t1) + 1u);
                R.s32(a0, R.u32(a2) + R.u32(t1));
                R.s32(a3, R.u32(a2) + R.u32(v1));
                R.ze32(t0, g.read<uint8_t>(R.u32(a0)));
                R.s32(v1, R.u32(t1) + 2u);
                R.s32(a2, R.u32(a2) + R.u32(v1));
                R.s32(v1, 0x00590000u);
                g.write<uint8_t>(game::kMatchLastSide + 0u, uint8_t(R.u32(t0)));
                R.s32(a0, 0x00590000u);
                R.ze32(a1, g.read<uint8_t>(R.u32(a3)));
                g.write<uint8_t>(game::kMatchLastSide + 1u, uint8_t(R.u32(a1)));
                R.ze32(a0, g.read<uint8_t>(R.u32(a2)));
                g.write<uint8_t>(game::kMatchLastSide + 2u, uint8_t(R.u32(a0)));
            }
            // the integration step: Pes6Ball_IntegratePhysics(0, &state, &speed, &vy, &x, &y, &z, &dir, dt, &spin,
            // &curl, &curlDir, owner record or 0)
            R.s32(t3, ballPtr(g));
            R.u64(a0, 0);
            const uint32_t b = R.u32(t3);
            R.s32(v1, b + 0x74u);
            R.s32(a1, b + 0x6Au);
            g.write64(sp + 0, R(v1));
            R.s32(a2, b + 0x50u);
            g.write64(sp + 8, R(a1));
            R.s32(v1, b + 0x6Cu);
            g.write64(sp + 16, R(v1));
            R.s32(a1, b + 0x62u);
            g.write64(sp + 24, R(v0));
            R.s32(a3, b + 0x30u);
            R.s32(v0, g.read<uint32_t>(game::kTickScalePtr));
            R.s32(t0, b + 0x10u);
            R.s32(t1, b + 0x14u);
            R.s32(t2, b + 0x18u);
            R.fbits(12, g.read<uint32_t>(R.u32(v0)));
            R.s32(t3, b + 0x58u); // (the call's delay slot)
            PES6_CALL(0x00285100u, 0x00286C24u);
            // the goal angle: 0x9B34C0(ball, +0x47C, +0xB7C, 13465 * goalDirection of the last toucher (or owner), 0)
            auto goalAngle = [&](uint32_t site) -> bool {
                playerIndex(R);
                R.s32(v0, R.u32(a0) << 3);
                R.s32(v1, 0x00590000u);
                R.s32(v0, R.u32(v0) + R.u32(a0));
                R.s32(v1, game::kMatchPlayers);
                R.s32(a1, R.u32(v0) << 6);
                R.s32(a0, ballPtr(g));
                R.s32(v1, R.u32(v1) + R.u32(a1));
                R.s32(v0, 0x46520000u);
                R.s32(v1, uint32_t(int32_t(g.read<int16_t>(R.u32(v1) + 20u))));
                R.u64(v0, R(v0) | 0x6400u);
                R.fbits(0, R.u32(v0));
                R.fbits(15, 0);
                R.fbits(12, g.read<uint32_t>(R.u32(a0) + 0x47Cu));
                R.fbits(13, g.read<uint32_t>(R.u32(a0) + 0xB7Cu));
                R.fbits(1, R.u32(v1));
                c->f[1] = fromInt(int32_t(R.fbits(1)));
                c->f[14] = mul(c->f[0], c->f[1]); // (the call's delay slot)
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(0x009B34C0u, site);
            };
            R.s32(v0, 0x00590000u);
            R.ze32(v1, g.read<uint8_t>(game::kMatchLastTouch));
            bool fromOwner = R(v1) == 0u;
            if (!fromOwner)
            {
                R.s32(v0, 255);
                fromOwner = R(v1) == R(v0);
            }
            if (!fromOwner)
            {
                if (!goalAngle(0x00286CA0u))
                    return Result::Resumed;
                R.s32(v1, ballPtr(g));
                g.write<uint16_t>(R.u32(v1) + 0x5Cu, uint16_t(R.u32(v0)));
            }
            else
            {
                R.s32(v0, 0x00590000u);
                R.ze32(v0, g.read<uint8_t>(game::kMatchOwner));
                const bool owner = R(v0) != 0u;
                if (owner)
                {
                    R.u64(v1, R(v0)); // (andi below)
                    if (!goalAngle(0x00286DC8u))
                        return Result::Resumed;
                    R.s32(v1, ballPtr(g));
                    g.write<uint16_t>(R.u32(v1) + 0x5Cu, uint16_t(R.u32(v0)));
                }
                PES6_BACK(owner ? 0x00286DD4u : 0x00286D60u, 0x00286CB0u);
            }
            // two countdowns: +0x67 (0x282F80 when it is 0), +0x65
            R.s32(v0, ballPtr(g));
            R.s32(v1, R.u32(v0) + 0x67u);
            R.ze32(v0, g.read<uint8_t>(R.u32(v0) + 0x67u));
            if (R(v0) == 0u)
            {
                PES6_CALL(0x00282F80u, 0x00286DDCu);
                R.s32(v0, ballPtr(g));
                PES6_BACK(0x00286DE4u, 0x00286CD4u);
            }
            else
            {
                R.ze32(v0, g.read<uint8_t>(R.u32(v1)));
                R.s32(v0, R.u32(v0) - 1u);
                g.write<uint8_t>(R.u32(v1), uint8_t(R.u32(v0)));
                R.s32(v0, ballPtr(g));
            }
            R.s32(v1, R.u32(v0) + 0x65u);
            R.ze32(v0, g.read<uint8_t>(R.u32(v0) + 0x65u));
            if (R(v0) != 0u)
            {
                R.s32(v0, R.u32(v0) - 1u);
                g.write<uint8_t>(R.u32(v1), uint8_t(R.u32(v0)));
                PES6_BACK(0x00286DECu, 0x00286CE4u);
            }
            // the overlay's per-tick callbacks
            PES6_CALL(0x00C6ACA0u, 0x00286CE4u);
            PES6_CALL(0x009B21E0u, 0x00286CECu);
            R.s32(a0, 1);
            PES6_CALL(0x009E1C90u, 0x00286CF4u); // Pes6MatchFlow_GetState(1)
            R.u64(v1, R(v0) & 0xFFu);
            R.s32(v0, 1);
            if (R(v1) != R(v0))
                PES6_CALL(0x0093F720u, 0x00286D0Cu);
            R.s32(a0, 224);
            PES6_CALL(0x002AE670u, 0x00286D14u);
            R.u64(a0, R(v0));
            PES6_CALL(0x00284EA0u, 0x00286D1Cu);
            PES6_CALL(0x00996190u, 0x00286D24u);
            R.u64(ra, g.read<uint64_t>(sp + 32));
            R.s32(spr, sp + 48u);
            c->branch_pc = 0x00286DF4u; // (its jr ra)
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // =============================================================================================================
        // 0x285100 Pes6Ball_IntegratePhysics (docs/GAME_BALL.md §3; pes6decomp nonmatching/main/Pes6Ball_IntegratePhysics.c).
        // Arguments (from the disassembly): a0 skip (!= 0: a prediction, no model spin, no global side effects),
        // a1 &state, a2 &speed (s4), a3 &vy (s3), t0 &x (s6), t1 &y (s2), t2 &z (s7), t3 &dir (s1), f12 dt (f23),
        // on the caller's stack +0 &spin (s0), +8 &curl (s8), +16 &curlDir, +24 the owner's record (or 0).
        // Its frame (528 bytes): s0-s8 at +32..+160 (quadwords), ra +176, f20-f27 +0..+28, a1 +216, a0 +220,
        // locals: +512 loc[3] (12 bytes cleared byte by byte), the model spin's matrix/vector/quaternion
        // (+224/+304/+288 for state 2, +416/+496/+480 for state 4).
        // The MIPS-level helpers below keep every register as the original leaves it (REWRITE.md §1).
        struct Mips
        {
            Guest &g;
            R5900Context *c;
            uint64_t r(int i) const { return GPR_U64(c, i); }
            uint32_t u(int i) const { return GPR_U32(c, i); }
            int32_t s(int i) const { return int32_t(GPR_U32(c, i)); }
            void s32(int i, uint32_t v) { SET_GPR_S32(c, i, int32_t(v)); }
            void ze32(int i, uint32_t v) { SET_GPR_ZE32(c, i, v); }
            void u64(int i, uint64_t v) { SET_GPR_U64(c, i, v); }
            // ALU (the recompiler's macro for each)
            void lui(int rt, uint32_t hi) { s32(rt, hi << 16); }
            void ori(int rt, int rs, uint32_t imm) { u64(rt, r(rs) | imm); }
            void andi(int rt, int rs, uint32_t imm) { u64(rt, r(rs) & imm); }
            void xori(int rt, int rs, uint32_t imm) { u64(rt, r(rs) ^ imm); }
            void addiu(int rt, int rs, int32_t imm) { s32(rt, u(rs) + uint32_t(imm)); }
            void addu(int rd, int rs, int rt) { s32(rd, u(rs) + u(rt)); }
            void subu(int rd, int rs, int rt) { s32(rd, u(rs) - u(rt)); }
            void move(int rd, int rs) { u64(rd, r(rs)); }
            void sll(int rd, int rt, int sa) { s32(rd, u(rt) << sa); }
            void srl(int rd, int rt, int sa) { s32(rd, u(rt) >> sa); }
            void sra(int rd, int rt, int sa) { s32(rd, uint32_t(s(rt) >> sa)); }
            void slti(int rt, int rs, int32_t imm) { u64(rt, int64_t(r(rs)) < int64_t(imm) ? 1u : 0u); }
            void slt(int rd, int rs, int rt) { u64(rd, int64_t(r(rs)) < int64_t(r(rt)) ? 1u : 0u); }
            void mult(int rd, int rs, int rt)
            {
                const int64_t p = int64_t(s(rs)) * int64_t(s(rt));
                c->lo = uint64_t(int64_t(int32_t(p)));
                c->hi = uint64_t(int64_t(int32_t(p >> 32)));
                if (rd)
                    s32(rd, uint32_t(p));
            }
            void div(int rs, int rt)
            {
                const int32_t divisor = s(rt), dividend = s(rs);
                if (divisor != 0)
                {
                    if (divisor == -1 && dividend == INT32_MIN)
                        c->lo = uint64_t(int64_t(INT32_MIN)), c->hi = 0;
                    else
                        c->lo = uint64_t(int64_t(dividend / divisor)), c->hi = uint64_t(int64_t(dividend % divisor));
                }
                else
                    c->lo = dividend < 0 ? 1ull : ~0ull, c->hi = uint64_t(int64_t(dividend));
            }
            void maddu(int rd, int rs, int rt)
            {
                const uint64_t r = Ps2HiLoToU64(c->hi, c->lo) + uint64_t(u(rs)) * uint64_t(u(rt));
                c->lo = Ps2SignExt32ToU64(uint32_t(r));
                c->hi = Ps2SignExt32ToU64(uint32_t(r >> 32));
                s32(rd, uint32_t(r));
            }
            void mfhi(int rd) { u64(rd, c->hi); }
            void mflo(int rd) { u64(rd, c->lo); }
            // memory
            uint32_t ea(int base, int32_t off) const { return u(base) + uint32_t(off); }
            void lw(int rt, int base, int32_t off) { s32(rt, g.read<uint32_t>(ea(base, off))); }
            void lhu(int rt, int base, int32_t off) { ze32(rt, g.read<uint16_t>(ea(base, off))); }
            void lbu(int rt, int base, int32_t off) { ze32(rt, g.read<uint8_t>(ea(base, off))); }
            void lb(int rt, int base, int32_t off) { s32(rt, uint32_t(int32_t(g.read<int8_t>(ea(base, off))))); }
            void sw(int rt, int base, int32_t off) { g.write<uint32_t>(ea(base, off), u(rt)); }
            void sh(int rt, int base, int32_t off) { g.write<uint16_t>(ea(base, off), uint16_t(u(rt))); }
            void sb(int rt, int base, int32_t off) { g.write<uint8_t>(ea(base, off), uint8_t(u(rt))); }
            void sd(int rt, int base, int32_t off) { g.write64(ea(base, off), r(rt)); }
            void ld(int rt, int base, int32_t off) { u64(rt, g.read<uint64_t>(ea(base, off))); }
            void sq(int rt, int base, int32_t off) { g.write128(ea(base, off) & ~0xFu, GPR_VEC(c, rt)); }
            void lq(int rt, int base, int32_t off) { SET_GPR_VEC(c, rt, g.read<__m128i>(ea(base, off) & ~0xFu)); }
            // FPU
            uint32_t fb(int f) const
            {
                uint32_t b;
                std::memcpy(&b, &c->f[f], 4);
                return b;
            }
            void setfb(int f, uint32_t b) { std::memcpy(&c->f[f], &b, 4); }
            float &F(int f) { return c->f[f]; }
            void lwc1(int f, int base, int32_t off) { setfb(f, g.read<uint32_t>(ea(base, off))); }
            void swc1(int f, int base, int32_t off) { g.write<uint32_t>(ea(base, off), fb(f)); }
            void mtc1(int rt, int f) { setfb(f, u(rt)); }
            void mfc1(int rt, int f) { s32(rt, fb(f)); }
            void cvt_s_w(int fd, int fs) { F(fd) = float(int32_t(fb(fs))); }
            void cvt_w_s(int fd, int fs) { setfb(fd, uint32_t(ps2_cvt_w_s(F(fs)))); } // (trunc.w.s too)
            void add_s(int fd, int fs, int ft) { F(fd) = ps2_fadd(F(fs), F(ft)); }
            void sub_s(int fd, int fs, int ft) { F(fd) = ps2_fsub(F(fs), F(ft)); }
            void mul_s(int fd, int fs, int ft) { F(fd) = ps2_fmul(F(fs), F(ft)); }
            void div_s(int fd, int fs, int ft) { F(fd) = g.fdiv(F(fs), F(ft)); }
            void neg_s(int fd, int fs) { F(fd) = -F(fs); }
            void abs_s(int fd, int fs) { F(fd) = fabsf(F(fs)); }
            void mov_s(int fd, int fs) { F(fd) = F(fs); }
            void adda_s(int fs, int ft) { c->f_acc = ps2_fadd(F(fs), F(ft)); }
            void mula_s(int fs, int ft) { c->f_acc = ps2_fmul(F(fs), F(ft)); }
            void madd_s(int fd, int fs, int ft) { F(fd) = ps2_fadd(c->f_acc, ps2_fmul(F(fs), F(ft))); }
            void msub_s(int fd, int fs, int ft) { F(fd) = ps2_fsub(c->f_acc, ps2_fmul(F(fs), F(ft))); }
            void cond(bool v) { c->fcr31 = v ? (c->fcr31 | 0x800000u) : (c->fcr31 & ~0x800000u); }
            bool cond() const { return (c->fcr31 & 0x800000u) != 0u; }
            void c_eq_s(int fs, int ft) { cond(F(fs) == F(ft)); }
            void c_lt_s(int fs, int ft) { cond(F(fs) < F(ft)); }
            void c_le_s(int fs, int ft) { cond(F(fs) <= F(ft)); }
            // VU0: vf8 = vec x mat (lqc2 vf8 / vf4-vf7, vmulax, vmadday, vmaddaz, vmaddw, sqc2): the model spin's
            // rotation of a vector, as the original's inline assembly
            void vu0Transform(int vecReg, int matReg)
            {
                const uint32_t vec = u(vecReg) & ~0xFu, mat = u(matReg) & ~0xFu;
                __m128 *vf = c->vu0_vf;
                vf[8] = _mm_castsi128_ps(g.read<__m128i>(vec));
                for (int k = 0; k < 4; ++k)
                    vf[4 + k] = _mm_castsi128_ps(g.read<__m128i>(mat + 16u * uint32_t(k)));
                c->vu0_acc = ps2_vmul(vf[4], bc<0>(vf[8]));
                c->vu0_acc = ps2_vadd(c->vu0_acc, ps2_vmul(vf[5], bc<1>(vf[8])));
                c->vu0_acc = ps2_vadd(c->vu0_acc, ps2_vmul(vf[6], bc<2>(vf[8])));
                vf[8] = ps2_vadd(c->vu0_acc, ps2_vmul(vf[7], bc<3>(vf[8])));
                g.write128(vec, _mm_castps_si128(vf[8]));
            }
        };
#define PES6_MCALL(target, site)                                                                                       \
    do                                                                                                                 \
    {                                                                                                                  \
        c->branch_pc = (site);                                                                                         \
        c->in_delay_slot = false;                                                                                      \
        if (!g.call((target), (site)))                                                                                 \
            return Result::Resumed;                                                                                    \
    } while (0)

        // the integration's callees
        constexpr uint32_t kFloorf = 0x0011D238u;      // floorf (libm)
        constexpr uint32_t kRotX = 0x00103FF8u;        // sceVu0RotMatrixX(out, in, angle)
        constexpr uint32_t kRotY = 0x001040A0u;        // sceVu0RotMatrixY(out, in, angle)
        constexpr uint32_t kQuatAxisAngle = 0x0012BB50u; // quaternion from an axis and an angle
        constexpr uint32_t kQuatMul = 0x0012BFE0u;     // quaternion product (the model's rotation)
        constexpr uint32_t kSpeedX = 0x00BBB990u;      // the x component of (dir, speed) (game.ovl table)
        constexpr uint32_t kSpeedZ = 0x00BBB9C0u;      // the z component
        constexpr uint32_t kRandom = 0x00BBB8C0u;      // random(n)
        constexpr uint32_t kUnitMatrix = 0x00375B30u;  // the identity the rotations start from
        constexpr uint32_t kSpinAxis = 0x003AB9C0u;    // the spin axis vector (4 floats)
        constexpr uint32_t kLastAirTick = 0x00591F30u; // s32: 0x7FFF while not in the air
        constexpr uint32_t kFrameScaleOff = 0x008B142Du; // s8: != 0 = keep dt (no slow motion scale)


        // the epilogue (0x286A10): f20-f27, s0-s8, ra back, sp + 528
        Result epilogue(Guest &g, Mips &m)
        {
            R5900Context *c = g.ctx();
            m.ld(ra, spr, 176);
            m.lwc1(27, spr, 28);
            m.lq(s8, spr, 160);
            m.lwc1(26, spr, 24);
            m.lq(s7, spr, 144);
            m.lwc1(25, spr, 20);
            m.lq(s6, spr, 128);
            m.lwc1(24, spr, 16);
            m.lq(s5, spr, 112);
            m.lwc1(23, spr, 12);
            m.lq(s4, spr, 96);
            m.lwc1(22, spr, 8);
            m.lq(s3, spr, 80);
            m.lwc1(21, spr, 4);
            m.lq(s2, spr, 64);
            m.lwc1(20, spr, 0);
            m.lq(s1, spr, 48);
            m.lq(s0, spr, 32);
            m.addiu(spr, spr, 528);
            c->branch_pc = 0x00286A58u; // (its jr ra)
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // the model spin's wrap of an angle in turns into (-0.5, 0.5]: fr = fr - floorf(fr), minus 1 above 0.5
        // (half = the register holding 0.5); the floorf call through the table
        bool wrapTurns(Guest &g, Mips &m, int fr, int half, uint32_t site)
        {
            R5900Context *c = g.ctx();
            c->branch_pc = site;
            c->in_delay_slot = false;
            m.mov_s(12, fr); // (the call's delay slot)
            if (!g.call(kFloorf, site))
                return false;
            m.sub_s(fr, fr, 0);
            if (half >= 0)
            {
                m.c_le_s(fr, half);
                if (!m.cond())
                {
                    m.lui(v0, 0x3F80);
                    m.mtc1(v0, 0);
                    m.sub_s(fr, fr, 0);
                }
            }
            return true;
        }

        // ---- state 4, placed by a restart (0x28528C): when not a prediction and the ball's +0x80 says so, its model
        // spins once by (dir, -spin); then state 1 if vy != 0 or y < -36, else 2. v1 = skip on entry.
        Result placed(Guest &g, Mips &m)
        {
            R5900Context *c = g.ctx();
            bool spin = m.r(v1) == 0u;
            if (spin)
            {
                m.lw(a0, gp, -32252);
                m.lw(v1, a0, 128);
                spin = m.r(v1) != 0u;
            }
            if (spin)
            {
                m.lw(v1, s0, 0);
                m.lhu(v0, s1, 0);
                m.subu(v1, 0, v1);
                m.mtc1(v1, 0);
                m.cvt_s_w(20, 0); // f20 = -spin
                m.mtc1(v0, 0);    // (dir is a u16: never negative, the bltz is not taken)
                m.cvt_s_w(21, 0); // f21 = dir
                m.lui(v0, 0x003B);
                m.lw(s0, a0, 0); // the ball's model
                m.lwc1(3, v0, -17984);
                m.setfb(25, 0);
                m.mov_s(12, 25);
                m.lui(v0, 0x003B);
                m.lwc1(2, v0, -17980);
                m.swc1(3, spr, 496);
                m.lui(v0, 0x003B);
                m.lwc1(1, v0, -17976);
                m.swc1(2, spr, 500);
                m.lui(v0, 0x003B);
                m.lwc1(0, v0, -17972);
                c->branch_pc = 0x00285320u;
                c->in_delay_slot = false;
                m.swc1(1, spr, 504);
                m.swc1(0, spr, 508); // (the call's delay slot)
                if (!g.call(kFloorf, 0x00285320u))
                    return Result::Resumed;
                // x turn = 0 - floorf(0), wrapped
                m.sub_s(25, 25, 0);
                m.lui(v0, 0x3F00);
                m.mtc1(v0, 24); // 0.5
                m.c_le_s(25, 24);
                if (!m.cond())
                {
                    m.lui(v0, 0x3F80);
                    m.mtc1(v0, 0);
                    m.sub_s(25, 25, 0);
                }
                m.lui(v1, 0x4000);
                m.lui(v0, 0x4049);
                m.mtc1(v1, 23); // 2
                m.ori(v0, v0, 0x0FDB);
                m.lui(a1, 0x0037);
                m.addiu(a0, spr, 416);
                m.mul_s(0, 23, 25);
                m.addiu(a1, a1, 23344);
                m.mtc1(v0, 22); // pi
                m.mul_s(12, 22, 0);
                PES6_MCALL(kRotX, 0x00285378u);
                m.addiu(v1, spr, 496);
                m.addiu(v0, spr, 416);
                m.vu0Transform(v1, v0);
                // y turn = dir * -2pi/65536 / 2pi, wrapped
                m.lui(v0, 0x3E22);
                m.ori(v1, v0, 0xF983);
                m.lui(v0, 0xB8C9);
                m.ori(v0, v0, 0x0FDB);
                m.mtc1(v0, 0);
                m.mtc1(v1, 1);
                m.mul_s(0, 0, 21);
                m.mul_s(21, 1, 0);
                if (!wrapTurns(g, m, 21, 24, 0x002853D4u))
                    return Result::Resumed;
                m.mul_s(0, 23, 21);
                m.lui(a1, 0x0037);
                m.addiu(a0, spr, 416);
                m.addiu(a1, a1, 23344);
                m.mul_s(12, 22, 0);
                PES6_MCALL(kRotY, 0x0028540Cu);
                m.addiu(a1, spr, 496);
                m.addiu(v0, spr, 416);
                m.vu0Transform(a1, v0);
                // the quaternion of (axis, -spin / 10240), times the model's rotation
                m.lui(v0, 0x4620);
                m.mtc1(v0, 0);
                m.addiu(a0, spr, 480);
                m.div_s(12, 20, 0);
                PES6_MCALL(kQuatAxisAngle, 0x0028545Cu);
                m.addiu(a0, s0, 64);
                m.addiu(a1, spr, 480);
                m.move(a2, a0);
                PES6_MCALL(kQuatMul, 0x0028546Cu);
            }
            // in the air (1) if vy != 0 or y < -36, else rolling (2)
            m.lwc1(1, s3, 0);
            m.setfb(0, 0);
            m.c_eq_s(1, 0);
            bool air = !m.cond();
            if (!air)
            {
                m.lwc1(1, s2, 0);
                m.lui(v1, 0xC210);
                m.mtc1(v1, 0);
                m.c_lt_s(1, 0);
                air = m.cond();
            }
            m.lw(v1, spr, 216);
            m.s32(a0, air ? 1u : 2u);
            m.sb(a0, v1, 0);
            return epilogue(g, m);
        }

        // ---- state 2, rolling (0x286430). With s = speed, w = spin:
        //   s -= dt * (s - w) / 32;  w += dt * (s / 20 + 384)          (spin follows the speed)
        //   x += dt * speedX(dir, s) / 256;  z += dt * speedZ(dir, s) / 256
        //   not a prediction: the model spins (dir, curl/spin), vy = 0, y = -28 (minus random(10) hops when s > 0x1800
        //   and w > 0), 0x591F30 = 0x7FFF; a prediction: y = -28, curl = 0
        //   s -= s*dt / rollResist (s > 0x4000) or s*dt / max(rollResist - s/600, 2); s -= 20 when s >= 20
        //   s -= dt * s'^2 / 4551266 (s' = s above 0x5800 compressed: (s - 0x5800)/3 + 0x5800); w = min(w, s)
        //   state 0 under s 0x100
        Result rolling(Guest &g, Mips &m)
        {
            R5900Context *c = g.ctx();
            // speed and spin
            m.lw(a0, s4, 0);
            m.lui(v0, 0x4200);
            m.lw(v1, s0, 0);
            m.mtc1(v0, 1);
            m.setfb(2, 0);
            m.lui(v0, 0x6666);
            m.ori(v0, v0, 0x6667);
            m.mtc1(a0, 0);
            m.subu(v1, a0, v1);
            m.cvt_s_w(0, 0);
            m.mtc1(v1, 3);
            m.adda_s(2, 0);
            m.cvt_s_w(0, 3);
            m.div_s(0, 0, 1);
            m.msub_s(0, 23, 0);
            m.cvt_w_s(0, 0);
            m.mfc1(v1, 0);
            m.sw(v1, s4, 0);
            m.lw(v1, s4, 0);
            m.mult(0, v0, v1); // s / 20 by the reciprocal
            m.srl(v1, v1, 31);
            m.mfhi(v0);
            m.lwc1(0, s0, 0);
            m.sra(v0, v0, 3);
            m.addu(v0, v0, v1);
            m.addiu(v0, v0, 384);
            m.mtc1(v0, 1);
            m.cvt_s_w(0, 0);
            m.adda_s(2, 0);
            m.cvt_s_w(0, 1);
            m.madd_s(0, 0, 23);
            m.cvt_w_s(0, 0);
            m.mfc1(v0, 0);
            m.sw(v0, s0, 0);
            // x, z
            m.lw(a1, s4, 0);
            m.lhu(a0, s1, 0);
            PES6_MCALL(kSpeedX, 0x002864D0u);
            m.mtc1(v0, 1);
            m.cvt_s_w(1, 1);
            m.lui(v0, 0x4380);
            m.mul_s(1, 23, 1);
            m.mtc1(v0, 0);
            m.div_s(1, 1, 0);
            m.lwc1(0, s6, 0);
            m.add_s(0, 0, 1);
            m.swc1(0, s6, 0);
            m.lw(a1, s4, 0);
            m.lhu(a0, s1, 0);
            PES6_MCALL(kSpeedZ, 0x00286508u);
            m.mtc1(v0, 1);
            m.lui(v1, 0x4380);
            m.mtc1(v1, 0);
            m.cvt_s_w(1, 1);
            m.lw(v1, spr, 220);
            m.mul_s(1, 23, 1);
            m.div_s(1, 1, 0);
            m.lwc1(0, s7, 0);
            m.add_s(0, 0, 1);
            m.swc1(0, s7, 0);
            if (m.r(v1) != 0u) // a prediction
            {
                m.lui(v1, 0xC1E0);
                m.sw(v1, s2, 0);
                m.sh(0, s8, 0);
            }
            else
            {
                // loc[1] = dir; loc[0] = the curl's spin angle (15000 at most, 0 without curl), signed by curlDir/spin
                m.lhu(v1, s1, 0);
                m.addiu(v0, spr, 516);
                m.mtc1(v1, 0);
                m.cvt_s_w(0, 0);
                m.lhu(v1, s8, 0);
                m.swc1(0, v0, 0);
                if (m.r(v1) != 0u)
                {
                    m.lui(a0, 0x0003);
                    m.andi(v1, v1, 0xFFFF);
                    m.ori(a0, a0, 0xA980);
                    m.div(a0, v1); // 0x3A980 / curl
                    m.lw(v1, s0, 0);
                    m.mflo(s1);
                    if (m.r(v1) == 0u)
                    {
                        m.lui(v1, 0x466A);
                        m.ori(v1, v1, 0x6000);
                        m.sw(v1, spr, 512); // 15000.0
                    }
                    else
                    {
                        m.sll(v1, s1, 1);
                        m.slti(at, v1, 15001);
                        if (m.r(at) != 0u)
                        {
                            m.mtc1(v1, 0);
                            m.cvt_s_w(0, 0);
                            m.swc1(0, spr, 512);
                        }
                        else
                        {
                            m.lui(v1, 0x466A);
                            m.ori(v1, v1, 0x6000);
                            m.sw(v1, spr, 512);
                        }
                        m.lw(s1, s0, 0);
                    }
                    m.lw(v1, spr, 544);
                    m.lbu(v1, v1, 0);
                    if (m.r(v1) == 0u)
                    {
                        m.lwc1(0, spr, 512);
                        m.neg_s(0, 0);
                        m.swc1(0, spr, 512);
                    }
                    m.lhu(v1, s8, 0);
                    m.addiu(v1, v1, 1);
                    m.sh(v1, s8, 0);
                }
                else
                {
                    m.lw(s1, s0, 0);
                    m.sw(0, spr, 512);
                }
                m.lw(v1, s0, 0);
                if (m.s(v1) > 0)
                {
                    m.lwc1(0, spr, 512);
                    m.neg_s(0, 0);
                    m.swc1(0, spr, 512);
                }
                // the model spin: rotX(loc[0] turns), rotY(-dir turns) of the spin axis, then the quaternion of
                // (axis, -s1 / 10240) into the model's rotation (ball model +0x40)
                m.lwc1(21, v0, 0);
                m.lui(v1, 0x003B);
                m.lwc1(5, v1, -17984);
                m.lw(a0, gp, -32252);
                m.lwc1(0, spr, 512);
                m.lui(v0, 0x003B);
                m.lwc1(4, v0, -17980);
                m.lw(s5, a0, 0);
                m.lui(v1, 0x003B);
                m.lwc1(3, v1, -17976);
                m.lui(v0, 0x003B);
                m.lwc1(2, v0, -17972);
                m.lui(v1, 0x3E22);
                m.swc1(5, spr, 304);
                m.swc1(4, spr, 308);
                m.swc1(3, spr, 312);
                m.ori(v0, v1, 0xF983);
                m.mtc1(v0, 20); // 1/2pi
                m.swc1(2, spr, 316);
                m.lui(v0, 0x38C9);
                m.ori(v0, v0, 0x0FDB);
                m.mtc1(v0, 1); // 2pi/65536
                m.mul_s(0, 1, 0);
                m.mul_s(26, 20, 0);
                if (!wrapTurns(g, m, 26, -1, 0x00286694u))
                    return Result::Resumed;
                m.lui(v0, 0x3F00);
                m.mtc1(v0, 25);
                m.c_le_s(26, 25);
                if (!m.cond())
                {
                    m.lui(v0, 0x3F80);
                    m.mtc1(v0, 0);
                    m.sub_s(26, 26, 0);
                }
                m.lui(v1, 0x4000);
                m.lui(v0, 0x4049);
                m.mtc1(v1, 24);
                m.ori(v0, v0, 0x0FDB);
                m.lui(a1, 0x0037);
                m.addiu(a0, spr, 224);
                m.mul_s(0, 24, 26);
                m.addiu(a1, a1, 23344);
                m.mtc1(v0, 22);
                m.mul_s(12, 22, 0);
                PES6_MCALL(kRotX, 0x002866ECu);
                m.addiu(v1, spr, 304);
                m.addiu(v0, spr, 224);
                m.vu0Transform(v1, v0);
                m.lui(v0, 0xB8C9);
                m.ori(v0, v0, 0x0FDB);
                m.mtc1(v0, 0);
                m.mul_s(0, 0, 21);
                m.mul_s(20, 20, 0);
                if (!wrapTurns(g, m, 20, 25, 0x0028673Cu))
                    return Result::Resumed;
                m.mul_s(0, 24, 20);
                m.lui(a1, 0x0037);
                m.addiu(a0, spr, 224);
                m.addiu(a1, a1, 23344);
                m.mul_s(12, 22, 0);
                PES6_MCALL(kRotY, 0x00286774u);
                m.addiu(a1, spr, 304);
                m.addiu(v0, spr, 224);
                m.vu0Transform(a1, v0);
                m.subu(v0, 0, s1);
                m.mtc1(v0, 1);
                m.addiu(a0, spr, 288);
                m.lui(v0, 0x4620);
                m.cvt_s_w(1, 1);
                m.mtc1(v0, 0);
                m.div_s(12, 1, 0);
                PES6_MCALL(kQuatAxisAngle, 0x002867D4u);
                m.addiu(a0, s5, 64);
                m.addiu(a1, spr, 288);
                m.move(a2, a0);
                PES6_MCALL(kQuatMul, 0x002867E4u);
                // on the grass: vy = 0, y = -28 (small hops)
                m.sw(0, s3, 0);
                m.lw(v1, s4, 0);
                m.slti(at, v1, 6145);
                bool hop = m.r(at) == 0u;
                if (hop)
                {
                    m.lw(v1, s0, 0);
                    hop = m.s(v1) > 0;
                }
                if (hop)
                {
                    m.s32(a0, 10);
                    PES6_MCALL(kRandom, 0x0028680Cu);
                    m.mtc1(v0, 1);
                    m.lui(v1, 0xC1E0);
                    m.mtc1(v1, 0);
                    m.cvt_s_w(1, 1);
                    m.sub_s(0, 0, 1);
                    m.swc1(0, s2, 0);
                }
                else
                {
                    m.lui(v1, 0xC1E0);
                    m.sw(v1, s2, 0);
                }
                m.s32(a0, 32767);
                m.lui(v1, 0x0059);
                m.sw(a0, v1, 7984); // 0x591F30
            }
            // rolling resistance
            m.lw(v1, s4, 0);
            m.slti(at, v1, 16385);
            if (m.r(at) == 0u)
            {
                m.mtc1(v1, 1);
                m.lwc1(0, s4, 0);
                m.cvt_s_w(1, 1);
                m.lw(v1, gp, -32252);
                m.mul_s(2, 1, 23);
                m.lwc1(1, v1, 248);
                m.cvt_s_w(0, 0);
                m.div_s(1, 2, 1);
                m.sub_s(0, 0, 1);
                m.cvt_w_s(0, 0);
                m.mfc1(v1, 0);
                m.sw(v1, s4, 0);
            }
            else
            {
                m.mtc1(v1, 0);
                m.lw(a1, gp, -32252);
                m.lui(a0, 0x4416);
                m.cvt_s_w(3, 0);
                m.lui(v1, 0x4000);
                m.mtc1(a0, 0);
                m.lwc1(2, a1, 248);
                m.div_s(0, 3, 0);
                m.mtc1(v1, 1);
                m.sub_s(2, 2, 0);
                m.c_lt_s(2, 1);
                m.mul_s(0, 3, 23);
                if (m.cond())
                {
                    m.div_s(1, 0, 1);
                    m.lwc1(0, s4, 0);
                    m.cvt_s_w(0, 0);
                    m.sub_s(0, 0, 1);
                }
                else
                {
                    m.div_s(0, 0, 2);
                    m.sub_s(0, 3, 0);
                }
                m.cvt_w_s(0, 0);
                m.mfc1(v1, 0);
                m.sw(v1, s4, 0);
            }
            m.lw(a0, s4, 0);
            m.slti(v1, a0, 20);
            if (m.r(v1) == 0u)
            {
                m.addiu(v1, a0, -20);
                m.sw(v1, s4, 0);
            }
            // quadratic drag
            m.lw(a1, s4, 0);
            m.slti(at, a1, 22529);
            if (m.r(at) == 0u)
            {
                m.lui(v1, 0x5555);
                m.addiu(a0, a1, -22528);
                m.ori(v1, v1, 0x5556);
                m.mult(0, v1, a0); // / 3
                m.srl(a0, a0, 31);
                m.mfhi(v1);
                m.addu(v1, v1, a0);
                m.addiu(v1, v1, 22528);
                m.mult(a0, v1, v1);
                m.lwc1(1, s4, 0);
                m.setfb(0, 0);
                m.mtc1(a0, 3);
                m.lui(v1, 0x0059);
                m.lwc1(2, v1, 7160);
                m.cvt_s_w(3, 3);
                m.div_s(2, 3, 2);
                m.cvt_s_w(1, 1);
                m.adda_s(0, 1);
                m.msub_s(0, 23, 2);
            }
            else
            {
                m.mult(a0, a1, a1);
                m.lui(v1, 0x0059);
                m.mtc1(a1, 1);
                m.setfb(0, 0);
                m.cvt_s_w(1, 1);
                m.mtc1(a0, 3);
                m.adda_s(0, 1);
                m.lwc1(2, v1, 7160);
                m.cvt_s_w(0, 3);
                m.div_s(0, 0, 2);
                m.msub_s(0, 23, 0);
            }
            m.cvt_w_s(0, 0);
            m.mfc1(v1, 0);
            m.sw(v1, s4, 0);
            // spin at most the speed; stopped under 0x100
            m.lw(a0, s4, 0);
            m.lw(v1, s0, 0);
            m.slt(at, a0, v1);
            if (m.r(at) != 0u)
                m.sw(a0, s0, 0);
            m.lw(v1, s4, 0);
            m.slti(at, v1, 256);
            if (m.r(at) != 0u)
            {
                m.lw(v1, spr, 216);
                m.sb(0, v1, 0);
            }
            return epilogue(g, m);
        }


        // the match player record of an id (Pes6MatchPlayers + (id == 0xFF ? 1 : id % 23) * 0x240), the original's
        // registers: idReg holds the id, v0 = 255 already compared; a0 = index, v1/v0 the address steps, dst = record
        void playerRecord(Mips &m, int idReg, int dst)
        {
            if (m.r(idReg) == m.r(v0))
                m.s32(a0, 1);
            else
            {
                m.s32(v0, 23);
                m.div(idReg, v0);
                m.mfhi(a0);
            }
            m.sll(v1, a0, 3);
            m.lui(v0, 0x0059);
            m.addu(v1, v1, a0);
            m.addiu(v0, v0, -6736);
            m.sll(v1, v1, 6);
            m.addu(dst, v0, v1);
        }

        // ---- state 3, at a player's feet (0x286064). The player p = the feet owner (0x591E4C) or else the owner:
        //   prediction: state 2 with dir = p+0x28, then the rolling step;
        //   else the side flags 0x591E67[side] = 0 / [side^1] = 1, dir = p+0x26, speed = p+0x1C, vy = spin = 0,
        //   0x27D650(0), feet owner = last touch = owner, 0x592742 = 0, 0x591F30/38 = 0x7FFF; 0x9B3560(p, anim...)
        //   computes the contact point 0x591E6C; for some animations (639, 999, 641 with +0x48 doubled; 940) a second
        //   point 0x9B36C0 blended in by min(w, 1). Animations 568, 819, 111, 0: y = -28 only. Else the position
        //   blends towards the contact point over the first ticks (ball+0x66, counted up to 32).
        Result atFeet(Guest &g, Mips &m)
        {
            R5900Context *c = g.ctx();
            m.lui(v0, 0x0059);
            m.lbu(v1, v0, 7756);
            if (m.r(v1) != 0u)
            {
                m.s32(v0, 255);
                playerRecord(m, v1, s5);
            }
            else
            {
                m.lui(v0, 0x0059);
                m.s32(v1, 255);
                m.lbu(a0, v0, 7704);
                // (the same steps with a0 as the id and v1 = 255)
                if (m.r(a0) == m.r(v1))
                    m.s32(a0, 1);
                else
                {
                    m.s32(v0, 23);
                    m.div(a0, v0);
                    m.mfhi(a0);
                }
                m.sll(v1, a0, 3);
                m.lui(v0, 0x0059);
                m.addu(v1, v1, a0);
                m.addiu(v0, v0, -6736);
                m.sll(v1, v1, 6);
                m.addu(s5, v0, v1);
            }
            m.lw(v0, spr, 220);
            if (m.r(v0) != 0u) // a prediction: rolling from the player's direction
            {
                m.lw(v0, spr, 216);
                m.s32(a0, 2);
                m.lui(v1, 0x0059);
                m.sb(a0, v0, 0);
                m.lbu(v1, v1, 7756);
                m.s32(v0, 255);
                playerRecord(m, v1, v0);
                m.lhu(v0, v0, 40);
                m.sh(v0, s1, 0);
                return rolling(g, m);
            }
            m.lbu(v1, s5, 18);
            m.lui(a2, 0x0059);
            m.addiu(a2, a2, 7783);
            m.lhu(v0, s5, 38);
            m.s32(a0, 1);
            m.addu(a1, a2, v1);
            m.xori(v1, v1, 1);
            m.sb(0, a1, 0);
            m.addu(v1, a2, v1);
            m.sb(a0, v1, 0);
            m.sh(v0, s1, 0);
            m.lhu(v0, s1, 0);
            m.mtc1(v0, 0); // (u16: the bltzl is never taken)
            m.cvt_s_w(0, 0);
            m.lw(v0, s5, 28);
            m.swc1(0, spr, 516);
            m.u64(a0, 0);
            m.sw(v0, s4, 0);
            m.sw(0, s3, 0);
            m.sw(0, s0, 0); // (the call's delay slot)
            PES6_MCALL(0x0027D650u, 0x00286158u);
            m.lui(v0, 0x0059);
            m.s32(a0, 32767);
            m.lbu(a2, v0, 7704);
            m.lui(a1, 0x0059);
            m.lui(v1, 0x0059);
            m.lui(v0, 0x0059);
            m.sb(a2, a1, 7756);
            m.sb(0, v0, 10050);
            m.lui(v0, 0x0059);
            m.sb(a2, v1, 7767);
            m.sw(a0, v0, 7984);
            m.lui(v0, 0x0059);
            m.lhu(a2, s5, 38);
            m.sw(a0, v0, 7992);
            m.lw(v0, s5, 4);
            m.lhu(a1, v0, 48);
            m.lwc1(12, v0, 56);
            m.lbu(a3, v0, 45);
            m.move(a0, s5);
            PES6_MCALL(0x009B3560u, 0x002861A8u);
            // a second contact point for some animations
            m.lw(a2, s5, 4);
            m.setfb(2, 0);
            m.lbu(v1, a2, 76);
            m.u64(a1, 0);
            if (m.r(v1) != 0u)
            {
                m.lhu(a0, a2, 48);
                bool doubled = false;
                for (uint32_t anim : {639u, 999u, 641u})
                {
                    m.s32(v1, anim);
                    if (m.r(a0) == m.r(v1))
                    {
                        doubled = true;
                        break;
                    }
                }
                if (doubled)
                {
                    m.lwc1(2, a2, 72);
                    m.s32(a1, 1);
                }
                else
                {
                    m.s32(v1, 940);
                    if (m.r(a0) == m.r(v1))
                        m.s32(a1, 1);
                }
            }
            m.s32(v1, 1);
            if (m.r(a1) == m.r(v1))
            {
                m.lui(v0, 0x0059);
                m.lui(v1, 0x0059);
                m.lwc1(23, v0, 7788);
                m.lwc1(1, a2, 72);
                m.lwc1(22, v1, 7792);
                m.lui(v0, 0x0059);
                m.add_s(20, 1, 2);
                m.lui(v1, 0x3F80);
                m.mtc1(v1, 0);
                m.c_lt_s(20, 0);
                m.lwc1(21, v0, 7796);
                if (!m.cond())
                    m.mov_s(20, 0); // the weight, at most 1
                m.lwc1(0, a2, 64);
                m.lhu(a1, a2, 60);
                m.lhu(a3, a2, 68);
                m.lbu(t0, a2, 70);
                m.cvt_w_s(0, 0);
                m.mfc1(a2, 0);
                m.move(a0, s5);
                PES6_MCALL(0x009B36C0u, 0x00286264u);
                // contact = old * w + new * (1 - w)
                m.lui(v1, 0x0059);
                m.lui(a1, 0x0059);
                m.lwc1(3, v1, 7792);
                m.lui(a0, 0x0059);
                m.mula_s(23, 20);
                m.lui(v1, 0x0059);
                m.lwc1(2, v1, 7796);
                m.lui(v1, 0x3F80);
                m.mtc1(v1, 1);
                m.lui(v1, 0x0059);
                m.lwc1(0, v1, 7788);
                m.sub_s(1, 1, 20);
                m.madd_s(0, 0, 1);
                m.lui(v1, 0x0059);
                m.swc1(0, a1, 7788);
                m.mula_s(22, 20);
                m.madd_s(0, 3, 1);
                m.swc1(0, a0, 7792);
                m.mula_s(21, 20);
                m.madd_s(0, 2, 1);
                m.swc1(0, v1, 7796);
            }
            // animations that leave the ball on the grass
            m.lw(a0, s5, 4);
            m.s32(v1, 568);
            m.lhu(a0, a0, 48);
            bool ground = m.r(a0) == m.r(v1);
            if (!ground)
            {
                m.s32(v1, 819);
                ground = m.r(a0) == m.r(v1);
            }
            if (!ground)
            {
                m.s32(v1, 111);
                ground = m.r(a0) == m.r(v1) || m.r(a0) == 0u;
            }
            if (ground)
            {
                m.lui(v1, 0xC1E0);
                m.sw(v1, s2, 0);
                return epilogue(g, m);
            }
            m.lw(a0, gp, -32252);
            // towards the contact point: k = 0x5926E2 + 1 - ball+0x66 ticks of blend, pos = (contact + pos*k)/(k+1)
            m.lui(v1, 0x0059);
            m.lbu(v1, v1, 9954);
            m.lbu(a1, a0, 102);
            m.slt(at, v1, a1);
            if (m.r(at) == 0u)
            {
                m.addiu(a0, v1, 1);
                m.subu(a2, a0, a1);
                m.lui(v1, 0x0059);
                m.mtc1(a2, 2);
                m.addiu(a1, a2, 1);
                m.lwc1(1, v1, 7788);
                m.lui(a0, 0x0059);
                m.cvt_s_w(4, 2);
                m.lui(v1, 0x0059);
                m.mtc1(a1, 0);
                m.setfb(3, 0);
                m.cvt_s_w(2, 0);
                m.lwc1(0, s6, 0);
                m.adda_s(3, 1);
                m.madd_s(0, 0, 4);
                m.div_s(0, 0, 2);
                m.swc1(0, s6, 0);
                m.lwc1(0, a0, 7792);
                m.lwc1(1, s2, 0);
                m.adda_s(3, 0);
                m.madd_s(0, 1, 4);
                m.div_s(0, 0, 2);
                m.swc1(0, s2, 0);
                m.lwc1(0, v1, 7796);
                m.lwc1(1, s7, 0);
                m.adda_s(3, 0);
                m.madd_s(0, 1, 4);
                m.div_s(0, 0, 2);
                m.swc1(0, s7, 0);
            }
            else
            {
                m.lui(v1, 0x0059);
                m.lui(a0, 0x0059);
                m.lwc1(0, v1, 7788);
                m.swc1(0, s6, 0);
                m.lui(v1, 0x0059);
                m.lwc1(0, a0, 7792);
                m.swc1(0, s2, 0);
                m.lwc1(0, v1, 7796);
                m.swc1(0, s7, 0);
            }
            m.lw(v1, gp, -32252);
            m.addiu(a0, v1, 102);
            m.lbu(v1, v1, 102);
            m.slti(at, v1, 32);
            if (m.r(at) != 0u)
            {
                m.addiu(v1, v1, 1);
                m.sb(v1, a0, 0);
            }
            return epilogue(g, m);
        }



        // the quadratic air drag (0x285FA4): v = (int)sqrtf(s^2 + vy^2) (minus 0x2333 above 0x5800);
        // s -= dt * (v s) / 4551266; vy -= dt * (v vy) / 4551266; s >= 0
        Result airDrag(Guest &g, Mips &m)
        {
            R5900Context *c = g.ctx();
            m.lw(v0, s4, 0);
            m.lwc1(2, s3, 0);
            m.mult(v0, v0, v0);
            m.setfb(0, 0);
            m.mtc1(v0, 1);
            m.cvt_s_w(1, 1);
            m.adda_s(0, 1);
            m.madd_s(12, 2, 2);
            PES6_MCALL(0x001CD9E0u, 0x00285FC4u); // sqrtf
            m.cvt_w_s(0, 0);
            m.mfc1(a2, 0);
            m.slti(at, a2, 22529);
            if (m.r(at) == 0u)
                m.addiu(a2, a2, -9011);
            m.lw(a1, s4, 0);
            m.mult(a0, a2, a1);
            m.lui(v1, 0x0059);
            m.lwc1(2, v1, 7160);
            m.mtc1(a1, 1);
            m.mtc1(a2, 0);
            m.mtc1(a0, 3);
            m.cvt_s_w(1, 1);
            m.lui(v1, 0x0059);
            m.cvt_s_w(3, 3);
            m.div_s(4, 3, 2);
            m.setfb(3, 0);
            m.cvt_s_w(2, 0);
            m.adda_s(3, 1);
            m.msub_s(0, 23, 4);
            m.cvt_w_s(0, 0);
            m.mfc1(a0, 0);
            m.sw(a0, s4, 0);
            m.lwc1(1, s3, 0);
            m.lwc1(0, v1, 7160);
            m.adda_s(3, 1);
            m.mul_s(1, 2, 1);
            m.div_s(0, 1, 0);
            m.msub_s(0, 23, 0);
            m.swc1(0, s3, 0);
            m.lw(v1, s4, 0);
            if (m.s(v1) < 0)
                m.sw(0, s4, 0);
            return epilogue(g, m);
        }

        // a signed division by 2^k as the compiler does it: bgez with the shift in the delay slot, else a bias of
        // 2^k - 1 first, added in place (rs += bias, the compiler reusing rs) or into rd (rd = rs + bias)
        void sraDiv(Mips &m, int rd, int rs, int k, bool biasInPlace)
        {
            m.sra(rd, rs, k); // (the delay slot)
            if (m.s(rs) < 0)
            {
                const int b = biasInPlace ? rs : rd;
                m.addiu(b, rs, (1 << k) - 1);
                m.sra(rd, b, k);
            }
        }

        // ---- state 1, in the air (0x2854C4). v1 = curl on entry. With s = speed, w = spin, vy, dt:
        //   curl: dir +-= (2048 dt s) / (curl * 7 << 12) (as u16, via a u32 conversion)
        //   x += dt * speedX(dir, s) / 256; y += dt * vy / 256; z += dt * speedZ(dir, s) / 256
        //   y < -64: the wind (0x2953D0 direction, 0x295540 strength * 256 / (10 * ticks per second)) moves x, z
        //   not a prediction: the model spins (as in state 2, with the curl's spin angle and sqrt(curlSpin^2 + w^2))
        //   still in the air (vy <= 0 or y + vy dt/1024 above the grass, and y <= -28): vy += dt (188 + s (s w / k) / 24576)
        //   else the bounce: 0x591F30/38 = 0x7FFF and 0x991D60 (not a prediction); speed loss from |1 + vy|, 0x288580,
        //   hard landings above vy 6016; vy = -vy * min(0x88 + s/512, 0xA0) / 256 (184/256 above 9024); y = -28;
        //   the curl turns dir again; spin trades with speed; a negative speed turns round (0x9B0970); weak: state 2
        //   then the quadratic drag on s and vy, s >= 0
        Result inAir(Guest &g, Mips &m)
        {
            R5900Context *c = g.ctx();
            // the curl turns the direction
            if (m.r(v1) != 0u)
            {
                m.lw(v0, spr, 544);
                m.lbu(v0, v0, 0);
                const bool add = m.r(v0) != 0u;
                m.lwc1(2, s4, 0);
                m.lui(v0, 0x4500);
                m.mtc1(v0, 0);
                m.andi(v1, v1, 0xFFFF);
                m.sll(v0, v1, 3);
                m.subu(v1, v0, v1);
                m.sll(v1, v1, 12);
                m.lui(v0, 0x4F00);
                m.cvt_s_w(2, 2);
                m.mul_s(3, 0, 23);
                m.mtc1(v1, 1);
                m.mul_s(2, 3, 2);
                m.cvt_s_w(1, 1);
                m.div_s(1, 2, 1);
                m.mtc1(v0, 0);
                m.c_le_s(0, 1); // (float -> u32: above 2^31 minus 2^31, then the top bit)
                if (m.cond())
                {
                    m.sub_s(0, 1, 0);
                    m.lui(v0, 0x8000);
                    m.cvt_w_s(0, 0);
                    m.mfc1(v1, 0);
                    m.u64(v1, m.r(v1) | m.r(v0));
                    m.andi(v1, v1, 0xFFFF);
                }
                else
                {
                    m.cvt_w_s(0, 1);
                    m.mfc1(v1, 0);
                    m.andi(v1, v1, 0xFFFF);
                }
                m.lhu(v0, s1, 0);
                if (add)
                    m.addu(v0, v0, v1);
                else
                    m.subu(v0, v0, v1);
                m.sh(v0, s1, 0);
            }
            m.lw(v0, spr, 220);
            if (m.r(v0) == 0u)
            {
                m.lhu(v0, s1, 0);
                m.mtc1(v0, 0); // (u16: the bltzl is never taken)
                m.cvt_s_w(0, 0);
                m.swc1(0, spr, 516); // loc[1] = dir
            }
            // the flight
            m.lui(v0, 0x4380);
            m.lw(a1, s4, 0);
            m.mtc1(v0, 21); // 256
            m.lhu(a0, s1, 0);
            PES6_MCALL(kSpeedX, 0x00285630u);
            m.mtc1(v0, 0);
            m.setfb(2, 0);
            m.cvt_s_w(0, 0);
            m.lui(v0, 0x4380);
            m.mtc1(v0, 3);
            m.div_s(1, 0, 3);
            m.lwc1(0, s6, 0);
            m.adda_s(2, 0);
            m.madd_s(0, 23, 1);
            m.swc1(0, s6, 0);
            m.lwc1(1, s3, 0);
            m.lwc1(0, s2, 0);
            m.div_s(1, 1, 3);
            m.adda_s(2, 0);
            m.madd_s(0, 1, 23);
            m.swc1(0, s2, 0);
            m.lw(a1, s4, 0);
            m.lhu(a0, s1, 0);
            PES6_MCALL(kSpeedZ, 0x00285680u);
            m.mtc1(v0, 1);
            m.lwc1(2, s7, 0);
            m.cvt_s_w(1, 1);
            m.lui(v0, 0x4380);
            m.mtc1(v0, 0);
            m.div_s(3, 1, 0);
            m.lui(v0, 0xC280);
            m.setfb(1, 0);
            m.mtc1(v0, 0); // -64
            m.adda_s(1, 2);
            m.madd_s(1, 23, 3);
            m.swc1(1, s7, 0);
            m.lwc1(1, s2, 0);
            m.c_lt_s(1, 0);
            if (m.cond()) // the wind, above y -64
            {
                PES6_MCALL(0x002953D0u, 0x002856D0u);
                m.andi(s5, v0, 0xFFFF);
                PES6_MCALL(0x00295540u, 0x002856D8u);
                m.lui(v1, 0x4380);
                m.lui(v0, 0x0059);
                m.mtc1(v1, 1);
                m.move(a0, s5);
                m.lbu(v1, v0, 7140);
                m.mul_s(1, 1, 0);
                m.sll(v0, v1, 2);
                m.addu(v0, v0, v1);
                m.sll(v0, v0, 1);
                m.mtc1(v0, 0);
                m.cvt_s_w(0, 0);
                m.div_s(0, 1, 0);
                m.cvt_w_s(0, 0);
                m.mfc1(v0, 0);
                m.sw(v0, spr, 192);
                m.move(a1, v0);
                PES6_MCALL(kSpeedX, 0x00285724u);
                m.mtc1(v0, 0);
                m.lw(a1, spr, 192);
                m.lwc1(1, s6, 0);
                m.move(a0, s5);
                m.cvt_s_w(2, 0);
                m.setfb(0, 0);
                m.adda_s(0, 1);
                m.madd_s(0, 23, 2);
                m.swc1(0, s6, 0);
                PES6_MCALL(kSpeedZ, 0x00285750u);
                m.mtc1(v0, 0);
                m.lwc1(1, s7, 0);
                m.cvt_s_w(2, 0);
                m.setfb(0, 0);
                m.adda_s(0, 1);
                m.madd_s(0, 23, 2);
                m.swc1(0, s7, 0);
            }
            m.lw(v0, spr, 220);
            if (m.r(v0) == 0u) // the model spin
            {
                m.lhu(v0, s8, 0);
                if (m.r(v0) == 0u)
                {
                    m.lw(s5, s0, 0);
                    m.sw(0, spr, 512);
                    if (m.s(s5) <= 0)
                        m.subu(s5, 0, s5);
                }
                else
                {
                    m.lui(v1, 0x0003);
                    m.andi(v0, v0, 0xFFFF);
                    m.ori(v1, v1, 0xA980);
                    m.div(v1, v0);
                    m.lw(v0, s0, 0);
                    m.mflo(s5);
                    if (m.r(v0) == 0u)
                    {
                        m.lui(v0, 0x466A);
                        m.ori(v0, v0, 0x6000);
                        m.sw(v0, spr, 512);
                    }
                    else
                    {
                        m.sll(v0, s5, 1);
                        m.slti(at, v0, 15001);
                        if (m.r(at) != 0u)
                        {
                            m.mtc1(v0, 0);
                            m.cvt_s_w(0, 0);
                            m.swc1(0, spr, 512);
                        }
                        else
                        {
                            m.lui(v0, 0x466A);
                            m.ori(v0, v0, 0x6000);
                            m.sw(v0, spr, 512);
                        }
                        m.lw(v1, s0, 0);
                        m.mult(v0, s5, s5);
                        m.maddu(v0, v1, v1);
                        m.mtc1(v0, 0);
                        m.cvt_s_w(12, 0);
                        PES6_MCALL(0x001CD9E0u, 0x002857F4u); // sqrtf
                        m.cvt_w_s(0, 0);
                        m.mfc1(s5, 0);
                    }
                    m.lw(v0, spr, 544);
                    m.lbu(v0, v0, 0);
                    if (m.r(v0) == 0u)
                    {
                        m.lwc1(0, spr, 512);
                        m.neg_s(0, 0);
                        m.swc1(0, spr, 512);
                    }
                }
                m.lw(v0, s0, 0);
                if (m.s(v0) > 0)
                {
                    m.lwc1(0, spr, 512);
                    m.subu(s5, 0, s5);
                    m.neg_s(0, 0);
                    m.swc1(0, spr, 512);
                }
                m.lui(v0, 0x003B);
                m.lui(v1, 0x003B);
                m.lwc1(5, v0, -17984);
                m.lw(a0, gp, -32252);
                m.lwc1(3, v1, -17976);
                m.lwc1(0, spr, 512);
                m.lwc1(22, spr, 516);
                m.lui(v0, 0x003B);
                m.lw(s6, a0, 0); // (s6 = the ball's model from here: x is done)
                m.lwc1(4, v0, -17980);
                m.lui(v1, 0x3E22);
                m.swc1(5, spr, 400);
                m.lui(v0, 0x003B);
                m.lwc1(2, v0, -17972);
                m.swc1(4, spr, 404);
                m.swc1(3, spr, 408);
                m.ori(v0, v1, 0xF983);
                m.mtc1(v0, 20);
                m.swc1(2, spr, 412);
                m.lui(v0, 0x38C9);
                m.ori(v0, v0, 0x0FDB);
                m.mtc1(v0, 1);
                m.mul_s(0, 1, 0);
                m.mul_s(27, 20, 0);
                if (!wrapTurns(g, m, 27, -1, 0x002858C8u))
                    return Result::Resumed;
                m.lui(v0, 0x3F00);
                m.mtc1(v0, 26);
                m.c_le_s(27, 26);
                if (!m.cond())
                {
                    m.lui(v0, 0x3F80);
                    m.mtc1(v0, 0);
                    m.sub_s(27, 27, 0);
                }
                m.lui(v1, 0x4000);
                m.lui(v0, 0x4049);
                m.mtc1(v1, 25);
                m.ori(v0, v0, 0x0FDB);
                m.lui(a1, 0x0037);
                m.addiu(a0, spr, 320);
                m.mul_s(0, 25, 27);
                m.addiu(a1, a1, 23344);
                m.mtc1(v0, 24);
                m.mul_s(12, 24, 0);
                PES6_MCALL(kRotX, 0x00285920u);
                m.addiu(v1, spr, 400);
                m.addiu(v0, spr, 320);
                m.vu0Transform(v1, v0);
                m.lui(v0, 0xB8C9);
                m.ori(v0, v0, 0x0FDB);
                m.mtc1(v0, 0);
                m.mul_s(0, 0, 22);
                m.mul_s(20, 20, 0);
                if (!wrapTurns(g, m, 20, 26, 0x00285970u))
                    return Result::Resumed;
                m.mul_s(0, 25, 20);
                m.lui(a1, 0x0037);
                m.addiu(a0, spr, 320);
                m.addiu(a1, a1, 23344);
                m.mul_s(12, 24, 0);
                PES6_MCALL(kRotY, 0x002859A8u);
                m.addiu(a1, spr, 400);
                m.addiu(v0, spr, 320);
                m.vu0Transform(a1, v0);
                m.mtc1(s5, 0);
                m.lui(v0, 0x4620);
                m.addiu(a0, spr, 384);
                m.cvt_s_w(1, 0);
                m.mtc1(v0, 0);
                m.div_s(12, 1, 0);
                PES6_MCALL(kQuatAxisAngle, 0x00285A04u);
                m.addiu(a0, s6, 64);
                m.addiu(a1, spr, 384);
                m.move(a2, a0);
                PES6_MCALL(kQuatMul, 0x00285A14u);
            }
            // still in the air, or the bounce
            m.lwc1(1, s3, 0);
            m.setfb(0, 0);
            m.c_le_s(1, 0);
            bool bounce = false;
            if (!m.cond()) // falling: does it reach the grass this tick?
            {
                m.mul_s(2, 1, 23);
                m.lui(v0, 0x4480);
                m.lui(v1, 0xC1E0);
                m.mtc1(v0, 1);
                m.mtc1(v1, 20);
                m.div_s(1, 2, 1);
                m.lwc1(0, s2, 0);
                m.sub_s(1, 20, 1);
                m.c_le_s(1, 0);
                bounce = m.cond();
            }
            if (!bounce)
            {
                m.lwc1(0, s2, 0);
                m.lui(v0, 0xC1E0);
                m.mtc1(v0, 20);
                m.c_le_s(0, 20);
                if (m.cond()) // gravity and the spin's lift
                {
                    m.lw(v0, s0, 0);
                    m.lw(a1, s4, 0);
                    m.mult(a0, v0, a1);
                    m.lui(v1, 0x46C0);
                    m.mtc1(a1, 1);
                    m.mtc1(v1, 0);
                    m.cvt_s_w(1, 1);
                    m.lui(v0, 0x0059);
                    m.mtc1(a0, 3);
                    m.lwc1(2, v0, 7168);
                    m.cvt_s_w(3, 3);
                    m.lui(v0, 0x433C);
                    m.div_s(2, 3, 2);
                    m.mul_s(1, 1, 2);
                    m.div_s(2, 1, 0);
                    m.mtc1(v0, 1);
                    m.lwc1(0, s3, 0);
                    m.add_s(1, 1, 2);
                    m.mul_s(1, 23, 1);
                    m.add_s(0, 0, 1);
                    m.swc1(0, s3, 0);
                    return airDrag(g, m);
                }
            }
            // the bounce
            m.lw(v0, spr, 220);
            if (m.r(v0) == 0u)
            {
                m.s32(v1, 32767);
                m.lui(v0, 0x0059);
                m.sw(v1, v0, 7992);
                m.lui(v0, 0x0059);
                m.sw(v1, v0, 7984);
                PES6_MCALL(0x00991D60u, 0x00285A9Cu);
            }
            m.lwc1(0, s3, 0);
            m.lui(v0, 0x3F80);
            m.mtc1(v0, 1);
            m.add_s(0, 1, 0);
            m.abs_s(1, 0);
            m.lwc1(0, s4, 0);
            m.cvt_s_w(0, 0);
            m.div_s(0, 0, 1);
            m.cvt_w_s(0, 0);
            m.mfc1(v0, 0);
            m.sll(s5, v0, 1);
            m.slti(at, s5, 29);
            if (m.r(at) == 0u)
                m.s32(s5, 28);
            PES6_MCALL(0x00288580u, 0x00285AE8u);
            if (m.r(v0) != 0u)
                m.addiu(s5, s5, 2);
            m.lw(v1, s4, 0); // the speed before the bounce
            m.s32(v0, 40);
            m.subu(v0, v0, s5);
            m.mult(a0, v1, v0);
            sraDiv(m, a2, a0, 8, true);
            m.lw(a1, s4, 0);
            m.lui(a0, 0x45BC);
            m.mtc1(a0, 0);
            m.subu(a0, a1, a2);
            m.sw(a0, s4, 0);
            m.lwc1(1, s3, 0);
            m.c_le_s(1, 0);
            if (!m.cond()) // a hard landing (vy > 6016) loses min(0.8 (vy - 6016), 0.4 s)
            {
                m.sub_s(0, 1, 0);
                m.lui(a3, 0x4100);
                m.lw(a1, s4, 0);
                m.lui(a0, 0x6666);
                m.lui(a2, 0x4120);
                m.ori(a0, a0, 0x6667);
                m.cvt_w_s(0, 0);
                m.sll(a1, a1, 2);
                m.cvt_s_w(2, 0);
                m.mtc1(a3, 1);
                m.mtc1(a2, 0);
                m.mul_s(1, 1, 2);
                m.div_s(0, 1, 0);
                m.cvt_w_s(0, 0);
                m.mfc1(a2, 0);
                m.mult(0, a0, a1);
                m.srl(a1, a1, 31);
                m.mfhi(a0);
                m.sra(a0, a0, 2);
                m.addu(a0, a0, a1);
                m.slt(at, a0, a2);
                if (m.r(at) != 0u)
                    m.move(a2, a0);
                m.lw(a0, s4, 0);
                m.subu(a0, a0, a2);
                m.sw(a0, s4, 0);
            }
            // the restitution
            m.lw(a0, gp, -32252);
            m.lw(a1, a0, 80);
            sraDiv(m, a0, a1, 9, false);
            m.addiu(a1, a0, 136);
            m.slti(at, a1, 161);
            if (m.r(at) == 0u)
                m.s32(a1, 160);
            m.lwc1(1, s3, 0);
            m.lui(a0, 0x460D);
            m.mtc1(a0, 0);
            m.c_lt_s(1, 0);
            if (m.cond())
            {
                m.mtc1(a1, 0);
                m.cvt_s_w(0, 0);
                m.mul_s(0, 1, 0);
                m.neg_s(0, 0);
                m.div_s(0, 0, 21);
                m.swc1(0, s3, 0);
            }
            else
            {
                m.sub_s(0, 1, 0);
                m.lui(a2, 0x4338);
                m.s32(a0, 9024);
                m.mult(a1, a1, a0);
                m.mtc1(a2, 1);
                m.mul_s(0, 1, 0);
                m.sra(a0, a1, 8);
                m.neg_s(0, 0);
                m.div_s(0, 0, 21);
                m.swc1(0, s3, 0);
                if (m.s(a1) < 0)
                {
                    m.addiu(a0, a1, 255);
                    m.sra(a0, a0, 8);
                }
                m.mtc1(a0, 1);
                m.lwc1(0, s3, 0);
                m.cvt_s_w(1, 1);
                m.sub_s(0, 0, 1);
                m.swc1(0, s3, 0);
            }
            m.swc1(20, s2, 0); // y = -28
            // the curl turns the direction again, and grows
            m.lhu(a0, s8, 0);
            if (m.r(a0) != 0u)
            {
                m.andi(a0, a0, 0xFFFF);
                m.u64(a1, 0xC000);
                m.div(a1, a0);
                m.lw(a1, s4, 0);
                m.mflo(a2);
                m.slti(at, a1, 16385);
                if (m.r(at) != 0u)
                {
                    m.s32(a0, 20480);
                    m.subu(a0, a0, a1);
                    m.mult(a1, a2, a0);
                    m.lui(a0, 0x2AAA);
                    m.ori(a0, a0, 0xAAAB);
                    m.mult(0, a0, a1);
                    m.srl(a1, a1, 31);
                    m.mfhi(a0);
                    m.sra(a0, a0, 10);
                    m.addu(a1, a0, a1);
                }
                else
                {
                    m.addiu(a1, a1, -12288);
                    sraDiv(m, a0, a1, 12, false);
                    m.div(a2, a0);
                    m.mflo(a1);
                }
                m.u64(at, 0xC001);
                m.slt(at, a1, at);
                if (m.r(at) == 0u)
                    m.u64(a1, 0xC000);
                m.lw(a0, spr, 544);
                m.lbu(a0, a0, 0);
                if (m.r(a0) == 0u)
                {
                    m.andi(a0, a1, 0xFFFF);
                    m.lhu(a1, s1, 0);
                    m.subu(a0, a1, a0);
                    m.sh(a0, s1, 0);
                }
                else
                {
                    m.lhu(a0, s1, 0);
                    m.andi(a1, a1, 0xFFFF);
                    m.addu(a0, a0, a1);
                    m.sh(a0, s1, 0);
                }
                m.lhu(a0, s8, 0);
                m.addiu(a0, a0, 64);
                m.sh(a0, s8, 0);
            }
            // spin and speed trade: d = ((s/2 - w)/8)^2 * ((40 - loss + 28)/2) / 512 / 28, s +-= d
            m.lw(a0, s4, 0);
            sraDiv(m, t0, a0, 1, true);
            m.lw(a3, s0, 0);
            m.addiu(v0, v0, 28);
            m.sra(a0, v0, 1);
            m.subu(a1, t0, a3); // (the delay slot)
            if (m.s(v0) < 0)
            {
                m.addiu(v0, v0, 1);
                m.sra(a0, v0, 1);
            }
            sraDiv(m, v0, a1, 3, false);
            m.mult(v0, v0, v0);
            m.mult(v0, a0, v0);
            sraDiv(m, a2, v0, 9, true);
            m.lui(v0, 0x9249);
            m.ori(v0, v0, 0x2493);
            m.mult(0, v0, a2); // / 28
            m.srl(a1, a2, 31);
            m.mfhi(a0);
            m.subu(v0, a3, t0);
            m.addu(a0, a0, a2);
            m.sra(a0, a0, 4);
            m.addu(a0, a0, a1);
            const bool spinAhead = m.s(v0) >= 0; // w >= s/2: the spin gives speed
            m.lw(v0, s4, 0);
            if (spinAhead)
                m.addu(v0, v0, a0);
            else
                m.subu(v0, v0, a0);
            m.sw(v0, s4, 0);
            // vy -= (speed lost * 28) / 256
            m.lw(v0, s4, 0);
            m.subu(v1, v1, v0);
            m.sll(v0, v1, 3);
            m.subu(v0, v0, v1);
            m.sll(v1, v0, 2);
            sraDiv(m, v0, v1, 8, false);
            m.mtc1(v0, 1);
            m.lwc1(0, s3, 0);
            m.cvt_s_w(1, 1);
            m.sub_s(0, 0, 1);
            m.swc1(0, s3, 0);
            // spin = min(s/2, s/4 + w*8/10 + 1024)
            m.lw(v0, s4, 0);
            sraDiv(m, a1, v0, 1, true);
            m.lw(v1, s0, 0);
            m.lui(v0, 0x6666);
            m.ori(v0, v0, 0x6667);
            m.sll(v1, v1, 3);
            m.mult(0, v0, v1);
            m.srl(a0, v1, 31);
            m.mfhi(v1);
            m.sra(v0, a1, 1);
            m.sra(v1, v1, 2);
            m.addu(v1, v1, a0);
            m.addiu(v1, v1, 1024); // (the delay slot)
            if (m.s(a1) < 0)
            {
                m.addiu(v0, a1, 1);
                m.sra(v0, v0, 1);
            }
            m.addu(v0, v0, v1);
            m.slt(at, a1, v0);
            if (m.r(at) != 0u)
                m.move(v0, a1);
            m.sw(v0, s0, 0);
            m.lw(v0, spr, 220);
            if (m.r(v0) == 0u)
            {
                m.lui(v0, 0x0059);
                m.sb(0, v0, 10050); // 0x592742
            }
            // a negative speed: turned round (0x9B0970()->+2 = 0), s = -s*7/10, w = -w*4/10
            m.lw(v0, s4, 0);
            if (m.s(v0) < 0)
            {
                PES6_MCALL(0x009B0970u, 0x00285EA0u);
                m.sh(0, v0, 2);
                m.lui(v0, 0x6666);
                m.ori(a0, v0, 0x6667);
                m.lhu(v0, s1, 0);
                m.addiu(v0, v0, 32767);
                m.addiu(v0, v0, 1);
                m.sh(v0, s1, 0);
                m.lw(v0, s4, 0);
                m.subu(v1, 0, v0);
                m.sll(v0, v1, 3);
                m.subu(v0, v0, v1);
                m.mult(0, a0, v0);
                m.srl(v1, v0, 31);
                m.mfhi(v0);
                m.sra(v0, v0, 2);
                m.addu(v0, v0, v1);
                m.sw(v0, s4, 0);
                m.lw(v0, s0, 0);
                m.subu(v0, 0, v0);
                m.sll(v0, v0, 2);
                m.mult(0, a0, v0);
                m.srl(v1, v0, 31);
                m.mfhi(v0);
                m.sra(v0, v0, 2);
                m.addu(v0, v0, v1);
                m.sw(v0, s0, 0);
            }
            // too weak to bounce again (vy > -376 dt): rolling
            m.lw(v0, gp, -32420);
            m.lui(v1, 0xC3BC);
            m.mtc1(v1, 2);
            m.lwc1(0, s3, 0);
            m.lwc1(1, v0, 0);
            m.mul_s(1, 2, 1);
            m.c_lt_s(1, 0);
            if (m.cond())
            {
                m.lw(v0, spr, 216);
                m.s32(v1, 2);
                m.sw(0, s3, 0);
                m.sb(v1, v0, 0);
            }
            return airDrag(g, m);
        }

        // the rewrite's own coverage: calls by state (0..4, 5 = other) and by kind (0 the tick, 1 a prediction),
        // printed at exit as "[rewrite] ball states: ..."
        uint64_t g_stateCalls[6][2] = {};
        void reportStates()
        {
            uint64_t any = 0;
            for (auto &k : g_stateCalls)
                any += k[0] + k[1];
            if (!any)
                return;
            std::fprintf(stderr, "[rewrite] ball states (tick/prediction): 0 %llu/%llu, 1 %llu/%llu, 2 %llu/%llu, 3 %llu/%llu, 4 %llu/%llu, other %llu/%llu\n",
                         (unsigned long long)g_stateCalls[0][0], (unsigned long long)g_stateCalls[0][1], (unsigned long long)g_stateCalls[1][0],
                         (unsigned long long)g_stateCalls[1][1], (unsigned long long)g_stateCalls[2][0], (unsigned long long)g_stateCalls[2][1],
                         (unsigned long long)g_stateCalls[3][0], (unsigned long long)g_stateCalls[3][1], (unsigned long long)g_stateCalls[4][0],
                         (unsigned long long)g_stateCalls[4][1], (unsigned long long)g_stateCalls[5][0], (unsigned long long)g_stateCalls[5][1]);
        }

        Result ballIntegrate(Guest &g)
        {
            R5900Context *c = g.ctx();
            Mips m{g, c};
            const uint32_t sp = g.sp() - 528u;
            const uint32_t statePtr = m.u(a1);
            if (!Guest::isPlainRam(sp, 528u + 32u) || !Guest::isPlainRam(statePtr, 1u))
                return Result::Declined;
            // every state
            // ---- the frame
            m.s32(spr, sp);
            m.s32(v0, 12);
            m.sd(ra, spr, 176);
            m.addiu(v1, spr, 512);
            m.sq(s8, spr, 160);
            m.sq(s7, spr, 144);
            m.sq(s6, spr, 128);
            m.move(s7, t2);
            m.sq(s5, spr, 112);
            m.move(s6, t0);
            m.sq(s4, spr, 96);
            m.sq(s3, spr, 80);
            m.move(s4, a2);
            m.sq(s2, spr, 64);
            m.move(s3, a3);
            m.sq(s1, spr, 48);
            m.move(s2, t1);
            m.sq(s0, spr, 32);
            m.move(s1, t3);
            m.swc1(27, spr, 28);
            m.lw(s0, spr, 528);
            m.swc1(26, spr, 24);
            m.lw(s8, spr, 536);
            m.swc1(25, spr, 20);
            m.sw(a0, spr, 220);
            m.swc1(24, spr, 16);
            m.sw(a1, spr, 216);
            for (int f = 23; f >= 20; --f)
                m.swc1(f, spr, 4 * (f - 20));
            m.mov_s(23, 12); // dt
            // loc[3] = {0}: a byte loop, its backward branch a checkpoint
            for (;;)
            {
                m.sb(0, v1, 0);
                m.addiu(v0, v0, -1);
                m.addiu(v1, v1, 1);
                if (m.r(v0) == 0u)
                    break;
                PES6_BACK(0x00285198u, 0x00285184u);
            }
            // ---- dt: 1 when 0; in slow motion (0x2DCA30, 0x8481D0, and not 0x8B142D) dt / 0x84B4C0(1)
            m.setfb(0, 0);
            m.c_eq_s(0, 23);
            if (m.cond())
            {
                m.lui(v0, 0x3F80);
                m.mtc1(v0, 23);
            }
            PES6_MCALL(0x002DCA30u, 0x002851BCu);
            bool slow = m.r(v0) != 0u;
            if (slow)
            {
                PES6_MCALL(0x008481D0u, 0x002851CCu);
                slow = m.r(v0) != 0u;
            }
            if (slow)
            {
                m.lui(v1, 0x008B);
                m.lb(v1, v1, 5165);
                slow = m.r(v1) == 0u;
            }
            if (slow)
            {
                m.s32(a0, 1);
                PES6_MCALL(0x0084B4C0u, 0x002851ECu);
                m.lui(a1, 0x3F80);
                m.lw(v1, spr, 216);
                m.mtc1(a1, 1);
                m.div_s(0, 1, 0);
                m.lbu(a0, v1, 0);
                m.s32(v1, 3);
                m.mul_s(23, 23, 0);
                if (m.r(a0) == m.r(v1))
                {
                    m.lui(v1, 0x0059);
                    m.lbu(v1, v1, 7756);
                    if (m.r(v1) == 0u)
                    {
                        m.lui(a0, 0x0059);
                        m.lui(v1, 0x0059);
                        m.lbu(a0, a0, 7705);
                        m.sb(a0, v1, 7756); // the feet owner = the first toucher
                    }
                }
            }
            // ---- the state
            m.lw(v1, spr, 216);
            m.lbu(a0, v1, 0);
            const uint32_t st = m.u(a0);
            ++g_stateCalls[std::min<uint32_t>(st, 5u)][g.read<uint32_t>(m.u(spr) + 220u) == 0u ? 0 : 1];
            if (st == 2u)
            {
                m.s32(v1, 2);
                return rolling(g, m);
            }
            m.s32(v1, 3);
            if (st == 3u)
                return atFeet(g, m);
            m.s32(v1, 1);
            if (st == 1u)
            {
                m.lhu(v1, s8, 0);
                return inAir(g, m);
            }
            m.s32(v1, 4);
            if (st == 4u)
            {
                m.lw(v1, spr, 220);
                return placed(g, m);
            }
            // dead (and anything else): speed = 0, vy = 0, y = -28
            m.sw(0, s4, 0);
            m.lui(v1, 0xC1E0);
            m.sw(0, s3, 0);
            m.sw(v1, s2, 0);
            return epilogue(g, m);
        }
    }

    void addBallRewrites()
    {
        // resumable (its callees through the table: floorf, the rotations, the overlay's speed tables), whole RAM
        Rewrite integrate{"Pes6Ball_IntegratePhysics", "ball", 0x00285100u, &ballIntegrate, false, 1500, 200, 1024, 0, {}};
        integrate.wholeRam = true;
        add(integrate);
        std::atexit(reportStates);
        // resumable, whole RAM (the callees: the integration and the overlay's callbacks). A call costs up to ~111k
        // cycles in a match (the callbacks), more than the fast window: checked with PES6_REWRITE_VERIFY_WINDOW=1
        Rewrite update{"Pes6Ball_Update", "ball", 0x00286A60u, &ballUpdate, false, 120000, 8000, 1024, 0, {}};
        update.wholeRam = true;
        add(update);
    }
#undef PES6_CALL
#undef PES6_BACK
#undef PES6_MCALL
}
