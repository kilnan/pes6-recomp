// Resident input and rotation helpers, then match movement and tactical decisions.
// Hex offsets. Preserve temporary registers even across tail merges: a later SQ
// can make a conditional move's upper 64 bits visible in the next frame.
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


        // Products feed both speed scaling and squared distances. Keep both halves
        // even when a motion only uses the rounded high word.
        void product(R5900Context *c, int dest, uint64_t value)
        {
            c->lo = uint64_t(int64_t(int32_t(value)));
            c->hi = uint64_t(int64_t(int32_t(value >> 32)));
            if (dest) SET_GPR_S32(c, dest, int32_t(value));
        }

        void multiply(R5900Context *c, int dest, int lhs, int rhs)
        {
            product(c, dest, int64_t(GPR_S32(c, lhs)) * GPR_S32(c, rhs));
        }

        void divide(R5900Context *c, int32_t value, int32_t divisor)
        {
            if (divisor == 0)
            {
                c->lo = value < 0 ? 1 : ~uint64_t(0);
                c->hi = int64_t(value);
                return;
            }
            c->lo = int64_t(int32_t(int64_t(value) / divisor));
            c->hi = int64_t(value) % divisor;
        }


        // 2B9280. Keep the unassigned buttons and translate the two banks of
        // eight configurable actions through the logical controller's profile.
        Result remapButtons(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            r.s32(a2, 0x0FF000FF);
            r.s32(a0, r.u32(a0) * 0x24);
            r.s32(v1, 0x591970 + r.u32(a0));
            r.u64(v0, r(a1) & r(a2));
            if (!r(v1))
            {
                r.u64(v0, r(a1));
                PES6_BACK(0x2B9328, 0x2B9320);
            }
            else
            {
                r.u64(t3, 0);
                r.u64(at, 1);
                r.s32(a3, r.u32(v1) + 15);
                r.s32(a2, 0x3DA360);
                r.s32(a0, 1);
                for (;;)
                {
                    r.u64(t2, 0);
                    r.s32(t1, r.u32(a2) + 32 * r.u32(t3));
                    r.s32(v1, 8 * r.u32(t3));
                    r.s32(t0, r.u32(a3) + r.u32(v1));
                    for (;;)
                    {
                        const auto source = g.read<uint32_t>(r.u32(t1)) & 31;
                        if (r(a1) & uint64_t(int64_t(int32_t(1u << source))))
                        {
                            const auto action = g.read<uint8_t>(r.u32(t0)) & 31;
                            r.s32(v1, 1u << action);
                            r.u64(v0, r(v0) | r(v1));
                        }
                        r.s32(t2, r.u32(t2) + 1);
                        r.u64(v1, r.s(t2) < 8);
                        r.s32(t1, r.u32(t1) + 4);
                        r.s32(t0, r.u32(t0) + 1);
                        if (!r(v1)) break;
                        PES6_BACK(0x2B9304, 0x2B92D8);
                    }
                    r.s32(t3, r.u32(t3) + 1);
                    r.u64(v1, r.s(t3) < 2);
                    if (!r(v1)) break;
                    PES6_BACK(0x2B9314, 0x2B92C4);
                }
            }
            g.ret();
            return Result::Done;
        }

        // 12BFE0. Compose the parent and local rotations (also used for ball spin).
        // Keep the VU's intermediate scalar in ACC.w and the cross product in vf7.
        Result composeRotation(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t out = g.reg(a0) & ~15u;
            if (!Guest::isPlainRam(out, 16)) return Result::Declined;
            auto &vf = c->vu0_vf;
            const auto left = vf[4] = _mm_castsi128_ps(g.read<__m128i>(g.reg(a1) & ~15u));
            const auto right = vf[5] = _mm_castsi128_ps(g.read<__m128i>(g.reg(a2) & ~15u));
            const auto terms = PS2_VMUL(left, right);
            const auto xyz = _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1));
            const auto w = [](__m128 v) { return _mm_shuffle_ps(v, v, 255); };
            const auto crossTerms = [](__m128 a, __m128 b) {
                return PS2_VMUL(_mm_shuffle_ps(a, a, _MM_SHUFFLE(3, 0, 2, 1)),
                                _mm_shuffle_ps(b, b, _MM_SHUFFLE(3, 1, 0, 2)));
            };
            auto scalar = PS2_VSUB(terms, _mm_shuffle_ps(terms, terms, 0));
            scalar = PS2_VSUB(scalar, PS2_VMUL(vf[0], _mm_shuffle_ps(terms, terms, 85)));
            const auto real = PS2_VSUB(scalar, PS2_VMUL(vf[0], _mm_shuffle_ps(terms, terms, 170)));
            vf[7] = _mm_blendv_ps(vf[7], PS2_VSUB(crossTerms(left, right), crossTerms(right, left)), xyz);
            const auto sum = PS2_VADD(PS2_VMUL(left, w(right)), PS2_VMUL(right, w(left)));
            c->vu0_acc = _mm_blendv_ps(scalar, sum, xyz);
            vf[6] = _mm_blendv_ps(real, PS2_VADD(c->vu0_acc, PS2_VMUL(vf[7], w(vf[0]))), xyz);
            g.write128(out, _mm_castps_si128(vf[6]));
            c->branch_pc = 0x12C00C;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // 1551D0. Game-side input. Physical pad records at 50D8C0, stride 140,
        // phase +100, libpad packet +110. Slot state is retained between polls.
        Result readPad(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 112, 96, 6, 0};
            if (!frame.enter()) return Result::Declined;
            r.s32(a0, r.u32(a0) * 4);
            r.u64(s2, r(a1));
            r.s32(s1, g.read<uint32_t>(0x3C73A0 + r.u32(a0)));
            r.s32(a1, 255);
            r.s32(a3, r.u32(s1) * 4);
            r.u64(v1, g.read<uint8_t>(r.u32(gp) - 23352) & (1u << (r.u32(s1) & 31)));
            r.s32(s3, r.u32(s1) * 0x140);
            r.s32(a2, 0x50D8C0);
            r.s32(a0, r.u32(a2) + r.u32(s3));
            r.s32(s0, r.u32(a0) + 0x110);
            g.write<uint8_t>(r.u32(s0), 255);
            if (!r(v1))
            {
                r.s32(v1, 0x50D9C0 + r.u32(s3));
                g.write<uint32_t>(r.u32(v1), 0);
            }
            else
            {
                // A multitap has four slots per port. Only poll in phase six.
                r.s32(s5, int32_t(r.u32(s1)) % 4);
                if (r.s(s1) < 0) r.s32(v0, r.u32(s1) + 3);
                r.s32(s4, int32_t(r.u32(s1)) / 4);
                r.u64(a0, r(s4));
                r.u64(a1, r(s5));
                PES6_CALL(0x111F70, 0x1553DC); // scePadGetState
                if (!r(v0))
                {
                    r.s32(v1, 0x50D9C0 + r.u32(s3));
                    g.write<uint32_t>(r.u32(v1), 0);
                    PES6_BACK(0x15545C, 0x155250);
                }
                else
                {
                    r.s32(v1, 0x50D9C0);
                    r.s32(a0, 6);
                    r.s32(a2, r.u32(v1) + r.u32(s3));
                    r.s32(a1, g.read<uint32_t>(r.u32(a2)));
                    if (r(v0) != 6) r.s32(v1, 2);
                    if (r(v0) != 6 && r(v0) != 2)
                    {
                        // The repeated test at 155440 can only fall through here
                        // after 155400 took the phase-six branch.
                        if (r(a1) == 6)
                        {
                            g.write<uint32_t>(r.u32(a2), 2);
                            PES6_BACK(0x155448, 0x155250);
                        }
                        else
                        {
                            PES6_BACK(0x155414, 0x155250);
                        }
                    }
                    else if (r(a1) != 6)
                    {
                        r.u64(a0, r(s1));
                        PES6_CALL(0x155680, 0x15541C); // advance pad setup
                        r.u64(a0, g.read<uint8_t>(r.u32(s0) + 1));
                        PES6_BACK(0x155424, 0x155254);
                    }
                    else
                    {
                        r.u64(a0, r(s4));
                        r.u64(a1, r(s5));
                        r.u64(a2, r(s0));
                        PES6_CALL(0x111EF8, 0x15546C); // scePadRead
                        if (r(v0))
                        {
                            PES6_BACK(0x155474, 0x155250);
                        }
                        else
                        {
                            r.s32(v1, 255);
                            g.write<uint8_t>(r.u32(s0), 255);
                            PES6_BACK(0x155480, 0x155250);
                        }
                    }
                }
            }

            // Centre both sticks on digital pads. Synthesize eight pressures
            // from active-low buttons unless the packet already carries them.
            const auto packet = r.u32(s0), out = r.u32(s2);
            r.u64(a0, g.read<uint8_t>(packet + 1) >> 4);
            r.s32(v1, 7);
            if (r(a0) != 7)
            {
                r.s32(v1, 128);
                for (int i = 4; i < 8; ++i) g.write<uint8_t>(packet + i, 128);
                PES6_BACK(0x155494, 0x155264);
            }
            r.u64(a0, g.read<uint8_t>(packet + 1));
            if (r(a0) != 0x79)
            {
                const uint16_t pressed = ~g.read<uint16_t>(packet + 2);
                constexpr int bits[] = {5, 7, 4, 6, 12, 13, 14, 15};
                constexpr int pressure[] = {t4, t3, t2, t1, a1, t0, v1, a3};
                for (int i = 0; i < 8; ++i)
                {
                    const int reg = pressure[i];
                    r.s32(reg, 255);
                    if (!(pressed & (1u << bits[i]))) SET_GPR_VEC(c, reg, GPR_VEC(c, 0));
                    g.write<uint8_t>(packet + 8 + i, r(reg));
                }
                r.u64(a0, (pressed >> 14) & 1);
                r.u64(a2, (pressed >> 12) & 1);
                r.u64(t5, (pressed >> 5) & 1);
            }

            // Status goes after the buttons, axes and twelve pressure bytes.
            g.write<uint8_t>(out + 18, g.read<uint8_t>(packet));
            g.write<uint16_t>(out, g.read<uint16_t>(packet + 2));
            constexpr int order[] = {4,5,6,7,8,9,10,11,13,15,12,14,16,17,18,19};
            for (int offset : order)
            {
                r.u64(v1, g.read<uint8_t>(packet + offset));
                g.write<uint8_t>(out + offset - 2, r(v1));
            }
            return frame.restoreAndReturn(0x1554B8);
        }

        // A08020. These clips bypass the normal acceleration limit on entry.
        // On a miss classify the full argument in its animation bank. A zero
        // class matches immediately after 28, leaving that comparison in v1.
        Result usesImmediateMotionSpeed(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter()) return Result::Declined;
            static constexpr uint16_t motions[] = {
                770, 633, 827, 637, 368, 726, 366, 762, 382, 710, 915, 706,
                459, 768, 769, 547, 8, 7, 545, 546, 544, 543, 778, 449,
                460, 566, 88, 84, 81, 82, 32, 79, 73, 267, 77, 76,
                74, 75, 564, 31, 66, 62, 137, 71, 68, 64, 56, 55,
                54, 57, 552, 28, 788, 483, 490, 783, 784, 374, 403, 549,
                550, 12, 10, 551, 13, 15, 418, 757, 99, 876, 843, 845,
                839, 793, 933, 356, 583, 582, 202, 201, 934, 256, 255, 253,
                237, 252, 251, 244, 246, 248, 587, 239, 240, 250, 548, 203,
                236, 247, 241, 209, 212, 211, 210, 214, 208, 206, 217, 219,
                204, 238, 245, 774, 563, 360, 445, 442, 444, 685, 443,
            };
            r.u64(v0, r(a0) & 0xFFFF);
            for (auto motion : motions)
            {
                r.s32(v1, motion);
                if (r(v0) == motion)
                {
                    r.s32(v0, 1);
                    return frame.restoreAndReturn(0xA08688);
                }
            }
            PES6_CALL(0xBC03A0, 0xA085CC);
            constexpr int classes[] = {13, 70, 9, 33, 32, 31, 28, 0, 18, 27, 26, 25, 7, 21};
            for (auto kind : classes)
            {
                if (kind) r.s32(v1, kind);
                if (r(v0) == uint64_t(kind))
                {
                    r.s32(v0, 1);
                    return frame.restoreAndReturn(0xA08688);
                }
            }
            r.u64(v0, 0);
            return frame.restoreAndReturn(0xA08688);
        }

        // 973CA0. Two lists of eleven IDs at CB56BC. Keep roster order
        // for equal ball-distance keys. The inactive tail is filled with FF.
        Result rankActivePlayersByBallDistance(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 96, 80, 5, 0};
            if (!frame.enter()) return Result::Declined;
            constexpr uint32_t teamData = 0xCB52A0, list = 0x41C;
            r.u64(s3, 0);
            r.s32(s0, teamData);
            for (;;)
            {
                // Referee is actor zero. The two elevens start at 1 and 12.
                r.u64(s1, 0);
                r.s32(s4, game::kMatchPlayers + (r(s3) ? 12 : 1) * game::kMatchPlayerSize);
                r.u64(s2, 0);
                for (;;)
                {
                    r.u64(a0, r(s4));
                    PES6_CALL(0xBDB730, 0x973CF0); // IsRosterActive
                    if (r(v0))
                    {
                        r.u64(a0, g.read<uint8_t>(r.u32(s4)));
                        r.s32(v1, r.u32(s0) + r.u32(s1));
                        r.s32(s1, r.u32(s1) + 1);
                        g.write<uint8_t>(r.u32(v1) + list, r(a0));
                        PES6_BACK(0x973D54, 0x973D00);
                    }
                    r.s32(s2, r.u32(s2) + 1);
                    r.u64(v1, r.s(s2) < 11);
                    r.s32(s4, r.u32(s4) + game::kMatchPlayerSize);
                    if (!r(v1)) break;
                    PES6_BACK(0x973D08, 0x973CF0);
                }
                r.u64(at, r.s(s1) < 11);
                if (r(at))
                {
                    r.s32(a0, 255);
                    for (;;)
                    {
                        r.s32(v1, r.u32(s0) + r.u32(s1));
                        g.write<uint8_t>(r.u32(v1) + list, 255);
                        r.s32(s1, r.u32(s1) + 1);
                        r.u64(v1, r.s(s1) < 11);
                        if (!r(v1)) break;
                        PES6_BACK(0x973D34, 0x973D20);
                    }
                }
                r.s32(s3, r.u32(s3) + 1);
                r.u64(v1, r.s(s3) < 2);
                r.s32(s0, r.u32(s0) + 11);
                if (!r(v1)) break;
                PES6_BACK(0x973D68, 0x973CC8);
            }

            // Bubble the highest unsigned key to the end of each shrinking
            // prefix. Actor lookup divides by 23 and leaves HI/LO live.
            r.u64(t5, 0);
            r.s32(t6, teamData);
            r.s32(a1, 1);
            r.s32(a2, 23);
            r.s32(a3, 255);
            r.s32(v1, game::kMatchPlayers);
            r.s32(t3, 10);
            for (;;)
            {
                r.u64(t4, 0);
                for (;;)
                {
                    r.s32(t2, r.u32(t3) - r.u32(t4));
                    r.u64(at, r.s(t2) > 0);
                    r.u64(t7, 0);
                    for (;;)
                    {
                        r.s32(t1, r.u32(t6) + r.u32(t7));
                        const auto pair = r.u32(t1) + list;
                        r.u64(t0, g.read<uint8_t>(pair + 1));
                        if (r(t0) == 255) break;
                        divide(c, r.u32(t0), 23);
                        r.u64(s3, c->hi);
                        r.u64(a0, g.read<uint8_t>(pair));
                        if (r(a0) == 255) r.u64(s2, 1);
                        else
                        {
                            divide(c, r.u32(a0), 23);
                            r.u64(s2, c->hi);
                        }
                        auto ballDistance = [&](int index) {
                            return g.read<uint32_t>(r.u32(v1) + r.u32(index) * game::kMatchPlayerSize + 0x110);
                        };
                        r.s32(s1, ballDistance(s2));
                        r.s32(s0, ballDistance(s3));
                        r.u64(at, r(s0) < r(s1));
                        if (r(at))
                        {
                            g.write<uint8_t>(pair, r(t0));
                            g.write<uint8_t>(pair + 1, r(a0));
                            PES6_BACK(0x973E48, 0x973E10);
                        }
                        r.s32(t7, r.u32(t7) + 1);
                        r.u64(a0, r.s(t7) < r.s(t2));
                        if (!r(a0)) break;
                        PES6_BACK(0x973E18, 0x973DA8);
                    }
                    r.s32(t4, r.u32(t4) + 1);
                    r.u64(a0, r.s(t4) < 10);
                    if (!r(a0)) break;
                    PES6_BACK(0x973E28, 0x973D98);
                }
                r.s32(t5, r.u32(t5) + 1);
                r.u64(a0, r.s(t5) < 2);
                r.s32(t6, r.u32(t6) + 11);
                if (!r(a0)) break;
                PES6_BACK(0x973E38, 0x973D94);
            }
            return frame.restoreAndReturn(0x973E64);
        }

        // C168D0. Snapshot +00 team, +01..0B slot | (role group << 5),
        // +0C/+10 pitch-space centre. The two histograms at sp+A0 and sp+B0
        // distinguish a change of shape from a reshuffle within the same lines.
        Result detectFormationChange(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 224, 144, 9, 0};
            if (!frame.enter()) return Result::Declined;
            constexpr int previous = s5, team = s7, change = s8, snapshot = s3;
            r.s32(v0, 20);
            r.s32(v1, g.sp() + 192);
            r.u64(team, r(a1));
            r.u64(previous, r(a0));
            for (;;)
            {
                g.write<uint8_t>(r.u32(v1), 0);
                r.s32(v0, r.u32(v0) - 1);
                r.s32(v1, r.u32(v1) + 1);
                if (!r(v0)) break;
                PES6_BACK(0xC16924, 0xC16910);
            }
            r.u64(a0, r(team));
            g.write<uint8_t>(g.sp() + 192, r(team));
            r.u64(change, 0);
            PES6_CALL(0xC17D50, 0xC16934);

            // The selected formation has 82 bytes. Its role IDs start at
            // team base +1C + 82*selection. The lineup provides the low five bits.
            const uint32_t teamId = r.u32(team) & 255;
            product(c, a2, teamId * 139);
            r.s32(a1, 0x591A90);
            r.s32(snapshot, g.sp() + 192);
            r.u64(s4, 0);
            r.u64(s1, r(snapshot));
            r.s32(s2, r.u32(a1) + r.u32(a2));
            r.s32(s0, 0x5A2020 + teamId * 360);
            r.s32(s6, r.u32(s0) + 1);
            for (;;)
            {
                r.u64(v1, g.read<uint8_t>(r.u32(s6)));
                r.s32(v0, r.u32(s0) + 82 * r.u32(v1) + r.u32(s4));
                r.u64(a0, g.read<uint8_t>(r.u32(v0) + 28));
                PES6_CALL(0x292F00, 0xC169A4); // formation role to line
                r.s32(a0, (r.u32(v0) & 255) << 5);
                r.s32(s4, r.u32(s4) + 1);
                r.u64(v0, r.s(s4) < 11);
                r.u64(v1, r(a0) | (g.read<uint8_t>(r.u32(s2) + 7) & 31));
                r.s32(s2, r.u32(s2) + 1);
                g.write<uint8_t>(r.u32(s1) + 1, r(v1));
                r.s32(s1, r.u32(s1) + 1);
                if (!r(v0)) break;
                PES6_BACK(0xC169D0, 0xC16984);
            }
            r.s32(s0, g.sp() + 204);
            r.u64(a1, r(team));
            r.u64(a0, r(s0));
            PES6_CALL(0xC16E80, 0xC169E0); // ComputeFormationCenter

            // First compare complete entries, then just slots on a mismatch.
            // Both loops still count through eleven after the first difference.
            for (int pass = 0; pass < 2; ++pass)
            {
                r.s32(a0, 1);
                r.u64(a2, 0);
                r.u64(a1, r(snapshot));
                for (;;)
                {
                    if (r(a0))
                    {
                        const auto now = g.read<uint8_t>(r.u32(a1) + 1);
                        const auto old = g.read<uint8_t>(r.u32(previous) + r.u32(a2) + 1);
                        r.u64(a0, ((old ^ now) & (pass ? 31 : 255)) == 0);
                    }
                    r.s32(a2, r.u32(a2) + 1);
                    r.u64(v1, r.s(a2) < 11);
                    r.s32(a1, r.u32(a1) + 1);
                    if (!r(v1)) break;
                    if (pass) PES6_BACK(0xC16A68, 0xC16A38);
                    else PES6_BACK(0xC16A1C, 0xC169F4);
                }
                if (!r(a0)) continue;
                if (pass)
                {
                    r.s32(change, 3); // same slots, different roles
                    goto publish;
                }

                // Identical lineup. Only report a centre shift of ten units
                // or more. The second square is MADDU, including its high word.
                r.s32(v1, r.u32(previous) + 12);
                r.u64(a0, 0);
                if (r(v1) && r(s0))
                {
                    r.s32(a2, g.read<uint32_t>(r.u32(previous) + 12));
                    r.s32(a1, r.u32(a2) - g.read<uint32_t>(r.u32(s0)));
                    r.s32(a0, g.read<uint32_t>(r.u32(previous) + 16) - g.read<uint32_t>(g.sp() + 208));
                    const int64_t dx = int32_t(r.u32(a1));
                    const uint64_t dz = r.u32(a0);
                    product(c, v1, uint64_t(dx * dx) + dz * dz);
                    r.u64(a0, r.s(v1) < 100);
                }
                if (r(a0)) PES6_BACK(0xC16D90, 0xC16A7C);
                else
                {
                    r.s32(change, 4);
                    PES6_BACK(0xC16D98, 0xC16A7C);
                }
                goto publish;
            }

            // Changed lineup. Clear both sets of four counters byte by byte.
            r.s32(a0, g.sp() + 160);
            r.s32(v1, 32);
            for (;;)
            {
                g.write<uint8_t>(r.u32(a0), 0);
                r.s32(v1, r.u32(v1) - 1);
                r.s32(a0, r.u32(a0) + 1);
                if (!r(v1)) break;
                PES6_BACK(0xC16B40, 0xC16B2C);
            }
            {
                // Two groups of five, then the last player. Keep the counter
                // addresses and intermediate counts live at the loop checkpoint.
                auto line = [&](uint32_t entry) {
                    return g.sp() + 4 * ((g.read<uint8_t>(entry) >> 5) & 3);
                };
                auto count = [&](int dest, uint32_t addr) {
                    r.s32(dest, g.read<uint32_t>(addr) + 1);
                    g.write<uint32_t>(addr, r.u32(dest));
                };
                r.u64(t2, 0);
                for (;;)
                {
                    const auto old = r.u32(previous) + r.u32(t2);
                    const auto now = r.u32(snapshot);
                    r.s32(t2, r.u32(t2) + 5);
                    r.u64(t3, r.s(t2) < 6);
                    r.s32(t5, line(old + 5));
                    r.s32(t6, line(now + 4));
                    r.s32(t1, line(now + 5));
                    count(t7, line(old + 1) + 160);
                    count(t4, line(now + 1) + 176);
                    count(t0, line(old + 2) + 160);
                    count(a3, line(now + 2) + 176);
                    count(a2, line(old + 3) + 160);
                    count(a1, line(now + 3) + 176);
                    count(a0, line(old + 4) + 160);
                    count(v1, r.u32(t6) + 176);
                    count(v1, r.u32(t5) + 160);
                    count(v1, r.u32(t1) + 176);
                    r.s32(snapshot, now + 5);
                    if (!r(t3)) break;
                    PES6_BACK(0xC16C98, 0xC16B4C);
                }
                r.s32(a1, line(r.u32(previous) + 11));
                r.s32(a0, line(g.sp() + 203));
                count(v1, r.u32(a1) + 160);
                count(v1, r.u32(a0) + 176);
            }
            for (int i = 0; i < 4; ++i)
            {
                r.s32(a0, g.read<uint32_t>(g.sp() + 160 + i * 4));
                r.u64(v1, r.u32(a0) == g.read<uint32_t>(g.sp() + 176 + i * 4));
                if (!r(v1)) break;
            }
            if (r(v1))
            {
                r.s32(change, 2); // same line counts
                PES6_BACK(0xC16D48, 0xC16A7C);
            }
            else
            {
                r.s32(change, 1); // different line counts
                PES6_BACK(0xC16D50, 0xC16A7C);
            }

        publish:
            // Cache the eleven packed entries and both centre words before
            // notifying the match event queue. Leave the team byte untouched.
            if (r(change))
            {
                const auto teamIndex = g.read<uint8_t>(g.sp() + 192);
                r.s32(t1, 0xCCAE00);
                r.u64(t4, 0);
                r.s32(t3, g.sp() + 192);
                r.s32(t0, 20 * teamIndex);
                r.s32(t2, r.u32(t1) + r.u32(t0));
                for (;;)
                {
                    for (int i = 0; i < 5; ++i)
                        r.u64(a3 - i, g.read<uint8_t>(r.u32(t3) + i + 1));
                    r.s32(t4, r.u32(t4) + 5);
                    r.u64(v0, r.s(t4) < 6);
                    for (int i = 0; i < 5; ++i)
                        g.write<uint8_t>(r.u32(t2) + i + 1, r(a3 - i));
                    r.s32(t3, r.u32(t3) + 5);
                    r.s32(t2, r.u32(t2) + 5);
                    if (!r(v0)) break;
                    PES6_BACK(0xC16ADC, 0xC16AA8);
                }
                r.s32(v1, r.u32(t0) + r.u32(t1));
                r.u64(a3, g.read<uint8_t>(g.sp() + 203));
                c->f[1] = g.read<float>(g.sp() + 204);
                c->f[0] = g.read<float>(g.sp() + 208);
                r.s32(a0, r.u32(t1) + 40);
                r.u64(a1, r(change));
                r.s32(a2, g.sp() + 192);
                r.s32(v0, r.u32(v1) + 10);
                g.write<uint8_t>(r.u32(v0) + 1, r(a3));
                g.write(r.u32(v1) + 12, c->f[1]);
                g.write(r.u32(v1) + 16, c->f[0]);
                PES6_CALL(0xC13AB0, 0xC16B10);
            }
            return frame.restoreAndReturn(0xC16DC8);
        }

        // Class 7 passes the squared aim distance and the ball-distance key.
        // Animation info +2D mirrors a clip, +30 identifies it, +38 is its frame.
        enum : uint32_t
        {
            id = 0, info = 4, side = 0x13, actionClass = 0x16, subAction = 0x18,
            speed = 0x1C, savedSpeed = 0x20, heading = 0x26, moveDir = 0x28,
            desiredFacing = 0x30, turnTarget = 0x34, brakingHeading = 0x36,
            turnStep = 0x38, strideMode = 0x3A, turnTimer = 0x41, savedHeading = 0x42,
            movementChoice = 0x4A, jogCountdown = 0x4F, speedAdjustment = 0x5C,
            countdown = 0x62, aimX = 0x6C, aimZ = 0x70, targetSpeed = 0x90,
            aimBearing = 0xA0, pendingCommands = 0xB8, posX = 0xE0, posZ = 0xE8,
            ballBearing = 0x10C, ballDistance = 0x110, ballRange = 0x114,
            playerDistances = 0x158, nearThreshold = 0x1CC,
            commitMotion = 0x207390,
            motionProgress = 0x207920,
            setMotionProgress = 0x209540,
            sampleMovement = 0x930240,
            atMotionStart = 0x207D10,
            setMotion = 0x209A00,
            steerLocomotion = 0x97C490,
            headingDistance = 0x9B3070,
            coarseDistance = 0x9B30B0,
            turnAtTickRate = 0x9B3220,
            turnToward = 0x9B32D0,
            distanceSquaredTo = 0x9B33A0,
            angleTo = 0x9B3480,
            approachMotionSpeed = 0xAFB490,
            slowDown = 0xB00970,
            ticks = 0x2AE670,
            opponentKeeper = 0xAFBA70,
            ownGoalDistanceSquared = 0xA9B980,
            chance = 0xBBB780,
            addEnergy = 0xA99360,
        };

        // Behind the goal line, steer around the nearest post. Preserve the
        // truncation before abs, including the EE wrap for INT_MIN.
        static int32_t magnitude(float coordinate)
        {
            const int32_t n = ps2::truncToInt(coordinate);
            return n > 0 ? n : int32_t(0u - uint32_t(n));
        }

        bool aimAroundPost(Guest &g, int actor)
        {
            auto *c = g.ctx();
            Regs R{c};
            const auto player = R.u32(actor);
            constexpr uint32_t goalLine = 0x46526400, post = 0x446DC000;
            c->f[2] = g.read<float>(player + posZ);
            R.s32(v1, magnitude(c->f[2]));
            R.u64(a1, R(v0) & 0xffff);
            c->f[1] = ps2::fromInt(magnitude(g.read<float>(player + posX)));
            R.s32(v0, goalLine);
            c->f[0] = std::bit_cast<float>(goalLine);
            if (R.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                return false;

            const float postZ = std::bit_cast<float>(post);
            c->f[1] = ps2::sub(ps2::fromInt(int32_t(R.u32(v1))), postZ);
            c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
            R.s32(v0, magnitude(c->f[1]));
            R.u64(at, R.s(v0) < 257);
            if (!R(at))
                return false;

            const int offset = R.compare(FPU_C_OLT_S(c->f[1], 0.0f)) ? -256 : 256;
            const int sideSign = R.compare(FPU_C_OLT_S(c->f[2], 0.0f)) ? -1 : 1;
            R.s32(v1, offset);
            R.s32(v0, post);
            R.u64(a0, R(actor));
            c->f[12] = 0.0f;
            c->f[2] = ps2::fromInt(sideSign);
            c->f[1] = postZ;
            const float targetZ = ps2::mul(ps2::add(postZ, ps2::fromInt(offset)), c->f[2]);
            const int32_t z = ps2::truncToInt(targetZ);
            c->f[0] = std::bit_cast<float>(z);
            c->f[13] = ps2::fromInt(z);
            return true;
        }

        Result updateFreeRun(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            constexpr int player = s5, aimDistance = s4, ballKey = s7, bearing = s2, facing = s3, angleGap = s1;
            constexpr int keepPhase = s0, headingError = s0; // reused after the clip choice
            Frame frame{g, 160, 128, 8, 0};
            if (!frame.enter()) return Result::Declined;

            // Charge running effort. Alternate facing and target updates by actor parity.
            r.u64(ballKey, r(a2));
            r.u64(player, r(a0));
            r.u64(aimDistance, r(a1));
            r.s32(a1, -100);
            PES6_CALL(addEnergy, 0x97CF54);
            r.s32(v0, 0x590000);
            r.s32(v1, g.read<uint8_t>(r.u32(player) + id));
            r.s32(a0, g.read<uint32_t>(r.u32(v0) + 0x1DC4));
            r.u64(v0, r(v1) & 0x1);
            r.u64(a0, r(a0) & 0x1);
            if (r.s(v1) >= 0) goto chooseUpdate;
            if (!r(v0)) goto chooseUpdate;
            r.s32(v0, r.u32(v0) - 2);

        chooseUpdate:
            if (r(a0) == r(v0)) goto refreshAim;

            // Face the ball or a restart reference point while keeping the previous aim.
            r.s32(v0, 0x590000);
            r.s32(v1, 1);
            r.s32(a0, g.read<uint8_t>(r.u32(v0) + 0x1F24));
            if (r(a0) == r(v1)) goto restartFacing;
            r.s32(v0, 3);
            if (r(a0) == r(v0)) goto restartFacing;
            r.s32(v0, 6);
            if (r(a0) == r(v0)) goto restartFacing;
            r.s32(v0, 2);
            if (r(a0) == r(v0)) goto restartFacing;
            r.s32(v0, g.read<uint16_t>(r.u32(player) + ballBearing));
            goto saveFacing;

        restartFacing:
            r.s32(v0, 0xCC0000);
            r.s32(v0, g.read<uint8_t>(r.u32(v0) - 0x339E));
            if (r(v0)) goto faceBall;
            r.s32(v0, 0x590000);
            r.s32(a0, g.sp() + 156);
            r.s32(a2, g.read<uint8_t>(r.u32(v0) + 0x1E4D));
            r.s32(a1, g.sp() + 152);
            PES6_CALL(0xB798F0, 0x97CFE4);
            c->f[12] = g.read<float>(g.sp() + 0x9C);
            c->f[13] = g.read<float>(g.sp() + 0x98);
            r.u64(a0, r(player));
            PES6_CALL(angleTo, 0x97CFF4);
            r.u64(v0, r(v0) & 0xffff);
            goto saveFacing;

        faceBall:
            r.s32(v0, g.read<uint16_t>(r.u32(player) + ballBearing));

        saveFacing:
            g.write<uint16_t>(r.u32(player) + desiredFacing, r.u32(v0));
            r.u64(facing, r(v0) & 0xffff);
            r.s32(bearing, g.read<uint16_t>(r.u32(player) + aimBearing));

        compareBearings:
            // Compare travel and facing in coarse angle units, then continue the current clip.
            r.u64(a0, r(bearing));
            r.u64(a1, r(facing));
            PES6_CALL(coarseDistance, 0x97D018);
            r.s32(v1, g.read<uint32_t>(r.u32(player) + info));
            r.u64(angleGap, r(v0) & 0xffff);
            r.s32(v1, g.read<uint16_t>(r.u32(v1) + 0x30));
            r.u64(keepPhase, 0);
            r.s32(v0, r.u32(v1)); // last successful comparison at the next call
            switch (r.u32(v1))
            {
            case 290: goto backwardBand;
            case 294: goto sideBand;
            case 292: goto forwardBand;
            case 19: case 193: goto runningTurn;
            case 187: goto pivot;
            case 183: goto brake;
            default: goto checkSpeed;
            }

        brake:
            // Clip 183 brakes into the requested heading before the next stride.
            r.s32(a1, g.read<uint16_t>(r.u32(player) + heading));
            r.s32(a2, g.read<uint16_t>(r.u32(player) + turnStep));
            r.s32(a0, g.read<uint16_t>(r.u32(player) + brakingHeading));
            PES6_CALL(turnToward, 0x97D090);
            g.write<uint16_t>(r.u32(player) + heading, r.u32(v0));
            r.u64(a0, r(player));
            r.s32(a1, 1024);
            PES6_CALL(slowDown, 0x97D0A0);
            r.s32(a0, g.read<uint32_t>(r.u32(player) + speed));
            r.s32(a1, 1024);
            PES6_CALL(0xA1FE80, 0x97D0AC);
            g.write<uint32_t>(r.u32(player) + speed, r.u32(v0));
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));
            PES6_CALL(atMotionStart, 0x97D0B8);
            if (r(v0)) goto finishBrake;
            goto finishRun;

        pivot:
            // Clip 187 turns by a mirrored step and applies the sampled displacement.
            r.s32(v0, 0x590000);
            r.s32(a0, 1);
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x26DE));
            r.s32(v1, -1);
            g.write<uint8_t>(r.u32(player) + turnTimer, r.u32(v0));
            r.s32(a1, g.read<uint32_t>(r.u32(player) + info));
            r.s32(v0, g.read<uint16_t>(r.u32(player) + turnStep));
            r.s32(a1, g.read<uint8_t>(r.u32(a1) + 0x2D));
            if (r(a1)) SET_GPR_VEC(c, a0, GPR_VEC(c, v1));
            multiply(c, v1, v0, a0);
            r.s32(v0, g.read<uint16_t>(r.u32(player) + heading));
            r.u64(v1, r(v1) & 0xffff);
            r.u64(a0, r(player));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            g.write<uint16_t>(r.u32(player) + heading, r.u32(v0));
            PES6_CALL(sampleMovement, 0x97D108);
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));
            PES6_CALL(atMotionStart, 0x97D110);
            if (r(v0)) goto finishPivot;
            goto finishRun;

        runningTurn:
            // For 19/193, snap the last short turn or rotate one full step.
            g.write<uint16_t>(r.u32(player) + 0x3C, 0u);
            r.s32(a1, g.read<uint16_t>(r.u32(player) + turnTarget));
            r.s32(s6, g.read<uint16_t>(r.u32(player) + turnStep));
            r.s32(a0, g.read<uint16_t>(r.u32(player) + heading));
            PES6_CALL(headingDistance, 0x97D134);
            r.u64(v0, r(v0) & 0xffff);
            r.u64(at, r.s(s6) < r.s(v0));
            if (!r(at)) goto finishTurn;
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));
            r.s32(v1, 1);
            r.s32(v0, -1);
            r.s32(a0, g.read<uint8_t>(r.u32(a0) + 0x2D));
            if (r(a0)) SET_GPR_VEC(c, v1, GPR_VEC(c, v0));
            multiply(c, v1, s6, v1);
            r.s32(v0, g.read<uint16_t>(r.u32(player) + heading));
            r.u64(v1, r(v1) & 0xffff);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            g.write<uint16_t>(r.u32(player) + heading, r.u32(v0));

        adjustSpeed:
            // Approach 1.5 times target speed and turn travel at the match tick rate.
            r.s32(v1, g.read<uint32_t>(r.u32(player) + targetSpeed));
            r.s32(v0, r.u32(v1) << 1);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, r.u32(v0) << 3);
            r.s32(a1, int32_t(r.u32(v0)) >> 4);
            if (r.s(v0) >= 0) goto scaleSpeed;
            r.s32(v0, r.u32(v0) + 15);
            r.s32(a1, int32_t(r.u32(v0)) >> 4);

        scaleSpeed:
            r.s32(v0, g.read<uint8_t>(r.u32(player) + speedAdjustment));
            r.u64(a0, r(player));
            r.s32(a2, r.u32(v0) + 12);
            PES6_CALL(approachMotionSpeed, 0x97D19C);
            r.s32(a0, g.read<uint16_t>(r.u32(player) + brakingHeading));
            r.s32(a1, g.read<uint16_t>(r.u32(player) + moveDir));
            r.s32(a2, 1024);
            PES6_CALL(turnAtTickRate, 0x97D1AC);
            g.write<uint16_t>(r.u32(player) + moveDir, r.u32(v0));
            r.s32(v0, g.read<uint16_t>(r.u32(player) + moveDir));
            g.write<uint16_t>(r.u32(player) + savedHeading, r.u32(v0));
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));
            PES6_CALL(atMotionStart, 0x97D1C0);
            if (!r(v0)) goto sampleTurn;
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));
            r.s32(a1, 287);
            r.u64(a2, 0);
            PES6_CALL(setMotionProgress, 0x97D1D8);
            r.s32(v0, g.read<uint32_t>(r.u32(player) + speed));
            g.write<uint32_t>(r.u32(player) + savedSpeed, r.u32(v0));
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));
            r.s32(a1, 4);
            PES6_CALL(commitMotion, 0x97D1EC);
            goto checkSpeed;

        forwardBand:
            // Hysteresis around the forward, sideways and backward running boundaries.
            r.u64(v0, r(angleGap) & 0xffff);
            r.u64(at, r.s(v0) < 37);
            if (!r(at)) goto keepForwardPhase;
            r.u64(angleGap, 31);

        keepForwardPhase:
            r.s32(keepPhase, 1);
            goto checkSpeed;

        sideBand:
            r.u64(v1, r(angleGap) & 0xffff);
            r.u64(at, r.s(v1) < 33);
            if (!r(at)) goto upperSideBand;
            r.u64(v0, r.s(v1) < 28);
            if (r(v0)) goto upperSideBand;
            r.u64(angleGap, 33);
            goto keepSidePhase;

        upperSideBand:
            r.u64(v0, r.s(v1) < 96);
            if (r(v0)) goto keepSidePhase;
            r.u64(at, r.s(v1) < 101);
            if (!r(at)) goto keepSidePhase;
            r.u64(angleGap, 95);

        keepSidePhase:
            r.s32(keepPhase, 1);
            goto checkSpeed;

        backwardBand:
            r.u64(v0, r(angleGap) & 0xffff);
            r.u64(v0, r.s(v0) < 92);
            if (r(v0)) goto keepBackwardPhase;
            r.u64(angleGap, 97);

        keepBackwardPhase:
            r.s32(keepPhase, 1);

        checkSpeed:
            // At high speed require both direction errors to stay below a quarter turn.
            r.s32(v0, g.read<uint32_t>(r.u32(player) + speed));

            r.u64(at, r.s(v0) < 2049);
            if (!r(at)) goto checkReversal;

        selectStride:
            r.u64(v0, r(angleGap) & 0xffff);
            r.u64(at, r.s(v0) < 97);
            if (!r(at)) goto runBackward;
            r.u64(at, r.s(v0) < 33);
            if (!r(at)) goto runSideways;

            // Forward run 292. Transfer progress when switching within the gait family.
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));
            r.s32(a1, 292);
            r.s32(v0, g.read<uint16_t>(r.u32(a0) + 0x30));
            if (r(v0) == r(a1)) goto markStride;
            if (!r(keepPhase)) goto startForward;
            PES6_CALL(motionProgress, 0x97D2C0);
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));
            r.u64(a2, r(v0));
            r.s32(a1, 292);
            PES6_CALL(setMotionProgress, 0x97D2D0);
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));
            goto commitForward;

        startForward:
            r.u64(a2, 0);
            PES6_CALL(setMotion, 0x97D2E0);
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));

        commitForward:
            r.s32(a1, 4);
            PES6_CALL(commitMotion, 0x97D2EC);

        markStride:
            r.s32(v0, 4);

        checkArrival:
            // Close to the aim, clear pending commands and start the stop transition.
            g.write<uint16_t>(r.u32(player) + strideMode, r.u32(v0));
            r.s32(a0, g.read<uint16_t>(r.u32(player) + heading));
            r.u64(a1, r(bearing));
            PES6_CALL(headingDistance, 0x97D300);
            r.s32(a1, g.read<uint16_t>(r.u32(player) + moveDir));
            r.u64(headingError, r(v0) & 0xffff);
            r.u64(a0, r(facing));
            PES6_CALL(coarseDistance, 0x97D310);
            r.u64(at, r.s(aimDistance) < 256);
            r.u64(a2, r(v0) & 0xffff);
            if (!r(at)) goto steerRun;
            r.s32(v0, g.read<int16_t>(r.u32(player) + nearThreshold));
            r.u64(at, r.s(aimDistance) < r.s(v0));
            if (!r(at)) goto steerRun;
            r.u64(a1, r(facing));
            r.u64(a0, r(player));
            g.write<uint32_t>(r.u32(player) + pendingCommands, 0u);
            PES6_CALL(0x97A6D0, 0x97D33C);
            r.s32(v1, 11);
            g.write<uint16_t>(r.u32(player) + subAction, r.u32(v1));

        endStep:
            goto finishRun;

        refreshAim:
            // Refresh the aim from the CPU target, with post and restart corrections.
            c->f[12] = g.read<float>(r.u32(player) + aimX);
            r.s32(facing, g.read<uint16_t>(r.u32(player) + desiredFacing));
            c->f[13] = g.read<float>(r.u32(player) + aimZ);
            r.u64(a0, r(player));
            PES6_CALL(angleTo, 0x97D360);
            if (aimAroundPost(g, player))
            {
                PES6_CALL(angleTo, 0x97D494);
                r.u64(v0, r(v0) & 0xFFFF);
                goto storeBearing;
            }

            r.s32(v0, 0x590000);
            r.s32(v1, 6);
            r.s32(a0, g.read<uint8_t>(r.u32(v0) + 0x1F24));
            if (r(a0) == r(v1)) goto restartAim;
            r.s32(v0, 3);
            if (r(a0) == r(v0)) goto restartAim;
            r.s32(v0, 1);
            if (r(a0) == r(v0)) goto restartAim;
            r.s32(v0, 2);
            if (r(a0) == r(v0)) goto restartAim;

        useBearing:
            r.u64(v0, r(a1) & 0xffff);

        storeBearing:
            r.u64(bearing, r(v0) & 0xffff);
            g.write<uint32_t>(r.u32(player) + aimBearing, r.u32(bearing));
            PES6_BACK(0x97D4E4, 0x97D014);
            goto compareBearings;

        restartAim:
            r.u64(a0, r(player));
            PES6_CALL(0xBA1DF0, 0x97D4EC);
            r.u64(a1, r(v0) & 0xffff);
            PES6_BACK(0x97D4F4, 0x97D4DC);
            goto useBearing;

        finishBrake:
            // Finish braking. Settle into idle or continue moving at low speed.
            r.s32(a1, g.read<uint16_t>(r.u32(player) + brakingHeading));
            r.s32(a0, g.read<uint16_t>(r.u32(player) + heading));
            PES6_CALL(coarseDistance, 0x97D500);
            r.u64(v0, r(v0) & 0xffff);
            r.u64(at, r.s(v0) < 33);
            if (r(at)) goto alignHeading;

        checkIdle:
            r.s32(v0, g.read<uint32_t>(r.u32(player) + speed));
            r.u64(at, r.s(v0) < 1024);
            if (!r(at)) goto slowStride;
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));
            r.u64(a1, 0);
            r.u64(a2, 0);
            PES6_CALL(setMotion, 0x97D530);
            g.write<uint32_t>(r.u32(player) + speed, 0u);
            PES6_BACK(0x97D538, 0x97D278);
            goto checkSpeed;

        slowStride:
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));
            r.s32(a1, 2);
            r.s32(a2, 16);
            PES6_CALL(setMotion, 0x97D548);
            g.write<uint8_t>(r.u32(player) + turnTimer, 0u);
            PES6_BACK(0x97D550, 0x97D278);
            goto checkSpeed;

        alignHeading:
            r.s32(v0, g.read<uint16_t>(r.u32(player) + brakingHeading));
            g.write<uint16_t>(r.u32(player) + heading, r.u32(v0));
            PES6_BACK(0x97D55C, 0x97D518);
            goto checkIdle;

        finishPivot:
            // Finish the pivot and keep the new direction for the next update.
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));
            PES6_CALL(0x208610, 0x97D564);
            r.s32(v0, g.read<uint16_t>(r.u32(player) + turnTarget));
            g.write<uint16_t>(r.u32(player) + moveDir, r.u32(v0));
            g.write<uint16_t>(r.u32(player) + savedHeading, r.u32(v0));
            g.write<uint8_t>(r.u32(player) + turnTimer, 0u);
            PES6_BACK(0x97D578, 0x97D278);
            goto checkSpeed;

        finishTurn:
            r.s32(v0, g.read<uint16_t>(r.u32(player) + turnTarget));
            g.write<uint16_t>(r.u32(player) + heading, r.u32(v0));
            PES6_BACK(0x97D584, 0x97D174);
            goto adjustSpeed;

        sampleTurn:
            r.u64(a0, r(player));
            PES6_CALL(sampleMovement, 0x97D58C);
            goto finishRun;

        checkReversal:
            // A sharp reversal at speed goes to step 10.
            r.s32(a1, g.read<uint16_t>(r.u32(player) + moveDir));
            r.u64(a0, r(bearing));
            PES6_CALL(headingDistance, 0x97D5A0);
            r.u64(v1, r(v0) & 0xffff);
            r.u64(v1, r.s(v1) < 16384);
            if (r(v1)) goto checkFacing;
            r.s32(v1, 10);

        reverseDirection:
            g.write<uint16_t>(r.u32(player) + subAction, r.u32(v1));
            goto finishRun;

        checkFacing:
            r.s32(a1, g.read<uint16_t>(r.u32(player) + heading));
            r.u64(a0, r(facing));
            PES6_CALL(headingDistance, 0x97D5C8);
            r.u64(v1, r(v0) & 0xffff);
            r.u64(v1, r.s(v1) < 16384);
            if (r(v1))
            {
                PES6_BACK(0x97D5D8, 0x97D288);
                goto selectStride;
            }
            r.s32(v1, 10);
            PES6_BACK(0x97D5E0, 0x97D5BC);
            goto reverseDirection;

        runBackward:
            // Backward run 290, unless a special turn takes priority.
            r.u64(a0, r(player));
            r.u64(a1, r(facing));
            r.u64(a2, r(bearing));
            PES6_CALL(0xA09C00, 0x97D5F0);
            if (r(v0)) goto finishRun;
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));
            r.s32(a1, 290);
            r.s32(v0, g.read<uint16_t>(r.u32(a0) + 0x30));
            if (r(v0) == r(a1))
            {
                PES6_BACK(0x97D60C, 0x97D2F4);
                goto markStride;
            }
            if (!r(keepPhase)) goto startBackward;
            PES6_CALL(motionProgress, 0x97D61C);
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));
            r.u64(a2, r(v0));
            r.s32(a1, 290);
            PES6_CALL(setMotionProgress, 0x97D62C);
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));
            goto commitBackward;

        startBackward:
            r.u64(a2, 0);
            PES6_CALL(setMotion, 0x97D63C);
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));

        commitBackward:
            r.s32(a1, 4);
            PES6_CALL(commitMotion, 0x97D648);
            r.s32(v0, 4);
            PES6_BACK(0x97D650, 0x97D2F8);
            goto checkArrival;

        runSideways:
            // Side run 294. Pick the mirrored clip from the signed direction difference.
            r.u64(a0, r(player));
            r.u64(a1, r(facing));
            r.u64(a2, r(bearing));
            PES6_CALL(0xA09C00, 0x97D660);
            if (r(v0)) goto finishRun;
            r.u64(a0, r(player));
            r.u64(a1, r(facing));
            r.u64(a2, r(bearing));
            PES6_CALL(0xA09A50, 0x97D678);
            if (r(v0)) goto finishRun;
            r.u64(v1, r(bearing) & 0xffff);
            r.u64(v0, r(facing) & 0xffff);
            r.s32(v1, r.u32(v1) - r.u32(v0));
            r.s32(a1, 294);
            r.s32(v0, 0x10000);
            r.s32(v0, r.u32(v1) + r.u32(v0));
            r.u64(a0, r(v0) & 0xffff);
            r.s32(v1, 0x8001);
            r.s32(v0, g.read<uint32_t>(r.u32(player) + info));
            r.u64(v1, r.s(a0) < r.s(v1));
            g.write<uint8_t>(r.u32(v0) + 0x2D, r.u32(v1));
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));
            r.s32(v0, g.read<uint16_t>(r.u32(a0) + 0x30));
            if (r(v0) == r(a1))
            {
                PES6_BACK(0x97D6BC, 0x97D2F4);
                goto markStride;
            }
            if (!r(keepPhase)) goto startSideRun;
            PES6_CALL(motionProgress, 0x97D6CC);
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));
            r.u64(a2, r(v0));
            r.s32(a1, 294);
            PES6_CALL(setMotionProgress, 0x97D6DC);
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));
            goto commitSideRun;

        startSideRun:
            r.u64(a2, 0);
            PES6_CALL(setMotion, 0x97D6EC);
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));

        commitSideRun:
            r.s32(a1, 4);
            PES6_CALL(commitMotion, 0x97D6F8);
            PES6_BACK(0x97D700, 0x97D2F4);
            goto markStride;

        steerRun:
            // Steer this stride. Reassess the running mode when the countdown expires.
            r.u64(a0, r(player));
            r.u64(a1, r(bearing));
            r.u64(a3, r(aimDistance));
            PES6_CALL(steerLocomotion, 0x97D710);
            r.s32(v1, g.read<uint16_t>(r.u32(player) + moveDir));
            g.write<uint16_t>(r.u32(player) + savedHeading, r.u32(v1));
            r.s32(v1, g.read<uint8_t>(r.u32(player) + countdown));
            if (r(v1)) goto finishRun;
            r.u64(a2, r(angleGap));
            r.u64(a3, r(headingError));
            r.u64(t0, r(aimDistance));
            r.u64(t1, r(ballKey));
            r.u64(a0, r(player));
            r.u64(a1, r(bearing));
            r.s32(t2, 1);
            PES6_CALL(0x90AD50, 0x97D744);
            g.write<uint8_t>(r.u32(player) + movementChoice, r.u32(v0));
            r.s32(v1, 4);
            r.s32(a0, g.read<uint8_t>(r.u32(player) + movementChoice));
            if (r(a0) == r(v1)) goto releaseRun;
            if (!r(a0)) goto prepareStep29;
            r.s32(v1, 1);
            if (r(a0) == r(v1)) goto finishRun;
            r.s32(v1, 3);
            if (r(a0) == r(v1)) goto checkRelease;
            PES6_BACK(0x97D780, 0x97D34C);
            goto endStep;

        checkRelease:
            // Keep running near the ball, otherwise release to step 1 once aligned.
            r.s32(v0, 0x590000);
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x1E4C));
            if (r(v0)) goto releaseIfAligned;
            r.u64(a0, r(player));
            PES6_CALL(0xA09950, 0x97D798);
            if (r(v0)) goto releaseIfAligned;
            r.s32(a0, g.read<uint32_t>(r.u32(player) + ballRange));
            r.s32(v1, 0x90000);
            r.u64(v1, r(a0) < r(v1));
            if (r(v1)) goto finishRun;

        releaseIfAligned:
            r.s32(a0, g.read<uint16_t>(r.u32(player) + moveDir));
            r.u64(a1, r(bearing));
            PES6_CALL(coarseDistance, 0x97D7C0);
            r.u64(v1, r(v0) & 0xffff);
            r.u64(at, r.s(v1) < 17);
            if (!r(at)) goto finishRun;
            r.s32(v1, 1);
            g.write<uint16_t>(r.u32(player) + subAction, r.u32(v1));
            PES6_BACK(0x97D7DC, 0x97D34C);
            goto endStep;

        prepareStep29:
            // Prepare the change to step 29 while keeping the desired facing.
            r.u64(a1, r(facing));
            r.u64(a0, r(player));
            PES6_CALL(0x97A6D0, 0x97D7E8);
            r.s32(v1, 29);
            g.write<uint16_t>(r.u32(player) + subAction, r.u32(v1));
            PES6_BACK(0x97D7F4, 0x97D34C);
            goto endStep;

        releaseRun:
            r.s32(v1, 1);
            g.write<uint16_t>(r.u32(player) + subAction, r.u32(v1));
            PES6_BACK(0x97D800, 0x97D34C);
            goto endStep;

        finishRun:
            return frame.restoreAndReturn(0x97D82C);
        }

        Result updateFreeJog(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            constexpr int player = s4, aimDistance = s3, ballKey = s6, bearing = s1, facing = s2, angleGap = s0, keepPhase = s5;
            Frame frame{g, 144, 112, 7, 0};
            if (!frame.enter()) return Result::Declined;

            // Charge effort and alternate the bearing updates between even and odd actors.
            r.u64(ballKey, r(a2));
            r.u64(player, r(a0));
            r.u64(aimDistance, r(a1));
            r.s32(a1, -100);
            PES6_CALL(addEnergy, 0x97D870);
            r.s32(v0, 0x590000);
            r.s32(v1, g.read<uint8_t>(r.u32(player) + id));
            r.s32(a0, g.read<uint32_t>(r.u32(v0) + 0x1DC4));
            r.u64(v0, r(v1) & 0x1);
            r.u64(a0, r(a0) & 0x1);
            if (r.s(v1) >= 0) goto chooseUpdate;
            if (!r(v0)) goto chooseUpdate;
            r.s32(v0, r.u32(v0) - 2);

        chooseUpdate:
            if (r(a0) != r(v0)) goto refreshFacing;

            // Hold the previous direction until the jog countdown expires.
            r.s32(v0, g.read<uint8_t>(r.u32(player) + jogCountdown));
            r.s32(facing, g.read<uint16_t>(r.u32(player) + desiredFacing));
            if (!r(v0)) goto refreshJogAim;
            r.s32(v0, g.read<uint8_t>(r.u32(player) + jogCountdown));
            r.s32(bearing, g.read<uint16_t>(r.u32(player) + aimBearing));
            r.s32(v0, r.u32(v0) - 1);
            g.write<uint8_t>(r.u32(player) + jogCountdown, r.u32(v0));

        checkJogTurn:
            // Stop a fast jog when the desired turn reaches a quarter turn.
            r.s32(v0, g.read<uint32_t>(r.u32(player) + speed));
            r.u64(at, r.s(v0) < 4353);
            if (r(at)) goto compareBearings;
            r.s32(a1, g.read<uint16_t>(r.u32(player) + moveDir));
            r.u64(a0, r(bearing));
            PES6_CALL(coarseDistance, 0x97D8D4);
            r.u64(v0, r(v0) & 0xffff);
            r.u64(v0, r.s(v0) < 64);
            if (r(v0)) goto compareBearings;
            r.u64(a1, r(facing));
            r.u64(a0, r(player));
            g.write<uint32_t>(r.u32(player) + pendingCommands, 0u);
            PES6_CALL(0x97A6D0, 0x97D8F4);
            r.s32(v1, 11);
            g.write<uint16_t>(r.u32(player) + subAction, r.u32(v1));
            goto finishJog;

        refreshJogAim:
            // Aim at the CPU target, steering around a post if necessary.
            c->f[12] = g.read<float>(r.u32(player) + aimX);
            c->f[13] = g.read<float>(r.u32(player) + aimZ);
            r.u64(a0, r(player));
            PES6_CALL(angleTo, 0x97D910);
            if (aimAroundPost(g, player))
            {
                PES6_CALL(angleTo, 0x97DA44);
                r.u64(v0, r(v0) & 0xFFFF);
                goto saveJogBearing;
            }

            r.s32(v0, 0x590000);
            r.s32(v1, 6);
            r.s32(a0, g.read<uint8_t>(r.u32(v0) + 0x1F24));
            if (r(a0) == r(v1)) goto restartJogAim;
            r.s32(v0, 3);
            if (r(a0) == r(v0)) goto restartJogAim;
            r.s32(v0, 1);
            if (r(a0) == r(v0)) goto restartJogAim;
            r.s32(v0, 2);
            if (r(a0) == r(v0)) goto restartJogAim;

        useJogBearing:
            r.u64(v0, r(a1) & 0xffff);

        saveJogBearing:
            r.u64(bearing, r(v0) & 0xffff);
            g.write<uint32_t>(r.u32(player) + aimBearing, r.u32(bearing));
            PES6_BACK(0x97DA94, 0x97D8C0);
            goto checkJogTurn;

        restartJogAim:
            r.u64(a0, r(player));
            PES6_CALL(0xBA1DF0, 0x97DA9C);
            r.u64(a1, r(v0) & 0xffff);
            PES6_BACK(0x97DAA4, 0x97DA8C);
            goto useJogBearing;

        refreshFacing:
            // On the other tick face the ball or the restart position.
            r.s32(v0, 0x590000);
            r.s32(v1, 1);
            r.s32(a0, g.read<uint8_t>(r.u32(v0) + 0x1F24));
            if (r(a0) == r(v1)) goto restartFacing;
            r.s32(v0, 3);
            if (r(a0) == r(v0)) goto restartFacing;
            r.s32(v0, 6);
            if (r(a0) == r(v0)) goto restartFacing;
            r.s32(v0, 2);
            if (r(a0) == r(v0)) goto restartFacing;
            r.s32(v0, g.read<uint16_t>(r.u32(player) + ballBearing));
            goto saveFacing;

        restartFacing:
            r.s32(v0, 0xCC0000);
            r.s32(v0, g.read<uint8_t>(r.u32(v0) - 0x339E));
            if (r(v0)) goto faceBall;
            r.s32(v0, 0x590000);
            r.s32(a0, g.sp() + 140);
            r.s32(a2, g.read<uint8_t>(r.u32(v0) + 0x1E4D));
            r.s32(a1, g.sp() + 136);
            PES6_CALL(0xB798F0, 0x97DB08);
            c->f[12] = g.read<float>(g.sp() + 0x8C);
            c->f[13] = g.read<float>(g.sp() + 0x88);
            r.u64(a0, r(player));
            PES6_CALL(angleTo, 0x97DB18);
            r.u64(v0, r(v0) & 0xffff);
            goto saveFacing;

        faceBall:
            r.s32(v0, g.read<uint16_t>(r.u32(player) + ballBearing));

        saveFacing:
            g.write<uint16_t>(r.u32(player) + desiredFacing, r.u32(v0));
            r.s32(bearing, g.read<uint16_t>(r.u32(player) + aimBearing));
            r.u64(facing, r(v0) & 0xffff);
            PES6_BACK(0x97DB34, 0x97D8C0);
            goto checkJogTurn;

        compareBearings:
            // Save the requested speed and select a gait by the facing error.
            r.s32(v0, g.read<uint32_t>(r.u32(player) + targetSpeed));
            r.u64(a0, r(bearing));
            r.u64(a1, r(facing));
            g.write<uint32_t>(r.u32(player) + savedSpeed, r.u32(v0));
            PES6_CALL(coarseDistance, 0x97DB48);
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));
            r.u64(angleGap, r(v0) & 0xffff);
            r.s32(v1, g.read<uint16_t>(r.u32(a0) + 0x30));
            r.u64(keepPhase, 0);
            r.s32(v0, r.u32(v1));
            switch (r.u32(v1))
            {
            case 277: goto backwardBand;
            case 281: goto sideBand;
            case 279: goto forwardBand;
            default: goto selectJog;
            }

        forwardBand:
            // Keep the forward clip through small angle changes.
            r.u64(v0, r(angleGap) & 0xffff);
            r.u64(at, r.s(v0) < 37);
            if (!r(at)) goto keepForwardPhase;
            r.u64(angleGap, 31);

        keepForwardPhase:
            r.s32(keepPhase, 1);
            goto selectJog;

        sideBand:
            // Hold the turn target during the middle of side-step 281.
            r.s32(keepPhase, 1);
            PES6_CALL(motionProgress, 0x97DBA4);
            r.u64(at, r.s(v0) < 1501);
            if (r(at)) goto holdSideStep;
            r.u64(at, r.s(v0) < 7000);
            if (!r(at)) goto holdSideStep;
            r.s32(bearing, g.read<uint16_t>(r.u32(player) + turnTarget));
            r.u64(angleGap, 33);
            goto selectJog;

        backwardBand:
            // Delay leaving backward jog 277 at the boundary.
            r.u64(v0, r(angleGap) & 0xffff);
            r.u64(v0, r.s(v0) < 92);
            if (r(v0)) goto keepBackwardPhase;
            r.u64(angleGap, 97);

        keepBackwardPhase:
            r.s32(keepPhase, 1);

        selectJog:
            r.u64(v0, r(angleGap) & 0xffff);

            r.u64(at, r.s(v0) < 97);
            if (!r(at)) goto jogBackward;
            r.u64(at, r.s(v0) < 33);
            if (r(at)) goto jogForward;

            // Check the side-step mirror. On a reversal lock the opposite bearing.
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));
            r.s32(a1, 281);
            r.s32(v0, g.read<uint16_t>(r.u32(a0) + 0x30));
            if (r(v0) != r(a1)) goto startSideStep;
            r.s32(a1, g.read<uint8_t>(r.u32(a0) + 0x2D));
            r.u64(a2, r(facing) & 0xffff);
            r.u64(v0, r(bearing) & 0xffff);
            r.s32(v1, 0x10000);
            r.s32(a0, r.u32(v0) - r.u32(a2));
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, 0x8001);
            r.u64(v1, r(v1) & 0xffff);
            r.u64(v0, r.s(v1) < r.s(v0));
            if (r(a1) == r(v0)) goto checkArrival;
            r.s32(v0, 0x590000);
            r.s32(v1, r.u32(a2) + 32767);
            r.s32(a0, g.read<uint8_t>(r.u32(v0) + 0x26EC));
            r.s32(v0, r.u32(v1) + 1);
            g.write<uint8_t>(r.u32(player) + jogCountdown, r.u32(a0));
            r.u64(bearing, r(v0) & 0xffff);
            g.write<uint32_t>(r.u32(player) + aimBearing, r.u32(bearing));
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));
            PES6_CALL(motionProgress, 0x97DC60);
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));
            r.u64(a2, r(v0));
            r.s32(a1, 277);
            PES6_CALL(setMotionProgress, 0x97DC70);

            // Scale backward playback by 1.4 times the match tick length.
            r.s32(v1, g.read<uint32_t>(r.u32(gp) - 0x7EA4));
            r.s32(v0, 0x3FB30000);
            r.u64(a0, r(v0) | 0x3333);
            c->f[1] = std::bit_cast<float>(r.u32(a0));
            r.s32(v0, g.read<uint32_t>(r.u32(player) + info));
            c->f[0] = g.read<float>(r.u32(v1));
            c->f[0] = FPU_MUL_S(c->f[1], c->f[0]);
            g.write<float>(r.u32(v0) + 0x28, c->f[0]);
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));
            r.s32(a1, 8);
            PES6_CALL(commitMotion, 0x97DC9C);
            r.s32(a0, g.read<uint16_t>(r.u32(player) + heading));
            goto checkDistance;

        jogForward:
            // Start forward jog 279, carrying over progress between compatible clips.
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));
            r.s32(a1, 279);
            r.s32(v0, g.read<uint16_t>(r.u32(a0) + 0x30));
            if (r(v0) == r(a1)) goto checkArrival;
            if (!r(keepPhase)) goto startForward;
            PES6_CALL(motionProgress, 0x97DCC8);
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));
            r.u64(a2, r(v0));
            r.s32(a1, 279);
            PES6_CALL(setMotionProgress, 0x97DCD8);
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));
            goto commitForward;

        startForward:
            r.u64(a2, 0);
            PES6_CALL(setMotion, 0x97DCE8);
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));

        commitForward:
            r.s32(a1, 4);
            PES6_CALL(commitMotion, 0x97DCF4);

        checkArrival:
            // Check for arrival before steering another stride.
            r.s32(a0, g.read<uint16_t>(r.u32(player) + heading));

        checkDistance:
            r.u64(a1, r(bearing));
            PES6_CALL(headingDistance, 0x97DD00);
            r.s32(a1, g.read<uint16_t>(r.u32(player) + moveDir));
            r.u64(a0, r(facing));
            PES6_CALL(coarseDistance, 0x97DD0C);
            r.u64(at, r.s(aimDistance) < 256);
            r.u64(a2, r(v0) & 0xffff);
            if (!r(at)) goto steerJog;
            r.s32(v0, g.read<int16_t>(r.u32(player) + nearThreshold));
            r.u64(at, r.s(aimDistance) < r.s(v0));
            if (!r(at)) goto steerJog;
            r.u64(a1, r(facing));
            r.u64(a0, r(player));
            g.write<uint32_t>(r.u32(player) + pendingCommands, 0u);
            PES6_CALL(0x97A6D0, 0x97DD38);
            r.s32(v1, 11);
            g.write<uint16_t>(r.u32(player) + subAction, r.u32(v1));

        endStep:
            goto finishJog;

        holdSideStep:
            // Keep the side-step in the overlap with forward and backward jogs.
            r.u64(v1, r(angleGap) & 0xffff);
            r.u64(at, r.s(v1) < 33);
            if (!r(at)) goto upperSideBand;
            r.u64(v0, r.s(v1) < 28);
            if (r(v0)) goto upperSideBand;
            r.u64(angleGap, 33);
            PES6_BACK(0x97DD6C, 0x97DBE8);
            goto selectJog;

        upperSideBand:
            r.u64(v0, r.s(v1) < 96);
            if (r(v0))
            {
                PES6_BACK(0x97DD78, 0x97DBE8);
                goto selectJog;
            }
            r.u64(at, r.s(v1) < 101);
            if (!r(at))
            {
                PES6_BACK(0x97DD84, 0x97DBE8);
                goto selectJog;
            }
            r.u64(angleGap, 95);
            PES6_BACK(0x97DD8C, 0x97DBE8);
            goto selectJog;

        jogBackward:
            // Switch to backward jog and scale its playback rate.
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));
            r.s32(a1, 277);
            r.s32(v0, g.read<uint16_t>(r.u32(a0) + 0x30));
            if (r(v0) == r(a1))
            {
                PES6_BACK(0x97DDA0, 0x97DCFC);
                goto checkArrival;
            }
            if (!r(keepPhase)) goto startBackward;
            PES6_CALL(motionProgress, 0x97DDB0);
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));
            r.u64(a2, r(v0));
            r.s32(a1, 277);
            PES6_CALL(setMotionProgress, 0x97DDC0);
            r.s32(v1, g.read<uint32_t>(r.u32(gp) - 0x7EA4));
            goto scalePlayback;

        startBackward:
            r.u64(a2, 0);
            PES6_CALL(setMotion, 0x97DDD0);
            r.s32(v1, g.read<uint32_t>(r.u32(gp) - 0x7EA4));

        scalePlayback:
            r.s32(v0, 0x3FB30000);
            r.u64(a0, r(v0) | 0x3333);
            c->f[1] = std::bit_cast<float>(r.u32(a0));
            r.s32(v0, g.read<uint32_t>(r.u32(player) + info));
            c->f[0] = g.read<float>(r.u32(v1));
            c->f[0] = FPU_MUL_S(c->f[1], c->f[0]);
            g.write<float>(r.u32(v0) + 0x28, c->f[0]);
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));
            r.s32(a1, 4);
            PES6_CALL(commitMotion, 0x97DDFC);
            PES6_BACK(0x97DE04, 0x97DCFC);
            goto checkArrival;

        startSideStep:
            // Turn the body a quarter turn to the appropriate side of travel.
            r.u64(a2, 0);
            PES6_CALL(setMotion, 0x97DE0C);
            r.u64(a3, r(bearing) & 0xffff);
            r.u64(v0, r(facing) & 0xffff);
            r.s32(v1, r.u32(a3) - r.u32(v0));
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));
            r.s32(v0, 0x10000);
            r.s32(v1, r.u32(v1) + r.u32(v0));
            r.s32(v0, 0x8001);
            r.u64(v1, r(v1) & 0xffff);
            r.u64(a2, r.s(v1) < r.s(v0));
            r.s32(v1, 1);
            r.s32(v0, -1);
            g.write<uint8_t>(r.u32(a0) + 0x2D, r.u32(a2));
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));
            r.s32(a0, g.read<uint8_t>(r.u32(a0) + 0x2D));
            if (r(a0)) SET_GPR_VEC(c, v1, GPR_VEC(c, v0));
            r.s32(v0, r.u32(v1) << 14);
            r.s32(v0, r.u32(a3) + r.u32(v0));
            g.write<uint16_t>(r.u32(player) + heading, r.u32(v0));
            r.s32(a0, g.read<uint32_t>(r.u32(player) + info));
            r.s32(a1, 4);
            PES6_CALL(commitMotion, 0x97DE60);
            PES6_BACK(0x97DE68, 0x97DCFC);
            goto checkArrival;

        steerJog:
            // Steer, save travel, then test the next gait with rescaled distances.
            r.u64(a1, r(bearing));
            r.u64(a0, r(player));
            r.u64(a3, r(aimDistance));
            PES6_CALL(steerLocomotion, 0x97DE78);
            r.s32(v1, g.read<uint16_t>(r.u32(player) + moveDir));
            g.write<uint16_t>(r.u32(player) + savedHeading, r.u32(v1));
            r.s32(v1, g.read<uint8_t>(r.u32(player) + countdown));
            if (r(v1)) goto finishJog;
            r.s32(v0, 0x66660000);
            r.s32(v1, r.u32(aimDistance) << 2);
            r.u64(v0, r(v0) | 0x6667);
            multiply(c, 0, v0, v1);
            r.s32(a0, r.u32(v1) >> 31);
            r.u64(v1, c->hi);
            r.s32(v0, r.u32(ballKey) << 2);
            r.s32(v0, r.u32(v0) + r.u32(ballKey));
            r.s32(a2, int32_t(r.u32(v0)) >> 2);
            r.s32(v1, int32_t(r.u32(v1)) >> 1);
            r.s32(a1, r.u32(v1) + r.u32(a0));
            if (r.s(v0) >= 0) goto testGait;
            r.s32(v0, r.u32(v0) + 3);
            r.s32(a2, int32_t(r.u32(v0)) >> 2);

        testGait:
            r.u64(a0, r(player));
            r.u64(a3, 0);
            PES6_CALL(0x90B1E0, 0x97DED4);
            r.u64(v1, r(v0) & 0xff);
            if (r(v1)) goto finishJog;
            r.s32(v1, 1);
            g.write<uint16_t>(r.u32(player) + subAction, r.u32(v1));
            PES6_BACK(0x97DEEC, 0x97DD48);
            goto endStep;

        finishJog:
            return frame.restoreAndReturn(0x97DF14);
        }

        Result classifyKeeperThreat(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            constexpr int attacker = s4, keeper = s3, goalAngle = s7, currentFrame = s1;
            constexpr int contactFrame = s0, windowStart = s5, mask = s2, suppressSecondBit = s6;
            Frame frame{g, 144, 128, 8, 0};
            if (!frame.enter()) return Result::Declined;
            r.s32(v0, 11);
            r.u64(suppressSecondBit, 0);
            r.u64(attacker, r(a0));

            // Ignore the opening interval of ball action 11.
            r.s32(v1, g.read<uint32_t>(r.u32(gp) - 0x7DFC));
            r.s32(v1, g.read<uint16_t>(r.u32(v1) + 0x84));
            r.u64(mask, 0);
            if (r(v1) != r(v0)) goto measureThreat;
            r.s32(v0, 0x590000);
            r.s32(v1, 0x590000);
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x26EC));
            c->f[1] = g.read<float>(r.u32(v1) + 0x26D8);
            c->f[0] = ps2::fromInt(int32_t(r.u32(v0)));

            r.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
            if (!(c->fcr31 & 0x800000u)) goto measureThreat;
            r.u64(v0, 0);
            goto finishThreat;

        measureThreat:
            // Measure the attacker's facing error and truncate the animation frame.
            r.u64(a0, r(attacker));
            PES6_CALL(0xA9C660, 0x9C4EB4);
            r.s32(a1, g.read<uint16_t>(r.u32(attacker) + heading));
            r.u64(a0, r(v0));
            PES6_CALL(coarseDistance, 0x9C4EC0);
            r.u64(goalAngle, r(v0) & 0xffff);
            r.s32(v0, g.read<uint32_t>(r.u32(attacker) + info));
            c->f[0] = g.read<float>(r.u32(v0) + 0x38);
            c->f[0] = std::bit_cast<float>(FPU_CVT_W_S(c->f[0]));
            r.s32(currentFrame, std::bit_cast<uint32_t>(c->f[0]));
            r.s32(a0, g.read<uint8_t>(r.u32(attacker) + id));
            PES6_CALL(opponentKeeper, 0x9C4EDC);
            r.u64(v1, r(v0) & 0xff);
            r.s32(v0, 255);
            if (r(v1) == r(v0))
            {
                r.s32(a0, 1);
                goto findKeeper;
            }
            r.s32(a0, g.read<uint8_t>(r.u32(attacker) + id));
            PES6_CALL(opponentKeeper, 0x9C4EF4);
            r.u64(v1, r(v0) & 0xff);
            r.s32(v0, 23);
            divide(c, r.u32(v1), r.u32(v0));
            r.u64(a0, c->hi);

        findKeeper:
            // The other side's keeper must be inside the own-goal distance limit.
            r.s32(v1, r.u32(a0) * game::kMatchPlayerSize);
            r.s32(v0, game::kMatchPlayers);
            r.s32(keeper, r.u32(v0) + r.u32(v1));
            r.u64(a0, r(keeper));
            PES6_CALL(ownGoalDistanceSquared, 0x9C4F24);
            r.s32(v1, 0x1900000);
            r.u64(v0, r.s(v0) < r.s(v1));
            if (r(v0))
            {
                r.s32(v0, g.read<uint32_t>(r.u32(attacker) + info));
                goto reactionWindow;
            }
            r.u64(v0, 0);
            goto finishThreat;

        reactionWindow:
            // Convert the motion timing and side-dependent lead to match ticks.
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 0x4));
            r.s32(v0, g.read<uint16_t>(r.u32(v0) + 0x8));
            r.s32(a0, r.u32(v0) << 1);
            PES6_CALL(ticks, 0x9C4F4C);
            r.s32(v1, g.read<uint8_t>(r.u32(attacker) + side));
            r.u64(contactFrame, r(v0));
            r.s32(v0, 7);
            r.s32(a0, r.u32(v0) - r.u32(v1));
            PES6_CALL(ticks, 0x9C4F60);
            r.s32(v1, g.read<uint32_t>(r.u32(attacker) + info));
            r.s32(windowStart, r.u32(contactFrame) - r.u32(v0));
            r.s32(v0, g.read<uint16_t>(r.u32(v1) + 0x30));
            // The last motion comparison remains in a0 when the descriptor is used.
            r.s32(a0, r.u32(v0));
            switch (r.u32(v0))
            {
            case 730: case 729: case 732: case 731:
                goto checkPredictionWindow;
            case 734: case 733:
                goto checkKeeperBearing;
            case 904: case 906: case 907: case 902:
                goto closeMotion;
            case 644:
                r.s32(v0, g.read<uint32_t>(r.u32(attacker) + 0x23C));
                goto checkMotion644;
            case 248: case 252: case 208: case 223: case 262: case 226: case 232:
            case 230: case 684: case 687: case 683: case 775: case 779: case 778:
            case 776: case 774: case 773: case 221: case 220: case 231: case 222:
            case 204: case 207: case 217: case 216: case 213: case 206: case 215:
            case 228: case 225: case 224: case 241: case 240: case 202: case 246:
            case 245: case 244: case 201: case 238: case 258: case 251: case 250:
                goto checkLead;
            case 15:
                goto ignoreMotion;
            case 259: case 236: case 203: case 905: case 551:
            case 13: case 12: case 10: case 239:
                goto timedMotion;
            case 99: case 98:
                goto checkHeadings;
            default:
                r.s32(a0, 98);
                r.s32(v1, g.read<uint32_t>(r.u32(v1) + 4));
                goto classifyDescriptor;
            }

        checkHeadings:
            // For 98/99, compare the two headings before testing the reaction window.
            r.s32(a0, g.read<uint16_t>(r.u32(attacker) + heading));
            r.s32(a1, g.read<uint16_t>(r.u32(keeper) + heading));
            PES6_CALL(coarseDistance, 0x9C528C);
            r.u64(v0, r(v0) & 0xffff);
            r.u64(at, r.s(v0) < 97);
            if (r(at))
            {
                r.u64(v0, 0);
                goto finishThreat;
            }
            r.u64(at, r.s(currentFrame) < r.s(windowStart));
            if (!r(at))
            {
                r.s32(a0, 4);
                goto testChance;
            }

        outsideHeadingWindow:
            r.u64(v0, 0);
            goto finishThreat;

        timedMotion:
            // These clips threaten only from the lead frame through contact plus four ticks.
            r.u64(v0, r.s(currentFrame) < r.s(windowStart));
            if (r(v0)) goto ignoreMotion;
            r.s32(a0, 4);
            PES6_CALL(ticks, 0x9C52C4);
            r.s32(v0, r.u32(contactFrame) + r.u32(v0));
            r.u64(at, r.s(v0) < r.s(currentFrame));
            if (r(at)) goto ignoreMotion;
            r.s32(v0, 7);
            goto finishThreat;

        ignoreMotion:
            r.u64(v0, 0);
            goto finishThreat;

        checkLead:
            r.u64(at, r.s(currentFrame) < r.s(windowStart));
            if (!r(at))
            {
                r.s32(a0, 4);
                goto checkEndFrame;
            }

        outsideLead:
            r.u64(v0, 0);
            goto finishThreat;

        checkMotion644:
            // Clip 644 also requires the attacker's final record word to be below 64.
            r.u64(v0, r(v0) < 64);
            if (r(v0)) goto closeMotion;
            r.u64(v0, 0);
            goto finishThreat;

        closeMotion:
            r.u64(v0, r.s(currentFrame) < r.s(windowStart));
            if (r(v0)) goto noThreat;
            r.s32(a0, 4);
            PES6_CALL(ticks, 0x9C5320);
            r.s32(v0, r.u32(contactFrame) + r.u32(v0));
            r.u64(at, r.s(v0) < r.s(currentFrame));
            if (r(at)) goto noThreat;
            r.s32(v0, 7);
            goto finishThreat;

        checkKeeperBearing:
            // For 733/734 check whether the keeper faces the attacker.
            r.u64(a0, r(keeper));
            r.u64(a1, r(attacker));
            PES6_CALL(0x9B33F0, 0x9C5344);
            r.s32(a0, g.read<uint16_t>(r.u32(keeper) + heading));
            r.u64(a1, r(v0));
            PES6_CALL(coarseDistance, 0x9C5350);
            r.u64(v0, r(v0) & 0xffff);
            r.u64(v0, r.s(v0) < 56);
            if (r(v0)) goto checkPredictionWindow;
            r.u64(v0, 0);
            goto finishThreat;

        checkPredictionWindow:
            r.s32(a0, 4);
            PES6_CALL(ticks, 0x9C5370);
            r.s32(v0, r.u32(contactFrame) + r.u32(v0));
            r.u64(at, r.s(v0) < r.s(currentFrame));
            if (!r(at))
            {
                r.s32(a0, 16);
                goto predictLong;
            }
            r.u64(v0, 0);
            goto finishThreat;

        classifyDescriptor:
            // Other motions use the descriptor category and current ball distance.
            r.s32(v0, 4);
            r.s32(v1, g.read<uint8_t>(r.u32(v1) + 0xD));
            r.u64(v1, r(v1) >> 1);
            if (r(v1) == r(v0)) goto timedDescriptor;
            r.s32(v0, 3);
            if (r(v1) == r(v0)) goto timedDescriptor;
            r.s32(v0, g.read<uint32_t>(r.u32(attacker) + ballDistance));
            goto checkBallDistance;

        timedDescriptor:
            r.u64(at, r.s(currentFrame) < r.s(windowStart));
            if (!r(at))
            {
                r.s32(a0, 4);
                goto checkDescriptorEnd;
            }

        outsideDescriptorWindow:
            r.u64(v0, 0);
            goto finishThreat;

        checkBallDistance:
            r.s32(at, 0x20000);
            r.u64(at, r(at) | 0x4000);
            r.u64(at, r(v0) < r(at));
            if (!r(at)) goto predictShort;
            r.s32(v1, g.read<uint8_t>(r.u32(attacker) + actionClass));

        nearBall:
            // Class 34 also checks the keeper's range. For 36..39 the
            // attacker must have reached at least the third sub-action.
            r.s32(v0, r.u32(v1));
            switch (r.u32(v1))
            {
            case 30: case 31: case 32: case 33: case 41: case 42: case 66:
                goto classifyTiming;
            case 34:
                r.s32(v0, g.read<uint32_t>(r.u32(keeper) + ballRange));
                goto checkKeeperRange;
            case 39: case 38: goto lateStepWithRange;
            case 37: case 36: goto lateStep;
            default: goto checkSeparation;
            }

        lateStep:
            r.s32(v0, g.read<uint16_t>(r.u32(attacker) + subAction));
            r.u64(v0, r.s(v0) < 3);
            if (r(v0)) goto checkSeparation;
            r.s32(v0, 1);
            goto finishThreat;

        lateStepWithRange:
            r.s32(v0, g.read<uint16_t>(r.u32(attacker) + subAction));
            r.u64(v0, r.s(v0) < 3);
            if (r(v0)) goto checkSeparation;
            r.s32(v0, g.read<uint32_t>(r.u32(keeper) + ballRange));
            r.u64(v1, r(mask) | 0x7);
            r.u64(at, r(v0) < 641);
            r.u64(mask, r(v1) & 0xff);
            if (r(at)) goto returnRangeMask;
            r.u64(v0, r(mask) ^ 0x2);
            r.u64(mask, r(v0) & 0xff);

        returnRangeMask:
            r.u64(v0, r(mask) & 0xff);
            goto finishThreat;

        checkKeeperRange:
            r.u64(at, r(v0) < 641);
            if (r(at)) goto classifyTiming;
            r.u64(suppressSecondBit, 1);

        classifyTiming:
            // The early window sets bits 1 and 2. Add bit 0 from the lead frame.
            r.s32(a0, 4);
            PES6_CALL(ticks, 0x9C54DC);
            r.s32(v0, r.u32(contactFrame) + r.u32(v0));
            r.u64(at, r.s(v0) < r.s(currentFrame));
            if (r(at)) goto checkSeparation;
            r.u64(v1, r(mask) | 0x6);
            r.u64(v0, r.s(currentFrame) < r.s(windowStart));
            r.u64(mask, r(v1) & 0xff);
            if (r(v0)) goto adjustMask;
            r.u64(v0, r(mask) | 0x1);
            r.u64(mask, r(v0) & 0xff);

        adjustMask:
            if (!r(suppressSecondBit)) goto returnTimeMask;
            r.u64(v0, r(mask) ^ 0x2);
            r.u64(mask, r(v0) & 0xff);

        returnTimeMask:
            r.u64(v0, r(mask) & 0xff);
            goto finishThreat;

        checkSeparation:
            // Without a close ball, check the cached distance to this keeper instead.
            r.s32(v0, g.read<uint8_t>(r.u32(keeper) + id));

            r.s32(at, 0x40000);
            r.s32(v0, r.u32(v0) << 2);
            r.s32(v0, r.u32(v0) + r.u32(attacker));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + playerDistances));
            r.u64(at, r(v0) < r(at));
            if (!r(at)) goto noThreat;
            r.s32(v1, g.read<uint8_t>(r.u32(attacker) + actionClass));
            // Close player contact alone can still produce mask 5.
            switch (r.u32(v1))
            {
            case 30: case 31: case 32: case 33: case 34: case 41: case 42: case 66:
                goto closeContact;
            case 36: case 37: case 38: case 39:
                if (g.read<uint16_t>(r.u32(attacker) + subAction) < 3) goto noThreat;
                goto closeContact;
            default: goto noThreat;
            }

        closeContact:
            r.s32(v0, 5);
            goto finishThreat;

        noThreat:
            r.u64(v0, 0);

            goto finishThreat;

        testChance:
            // Allow a chance check only inside the time window and goal angle limit.
            PES6_CALL(ticks, 0x9C5624);
            r.s32(v0, r.u32(contactFrame) + r.u32(v0));
            r.u64(at, r.s(v0) < r.s(currentFrame));
            if (r(at))
            {
                PES6_BACK(0x9C5634, 0x9C52B0);
                goto outsideHeadingWindow;
            }
            r.u64(v0, r(goalAngle) & 0xffff);
            r.u64(at, r.s(v0) < 80);
            if (!r(at))
            {
                PES6_BACK(0x9C5644, 0x9C52B0);
                goto outsideHeadingWindow;
            }
            r.s32(v0, g.read<uint8_t>(r.u32(attacker) + 0x60));
            r.s32(v0, r.u32(v0) - 30);
            r.s32(a0, int16_t(r.u32(v0)));
            PES6_CALL(chance, 0x9C5658);
            r.u64(a0, 0);
            r.s32(v1, 7);
            if (!r(v0)) SET_GPR_VEC(c, a0, GPR_VEC(c, v1));
            r.u64(v0, r(a0));
            goto finishThreat;

        checkEndFrame:
            PES6_CALL(ticks, 0x9C5674);
            r.s32(v0, r.u32(contactFrame) + r.u32(v0));
            r.u64(at, r.s(v0) < r.s(currentFrame));
            if (r(at))
            {
                PES6_BACK(0x9C5684, 0x9C52F8);
                goto outsideLead;
            }
            r.s32(v0, 7);
            goto finishThreat;

        predictLong:
            // Test the predicted ball position sixteen frames ahead against the attacker.
            PES6_CALL(ticks, 0x9C5694);
            r.u64(v1, r.s(currentFrame) < r.s(windowStart));
            if (r(v1))
            {
                PES6_BACK(0x9C56A0, 0x9C5618);
                goto noThreat;
            }
            r.u64(v1, r(mask) | 0x7);
            r.u64(mask, r(v1) & 0xff);
            r.s32(v1, r.u32(v0) << 2);
            r.s32(v0, g.read<uint32_t>(r.u32(gp) - 0x7DFC));
            r.s32(v0, r.u32(v1) + r.u32(v0));
            c->f[1] = g.read<float>(r.u32(v0) + 0x47C);
            c->f[0] = g.read<float>(r.u32(v0) + 0xB7C);
            c->f[1] = std::bit_cast<float>(FPU_CVT_W_S(c->f[1]));
            c->f[0] = std::bit_cast<float>(FPU_CVT_W_S(c->f[0]));
            r.s32(a1, std::bit_cast<uint32_t>(c->f[1]));
            r.s32(a2, std::bit_cast<uint32_t>(c->f[0]));
            r.u64(a0, r(attacker));
            PES6_CALL(distanceSquaredTo, 0x9C56D4);
            r.s32(at, 0x60000);
            r.u64(at, r(at) | 0x4001);
            r.u64(at, r(v0) < r(at));
            if (r(at)) goto returnPrediction;
            r.u64(v0, r(mask) ^ 0x2);
            r.u64(mask, r(v0) & 0xff);

        returnPrediction:
            r.u64(v0, r(mask) & 0xff);
            goto finishThreat;

        checkDescriptorEnd:
            PES6_CALL(ticks, 0x9C5700);
            r.s32(v0, r.u32(contactFrame) + r.u32(v0));
            r.u64(at, r.s(v0) < r.s(currentFrame));
            if (r(at))
            {
                PES6_BACK(0x9C5710, 0x9C53C8);
                goto outsideDescriptorWindow;
            }
            r.s32(v0, 7);
            goto finishThreat;

        predictShort:
            // Use the shorter prediction horizon before falling back to player separation.
            r.s32(v0, 0x590000);
            r.s32(v1, g.read<uint32_t>(r.u32(gp) - 0x7DFC));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x26E4));
            r.s32(v0, r.u32(v0) << 2);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            c->f[1] = g.read<float>(r.u32(v0) + 0x47C);
            c->f[0] = g.read<float>(r.u32(v0) + 0xB7C);
            c->f[1] = std::bit_cast<float>(FPU_CVT_W_S(c->f[1]));
            c->f[0] = std::bit_cast<float>(FPU_CVT_W_S(c->f[0]));
            r.s32(a1, std::bit_cast<uint32_t>(c->f[1]));
            r.s32(a2, std::bit_cast<uint32_t>(c->f[0]));
            r.u64(a0, r(attacker));
            PES6_CALL(distanceSquaredTo, 0x9C574C);
            r.s32(at, 0x20000);
            r.u64(at, r(at) | 0x4001);
            r.u64(at, r(v0) < r(at));
            if (!r(at))
            {
                PES6_BACK(0x9C5760, 0x9C5524);
                goto checkSeparation;
            }
            r.s32(v1, g.read<uint8_t>(r.u32(attacker) + actionClass));
            PES6_BACK(0x9C5768, 0x9C53E8);
            goto nearBall;

        finishThreat:
            return frame.restoreAndReturn(0x9C5794);
        }

#undef PES6_CALL
#undef PES6_BACK
    }

    void addLogic4Rewrites()
    {
        auto logic = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "logic4", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            if (addr == 0x1551D0)
                r.stopAt = {0x111F70, 0x155680, 0x111EF8}; // avoid replaying pad I/O
            add(r);
        };
        logic("Pes6Pad_RemapButtons", 0x2B9280, remapButtons, 1u << v0);
        logic("Pes6Math_ComposeRotation", 0x12BFE0, composeRotation);
        logic("Pes6Pad_Read", 0x1551D0, readPad);
        logic("Pes6Player_UpdateFreeRun", 0x97CF20, updateFreeRun);
        logic("Pes6Player_UpdateFreeJog", 0x97D840, updateFreeJog);
        logic("Pes6Anim_UsesImmediateMotionSpeed", 0xA08020, usesImmediateMotionSpeed, 1u << v0);
        logic("Pes6Match_DetectFormationChange", 0xC168D0, detectFormationChange);
        logic("Pes6Ai_RankActivePlayersByBallDistance", 0x973CA0, rankActivePlayersByBallDistance);
        logic("Pes6Ai_ClassifyKeeperThreat", 0x9C4E20, classifyKeeperThreat, 1u << v0);
    }
}
