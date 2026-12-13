// Resident animation (FRAME_MAP §6). 0x27AB50 visits 23 actors -> 0x27ADB0 selects and blends
// controllers -> 0x1314F0 advances a clip -> 0x130370 picks an interval -> 0x130BC0 (formats
// 0/6/7) or 0x1304E0 loads keys -> 0x1316F0 interpolates the local pose. See game_anim.cpp.
// Here key+4 selects pairs of byte indices. Clip+14/+18 select parallel rotation/translation
// offset arrays, all clip-relative. Bone+103 bit 7 selects the special translation reader.
//
// Actor (58E5B0, stride 240): +04 info, +26 heading. Info: +00 node, +04 attributes, +08 look,
// +2C active, +2D mirror, +30/+38 clip id/time, +3C/+40 other id/time, +44/+46 heading/mirror,
// +48 blend weight, +52..5A previous sample, +5D updated. Node: +10 model, +1C morph mode,
// +20/+21 track indices, +22 morph frame, +1CC screen x, +1E0 position, +1F0 heading.
// Model: +09 buffer index, +0C pairs of words (controller in second), +10 temporary pair,
// +18 morph records (stride 1C, +08 object, +18 controller), +24 selected pair. Offsets hex.
// 0x278610 -> 0x27A2A0 -> 0x279920 computes the target and angles -> 0x278C30 updates
// palette rows for bones 11 and 16. Look: +3 fade (0..80), +4 attenuation, +6/+7 modes,
// +8/+A input turns, +C/+10 angles, +14 residual angle, +18 normalized correction.
#include "ps2_math.h"
#include "rewrite.h"

#include <cmath>
#include <initializer_list>

namespace pes6::rewrite
{
    namespace
    {
        enum : int
        {
            at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, s0 = 16, s1, s2, s3, s4, s5, s6, s7, gp = 28, spr, s8, ra = 31
        };

        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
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

        bool indirect(Guest &g, uint32_t target, uint32_t site)
        {
            g.flush();
            auto *c = g.ctx();
            SET_GPR_U32(c, ra, site + 8);
            c->pc = target;
            return g.rt()->dispatchGuestBranch(g.rdram(), c, target, site, site + 8,
                                                PS2Runtime::GuestBranchKind::IndirectCall, "JALR");
        }

        // The caller has already executed the delay slot. A nop leaves branch_pc alone.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        constexpr uint32_t actors = 0x58E5B0, actorStride = 0x240, actorCount = 23;

        // 0x130BC0: f20 keeps sample time across the per-channel calls.
        Result loadIndexedKeyframes(Guest &g)
        {
            auto *c = g.ctx();
            Regs R{c};
            Frame frame{g, 176, 160, 9, 1};
            if (!frame.enter())
                return Result::Declined;
            const uint32_t controller = R.u32(a0), clip = R.u32(a1);
            R.u64(s5, R(a1));
            const uint32_t flags = g.read<uint32_t>(clip + 4);
            c->f[20] = c->f[12];
            R.u64(a3, flags & 8);
            R.u64(t0, flags & 2);
            if (R(a3))
            {
                R.s32(a1, g.read<int8_t>(controller + 29));
                R.u64(v1, R(a1) | uint64_t(-128));
                g.write<uint8_t>(controller + 29, R.u32(v1));
                PES6_BACK(0x130D24, 0x130C08);
            }
            R.s32(s6, R(a3) ? 0 : (R(t0) ? 0x1312D0 : 0x131440));
            R.s32(s7, R(t0) ? 0x130FF0 : 0x131270);
            R.s32(s8, R(t0) ? 0x130D80 : 0x130EE0);
            R.s32(s4, g.read<uint32_t>(controller));
            R.s32(v1, g.read<uint32_t>(R.u32(a2) + 4));
            R.s32(a1, g.read<uint32_t>(clip + 0x14));
            R.s32(a0, g.read<uint32_t>(clip + 0x18));
            R.s32(s0, clip + R.u32(v1));
            R.s32(s2, clip + R.u32(a1));
            R.s32(s1, clip + R.u32(a0));
            auto decode = [&](int reader, uint32_t site) {
                R.u64(a0, R(s4));
                c->f[12] = c->f[20];
                c->branch_pc = site;
                c->in_delay_slot = false;
                return indirect(g, R.u32(reader), site);
            };
            while (R(s4))
            {
                const uint32_t bone = R.u32(s4);
                R.s32(v1, clip + g.read<uint32_t>(R.u32(s2)));
                R.s32(v0, g.read<uint32_t>(R.u32(s1)));
                R.s32(a1, R.u32(v1) + 4);
                R.u64(a2, g.read<uint8_t>(R.u32(s0)));
                if (R(v0))
                {
                    R.s32(v0, clip + R.u32(v0));
                    R.s32(s3, R.u32(v0) + 4);
                    if (!decode(s6, 0x130CA8))
                        return Result::Resumed;
                    R.u64(v0, g.read<uint8_t>(bone + 0x103) & 0x80);
                    R.u64(a2, g.read<uint8_t>(R.u32(s0) + 1));
                    R.u64(a1, R(s3));
                    if (!decode(R(v0) ? s8 : s7, R(v0) ? 0x130CCC : 0x130CEC))
                        return Result::Resumed;
                }
                else
                {
                    if (!decode(s6, 0x130D34))
                        return Result::Resumed;
                    g.write<uint32_t>(bone + 0xC8, 0);
                    PES6_BACK(0x130D3C, 0x130CF8);
                }
                R.s32(s4, g.read<uint32_t>(bone + 0x104));
                R.s32(s2, R.u32(s2) + 4);
                R.s32(s1, R.u32(s1) + 4);
                R.s32(s0, R.u32(s0) + 2);
                if (R(s4))
                    PES6_BACK(0x130D04, 0x130C84);
            }
            return frame.leafReturn(0x130D74);
        }

        // trunc.w.s followed by mfc1 leaves the integer bits in f0 too.
        void truncateSample(Regs R, int dest)
        {
            const int32_t value = ps2::truncToInt(R.c->f[0]);
            std::memcpy(&R.c->f[0], &value, 4);
            R.s32(dest, value);
        }

        // Set the clip at f12 and evaluate without wrapping. The mirror store is in the JAL slot.
        bool sampleClip(Guest &g, int controller, int clip, uint32_t mirror, uint32_t site)
        {
            auto *c = g.ctx();
            Regs R{c};
            R.u64(a1, R(clip));
            R.u64(a0, R(controller));
            c->branch_pc = site;
            c->in_delay_slot = false;
            if (!g.call(0x1AFD80, site))
                return false;
            R.u64(a0, R(controller));
            R.u64(a1, 0);
            const uint32_t info = g.read<uint32_t>(R.u32(s4) + 4);
            R.u64(v0, g.read<uint8_t>(info + mirror));
            g.write<uint8_t>(R.u32(controller) + 31, R.u32(v0));
            c->branch_pc = site + 0x18;
            c->in_delay_slot = false;
            return g.call(0x1314F0, site + 0x18);
        }

