// Phase 4, the 2D lists (docs/GAME_2D.md, docs/REWRITE.md §17): the PrimList elements' setters in the main ELF that the
// HUD calls all the time, and the HUD's element wrappers in game.ovl (element id -> element from the table 0xCCCE4C).
//
// A PrimElement (288 bytes, GAME_2D.md): +0x10 offset (x, y, z, w), +0x20..+0x5F the 4 corners (x, y, 0, 0 each),
// +0xA0 RGBA per vertex (alpha at +0xA3/+0xA7/+0xAB/+0xAF), +0x11C visible, +0x11E dirty bits (1 = geometry, 2 = colour).
// The setters compare before writing (so an unchanged element is not marked dirty); their compare chains branch
// backwards, so the backward branches are checkpoints here too (resumable, REWRITE.md §2.1).
#include "ps2_math.h"
#include "rewrite.h"

#include "ps2_runtime_macros.h"

namespace pes6::rewrite
{
    namespace
    {
        using namespace ps2;

        // registers as the original leaves them (as in game_hud.cpp)
        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            void vec(int r, __m128i v) { SET_GPR_VEC(c, r, v); }
        };
        enum : int
        {
            at = 1, v0 = 2, v1 = 3, a0 = 4, a1 = 5, a2 = 6, a3 = 7, t0 = 8, s0 = 16, spr = 29, ra = 31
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

        constexpr uint32_t kElemOffset = 0x10u, kElemCorners = 0x20u, kElemVisible = 0x11Cu, kElemDirty = 0x11Eu;
        constexpr uint32_t kElemAlpha = 0xA3u;

        inline void setCond(R5900Context *c, bool v) { c->fcr31 = v ? (c->fcr31 | 0x800000u) : (c->fcr31 & ~0x800000u); }
        inline __m128i read128(const Guest &g, uint32_t a) { return g.read<__m128i>(a & ~0xFu); }

        // =============================================================================================================
        // 0x1EF900 PrimElement_SetVisible(e, on): +0x11C = on (nothing if e is null)
        Result elemSetVisible(Guest &g)
        {
            const uint32_t e = g.reg(a0);
            if (e != 0u)
            {
                if (!Guest::isPlainRam(e + kElemVisible, 1))
                    return Result::Declined;
                g.write<uint8_t>(e + kElemVisible, uint8_t(g.reg(a1)));
            }
            g.ret();
            return Result::Done;
        }

        // 0x1EEDA0 PrimElement_SetAlpha(e, a): the 4 vertices' alpha, dirty bit 2; nothing when unchanged
        Result elemSetAlpha(Guest &g)
        {
            R5900Context *c = g.ctx();
            Regs R{c};
            const uint32_t e = g.reg(a0);
            if (e != 0u)
            {
                if (!Guest::isPlainRam(e, 0x120u))
                    return Result::Declined;
                R.u64(a2, g.read<uint8_t>(e + kElemAlpha));
                R.u64(v1, R(a1) & 0xFFu);
                if (R(a2) != R(v1))
                {
                    const uint8_t alpha = uint8_t(R(a1));
                    for (uint32_t v = 0; v < 4; ++v)
                        g.write<uint8_t>(e + kElemAlpha + 4u * v, alpha);
                    R.u64(v1, g.read<uint8_t>(e + kElemDirty));
                    R.u64(v1, R(v1) | 2u);
                    g.write<uint8_t>(e + kElemDirty, uint8_t(R(v1)));
                }
            }
            g.ret();
            return Result::Done;
        }

        // 0x1EE5D0 PrimElement_GetOffset(e, out): out = e+0x10 (16 bytes)
        Result elemGetOffset(Guest &g)
        {
            R5900Context *c = g.ctx();
            Regs R{c};
            const uint32_t e = g.reg(a0), out = g.reg(a1);
            if (e == 0u || out == 0u)
            {
                // (the null path goes back to the shared test with v1 = 0: a checkpoint, then nothing)
                R.u64(v1, 0);
                PES6_BACK(0x001EE5F4u, 0x001EE5E4u);
                g.ret();
                return Result::Done;
            }
            if (!Guest::isPlainRam(e + kElemOffset, 16) || !Guest::isPlainRam(out & ~0xFu, 16))
                return Result::Declined;
            R.s32(v1, 1);
            c->branch_pc = 0x001EE5E4u;
            R.vec(v1, read128(g, e + kElemOffset));
            g.write128(out & ~0xFu, R.c->r[v1]);
            g.ret();
            return Result::Done;
        }

