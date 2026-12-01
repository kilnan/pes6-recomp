// Phase 4: the player switch (docs/GAME_PLAYERS.md §8, docs/REWRITE.md §27). In game.ovl.
//   0x9983C0  Pes6Player_SwitchByEvent(player a0, reason a1): moves the pad cursors (0x592800 + 0x28*pad, +0x10 = the
//             id under the cursor) on a match event. Outside the network mode 5 path (0x591C09 == 5: 0xB29CB0 and
//             0xB27500(0) may veto it) and only for a player whose action class (+0x16) is not 255, the reason
//             (a1 & 0xFF, < 9) is dispatched by the jump table 0xCAA230 (read from RAM; Declined at entry if the entry
//             is not one of the seven targets the recompiled switch knows):
//   - 4, 1: the player becomes the first of its side pair (0x591E4F + 2*side; 4 first moves the old first to the
//           second slot when the player was the second); then, unless the CPU keeps it (+0x24 == 1, which only
//           rewrites the pair), 0x998290(p) picks the cursor: +0x10 = id, +0xE = 0x5926F0, +0xF = 0x591BE4 >> 2,
//           and 0x592940 + team = the cursor's +2 (the team's cursor chain head);
//   - 8:    the same for any player but ids 1 and 12 (the restart takers);
//   - 5:    the same (the pair only when +0x24 == 1 or no cursor), but for a cursor in mode 2/3 only when the ball is
//           loose (0x591E4C == 0) and 0x9B33A0(p, ball's target x/z) < 0x90001;
//   - 0:    the cursor found by 0x998290 (unless mode 2): +0xD = 1, +0xE = 0, +0xF = 0x591BE4 >> 2;
//   - 2:    +0xD = 2, +0xE = 0;
//   - 3, 6, 7 (default): a full re-assignment. 0x278400(), then the reference point (the player's x/z +0xE0/+0xE8,
//           or the ball's for id 0). For each team (0x592940 + team = the first cursor of its chain, 255 = none):
//           every cursor gets 0x278280(pad) and "free" unless it is a single-player pad (+3 == 0, pad < 8); the
//           team's 11 players (from the record of the first cursor's +0xC % 23 or id 1; the goalkeeper skipped unless
//           set piece 8, reason 7 or the event player is 1/12) are scored, lower = better: active (info+0x2C), class
//           not 255/70/79, not already on a single-player cursor of the team; class 1 -> 16, the feet owner -> 0,
//           else 0x9B33A0(q, x, z) (a distance); plus set-piece terms (1: class 53, 0xBF3FC0 and the side pair's
//           second, the far side by 0x592374 + team; 3: class 26, +0x10 == 0, 0xCB52BA; 6: 0x292F00(+0x10) * 25 <<
//           22; 8: the pair's two -> 0, else s2 = 0x100 + 16*i). The best 8 are kept sorted (ids at sp+280, scores
//           at sp+208; the score array is memset with 0x7FFFFFFF, i.e. all 0xFF bytes = -1). Then the free cursors of
//           the chain (+2 = next) take the sorted ids in order (+0x10). Finally 0x987A80(0/1, 0, x, z) and the side
//           pairs 0x591E4F..52 = 0x591E53..56.
// Written in the style of the players group (Regs, every call through the function table, every backward branch a
// real checkpoint with its delay slot first): each line leaves a register as the original does (REWRITE.md §1, §11).
// The labels are the original's addresses.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

namespace pes6::rewrite
{
    namespace
    {
        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void ze32(int r, uint32_t v) { SET_GPR_ZE32(c, r, v); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
        };
        enum : int
        {
            at = 1, v0 = 2, v1 = 3, a0 = 4, a1 = 5, a2 = 6, a3 = 7, t0 = 8, t1 = 9, t2 = 10,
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

        constexpr uint32_t kReasonTable = 0x00CAA230u;   // u32[9] (game.ovl)
        constexpr uint32_t kFrame = 288u;
        bool reasonTargetKnown(uint32_t t)
        {
            return t == 0x998448u || t == 0x998488u || t == 0x998548u || t == 0x998604u || t == 0x9986FCu ||
                   t == 0x998780u || t == 0x9987CCu;
        }
        inline void setCond(R5900Context *c, bool v) { c->fcr31 = v ? (c->fcr31 | 0x800000u) : (c->fcr31 & ~0x800000u); }

