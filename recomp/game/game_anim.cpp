// Resident animation pipeline (FRAME_MAP §6). The actor loop 0x27AB50 -> 0x27ADB0 -> 0x1314F0
// advances a controller, finds its interval (0x130370), decodes keys (0x1304E0 or 0x130BC0)
// and interpolates a local pose (0x1316F0). 0x132500 handles pending mirrors (0x131D40 ->
// 0x132280 -> 0x1322C0), builds matrices as needed (0x1326D0) and snapshots local rotations.
//
// Controller: +00 first bone, +04 clip, +08 time, +0C step, +10 end, +14 transition offset,
// +1C started, +1D flags (1 local, 2 accumulated, 4 matrices, 8 mirrored, 40 request, 80 skip),
// +1E transition, +1F desired mirror. Clip: +04 format and flags, +08 duration, +10 relative
// offset to a count followed by {float endTime, u32 dataOffset} entries. Offsets are clip-relative.
// Bone: +00 matrix, +40/+50 local T/Q, +60/+70 accumulated Q/T, +80/+90 Q keys, +A0/+B0 T keys,
// +C0/+C4 rotation duration/elapsed, +C8/+CC translation duration/elapsed, +D0 saved local Q,
// +E0 mirror basis, +101 mirror class, +102 visited, +103 channel flags, +104 next, +108 parent,
// +10C mirror partner. Vectors and quaternions are four floats in x,y,z,w order.
#include "ps2_math.h"
#include "rewrite.h"

namespace pes6::rewrite
{
    namespace
    {
        enum : int
        {
            at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, s0 = 16, s1, s2, s3, spr = 29, ra = 31
        };
        constexpr uint32_t localT = 0x40, localQ = 0x50, worldQ = 0x60, worldT = 0x70;
        constexpr uint32_t nextBone = 0x104, parentBone = 0x108, mirrorPartner = 0x10C;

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
                    g.write128(sp + raOffset - 16 * (saved - i), g.reg128(s0 + i));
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
                    SET_GPR_VEC(c, s0 + i, g.read<__m128i>(sp + raOffset - 16 * (saved - i)));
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

        // 0x130370: a0 controller, a1 clip, f12 sample time. a2 points at the selected end key.
        Result findKeyframeInterval(Guest &g)
        {
            auto *c = g.ctx();
            Regs R{c};
            const uint32_t clip = R.u32(a1);
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter())
                return Result::Declined;
            auto &f = c->f;
            f[0] = 0;
            if (R.compare(FPU_C_OLT_S(f[12], f[0])))
            {
                f[12] = f[0];
                PES6_BACK(0x1304C4, 0x13039C);
            }
            else
            {
                f[0] = g.read<float>(clip + 8);
                if (!R.compare(FPU_C_OLE_S(f[12], f[0])))
                    f[12] = f[0];
            }

            const uint32_t table = clip + g.read<uint32_t>(clip + 16);
            const uint32_t count = g.read<uint32_t>(table);
            R.s32(v1, table);
            R.s32(v0, count);
            R.s32(a2, table + 4);
            R.u64(at, R(v0) < 2);
            if (!R(at))
            {
                R.u64(at, R(v0) < 6);
                if (R(at)) // Short tables scan at most count - 2 entries.
                {
                    R.s32(v1, count - 2);
                    R.u64(at, count > 2);
                    R.u64(a3, 0);
                    while (R(a3) < R(v1))
                    {
                        f[0] = g.read<float>(R.u32(a2));
                        if (!R.compare(FPU_C_OLT_S(f[0], f[12])))
                            break;
                        R.s32(a3, R.u32(a3) + 1);
                        R.u64(v0, R(a3) < R(v1));
                        R.s32(a2, R.u32(a2) + 8);
                        if (R(v0))
                            PES6_BACK(0x1303E8, 0x1303D0);
                    }
                }
                else
                {
                    // Binary search excludes the last entry. An exact hit skips the sentinel test.
                    R.s32(a3, count - 1);
                    bool exact = false;
                    while (int32_t(R.u32(a3)) > 0)
                    {
                        const uint32_t mid = R.u32(a3) / 2;
                        R.s32(v1, mid);
                        R.s32(v0, R.u32(a2) + 8 * mid);
                        f[0] = g.read<float>(R.u32(v0));
                        if (R.compare(FPU_C_EQ_S(f[12], f[0])))
                        {
                            R.u64(a2, R(v0));
                            exact = true;
                            break;
                        }
                        if (R.compare(FPU_C_OLT_S(f[12], f[0])))
                            R.u64(a3, R(v1));
                        else
                        {
                            R.s32(a3, R.u32(a3) - mid - 1);
                            R.s32(v0, 8 * (mid + 1));
                            R.s32(a2, R.u32(a2) + R.u32(v0));
                        }
                        if (int32_t(R.u32(a3)) > 0 && g.backEdge(0x130404))
                            return Result::Resumed;
                    }
                    if (!exact)
                    {
                        f[1] = g.read<float>(R.u32(a2));
                        f[0] = 0;
                        if (R.compare(FPU_C_EQ_S(f[0], f[1])))
                        {
                            R.s32(v0, R.u32(a2) - 8);
                            PES6_BACK(0x1304CC, 0x130490);
                        }
                        else if (R.compare(FPU_C_OLT_S(f[1], f[12])))
                            R.s32(v0, R.u32(a2) + 8);
                        else
                            R.u64(v0, R(a2));
                        R.u64(a2, R(v0));
                    }
                }
            }
            const uint32_t format = g.read<uint32_t>(clip + 4) >> 28;
            R.s32(v1, 4 * format);
            R.s32(v0, g.read<uint32_t>(0x375C20 + R.u32(v1)));
            if (!indirect(g, R.u32(v0), 0x1304B4))
                return Result::Resumed;
            return frame.leafReturn(0x1304D8);
        }