        // 0x1EF860 PrimElement_SetOffset(e, p): e+0x10 = p (16 bytes) and dirty bit 1, unless all 4 floats are equal
        Result elemSetOffset(Guest &g)
        {
            R5900Context *c = g.ctx();
            Regs R{c};
            const uint32_t e = g.reg(a0), p = g.reg(a1);
            if (e == 0u || p == 0u)
            {
                R.u64(v1, 0);
                PES6_BACK(0x001EF8ACu, 0x001EF874u);
                g.ret();
                return Result::Done;
            }
            if (!Guest::isPlainRam(e, 0x120u) || !Guest::isPlainRam(p & ~0xFu, 32))
                return Result::Declined;
            R.s32(v1, 1);
            auto cmp = [&](uint32_t i) {
                c->f[1] = g.read<float>(e + kElemOffset + 4u * i);
                c->f[0] = g.read<float>(p + 4u * i);
                setCond(c, FPU_C_EQ_S(c->f[1], c->f[0]));
                return (c->fcr31 & 0x800000u) != 0u;
            };
            auto write = [&](bool load) -> Result {
                if (load)
                    R.vec(v1, read128(g, p));
                g.write128((e + kElemOffset) & ~0xFu, c->r[v1]);
                R.u64(v1, g.read<uint8_t>(e + kElemDirty));
                R.u64(v1, R(v1) | 1u);
                g.write<uint8_t>(e + kElemDirty, uint8_t(R(v1)));
                g.ret();
                return Result::Done;
            };
            if (!cmp(0))
                return write(true);
            if (!cmp(1))
            {
                PES6_BACK(0x001EF8C0u, 0x001EF890u);
                return write(true);
            }
            if (!cmp(2))
            {
                PES6_BACK(0x001EF8D4u, 0x001EF890u);
                return write(true);
            }
            if (cmp(3))
            {
                g.ret();
                return Result::Done;
            }
            R.vec(v1, read128(g, p)); // (the delay slot of the branch back to the store)
            PES6_BACK(0x001EF8F0u, 0x001EF894u);
            return write(false);
        }