        // =============================================================================================================
        // 0x9983C0 (a0 = the player, a1 = the reason)
        Result switchByEvent(Guest &g)
        {
            R5900Context *c = g.ctx();
            Regs R{c};
            const uint32_t sp = g.sp() - kFrame;
            if (!Guest::isPlainRam(sp, kFrame) || !Guest::isPlainRam(g.reg(4), sizeof(game::MatchPlayer)))
                return Result::Declined;
            {
                const uint32_t reason = g.reg(5) & 0xFFu;
                if (reason < 9u && !reasonTargetKnown(g.read<uint32_t>(kReasonTable + 4u * reason)))
                    return Result::Declined; // (a target the recompiled switch does not know: the original dispatches it)
            }
            auto lbu = [&](uint32_t a) { return uint32_t(g.read<uint8_t>(a)); };
            auto lw = [&](uint32_t a) { return g.read<uint32_t>(a); };
            auto sb = [&](uint32_t a, uint64_t v) { g.write<uint8_t>(a, uint8_t(v)); };
            auto sw = [&](uint32_t a, uint64_t v) { g.write<uint32_t>(a, uint32_t(v)); };
            auto fbits = [&](int f) { uint32_t b; std::memcpy(&b, &c->f[f], 4); return b; };
            auto setF = [&](int f, uint32_t b) { std::memcpy(&c->f[f], &b, 4); };
            auto lwc1 = [&](int f, uint32_t a) { setF(f, lw(a)); };
            auto truncW = [&](int fd, int fs) { setF(fd, uint32_t(ps2::truncToInt(c->f[fs]))); };
            auto mfc1 = [&](int r, int f) { R.s32(r, fbits(f)); };
            // sll/addu/... as the recompiled code: 32-bit results sign-extended (upper 64 bits kept)
            auto addiu = [&](int d, int s, int32_t imm) { R.s32(d, R.u32(s) + uint32_t(imm)); };
            auto addu = [&](int d, int s, int t) { R.s32(d, R.u32(s) + R.u32(t)); };
            auto sll = [&](int d, int s, int n) { R.s32(d, R.u32(s) << n); };
            auto lui = [&](int d, uint32_t imm) { R.s32(d, imm << 16); };
            auto move = [&](int d, int s) { R.u64(d, R(s)); };
            auto li = [&](int d, int32_t imm) { R.s32(d, uint32_t(imm)); };
            auto slti = [&](int d, int s, int32_t imm) { R.u64(d, R.s(s) < int64_t(imm) ? 1u : 0u); };
            auto slt = [&](int d, int s, int t) { R.u64(d, R.s(s) < R.s(t) ? 1u : 0u); };
            // the "x * 25 << 22" of set piece 6, with the dsll32/dsra32 sign extensions
            auto times25 = [&]() {
                R.u64(v1, uint64_t(int64_t(R(v0) << 32) >> 32)); // dsll32 v1,v0,0 / dsra32 v1,v1,0
                R.u64(v0, R(v1) << 2);
                R.u64(v1, R(v0) + R(v1));
                R.u64(v0, R(v1) << 2);
                R.u64(v0, R(v1) + R(v0));
                R.u64(v0, R(v0) << 22);
                R.u64(v0, uint64_t(int64_t(R(v0) << 32) >> 32)); // dsll32 v0,v0,0 / dsra32 v0,v0,0
            };
            const uint32_t p = g.reg(4);

            // ---------------------------------------------------------------------------------------- the prologue
            R.s32(spr, sp);
            lui(v1, 0x59);
            g.write64(sp + 160, g.reg64(ra));
            g.write128(sp + 144, g.reg128(s8));
            g.write128(sp + 128, g.reg128(s7));
            g.write128(sp + 112, g.reg128(s6));
            g.write128(sp + 96, g.reg128(s5));
            g.write128(sp + 80, g.reg128(s4));
            g.write128(sp + 64, g.reg128(s3));
            g.write128(sp + 48, g.reg128(s2));
            g.write128(sp + 32, g.reg128(s1));
            g.write128(sp + 16, g.reg128(s0));
            sw(sp + 4, fbits(21));
            move(s0, a0);
            sw(sp + 0, fbits(20));
            R.ze32(a0, lbu(0x591C09u));
            li(v1, 5);
            move(s1, a1); // (delay slot)
            if (R(a0) == R(v1))
                goto L998d48; // the network mode: 0xB29CB0, 0xB27500 may veto
        L99840c:
            R.ze32(a0, lbu(p + 22)); // the action class
            li(v1, 255);
            if (R(a0) == R(v1))
                goto L999110;
            R.u64(v1, R(s1) & 0xFFu);
            R.u64(at, R(v1) < 9u ? 1u : 0u);
            sw(sp + 176, R(v1)); // (delay slot) the reason
            if (R(at) == 0u)
                goto L999110;
            lui(a0, 0xCB);
            sll(v1, v1, 2);
            addiu(a0, a0, -24016);
            addu(v1, v1, a0);
            R.s32(v1, lw(R.u32(v1)));
            switch (R.u32(v1)) // jr v1: the jump table 0xCAA230
            {
            case 0x998448u:
                goto L998448;
            case 0x998488u:
                goto L998488;
            case 0x998548u:
                goto L998548;
            case 0x998604u:
                goto L998604;
            case 0x9986FCu:
                goto L9986fc;
            case 0x998780u:
                goto L998780;
            default:
                goto L9987cc;
            }

            // ---------------------------------------------------------------------- reason 4: first of the side pair
        L998448:
            R.ze32(a0, lbu(p + 19)); // the side
            lui(v1, 0x59);
            addiu(v1, v1, 7760); // 0x591E50: the pair's second
            R.ze32(v0, lbu(p + 0));
            sll(a1, a0, 1);
            addu(a0, v1, a1);
            R.ze32(v1, lbu(R.u32(a0)));
            if (R(v1) == R(v0))
                goto L998d74; // it was the second: the old first moves there
        L99846c:
            R.ze32(v1, lbu(p + 19));
            lui(v0, 0x59);
            R.ze32(a0, lbu(p + 0));
            addiu(v0, v0, 7759);
            sll(v1, v1, 1);
            addu(v0, v0, v1);
            sb(R.u32(v0), R(a0));
            // ------------------------------------------------------------------ reason 1 (enters here)
        L998488:
            R.ze32(v1, lbu(p + 19));
            lui(a0, 0x59);
            R.ze32(a1, lbu(p + 0));
            addiu(a0, a0, 7759);
            li(v0, 1);
            sll(v1, v1, 1);
            addu(v1, a0, v1);
            sb(R.u32(v1), R(a1));
            R.ze32(v1, lbu(p + 36));
            if (R(v1) == R(v0))
                goto L998d8c;
        L9984b4:
            move(a0, s0); // (delay slot)
            PES6_CALL(0x00998290u, 0x009984B4u);
            R.u64(a0, R(v0) & 0xFFu);
            li(v1, 255);
            if (R(a0) == R(v1))
                goto L999110;
            // the cursor takes the player (shared with reason 8)
            sll(v1, a0, 2);
            R.ze32(t1, lbu(p + 0));
            addu(v1, v1, a0);
            sll(t2, v1, 3);
            lui(a0, 0x59);
            lui(v1, 0x59);
            addiu(a0, a0, 10256);
            R.ze32(t0, lbu(0x5926F0u));
            addu(a1, a0, t2);
            lui(a0, 0x59);
            addiu(a0, a0, 10254);
            sb(R.u32(a1), R(t1)); // cursor +0x10 = the id
            addu(a3, a0, t2);
            lui(v1, 0x59);
            sb(R.u32(a3), R(t0)); // +0xE
            R.ze32(a2, lbu(0x591BE4u));
            lui(v1, 0x59);
            R.s32(a2, R.u32(a2) >> 2);
            addiu(v1, v1, 10255);
            addu(a1, v1, t2);
            lui(v1, 0x59);
            sb(R.u32(a1), R(a2)); // +0xF
            addiu(v1, v1, 10242);
            addu(a0, v1, t2);
            R.ze32(a1, lbu(R.u32(a0))); // +2
            lui(v1, 0x59);
            addiu(v1, v1, 10560);
            R.ze32(a0, lbu(p + 18)); // the team
            addu(v1, v1, a0);
            sb(R.u32(v1), R(a1)); // (delay slot) 0x592940 + team
            goto L999110;

            // ------------------------------------------------------------------ reason 8: not the restart takers
        L998548:
            R.ze32(a1, lbu(p + 0));
            li(a0, 1);
            if (R(a1) == R(a0))
                goto L999110;
            li(v1, 12);
            if (R(a1) == R(v1))
                goto L999110;
            R.ze32(v0, lbu(p + 36));
            if (R(v0) == R(a0))
                goto L998da4;
        L998570:
            move(a0, s0); // (delay slot)
            PES6_CALL(0x00998290u, 0x00998570u);
            R.u64(a0, R(v0) & 0xFFu);
            li(v1, 255);
            if (R(a0) == R(v1))
                goto L999110;
            sll(v1, a0, 2);
            R.ze32(t1, lbu(p + 0));
            addu(v1, v1, a0);
            sll(t2, v1, 3);
            lui(a0, 0x59);
            lui(v1, 0x59);
            addiu(a0, a0, 10256);
            R.ze32(t0, lbu(0x5926F0u));
            addu(a1, a0, t2);
            lui(a0, 0x59);
            addiu(a0, a0, 10254);
            sb(R.u32(a1), R(t1));
            addu(a3, a0, t2);
            lui(v1, 0x59);
            sb(R.u32(a3), R(t0));
            R.ze32(a2, lbu(0x591BE4u));
            lui(v1, 0x59);
            R.s32(a2, R.u32(a2) >> 2);
            addiu(v1, v1, 10255);
            addu(a1, v1, t2);
            lui(v1, 0x59);
            sb(R.u32(a1), R(a2));
            addiu(v1, v1, 10242);
            addu(a0, v1, t2);
            R.ze32(a1, lbu(R.u32(a0)));
            lui(v1, 0x59);
            addiu(v1, v1, 10560);
            R.ze32(a0, lbu(p + 18));
            addu(v1, v1, a0);
            sb(R.u32(v1), R(a1));
            goto L999110;

            // ------------------------------------------------------------------ reason 5
        L998604:
            R.ze32(v1, lbu(p + 36));
            li(v0, 1);
            if (R(v1) == R(v0))
                goto L998dc0;
        L998614:
            move(a0, s0); // (delay slot)
            PES6_CALL(0x00998290u, 0x00998614u);
            R.u64(a1, R(v0) & 0xFFu);
            li(v1, 255);
            if (R(a1) == R(v1))
                goto L998de0;
            sll(a0, a1, 2);
            lui(v1, 0x59);
            addu(a0, a0, a1);
            addiu(v1, v1, 10243);
            sll(s1, a0, 3);
            addu(v1, v1, s1);
            R.ze32(v1, lbu(R.u32(v1))); // the cursor's mode
            addiu(v1, v1, -2);
            R.u64(at, R(v1) < 2u ? 1u : 0u);
            if (R(at) == 0u)
                goto L9986b0;
            // modes 2/3: only with the ball loose and the player close to the ball's target
            lui(v1, 0x59);
            R.ze32(v1, lbu(0x591E4Cu));
            if (R(v1) != 0u)
                goto L999110;
            lui(v0, 0x59);
            R.s32(v1, lw(R.u32(gp) - 32252u)); // the ball
            R.ze32(v0, lbu(0x5926E4u));
            sll(v0, v0, 2);
            addu(v0, v0, v1);
            lwc1(1, R.u32(v0) + 1148);
            lwc1(0, R.u32(v0) + 2940);
            truncW(1, 1);
            truncW(0, 0);
            mfc1(a1, 1);
            mfc1(a2, 0);
            move(a0, s0); // (delay slot)
            PES6_CALL(0x009B33A0u, 0x00998694u);
            lui(at, 0x9);
            R.u64(at, R(at) | 1u);
            R.u64(at, R(v0) < R(at) ? 1u : 0u);
            if (R(at) == 0u)
                goto L999110;
        L9986b0:
            lui(v1, 0x59);
            R.ze32(t0, lbu(p + 0));
            addiu(v1, v1, 10256);
            addu(a3, v1, s1);
            lui(v1, 0x59);
            R.ze32(a2, lbu(0x5926F0u));
            sb(R.u32(a3), R(t0));
            lui(v1, 0x59);
            addiu(v1, v1, 10254);
            addu(a1, v1, s1);
            lui(v1, 0x59);
            sb(R.u32(a1), R(a2));
            R.ze32(a0, lbu(0x591BE4u));
            lui(v1, 0x59);
            R.s32(a0, R.u32(a0) >> 2);
            addiu(v1, v1, 10255);
            addu(v1, v1, s1);
            sb(R.u32(v1), R(a0)); // (delay slot)
            goto L999110;

            // ------------------------------------------------------------------ reason 0
        L9986fc:
            move(a0, s0); // (delay slot)
            PES6_CALL(0x00998290u, 0x009986FCu);
            R.u64(a1, R(v0) & 0xFFu);
            li(v1, 255);
            if (R(a1) == R(v1))
                goto L999110;
            sll(v1, a1, 2);
            lui(a0, 0x59);
            addu(a1, v1, a1);
            addiu(a0, a0, 10243);
            sll(a2, a1, 3);
            li(v1, 2);
            addu(a0, a0, a2);
            R.ze32(a0, lbu(R.u32(a0)));
            if (R(a0) == R(v1))
                goto L999110;
            lui(v1, 0x59);
            li(a1, 1);
            addiu(v1, v1, 10253);
            addu(a0, v1, a2);
            lui(v1, 0x59);
            sb(R.u32(a0), R(a1)); // +0xD = 1
            addiu(v1, v1, 10254);
            addu(v1, v1, a2);
            sb(R.u32(v1), 0); // +0xE = 0
            lui(v1, 0x59);
            R.ze32(a0, lbu(0x591BE4u));
            lui(v1, 0x59);
            R.s32(a0, R.u32(a0) >> 2);
            addiu(v1, v1, 10255);
            addu(v1, v1, a2);
            sb(R.u32(v1), R(a0)); // (delay slot) +0xF
            goto L999110;

            // ------------------------------------------------------------------ reason 2
        L998780:
            move(a0, s0); // (delay slot)
            PES6_CALL(0x00998290u, 0x00998780u);
            R.u64(a0, R(v0) & 0xFFu);
            li(v1, 255);
            if (R(a0) == R(v1))
                goto L999110;
            sll(v1, a0, 2);
            li(a1, 2);
            addu(v1, v1, a0);
            lui(a0, 0x59);
            sll(a2, v1, 3);
            addiu(a0, a0, 10253);
            lui(v1, 0x59);
            addiu(v1, v1, 10254);
            addu(a0, a0, a2);
            addu(v1, v1, a2);
            sb(R.u32(a0), R(a1)); // +0xD = 2
            sb(R.u32(v1), 0);     // (delay slot) +0xE = 0
            goto L999110;

            // ------------------------------------------------------------------ reasons 3, 6, 7: re-assign all
        L9987cc:
            PES6_CALL(0x00278400u, 0x009987CCu);
            R.ze32(v0, lbu(p + 0));
            if (R(v0) == 0u)
                goto L998e00; // id 0: the ball's position
            lwc1(21, p + 224);
            lwc1(20, p + 232);
        L9987e8:
            truncW(0, 20);
            lui(s6, 0x59);
            R.u64(s3, 0);
            addiu(s6, s6, 10240);
            mfc1(s8, 0); // z
            truncW(0, 21);
            mfc1(v0, 0); // x
            sw(sp + 192, R(v0));
        L99880c: // for each team (s3), s6 = 0x592800 + s3
            R.ze32(s7, lbu(R.u32(s6) + 320)); // 0x592940 + team: the first cursor of the chain
            li(v0, 255);
            if (R(s7) == R(v0))
                goto L998cc8;
            addiu(a0, spr, 240);
            R.u64(a1, 0);
            li(a2, 32); // (delay slot)
            PES6_CALL(0x001C48E8u, 0x00998824u);
            addiu(a0, spr, 280);
            li(a1, 255);
            li(a2, 8);
            PES6_CALL(0x001C48E8u, 0x00998834u);
            lui(v0, 0x7FFF);
            addiu(a0, spr, 208);
            R.u64(a1, R(v0) | 0xFFFFu);
            li(a2, 32);
            PES6_CALL(0x001C48E8u, 0x00998848u);
            addiu(a0, spr, 272);
            li(a1, 1);
            li(a2, 8);
            PES6_CALL(0x001C48E8u, 0x00998858u);
            lui(s2, 0x59);
            R.u64(s4, 0);
            addiu(s2, s2, 10240);
            addiu(s1, spr, 272);
        L998870: // the 8 cursors: 0x278280(pad); single-player pads (+3 == 0, pad < 8) are not free
            R.ze32(v0, lbu(R.u32(s2) + 3));
            if (R(v0) != 0u)
                goto L998898;
            R.ze32(v0, lbu(R.u32(s2) + 0));
            slti(at, v0, 8);
            if (R(at) == 0u)
                goto L998898;
            R.u64(a0, R(s4) & 0xFFu); // (delay slot)
            PES6_CALL(0x00278280u, 0x0099888Cu);
            sb(R.u32(s1), 0);
        L998898:
            addiu(s4, s4, 1);
            slti(v0, s4, 8);
            addiu(s2, s2, 40);
            addiu(s1, s1, 1); // (delay slot)
            if (R(v0) != 0u)
            {
                PES6_BACK(0x009988A4u, 0x00998870u);
                goto L998870;
            }
            R.u64(a1, R(s7) & 0xFFu);
            lui(v1, 0x59);
            sll(a0, a1, 2);
            addiu(v1, v1, 10240);
            addu(a0, a0, a1);
            li(v0, 255);
            sll(a0, a0, 3);
            addu(a0, v1, a0);
            R.ze32(v1, lbu(R.u32(a0) + 2));
            sb(R.u32(s6) + 320, R(v1)); // the chain head moves to the next cursor
            R.ze32(v1, lbu(R.u32(a0) + 12));
            if (R(v1) == R(v0))
                goto L9988f4;
            li(v0, 23);
            {
                const int32_t d = int32_t(R.u32(v0)), n = int32_t(R.u32(v1)); // div zero,v1,v0 (d = 23)
                c->lo = uint64_t(int64_t(n / d));
                c->hi = uint64_t(int64_t(n % d));
            }
            R.u64(v1, c->hi); // (delay slot) mfhi
            goto L9988f8;
        L9988f4:
            li(v1, 1);
        L9988f8:
            sll(v0, v1, 3);
            lui(a0, 0x59);
            addu(v1, v0, v1);
            addiu(a0, a0, -6736); // 0x58E5B0: the match players
            sll(a1, v1, 6);
            lui(v0, 0x59);
            R.ze32(v1, lbu(0x591F24u)); // the set piece
            li(v0, 8);
            addu(s5, a0, a1); // (delay slot)
            if (R(v1) == R(v0))
                goto L998954;
            R.s32(v0, lw(sp + 176));
            li(v1, 7);
            if (R(v0) == R(v1))
                goto L998954;
            R.ze32(v1, lbu(p + 0));
            li(s1, 1);
            if (R(v1) == R(s1))
                goto L998954;
            li(v0, 12);
            if (R(v1) == R(v0))
                goto L998954;
            addiu(s5, s5, 576); // (delay slot) the goalkeeper skipped
            goto L998958;
        L998954:
            R.u64(s1, 0);
        L998958:
            slti(at, s1, 11);
            if (R(at) == 0u)
                goto L999078;
            sll(v0, s1, 4);
            addiu(s2, v0, 256);
        L99896c: // for each candidate s5 (s1 < 11); s2 = 0x100 + 16*s1
            R.s32(v0, lw(R.u32(s5) + 4));
            R.ze32(v0, lbu(R.u32(v0) + 44));
            if (R(v0) == 0u)
                goto L999060; // not active
            R.ze32(a0, lbu(R.u32(s5) + 22));
            li(v0, 255);
            if (R(a0) == R(v0))
                goto L999060;
            li(v0, 70);
            if (R(a0) == R(v0))
                goto L999060;
            li(v0, 79);
            if (R(a0) == R(v0))
                goto L999060;
            R.ze32(v1, lbu(R.u32(s5) + 0));
            lui(a1, 0x59);
            R.u64(a2, 0);
            R.u64(a3, 0);
            addiu(a1, a1, 10240);
        L9989b8: // already under a single-player cursor?
            R.ze32(v0, lbu(R.u32(a1) + 16));
            if (R(v1) != R(v0))
                goto L9989e8;
            R.ze32(v0, lbu(R.u32(a1) + 3));
            if (R(v0) != 0u)
                goto L9989e8;
            R.ze32(v0, lbu(R.u32(a1) + 0));
            slti(at, v0, 8);
            if (R(at) == 0u)
                goto L9989e8;
            R.u64(a2, 1); // (delay slot) daddiu a2,zero,1
            goto L9989f8;
        L9989e8:
            addiu(a3, a3, 1);
            slti(v0, a3, 8);
            addiu(a1, a1, 40); // (delay slot)
            if (R(v0) != 0u)
            {
                PES6_BACK(0x009989F0u, 0x009989B8u);
                goto L9989b8;
            }
        L9989f8:
            if (R(a2) != 0u)
                goto L999060;
            li(v0, 1);
            if (R(a0) == R(v0))
            {
                li(s4, 16); // (delay slot) class 1
                goto L998a38;
            }
            lui(v0, 0x59);
            R.ze32(v0, lbu(0x591E4Cu));
            if (R(v1) != R(v0))
                goto L998e10; // the distance
            R.u64(s4, 0); // the feet owner
        L998a38: // the set-piece terms
            lui(v0, 0x59);
            R.ze32(v1, lbu(0x591F24u));
            li(a0, 1);
            if (R(v1) == R(a0))
                goto L998bd0;
            li(v0, 3);
            if (R(v1) == R(v0))
                goto L998b40;
            li(v0, 6);
            if (R(v1) == R(v0))
                goto L998aa8;
            li(v0, 8);
            if (R(v1) == R(v0))
                goto L998a78;
            goto L998c80;
        L998a78: // set piece 8
            lui(v0, 0x59);
            R.ze32(v1, lbu(R.u32(s5) + 0));
            R.ze32(v0, lbu(0x591E4Du));
            if (R(v1) == R(v0))
                goto L998e28;
            lui(v0, 0x59);
            R.ze32(v0, lbu(0x591E4Eu));
            if (R(v1) == R(v0))
                goto L998e28;
            move(s4, s2); // (delay slot)
            goto L998c80;
        L998aa8: // set piece 6
            R.ze32(v1, lbu(R.u32(s5) + 18));
            lui(v0, 0x59);
            addiu(v0, v0, 7680);
            addu(v0, v0, v1);
            R.ze32(v0, lbu(R.u32(v0) + 1396));
            if (R(v0) != R(a0))
                goto L998b08;
            R.ze32(a0, lbu(R.u32(s5) + 16)); // (delay slot)
            PES6_CALL(0x00292F00u, 0x00998AC4u);
            R.u64(v1, R(v0) & 0xFFu);
            li(v0, 3);
            R.s32(v0, R.u32(v0) - R.u32(v1));
            times25();
            addu(s4, s4, v0); // (delay slot)
            goto L998c80;
        L998b08:
            R.ze32(a0, lbu(R.u32(s5) + 16)); // (delay slot)
            PES6_CALL(0x00292F00u, 0x00998B08u);
            R.u64(v0, R(v0) & 0xFFu);
            times25();
            addu(s4, s4, v0); // (delay slot)
            goto L998c80;
        L998b40: // set piece 3
            R.ze32(v1, lbu(R.u32(s5) + 18));
            lui(v0, 0x59);
            addiu(v0, v0, 7680);
            addu(v0, v0, v1);
            R.ze32(v0, lbu(R.u32(v0) + 1396));
            if (R(v0) != R(a0))
                goto L998c80;
            R.ze32(v1, lbu(R.u32(s5) + 22));
            li(v0, 26);
            if (R(v1) == R(v0))
            {
                lui(v0, 0x100);
                addu(s4, s4, v0); // (delay slot)
                goto L998c80;
            }
            R.ze32(v0, lbu(R.u32(s5) + 16));
            if (R(v0) == 0u)
            {
                lui(v0, 0x100);
                addu(s4, s4, v0);
            }
            lui(v0, 0xCB);
            R.ze32(v0, lbu(0xCB52BAu));
            if (R(v0) == 0u)
                goto L998c80;
            R.ze32(v1, lbu(R.u32(s5) + 0));
            R.u64(v0, R(v0) & 0xFFu);
            if (R(v1) != R(v0))
                goto L998c80;
            lui(v0, 0x100);
            addu(s4, s4, v0); // (delay slot)
            goto L998c80;
        L998bd0: // set piece 1
            lui(v0, 0x59);
            R.ze32(v1, lbu(R.u32(s5) + 0));
            R.ze32(v0, lbu(0x591E4Du));
            if (R(v1) == R(v0))
                goto L998c80;
            R.ze32(v1, lbu(R.u32(s5) + 22));
            li(v0, 53);
            if (R(v1) == R(v0))
            {
                lui(v0, 0x100);
                addu(s4, s4, v0);
            }
            PES6_CALL(0x00BF3FC0u, 0x00998C00u);
            if (R(v0) != 0u)
            {
                lui(v0, 0x59);
                R.ze32(v1, lbu(R.u32(s5) + 0));
                R.ze32(v0, lbu(0x591E4Eu));
                if (R(v1) == R(v0))
                {
                    lui(v0, 0x900);
                    addu(s4, s4, v0);
                }
            }
            R.ze32(v1, lbu(R.u32(s5) + 18));
            lui(v0, 0x59);
            addiu(v0, v0, 7680);
            addu(v0, v0, v1);
            R.ze32(v0, lbu(R.u32(v0) + 1396));
            if (R(v0) != 0u)
                goto L998c80;
            R.s32(v0, uint32_t(int32_t(g.read<int16_t>(p + 20))));
            lwc1(1, p + 224);
            lwc1(0, R.u32(s5) + 224);
            setF(2, R.u32(v0)); // mtc1
            c->f[2] = ps2::fromInt(int32_t(fbits(2)));
            c->f[1] = ps2::mul(c->f[2], c->f[1]);
            c->f[0] = ps2::mul(c->f[2], c->f[0]);
            setCond(c, c->f[1] <= c->f[0]); // c.le.s
            if (c->fcr31 & 0x800000u)
                goto L998c80;
            lui(v0, 0x100);
            addu(s4, s4, v0);
        L998c80: // insert (s4, id) into the best 8, sorted by score
            R.u64(v0, 0);
            addiu(a2, spr, 280);
            addiu(a1, spr, 208);
            li(a0, 255);
        L998c90:
            R.ze32(v1, lbu(R.u32(a2)));
            if (R(v1) == R(a0))
                goto L998e30;
            R.s32(v1, lw(R.u32(a1)));
            slt(at, s4, v1);
            if (R(at) != 0u)
                goto L998e30;
            addiu(v0, v0, 1);
            addiu(a2, a2, 1);
            slti(v1, v0, 8);
            addiu(a1, a1, 4); // (delay slot)
            if (R(v1) != 0u)
            {
                PES6_BACK(0x00998CB8u, 0x00998C90u);
                goto L998c90;
            }
            goto L999060;
        L999060:
            addiu(s1, s1, 1);
            slti(v0, s1, 11);
            addiu(s2, s2, 16);
            addiu(s5, s5, 576); // (delay slot)
            if (R(v0) != 0u)
            {
                PES6_BACK(0x0099906Cu, 0x0099896Cu);
                goto L99896c;
            }
        L999078: // the free cursors of the chain take the sorted ids
            R.u64(v0, 0);
            addiu(v1, spr, 280);
            lui(a2, 0x59);
            li(a3, 1);
            addiu(a2, a2, 10240);
        L99908c:
            R.u64(t1, R(s7) & 0xFFu);
            sll(a1, t1, 2);
            addu(a0, a1, spr);
            addiu(t0, a0, 240);
            R.s32(a0, lw(R.u32(t0)));
            if (R(a0) != 0u)
            {
                PES6_BACK(0x009990A0u, 0x00998CC8u); // a cursor seen twice: the chain is done
                goto L998cc8;
            }
            addu(a0, t1, spr);
            R.ze32(a0, lbu(R.u32(a0) + 272));
            if (R(a0) != 0u)
                goto L9990f0;
        L9990b8:
            sll(a1, t1, 2);
            addu(a1, a1, t1);
            slti(a0, v0, 8);
            sll(a1, a1, 3);
            addu(a1, a2, a1);
            R.ze32(s7, lbu(R.u32(a1) + 2)); // the next cursor
            sw(R.u32(t0), R(a3));           // (delay slot) seen
            if (R(a0) != 0u)
            {
                PES6_BACK(0x009990D0u, 0x0099908Cu);
                goto L99908c;
            }
            PES6_BACK(0x009990D8u, 0x00998CC8u);
            goto L998cc8;
        L9990f0:
            addu(a0, a1, t1);
            R.ze32(a1, lbu(R.u32(v1)));
            sll(a0, a0, 3);
            addu(a0, a2, a0);
            addiu(v0, v0, 1);
            sb(R.u32(a0) + 16, R(a1)); // cursor +0x10 = the next best id
            addiu(v1, v1, 1);          // (delay slot)
            PES6_BACK(0x00999108u, 0x009990B8u);
            goto L9990b8;
        L998cc8:
            addiu(s3, s3, 1);
            slti(v0, s3, 2);
            addiu(s6, s6, 1); // (delay slot)
            if (R(v0) != 0u)
            {
                PES6_BACK(0x00998CD0u, 0x0099880Cu);
                goto L99880c;
            }
            // both teams: 0x987A80(team, 0, x, z), the side pairs from 0x591E53..56
            R.u64(a0, 0);
            R.u64(a1, 0);
            c->f[12] = c->f[21];
            c->f[13] = c->f[20]; // (delay slot)
            PES6_CALL(0x00987A80u, 0x00998CE4u);
            lui(v0, 0x59);
            lui(v1, 0x59);
            R.ze32(a3, lbu(0x591E53u));
            c->f[12] = c->f[21];
            c->f[13] = c->f[20];
            li(a0, 1);
            R.u64(a1, 0);
            lui(v0, 0x59);
            sb(0x591E4Fu, R(a3));
            R.ze32(a2, lbu(0x591E54u));
            lui(v0, 0x59);
            sb(0x591E50u, R(a2)); // (delay slot)
            PES6_CALL(0x00987A80u, 0x00998D18u);
            lui(v1, 0x59);
            lui(a0, 0x59);
            R.ze32(a2, lbu(0x591E55u));
            lui(v1, 0x59);
            sb(0x591E51u, R(a2));
            R.ze32(a1, lbu(0x591E56u));
            lui(v1, 0x59);
            sb(0x591E52u, R(a1));
            goto L999110;

            // ------------------------------------------------------------------ the out-of-line blocks
        L998d48: // network mode 5
            PES6_CALL(0x00B29CB0u, 0x00998D48u);
            if (R(v0) == 0u)
            {
                PES6_BACK(0x00998D50u, 0x0099840Cu);
                goto L99840c;
            }
            R.u64(a0, 0); // (delay slot)
            PES6_CALL(0x00B27500u, 0x00998D58u);
            li(v1, 1);
            if (R(v0) != R(v1))
            {
                PES6_BACK(0x00998D64u, 0x0099840Cu);
                goto L99840c;
            }
            goto L999110;
        L998d74:
            lui(v0, 0x59);
            addiu(v0, v0, 7759);
            addu(v0, v0, a1);
            R.ze32(v0, lbu(R.u32(v0)));
            sb(R.u32(a0), R(v0)); // (delay slot) second = the old first
            PES6_BACK(0x00998D84u, 0x0099846Cu);
            goto L99846c;
        L998d8c:
            R.ze32(v0, lbu(p + 19));
            R.ze32(v1, lbu(p + 0));
            sll(v0, v0, 1);
            addu(v0, a0, v0);
            sb(R.u32(v0), R(v1)); // (delay slot)
            PES6_BACK(0x00998D9Cu, 0x009984B4u);
            goto L9984b4;
        L998da4:
            R.ze32(v1, lbu(p + 19));
            lui(v0, 0x59);
            addiu(v0, v0, 7759);
            sll(v1, v1, 1);
            addu(v0, v0, v1);
            sb(R.u32(v0), R(a1)); // (delay slot)
            PES6_BACK(0x00998DB8u, 0x00998570u);
            goto L998570;
        L998dc0:
            R.ze32(v1, lbu(p + 19));
            lui(v0, 0x59);
            R.ze32(a0, lbu(p + 0));
            addiu(v0, v0, 7759);
            sll(v1, v1, 1);
            addu(v0, v0, v1);
            sb(R.u32(v0), R(a0)); // (delay slot)
            PES6_BACK(0x00998DD8u, 0x00998614u);
            goto L998614;
        L998de0:
            R.ze32(a0, lbu(p + 19));
            lui(v1, 0x59);
            R.ze32(a1, lbu(p + 0));
            addiu(v1, v1, 7759);
            sll(a0, a0, 1);
            addu(v1, v1, a0);
            sb(R.u32(v1), R(a1)); // (delay slot)
            PES6_BACK(0x00998DF8u, 0x00998D40u); // (b 0x998D40, backward: then b 0x999110)
            goto L999110;
        L998e00:
            R.s32(v0, lw(R.u32(gp) - 32252u)); // the ball
            lwc1(20, R.u32(v0) + 24);
            lwc1(21, R.u32(v0) + 16); // (delay slot)
            PES6_BACK(0x00998E08u, 0x009987E8u);
            goto L9987e8;
        L998e10:
            R.s32(a1, lw(sp + 192));
            move(a0, s5);
            move(a2, s8); // (delay slot)
            PES6_CALL(0x009B33A0u, 0x00998E18u);
            move(s4, v0); // (delay slot)
            PES6_BACK(0x00998E20u, 0x00998A38u);
            goto L998a38;
        L998e28:
            R.u64(s4, 0); // (delay slot)
            PES6_BACK(0x00998E28u, 0x00998C80u);
            goto L998c80;
        L998e30: // insert at v0: shift the tail one place down
            slti(at, v0, 7);
            li(a1, 7); // (delay slot)
            if (R(at) == 0u)
                goto L999048;
            R.s32(a0, R.u32(a1) - R.u32(v0));
            slti(at, a0, 9);
            addiu(v1, v0, 8); // (delay slot)
            // (at == 0 would go to 0x998E4C, the unrolled shift for more than 8 places: unreachable, 0 <= v0 < 7)
            slt(at, v0, a1);
            if (R(at) == 0u)
                goto L999048;
            sll(v1, a1, 2);
            addu(a0, a1, spr);
            addu(v1, v1, spr);
            addiu(a3, a0, 280);
            addiu(a2, v1, 208);
        L999020:
            R.ze32(a0, lbu(R.u32(a3) - 1));
            R.s32(v1, lw(R.u32(a2) - 4));
            addiu(a1, a1, -1);
            slt(at, v0, a1);
            sb(R.u32(a3), R(a0));
            sw(R.u32(a2), R(v1));
            addiu(a3, a3, -1);
            addiu(a2, a2, -4); // (delay slot)
            if (R(at) != 0u)
            {
                PES6_BACK(0x0099903Cu, 0x00999020u);
                goto L999020;
            }
        L999048:
            R.ze32(a0, lbu(R.u32(s5) + 0));
            addu(v1, v0, spr);
            sll(v0, v0, 2);
            addu(v0, v0, spr);
            sw(R.u32(v0) + 208, R(s4));
            sb(R.u32(v1) + 280, R(a0));
            goto L999060;

            // ---------------------------------------------------------------------------------------- the epilogue
        L999110:
            R.u64(ra, g.read<uint64_t>(sp + 160));
            SET_GPR_VEC(c, s8, g.read<__m128i>(sp + 144));
            lwc1(21, sp + 4);
            SET_GPR_VEC(c, s7, g.read<__m128i>(sp + 128));
            lwc1(20, sp + 0);
            SET_GPR_VEC(c, s6, g.read<__m128i>(sp + 112));
            SET_GPR_VEC(c, s5, g.read<__m128i>(sp + 96));
            SET_GPR_VEC(c, s4, g.read<__m128i>(sp + 80));
            SET_GPR_VEC(c, s3, g.read<__m128i>(sp + 64));
            SET_GPR_VEC(c, s2, g.read<__m128i>(sp + 48));
            SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 32));
            SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 16));
            R.s32(spr, sp + kFrame);
            c->branch_pc = 0x00999140u; // (its jr ra)
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }
#undef PES6_CALL
#undef PES6_BACK
    }

    void addSwitchRewrites()
    {
        // resumable, whole RAM (its callees: 0x998290, the distance 0x9B33A0, the cursor reset 0x278280, 0x987A80...)
        Rewrite sw{"Pes6Player_SwitchByEvent", "switch", 0x009983C0u, &switchByEvent, false, 400000, 20000, 1024, 0, {}};
        sw.image = "game";
        sw.wholeRam = true;
        add(sw);
    }
}