        // 0x1304E0: two stream cursors shared by the per-bone rotation and translation decoders.
        Result loadBoneKeyframes(Guest &g)
        {
            auto *c = g.ctx();
            Regs R{c};
            Frame frame{g, 96, 80, 4, 2};
            if (!frame.enter())
                return Result::Declined;
            const uint32_t controller = R.u32(a0), clip = R.u32(a1), key = R.u32(a2);
            auto &f = c->f;
            const uint32_t flags = g.read<uint32_t>(clip + 4);
            R.u64(t1, flags & 8);
            R.u64(v1, flags & 2);
            if (R(t1))
            {
                R.s32(t0, g.read<int8_t>(controller + 29));
                R.u64(a3, R(t0) | uint64_t(-128));
                g.write<uint8_t>(controller + 29, R.u32(a3));
                PES6_BACK(0x130704, 0x130510);
            }
            R.s32(a3, clip + g.read<uint32_t>(clip + 16) + 4);
            const bool first = R(a2) == R(a3);
            f[2] = first ? 0.0f : g.read<float>(key - 8);
            R.u64(t2, first);
            if (first)
                PES6_BACK(0x130710, 0x13052C);
            f[1] = g.read<float>(key);
            R.s32(a3, g.read<uint32_t>(key + 4));
            f[0] = 0;
            f[20] = ps2::sub(f[12], f[2]); // elapsed
            f[21] = ps2::sub(f[1], f[2]);  // duration
            R.s32(t0, clip + R.u32(a3));
            if (R.compare(FPU_C_EQ_S(f[0], f[21])))
                R.u64(a3, R(t0));
            else
                R.s32(a3, clip + g.read<uint32_t>(key + 12));

            const uint32_t format = g.read<uint32_t>(clip + 4) >> 28;
            const uint32_t translation = R(v1) ? 0x130750 : 0x130970;
            R.s32(s2, R(t1) ? 0 : (R(v1) ? 0x130A50 : 0x130B50));
            R.u64(s0, 0);
            R.u64(s1, 0);
            R.s32(a2, format);
            R.s32(a1, 1); // last comparison on the unsupported path
            switch (format)
            {
            case 1:
            case 3:
                if (format == 1 || first)
                {
                    R.s32(s0, 0x130970);
                    R.s32(s1, translation);
                }
                break;
            case 2:
            case 4:
                R.s32(s0, 0x130970);
                if (format == 4 && first)
                    R.s32(s1, translation);
                break;
            case 5:
                break;
            default:
                return frame.leafReturn(0x13073C);
            }
            R.s32(a1, 0x400000);
            R.s32(v1, 0x400000);
            g.write(0x3FB788, R.u32(t0));
            g.write(0x3FB78C, R.u32(a3));
            R.s32(s3, g.read<uint32_t>(controller));
            while (R(s3))
            {
                const uint32_t bone = R.u32(s3);
                R.u64(a0, R(s3));
                c->branch_pc = 0x130688;
                c->in_delay_slot = false;
                if (!indirect(g, R.u32(s2), 0x130688))
                    return Result::Resumed;
                g.write(bone + 0xC0, f[21]);
                g.write(bone + 0xC4, f[20]);
                R.u64(v1, g.read<uint8_t>(bone + 0x103) & 0x80);
                const bool special = R(v1) != 0;
                const uint32_t decoder = R.u32(special ? s0 : s1);
                if (decoder)
                {
                    R.u64(a0, R(s3));
                    const uint32_t site = special ? 0x1306B0 : 0x1306D0;
                    c->branch_pc = site;
                    c->in_delay_slot = false;
                    if (!indirect(g, decoder, site))
                        return Result::Resumed;
                    g.write(bone + 0xC8, f[21]);
                    g.write(bone + 0xCC, f[20]);
                }
                else
                {
                    g.write<uint32_t>(bone + 0xC8, 0);
                    if (!special)
                        PES6_BACK(0x130718, 0x1306E0);
                }
                R.s32(s3, g.read<uint32_t>(bone + nextBone));
                if (R(s3) && g.backEdge(0x130688))
                    return Result::Resumed;
            }
            return frame.leafReturn(0x13073C);
        }