        // 0x1EF370 PrimElement_SetRect(e, r = {x, y, w, h}): the 4 corners (x, y), (x+w, y), (x, y+h), (x+w, y+h) with
        // z = w = 0, each written (16 bytes, dirty bit 1) only when it changed. Each corner is built in a 16-byte frame
        // and compared float by float; the chain branches back to the store or on to the next corner.
        Result elemSetRect(Guest &g)
        {
            R5900Context *c = g.ctx();
            Regs R{c};
            const uint32_t e = g.reg(a0), r = g.reg(a1);
            const uint32_t sp = g.sp() - 16u;
            R.s32(spr, sp);
            auto finish = [&]() {
                R.s32(spr, sp + 16u);
                g.ret();
                return Result::Done;
            };
            if (e == 0u || r == 0u)
            {
                R.u64(v1, 0);
                PES6_BACK(0x001EF4B0u, 0x001EF384u);
                return finish();
            }
            if (!Guest::isPlainRam(e, 0x120u) || !Guest::isPlainRam(r, 16) || !Guest::isPlainRam(sp, 16))
            {
                R.s32(spr, sp + 16u);
                return Result::Declined;
            }
            R.s32(v1, 1);
            auto rd = [&](uint32_t a) { return g.read<float>(a); };
            const float zero = 0.0f;
            // the resume labels of each corner: the load before the store, the store, the next corner; the branches
            struct Corner
            {
                uint32_t off, load, store, next, bY, bZ, bW, bStore;
            };
            static constexpr Corner kCorners[4] = {
                {0x20u, 0x001EF3C0u, 0x001EF3C4u, 0x001EF3D4u, 0x001EF4C0u, 0x001EF4D0u, 0x001EF4E0u, 0x001EF4E8u},
                {0x30u, 0x001EF404u, 0x001EF408u, 0x001EF418u, 0x001EF4F8u, 0x001EF508u, 0x001EF518u, 0x001EF520u},
                {0x40u, 0x001EF448u, 0x001EF44Cu, 0x001EF45Cu, 0x001EF530u, 0x001EF540u, 0x001EF550u, 0x001EF558u},
                {0x50u, 0x001EF494u, 0x001EF498u, 0u, 0x001EF568u, 0x001EF578u, 0u, 0x001EF590u},
            };
            for (int k = 0; k < 4; ++k)
            {
                const Corner &K = kCorners[k];
                // the corner in the frame (x at sp+0, y at sp+4 through t0, z/w = 0 through a3/a2); fx = the x register
                int fx;
                if (k == 0)
                {
                    c->f[3] = rd(r + 0);
                    R.s32(a3, sp + 8u);
                    c->f[0] = rd(e + K.off);
                    R.s32(a2, sp + 12u);
                    c->f[2] = rd(r + 4);
                    R.s32(t0, sp + 4u);
                    c->f[1] = zero;
                    g.write<uint32_t>(R.u32(a3), 0);
                    g.write<uint32_t>(R.u32(a2), 0);
                    g.write<float>(sp + 0, c->f[3]);
                    fx = 3;
                }
                else if (k == 1)
                {
                    c->f[4] = rd(r + 0);
                    g.write<uint32_t>(R.u32(a3), 0);
                    c->f[3] = rd(r + 8);
                    g.write<uint32_t>(R.u32(a2), 0);
                    c->f[2] = rd(r + 4);
                    c->f[0] = rd(e + K.off);
                    c->f[1] = zero;
                    c->f[3] = FPU_ADD_S(c->f[4], c->f[3]);
                    fx = 3;
                }
                else if (k == 2)
                {
                    c->f[3] = rd(r + 4);
                    g.write<uint32_t>(R.u32(a3), 0);
                    c->f[2] = rd(r + 12);
                    g.write<uint32_t>(R.u32(a2), 0);
                    c->f[4] = rd(r + 0);
                    c->f[0] = rd(e + K.off);
                    c->f[1] = zero;
                    c->f[2] = FPU_ADD_S(c->f[3], c->f[2]);
                    fx = 4;
                }
                else
                {
                    c->f[5] = rd(r + 0);
                    g.write<uint32_t>(R.u32(a3), 0);
                    c->f[4] = rd(r + 8);
                    g.write<uint32_t>(R.u32(a2), 0);
                    c->f[3] = rd(r + 4);
                    c->f[2] = rd(r + 12);
                    c->f[0] = rd(e + K.off);
                    c->f[1] = zero;
                    c->f[4] = FPU_ADD_S(c->f[5], c->f[4]);
                    c->f[2] = FPU_ADD_S(c->f[3], c->f[2]);
                    fx = 4;
                }
                setCond(c, FPU_C_EQ_S(c->f[0], c->f[fx]));
                if (k > 0)
                    g.write<float>(sp + 0, c->f[fx]);
                g.write<float>(R.u32(t0), c->f[2]); // (the delay slot of the branch)
                // 0: load and store, 1: store only (v1 already loaded), 2: next corner
                int action;
                if (!(c->fcr31 & 0x800000u))
                    action = 0;
                else
                {
                    c->f[0] = rd(e + K.off + 4u);
                    setCond(c, FPU_C_EQ_S(c->f[0], c->f[2]));
                    if (!(c->fcr31 & 0x800000u))
                    {
                        PES6_BACK(K.bY, K.load);
                        action = 0;
                    }
                    else
                    {
                        c->f[0] = rd(e + K.off + 8u);
                        setCond(c, FPU_C_EQ_S(c->f[0], c->f[1]));
                        if (!(c->fcr31 & 0x800000u))
                        {
                            PES6_BACK(K.bZ, K.load);
                            action = 0;
                        }
                        else
                        {
                            c->f[0] = rd(e + K.off + 12u);
                            setCond(c, FPU_C_EQ_S(c->f[0], c->f[1]));
                            if (c->fcr31 & 0x800000u)
                            {
                                if (k == 3)
                                    return finish(); // (forward to the epilogue)
                                PES6_BACK(K.bW, K.next);
                                action = 2;
                            }
                            else
                            {
                                R.vec(v1, read128(g, sp));
                                PES6_BACK(K.bStore, K.store);
                                action = 1;
                            }
                        }
                    }
                }
                if (action != 2)
                {
                    if (action == 0)
                        R.vec(v1, read128(g, sp));
                    g.write128((e + K.off) & ~0xFu, c->r[v1]);
                    R.u64(v1, g.read<uint8_t>(e + kElemDirty));
                    R.u64(v1, R(v1) | 1u);
                    g.write<uint8_t>(e + kElemDirty, uint8_t(R(v1)));
                    if (k == 3)
                    {
                        c->branch_pc = 0x001EF4A8u;
                        return finish();
                    }
                }
            }
            return finish();
        }

