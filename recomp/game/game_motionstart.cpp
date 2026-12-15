// Group "mox": how a player's motion (animation clip) is requested, restarted and switched (main ELF). Written by hand
// from work/gen/main and work/dis/main.dis; the map of the whole family is docs/GAME_ANIM_MAP.md.
//
// An actor (the animation state in the player record, a0 of every function here) carries the live motion:
//   +0x04 the descriptor of the current clip (0x208310(id) = the word at bank + 0x178C + 4*id)
//   +0x28 the per-tick frame step (bank[0], the global time step)       +0x30 motion id (u16, 0 = none)
//   +0x34 integer frame (u16, 0 = start)                                 +0x38 float frame
//   +0x4C step counter  +0x4D/+0x4E "restart" flags  +0x4F  +0x50 "the id changed" flag  +0x51
//   +0x52/+0x54/+0x58/+0x5A the saved descriptor state that a start restores into +0x3C/+0x40/+0x44/+0x46
//   +0x5C "first start done" byte (the first start flips the animation buffer, controller->+0x10->+9 ^= 1)
//   +0x2D the mirror parity byte
// The motion bank root is the pointer at gp-0x7EA4; bank[0] is the float step, the descriptors sit at bank+0x178C,
// the clip length of a motion below 1434 (the "standard" ids) at bank+0x2FD8 + 4*id (a word; its low byte is the length
// in frames). A descriptor: +0 byte (bit 7 = mirrored clip), +1/+2 the first/last frame (halved), +4 u16 start offset
// (above 10000 it carries a multiple of 10000 and is taken modulo 10000), +6 u16 the follow-up motion.
//
//   0x209A00 Pes6Anim_RequestMotion          write id / frame into the actor and fetch the descriptor, no commit
//   0x2084C0 Pes6Anim_StartFollowUpCommit    start the descriptor's follow-up motion, then commit it (blend 4)
//   0x208610 Pes6Anim_StartFollowUp          the same without the commit
//   0x208750 Pes6Anim_SwitchMotionMirror     change the mirror parity of the current clip, shifting it half a cycle
//   0x209540 Pes6Anim_RequestMotionFromBase  request an id whose start frame comes from a 10000-based value
//   0x2075B0 Pes6Anim_StartMotionDirect      restore the saved state, start (id, frame, blend), flip the buffer once
//   0x207780 Pes6Anim_StartMotionDirectNoFlip the same without the first-start bookkeeping
//   0x208970 Pes6Anim_SwitchLocomotionMotion change to a motion of the same group keeping the phase of the clip
//
// Every function leaves the guest as the original does: registers (also the scratch ones, the 128-bit halves kept as
// they are, HI/LO, the FPU registers and FCR31), the frame bytes below sp, the cycles (8 per call, 32 per backward
// branch). Each call and each backward branch of the original is a checkpoint with its own site and resume label.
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
            at = 1, v0, v1, a0, a1, a2, a3, t0, s0 = 16, s1, s2, s3, s4, s5, s6, s7, gp = 28, spr, s8, ra = 31
        };

        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            void ze32(int r, uint32_t v) { SET_GPR_ZE32(c, r, v); }
            // c.lt.s / c.le.s: the FPU condition bit
            bool compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return condition;
            }
        };

        // The function's frame: ra at raOffset, s0.. just below it, f20.. at sp.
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

        float asFloat(uint32_t bits) { return std::bit_cast<float>(bits); }
        uint32_t asBits(float f) { return std::bit_cast<uint32_t>(f); }

        // FPU register moves as the game's code does them: mtc1 puts raw integer bits in a float register, cvt.s.w
        // converts them, mfc1 reads the bits back.
        void mtc1(R5900Context *c, int f, uint32_t bits) { c->f[f] = asFloat(bits); }
        uint32_t mfc1(const R5900Context *c, int f) { return asBits(c->f[f]); }
        void cvtSW(R5900Context *c, int dst, int src) { c->f[dst] = FPU_CVT_S_W(int32_t(asBits(c->f[src]))); }
        // trunc.w.s / cvt.w.s: float to integer bits in the same register
        void truncW(R5900Context *c, int dst, int src) { c->f[dst] = asFloat(uint32_t(FPU_CVT_W_S(c->f[src]))); }

        // Pointer to the motion bank root (gp-0x7EA4); bank[0] = the per-tick frame step (float).
        constexpr int32_t gpMotionBank = -0x7EA4;
        // Bank tables: descriptor pointer by id, clip length by id (ids below the standard range only).
        constexpr uint32_t kBankDescriptors = 0x178C;
        constexpr uint32_t kBankClipLength = 0x2FD8;
        // Motion ids from here on are "extended" (scene) motions: no clip length table, a descriptor is enough.
        constexpr int64_t kFirstExtendedMotion = 1434;
        // A descriptor's start offset above this carries a multiple of 10000 (a variant marker); it is taken modulo.
        constexpr int64_t kOffsetVariantLimit = 10001;
        constexpr int32_t kVariantModulus = 10000;
        // The blend length (in frames) of a commit after a follow-up start, and after a same-mirror switch of motion 199.
        constexpr uint32_t kFollowUpBlend = 4;
        constexpr uint32_t kSwitchBlend = 3;
        constexpr uint32_t kMirrorSwitchBlend = 6;
        constexpr uint32_t kLoopMotion199 = 199;

        // Actor fields.
        constexpr uint32_t kRecord = 0x04, kStep = 0x28, kMotionId = 0x30, kFrameInt = 0x34, kFrame = 0x38;
        constexpr uint32_t kIdChanged = 0x50, kMirror = 0x2D;

        // The shared front of a start: the "unsigned 32-bit value to float" of the game's compiler. A value with the
        // top bit set is halved (low bit kept), converted and doubled. shifted/low are the scratch registers it uses.
        void unsignedToFloat(Regs &r, int src, int shifted, int low, int fdst)
        {
            R5900Context *c = r.c;
            const uint32_t value = r.u32(src);
            const uint64_t lowBit = r(src) & 1;
            if (int32_t(value) >= 0)
            {
                mtc1(c, fdst, value);
                cvtSW(c, fdst, fdst);
            }
            else
            {
                r.s32(shifted, value >> 1);
                r.u64(low, lowBit);
                r.u64(shifted, r(shifted) | r(low));
                mtc1(c, fdst, r.u32(shifted));
                cvtSW(c, fdst, fdst);
                c->f[fdst] = FPU_ADD_S(c->f[fdst], c->f[fdst]);
            }
        }

        // Is the float frame inside the clip [0, length]? Fetches the clip length of motion `id` (a word, converted)
        // and compares frame (f1) against it (f0). Returns true when the frame is outside. Two flavours of register
        // use, as the callers do it (X: a0 = bank, v1 = table address; Y: v1 = bank, v0 = table address).
        bool frameOutsideClipX(Guest &g, Regs &r, uint32_t actor, uint32_t id)
        {
            R5900Context *c = r.c;
            r.s32(a0, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
            r.u64(v1, id & 0xFFFF);
            r.s32(v1, r.u32(v1) << 2);
            c->f[1] = g.read<float>(actor + kFrame);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            c->f[0] = FPU_CVT_S_W(int32_t(g.read<uint32_t>(r.u32(v1) + kBankClipLength)));
            if (!r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                return true; // frame beyond the clip length
            mtc1(c, 0, 0);
            return r.compare(FPU_C_OLT_S(c->f[1], c->f[0])); // negative frame
        }
        bool frameOutsideClipY(Guest &g, Regs &r, uint32_t actor, int idReg)
        {
            R5900Context *c = r.c;
            r.u64(v0, r(idReg) & 0xFFFF);
            r.s32(v0, r.u32(v0) << 2);
            c->f[1] = g.read<float>(actor + kFrame);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            c->f[0] = FPU_CVT_S_W(int32_t(g.read<uint32_t>(r.u32(v0) + kBankClipLength)));
            if (!r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                return true;
            mtc1(c, 0, 0);
            return r.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
        }

        // 209A00. Request a motion (a1 = id, a2 = start frame as an unsigned integer) without committing: the id and
        // frame go into the actor, the integer frame is reset, the descriptor is fetched (0x208310) and stored at
        // +4. When the id differs from the current one the "id changed" flag (+0x50) is raised. A frame outside the
        // clip (above its length, or negative) is reset to 0; for an extended motion (id >= 1434) there is no length
        // table, the descriptor must merely exist for the frame to be checked at all.
        Result requestMotion(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 32, 2, 0};
            if (!frame.enter()) return Result::Declined;

            const uint32_t actor = r.u32(a0);
            r.ze32(v1, g.read<uint16_t>(actor + kMotionId));
            r.u64(s0, r(a1));
            r.u64(v0, r(s0) & 0xFFFF);
            r.u64(s1, r(a0));
            if (r(v1) != r(v0))
            {
                // the motion changes: raise the flag, then rejoin the common path (a backward branch)
                r.s32(v0, 1);
                g.write<uint8_t>(actor + kIdChanged, uint8_t(r.u32(v0)));
                PES6_BACK(0x209ACC, 0x209A24);
            }

            // the live step, the id and the start frame (an unsigned integer, converted)
            r.s32(v0, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
            c->f[0] = g.read<float>(r.u32(v0));
            g.write<float>(actor + kStep, c->f[0]);
            g.write<uint16_t>(actor + kMotionId, uint16_t(r.u32(s0)));
            unsignedToFloat(r, a2, v1, v0, 0);
            g.write<float>(actor + kFrame, c->f[0]);
            r.u64(a0, r(s0) & 0xFFFF);
            g.write<uint16_t>(actor + kFrameInt, 0);
            PES6_CALL(0x208310, 0x209A68);

            g.write<uint32_t>(actor + kRecord, r.u32(v0)); // the descriptor
            r.ze32(a1, g.read<uint16_t>(actor + kMotionId));
            r.u64(at, r.s(a1) < kFirstExtendedMotion ? 1 : 0);
            bool checkFrame = true;
            if (!r(at))
            {
                // extended motion: a descriptor must exist, else nothing is checked
                r.s32(a0, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
                r.u64(v1, r(s0) & 0xFFFF);
                r.s32(v1, r.u32(v1) << 2);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v1, g.read<uint32_t>(r.u32(v1) + kBankDescriptors));
                if (!r(v1))
                    checkFrame = false;
                else
                    PES6_BACK(0x209AE4, 0x209A84);
            }
            if (checkFrame)
            {
                if (frameOutsideClipX(g, r, actor, r.u32(a1)))
                {
                    g.write<uint32_t>(actor + kFrame, 0); // out of the clip: restart at frame 0
                    PES6_BACK(0x209AF4, 0x209AC0);
                }
            }
            return frame.restoreAndReturn(0x209B08);
        }

        // 2084C0. Start the follow-up motion of the actor's current descriptor (id = +6, start offset = +4 taken
        // modulo 10000 when it carries a variant marker, mirror = bit 7 of byte +0), with the frame chosen by 0x207AC0,
        // and commit it with a blend of 4 frames (0x207390).
        Result startFollowUpCommit(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 80, 64, 4, 0};
            if (!frame.enter()) return Result::Declined;

            const uint32_t actor0 = r.u32(a0);
            r.s32(v1, g.read<uint32_t>(actor0 + kRecord));
            const uint32_t record = r.u32(v1);
            r.ze32(s2, g.read<uint16_t>(record + 4)); // start offset
            r.ze32(s0, g.read<uint16_t>(record + 6)); // the follow-up id
            r.u64(at, r.s(s2) < kOffsetVariantLimit ? 1 : 0);
            r.u64(s3, r(a0));
            const uint32_t actor = r.u32(s3);
            if (!r(at))
            {
                r.s32(v0, kVariantModulus);
                const int32_t dividend = int32_t(r.u32(s2));
                c->lo = uint64_t(int64_t(dividend / kVariantModulus));
                c->hi = uint64_t(int64_t(dividend % kVariantModulus));
                r.u64(s2, c->hi);
            }
            r.ze32(a0, g.read<uint8_t>(record));
            r.u64(v0, r(s0) & 0xFFFF);
            r.ze32(v1, g.read<uint16_t>(actor + kMotionId));
            r.u64(a0, r(a0) << 56);
            r.u64(s1, r(a0) >> 63); // mirrored clip
            if (r(v1) != r(v0))
            {
                r.s32(v0, 1);
                g.write<uint8_t>(actor + kIdChanged, uint8_t(r.u32(v0)));
                PES6_BACK(0x2085BC, 0x208514);
            }

            // start the follow-up: step, id, frame 0, descriptor
            r.s32(v0, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
            r.u64(a0, r(s0) & 0xFFFF);
            c->f[0] = g.read<float>(r.u32(v0));
            g.write<float>(actor + kStep, c->f[0]);
            g.write<uint16_t>(actor + kMotionId, uint16_t(r.u32(s0)));
            g.write<uint32_t>(actor + kFrame, 0);
            g.write<uint16_t>(actor + kFrameInt, 0);
            PES6_CALL(0x208310, 0x20852C);

            g.write<uint32_t>(actor + kRecord, r.u32(v0));
            r.ze32(a0, g.read<uint16_t>(actor + kMotionId));
            r.u64(at, r.s(a0) < kFirstExtendedMotion ? 1 : 0);
            bool checkFrame = true;
            if (!r(at))
            {
                r.s32(v1, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
                r.u64(v0, r(s0) & 0xFFFF);
                r.s32(v0, r.u32(v0) << 2);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.s32(v0, g.read<uint32_t>(r.u32(v0) + kBankDescriptors));
                if (!r(v0))
                {
                    checkFrame = false;
                    PES6_BACK(0x2085D4, 0x208584);
                }
                else
                {
                    r.s32(v1, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
                    PES6_BACK(0x2085DC, 0x20854C);
                }
            }
            else
                r.s32(v1, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
            if (checkFrame && frameOutsideClipY(g, r, actor, a0))
            {
                g.write<uint32_t>(actor + kFrame, 0);
                PES6_BACK(0x2085E4, 0x208584);
            }

            // the frame the follow-up starts at (0x207AC0: from the live step, the start offset and the mirror)
            c->f[12] = g.read<float>(actor + kStep);
            r.u64(a0, r(s0) & 0xFFFF);
            r.u64(a1, r(s2));
            r.u64(a2, r(s1));
            PES6_CALL(0x207AC0, 0x208590);
            mtc1(c, 0, r.u32(v0));
            r.u64(a0, r(s3));
            r.s32(a1, kFollowUpBlend);
            cvtSW(c, 0, 0);
            g.write<float>(actor + kFrame, c->f[0]);
            PES6_CALL(0x207390, 0x2085A8);
            return frame.restoreAndReturn(0x2085FC);
        }

        // 208610. The same follow-up start without the commit.
        Result startFollowUp(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 80, 64, 4, 0};
            if (!frame.enter()) return Result::Declined;

            const uint32_t actor0 = r.u32(a0);
            r.s32(v1, g.read<uint32_t>(actor0 + kRecord));
            const uint32_t record = r.u32(v1);
            r.ze32(s2, g.read<uint16_t>(record + 4));
            r.ze32(s0, g.read<uint16_t>(record + 6));
            r.u64(at, r.s(s2) < kOffsetVariantLimit ? 1 : 0);
            r.u64(s3, r(a0));
            const uint32_t actor = r.u32(s3);
            if (!r(at))
            {
                r.s32(v0, kVariantModulus);
                const int32_t dividend = int32_t(r.u32(s2));
                c->lo = uint64_t(int64_t(dividend / kVariantModulus));
                c->hi = uint64_t(int64_t(dividend % kVariantModulus));
                r.u64(s2, c->hi);
            }
            r.ze32(a0, g.read<uint8_t>(record));
            r.u64(v0, r(s0) & 0xFFFF);
            r.ze32(v1, g.read<uint16_t>(actor + kMotionId));
            r.u64(a0, r(a0) << 56);
            r.u64(s1, r(a0) >> 63);
            if (r(v1) != r(v0))
            {
                r.s32(v0, 1);
                g.write<uint8_t>(actor + kIdChanged, uint8_t(r.u32(v0)));
                PES6_BACK(0x208700, 0x208664);
            }

            r.s32(v0, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
            r.u64(a0, r(s0) & 0xFFFF);
            c->f[0] = g.read<float>(r.u32(v0));
            g.write<float>(actor + kStep, c->f[0]);
            g.write<uint16_t>(actor + kMotionId, uint16_t(r.u32(s0)));
            g.write<uint32_t>(actor + kFrame, 0);
            g.write<uint16_t>(actor + kFrameInt, 0);
            PES6_CALL(0x208310, 0x20867C);

            g.write<uint32_t>(actor + kRecord, r.u32(v0));
            r.ze32(a0, g.read<uint16_t>(actor + kMotionId));
            r.u64(at, r.s(a0) < kFirstExtendedMotion ? 1 : 0);
            bool checkFrame = true;
            if (!r(at))
            {
                r.s32(v1, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
                r.u64(v0, r(s0) & 0xFFFF);
                r.s32(v0, r.u32(v0) << 2);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.s32(v0, g.read<uint32_t>(r.u32(v0) + kBankDescriptors));
                if (!r(v0))
                {
                    checkFrame = false;
                    PES6_BACK(0x208718, 0x2086D4);
                }
                else
                {
                    r.s32(v1, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
                    PES6_BACK(0x208720, 0x20869C);
                }
            }
            else
                r.s32(v1, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
            if (checkFrame && frameOutsideClipY(g, r, actor, a0))
            {
                g.write<uint32_t>(actor + kFrame, 0);
                PES6_BACK(0x208728, 0x2086D4);
            }

            c->f[12] = g.read<float>(actor + kStep);
            r.u64(a0, r(s0) & 0xFFFF);
            r.u64(a1, r(s2));
            r.u64(a2, r(s1));
            PES6_CALL(0x207AC0, 0x2086E0);
            mtc1(c, 0, r.u32(v0));
            cvtSW(c, 0, 0);
            g.write<float>(actor + kFrame, c->f[0]);
            return frame.restoreAndReturn(0x208744);
        }

        // 209540. Request motion a1 whose start frame is derived from a2 (a 10000-based value, reduced modulo
        // 10000 when above 10000) by 0x207AC0 (mirror flag 0). Raises the "id changed" flag like 0x209A00, fetches
        // the descriptor, resets a frame outside the clip, then stores the frame from 0x207AC0.
        Result requestMotionFromBase(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 64, 48, 3, 0};
            if (!frame.enter()) return Result::Declined;

            r.u64(s2, r(a0));
            const uint32_t actor = r.u32(s2);
            r.u64(s0, r(a2));
            r.u64(at, r.s(s0) < kOffsetVariantLimit ? 1 : 0);
            r.u64(s1, r(a1));
            if (!r(at))
            {
                r.s32(v0, kVariantModulus);
                const int32_t dividend = int32_t(r.u32(s0));
                c->lo = uint64_t(int64_t(dividend / kVariantModulus));
                c->hi = uint64_t(int64_t(dividend % kVariantModulus));
                r.u64(s0, c->hi);
            }
            r.ze32(v1, g.read<uint16_t>(actor + kMotionId));
            r.u64(v0, r(s1) & 0xFFFF);
            if (r(v1) != r(v0))
            {
                // branch-likely: v0 = 1 only on this path
                r.s32(v0, 1);
                g.write<uint8_t>(actor + kIdChanged, uint8_t(r.u32(v0)));
                PES6_BACK(0x20961C, 0x209584);
            }

            r.s32(v0, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
            r.u64(a0, r(s1) & 0xFFFF);
            c->f[0] = g.read<float>(r.u32(v0));
            g.write<float>(actor + kStep, c->f[0]);
            g.write<uint16_t>(actor + kMotionId, uint16_t(r.u32(s1)));
            g.write<uint32_t>(actor + kFrame, 0);
            g.write<uint16_t>(actor + kFrameInt, 0);
            PES6_CALL(0x208310, 0x20959C);

            g.write<uint32_t>(actor + kRecord, r.u32(v0));
            r.ze32(a0, g.read<uint16_t>(actor + kMotionId));
            r.u64(at, r.s(a0) < kFirstExtendedMotion ? 1 : 0);
            bool checkFrame = true;
            if (!r(at))
            {
                r.s32(v1, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
                r.u64(v0, r(s1) & 0xFFFF);
                r.s32(v0, r.u32(v0) << 2);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.s32(v0, g.read<uint32_t>(r.u32(v0) + kBankDescriptors));
                if (!r(v0))
                {
                    checkFrame = false;
                    PES6_BACK(0x209634, 0x2095F4);
                }
                else
                {
                    r.s32(v1, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
                    PES6_BACK(0x20963C, 0x2095BC);
                }
            }
            else
                r.s32(v1, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
            if (checkFrame && frameOutsideClipY(g, r, actor, a0))
            {
                g.write<uint32_t>(actor + kFrame, 0);
                PES6_BACK(0x209644, 0x2095F4);
            }

            c->f[12] = g.read<float>(actor + kStep);
            r.u64(a0, r(s1) & 0xFFFF);
            r.u64(a1, r(s0));
            r.u64(a2, 0);
            PES6_CALL(0x207AC0, 0x209600);
            mtc1(c, 0, r.u32(v0));
            cvtSW(c, 0, 0);
            g.write<float>(actor + kFrame, c->f[0]);
            return frame.restoreAndReturn(0x20965C);
        }

        // The tail shared by the two direct starts: the integer frame is cleared, the step counter (+0x4C) keeps the
        // larger of itself and (a0 = blend frames) / (int)(frames per step), and the "1 / steps (+ 0.1 / steps)"
        // blend factor goes to +0x48; +0x51 is raised, +0x4F cleared. No calls, no branches taken but the divisions.
        void startBlendTail(Guest &g, Regs &r, uint32_t actor)
        {
            R5900Context *c = r.c;
            // steps per frame: a0 / (int)(*bank step), unsigned (divide by zero leaves LO = -1, HI = a0)
            r.s32(v1, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
            c->f[0] = g.read<float>(r.u32(v1));
            truncW(c, 0, 0);
            r.s32(v1, mfc1(c, 0));
            if (r.u32(v1) != 0)
            {
                c->lo = uint64_t(int64_t(int32_t(r.u32(a0) / r.u32(v1))));
                c->hi = uint64_t(int64_t(int32_t(r.u32(a0) % r.u32(v1))));
            }
            else
            {
                c->lo = ~uint64_t(0);
                c->hi = uint64_t(int64_t(int32_t(r.u32(a0))));
            }
            r.ze32(v1, g.read<uint8_t>(actor + 0x4C));
            r.u64(a0, c->lo);
            r.u64(a0, r(a0) & 0xFF);
            r.u64(v1, r.s(v1) < r.s(a0) ? 1 : 0);
            if (r(v1))
                g.write<uint8_t>(actor + 0x4C, uint8_t(r.u32(a0)));
            r.ze32(v1, g.read<uint8_t>(actor + 0x4C)); // (the byte is never negative: the branch-likely falls through)
            mtc1(c, 0, r.u32(v1));
            cvtSW(c, 1, 0);

            // +0x48 = 1 / steps
            r.s32(v1, 0x3F800000u);
            mtc1(c, 0, r.u32(v1));
            c->f[0] = g.fdiv(c->f[0], c->f[1]);
            g.write<float>(actor + 0x48, c->f[0]);

            // + (1 / steps) / 10
            r.ze32(v1, g.read<uint8_t>(actor + 0x4C));
            mtc1(c, 0, r.u32(v1));
            cvtSW(c, 2, 0);
            r.s32(v1, 0x3F800000u);
            r.s32(a0, 0x41200000u);
            mtc1(c, 1, r.u32(v1));
            mtc1(c, 0, r.u32(a0));
            c->f[1] = g.fdiv(c->f[1], c->f[2]);
            r.s32(v1, 1);
            c->f[1] = g.fdiv(c->f[1], c->f[0]);
            c->f[0] = g.read<float>(actor + 0x48);
            c->f[0] = FPU_ADD_S(c->f[0], c->f[1]);
            g.write<float>(actor + 0x48, c->f[0]);
            g.write<uint8_t>(actor + 0x51, uint8_t(r.u32(v1)));
        }

        // 2075B0. Start motion a1 at frame a2 (unsigned) with a3 blend frames, the way scene scripts do: mark the
        // actor "restart" (+0x4D/+0x4E), do the first-start bookkeeping once (+0x5C, flip the buffer byte of the
        // controller's owner), restore the saved descriptor state (+0x52/+0x54/+0x58/+0x5A into +0x3C/+0x40/
        // +0x44/+0x46), fetch the descriptor, store id and frame and set up the blend (startBlendTail).
        Result startMotionDirect(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 80, 64, 4, 0};
            if (!frame.enter()) return Result::Declined;

            const uint32_t actor = r.u32(a0);
            r.s32(v1, 1);
            r.u64(s3, r(a0));
            r.u64(s2, r(a1));
            r.s32(v0, g.read<uint32_t>(actor)); // the controller
            r.s32(a1, g.read<uint32_t>(r.u32(v0) + 0x10)); // its buffer owner
            g.write<uint8_t>(actor + 0x4D, uint8_t(r.u32(v1)));
            g.write<uint8_t>(actor + 0x4E, uint8_t(r.u32(v1)));
            r.ze32(v0, g.read<uint8_t>(actor + 0x5C));
            r.u64(s1, r(a2));
            if (!r(v0))
            {
                // the first start: mark it and flip the animation buffer byte, then go through the body
                g.write<uint8_t>(actor + 0x5C, uint8_t(r.u32(v1)));
                r.s32(v0, uint32_t(int32_t(int8_t(g.read<uint8_t>(r.u32(a1) + 9)))));
                r.u64(v0, r(v0) ^ 1);
                g.write<uint8_t>(r.u32(a1) + 9, uint8_t(r.u32(v0)));
                PES6_BACK(0x207758, 0x2075F0);
            }

            r.s32(v0, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
            r.u64(s0, r(a3) & 0xFF);
            r.u64(a0, r(s2) & 0xFFFF);
            c->f[0] = g.read<float>(r.u32(v0));
            g.write<float>(actor + kStep, c->f[0]);
            // the saved state back into the live fields
            r.ze32(v0, g.read<uint16_t>(actor + 0x52));
            g.write<uint16_t>(actor + 0x3C, uint16_t(r.u32(v0)));
            c->f[0] = g.read<float>(actor + 0x54);
            g.write<float>(actor + 0x40, c->f[0]);
            r.ze32(v0, g.read<uint16_t>(actor + 0x58));
            g.write<uint16_t>(actor + 0x44, uint16_t(r.u32(v0)));
            r.ze32(v0, g.read<uint8_t>(actor + 0x5A));
            g.write<uint8_t>(actor + 0x46, uint8_t(r.u32(v0)));
            PES6_CALL(0x208310, 0x207620);

            g.write<uint32_t>(actor + kRecord, r.u32(v0));
            g.write<uint16_t>(actor + kMotionId, uint16_t(r.u32(s2)));
            unsignedToFloat(r, s1, a0, v1, 0);
            g.write<float>(actor + kFrame, c->f[0]);
            r.u64(a0, r(s0) & 0xFF);
            g.write<uint16_t>(actor + kFrameInt, 0);
            startBlendTail(g, r, actor);
            g.write<uint8_t>(actor + 0x4F, 0);
            return frame.restoreAndReturn(0x207774);
        }

        // 207780. The same direct start without the restart flags and the first-start bookkeeping.
        Result startMotionDirectNoFlip(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 80, 64, 4, 0};
            if (!frame.enter()) return Result::Declined;

            const uint32_t actor = r.u32(a0);
            r.u64(s3, r(a0));
            r.u64(s2, r(a1));
            r.u64(s1, r(a2));
            r.s32(v0, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
            r.u64(s0, r(a3) & 0xFF);
            c->f[0] = g.read<float>(r.u32(v0));
            g.write<float>(actor + kStep, c->f[0]);
            r.ze32(v0, g.read<uint16_t>(actor + 0x52));
            g.write<uint16_t>(actor + 0x3C, uint16_t(r.u32(v0)));
            c->f[0] = g.read<float>(actor + 0x54);
            g.write<float>(actor + 0x40, c->f[0]);
            r.ze32(v0, g.read<uint16_t>(actor + 0x58));
            g.write<uint16_t>(actor + 0x44, uint16_t(r.u32(v0)));
            r.ze32(v0, g.read<uint8_t>(actor + 0x5A));
            g.write<uint8_t>(actor + 0x46, uint8_t(r.u32(v0)));
            r.u64(a0, r(s2) & 0xFFFF);
            PES6_CALL(0x208310, 0x2077D4);

            g.write<uint32_t>(actor + kRecord, r.u32(v0));
            g.write<uint16_t>(actor + kMotionId, uint16_t(r.u32(s2)));
            unsignedToFloat(r, s1, a0, v1, 0);
            g.write<float>(actor + kFrame, c->f[0]);
            r.u64(a0, r(s0) & 0xFF);
            g.write<uint16_t>(actor + kFrameInt, 0);
            startBlendTail(g, r, actor);
            return frame.restoreAndReturn(0x20790C);
        }

        // Motions that start in the middle of a related cycle: ids 908, 915, 696, 191, 182, 704 shift their frame by
        // half the clip window ([first, last] frame of the descriptor, both doubled) when the mirror parity flips.
        constexpr uint32_t kHalfCycleMotions[] = {908, 915, 696, 191, 182, 704};

        // 208750. Change the mirror parity (a2, low byte) of the actor's clip (+0x2D). With the same parity only
        // the motion switch of 0x208970 is run (a1 = id, f12 = the current frame); with another parity the byte is
        // stored, 0x208970 is run, and for the half-cycle motions above the frame is advanced by half the window
        // (wrapping past its end; a frame outside the window is left alone), for every other motion by half the
        // clip length, wrapping at the length. When the id differs and the motion is 199 it is committed (blend 6).
        Result switchMotionMirror(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 32, 2, 0};
            if (!frame.enter()) return Result::Declined;

            const uint32_t actor = r.u32(a0);
            r.u64(a3, r(a1) & 0xFFFF);
            r.u64(v0, r(a2) & 0xFF);
            r.u64(s1, r(a0));
            r.ze32(t0, g.read<uint16_t>(actor + kMotionId));
            r.ze32(v1, g.read<uint8_t>(actor + kMirror));
            r.u64(s0, r(t0) ^ r(a3));
            r.u64(s0, r(s0) != 0 ? 1 : 0); // the id differs

            if (r(v1) == r(v0))
            {
                // same parity
                c->f[12] = g.read<float>(actor + kFrame);
                PES6_CALL(0x208970, 0x208780);
            }
            else
            {
                g.write<uint8_t>(actor + kMirror, uint8_t(r.u32(a2)));
                c->f[12] = g.read<float>(actor + kFrame);
                r.s32(s0, 1);
                PES6_CALL(0x208970, 0x2087C4);

                r.ze32(a2, g.read<uint16_t>(actor + kMotionId));
                r.s32(v1, 908);
                r.s32(a1, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
                r.s32(a0, r.u32(a2) << 2);
                r.s32(a0, r.u32(a0) + r.u32(a1));
                r.ze32(a1, g.read<uint8_t>(r.u32(a0) + kBankClipLength)); // the clip length byte
                bool halfCycle = false;
                for (uint32_t id : kHalfCycleMotions)
                {
                    r.s32(v1, id);
                    if (r(a2) == r(v1))
                    {
                        halfCycle = true;
                        break;
                    }
                }
                if (halfCycle)
                {
                    // the window [first*2, last*2] of the descriptor
                    r.s32(v1, g.read<uint32_t>(actor + kRecord));
                    c->f[1] = g.read<float>(actor + kFrame);
                    r.ze32(a0, g.read<uint8_t>(r.u32(v1) + 1));
                    r.s32(a0, r.u32(a0) << 1);
                    r.ze32(v1, g.read<uint8_t>(r.u32(v1) + 2));
                    mtc1(c, 0, r.u32(a0));
                    cvtSW(c, 0, 0);
                    const bool beforeWindow = r.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                    r.s32(a1, r.u32(v1) << 1);
                    if (beforeWindow)
                        return frame.restoreAndReturn(0x20896C);
                    mtc1(c, 0, r.u32(a1));
                    cvtSW(c, 0, 0);
                    if (!r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                        return frame.restoreAndReturn(0x20896C); // beyond the window
                    r.s32(a0, r.u32(a1) - r.u32(a0)); // window length
                    r.s32(v1, uint32_t(int32_t(r.u32(a0)) >> 1));
                    if (int32_t(r.u32(a0)) < 0)
                    {
                        r.s32(v1, r.u32(a0) + 1);
                        r.s32(v1, uint32_t(int32_t(r.u32(v1)) >> 1));
                    }
                    mtc1(c, 1, r.u32(v1));
                    mtc1(c, 0, r.u32(a1));
                    cvtSW(c, 2, 1);
                    c->f[1] = g.read<float>(actor + kFrame);
                    cvtSW(c, 0, 0);
                    c->f[1] = FPU_ADD_S(c->f[1], c->f[2]); // frame + half the window
                    const bool inside = r.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                    g.write<float>(actor + kFrame, c->f[1]);
                    if (inside)
                        PES6_BACK(0x2088A4, 0x208788);
                    else
                    {
                        mtc1(c, 0, r.u32(a0));
                        cvtSW(c, 0, 0);
                        c->f[0] = FPU_SUB_S(c->f[1], c->f[0]); // wrap by the window length
                        g.write<float>(actor + kFrame, c->f[0]);
                        PES6_BACK(0x2088BC, 0x208788);
                    }
                }
                else
                {
                    // advance by half the clip length, wrap at the length
                    r.u64(v1, r(a1) & 0xFF);
                    r.s32(v1, r.u32(v1) >> 1);
                    mtc1(c, 1, r.u32(v1));
                    c->f[0] = g.read<float>(actor + kFrame);
                    cvtSW(c, 1, 1);
                    c->f[1] = FPU_ADD_S(c->f[0], c->f[1]);
                    g.write<float>(actor + kFrame, c->f[1]);
                    // (a1 is a byte: never negative)
                    mtc1(c, 0, r.u32(a1));
                    cvtSW(c, 0, 0);
                    if (r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                        return frame.restoreAndReturn(0x20896C);
                    c->f[1] = g.read<float>(actor + kFrame);
                    mtc1(c, 0, r.u32(a1));
                    cvtSW(c, 0, 0);
                    c->f[0] = FPU_SUB_S(c->f[1], c->f[0]);
                    g.write<float>(actor + kFrame, c->f[0]);
                    PES6_BACK(0x208954, 0x208918);
                    return frame.restoreAndReturn(0x20896C);
                }
            }

            // [208788] after 0x208970 (or the half-cycle shift)
            if (!r(s0))
                return frame.restoreAndReturn(0x20896C);
            r.ze32(a0, g.read<uint16_t>(actor + kMotionId));
            r.s32(v1, kLoopMotion199);
            if (r(a0) == r(v1))
            {
                r.u64(a0, r(s1));
                r.s32(a1, kMirrorSwitchBlend);
                PES6_CALL(0x207390, 0x2087AC);
            }
            return frame.restoreAndReturn(0x20896C);
        }

        // The motions of the frame-remapping group of 0x208970: clips whose phase carries over from one to the other
        // (walk / run / turn / step / ball-control families). A motion in the group switches keeping the phase.
        constexpr uint32_t kRemapGroup[] = {1036, 1035, 1034, 1033, 1158, 1159, 1032, 908, 915, 191, 696, 703, 702, 701,
                                            704,  34,   35,   33,   22,   23,   21,   190, 20,  39,  42,  562, 555, 554,
                                            650,  17,   197,  196,  195,  194,  198,  199, 182, 45,  43,  692, 38,  52, 51};

        // Walks the group list as the original does, one compare per entry through `reg`; the register is left with the
        // matching entry, or with the last one (51) when nothing matches.
        bool inRemapGroup(Regs &r, int reg, uint64_t id)
        {
            for (uint32_t k : kRemapGroup)
            {
                r.s32(reg, k);
                if (id == r(reg))
                    return true;
            }
            return false;
        }

        // 208970. Switch the actor to motion a1 while keeping where the clip is (f12 = the current frame). The
        // clips of the remap group (kRemapGroup) have comparable phases: the first and last frame of the current
        // clip (0x2082F0 / 0x2082C0 of the live id) and of the new one are fetched, and
        //   - the new motion outside the group, or the current one outside it: restart at the new clip's first frame;
        //   - both in the group and the frame before the current clip: restart at the new first frame;
        //   - after the current clip's last frame: restart at the new clip's last frame;
        //   - inside: new frame = newFirst + 0.5 + (frame - curFirst) * 100 / curLen * newLen / 100, wrapped by the
        //     new clip length (+0x2FD8 byte) when it reaches it.
        // The current motion is committed first (0x207390, blend 3). Same id: nothing happens. Each start raises the
        // "id changed" flag (+0x50), stores step / id / frame, fetches the descriptor and resets a frame outside the
        // clip like 0x209A00.
        Result switchLocomotionMotion(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 176, 160, 9, 1};
            if (!frame.enter()) return Result::Declined;

            const uint32_t actor = r.u32(a0);
            r.u64(s4, r(a0));
            r.u64(s3, r(a1));
            r.u64(s2, r(s3) & 0xFFFF);
            r.ze32(v1, g.read<uint16_t>(actor + kMotionId));
            c->f[20] = c->f[12]; // the frame to carry over
            if (r(v1) == r(s2))
                return frame.restoreAndReturn(0x20940C); // already this motion

            r.s32(a1, kSwitchBlend);
            PES6_CALL(0x207390, 0x2089B8);

            // clip bounds: length byte of the new id (s0), first / last frame of the current clip (s6, s7) and of
            // the new one (s5 = first, v0 = last)
            r.s32(v0, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
            r.u64(v1, r(s2));
            r.s32(s1, r.u32(v1) << 2);
            r.s32(v0, r.u32(s1) + r.u32(v0));
            r.ze32(s0, g.read<uint8_t>(r.u32(v0) + kBankClipLength));
            r.ze32(a0, g.read<uint16_t>(actor + kMotionId));
            PES6_CALL(0x2082F0, 0x2089D4);
            r.ze32(a0, g.read<uint16_t>(actor + kMotionId));
            r.u64(s6, r(v0));
            PES6_CALL(0x2082C0, 0x2089E0);
            r.u64(s5, r(s2));
            r.u64(s7, r(v0));
            r.u64(a0, r(s5));
            r.s32(s8, r.u32(s7) - r.u32(s6)); // current clip length
            PES6_CALL(0x2082F0, 0x2089F4);
            r.u64(a0, r(s5));
            r.u64(s5, r(v0));
            PES6_CALL(0x2082C0, 0x208A00);

            // is the new motion in the group?
            r.s32(a0, r.u32(v0) - r.u32(s5)); // new clip length
            const bool newInGroup = inRemapGroup(r, v1, r(s2));
            if (!newInGroup)
                goto newNotInGroup;
            r.ze32(v1, g.read<uint16_t>(actor + kMotionId));
            {
                const bool curInGroup = inRemapGroup(r, a1, r(v1));
                if (!curInGroup)
                    goto curNotInGroup;
            }

            // both in the group: where is the frame relative to the current clip?
            mtc1(c, 0, r.u32(s6));
            cvtSW(c, 6, 0);
            if (r.compare(FPU_C_OLT_S(c->f[20], c->f[6])))
            {
                // before the current clip: restart at the new clip's first frame [209240]
                if (r(v1) != r(s2))
                {
                    r.s32(v0, 1);
                    g.write<uint8_t>(actor + kIdChanged, uint8_t(r.u32(v0)));
                    PES6_BACK(0x2092F4, 0x209248);
                }
                r.s32(v1, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
                r.u64(v0, r(s5) & 0xFFFF);
                c->f[0] = g.read<float>(r.u32(v1));
                g.write<float>(actor + kStep, c->f[0]);
                g.write<uint16_t>(actor + kMotionId, uint16_t(r.u32(s3)));
                mtc1(c, 0, r.u32(v0)); // (a 16-bit value: never negative)
                cvtSW(c, 0, 0);
                g.write<float>(actor + kFrame, c->f[0]);
                r.u64(a0, r(s3) & 0xFFFF);
                g.write<uint16_t>(actor + kFrameInt, 0);
                PES6_CALL(0x208310, 0x209290);
                g.write<uint32_t>(actor + kRecord, r.u32(v0));
                r.ze32(a0, g.read<uint16_t>(actor + kMotionId));
                r.u64(at, r.s(a0) < kFirstExtendedMotion ? 1 : 0);
                if (!r(at))
                {
                    r.s32(v1, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
                    r.s32(v1, r.u32(s1) + r.u32(v1));
                    r.s32(v1, g.read<uint32_t>(r.u32(v1) + kBankDescriptors));
                    if (!r(v1))
                        return frame.restoreAndReturn(0x20940C);
                    r.u64(v1, r(a0) & 0xFFFF);
                    PES6_BACK(0x209310, 0x2092B0);
                }
                else
                    r.u64(v1, r(a0) & 0xFFFF);
                r.s32(a0, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
                r.s32(v1, r.u32(v1) << 2);
                c->f[1] = g.read<float>(actor + kFrame);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                c->f[0] = FPU_CVT_S_W(int32_t(g.read<uint32_t>(r.u32(v1) + kBankClipLength)));
                bool outside = !r.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if (!outside)
                {
                    mtc1(c, 0, 0);
                    outside = r.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                }
                if (outside)
                {
                    g.write<uint32_t>(actor + kFrame, 0);
                    PES6_BACK(0x209318, 0x2092E8);
                }
                return frame.restoreAndReturn(0x20940C);
            }
            mtc1(c, 0, r.u32(s7));
            cvtSW(c, 0, 0);
            if (!r.compare(FPU_C_OLE_S(c->f[20], c->f[0])))
            {
                // after the current clip: restart at the new clip's last frame [208E54]
                if (r(v1) != r(s2))
                {
                    r.s32(v1, 1);
                    g.write<uint8_t>(actor + kIdChanged, uint8_t(r.u32(v1)));
                    PES6_BACK(0x209324, 0x208E5C);
                }
                r.s32(v1, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
                r.u64(v0, r(v0) & 0xFFFF);
                c->f[0] = g.read<float>(r.u32(v1));
                g.write<float>(actor + kStep, c->f[0]);
                g.write<uint16_t>(actor + kMotionId, uint16_t(r.u32(s3)));
                mtc1(c, 0, r.u32(v0));
                cvtSW(c, 0, 0);
                g.write<float>(actor + kFrame, c->f[0]);
                r.u64(a0, r(s3) & 0xFFFF);
                g.write<uint16_t>(actor + kFrameInt, 0);
                PES6_CALL(0x208310, 0x208EA4);
                g.write<uint32_t>(actor + kRecord, r.u32(v0));
                r.ze32(a0, g.read<uint16_t>(actor + kMotionId));
                r.u64(at, r.s(a0) < kFirstExtendedMotion ? 1 : 0);
                if (!r(at))
                {
                    r.s32(v1, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
                    r.s32(v1, r.u32(s1) + r.u32(v1));
                    r.s32(v1, g.read<uint32_t>(r.u32(v1) + kBankDescriptors));
                    if (!r(v1))
                        return frame.restoreAndReturn(0x20940C);
                    r.u64(v1, r(a0) & 0xFFFF);
                    PES6_BACK(0x209340, 0x208EC4);
                }
                else
                    r.u64(v1, r(a0) & 0xFFFF);
                r.s32(a0, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
                r.s32(v1, r.u32(v1) << 2);
                c->f[1] = g.read<float>(actor + kFrame);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                c->f[0] = FPU_CVT_S_W(int32_t(g.read<uint32_t>(r.u32(v1) + kBankClipLength)));
                bool outside = !r.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if (!outside)
                {
                    mtc1(c, 0, 0);
                    outside = r.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                }
                if (outside)
                {
                    g.write<uint32_t>(actor + kFrame, 0);
                    PES6_BACK(0x209348, 0x208EFC);
                }
                return frame.restoreAndReturn(0x20940C);
            }

            {
                // inside the current clip: carry the phase over [208F04]
                mtc1(c, 0, r.u32(s8));
                r.s32(v0, 0x42C80000u); // 100.0
                c->f[5] = g.read<float>(actor + kFrame);
                cvtSW(c, 3, 0);
                mtc1(c, 0, r.u32(a0));
                mtc1(c, 4, r.u32(v0));
                cvtSW(c, 2, 0);
                r.s32(v0, 0x3F000000u); // 0.5
                mtc1(c, 0, r.u32(s5));
                mtc1(c, 1, r.u32(v0));
                cvtSW(c, 0, 0);
                c->f[5] = FPU_SUB_S(c->f[5], c->f[6]);
                c->f[0] = FPU_ADD_S(c->f[1], c->f[0]);
                c->f[1] = FPU_MUL_S(c->f[4], c->f[5]);
                c->f[1] = g.fdiv(c->f[1], c->f[3]);
                c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
                c->f[1] = g.fdiv(c->f[1], c->f[4]);
                c->f[20] = FPU_ADD_S(c->f[1], c->f[0]);
                // (s0, the length byte, is never negative)
                mtc1(c, 0, r.u32(s0));
                cvtSW(c, 0, 0);
                if (!r.compare(FPU_C_OLT_S(c->f[20], c->f[0])))
                {
                    // reached the new clip length: wrap
                    mtc1(c, 0, r.u32(s0));
                    cvtSW(c, 0, 0);
                    c->f[1] = FPU_SUB_S(c->f[20], c->f[0]);
                    mtc1(c, 0, r.u32(s5));
                    cvtSW(c, 0, 0);
                    c->f[20] = FPU_ADD_S(c->f[1], c->f[0]);
                }
                if (r(v1) != r(s2))
                {
                    r.s32(v0, 1);
                    g.write<uint8_t>(actor + kIdChanged, uint8_t(r.u32(v0)));
                    PES6_BACK(0x209354, 0x208FDC);
                }
                r.s32(v0, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
                r.u64(a0, r(s3) & 0xFFFF);
                c->f[0] = g.read<float>(r.u32(v0));
                g.write<float>(actor + kStep, c->f[0]);
                g.write<uint16_t>(actor + kMotionId, uint16_t(r.u32(s3)));
                g.write<uint32_t>(actor + kFrame, 0);
                g.write<uint16_t>(actor + kFrameInt, 0);
                PES6_CALL(0x208310, 0x208FF4);
                g.write<uint32_t>(actor + kRecord, r.u32(v0));
                r.ze32(a0, g.read<uint16_t>(actor + kMotionId));
                r.u64(at, r.s(a0) < kFirstExtendedMotion ? 1 : 0);
                bool checkFrame = true;
                if (!r(at))
                {
                    r.s32(v1, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
                    r.s32(v1, r.u32(s1) + r.u32(v1));
                    r.s32(v1, g.read<uint32_t>(r.u32(v1) + kBankDescriptors));
                    if (!r(v1))
                    {
                        // no descriptor: jump back to the final store (a backward branch here)
                        checkFrame = false;
                        PES6_BACK(0x209368, 0x20904C);
                    }
                    else
                    {
                        r.u64(v1, r(a0) & 0xFFFF);
                        PES6_BACK(0x209370, 0x209014);
                    }
                }
                else
                    r.u64(v1, r(a0) & 0xFFFF);
                if (checkFrame)
                {
                    r.s32(a0, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
                    r.s32(v1, r.u32(v1) << 2);
                    c->f[1] = g.read<float>(actor + kFrame);
                    r.s32(v1, r.u32(v1) + r.u32(a0));
                    c->f[0] = FPU_CVT_S_W(int32_t(g.read<uint32_t>(r.u32(v1) + kBankClipLength)));
                    bool outside = !r.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                    if (!outside)
                    {
                        mtc1(c, 0, 0);
                        outside = r.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                    }
                    if (outside)
                    {
                        g.write<uint32_t>(actor + kFrame, 0);
                        PES6_BACK(0x209378, 0x20904C);
                    }
                }
                // [20904C] the carried-over frame replaces whatever the checks left
                g.write<float>(actor + kFrame, c->f[20]);
                return frame.restoreAndReturn(0x20940C);
            }

        curNotInGroup:
            // the new motion is in the group, the current one is not: start at the new clip's first frame [209054]
            mtc1(c, 0, r.u32(s5));
            cvtSW(c, 20, 0);
            if (r(v1) != r(s2))
            {
                r.s32(v0, 1);
                g.write<uint8_t>(actor + kIdChanged, uint8_t(r.u32(v0)));
                PES6_BACK(0x209384, 0x209060);
            }
            {
                r.s32(v1, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
                r.s32(v0, 0x4F000000u); // 2^31
                mtc1(c, 0, r.u32(v0));
                const bool big = r.compare(FPU_C_OLE_S(c->f[0], c->f[20]));
                c->f[1] = g.read<float>(r.u32(v1));
                g.write<float>(actor + kStep, c->f[1]);
                g.write<uint16_t>(actor + kMotionId, uint16_t(r.u32(s3)));
                // the first frame as a 16-bit integer (values from 2^31 up are biased by -2^31, then or-ed back)
                if (!big)
                {
                    truncW(c, 0, 20);
                    r.s32(a0, mfc1(c, 0));
                    r.u64(a0, r(a0) & 0xFFFF);
                }
                else
                {
                    c->f[0] = FPU_SUB_S(c->f[20], c->f[0]);
                    r.s32(v0, 0x80000000u);
                    truncW(c, 0, 0);
                    r.s32(a0, mfc1(c, 0));
                    r.u64(a0, r(a0) | r(v0));
                    r.u64(a0, r(a0) & 0xFFFF);
                }
                mtc1(c, 0, r.u32(a0)); // (a 16-bit value: never negative)
                cvtSW(c, 0, 0);
                g.write<float>(actor + kFrame, c->f[0]);
                r.u64(a0, r(s3) & 0xFFFF);
                g.write<uint16_t>(actor + kFrameInt, 0);
                PES6_CALL(0x208310, 0x2090E8);
                g.write<uint32_t>(actor + kRecord, r.u32(v0));
                r.ze32(a0, g.read<uint16_t>(actor + kMotionId));
                r.u64(at, r.s(a0) < kFirstExtendedMotion ? 1 : 0);
                bool checkFrame = true;
                if (!r(at))
                {
                    r.s32(v1, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
                    r.s32(v1, r.u32(s1) + r.u32(v1));
                    r.s32(v1, g.read<uint32_t>(r.u32(v1) + kBankDescriptors));
                    if (!r(v1))
                        checkFrame = false;
                    else
                    {
                        r.u64(v1, r(a0) & 0xFFFF);
                        PES6_BACK(0x2093A0, 0x209108);
                    }
                }
                else
                    r.u64(v1, r(a0) & 0xFFFF);
                if (checkFrame)
                {
                    r.s32(a0, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
                    r.s32(v1, r.u32(v1) << 2);
                    c->f[1] = g.read<float>(actor + kFrame);
                    r.s32(v1, r.u32(v1) + r.u32(a0));
                    c->f[0] = FPU_CVT_S_W(int32_t(g.read<uint32_t>(r.u32(v1) + kBankClipLength)));
                    bool outside = !r.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                    if (!outside)
                    {
                        mtc1(c, 0, 0);
                        outside = r.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                    }
                    if (outside)
                    {
                        g.write<uint32_t>(actor + kFrame, 0);
                        PES6_BACK(0x2093A8, 0x209140);
                    }
                }
                return frame.restoreAndReturn(0x20940C);
            }

        newNotInGroup:
            // the new motion is outside the group: start at its first frame [209148]
            mtc1(c, 0, r.u32(s5));
            r.ze32(v0, g.read<uint16_t>(actor + kMotionId));
            cvtSW(c, 2, 0);
            if (r(v0) != r(s2))
            {
                r.s32(v0, 1);
                g.write<uint8_t>(actor + kIdChanged, uint8_t(r.u32(v0)));
                PES6_BACK(0x2093B4, 0x209158);
            }
            {
                r.s32(v1, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
                r.s32(v0, 0x4F000000u);
                mtc1(c, 0, r.u32(v0));
                const bool big = r.compare(FPU_C_OLE_S(c->f[0], c->f[2]));
                c->f[1] = g.read<float>(r.u32(v1));
                g.write<float>(actor + kStep, c->f[1]);
                g.write<uint16_t>(actor + kMotionId, uint16_t(r.u32(s3)));
                if (!big)
                {
                    truncW(c, 0, 2);
                    r.s32(a0, mfc1(c, 0));
                    r.u64(a0, r(a0) & 0xFFFF);
                }
                else
                {
                    c->f[0] = FPU_SUB_S(c->f[2], c->f[0]);
                    r.s32(v0, 0x80000000u);
                    truncW(c, 0, 0);
                    r.s32(a0, mfc1(c, 0));
                    r.u64(a0, r(a0) | r(v0));
                    r.u64(a0, r(a0) & 0xFFFF);
                }
                mtc1(c, 0, r.u32(a0));
                cvtSW(c, 0, 0);
                g.write<float>(actor + kFrame, c->f[0]);
                r.u64(a0, r(s3) & 0xFFFF);
                g.write<uint16_t>(actor + kFrameInt, 0);
                PES6_CALL(0x208310, 0x2091E0);
                g.write<uint32_t>(actor + kRecord, r.u32(v0));
                r.ze32(a0, g.read<uint16_t>(actor + kMotionId));
                r.u64(at, r.s(a0) < kFirstExtendedMotion ? 1 : 0);
                bool checkFrame = true;
                if (!r(at))
                {
                    r.s32(v1, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
                    r.s32(v1, r.u32(s1) + r.u32(v1));
                    r.s32(v1, g.read<uint32_t>(r.u32(v1) + kBankDescriptors));
                    if (!r(v1))
                        checkFrame = false;
                    else
                    {
                        r.u64(v1, r(a0) & 0xFFFF);
                        PES6_BACK(0x2093D0, 0x209200);
                    }
                }
                else
                    r.u64(v1, r(a0) & 0xFFFF);
                if (checkFrame)
                {
                    r.s32(a0, g.read<uint32_t>(r.u32(gp) + gpMotionBank));
                    r.s32(v1, r.u32(v1) << 2);
                    c->f[1] = g.read<float>(actor + kFrame);
                    r.s32(v1, r.u32(v1) + r.u32(a0));
                    c->f[0] = FPU_CVT_S_W(int32_t(g.read<uint32_t>(r.u32(v1) + kBankClipLength)));
                    bool outside = !r.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                    if (!outside)
                    {
                        mtc1(c, 0, 0);
                        outside = r.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                    }
                    if (outside)
                    {
                        g.write<uint32_t>(actor + kFrame, 0);
                        PES6_BACK(0x2093D8, 0x209238);
                    }
                }
                return frame.restoreAndReturn(0x20940C);
            }
        }

#undef PES6_CALL
#undef PES6_BACK
    }

    void addMotionStartRewrites()
    {
        auto mox = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "mox", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = nullptr; // the resident ELF
            r.wholeRam = true;
            add(r);
        };
        mox("Pes6Anim_RequestMotion", 0x209A00, requestMotion);
        mox("Pes6Anim_StartFollowUpCommit", 0x2084C0, startFollowUpCommit);
        mox("Pes6Anim_StartFollowUp", 0x208610, startFollowUp);
        mox("Pes6Anim_SwitchMotionMirror", 0x208750, switchMotionMirror);
        mox("Pes6Anim_RequestMotionFromBase", 0x209540, requestMotionFromBase);
        mox("Pes6Anim_StartMotionDirect", 0x2075B0, startMotionDirect);
        mox("Pes6Anim_StartMotionDirectNoFlip", 0x207780, startMotionDirectNoFlip);
        mox("Pes6Anim_SwitchLocomotionMotion", 0x208970, switchLocomotionMotion);
    }
}