        // Scalar quaternion copies leave x,y,z,w in f3,f2,f1,f0. Translation copies use lq/sq.
        void copyQuaternion(Guest &g, uint32_t out, uint32_t src)
        {
            for (int i = 0; i < 4; ++i)
                g.ctx()->f[3 - i] = g.read<float>(src + 4 * i);
            for (int i = 0; i < 4; ++i)
                g.write(out + 4 * i, g.fpr(3 - i));
        }

        void copyTranslation(Guest &g, uint32_t out, uint32_t src)
        {
            SET_GPR_VEC(g.ctx(), v1, g.read<__m128i>(src & ~15u));
            g.write128(out & ~15u, g.reg128(v1));
        }

        void negateComponent(Guest &g, uint32_t addr)
        {
            g.ctx()->f[0] = ps2::neg(g.read<float>(addr));
            g.write(addr, g.fpr(0));
        }

        __m128 vectorAt(Guest &g, uint32_t addr)
        {
            return _mm_castsi128_ps(g.read<__m128i>(addr & ~15u));
        }

        // f23 = |dot|, f25 = fraction. The two trig calls use the game's own approximations.
        bool blendRotation(Guest &g, uint32_t bone)
        {
            auto *c = g.ctx();
            Regs R{c};
            auto &f = c->f;
            f[25] = g.fdiv(f[0], f[1]);
            f[0] = ps2::sub(f[21], f[23]);
            if (R.compare(FPU_C_OLE_S(f[0], f[20]))) // nearly parallel
                f[0] = ps2::sub(f[21], f[25]);
            else
            {
                f[0] = 0;
                c->f_acc = ps2::add(f[0], f[21]);
                f[0] = ps2::sub(c->f_acc, ps2::mul(f[23], f[23]));
                f[24] = FPU_SQRT_S(f[0]); // sin(angle)
                f[13] = f[23];
                f[12] = f[24];
                c->branch_pc = 0x131848;
                c->in_delay_slot = false;
                if (!g.call(0x152EA0, 0x131848))
                    return false;
                f[12] = ps2::mul(f[25], f[0]);
                c->branch_pc = 0x131850;
                if (!g.call(0x152DB0, 0x131850))
                    return false;
                f[25] = g.fdiv(f[0], f[24]); // second weight
                f[1] = 0;
                c->f_acc = ps2::add(f[1], f[21]);
                f[0] = ps2::sub(c->f_acc, ps2::mul(f[0], f[0]));
                f[0] = FPU_SQRT_S(f[0]);
                c->f_acc = ps2::add(f[1], f[0]);
                f[0] = ps2::sub(c->f_acc, ps2::mul(f[23], f[25])); // first weight
            }
            if (R(s2))
                f[25] = ps2::neg(f[25]);

            // mfc1 sign-extends each weight into the low 64 bits. qmtc2 takes all 128.
            auto &vf = c->vu0_vf;
            vf[4] = vectorAt(g, bone + 0x80);
            vf[5] = vectorAt(g, bone + 0x90);
            uint32_t weights[2];
            std::memcpy(&weights[0], &f[0], 4);
            std::memcpy(&weights[1], &f[25], 4);
            SET_GPR_U32(c, t0, weights[0]);
            SET_GPR_U32(c, t1, weights[1]);
            vf[6] = _mm_castsi128_ps(g.reg128(t0));
            vf[7] = _mm_castsi128_ps(g.reg128(t1));
            c->vu0_acc = ps2::vmul(vf[4], ps2::bc<0>(vf[6]));
            vf[12] = ps2::vadd(c->vu0_acc, ps2::vmul(vf[5], ps2::bc<0>(vf[7])));
            g.write128((bone + localQ) & ~15u, _mm_castps_si128(vf[12]));
            return true;
        }