        // =============================================================================================================
        // The HUD's element wrappers (game.ovl): element id i < 127 -> the element *(0xCCCE4C + 4i), then the setter.
        constexpr uint32_t kHudElements = 0x00CCCE4Cu, kHudElementCount = 127u;

        // the common head: at = i < 127; v0 = &table[i], a0 = table[i] (in the call's delay slot)
        void elementOf(Guest &g, Regs &R, uint32_t i)
        {
            R.s32(v0, 0x00CD0000u);
            R.s32(v1, i << 2);
            R.s32(v0, kHudElements);
            R.s32(v0, kHudElements + R.u32(v1));
            R.s32(a0, g.read<uint32_t>(R.u32(v0)));
        }

        // 0xC897C0 (visible) and 0xC89450 (alpha): 16-byte frame with ra
        template <uint32_t Target, uint32_t Site>
        Result hudSmallWrapper(Guest &g)
        {
            R5900Context *c = g.ctx();
            Regs R{c};
            const uint32_t sp = g.sp() - 16u;
            if (!Guest::isPlainRam(sp, 16u))
                return Result::Declined;
            const uint32_t i = g.reg(a0);
            R.s32(spr, sp);
            R.u64(at, uint64_t(R(a0) < kHudElementCount ? 1u : 0u));
            g.write64(sp + 0, g.reg64(ra));
            if (R(at) != 0u)
            {
                elementOf(g, R, i);
                PES6_CALL(Target, Site);
            }
            R.u64(ra, g.read<uint64_t>(sp + 0));
            R.s32(spr, sp + 16u);
            c->branch_pc = Site + 12u; // (its jr ra)
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // 0xC89590 (rect): the rectangle copied to the frame (+16), then 0x1EF370(element, frame)
        Result hudSetRect(Guest &g)
        {
            R5900Context *c = g.ctx();
            Regs R{c};
            const uint32_t sp = g.sp() - 32u, r = g.reg(a1);
            if (!Guest::isPlainRam(sp, 32u) || !Guest::isPlainRam(r, 16u))
                return Result::Declined;
            const uint32_t i = g.reg(a0);
            R.s32(spr, sp);
            R.u64(at, uint64_t(R(a0) < kHudElementCount ? 1u : 0u));
            g.write64(sp + 0, g.reg64(ra));
            R.s32(v1, sp + 16u);
            c->f[3] = g.read<float>(r + 0);
            c->f[2] = g.read<float>(r + 4);
            c->f[1] = g.read<float>(r + 8);
            c->f[0] = g.read<float>(r + 12);
            g.write<float>(sp + 16, c->f[3]);
            g.write<float>(sp + 20, c->f[2]);
            g.write<float>(sp + 24, c->f[1]);
            g.write<float>(sp + 28, c->f[0]);
            c->f[0] = g.read<float>(sp + 24);
            g.write<float>(sp + 24, c->f[0]);
            if (R(at) != 0u)
            {
                R.u64(a1, R(v1));
                elementOf(g, R, i);
                PES6_CALL(0x001EF370u, 0x00C895E0u);
            }
            R.u64(ra, g.read<uint64_t>(sp + 0));
            R.s32(spr, sp + 32u);
            c->branch_pc = 0x00C895ECu;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // 0xC896E0 (place at f12, f13): the element's offset read (0x1EE5D0), x and y replaced, written (0x1EF860)
        Result hudSetPosition(Guest &g)
        {
            R5900Context *c = g.ctx();
            Regs R{c};
            const uint32_t sp = g.sp() - 64u;
            if (!Guest::isPlainRam(sp, 64u))
                return Result::Declined;
            R.s32(spr, sp);
            g.write64(sp + 32, g.reg64(ra));
            g.write128(sp + 16, g.reg128(s0));
            g.write<float>(sp + 4, c->f[21]);
            R.u64(s0, R(a0));
            g.write<float>(sp + 0, c->f[20]);
            R.u64(at, uint64_t(R(s0) < kHudElementCount ? 1u : 0u));
            c->f[21] = c->f[12];
            c->f[20] = c->f[13];
            if (R(at) != 0u)
            {
                R.u64(at, uint64_t(R(s0) < kHudElementCount ? 1u : 0u));
                const uint32_t i = R.u32(s0);
                R.s32(v0, 0x00CD0000u);
                R.s32(v1, i << 2);
                R.s32(v0, kHudElements);
                R.s32(v0, kHudElements + R.u32(v1));
                R.s32(a0, g.read<uint32_t>(R.u32(v0)));
                R.s32(a1, sp + 48u);
                PES6_CALL(0x001EE5D0u, 0x00C89728u);
                c->f[1] = g.read<float>(sp + 48);
                c->f[0] = g.read<float>(sp + 60);
                g.write<float>(sp + 48, c->f[1]);
                g.write<float>(sp + 60, c->f[0]);
                R.s32(v0, 0x00CD0000u);
                R.s32(v1, i << 2);
                R.s32(v0, kHudElements);
                R.s32(a1, sp + 48u);
                R.s32(v0, kHudElements + R.u32(v1));
                R.s32(a0, g.read<uint32_t>(R.u32(v0)));
                g.write<float>(sp + 48, c->f[21]);
                g.write<float>(sp + 52, c->f[20]);
                PES6_CALL(0x001EF860u, 0x00C8975Cu);
            }
            R.u64(ra, g.read<uint64_t>(sp + 32));
            c->f[21] = g.read<float>(sp + 4);
            SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 16));
            c->f[20] = g.read<float>(sp + 0);
            R.s32(spr, sp + 64u);
            c->branch_pc = 0x00C89774u;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }
#undef PES6_CALL
#undef PES6_BACK
    }