        // 0x27ADB0: s1 temporary, s2 opposite buffer, s3 current output.
        Result updateActor(Guest &g)
        {
            auto *c = g.ctx();
            Regs R{c};
            Frame frame{g, 144, 128, 8, 0};
            if (!frame.enter())
                return Result::Declined;
            auto &f = c->f;
            const uint32_t actor = R.u32(a0);
            auto info = [&] { return g.read<uint32_t>(actor + 4); };
            R.u64(s4, R(a0));
            R.s32(a1, info());
            R.s32(a0, g.read<uint32_t>(R.u32(gp) - 32420) + 0x178C);
            R.s32(s0, g.read<uint32_t>(R.u32(a1)));
            const uint32_t node = R.u32(s0);
            R.s32(v1, R.u32(a0) + 4 * g.read<uint16_t>(R.u32(a1) + 0x3C));
            R.s32(s1, g.read<uint32_t>(node + 16));
            R.s32(s7, g.read<uint32_t>(R.u32(v1)));
            // v0 stays the table address at the call (0x27AE08: addu v0, a0, v0; lw s5, 0(v0)): the original leaves it there
            R.s32(v0, R.u32(a0) + 4 * g.read<uint16_t>(R.u32(a1) + 0x30));
            R.s32(s5, g.read<uint32_t>(R.u32(v0)));
            R.s32(s6, 1);
            PES6_CALL(0x17E140, 0x27AE10);
            if (!R(v0))
                return frame.leafReturn(0x27B160);
            R.s32(a0, info());
            R.u64(v1, g.read<uint8_t>(R.u32(a0) + 0x5D));
            if (R(v1))
                return frame.leafReturn(0x27B160);
            g.write<uint8_t>(R.u32(a0) + 0x5C, 0);
            R.s32(v1, 2);
            R.u64(a0, g.read<uint8_t>(g.read<uint32_t>(info()) + 1));
            if (R(a0) != 2)
                return frame.leafReturn(0x27B160);

            const uint32_t model = R.u32(s1);
            const int index = g.read<int8_t>(model + 9);
            R.s32(a2, 8 * index);
            g.write(model + 0x24, g.read<uint32_t>(model + 12) + R.u32(a2));
            R.s32(a1, g.read<uint32_t>(model + 12) + 4);
            R.s32(a0, R.u32(a1) + R.u32(a2));
            R.s32(v1, R.u32(a1) + (index ? 0 : 8));
            R.s32(v0, g.read<uint32_t>(model + 16));
            R.s32(s2, g.read<uint32_t>(R.u32(v1)));
            R.s32(s1, g.read<uint32_t>(R.u32(v0) + 4));
            R.s32(s3, g.read<uint32_t>(R.u32(a0)));
            f[1] = g.read<float>(node + 0x1CC);
            f[0] = -128;
            c->branch_pc = 0x27AE98;
            c->in_delay_slot = false;
            bool outside = R.compare(FPU_C_OLT_S(f[1], f[0]));
            if (!outside)
            {
                R.s32(v0, 0x43000000);
                f[0] = 128;
                outside = R.compare(FPU_C_OLT_S(f[0], f[1]));
            }
            if (outside)
            {
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - 22196));
                if (!R(v0))
                {
                    R.u64(s6, 0);
                    PES6_BACK(0x27B0BC, 0x27AEB8);
                }
                else if (g.backEdge(0x27AEB8))
                    return Result::Resumed;
            }
            R.s32(a2, info());
            const uint32_t motion = R.u32(a2);
            R.u64(v0, g.read<uint8_t>(motion + 0x4C));
            if (R(v0) && !g.read<uint8_t>(node + 5) && R(s6))
            {
                R.s32(v0, 1);
                f[12] = g.read<float>(motion + 0x38);
                if (!sampleClip(g, s1, s5, 0x2D, 0x27AEE8))
                    return Result::Resumed;
                R.s32(a2, info());
                R.s32(v0, 1);
                R.u64(v1, g.read<uint8_t>(R.u32(a2) + 0x4D));
                if (R(v1) != 1)
                {
                    R.s32(v0, g.read<uint32_t>(R.u32(s2) + 4));
                    bool cached = R(v0) == R(s7);
                    if (cached)
                    {
                        f[1] = g.read<float>(R.u32(a2) + 0x40);
                        f[0] = g.read<float>(R.u32(s2) + 8);
                        cached = R.compare(FPU_C_EQ_S(f[1], f[0]));
                        if (cached && g.backEdge(0x27AF50))
                            return Result::Resumed;
                        if (!cached)
                        {
                            f[12] = g.read<float>(R.u32(a2) + 0x40);
                            PES6_BACK(0x27B0D8, 0x27AF2C);
                        }
                    }
                    else
                        f[12] = g.read<float>(R.u32(a2) + 0x40);
                    if (!cached && !sampleClip(g, s2, s7, 0x46, 0x27AF30))
                        return Result::Resumed;
                }
                R.s32(v0, g.read<uint32_t>(R.u32(s1) + 4));
                R.u64(a0, R(s3));
                R.u64(a1, R(s2));
                g.write(R.u32(s2) + 4, R.u32(v0));
                for (int reg : {s3, s2, s1})
                    g.write<uint8_t>(R.u32(reg) + 31, 0);
                R.s32(v0, info());
                f[12] = g.read<float>(R.u32(v0) + 0x48);
                R.u64(a2, R(s1));
                PES6_CALL(0x131B90, 0x27AF74);
            }
            else
            {
                // A clip change can use a single half-weight blend with the current output.
                R.u64(v0, g.read<uint8_t>(node + 0x1BA));
                R.u64(at, R(v0) < 2);
                bool half = R(at);
                if (half)
                {
                    R.u64(v1, g.read<uint16_t>(motion + 0x52));
                    R.u64(v0, g.read<uint16_t>(motion + 0x30));
                    half = R(v1) != R(v0);
                }
                if (half)
                {
                    R.u64(v0, g.read<uint8_t>(motion + 0x50));
                    half = R(v0);
                }
                if (half)
                {
                    R.u64(v1, g.read<uint8_t>(node + 5));
                    R.s32(v0, 1);
                    half = R(v1) != 1 && R(s6);
                }
                f[12] = g.read<float>(motion + 0x38);
                if (half)
                {
                    if (!sampleClip(g, s2, s5, 0x2D, 0x27AFD0))
                        return Result::Resumed;
                    R.s32(v1, g.read<uint32_t>(R.u32(s2) + 4));
                    R.s32(v0, 0x3F000000);
                    f[12] = 0.5f;
                    R.u64(a0, R(s3));
                    R.u64(a1, R(s3));
                    R.u64(a2, R(s2));
                    g.write(R.u32(s3) + 4, R.u32(v1));
                    g.write<uint8_t>(R.u32(s3) + 31, 0);
                    g.write<uint8_t>(R.u32(s2) + 31, 0);
                    PES6_CALL(0x131B90, 0x27B010);
                }
                else
                {
                    if (!sampleClip(g, s3, s5, 0x2D, 0x27B0E8))
                        return Result::Resumed;
                    R.u64(v1, g.read<uint8_t>(node + 5));
                    if (R(v1))
                    {
                        f[12] = 0;
                        R.u64(a0, R(s2));
                        R.u64(a1, R(s3));
                        R.u64(a2, R(s3));
                        PES6_CALL(0x131B90, 0x27B120);
                    }
                    if (g.backEdge(0x27B018))
                        return Result::Resumed;
                }
            }