        // 0x1316F0: local rotation on the short arc and linear translation.
        Result interpolateLocalPose(Guest &g)
        {
            auto *c = g.ctx();
            Regs R{c};
            Frame frame{g, 96, 80, 3, 6};
            if (!frame.enter())
                return Result::Declined;
            auto &f = c->f;
            const uint32_t controller = R.u32(a0);
            R.u64(s0, R(a0));
            R.s32(a0, g.read<int8_t>(controller + 29));
            R.u64(v1, R(a0) & 0x80);
            if (R(v1))
                return frame.leafReturn(0x131A30);
            R.u64(v1, R(a0) | uint64_t(-128));
            g.write<uint8_t>(controller + 29, R.u32(v1));
            R.s32(v1, g.read<int8_t>(controller + 29));
            R.u64(v0, (R(v1) & uint64_t(-64)) | 1);
            g.write<uint8_t>(controller + 29, R.u32(v0));
            R.s32(a0, g.read<uint32_t>(controller + 4));
            PES6_CALL(0x1314B0, 0x131750);
            R.s32(s1, g.read<uint32_t>(controller));
            R.u64(s0, R(v0) != 0); // format interpolates translations on every bone
            if (R(s1))
            {
                f[21] = 1;
                f[22] = 0;
                R.s32(v1, 0x3727C5AC);
                const uint32_t epsilon = R.u32(v1);
                std::memcpy(&f[20], &epsilon, 4);
            }
            while (R(s1))
            {
                const uint32_t bone = R.u32(s1);
                f[0] = g.read<float>(bone + 0xC0);
                bool start = R.compare(FPU_C_OLE_S(f[0], f[22]));
                if (!start)
                {
                    f[0] = g.read<float>(bone + 0xC4);
                    start = R.compare(FPU_C_EQ_S(f[22], f[0]));
                }
                if (start)
                    copyQuaternion(g, bone + localQ, bone + 0x80);
                else
                {
                    R.s32(a0, bone + 0x80);
                    R.s32(a1, bone + 0x90);
                    PES6_CALL(0x12BEF0, 0x1317CC);
                    const bool flip = R.compare(FPU_C_OLT_S(f[0], f[22]));
                    f[23] = flip ? ps2::neg(f[0]) : f[0];
                    R.u64(s2, flip);
                    f[1] = g.read<float>(bone + 0xC0);
                    f[0] = g.read<float>(bone + 0xC4);
                    if (R.compare(FPU_C_OLT_S(f[0], f[1])))
                    {
                        if (!blendRotation(g, bone))
                            return Result::Resumed;
                    }
                    else if (!flip)
                        copyQuaternion(g, bone + localQ, bone + 0x90);
                    else
                    {
                        for (int i = 0; i < 4; ++i)
                        {
                            f[0] = ps2::neg(g.read<float>(bone + 0x90 + 4 * i));
                            g.write(bone + localQ + 4 * i, f[0]);
                        }
                    }
                }

                // Root-only formats skip the duration and zero-time guards for the root.
                const bool allBones = R(s0) != 0;
                if (!allBones)
                    R.s32(v1, g.read<uint32_t>(bone + parentBone));
                bool useFirst = !allBones && R(v1);
                if (!useFirst)
                {
                    f[1] = g.read<float>(bone + 0xC8);
                    useFirst = allBones && R.compare(FPU_C_OLE_S(f[1], f[22]));
                    if (!useFirst)
                    {
                        f[0] = g.read<float>(bone + 0xCC);
                        useFirst = allBones && R.compare(FPU_C_EQ_S(f[22], f[0]));
                    }
                }
                if (useFirst)
                    copyTranslation(g, bone + localT, bone + 0xA0);
                else if (R.compare(FPU_C_OLT_S(f[0], f[1])))
                {
                    f[12] = g.fdiv(f[0], f[1]);
                    R.s32(a0, bone + localT);
                    R.s32(a1, bone + 0xB0);
                    R.s32(a2, bone + 0xA0);
                    PES6_CALL(0x103D80, allBones ? 0x131980 : 0x1319E0);
                }
                else
                    copyTranslation(g, bone + localT, bone + 0xB0);
                R.s32(s1, g.read<uint32_t>(bone + nextBone));
                if (R(s1) && g.backEdge(0x13177C))
                    return Result::Resumed;
            }
            return frame.leafReturn(0x131A30);
        }