    void add2dRewrites()
    {
        // the element setters: the element is anywhere in RAM (the HUD's lists, the menus' lists): whole RAM is compared
        // every PES6_REWRITE_VERIFY_FULL calls, the rest on the stack window and the regions below
        add({"PrimElement_SetVisible", "list2d", 0x001EF900u, &elemSetVisible, false, 8, 1, 0, 0, {}});
        add({"PrimElement_SetAlpha", "list2d", 0x001EEDA0u, &elemSetAlpha, false, 8, 1, 0, 0, {}});
        {
            Rewrite r{"PrimElement_GetOffset", "list2d", 0x001EE5D0u, &elemGetOffset, false, 64, 2, 0, 0, {}};
            r.argOutBytes[1] = 16;
            add(r);
        }
        add({"PrimElement_SetOffset", "list2d", 0x001EF860u, &elemSetOffset, false, 64, 2, 0, 0, {}});
        add({"PrimElement_SetRect", "list2d", 0x001EF370u, &elemSetRect, false, 160, 5, 16, 0, {}});
        // (0x1EC650, the draw lists' merge sort, is left to the original: its recursive calls are compiled as jumps
        // inside the function, so each return of a recursive call goes back through the scheduler, which resumes the
        // original at 0x1EC6A8/0x1EC6B8 (as logf, REWRITE.md §10): a rewrite could only reproduce the descent to the
        // first leaf.)
        Rewrite vis{"Pes6Hud_ElementVisible", "list2d", 0x00C897C0u, &hudSmallWrapper<0x001EF900u, 0x00C897E0u>, false, 64, 4, 16, 0, {}};
        vis.image = "game";
        vis.wholeRam = true;
        add(vis);
        Rewrite alpha{"Pes6Hud_ElementAlpha", "list2d", 0x00C89450u, &hudSmallWrapper<0x001EEDA0u, 0x00C89470u>, false, 64, 4, 16, 0, {}};
        alpha.image = "game";
        alpha.wholeRam = true;
        add(alpha);
        Rewrite rect{"Pes6Hud_ElementRect", "list2d", 0x00C89590u, &hudSetRect, false, 256, 8, 64, 0, {}};
        rect.image = "game";
        rect.wholeRam = true;
        add(rect);
        Rewrite pos{"Pes6Hud_ElementPosition", "list2d", 0x00C896E0u, &hudSetPosition, false, 256, 8, 64, 0, {}};
        pos.image = "game";
        pos.wholeRam = true;
        add(pos);
    }
}