            R.s32(a1, info());
            R.u64(v1, g.read<uint8_t>(R.u32(a1) + 0x4C));
            bool blendHeading = R(v1);
            if (blendHeading)
            {
                R.u64(v1, g.read<uint8_t>(node + 5));
                blendHeading = !R(v1);
            }
            if (blendHeading)
            {
                R.u64(a0, g.read<uint16_t>(actor + 0x26));
                R.u64(v1, g.read<uint16_t>(R.u32(a1) + 0x44));
                blendHeading = R(a0) != R(v1);
            }
            if (blendHeading)
            {
                f[1] = g.read<float>(R.u32(a1) + 0x48);
                f[0] = 0;
                blendHeading = !R.compare(FPU_C_EQ_S(f[1], f[0]));
            }
            const uint32_t heading = node + 0x1F0;
            if (blendHeading)
            {
                g.write<uint16_t>(heading, R.u32(a0) - R.u32(v1));
                R.s32(a0, info());
                f[1] = ps2::fromInt(g.read<int16_t>(heading));
                f[0] = ps2::mul(g.read<float>(R.u32(a0) + 0x48), f[1]);
                truncateSample(R, v1);
                g.write<uint16_t>(heading, R.u32(v1));
                R.s32(a0, g.read<int16_t>(info() + 0x44));
                R.s32(v1, g.read<int16_t>(heading) + R.u32(a0));
                g.write<uint16_t>(heading, R.u32(v1));
            }
            else
            {
                R.u64(v1, g.read<uint16_t>(actor + 0x26));
                g.write<uint16_t>(heading, R.u32(v1));
                PES6_BACK(0x27B134, 0x27B0A0);
            }
            R.s32(v1, info());
            R.s32(a0, 1);
            g.write<uint8_t>(R.u32(v1) + 0x5D, 1);
            return frame.leafReturn(0x27B160);
        }

        // 0x27AC48: classify the node from the packed attributes and match mode.
        void updateNodeFlag(Guest &g, Regs R)
        {
            const uint32_t node = R.u32(s0);
            R.s32(a1, g.read<uint32_t>(R.u32(s1) + 4));
            bool enabled = false;
            if (R(a1))
            {
                R.u64(a0, g.read<uint8_t>(R.u32(a1) + 13) >> 1);
                enabled = R(a0) == 23 || (g.read<uint8_t>(R.u32(a1) + 12) & 0x80)
                    || (R(a0) == 21 && R(s2));
                if (!enabled)
                {
                    R.s32(v1, g.read<uint32_t>(node + 12));
                    if (!R(v1))
                    {
                        R.u64(v1, g.read<uint8_t>(0x591F14));
                        enabled = R(v1) && R(s2);
                    }
                }
            }
            if (enabled)
                R.s32(v1, 1);
            g.write<uint8_t>(node + 0x1F4, enabled);
        }

        // 0x27AB50: the two morph paths differ in when a type-1 node skips the snapshot.
        Result updateMatchActors(Guest &g)
        {
            auto *c = g.ctx();
            Regs R{c};
            Frame frame{g, 96, 80, 5, 0};
            if (!frame.enter())
                return Result::Declined;
            R.u64(v1, g.read<uint8_t>(0x592743));
            R.s32(v0, R(v1) == 3 ? 3 : 11);
            R.u64(s2, R(v1) == R(v0));
            R.s32(s3, actors);
            R.s32(s4, actorCount);
            do
            {
                const uint32_t actor = R.u32(s3);
                R.s32(s1, g.read<uint32_t>(actor + 4));
                const uint32_t info = R.u32(s1);
                R.s32(s0, g.read<uint32_t>(info));
                const uint32_t node = R.u32(s0);
                R.u64(a0, R(s3));
                R.s32(a1, node + 0x1E0);
                PES6_CALL(0x270530, 0x27ABAC);
                R.u64(v1, g.read<uint8_t>(info + 0x2C));
                if (R(v1) && R(s0))
                    R.s32(v1, g.read<uint32_t>(node + 16));
                bool snapshot = true;
                if (R(v1) && R(s0))
                {
                    if (!g.call(0x270570, 0x27ABD4))
                        return Result::Resumed;
                    const bool direct = R(v0) != 0;
                    auto skipNode = [&] {
                        R.u64(a0, g.read<uint8_t>(node + 3));
                        R.s32(v1, 1);
                        return R(a0) == 1;
                    };
                    snapshot = !direct || !skipNode();
                    if (snapshot)
                    {
                        c->f[0] = g.read<float>(info + 0x38);
                        R.s32(v1, 4 * g.read<uint16_t>(info + 0x30));
                        R.s32(v0, g.read<uint32_t>(R.u32(gp) - 32420) + R.u32(v1));
                        R.u64(a3, g.read<uint8_t>(info + 0x2D));
                        R.s32(a1, g.read<uint32_t>(R.u32(v0) + 0x178C));
                        truncateSample(R, a2);
                        R.u64(a0, R(s0));
                        if (direct)
                        {
                            PES6_CALL(0x1B3820, 0x27AC18);
                            g.write<uint16_t>(node + 0x1F0, 0);
                            R.u64(a0, R(s3));
                            g.write<uint8_t>(info + 0x5C, 0);
                            R.s32(a1, g.read<uint32_t>(node + 16));
                            R.s32(v1, 8 * g.read<int8_t>(R.u32(a1) + 9));
                            R.s32(v0, g.read<uint32_t>(R.u32(a1) + 12) + R.u32(v1));
                            g.write(R.u32(a1) + 0x24, R.u32(v0));
                            PES6_CALL(0x93FE50, 0x27AC40);
                        }
                        else
                        {
                            PES6_CALL(0x1B36A0, 0x27ACF4);
                            if (skipNode())
                            {
                                snapshot = false;
                                if (g.backEdge(0x27ACC0))
                                    return Result::Resumed;
                            }
                            else
                            {
                                R.s32(v1, g.read<int8_t>(g.read<uint32_t>(node + 16) + 3));
                                if (R(v1))
                                {
                                    R.u64(a0, R(s3));
                                    PES6_CALL(0x27ADB0, 0x27AD28);
                                    if (g.backEdge(0x27AC48))
                                        return Result::Resumed;
                                }
                                else
                                {
                                    R.u64(v1, g.read<uint16_t>(actor + 0x26));
                                    g.write<uint16_t>(node + 0x1F0, R.u32(v1));
                                    PES6_BACK(0x27AD20, 0x27AC48);
                                }
                            }
                        }
                        if (snapshot)
                            updateNodeFlag(g, R);
                    }
                }
                if (snapshot)
                {
                    c->f[0] = g.read<float>(info + 0x38);
                    g.write(info + 0x54, c->f[0]);
                    g.write(info + 0x5A, g.read<uint8_t>(info + 0x2D));
                    g.write(info + 0x58, g.read<uint16_t>(actor + 0x26));
                    R.u64(v1, g.read<uint16_t>(info + 0x30));
                    g.write<uint16_t>(info + 0x52, R.u32(v1));
                    g.write<uint8_t>(info + 0x5D, 0);
                    PES6_BACK(0x27AD70, 0x27ACC0);
                }
                R.s32(s4, R.u32(s4) - 1);
                R.s32(s3, actor + actorStride);
                if (R(s4))
                    PES6_BACK(0x27ACC4, 0x27ABA0);
            } while (R(s4));
            return frame.leafReturn(0x27AD90);
        }

        // 0x278610: both JALs have nop slots.
        Result updateLookTask(Guest &g)
        {
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter())
                return Result::Declined;
            if (!g.call(0x17E140, 0x278618))
                return Result::Resumed;
            if (g.reg64(v0) && !g.call(0x27A2A0, 0x278628))
                return Result::Resumed;
            return frame.leafReturn(0x278634);
        }

        // divu + mfhi, including the sign extension of the quotient. Divisors here are nonzero.
        void remainder(Regs R, int dest, uint32_t n, uint32_t divisor)
        {
            R.c->lo = uint64_t(int64_t(int32_t(n / divisor)));
            R.c->hi = uint64_t(int64_t(int32_t(n % divisor)));
            R.u64(dest, R.c->hi);
        }

        // 0x27A2A0: the inactive pass clears look+18 without consulting the bone count.
        Result updateLookDirections(Guest &g)
        {
            auto *c = g.ctx();
            Regs R{c};
            Frame frame{g, 64, 48, 3, 0};
            if (!frame.enter())
                return Result::Declined;
            constexpr uint32_t tuning = 0x3AB9A0;
            R.s32(v1, g.read<uint32_t>(0x59FBD0));
            if (!R(v1))
            {
                R.s32(a1, actors);
                R.s32(a2, 1);
                R.s32(a3, actorCount);
                R.s32(t0, 255);
                R.u64(t1, 0);
                do
                {
                    remainder(R, a0, R.u32(t1), actorCount);
                    c->branch_pc = 0x27A3FC;
                    c->in_delay_slot = false;
                    R.s32(a0, g.read<uint32_t>(actors + actorStride * R.u32(a0) + 4));
                    R.u64(v1, g.read<uint8_t>(R.u32(a0) + 0x2C));
                    if (R(v1) && g.read<uint8_t>(g.read<uint32_t>(R.u32(a0)) + 3) != 1)
                        g.write<uint32_t>(R.u32(a0) + 0x20, 0);
                    R.s32(t1, R.u32(t1) + 1);
                    R.u64(v1, R(t1) < actorCount);
                    if (R(v1) && g.backEdge(0x27A3EC))
                        return Result::Resumed;
                } while (R(v1));
                R.s32(v1, g.read<uint32_t>(0x59FBE0));
                if (R(v1) && !g.call(0x278740, 0x27A45C))
                    return Result::Resumed;
                return frame.leafReturn(0x27A498);
            }

            R.u64(s1, 0);
            do
            {
                remainder(R, a1, R.u32(s1), actorCount);
                c->branch_pc = 0x27A2E0;
                c->in_delay_slot = false;
                R.s32(s0, actors + actorStride * R.u32(a1));
                R.s32(a0, g.read<uint32_t>(R.u32(s0) + 4));
                bool eligible = g.read<uint8_t>(R.u32(a0) + 0x2C);
                if (eligible)
                {
                    R.s32(a1, g.read<uint32_t>(R.u32(a0)));
                    R.s32(v1, 1);
                    R.u64(a0, g.read<uint8_t>(R.u32(a1) + 3));
                    eligible = R(a0) != 1;
                }
                if (eligible)
                {
                    const uint32_t model = g.read<uint32_t>(R.u32(a1) + 16);
                    R.s32(v0, g.read<uint32_t>(model + 0x2C));
                    R.s32(a0, g.read<uint32_t>(R.u32(v0)));
                    PES6_CALL(0x141390, 0x27A330);
                    R.u64(at, int64_t(R(v0)) < 17);
                    eligible = !R(at);
                }
                if (eligible)
                {
                    R.s32(v0, g.read<uint32_t>(R.u32(s0) + 4));
                    R.s32(s2, R.u32(v0) + 8);
                    R.u64(a0, R(s0));
                    R.u64(a1, R(s2));
                    R.s32(a2, tuning);
                    PES6_CALL(0x279920, 0x27A358);
                    R.u64(v1, g.read<uint8_t>(R.u32(s2) + 3));
                    R.u64(a2, R(v0));
                    c->branch_pc = 0x27A364;
                    c->in_delay_slot = false;
                    if (R(v1))
                    {
                        R.u64(a0, R(s0));
                        R.u64(a1, R(s2));
                        R.s32(a3, tuning);
                        PES6_CALL(0x278C30, 0x27A478);
                        R.u64(v1, g.read<uint8_t>(R.u32(gp) - 22208));
                        PES6_BACK(0x27A480, 0x27A370);
                    }
                    else
                        R.u64(v1, g.read<uint8_t>(R.u32(gp) - 22208));
                    if (R(v1))
                    {
                        R.u64(a1, g.read<uint8_t>(R.u32(s0)));
                        R.u64(a0, R(s2));
                        PES6_CALL(0x278980, 0x27A37C);
                    }
                }
                R.s32(s1, R.u32(s1) + 1);
                R.u64(v1, R(s1) < actorCount);
                if (R(v1) && g.backEdge(0x27A2C8))
                    return Result::Resumed;
            } while (R(v1));
            const uint32_t globals = R.u32(gp);
            if (g.read<uint8_t>(globals - 22208))
            {
                R.s32(a0, g.read<uint16_t>(globals - 32272) + g.read<uint16_t>(globals - 32268));
                if (R(a0))
                {
                    remainder(R, v1, g.read<uint32_t>(globals - 22204) + 1, R.u32(a0));
                    g.write(globals - 22204, R.u32(v1));
                }
            }
            R.s32(v1, 0x5A0000);
            g.write<uint32_t>(0x59FBD8, 0);
            return frame.leafReturn(0x27A498);
        }

        // 0x1B36A0: mode 1 follows motion, mode 4 plays a random sequence to completion.
        Result updateActorMorph(Guest &g)
        {
            auto *c = g.ctx();
            Regs R{c};
            Frame frame{g, 80, 64, 4, 0};
            if (!frame.enter())
                return Result::Declined;
            const uint32_t node = R.u32(a0), motion = R.u32(a1);
            R.u64(s3, R(a0));
            R.u64(s2, R(a1));
            R.u64(s1, R(a2));
            R.u64(s0, R(a3));
            R.s32(v1, g.read<int8_t>(g.read<uint32_t>(node + 16) + 5));
            c->branch_pc = 0x1B36CC;
            c->in_delay_slot = false;
            if (!R(v1))
                return frame.leafReturn(0x1B3810);
            R.u64(v0, g.read<uint16_t>(motion + 0x16));
            bool driven = R(v0);
            for (uint32_t channel : {0xE, 0xF})
            {
                if (driven)
                    break;
                R.u64(v0, g.read<uint8_t>(motion + channel));
                R.u64(at, R(v0) < 2);
                driven = !R(at);
            }
            R.s32(v0, 1);
            if (driven)
            {
                g.write<uint32_t>(node + 0x1C, 1);
                PES6_BACK(0x1B37B8, 0x1B3714);
            }
            else
            {
                R.s32(v1, g.read<uint32_t>(node + 0x1C));
                if (R(v1) == 1)
                    g.write<uint32_t>(node + 0x1C, 0);
            }
            R.s32(v0, g.read<uint32_t>(node + 0x1C));
            if (R(v0))
            {
                R.s32(v0, g.read<uint8_t>(node + 0x22) + 1);
                g.write<uint8_t>(node + 0x22, R.u32(v0));
                PES6_BACK(0x1B37F4, 0x1B377C);
            }
            else
            {
                R.u64(v0, g.read<uint8_t>(motion + 14));
                R.s32(a0, 1);
                if (R(v0))
                {
                    R.s32(v1, g.read<uint32_t>(node + 0x2C));
                    R.s32(v0, g.read<int8_t>(R.u32(gp) - 23168));
                    const bool same = R(v1) == R(v0);
                    R.s32(a1, same ? 5 : 4);
                    PES6_CALL(0x151D80, same ? 0x1B3740 : 0x1B3754);
                    if (!same)
                        R.s32(v0, (R(v0) & 0xFFFF) + 5);
                    g.write<uint8_t>(node + 0x20, R.u32(v0));
                    R.s32(v0, 255);
                    g.write<uint8_t>(node + 0x21, 255);
                }
                else
                {
                    R.s32(a1, 3);
                    PES6_CALL(0x151D80, 0x1B37C4);
                    R.s32(v0, (R(v0) & 0xFFFF) + 9);
                    R.s32(a0, 1);
                    R.s32(a1, 2);
                    g.write<uint8_t>(node + 0x20, R.u32(v0));
                    PES6_CALL(0x151D80, 0x1B37DC);
                    g.write<uint8_t>(node + 0x21, R.u32(v0));
                    PES6_BACK(0x1B37E4, 0x1B3770);
                }
                R.s32(v0, 4);
                g.write<uint32_t>(node + 0x1C, 4);
                g.write<uint8_t>(node + 0x22, 0);
            }
            R.u64(a1, R(s2));
            R.u64(a2, R(s1));
            R.u64(a3, R(s0));
            R.u64(a0, R(s3));
            PES6_CALL(0x1B3820, 0x1B3788);
            if (R(v0))
            {
                R.s32(a0, g.read<uint32_t>(node + 0x1C));
                R.s32(v1, 4);
                if (R(a0) == 4)
                    g.write<uint32_t>(node + 0x1C, 0);
            }
            return frame.leafReturn(0x1B3810);
        }

        // Bank groups point at {count, entries}. Each entry begins with a track count
        // and holds relative offsets at +8, +C, +10.
        uint32_t morphTable(Guest &g, uint32_t group)
        {
            const uint32_t bank = g.read<uint32_t>(0x3AFC28);
            return g.read<uint32_t>(g.read<uint32_t>(bank + group) + 4);
        }

        bool bindTrack(Guest &g, int controller, int entry, uint32_t offset, uint32_t site)
        {
            auto *c = g.ctx();
            Regs R{c};
            R.s32(v0, g.read<uint32_t>(R.u32(entry) + offset));
            R.u64(a0, R(controller));
            R.s32(a1, R.u32(entry) + R.u32(v0));
            c->branch_pc = site;
            c->in_delay_slot = false;
            return g.call(0x133C00, site);
        }

        // 0x1B3820: a3 swaps the two side controllers. v0 = all three tracks finished.
        Result evaluateActorMorph(Guest &g)
        {
            auto *c = g.ctx();
            Regs R{c};
            const uint32_t node = R.u32(a0);
            const uint32_t mode = g.read<uint32_t>(node + 0x1C);
            const uint32_t target = mode < 6 ? g.read<uint32_t>(0x3D1300 + mode * 4) : 0;
            if (mode < 6 && target != 0x1B389C && target != 0x1B3914 && target != 0x1B392C
                && target != 0x1B3A04 && target != 0x1B3A6C && target != 0x1B3A7C)
                return Result::Declined;
            Frame frame{g, 112, 96, 6, 0};
            if (!frame.enter())
                return Result::Declined;
            auto records = [&] { return g.read<uint32_t>(g.read<uint32_t>(node + 16) + 0x18); };
            R.u64(s4, R(a0));
            R.u64(s3, R(a1));
            R.u64(s2, R(a2));
            const uint32_t base = records();
            R.s32(s5, g.read<uint32_t>(base + 0x18));
            R.s32(s1, g.read<uint32_t>(base + (R(a3) ? 0x50 : 0x34)));
            R.s32(s0, g.read<uint32_t>(base + (R(a3) ? 0x34 : 0x50)));
            c->branch_pc = R(a3) ? 0x1B3860 : 0x1B3854;
            c->in_delay_slot = false;
            R.u64(at, mode < 6);
            if (mode < 6)
            {
                R.s32(v1, 0x3D1300);
                R.s32(v0, target);
            }
            auto select = [&](int entry, uint32_t group, uint32_t field) {
                R.s32(v1, 4 * g.read<uint8_t>(node + field));
                R.s32(v0, morphTable(g, group) + R.u32(v1));
                R.s32(entry, g.read<uint32_t>(R.u32(v0)));
            };
            switch (target)
            {
            case 0x1B389C: // explicit main track and side pair
                select(v1, 4, 0x20);
                if (!bindTrack(g, s5, v1, 8, 0x1B38C4))
                    return Result::Resumed;
                select(s3, 0x14, 0x21);
                if (!bindTrack(g, s1, s3, 8, 0x1B38F4) || !bindTrack(g, s0, s3, 12, 0x1B3904))
                    return Result::Resumed;
                c->branch_pc = 0x1B390C;
                c->in_delay_slot = false;
                break;
            case 0x1B3914: // motion by id
                R.s32(v1, 4 * g.read<uint8_t>(node + 0x20));
                R.s32(s3, g.read<uint32_t>(g.read<uint32_t>(0x3AFD44) + R.u32(v1)));
                [[fallthrough]];
            case 0x1B392C: // motion by pointer
            {
                const uint32_t motion = R.u32(s3);
                R.u64(v0, g.read<uint16_t>(motion + 0x16));
                if (R(v0)) // embedded triple
                {
                    R.s32(s3, motion + R.u32(v0));
                    if (!bindTrack(g, s5, s3, 8, 0x1B3B18) || !bindTrack(g, s1, s3, 12, 0x1B3B28)
                        || !bindTrack(g, s0, s3, 16, 0x1B3B38))
                        return Result::Resumed;
                    if (g.backEdge(0x1B3A7C))
                        return Result::Resumed;
                    break;
                }
                R.u64(v0, g.read<uint8_t>(motion + 14));
                R.u64(at, R(v0) < 2);
                if (R(at))
                {
                    R.s32(v0, morphTable(g, 12));
                    R.s32(v1, g.read<uint32_t>(R.u32(v0) + 36));
                    PES6_BACK(0x1B3B60, 0x1B3988);
                }
                else
                {
                    R.s32(v1, R.u32(v0) - 2);
                    const uint32_t group = g.read<uint32_t>(g.read<uint32_t>(0x3AFC28) + 4);
                    R.s32(v0, g.read<uint32_t>(group));
                    R.u64(at, int64_t(R(v1)) < int64_t(R(v0)));
                    if (!R(at))
                    {
                        R.s32(v0, R.u32(v0) - 1);
                        g.write<uint8_t>(motion + 14, R.u32(v0));
                        PES6_BACK(0x1B3B48, 0x1B3968);
                    }
                    const uint32_t index = g.read<uint8_t>(motion + 14);
                    R.s32(v1, g.read<uint32_t>(morphTable(g, 4) + 4 * index - 8));
                }
                if (!bindTrack(g, s5, v1, 8, 0x1B3990))
                    return Result::Resumed;
                R.u64(v0, g.read<uint8_t>(motion + 15));
                R.u64(at, R(v0) < 2);
                if (R(at))
                    R.s32(s3, g.read<uint32_t>(morphTable(g, 0x1C)));
                else
                {
                    R.s32(v1, 4 * R.u32(v0));
                    R.s32(s3, g.read<uint32_t>(morphTable(g, 0x14) + R.u32(v1) - 8));
                }
                if (!bindTrack(g, s1, s3, 8, 0x1B39E4) || !bindTrack(g, s0, s3, 12, 0x1B39F4))
                    return Result::Resumed;
                break;
            }
            case 0x1B3A04: // sequence with its own frame counter
                select(s2, 12, 0x20);
                if (!bindTrack(g, s5, s2, 8, 0x1B3A2C))
                    return Result::Resumed;
                R.s32(v1, g.read<uint32_t>(R.u32(s2)));
                R.s32(v0, 3);
                if (R(v1) == 3)
                {
                    if (!bindTrack(g, s1, s2, 12, 0x1B3A4C) || !bindTrack(g, s0, s2, 16, 0x1B3A5C))
                        return Result::Resumed;
                }
                else
                {
                    select(s2, 0x1C, 0x21);
                    if (!bindTrack(g, s1, s2, 8, 0x1B3B90) || !bindTrack(g, s0, s2, 12, 0x1B3BA0))
                        return Result::Resumed;
                    if (g.backEdge(0x1B3A64))
                        return Result::Resumed;
                }
                R.u64(s2, g.read<uint8_t>(node + 0x22));
                c->branch_pc = 0x1B3A64;
                c->in_delay_slot = false;
                break;
            case 0x1B3A7C: // retain bindings
                break;
            default:
                R.u64(v0, 0);
                return frame.leafReturn(0x1B3C00);
            }

            R.u64(a0, R(s5));
            if (!g.call(0x133A40, 0x1B3A80))
                return Result::Resumed;
            R.u64(at, int64_t(R(s2)) < int64_t(R(v0)));
            if (!R(at))
            {
                R.u64(a0, R(s1));
                c->branch_pc = 0x1B3A8C;
                c->in_delay_slot = false;
                if (!g.call(0x133A40, 0x1B3BB0))
                    return Result::Resumed;
                R.u64(at, int64_t(R(s2)) < int64_t(R(v0)));
                if (!R(at))
                {
                    R.u64(a0, R(s0));
                    PES6_CALL(0x133A40, 0x1B3BC4);
                    R.u64(at, int64_t(R(s2)) < int64_t(R(v0)));
                }
                if (R(at))
                {
                    if (g.backEdge(0x1B3A94))
                        return Result::Resumed;
                }
                else
                {
                    R.s32(s1, 1);
                    PES6_BACK(0x1B3BD8, 0x1B3A98);
                }
            }
            if (R(at))
                R.u64(s1, 0);
            R.u64(v1, g.read<uint8_t>(node + 3));
            R.s32(v0, 1);
            if (R(v1) != 1 && !g.read<uint8_t>(node + 0x1BA))
            {
                R.u64(s3, 0);
                R.u64(s0, 0);
                do
                {
                    R.s32(v0, records());
                    R.s32(s5, R.u32(v0) + R.u32(s0));
                    const uint32_t record = R.u32(s5);
                    R.s32(a0, g.read<uint32_t>(record + 0x18));
                    R.u64(a1, R(s2));
                    PES6_CALL(0x133A30, 0x1B3ACC);
                    R.s32(a0, g.read<uint32_t>(record + 0x18));
                    R.u64(a1, 0);
                    PES6_CALL(0x133A60, 0x1B3AD8);
                    R.s32(a0, g.read<uint32_t>(record + 8));
                    PES6_CALL(0x140FF0, 0x1B3AE0);
                    R.s32(a0, g.read<uint32_t>(record + 0x18));
                    R.u64(a1, R(v0));
                    PES6_CALL(0x1338C0, 0x1B3AEC);
                    R.s32(s3, R.u32(s3) + 1);
                    R.u64(v0, R(s3) < 3);
                    R.s32(s0, R.u32(s0) + 0x1C);
                    if (R(v0))
                        PES6_BACK(0x1B3AFC, 0x1B3ABC);
                } while (R(v0));
            }
            R.u64(v0, R(s1));
            return frame.leafReturn(0x1B3C00);
        }

        __m128 vectorAt(Guest &g, uint32_t addr)
        {
            return _mm_castsi128_ps(g.read<__m128i>(addr & ~15u));
        }

        void copyMatrix(Guest &g, uint32_t out, uint32_t src, std::initializer_list<int> rows)
        {
            for (int reg : rows)
            {
                SET_GPR_VEC(g.ctx(), reg, g.read<__m128i>(src & ~15u));
                src += 16;
            }
            for (int reg : rows)
            {
                g.write128(out, g.reg128(reg));
                out += 16;
            }
        }

        void difference(Guest &g, uint32_t out, uint32_t target, uint32_t origin)
        {
            auto &vf = g.ctx()->vu0_vf;
            vf[4] = vectorAt(g, target);
            vf[5] = vectorAt(g, origin);
            vf[6] = ps2::vsub(vf[4], vf[5]);
            g.write128(out, _mm_castps_si128(vf[6]));
        }

        // Directions omit row 3. vmaddz writes vf8, leaving ACC at the y term.
        void rotateDirection(Guest &g, uint32_t out, uint32_t matrix, uint32_t src)
        {
            auto *c = g.ctx();
            auto &vf = c->vu0_vf;
            vf[8] = vectorAt(g, src);
            for (int i = 0; i < 4; ++i)
                vf[4 + i] = vectorAt(g, matrix + 16 * i);
            c->vu0_acc = ps2::vmul(vf[4], ps2::bc<0>(vf[8]));
            c->vu0_acc = ps2::vadd(c->vu0_acc, ps2::vmul(vf[5], ps2::bc<1>(vf[8])));
            vf[8] = ps2::vadd(c->vu0_acc, ps2::vmul(vf[6], ps2::bc<2>(vf[8])));
            g.write128(out, _mm_castps_si128(vf[8]));
        }

        // Unsigned cvt.s.w sequence used for the global look step.
        float lookStep(Guest &g, Regs R, int value, int temp)
        {
            const uint32_t step = g.read<uint32_t>(0x59FBDC);
            if (int32_t(step) >= 0)
                return ps2::fromInt(step);
            R.s32(value, step & 1);
            R.s32(temp, (step >> 1) | (step & 1));
            const float half = ps2::fromInt(R.u32(temp));
            return ps2::add(half, half);
        }

        // 0x279968: look+6/+7 are the old and requested modes. Fade out before
        // replacing a nonzero mode with zero. A reset snaps directly to the endpoint.
        bool advanceLook(Guest &g, Regs R)
        {
            const uint32_t look = R.u32(s3);
            R.s32(a0, g.read<uint32_t>(R.u32(s4) + 4));
            const uint32_t info = R.u32(a0);
            R.s32(s6, info + 0x70);
            const uint8_t mode = g.read<uint8_t>(info + 13) == 1 ? 0 : g.read<uint8_t>(info + 9);
            R.u64(v0, mode);
            R.u64(s1, g.read<uint32_t>(0x59FBD8) ? 1 : g.read<uint8_t>(g.read<uint32_t>(info) + 5));
            if (R(s1) == 1)
            {
                g.write(look + 6, mode);
                g.write(look + 7, mode);
                R.u64(a0, mode);
                g.write<uint8_t>(look + 3, mode ? 80 : 0);
                if (mode == 5)
                {
                    R.s32(a0, 1);
                    g.write<uint8_t>(g.read<uint32_t>(R.u32(s4) + 4) + 116, 1);
                }
            }
            else
            {
                R.s32(v1, g.read<uint32_t>(0x59FBD4));
                if (R(v1))
                    R.s32(v1, g.read<uint32_t>(0x59FBDC));
                if (!R(v1))
                {
                    R.u64(v0, 0);
                    return false;
                }
                const uint8_t old = g.read<uint8_t>(look + 6), next = g.read<uint8_t>(look + 7);
                R.u64(a0, old);
                if (old && next && mode)
                    g.write(look + 7, mode);
                else if (old || next || mode)
                {
                    if ((old != 0) == (next != 0))
                    {
                        g.write(look + 6, next);
                        g.write(look + 7, mode);
                    }
                    R.u64(a2, g.read<uint8_t>(look + 7));
                    R.u64(a0, g.read<uint8_t>(look + 3));
                    R.s32(a1, g.read<uint32_t>(0x59FBDC));
                    if (!R(a2))
                    {
                        if (int32_t(R.u32(a0) - R.u32(a1)) > 0)
                            g.write<uint8_t>(look + 3, R.u32(a0) - R.u32(a1));
                        else
                        {
                            g.write<uint8_t>(look + 6, 0);
                            g.write<uint8_t>(look + 3, 0);
                        }
                    }
                    else if (int32_t(R.u32(a0) + R.u32(a1)) < 80)
                        g.write<uint8_t>(look + 3, R.u32(a0) + R.u32(a1));
                    else
                    {
                        g.write<uint8_t>(look + 6, R.u32(a2));
                        g.write<uint8_t>(look + 3, 80);
                    }
                }
            }
            R.u64(v1, g.read<uint8_t>(look + 3));
            if (!R(v1))
            {
                R.u64(v0, 0);
                for (int i = 12; i <= 24; i += 4)
                    g.write<uint32_t>(look + i, 0);
                return false;
            }
            R.u64(v1, mode);
            if (mode == 5 && !g.read<uint8_t>(g.read<uint32_t>(R.u32(s4) + 4) + 116))
            {
                R.u64(v0, 0);
                return false;
            }
            return true;
        }

        // Mode 6 specifies two unsigned turns. Convert to radians and wrap at pi.
        void lookAngle(Regs R, Guest &g, uint16_t turn)
        {
            auto &f = R.c->f;
            R.s32(v1, 0x47800000);
            f[2] = ps2::fromInt(turn);
            f[1] = 0x1.921fb6p+2f;
            f[12] = ps2::mul(f[1], g.fdiv(f[2], 65536.0f));
            R.s32(v0, 0x40490FDB);
            f[0] = 0x1.921fb6p+1f;
            if (!R.compare(FPU_C_OLE_S(f[12], f[0])))
                f[12] = ps2::sub(f[12], f[1]);
            else
            {
                R.s32(v0, 0xC0490FDB);
                f[0] = ps2::neg(f[0]);
                if (R.compare(FPU_C_OLT_S(f[12], f[0])))
                    f[12] = ps2::add(f[12], f[1]);
            }
        }

        // Beyond the outer limit, suppress a reversal across zero. The two axes
        // have different lower limits. f0 and f22 retain the measured angles.
        void limitLook(Guest &g, Regs R)
        {
            auto &f = R.c->f;
            const uint32_t globals = R.u32(gp);
            f[2] = g.read<float>(globals - 32280);
            f[1] = ps2::neg(f[2]);
            R.s32(a1, 1);
            if (R.compare(FPU_C_OLT_S(f[0], f[1])))
            {
                f[1] = g.read<float>(globals - 32316);
                f[23] = ps2::neg(f[1]);
            }
            else if (R.compare(FPU_C_OLE_S(f[0], f[2])))
            {
                f[1] = ps2::neg(g.read<float>(globals - 32316));
                if (R.compare(FPU_C_OLT_S(f[0], f[1])))
                    f[23] = f[1];
                else if (R.compare(FPU_C_OLE_S(f[0], f[23])))
                    f[23] = f[0];
                R.u64(a1, 0);
            }
            f[2] = g.read<float>(globals - 32276);
            f[1] = ps2::neg(f[2]);
            R.s32(a0, 1);
            if (R.compare(FPU_C_OLT_S(f[22], f[1])))
                f[24] = ps2::neg(f[24]);
            else if (R.compare(FPU_C_OLE_S(f[22], f[2])))
            {
                f[1] = ps2::neg(f[24]);
                if (R.compare(FPU_C_OLT_S(f[22], f[1])))
                    f[24] = f[1];
                else if (R.compare(FPU_C_OLE_S(f[22], f[24])))
                    f[24] = f[22];
                R.u64(a0, 0);
            }
        }

        bool sameDirection(Regs R, float previous, float angle)
        {
            if (R.compare(FPU_C_OLE_S(previous, 0.0f)) && R.compare(FPU_C_OLT_S(angle, 0.0f)))
                return true;
            return !R.compare(FPU_C_OLT_S(previous, 0.0f)) && !R.compare(FPU_C_OLE_S(angle, 0.0f));
        }

        void smoothLook(Guest &g, Regs R, int axis, uint32_t addr)
        {
            auto *c = R.c;
            auto &f = c->f;
            f[5] = g.read<float>(addr);
            f[2] = FPU_ABS_S(ps2::sub(f[axis], f[5]));
            const uint32_t scale = 0x40278D36;
            std::memcpy(&f[0], &scale, 4);
            f[0] = g.fdiv(f[2], f[0]);
            if (!R.compare(FPU_C_OLE_S(f[0], f[20])))
                f[0] = f[20];
            R.s32(axis == 23 ? v1 : a0, 0x3D4CCCCD);
            R.s32(axis == 23 ? v0 : v1, 0x3F800000);
            f[4] = ps2::mul(f[0], f[0]);
            f[2] = 1;
            f[3] = 0.05f;
            c->f_acc = ps2::mul(f[21], ps2::sub(f[2], f[4]));
            f[0] = ps2::add(c->f_acc, ps2::mul(f[3], f[4]));
            f[0] = ps2::mul(f[1], f[0]);
            if (!R.compare(FPU_C_OLE_S(f[0], f[2])))
                f[0] = f[20];
            c->f_acc = ps2::mul(f[axis], f[0]);
            f[0] = ps2::add(c->f_acc, ps2::mul(f[5], ps2::sub(f[20], f[0])));
            g.write(addr, f[0]);
        }

        // 0x279920: construct world frames for bones 6 and 16, then measure the target
        // relative to the second origin in the first frame. v0 gates the final correction.
        Result computeLookRotation(Guest &g)
        {
            auto *c = g.ctx();
            Regs R{c};
            Frame frame{g, 464, 144, 7, 5};
            if (!frame.enter())
                return Result::Declined;
            const uint32_t sp = g.sp(), actor = R.u32(a0), look = R.u32(a1);
            auto &f = c->f;
            auto &vf = c->vu0_vf;
            R.u64(s4, R(a0));
            R.u64(s3, R(a1));
            R.u64(s2, R(a2));
            if (!advanceLook(g, R))
                return frame.leafReturn(0x27A290);
            auto node = [&] { return g.read<uint32_t>(g.read<uint32_t>(actor + 4)); };
            auto model = [&] { return g.read<uint32_t>(node() + 16); };
            auto bones = [&] {
                const uint32_t pair = g.read<uint32_t>(model() + 40);
                return g.read<uint32_t>(g.read<uint32_t>(pair + 4));
            };
            R.s32(v0, model());
            R.s32(s5, R.u32(v0) + 80);
            R.s32(v0, g.read<uint32_t>(R.u32(v0) + 44));
            R.s32(a0, g.read<uint32_t>(R.u32(v0) + 4));
            PES6_CALL(0x141000, 0x279B58);
            R.u64(s0, R(v0));
            f[20] = 1;
            for (int i = 0; i < 2; ++i)
            {
                const uint32_t out = sp + (i ? 336 : 400);
                const uint32_t position = R.u32(s0) + (i ? 1072 : 432);
                R.s32(i ? v0 : v1, 0x3F800000);
                R.s32(a0, out);
                R.u64(a1, R(s5));
                R.u64(a2, R(a0));
                if (i)
                {
                    R.s32(s5, sp + 384);
                    copyMatrix(g, out, bones() + 4352, {t1, t0, a3, v1});
                }
                else
                    copyMatrix(g, out, bones() + 1632, {t2, t1, t0, a3});
                for (int j = 0; j < 12; j += 4)
                {
                    f[0] = g.read<float>(position + j);
                    g.write(out + 48 + j, f[0]);
                }
                g.write(out + 60, 1.0f);
                PES6_CALL(0x103BB8, i ? 0x279C34 : 0x279BC8);
            }
            uint8_t mode = g.read<uint8_t>(look + 7);
            if (!mode)
                mode = g.read<uint8_t>(look + 6);
            R.u64(s0, mode);
            if (mode == 6)
            {
                lookAngle(R, g, g.read<uint16_t>(look + 10));
                R.s32(a0, sp + 272);
                R.s32(a1, 0x375B30);
                PES6_CALL(0x103F50, 0x279CF4);
                lookAngle(R, g, g.read<uint16_t>(look + 8));
                R.s32(a0, sp + 272);
                R.u64(a1, R(a0));
                PES6_CALL(0x1040A0, 0x279D90);
                R.s32(a0, sp + 272);
                R.s32(a1, sp + 336);
                R.u64(a2, R(a0));
                PES6_CALL(0x103BB8, 0x279DA0);
                for (int i = 0; i < 3; ++i)
                {
                    f[2 - i] = g.read<float>(sp + 272 + 4 * i);
                    g.write(sp + 256 + 4 * i, f[2 - i]);
                }
                R.s32(v1, sp + 256);
                R.s32(v0, 0x42C80000);
                vf[4] = vectorAt(g, sp + 256);
                vf[5] = _mm_castsi128_ps(g.reg128(v0));
                vf[6] = ps2::vmul(vf[4], ps2::bc<0>(vf[5]));
                g.write128(sp + 256, _mm_castps_si128(vf[6]));
                vf[4] = vectorAt(g, sp + 384);
                vf[5] = vectorAt(g, sp + 256);
                vf[6] = ps2::vadd(vf[4], vf[5]);
                g.write128(R.u32(s2) & ~15u, _mm_castps_si128(vf[6]));
            }
            else if (mode == 5)
            {
                R.s32(v0, node());
                R.s32(a0, g.read<uint32_t>(R.u32(v0) + 16));
                R.u64(a1, R(s2));
                R.u64(a2, R(s6));
                PES6_CALL(0x2794B0, 0x279E04);
                R.s32(v0, g.read<uint32_t>(actor + 4));
                R.u64(s1, 1);
                g.write<uint8_t>(R.u32(v0) + 116, 0);
            }
            else
            {
                R.s32(v0, 5);
                R.u64(a0, R(s4));
                R.u64(a1, R(s2));
                R.u64(a2, R(s0));
                PES6_CALL(0x279770, 0x279E20);
            }

            R.u64(v1, mode);
            if (mode != 4 && mode != 5)
                g.write<uint32_t>(R.u32(s6), 0x40490FDB);
            const uint32_t globals = R.u32(gp);
            auto limits = [&](uint32_t first, uint32_t second, float rate) {
                f[24] = g.read<float>(globals - first);
                f[23] = g.read<float>(globals - second);
                f[21] = rate;
            };
            switch (mode)
            {
            case 1: limits(32292, 22216, 0.4f); break;
            case 3: limits(32292, 32308, 0.4f); break;
            case 4: limits(22212, 32304, 0.4f); break;
            case 5: limits(32292, 22216, 0.3f); break;
            case 7: limits(32288, 32300, 0.5f); break;
            default: limits(32296, 32312, 0.3f); break;
            }
            R.s32(v0, sp + 240);
            difference(g, sp + 240, R.u32(s2), R.u32(s5));
            R.s32(a0, sp + 160);
            R.s32(a1, sp + 400);
            PES6_CALL(0x103C88, 0x279F1C);
            R.s32(v1, sp + 160);
            R.s32(v0, sp + 240);
            R.s32(a0, sp + 224);
            rotateDirection(g, sp + 224, sp + 160, sp + 240);
            R.s32(s2, sp + 228);
            R.s32(s0, sp + 232);
            f[13] = g.read<float>(sp + 228);
            f[12] = g.read<float>(sp + 232);
            PES6_CALL(0x11D610, 0x279F60);
            f[22] = f[0];
            f[1] = g.read<float>(sp + 232);
            f[0] = g.read<float>(sp + 228);
            c->f_acc = ps2::mul(f[1], f[1]);
            f[13] = FPU_SQRT_S(ps2::add(c->f_acc, ps2::mul(f[0], f[0])));
            f[0] = g.read<float>(sp + 224);
            f[12] = ps2::neg(f[0]);
            PES6_CALL(0x11D610, 0x279F88);
            limitLook(g, R);
            R.u64(v1, R(s1) & 255);
            R.s32(v0, 1);
            if (R(v1) == 1)
            {
                g.write(look + 16, f[23]);
                g.write(look + 12, f[24]);
            }
            else
            {
                f[2] = lookStep(g, R, v0, v1);
                R.s32(v0, 0x41000000);
                f[1] = g.fdiv(f[2], 8.0f);
                if (R(a1))
                {
                    f[3] = g.read<float>(look + 16);
                    f[2] = 0;
                }
                if (!R(a1) || sameDirection(R, f[3], f[0]))
                    smoothLook(g, R, 23, look + 16);
                if (R(a0))
                {
                    f[2] = g.read<float>(look + 12);
                    f[0] = 0;
                }
                R.u64(v0, !R(a0) || sameDirection(R, f[2], f[22]));
                smoothLook(g, R, 24, look + 12);
            }
            return frame.leafReturn(0x27A290);
        }

        // Both bones use the same matrix -> quaternion -> interpolation -> matrix sequence.
        bool blendLookMatrix(Guest &g, int original, uint32_t out, uint32_t site)
        {
            auto *c = g.ctx();
            Regs R{c};
            const uint32_t sp = g.sp();
            auto call = [&](uint32_t target, uint32_t offset) {
                c->branch_pc = site + offset;
                c->in_delay_slot = false;
                return g.call(target, site + offset);
            };
            R.s32(a0, sp + 240);
            R.u64(a1, R(original));
            if (!call(0x12BBD0, 0))
                return false;
            R.s32(a0, sp + 224);
            R.s32(a1, out);
            if (!call(0x12BBD0, 12))
                return false;
            R.s32(a0, sp + 208);
            R.s32(a1, sp + 240);
            R.s32(a2, sp + 224);
            c->f[12] = c->f[23];
            if (!call(0x12B610, 32))
                return false;
            R.s32(a0, out);
            R.s32(a1, sp + 208);
            return call(0x12BE80, 44);
        }

        void publishLookMatrix(Guest &g, uint32_t palette, uint32_t matrix, uint32_t scale)
        {
            auto &vf = g.ctx()->vu0_vf;
            vf[8] = vectorAt(g, scale);
            vf[4] = ps2::vmul(vectorAt(g, matrix), ps2::bc<0>(vf[8]));
            vf[5] = ps2::vmul(vectorAt(g, matrix + 16), ps2::bc<1>(vf[8]));
            vf[6] = ps2::vmul(vectorAt(g, matrix + 32), ps2::bc<2>(vf[8]));
            vf[7] = ps2::vmul(vectorAt(g, matrix + 48), ps2::bc<3>(vf[8]));
            for (int i = 0; i < 4; ++i)
                g.write128((palette + 16 * i) & ~15u, _mm_castps_si128(vf[4 + i]));
            g.write(palette + 60, 1.0f);
        }

        // 0x2791F8: project the remaining target direction onto the local xz plane.
        // qmfc2 leaves the squared components in the upper half of v1 even on a zero vector.
        bool correctLook(Guest &g)
        {
            auto *c = g.ctx();
            Regs R{c};
            auto &f = c->f;
            auto &vf = c->vu0_vf;
            const uint32_t sp = g.sp(), node = R.u32(s0), look = R.u32(s4);
            const uint32_t direction = sp + 256, matrix = sp + 368;
            R.u64(s1, g.read<uint32_t>(0x59FBD8) ? 1 : g.read<uint8_t>(node + 5));
            R.s32(a0, matrix);
            R.s32(a2, sp + 432);
            for (int i = 0; i < 12; i += 4)
            {
                f[0] = g.read<float>(R.u32(s3) + 48 + i);
                g.write(sp + 480 + i, f[0]);
            }
            g.write(sp + 492, f[21]);
            R.s32(v0, g.read<uint32_t>(node + 16));
            R.s32(a1, R.u32(v0) + 80);
            c->branch_pc = 0x279238;
            c->in_delay_slot = false;
            if (!g.call(0x103BB8, 0x279238))
                return false;
            R.s32(v0, g.read<uint32_t>(sp + 192));
            R.s32(v1, sp + 416);
            difference(g, direction, R.u32(v0), sp + 416);
            R.s32(a0, matrix);
            R.u64(a1, R(a0));
            c->branch_pc = 0x279260;
            c->in_delay_slot = false;
            if (!g.call(0x103C88, 0x279260))
                return false;
            R.s32(a0, direction);
            R.s32(v1, matrix);
            rotateDirection(g, direction, matrix, direction);
            f[0] = 0;
            g.write<uint32_t>(direction + 4, 0);
            vf[4] = vectorAt(g, direction);
            vf[5] = ps2::keepW(vf[4], ps2::vmul(vf[4], vf[4]));
            vf[5] = _mm_blend_ps(vf[5], ps2::vadd(vf[5], ps2::bc<1>(vf[5])), 1);
            vf[5] = _mm_blend_ps(vf[5], ps2::vadd(vf[5], ps2::bc<2>(vf[5])), 1);
            SET_GPR_VEC(c, v1, _mm_castps_si128(vf[5]));
            f[1] = _mm_cvtss_f32(vf[5]);
            const uint32_t globals = R.u32(gp);
            if (R.compare(FPU_C_EQ_S(f[0], f[1])))
            {
                if (R(s1) != 1)
                    R.u64(s7, 0);
                else
                    f[22] = f[0];
            }
            else
            {
                // The repeated length calculation yields the same vf5. The generated
                // VRSQRT at 0x2792F0 uses sqrtf and does not set the scalar divide flag.
                c->vu0_q = f[1] > 0.0f ? 1.0f / sqrtf(f[1]) : 0.0f;
                vf[4] = _mm_blend_ps(vf[4], ps2::vsub(vf[0], vf[0]), 8);
                vf[4] = ps2::keepW(vf[4], ps2::vmul(vf[4], _mm_set1_ps(c->vu0_q)));
                g.write128(direction, _mm_castps_si128(vf[4]));
                f[12] = g.read<float>(direction);
                if (R.compare(FPU_C_OLE_S(f[12], f[0])))
                {
                    if (R(s1) != 1)
                    {
                        f[0] = g.read<float>(globals - 22200);
                        if (R.compare(FPU_C_OLE_S(f[12], f[0])))
                            R.u64(s7, 0);
                    }
                    if (R(s7))
                    {
                        f[1] = g.read<float>(direction + 8);
                        f[0] = 0;
                        if (!R.compare(FPU_C_OLE_S(f[1], f[0])))
                        {
                            f[0] = g.read<float>(globals - 32284);
                            f[22] = ps2::neg(f[0]);
                        }
                        else
                            f[22] = g.read<float>(globals - 32284);
                    }
                }
                else if (R.compare(FPU_C_OLT_S(f[12], f[21])))
                {
                    f[23] = g.read<float>(globals - 32284);
                    c->branch_pc = 0x279370;
                    c->in_delay_slot = false;
                    if (!g.call(0x11D5E0, 0x279380))
                        return false;
                    f[22] = R.compare(FPU_C_OLE_S(f[0], f[23])) ? f[0] : f[23];
                    f[1] = g.read<float>(direction + 8);
                    f[0] = 0;
                    if (!R.compare(FPU_C_OLE_S(f[1], f[0])))
                        f[22] = ps2::neg(f[22]);
                }
                else
                    f[22] = f[0];
            }
            R.u64(a0, R(s1) & 255);
            R.s32(v1, 1);
            if (R(s7))
            {
                if (R(a0) == 1)
                    g.write(look + 20, f[22]);
                else
                {
                    R.s32(a0, 0x3F000000);
                    f[0] = lookStep(g, R, v1, a0);
                    f[1] = ps2::mul(0.5f, f[0]);
                    R.s32(v1, 0x41000000);
                    f[0] = g.fdiv(f[1], 8.0f);
                    if (!R.compare(FPU_C_OLE_S(f[0], f[21])))
                        f[0] = f[21];
                    f[1] = g.read<float>(look + 20);
                    c->f_acc = ps2::mul(f[22], f[0]);
                    f[0] = ps2::add(c->f_acc, ps2::mul(f[1], ps2::sub(f[21], f[0])));
                    g.write(look + 20, f[0]);
                }
            }
            return true;
        }

        // 0x278C30: blend the two orientations, carrying bone 16's offset through
        // the change of basis at bone 11 when both participate.
        Result applyLookRotation(Guest &g)
        {
            auto *c = g.ctx();
            Regs R{c};
            Frame frame{g, 496, 160, 9, 4};
            if (!frame.enter())
                return Result::Declined;
            auto &f = c->f;
            auto &vf = c->vu0_vf;
            const uint32_t sp = g.sp(), look = R.u32(a1);
            const uint32_t lower = sp + 304, rotation = sp + 368, upper = sp + 432;
            R.u64(s8, R(a0));
            R.u64(s7, R(a2));
            R.u64(s4, R(a1));
            R.s32(v1, g.read<uint32_t>(R.u32(a0) + 4));
            R.s32(s0, g.read<uint32_t>(R.u32(v1)));
            const uint32_t node = R.u32(s0);
            R.s32(v0, R.u32(v1) + 112);
            g.write128(sp + 176, g.reg128(v0));
            R.s32(v0, g.read<uint32_t>(g.read<uint32_t>(node + 16) + 44));
            R.s32(a0, g.read<uint32_t>(R.u32(v0) + 4));
            g.write(sp + 192, R.u32(a3));
            PES6_CALL(0x141000, 0x278C94);
            R.u64(a1, g.read<uint8_t>(look + 3));
            R.s32(s5, R.u32(v0) + 0x2C0);
            R.s32(s3, R.u32(v0) + 0x400);
            const uint32_t pair = g.read<uint32_t>(g.read<uint32_t>(node + 16) + 40);
            R.s32(s6, g.read<uint32_t>(g.read<uint32_t>(pair + 4)));
            R.s32(s2, R.u32(s6) + 11 * 0x110);
            R.s32(s1, R.u32(s6) + 16 * 0x110);
            if (R(a1) == 80)
                f[20] = 1;
            else
            {
                f[0] = 80;
                f[1] = g.fdiv(ps2::fromInt(R.u32(a1)), f[0]);
                if (!g.read<uint8_t>(look + 7))
                    f[20] = ps2::mul(f[1], f[1]);
                else
                {
                    f[2] = 1;
                    f[0] = 0;
                    f[1] = ps2::sub(f[2], f[1]);
                    c->f_acc = ps2::add(f[0], f[2]);
                    f[20] = ps2::sub(c->f_acc, ps2::mul(f[1], f[1]));
                }
            }
            R.s32(a0, 0x3F800000);
            f[21] = 1;
            f[2] = ps2::fromInt(g.read<uint8_t>(look + 4));
            f[1] = g.fdiv(f[2], 255.0f);
            f[23] = ps2::mul(f[20], ps2::sub(1.0f, f[1]));
            R.s32(v1, 0x38D1B717);
            f[0] = 0.0001f;
            if (R.compare(FPU_C_OLT_S(f[23], f[0])))
                copyMatrix(g, upper, R.u32(s1), {a2, a1, a0, v1});
            else
            {
                R.u64(v0, g.read<uint8_t>(R.u32(s8)));
                if (R(v0))
                {
                    R.u64(v0, g.read<uint8_t>(node + 0x1BA));
                    R.u64(at, R(v0) < 2);
                    R.u64(s8, R(at));
                }
                else
                    R.u64(s8, 0);
                auto scales = [&] { return g.read<uint32_t>(g.read<uint32_t>(node + 16) + 240); };
                if (R(s8))
                {
                    const uint32_t origin = R.u32(s2) + 48;
                    f[3] = g.read<float>(origin + 4);
                    f[2] = g.read<float>(look + 16);
                    f[4] = g.read<float>(origin);
                    f[5] = 0;
                    for (int i = 0; i < 16; i += 4)
                        g.write(sp + 288 + i, g.read<float>(origin + i));
                    if (R.compare(FPU_C_OLT_S(f[2], f[5])))
                    {
                        f[1] = ps2::neg(g.read<float>(R.u32(gp) - 32316));
                        f[5] = g.fdiv(f[2], f[1]);
                        if (!R.compare(FPU_C_OLE_S(f[5], 1.0f)))
                            f[5] = 1;
                    }
                    R.s32(v0, 0xC1200000);
                    R.s32(v1, 0x3C8EFA35);
                    R.s32(a0, rotation);
                    R.s32(a1, 0x375B30);
                    f[0] = ps2::mul(-10.0f, f[5]);
                    const uint32_t radians = R.u32(v1);
                    std::memcpy(&f[1], &radians, 4);
                    f[12] = ps2::mul(f[1], f[0]);
                    PES6_CALL(0x103F50, 0x278E9C);
                    R.s32(a0, lower);
                    R.s32(a1, R.u32(s6) + 1632);
                    R.s32(a2, 0x3AB920);
                    PES6_CALL(0x103BB8, 0x278EB0);
                    R.s32(a0, lower);
                    R.s32(a2, rotation);
                    R.u64(a1, R(a0));
                    PES6_CALL(0x103BB8, 0x278EC0);
                    R.s32(v0, 0x3F7FF972);
                    f[0] = 0.9999f;
                    if (R.compare(FPU_C_OLT_S(f[23], f[0])) && !blendLookMatrix(g, s2, lower, 0x278EE8))
                        return Result::Resumed;
                    R.s32(a0, 0x3F800000);
                    for (int i = 0; i < 3; ++i)
                    {
                        f[2 - i] = g.read<float>(sp + 288 + 4 * i);
                        g.write(lower + 48 + 4 * i, f[2 - i]);
                    }
                    g.write(lower + 60, 1.0f);
                    R.s32(v0, lower);
                    R.s32(v1, scales());
                    publishLookMatrix(g, R.u32(s5), lower, R.u32(v1) + 176);
                }

                R.s32(s5, sp + 276);
                for (int i = 0; i < 4; ++i)
                {
                    f[3 - i] = g.read<float>(R.u32(s1) + 48 + 4 * i);
                    g.write(sp + 272 + 4 * i, f[3 - i]);
                }
                SET_GPR_VEC(c, v0, g.read<__m128i>(sp + 176));
                c->branch_pc = 0x278FB0;
                c->in_delay_slot = false;
                bool explicitAngle = R(v0);
                if (explicitAngle)
                {
                    f[12] = g.read<float>(R.u32(v0));
                    R.s32(v0, 0xBFC90FDB);
                    f[0] = -0x1.921fb6p+0f;
                    explicitAngle = R.compare(FPU_C_OLE_S(f[0], f[12]));
                    if (explicitAngle)
                    {
                        R.s32(v0, 0x3FC90FDB);
                        f[0] = 0x1.921fb6p+0f;
                        explicitAngle = R.compare(FPU_C_OLE_S(f[12], f[0]));
                    }
                }
                R.s32(a0, rotation);
                R.s32(a1, 0x375B30);
                if (explicitAngle)
                    PES6_CALL(0x103FF8, 0x278FFC);
                else
                {
                    f[3] = g.read<float>(look + 12);
                    f[2] = ps2::mul(g.read<float>(look + 16), f[3]);
                    f[1] = ps2::mul(2.0f, f[2]);
                    R.s32(v0, 0x40490FDB);
                    f[0] = 0x1.921fb6p+1f;
                    f[12] = g.fdiv(f[1], f[0]);
                    if (!g.call(0x103FF8, 0x279048))
                        return Result::Resumed;
                }
                f[12] = g.read<float>(look + 16);
                R.s32(a0, rotation);
                R.u64(a1, R(a0));
                PES6_CALL(0x103F50, 0x279058);
                f[0] = g.read<float>(look + 12);
                R.s32(a0, rotation);
                R.u64(a1, R(a0));
                f[12] = ps2::neg(f[0]);
                PES6_CALL(0x1040A0, 0x27906C);
                R.s32(a1, R.u32(s6) + 1632);
                R.s32(a0, upper);
                R.s32(a2, 0x3AB960);
                PES6_CALL(0x103BB8, 0x279080);
                R.s32(a0, upper);
                R.s32(a2, rotation);
                R.u64(a1, R(a0));
                PES6_CALL(0x103BB8, 0x279090);
                R.s32(v1, 0x3F7FF972);
                f[0] = 0.9999f;
                if (R.compare(FPU_C_OLT_S(f[23], f[0])) && !blendLookMatrix(g, s1, upper, 0x2790B8))
                    return Result::Resumed;
                if (R(s8))
                {
                    R.s32(v1, sp + 272);
                    R.s32(v0, sp + 288);
                    difference(g, sp + 256, sp + 272, sp + 288);
                    R.u64(a1, R(s2));
                    R.s32(a0, rotation);
                    PES6_CALL(0x103C88, 0x279114);
                    R.s32(a1, sp + 256);
                    rotateDirection(g, sp + 256, rotation, sp + 256);
                    rotateDirection(g, sp + 256, lower, sp + 256);
                    vf[4] = vectorAt(g, sp + 288);
                    vf[5] = vectorAt(g, sp + 256);
                    vf[6] = ps2::vadd(vf[4], vf[5]);
                    g.write128(sp + 272, _mm_castps_si128(vf[6]));
                }
                R.s32(a1, 0x3F800000);
                for (int i = 0; i < 3; ++i)
                {
                    f[2 - i] = g.read<float>(sp + 272 + 4 * i);
                    g.write(upper + 48 + 4 * i, f[2 - i]);
                }
                g.write(upper + 60, 1.0f);
                R.s32(v1, upper);
                R.s32(a0, scales());
                publishLookMatrix(g, R.u32(s3), upper, R.u32(a0) + 256);
            }
            if (R(s7) && !correctLook(g))
                return Result::Resumed;
            f[1] = ps2::mul(f[20], g.read<float>(look + 20));
            f[0] = g.fdiv(f[1], g.read<float>(R.u32(gp) - 32284));
            g.write(look + 24, f[0]);
            return frame.leafReturn(0x27949C);
        }