        // 0x1314F0: a1 permits wrapping. v0 signals a clamped end or a completed transition.
        Result evaluateClip(Guest &g)
        {
            auto *c = g.ctx();
            Regs R{c};
            Frame frame{g, 80, 64, 3, 1};
            if (!frame.enter())
                return Result::Declined;
            auto &f = c->f;
            const uint32_t controller = R.u32(a0), time = controller + 8, flags = controller + 29;
            R.u64(s2, R(a0));
            R.u64(s1, R(a1));
            R.s32(v0, g.read<uint32_t>(controller + 4));
            R.u64(s0, 0);
            if (!R(v0))
            {
                R.s32(v1, g.read<int8_t>(flags));
                g.write<uint8_t>(flags, (R.u32(v1) & 0xC0) | 1);
            }
            else
            {
                R.s32(v0, g.read<int8_t>(controller + 28));
                if (R(v0))
                {
                    f[12] = g.read<float>(controller + 12);
                    if (!g.call(0x131B60, 0x131614))
                        return Result::Resumed;
                    f[1] = g.read<float>(time);
                    f[0] = ps2::add(f[1], f[0]);
                    g.write(time, f[0]);
                    PES6_BACK(0x131624, 0x131530);
                }
                else
                {
                    R.s32(v0, 1);
                    g.write<uint8_t>(controller + 28, 1);
                }
                f[13] = g.read<float>(controller + 16);
                f[12] = g.read<float>(time);
                if (R.compare(FPU_C_OLT_S(f[12], f[13])))
                {
                    f[0] = 0;
                    if (R.compare(FPU_C_OLT_S(f[12], f[0])))
                    {
                        if (R(s1))
                        {
                            if (!g.call(0x11D628, 0x131688))
                                return Result::Resumed;
                            g.write(time, f[0]);
                            f[1] = g.read<float>(controller + 16);
                            f[0] = g.read<float>(time);
                            f[0] = ps2::add(f[0], f[1]);
                            g.write(time, f[0]);
                            PES6_BACK(0x1316A0, 0x131564);
                        }
                        else
                            g.write(time, f[0]);
                    }
                }
                else
                {
                    R.s32(v0, g.read<int8_t>(controller + 30));
                    if (R(v0))
                    {
                        f[1] = g.read<float>(controller + 20);
                        R.s32(a0, g.read<uint32_t>(controller + 4));
                        f[0] = ps2::sub(f[12], f[13]);
                        R.s32(s0, 1);
                        f[20] = ps2::add(f[1], f[0]);
                        PES6_CALL(0x1314E0, 0x131654);
                        f[12] = f[20];
                        g.write(controller + 16, f[0]);
                        f[13] = f[0];
                        PES6_CALL(0x11D628, 0x131664);
                        g.write(time, f[0]);
                        g.write<uint8_t>(controller + 30, 0);
                        PES6_BACK(0x131670, 0x131564);
                    }
                    else if (R(s1))
                    {
                        if (!g.call(0x11D628, 0x131678))
                            return Result::Resumed;
                        g.write(time, f[0]);
                        PES6_BACK(0x131680, 0x131564);
                    }
                    else
                    {
                        g.write(time, f[13]);
                        R.s32(s0, 1);
                        PES6_BACK(0x131640, 0x131564);
                    }
                }

                R.s32(v0, g.read<int8_t>(controller + 30));
                if (R(v0)) // transition already has both keys
                {
                    R.s32(v0, g.read<uint32_t>(controller));
                    while (R(v0))
                    {
                        const uint32_t bone = R.u32(v0);
                        f[0] = g.read<float>(time);
                        g.write(bone + 0xCC, f[0]);
                        f[0] = g.read<float>(time);
                        g.write(bone + 0xC4, f[0]);
                        R.s32(v0, g.read<uint32_t>(bone + nextBone));
                        if (R(v0) && g.backEdge(0x13157C))
                            return Result::Resumed;
                    }
                }
                else
                {
                    R.u64(v0, g.read<uint8_t>(flags) & 0x3F);
                    g.write<uint8_t>(flags, R.u32(v0));
                    R.s32(a1, g.read<uint32_t>(controller + 4));
                    f[12] = g.read<float>(time);
                    R.u64(a0, R(s2));
                    PES6_CALL(0x130370, 0x1316B8);
                    if (g.backEdge(0x131598))
                        return Result::Resumed;
                }
                R.u64(a0, R(s2));
                PES6_CALL(0x1316F0, 0x131598);
            }
            if (g.read<int8_t>(controller + 31))
                g.write<uint8_t>(flags, g.read<uint8_t>(flags) | 0x40);
            else
            {
                R.s32(v1, g.read<int8_t>(flags));
                g.write<uint8_t>(flags, R.u32(v1) & 0xBF);
            }
            R.u64(v0, R(s0));
            return frame.leafReturn(0x1316DC);
        }