#undef PES6_CALL
#undef PES6_BACK
    }

    void addAnim2Rewrites()
    {
        // All nine dispatch guest calls. Use windowed verification for the variable-length
        // walks and whole RAM for the indirect outputs. Stack budgets include callees.
        auto pose = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t stack, uint32_t returns = 0) {
            Rewrite r{name, "anim2", addr, fn, false, 400000, 50000, stack, returns, {}};
            r.wholeRam = true;
            add(r);
        };
        pose("Pes6Anim_LoadIndexedKeyframes", 0x130BC0, loadIndexedKeyframes, 208);
        pose("Pes6Anim_UpdateActor", 0x27ADB0, updateActor, 672);
        pose("Pes6Anim_UpdateMatchActors", 0x27AB50, updateMatchActors, 1216);
        pose("Pes6Player_UpdateLookTask", 0x278610, updateLookTask, 1248);
        pose("Pes6Player_UpdateLookDirections", 0x27A2A0, updateLookDirections, 1232);
        pose("Pes6Player_ComputeLookRotation", 0x279920, computeLookRotation, 1040, 1u << v0);
        pose("Pes6Player_ApplyLookRotation", 0x278C30, applyLookRotation, 1168);
        pose("Pes6Anim_UpdateActorMorph", 0x1B36A0, updateActorMorph, 352);
        pose("Pes6Anim_EvaluateActorMorph", 0x1B3820, evaluateActorMorph, 272, 1u << v0);
    }
}