        // 0x131D40: defer mirroring during a transition.
        Result applyMirrorChange(Guest &g)
        {
            auto *c = g.ctx();
            Regs R{c};
            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter())
                return Result::Declined;
            const uint32_t controller = R.u32(a0);
            R.s32(v1, g.read<int8_t>(controller + 30));
            R.u64(s0, R(a0));
            if (!R(v1))
            {
                const uint8_t flags = g.read<uint8_t>(controller + 29);
                R.u64(a1, (flags & 0x40) != 0);
                R.u64(v1, R(a1) ^ ((flags & 8) != 0));
                if (R(v1))
                {
                    if (!g.call(0x132280, 0x131D80))
                        return Result::Resumed;
                    R.s32(v1, g.read<int8_t>(controller + 29) ^ 8);
                    g.write<uint8_t>(controller + 29, R.u32(v1));
                }
            }
            return frame.leafReturn(0x131D9C);
        }

        // 0x132280: ensure accumulated transforms, reflect them, invalidate the matrix cache.
        Result mirrorPose(Guest &g)
        {
            auto *c = g.ctx();
            Regs R{c};
            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter())
                return Result::Declined;
            R.u64(s0, R(a0));
            PES6_CALL(0x131DB0, 0x13228C);
            R.s32(a0, g.read<uint32_t>(R.u32(s0)));
            PES6_CALL(0x1322C0, 0x132294);
            R.s32(a0, g.read<int8_t>(R.u32(s0) + 29));
            R.u64(v1, (R(a0) & uint64_t(-64)) | 2);
            g.write<uint8_t>(R.u32(s0) + 29, R.u32(v1));
            return frame.leafReturn(0x1322B8);
        }

        void reflectVector(Guest &g, uint32_t out, uint32_t src, uint32_t mask)
        {
            auto &vf = g.ctx()->vu0_vf;
            vf[4] = vectorAt(g, src);
            vf[5] = vectorAt(g, mask);
            vf[6] = ps2::vmul(vf[4], vf[5]);
            g.write128(out & ~15u, _mm_castps_si128(vf[6]));
        }

        // 0x1322C0: accumulate with a half-turn about Y at the root, then swap mirror pairs.
        Result mirrorBoneTransforms(Guest &g)
        {
            auto *c = g.ctx();
            Regs R{c};
            Frame frame{g, 112, 48, 2, 1};
            if (!frame.enter())
                return Result::Declined;
            const uint32_t sp = g.sp();
            auto &f = c->f;
            R.u64(s1, R(a0));
            R.u64(s0, R(s1));
            if (R(s0))
            {
                R.s32(v0, 0x3F800000);
                f[20] = 1;
            }
            while (R(s0))
            {
                const uint32_t bone = R.u32(s0);
                R.s32(v0, g.read<uint32_t>(bone + parentBone));
                R.s32(a0, bone + worldQ);
                R.s32(a2, bone + localQ);
                if (!R(v0))
                {
                    R.s32(a1, 0x375C40);
                    PES6_CALL(0x12BFE0, 0x132300);
                    g.write(bone + localT + 12, f[20]);
                    copyTranslation(g, bone + worldT, bone + localT);
                    negateComponent(g, bone + worldT);
                    negateComponent(g, bone + worldT + 8);
                }
                else
                {
                    R.s32(a1, R.u32(v0) + worldQ);
                    PES6_CALL(0x12BFE0, 0x132338);
                    R.s32(v0, g.read<uint32_t>(bone + parentBone));
                    R.s32(a0, bone + worldT);
                    R.s32(a2, bone + localT);
                    R.s32(a1, R.u32(v0) + worldQ);
                    PES6_CALL(0x12BF70, 0x13234C);
                    R.s32(v1, g.read<uint32_t>(bone + parentBone));
                    auto &vf = c->vu0_vf;
                    vf[4] = vectorAt(g, bone + worldT);
                    vf[5] = vectorAt(g, R.u32(v1) + worldT);
                    vf[6] = ps2::vadd(vf[4], vf[5]);
                    g.write128((bone + worldT) & ~15u, _mm_castps_si128(vf[6]));
                    g.write(bone + worldT + 12, f[20]);
                }
                g.write<uint8_t>(bone + 0x102, 0);
                R.s32(s0, g.read<uint32_t>(bone + nextBone));
                if (R(s0) && g.backEdge(0x1322E8))
                    return Result::Resumed;
            }
            while (R(s1))
            {
                const uint32_t bone = R.u32(s1);
                R.s32(v1, g.read<int8_t>(bone + 0x102));
                if (!R(v1))
                {
                    R.s32(s0, g.read<uint32_t>(bone + mirrorPartner));
                    const uint32_t partner = R.u32(s0);
                    if (!R(s0))
                    {
                        R.s32(a0, g.read<int8_t>(bone + 0x101));
                        R.s32(v1, 1);
                        if (!R(a0))
                        {
                            negateComponent(g, bone + worldQ);
                            negateComponent(g, bone + worldQ + 4);
                            negateComponent(g, bone + worldT + 8);
                        }
                    }
                    else
                    {
                        // Rotate both into their mirror bases before exchanging Q and T.
                        R.s32(a0, bone + worldQ);
                        R.u64(a1, R(a0));
                        R.s32(a2, bone + 0xE0);
                        PES6_CALL(0x12BFE0, 0x1323F0);
                        R.s32(a0, partner + worldQ);
                        R.s32(a2, partner + 0xE0);
                        R.u64(a1, R(a0));
                        PES6_CALL(0x12BFE0, 0x132400);
                        R.s32(v0, 0x375C50);
                        R.s32(a1, sp + 96);
                        R.s32(a0, sp + 80);
                        copyQuaternion(g, sp + 96, partner + worldQ);
                        copyTranslation(g, sp + 80, partner + worldT);
                        reflectVector(g, partner + worldQ, bone + worldQ, R.u32(v0));
                        reflectVector(g, bone + worldQ, sp + 96, R.u32(v0));
                        R.s32(v0, 0x375C60);
                        reflectVector(g, partner + worldT, bone + worldT, R.u32(v0));
                        reflectVector(g, bone + worldT, sp + 80, R.u32(v0));

                        // Undo each basis with its conjugate, reusing the temporary at sp+64.
                        R.s32(v0, 1);
                        R.s32(a0, sp + 64);
                        R.s32(a1, bone + 0xE0);
                        g.write<uint8_t>(bone + 0x102, 1);
                        g.write<uint8_t>(partner + 0x102, 1);
                        PES6_CALL(0x12BFC0, 0x132498);
                        R.s32(a0, bone + worldQ);
                        R.s32(a2, sp + 64);
                        R.u64(a1, R(a0));
                        PES6_CALL(0x12BFE0, 0x1324A8);
                        R.s32(a0, sp + 64);
                        R.s32(a1, partner + 0xE0);
                        PES6_CALL(0x12BFC0, 0x1324B4);
                        R.s32(a0, partner + worldQ);
                        R.s32(a2, sp + 64);
                        R.u64(a1, R(a0));
                        PES6_CALL(0x12BFE0, 0x1324C4);
                    }
                }
                R.s32(s1, g.read<uint32_t>(bone + nextBone));
                if (R(s1) && g.backEdge(0x132388))
                    return Result::Resumed;
            }
            return frame.leafReturn(0x1324F0);
        }

        void matrixTranslation(Guest &g, uint32_t bone, uint32_t src)
        {
            for (int i = 0; i < 3; ++i)
            {
                g.ctx()->f[0] = g.read<float>(src + 4 * i);
                g.write(bone + 48 + 4 * i, g.fpr(0));
            }
        }

        // 0x1326D0: parent comes first in the linked list. The last row holds world position.
        Result buildBoneMatrices(Guest &g)
        {
            auto *c = g.ctx();
            Regs R{c};
            Frame frame{g, 48, 32, 1, 1};
            if (!frame.enter())
                return Result::Declined;
            const uint32_t controller = R.u32(a0);
            R.s32(v1, g.read<int8_t>(controller + 29) | 6);
            g.write<uint8_t>(controller + 29, R.u32(v1));
            R.s32(s0, g.read<uint32_t>(controller));
            if (R(s0))
            {
                R.s32(v0, 0x3F800000);
                c->f[20] = 1;
            }
            while (R(s0))
            {
                const uint32_t bone = R.u32(s0);
                R.s32(v0, g.read<uint32_t>(bone + parentBone));
                if (!R(v0))
                {
                    R.u64(a0, R(s0));
                    R.s32(a1, bone + localQ);
                    PES6_CALL(0x12BE80, 0x132710);
                    g.write(bone + localT + 12, c->f[20]);
                    matrixTranslation(g, bone, bone + localT);
                    g.write(bone + 60, c->f[20]);
                    copyQuaternion(g, bone + worldQ, bone + localQ);
                    copyTranslation(g, bone + worldT, bone + localT);
                }
                else
                {
                    R.s32(a1, R.u32(v0) + worldQ);
                    R.s32(a0, bone + worldQ);
                    R.s32(a2, bone + localQ);
                    PES6_CALL(0x12BFE0, 0x132770);
                    R.u64(a0, R(s0));
                    R.s32(a1, bone + worldQ);
                    PES6_CALL(0x12BE80, 0x13277C);
                    R.s32(v1, g.read<uint32_t>(bone + parentBone));
                    auto &vf = c->vu0_vf;
                    const __m128 offset = vectorAt(g, bone + localT);
                    for (int i = 0; i < 4; ++i)
                        vf[4 + i] = vectorAt(g, R.u32(v1) + 16 * i);
                    __m128 acc = ps2::vmul(vf[4], ps2::bc<0>(offset));
                    acc = ps2::vadd(acc, ps2::vmul(vf[5], ps2::bc<1>(offset)));
                    acc = ps2::vadd(acc, ps2::vmul(vf[6], ps2::bc<2>(offset)));
                    c->vu0_acc = acc;
                    vf[8] = ps2::vadd(acc, ps2::vmul(vf[7], ps2::bc<3>(vf[0])));
                    g.write128((bone + worldT) & ~15u, _mm_castps_si128(vf[8]));
                    g.write(bone + worldT + 12, c->f[20]);
                    matrixTranslation(g, bone, bone + worldT);
                    g.write(bone + 60, c->f[20]);
                }
                g.write(bone + 60, c->f[20]);
                R.s32(s0, g.read<uint32_t>(bone + nextBone));
                if (R(s0) && g.backEdge(0x132700))
                    return Result::Resumed;
            }
            return frame.leafReturn(0x1327EC);
        }

        // 0x132500: four cache states share the same snapshot loop at different resume PCs.
        Result preparePoseMatrices(Guest &g)
        {
            auto *c = g.ctx();
            Regs R{c};
            Frame frame{g, 48, 32, 2, 0};
            if (!frame.enter())
                return Result::Declined;
            const uint32_t controller = R.u32(a0);
            R.u64(s0, R(a0));
            PES6_CALL(0x131D40, 0x132510);
            R.s32(a0, g.read<int8_t>(controller + 29));
            uint32_t snapshot;
            R.u64(v1, R(a0) & 4);
            if (R(v1))
                snapshot = 0x132594;
            else if (R(a0) & 2) // accumulated Q/T already valid
            {
                R.u64(v1, R(a0) | 4);
                g.write<uint8_t>(controller + 29, R.u32(v1));
                R.s32(s1, g.read<uint32_t>(controller));
                while (R(s1))
                {
                    const uint32_t bone = R.u32(s1);
                    R.u64(a0, R(s1));
                    R.s32(a1, bone + worldQ);
                    PES6_CALL(0x12BE80, 0x1325E0);
                    R.s32(v1, 0x3F800000);
                    matrixTranslation(g, bone, bone + worldT);
                    g.write(bone + 60, R.u32(v1));
                    R.s32(s1, g.read<uint32_t>(bone + nextBone));
                    if (R(s1) && g.backEdge(0x1325DC))
                        return Result::Resumed;
                }
                snapshot = 0x132624;
            }
            else
            {
                R.u64(v0, R(a0) & 1);
                if (R(v0))
                {
                    R.u64(a0, R(s0));
                    PES6_CALL(0x1326D0, 0x132540);
                    snapshot = 0x132554;
                }
                else
                {
                    R.u64(a0, R(s0));
                    R.u64(a1, 0);
                    g.write<uint8_t>(controller + 28, 0);
                    PES6_CALL(0x1314F0, 0x132668);
                    R.u64(a0, R(s0));
                    PES6_CALL(0x1326D0, 0x132670);
                    snapshot = 0x132684;
                }
            }
            R.s32(v1, g.read<uint32_t>(controller));
            while (R(v1))
            {
                const uint32_t bone = R.u32(v1);
                copyQuaternion(g, bone + 0xD0, bone + localQ);
                R.s32(v1, g.read<uint32_t>(bone + nextBone));
                if (R(v1) && g.backEdge(snapshot))
                    return Result::Resumed;
            }
            return frame.leafReturn(0x1326BC);
        }
#undef PES6_CALL
#undef PES6_BACK
    }

    void addAnimRewrites()
    {
        // Every entry dispatches guest calls. Linked lists and decoder streams require whole RAM.
        // Use windowed verification for variable-length walks. Stack depths include callees.
        auto pose = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t stack, uint32_t returns = 0) {
            Rewrite r{name, "anim", addr, fn, false, 400000, 50000, stack, returns, {}};
            r.wholeRam = true;
            add(r);
        };
        pose("Pes6Anim_FindKeyframeInterval", 0x130370, findKeyframeInterval, 224);
        pose("Pes6Anim_LoadBoneKeyframes", 0x1304E0, loadBoneKeyframes, 120);
        pose("Pes6Anim_InterpolateLocalPose", 0x1316F0, interpolateLocalPose, 224);
        pose("Pes6Skel_PreparePoseMatrices", 0x132500, preparePoseMatrices, 480);
        pose("Pes6Skel_BuildBoneMatrices", 0x1326D0, buildBoneMatrices, 48);
        pose("Pes6Anim_ApplyMirrorChange", 0x131D40, applyMirrorChange, 432);
        pose("Pes6Skel_MirrorPose", 0x132280, mirrorPose, 400);
        pose("Pes6Skel_MirrorBoneTransforms", 0x1322C0, mirrorBoneTransforms, 112);
        pose("Pes6Anim_EvaluateClip", 0x1314F0, evaluateClip, 304, 1u << v0);
    }
}
