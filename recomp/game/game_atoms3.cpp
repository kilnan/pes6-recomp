// The ball carrier's pass-to-a-mate decisions (match overlay, game.ovl).
//
//   0x95C5E0 Pes6Ai_CarrierTryPassToMate(p, halved)   the per-tick pass dice of the plans: "does the carrier play a
//                                                      pass now, and to whom"; five lane testers
//   0x9458A0 Pes6Ai_CarrierShouldPassToMate(p, q, d2) the 1-in-N pass to the mate q (d2 = squared distance), posting a
//                                                      kind-9 request
//
// Conventions: headings are u16 with 0x10000 = a full turn (value * 360 / 65536 degrees), distances are in 1/256 of a
// metre (value / 256 m; squared distances in the same unit squared), hex offsets. Both functions are resumable: every
// call goes through the table with its own original call site (PES6_CALL) and every backward branch of the original,
// taken, is a PES6_BACK (32 cycles and a possible stop) with the original resume label. The jump table of 0x95C5E0
// (the team phase adjusts the odds) is read from guest RAM as the original does; a table with an entry that is not one
// of the five known labels is declined before anything is touched. All registers (including the 128-bit halves, kept
// by the 64-bit setters), HI/LO, the FPU registers and FCR31 are left as the original leaves them, because the callees
// read the arguments and the game's later code can see the scratch registers.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <bit>
#include <cstring>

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
            // c.lt.s and friends: the FPU condition bit of FCR31
            bool compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return condition;
            }
        };

        // sd ra / sq s0..s6 below sp, restored (with sp) on the way out.
        struct Frame
        {
            Guest &g;
            uint32_t size, raOffset;
            int saved;

            bool enter() const
            {
                const uint32_t sp = g.sp() - size;
                if ((sp & 15) || !Guest::isPlainRam(sp, size))
                    return false;
                SET_GPR_S32(g.ctx(), spr, int32_t(sp));
                g.write64(sp + raOffset, g.reg64(ra));
                for (int i = saved - 1; i >= 0; --i)
                    g.write128(sp + raOffset - 16 * (saved - i), g.reg128(s0 + i));
                return true;
            }

            Result restoreAndReturn(uint32_t jrPc) const
            {
                auto *c = g.ctx();
                const uint32_t sp = g.sp();
                SET_GPR_U64(c, ra, g.read<uint64_t>(sp + raOffset));
                for (int i = saved - 1; i >= 0; --i)
                    SET_GPR_VEC(c, s0 + i, g.read<__m128i>(sp + raOffset - 16 * (saved - i)));
                SET_GPR_S32(c, spr, int32_t(sp + size));
                c->branch_pc = jrPc;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }
        };

        // What a step of the decision tells the tick to do next.
        enum class Flow
        {
            Next,    // nothing decided here: go on with the next step
            Leave,   // the decision is made (v0 holds the answer): return to the caller
            Stopped, // the scheduler stopped us at a call or a backward branch: the original resumes from there
            Found,   // (mate scans) a mate passed the tester
        };

        // The caller has already executed the delay slot.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Flow::Stopped; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Flow::Stopped; } while (0)

        // ---- the carrier's player record (MatchPlayer, docs/GAME_PLAYERS.md) -------------------------------------
        constexpr uint32_t kId = 0x00;             // u8 the player's match id
        constexpr uint32_t kSlot = 0x11;           // u8 squad slot
        constexpr uint32_t kTeam = 0x12;           // u8 0 home / 1 away: row of the squad table
        constexpr uint32_t kSide = 0x13;           // u8 side index of the per-side tables
        constexpr uint32_t kGoalDirection = 0x14;  // s16 +1 / -1, the way he attacks along x
        constexpr uint32_t kActionClass = 0x16;    // u8 what the player is doing (0 = nothing special, 2, 5, 14 ...)
        constexpr uint32_t kActionTimer = 0x18;    // u16 how long the action has run
        constexpr uint32_t kSpeed = 0x1C;          // s32 his speed
        constexpr uint32_t kOnBallFlag = 0x24;     // u8 (target record) set when he is already being played to
        constexpr uint32_t kBodyHeading = 0x26;    // u16 where the body faces
        constexpr uint32_t kAimHeading = 0x2A;     // u16 the aim of the ball (the pad's direction)
        constexpr uint32_t kHeldTicks = 0x5C;      // u8 how long the ball has been at his feet
        constexpr uint32_t kPosX = 0xE0;           // float, along the pitch
        constexpr uint32_t kPosZ = 0xE8;           // float, across the pitch
        constexpr uint32_t kBearingByPlayer = 0x128;   // u16[id]: bearing from this player to player id
        constexpr uint32_t kReceiverId = 0x1E8;    // u32 the id of the mate the pass is meant for (255 = none)
        constexpr uint32_t kPressureBonus = 0x1CA; // u8 added to his pass skill for the lane test
        constexpr uint32_t kZoneByte = 0x202;      // u8 (mate) zone / availability

        // ---- squad record offsets (0x592980 + 26880 * team + 840 * slot) --------------------------------------------
        constexpr uint32_t kSquadPassSkill = 0x74;   // u8 (& 0x7F) the passing rating
        constexpr uint32_t kSquadRating76 = 0x76;    // u8 (& 0x7F)
        constexpr uint32_t kSquadFlagA = 0x7B;       // u8 bit 7 tendency flag
        constexpr uint32_t kSquadFlagB = 0x7C;       // u8 bit 7 tendency flag
        constexpr uint32_t kSquadFlagC = 0x7D;       // u8 bit 7 tendency flag
        constexpr uint32_t kSquadAttack = 0x81;      // u8 (& 0x7F)

        // ---- globals -----------------------------------------------------------------------------------------------
        constexpr uint32_t kSquadTable = 0x592980;       // + 26880 * team + 840 * slot
        constexpr uint32_t kPlayerRecords = 0x58E5B0;    // + 576 * (id % 23): the match player records
        constexpr uint32_t kPhase = 0xCB5382;            // u8 the team's play phase (0..5)
        constexpr uint32_t kLineX = 0x591E88;            // float[side]: the side's own reference line
        constexpr uint32_t kOpponentLineX = 0x591E90;    // float[side]: the opposing offside line (index side ^ 1)
        constexpr uint32_t kRatingByTeam = 0x5A2169;     // u8 + 360 * team: a per-team tactic byte
        constexpr uint32_t kSideRatingA = 0xCB5370;      // u8[side]
        constexpr int32_t kForwardFlagTablePtr = -31080; // gp-relative: pointer to u8[side] "push forward" flags

        // squared distances, (metres * 256)^2
        constexpr uint32_t kDist3m1 = 0x90001, kDist14m = 0xC40000;
        constexpr uint32_t kDeg90 = 16384;

        // Base of both ticks: register-faithful helpers.
        struct TickBase
        {
            Guest &g;
            R5900Context *c;
            Regs r;

            explicit TickBase(Guest &guest) : g(guest), c(guest.ctx()), r{guest.ctx()} {}

            uint32_t carrier() const { return r.u32(s2); }
            uint8_t byteOf(uint32_t off) const { return g.read<uint8_t>(carrier() + off); }
            uint16_t halfOf(uint32_t off) const { return g.read<uint16_t>(carrier() + off); }
            uint32_t wordOf(uint32_t off) const { return g.read<uint32_t>(carrier() + off); }
            float floatOf(uint32_t off) const { return g.read<float>(carrier() + off); }
            uint8_t side() const { return byteOf(kSide); }

            // mtc1 / mfc1: the raw bits between a GPR and an FPU register
            void toFpu(int n, uint32_t bits) { std::memcpy(&c->f[n], &bits, sizeof(bits)); }
            uint32_t fromFpu(int n) const
            {
                uint32_t bits;
                std::memcpy(&bits, &c->f[n], sizeof(bits));
                return bits;
            }
            // cvt.w.s f0, fN then mfc1 rd, f0
            void truncateToWord(int src)
            {
                const int32_t w = FPU_CVT_W_S(c->f[src]);
                std::memcpy(&c->f[0], &w, sizeof(w));
            }

            // the shift / subtract / add steps the original builds its table offsets with
            void sll(int rd, int rt, int sa) { r.s32(rd, r.u32(rt) << sa); }
            void srl(int rd, int rt, int sa) { r.s32(rd, r.u32(rt) >> sa); }
            void sra(int rd, int rt, int sa) { r.s32(rd, uint32_t(int32_t(r.u32(rt)) >> sa)); }
            void subu(int rd, int rs, int rt) { r.s32(rd, r.u32(rs) - r.u32(rt)); }
            void addu(int rd, int rs, int rt) { r.s32(rd, r.u32(rs) + r.u32(rt)); }
            // dsll32 x, 24 then dsrl32 x, 31: bit 7 of a byte
            uint64_t bit7(uint64_t value) { return (value << 56) >> 63; }

            // mult: HI / LO of the signed 32 x 32 product (and rd = LO in the three-operand form)
            void mult(int rs, int rt, int rd = 0)
            {
                const int64_t p = int64_t(GPR_S32(c, rs)) * int64_t(GPR_S32(c, rt));
                c->lo = uint64_t(int64_t(int32_t(p)));
                c->hi = uint64_t(int64_t(int32_t(p >> 32)));
                if (rd)
                    SET_GPR_S32(c, rd, int32_t(p));
            }
            // div: HI / LO as the recompiled code leaves them
            void div(int32_t dividend, int32_t divisor)
            {
                if (divisor != 0)
                {
                    if (divisor == -1 && dividend == INT32_MIN)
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
                else
                {
                    c->lo = dividend < 0 ? 1ull : 0xFFFFFFFFFFFFFFFFull;
                    c->hi = uint64_t(int64_t(dividend));
                }
            }

            // v0 = s / 2 rounded toward zero (bgez s, L; sra v0, s, 1 in the delay slot; else v0 = (s + 1) >> 1)
            void halfToV0(int src)
            {
                sra(v0, src, 1);
                if (r.s(src) < 0)
                {
                    r.s32(v0, r.u32(src) + 1);
                    sra(v0, v0, 1);
                }
            }
            // dst = dst / 2 (the same, then move dst, v0)
            void halveInto(int dst)
            {
                halfToV0(dst);
                r.u64(dst, r(v0));
            }

            // lwc1 f0, off(s2); abs.s f1, f0; lui/ori v0, bits; mtc1 v0, f0; c.lt.s (or c.le.s) f1, f0: is the player
            // within |value| < limit on that axis? Leaves v0 = the limit's bits, f0 = the limit, f1 = |value|.
            bool absBelow(uint32_t off, uint32_t limitBits, bool orEqual = false)
            {
                c->f[0] = floatOf(off);
                c->f[1] = FPU_ABS_S(c->f[0]);
                r.s32(v0, limitBits);
                toFpu(0, limitBits);
                return r.compare(orEqual ? FPU_C_OLE_S(c->f[1], c->f[0]) : FPU_C_OLT_S(c->f[1], c->f[0]));
            }

            Flow leaveWith(uint32_t value)
            {
                r.s32(v0, value);
                return Flow::Leave;
            }
            // move v0, zero
            Flow leaveNo()
            {
                r.u64(v0, 0);
                return Flow::Leave;
            }
        };

        // =====================================================================================================
        // 0x9458A0 Pes6Ai_CarrierShouldPassToMate(p = a0, q = a1, d2 = a2): 1 when the carrier should start a pass to
        // the mate q now (a kind-9 request has been posted), else 0.
        //   s2 = carrier, s1 = mate, s0 = squared distance carrier - mate, s3 = N of the 1-in-N dice (255 = no dice),
        //   s4 = the carrier's pass skill (his +0x81 rating rescaled), s5 = the record of the mate the pass was meant
        //   for (+0x1E8), s6 = a roll.
        struct ShouldPassTick : TickBase
        {
            using TickBase::TickBase;

            uint32_t mate() const { return r.u32(s1); }
            uint8_t mateByte(uint32_t off) const { return g.read<uint8_t>(mate() + off); }
            uint16_t mateHalf(uint32_t off) const { return g.read<uint16_t>(mate() + off); }
            uint32_t mateWord(uint32_t off) const { return g.read<uint32_t>(mate() + off); }
            float mateFloat(uint32_t off) const { return g.read<float>(mate() + off); }

            // Step 1. The carrier's attack rating (+0x81 of his squad record) rescaled to 0..40 by 0x288670: s4.
            Flow readPasserSkill()
            {
                const uint32_t team = byteOf(kTeam), slot = byteOf(kSlot);
                r.u64(a3, team);
                r.u64(v1, slot);
                r.s32(a2, kSquadTable);
                r.s32(a1, 40);
                r.s32(v1, kSquadTable + team * 26880);
                r.u64(v0, g.read<uint8_t>(kSquadTable + team * 26880 + slot * 840 + kSquadAttack));
                r.u64(a0, r(v0) & 0x7F);
                PES6_CALL(0x288670, 0x945918); // Pes6Attribute_Rescale(attr & 0x7F, 40)
                return Flow::Next;
            }

            // Step 2. No pass to a mate who is busy (action class 5), none when the mate is faster than the allowance
            // 6400 - 12 * (ticks the ball has been held), none beyond 36.1 m along the pitch, and only when the play
            // is in the attacking half (0x98F530) and the team phase is 3 or more.
            Flow mateAndPlayGates()
            {
                r.u64(v1, mateByte(kActionClass));
                r.u64(s4, r(v0));
                r.s32(v0, 5);
                r.s32(s3, uint32_t(g.read<int16_t>(carrier() + kGoalDirection)));
                if (r(v1) == r(v0))
                    return leaveNo();

                r.u64(a0, byteOf(kHeldTicks));
                r.s32(v0, 6400);
                r.s32(a1, mateWord(kSpeed));
                sll(v1, a0, 1);
                addu(v1, v1, a0);
                sll(v1, v1, 2);
                subu(v0, v0, v1);
                r.u64(at, r.s(v0) < r.s(a1));
                if (r(at))
                    return leaveNo();

                if (!absBelow(kPosX, 0x46106400, true))
                    return leaveNo();
                r.u64(a0, r(s2));
                PES6_CALL(0x98F530, 0x945990); // Pes6Ai_IsPlayMidpointInAttackingHalf
                if (!r(v0))
                    return leaveNo();
                r.u64(v0, g.read<uint8_t>(kPhase));
                if (r(v0) < 3)
                    return leaveNo();
                return Flow::Next;
            }

            // The cone test along the carrier's aim: width 12288 (67.5 degrees) minus 1/5 of 256 * skill, 8 m deep
            // (0x952420 = 1 when the cone is clear). Leaves v0 = its answer.
            Flow aimConeClear(uint32_t site)
            {
                r.s32(v0, 0x66666667);
                sll(v1, s4, 8);
                mult(v0, v1);
                srl(a2, v1, 31);
                r.u64(v1, c->hi);
                r.u64(a1, halfOf(kAimHeading));
                r.s32(v0, 12288);
                r.u64(a0, r(s2));
                r.s32(a3, 0x400000);
                sra(v1, v1, 1);
                addu(v1, v1, a2);
                subu(v0, v0, v1);
                r.u64(a2, r(v0) & 0xFFFF);
                PES6_CALL(0x952420, site); // Pes6Ai_IsConeClear(p, aim, width, 8 m)
                return Flow::Next;
            }

            // Step 3. The record of the mate the pass is meant for (+0x1E8, id % 23 -> s5). When he is further up the
            // pitch than the carrier (direction * x) by more than 8 m the lane along the aim must be clear.
            Flow receiverAhead()
            {
                r.s32(v1, wordOf(kReceiverId));
                r.s32(v0, 255);
                if (r(v1) == r(v0))
                    r.s32(a0, 1);
                else
                {
                    r.s32(v0, 23);
                    div(int32_t(r.u32(v1)), 23);
                    r.u64(a0, c->hi);
                }
                toFpu(0, r.u32(s3));
                sll(v1, a0, 3);
                r.s32(v0, 0x590000);
                addu(v1, v1, a0);
                c->f[2] = floatOf(kPosX);
                r.s32(v0, r.u32(v0) + uint32_t(-6736));
                c->f[0] = FPU_CVT_S_W(int32_t(r.u32(s3)));
                sll(v1, v1, 6);
                c->f[3] = mateFloat(kPosX);
                c->f[1] = FPU_MUL_S(c->f[0], c->f[2]);
                c->f[0] = FPU_MUL_S(c->f[0], c->f[3]);
                const bool mateIsAhead = r.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                addu(s5, v0, v1);
                if (mateIsAhead)
                {
                    c->f[0] = FPU_SUB_S(c->f[2], c->f[3]);
                    c->f[1] = FPU_ABS_S(c->f[0]);
                    r.s32(v0, 0x45000000);
                    toFpu(0, 0x45000000);
                    if (!r.compare(FPU_C_OLE_S(c->f[1], c->f[0]))) // more than 8 m ahead
                    {
                        Flow f = aimConeClear(0x945A60);
                        if (f != Flow::Next)
                            return f;
                        if (!r(v0))
                            return leaveNo();
                    }
                }
                return Flow::Next;
            }

            // Step 4. The mate must not stand behind his side's line (direction * x of the carrier past direction *
            // the line + 5 m target) and nobody of the other side may stand in the 16 m (4096) lane to a point 5 m
            // (1280) beyond the opposing line: 0x990150 lists them; any hit ends the tick.
            Flow laneToLine()
            {
                toFpu(1, r.u32(s3));
                r.u64(a1, side());
                r.s32(v0, 0x590000);
                c->f[0] = floatOf(kPosX);
                r.s32(v0, r.u32(v0) + 7816);
                c->f[4] = FPU_CVT_S_W(int32_t(r.u32(s3)));
                sll(v1, a1, 2);
                addu(v0, v0, v1);
                c->f[3] = FPU_MUL_S(c->f[4], c->f[0]);
                c->f[0] = g.read<float>(r.u32(v0));
                c->f[0] = FPU_MUL_S(c->f[4], c->f[0]);
                if (r.compare(FPU_C_OLT_S(c->f[3], c->f[0])))
                    return leaveNo();

                r.u64(v1, r(a1) ^ 1);
                r.s32(v0, 0x590000);
                sll(a0, v1, 2);
                r.s32(v0, r.u32(v0) + 7824);
                addu(a0, v0, a0);
                r.s32(v1, 0x44A00000);
                c->f[2] = g.read<float>(r.u32(a0));
                r.s32(v0, 0x4F000000);
                toFpu(1, 0x44A00000);
                toFpu(0, 0x4F000000);
                c->f[2] = FPU_MUL_S(c->f[4], c->f[2]);
                c->f[2] = FPU_SUB_S(c->f[2], c->f[3]);
                c->f[1] = FPU_ADD_S(c->f[1], c->f[2]);
                if (r.compare(FPU_C_OLE_S(c->f[0], c->f[1]))) // the distance does not fit a signed word: wrap it
                {
                    c->f[0] = FPU_SUB_S(c->f[1], c->f[0]);
                    r.s32(v0, 0x80000000u);
                    truncateToWord(0);
                    r.s32(t0, fromFpu(0));
                    r.u64(t0, r(t0) | r(v0));
                }
                else
                {
                    truncateToWord(1);
                    r.s32(t0, fromFpu(0));
                }
                r.u64(a2, halfOf(kAimHeading));
                r.u64(a1, r(a1) & 0xFF);
                r.u64(a0, r(s2));
                r.s32(a3, 4096);
                r.u64(t1, 0);
                PES6_CALL(0x990150, 0x945B30); // Pes6Ai_ListMatesInCone(p, side, aim, 4096, radius, 0)
                if (r(v0))
                    return leaveNo();
                return Flow::Next;
            }

            // Step 5. The odds s3 = 1-in-N: N starts at 20 and is halved by a roll under the tactic row of his side
            // (0x962900), a roll under his team's tactic byte and a roll under the side's byte 0xCB5370 (each time
            // half the previous N).
            Flow baseOdds()
            {
                r.s32(a0, 60);
                r.s32(s3, 20);
                PES6_CALL(0xBBB8C0, 0x945B48); // Pes6Random_Below(60)
                r.u64(s6, r(v0));
                r.u64(a0, r(s2));
                r.u64(a1, 0);
                PES6_CALL(0x962900, 0x945B58); // Pes6Tactic_RowSlotLookup(p, 0)
                r.u64(v0, r(v0) & 0xFF);
                r.u64(at, r.s(s6) < r.s(v0));
                if (r(at))
                    halveInto(s3);
                r.s32(a0, 100);
                PES6_CALL(0xBBB8C0, 0x945B84); // Pes6Random_Below(100)
                r.u64(a1, byteOf(kTeam));
                r.s32(v1, kRatingByTeam);
                sll(a0, a1, 4);
                subu(a1, a0, a1);
                sll(a0, a1, 2);
                subu(a0, a0, a1);
                sll(a0, a0, 3);
                addu(v1, v1, a0);
                r.u64(v1, g.read<uint8_t>(r.u32(v1)));
                r.u64(at, r.s(v0) < r.s(v1));
                if (r(at))
                    halveInto(s3);
                r.u64(a0, byteOf(kSide));
                r.s32(v1, kSideRatingA);
                addu(v1, v1, a0);
                r.u64(v1, g.read<uint8_t>(r.u32(v1)));
                halfToV0(s3);
                r.u64(at, r.s(v0) < r.s(v1));
                if (r(at))
                    halveInto(s3);
                return Flow::Next;
            }

            // The offset of the player record with id % 23 (the original's inline id lookup): v1 = 576 * slot,
            // v0 = the table, a0 = the record. Entered with v1 = the id word.
            void receiverRecordForRequest()
            {
                r.s32(v0, 255);
                if (r(v1) == r(v0))
                    r.s32(v1, 1);
                else
                {
                    r.s32(v0, 23);
                    div(int32_t(r.u32(v1)), 23);
                    r.u64(v1, c->hi);
                }
            }

            // Post a kind-9 request for the receiver (0xC04830), then, for the record of the receiver (id % 23), a
            // second request of kind `secondKind` with the carrier's id. Both sites are the original's own.
            Flow postRequestAndRecordRequest(uint32_t site1, uint32_t site2, uint32_t secondKind)
            {
                r.u64(a2, byteOf(kReceiverId));
                r.u64(a0, r(s2));
                r.s32(a1, 9);
                PES6_CALL(0xC04830, site1); // Pes6Match_FindOrAddEventRecord(p, 9, receiver)
                r.s32(v1, wordOf(kReceiverId));
                receiverRecordForRequest();
                r.u64(a2, byteOf(kId));
                sll(v0, v1, 3);
                addu(v1, v0, v1);
                r.s32(a1, secondKind);
                r.s32(v0, 0x590000);
                sll(v1, v1, 6);
                r.s32(v0, r.u32(v0) + uint32_t(-6736));
                addu(a0, v0, v1);
                PES6_CALL(0xC04830, site2); // ... and the same for the receiver's own record
                return Flow::Next;
            }

            // 0x9460A4: a kind-9 request for the receiver, then the answer 1.
            Flow requestPassAndFinish()
            {
                r.u64(a2, byteOf(kReceiverId));
                r.u64(a0, r(s2));
                r.s32(a1, 9);
                PES6_CALL(0xC04830, 0x9460AC);
                PES6_BACK(0x9460B4, 0x94604C);
                return leaveWith(1);
            }

            // 0x9460BC: both requests (the second with kind 0), then the answer 1.
            Flow requestBothAndFinish()
            {
                Flow f = postRequestAndRecordRequest(0x9460C4, 0x946104, 0);
                if (f != Flow::Next)
                    return f;
                PES6_BACK(0x94610C, 0x94604C);
                return leaveWith(1);
            }

            // 0x945F98: the dice "1 in 3" and the position decide how the pass is announced. In the middle of the pitch
            // a second "1 in 3" and the mate's two tendency flags (+0x7C clear and +0x7D set: he asks for the ball)
            // lead to the plain request, anything else to both requests.
            Flow announcePass()
            {
                r.s32(a0, 3);
                PES6_CALL(0xBBB8C0, 0x945F98); // Pes6Random_Below(3)
                if (r(v0))
                    return requestBothAndFinish();
                if (!absBelow(kPosZ, 0x45A14000))
                    return requestBothAndFinish();
                r.s32(a0, 3);
                PES6_CALL(0xBBB8C0, 0x945FCC); // Pes6Random_Below(3)
                if (!r(v0))
                    return requestPassAndFinish();
                // the mate's squad record
                const uint32_t mt = mateByte(kTeam), ms = mateByte(kSlot);
                const uint32_t row = kSquadTable + mt * 26880 + ms * 840;
                r.s32(a0, kSquadTable);
                r.s32(a1, mt * 105);
                r.s32(v1, row);
                r.u64(v0, bit7(g.read<uint8_t>(row + kSquadFlagB)));
                if (r(v0))
                    return requestPassAndFinish();
                r.u64(v0, bit7(g.read<uint8_t>(row + kSquadFlagC)));
                if (!r(v0))
                    return requestBothAndFinish();
                return requestPassAndFinish();
            }

            // 0x946118. Not within the dice's tolerance: the mate must be within 90 degrees of the carrier's body (the
            // bearing to him is +0x128 + 2 * his id), and a percent roll built from the carrier's flag, the mate's flag,
            // half his pass skill (+ the lane bonus byte) and five times the phase must pass; then the cone along his
            // aim, (14 m - phase) deep with 2 opponents tolerated... is checked (0x990590 must find none), and the
            // pass is announced.
            Flow headingAndRoll()
            {
                sll(v0, v0, 1);
                addu(v0, v0, s2);
                r.u64(a1, g.read<uint16_t>(r.u32(v0) + kBearingByPlayer));
                r.u64(a0, halfOf(kBodyHeading));
                PES6_CALL(0x9B3070, 0x946124); // Pes6Heading_Distance(body, bearing to the mate)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < int64_t(kDeg90));
                if (!r(at))
                {
                    PES6_BACK(0x946134, 0x945AB8);
                    return leaveNo();
                }

                // the percent chance: 20 * (1 + my flag A) + 10 * (the mate's flag B) + half (skill + lane bonus) + 5 * phase
                const uint32_t pt = byteOf(kTeam), ps = byteOf(kSlot), mt = mateByte(kTeam), ms = mateByte(kSlot);
                const uint32_t myRow = kSquadTable + pt * 26880 + ps * 840;
                const uint32_t mateRow = kSquadTable + mt * 26880 + ms * 840;
                const uint32_t flagMine = g.read<uint8_t>(myRow + kSquadFlagA);
                const uint32_t flagMate = g.read<uint8_t>(mateRow + kSquadFlagB);
                r.u64(v1, byteOf(kPressureBonus));
                addu(v1, s4, v1);
                const int32_t skill = int32_t(r.u32(v1));
                const uint32_t halfSkill = uint32_t((skill < 0 ? skill + 1 : skill) >> 1);
                const uint32_t phase = g.read<uint8_t>(kPhase);
                const uint32_t mineBit = uint32_t(bit7(flagMine)), mateBit = uint32_t(bit7(flagMate));
                const uint32_t total = 20 * (mineBit + 1) + 10 * mateBit + halfSkill + 5 * phase;
                r.s32(t0, kSquadTable + pt * 26880);
                r.u64(a3, flagMine);
                r.s32(a2, 20 * (mineBit + 1));
                r.u64(a1, mateBit);
                r.u64(v1, phase);
                r.s32(v0, total);
                r.u64(a0, uint64_t(int64_t(int16_t(total))));
                PES6_CALL(0xBBB780, 0x946220); // Pes6Random_RollPercentBelow(the pass chance in percent)
                if (!r(v0))
                {
                    PES6_BACK(0x946228, 0x945AB8);
                    return leaveNo();
                }

                r.s32(v0, 0xCB0000);
                r.s32(v1, 3584);
                r.u64(v0, g.read<uint8_t>(kPhase));
                sll(v0, v0, 8);
                subu(v0, v1, v0);
                mult(v0, v0, a3);
                r.u64(a1, halfOf(kAimHeading));
                r.u64(a0, r(s2));
                r.s32(a2, 4096);
                r.s32(t0, 2);
                PES6_CALL(0x990590, 0x946254); // Pes6Ai_CountMatesInCone(p, aim, 22.5 deg, (14 m - phase)^2, 2)
                r.u64(v0, r(v0) & 0xFF);
                if (r(v0))
                {
                    PES6_BACK(0x946260, 0x945AB8);
                    return leaveNo();
                }
                r.u64(a2, byteOf(kReceiverId));
                r.u64(a0, r(s2));
                r.s32(a1, 9);
                PES6_CALL(0xC04830, 0x946270); // Pes6Match_FindOrAddEventRecord(p, 9, receiver)
                return leaveWith(1);
            }

            // 0x945DEC. The dice itself. Unless N is "no dice" (255), a mate within 6 m (1536) along the pitch whose
            // approach lane (the aim cone) is clear halves N. A roll of 0 in N means "now": the mate is then checked
            // against the receiver the pass was meant for (the distance band 3 m .. 14 m, a receiver within 8 m of the
            // carrier along the pitch) and the pass is announced at once; any other roll falls through to the
            // heading test and the percent roll.
            Flow oddsDice()
            {
                r.s32(v0, 255);
                if (r(s3) != r(v0))
                {
                    c->f[1] = floatOf(kPosX);
                    c->f[0] = mateFloat(kPosX);
                    c->f[0] = FPU_SUB_S(c->f[1], c->f[0]);
                    c->f[1] = FPU_ABS_S(c->f[0]);
                    r.s32(v0, 0x44C00000);
                    toFpu(0, 0x44C00000);
                    if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                    {
                        Flow f = aimConeClear(0x945E58);
                        if (f != Flow::Next)
                            return f;
                        if (r(v0))
                            halveInto(s3);
                    }
                }
                r.u64(a0, r(s3));
                PES6_CALL(0xBBB8C0, 0x945E7C); // Pes6Random_Below(N)
                if (r(v0))
                {
                    r.u64(v0, mateByte(kId)); // delay slot of the jump to 0x946118
                    return headingAndRoll();
                }
                r.s32(at, 0xC40000);
                r.u64(at, r.s(s0) < r.s(at));
                if (!r(at))
                    return mateIdThenHeading();
                r.s32(at, 0x90000);
                r.u64(at, r(at) | 1);
                r.u64(at, r.s(s0) < r.s(at));
                if (r(at))
                    return mateIdThenHeading();
                c->f[1] = floatOf(kPosX);
                c->f[0] = g.read<float>(r.u32(s5) + kPosX);
                c->f[0] = FPU_SUB_S(c->f[1], c->f[0]);
                c->f[1] = FPU_ABS_S(c->f[0]);
                r.s32(v0, 0x45000000);
                toFpu(0, 0x45000000);
                if (!r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                    return mateIdThenHeading();

                r.u64(v0, g.read<uint8_t>(r.u32(s5) + kOnBallFlag));
                if (!r(v0))
                {
                    // the receiver's record has no "already played to" flag: announce the pass
                    r.u64(a2, byteOf(kReceiverId));
                    r.u64(a0, r(s2));
                    r.s32(a1, 9);
                    PES6_CALL(0xC04830, 0x946094); // Pes6Match_FindOrAddEventRecord(p, 9, receiver)
                    PES6_BACK(0x94609C, 0x94604C);
                    return leaveWith(1);
                }
                if (absBelow(kPosZ, 0x45A14000))
                {
                    r.u64(a0, r(s2));
                    PES6_CALL(0x98F410, 0x945F0C); // Pes6Ai_IsPlayBeyondMidAttackLine
                    if (r(v0))
                    {
                        r.s32(a0, 3);
                        PES6_CALL(0xBBB8C0, 0x945F1C); // Pes6Random_Below(3)
                        if (!r(v0))
                        {
                            r.u64(a0, r(s1));
                            r.s32(a1, 0x640000);
                            PES6_CALL(0x9909D0, 0x945F30); // Pes6Ai_MinIndexedWordBelow(mate, 100^2 / ... )
                            if (r(v0))
                            {
                                Flow f = postRequestAndRecordRequest(0x945F48, 0x945F88, 1);
                                if (f != Flow::Next)
                                    return f;
                                return leaveWith(1);
                            }
                        }
                    }
                }
                return announcePass();
            }

            // 0x946114
            Flow mateIdThenHeading()
            {
                r.u64(v0, mateByte(kId));
                return headingAndRoll();
            }

            // 0x945D34. The mate's rating (+0x7B of the squad record of the carrier, +0x7D of the mate's) and the
            // mate's pass skill (+0x74, rescaled by 0x288670 to 30) lower N: N -= (9 - (99 - skill) / 10) / 2
            // + 4 * (carrier's flag A) + 4 * (mate's flag C); never below 4.
            Flow adjustOddsByMateSkill()
            {
                // the mate's squad rating +0x74
                const uint32_t mt = mateByte(kTeam), ms = mateByte(kSlot);
                r.s32(v0, 0x66666667);
                mult(v0, s4);
                srl(a3, s4, 31);
                r.u64(v0, c->hi);
                r.u64(a2, mt);
                r.s32(a0, kSquadTable);
                r.u64(v1, ms);
                r.s32(a1, 30);
                sra(v0, v0, 3);
                addu(v0, v0, a3);
                subu(s3, s3, v0);
                r.s32(a2, mt * 105);
                r.s32(v1, kSquadTable + mt * 26880);
                r.u64(v0, g.read<uint8_t>(kSquadTable + mt * 26880 + ms * 840 + kSquadPassSkill));
                r.u64(a0, r(v0) & 0x7F);
                PES6_CALL(0x288670, 0x945CEC); // Pes6Attribute_Rescale(mate's rating, 30)

                r.s32(a0, 99);
                r.s32(v1, 0x66660000);
                subu(a0, a0, v0);
                r.u64(v0, r(v1) | 0x6667);
                mult(v0, a0);
                srl(a0, a0, 31);
                r.u64(v1, c->hi);
                r.s32(v0, 9);
                sra(v1, v1, 2);
                addu(v1, v1, a0);
                subu(v0, v0, v1);
                sra(v1, v0, 1);
                if (r.s(v0) < 0)
                {
                    r.s32(v0, r.u32(v0) + 1);
                    sra(v1, v0, 1);
                }

                const uint32_t pt = byteOf(kTeam), ps = byteOf(kSlot);
                const uint32_t myRow = kSquadTable + pt * 26880 + ps * 840;
                const uint32_t mateRow = kSquadTable + mt * 26880 + ms * 840;
                r.u64(t0, g.read<uint8_t>(myRow + kSquadFlagA));
                r.s32(a3, mt * 15);
                r.s32(a2, kSquadTable + mt * 26880);
                r.s32(a1, ms * 15);
                r.u64(a0, bit7(r(t0)));
                r.u64(v0, g.read<uint8_t>(mateRow + kSquadFlagC));
                sll(a0, a0, 2);
                addu(v1, v1, a0);
                r.u64(v0, bit7(r(v0)));
                sll(v0, v0, 2);
                addu(v0, v0, v1);
                subu(s3, s3, v0);
                r.u64(at, r.s(s3) < 4);
                if (r(at))
                    r.s32(s3, 4);
                return oddsDice();
            }

            // 0x945C5C (team phase 2 and 3, and phase 5 when the side's flag is clear within 36.1 m): across the pitch
            // within 20.2 m (|z| < 5160) the mate's pass skill lowers the odds further.
            Flow acrossPitchGate()
            {
                if (!absBelow(kPosZ, 0x45A14000))
                    return oddsDice();
                return adjustOddsByMateSkill();
            }

            // 0x945C1C (team phase 5): beyond 36.1 m along the pitch or with the side's flag set N doubles.
            Flow attackingPhaseGate()
            {
                if (absBelow(kPosX, 0x46106400, true))
                {
                    r.u64(v1, side());
                    r.s32(v0, g.read<uint32_t>(r.u32(gp) + uint32_t(kForwardFlagTablePtr)));
                    addu(v0, v0, v1);
                    r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                    if (!r(v0))
                        return acrossPitchGate();
                }
                sll(s3, s3, 1);
                return oddsDice();
            }

            // 0x946058. The team phase of the carrier's side tunes the odds: phase 2 and 3 take the across-the-pitch
            // gate, phase 5 the attacking-phase gate, anything else cancels the dice (N = 255).
            Flow phaseAdjust()
            {
                r.u64(a0, byteOf(kId));
                PES6_CALL(0x98ED30, 0x946058); // Pes6Match_GetTeamPhase(id)
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 3);
                if (r(v1) == r(v0))
                {
                    PES6_BACK(0x946068, 0x945C5C);
                    return acrossPitchGate();
                }
                r.s32(v0, 2);
                if (r(v1) == r(v0))
                {
                    PES6_BACK(0x946074, 0x945C5C);
                    return acrossPitchGate();
                }
                r.s32(v0, 5);
                if (r(v1) == r(v0))
                {
                    c->f[0] = floatOf(kPosX); // delay slot
                    PES6_BACK(0x946080, 0x945C1C);
                    return attackingPhaseGate();
                }
                r.s32(s3, 255);
                PES6_BACK(0x946088, 0x945DEC);
                return oddsDice();
            }

            Flow run()
            {
                r.u64(s2, r(a0));
                r.u64(s1, r(a1));
                r.u64(s0, r(a2));
                Flow f = readPasserSkill();
                if (f != Flow::Next) return f;
                f = mateAndPlayGates();
                if (f != Flow::Next) return f;
                f = receiverAhead();
                if (f != Flow::Next) return f;
                f = laneToLine();
                if (f != Flow::Next) return f;
                f = baseOdds();
                if (f != Flow::Next) return f;
                return phaseAdjust();
            }
        };

        // 0x9458A0.
        Result carrierShouldPassToMate(Guest &g)
        {
            Frame frame{g, 128, 112, 7};
            if (!frame.enter())
                return Result::Declined;
            ShouldPassTick tick(g);
            if (tick.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0x94629C);
        }

        // =====================================================================================================
        // 0x95C5E0 Pes6Ai_CarrierTryPassToMate(p = a0, halved = a1): the per-tick dice "does the carrier play a pass
        // now, and to whom". 1 when a pass was posted, 0 otherwise.
        //   s2 = carrier, s1 = "halved" flag (halves the odds), s0 = odds N / counter, s3, s4 = counters and record
        //   pointers of the mate scans, s5 = the sector heading of the aim (0x967760).
        constexpr uint32_t kGateByte = 0xCB5397;       // u8 (see the first gate)
        constexpr uint32_t kSideBlockedA = 0xCB53BD;   // u8[side]: while set, no pass is tried
        constexpr uint32_t kBallOwnerOfSide = 0xCB56AB; // u8[side]: the id of the side's man on the ball
        constexpr uint32_t kSidePlan = 0xCB537E;       // u8[side]: the side's carrier plan code
        constexpr uint32_t kSideFlag = 0xCB5372;       // u8[side]
        constexpr uint32_t kBallOwner = 0x591E4C;      // u8 id of the player on the ball (0 = nobody)
        constexpr uint32_t kFirstManBySide = 0x591E4F; // u8 per side (stride 2): the id of the side's first man
        constexpr uint32_t kTacticByTeam = 0x5A2168;   // u8 + 360 * team
        constexpr uint32_t kPhaseOddsTable = 0xCA9B90; // u32[6] code addresses: how the phase scales the odds
        constexpr uint32_t kMateTimer = 0x124;         // u32 (mate record) his timer
        constexpr uint32_t kMateBearing = 0x120;       // u16 (mate record)
        constexpr uint32_t kRecordStride = 576;        // bytes between two match player records

        struct TryPassTick : TickBase
        {
            using TickBase::TickBase;

            // the carrier's squad record
            uint32_t squadRow() const { return kSquadTable + byteOf(kTeam) * 26880 + byteOf(kSlot) * 840; }

            // The original's inline "squad rating of the carrier" prelude: leaves a2 = 105 * team, v1 = the team's rows,
            // v0 = rating byte `offset` of his record, a0 = rating & 0x7F (the argument of 0x288670), a1 = `scale`.
            void squadRatingArgument(uint32_t offset, uint32_t scale)
            {
                const uint32_t team = byteOf(kTeam);
                r.u64(a2, team);
                r.s32(a0, kSquadTable);
                r.s32(a1, scale);
                r.s32(a2, team * 105);
                r.s32(v1, kSquadTable + team * 26880);
                r.u64(v0, g.read<uint8_t>(squadRow() + offset));
                r.u64(a0, r(v0) & 0x7F);
            }

            // v1 = the id's record offset from the first of the original's two lookups: the team block start
            // (0xAFBAB0) + k, the slot 1 for 255; ends with v1 = 576 * slot and v0 = the table, the caller adds them.
            Flow candidateRecord(uint32_t k, uint32_t siteA, uint32_t siteB)
            {
                r.u64(a0, byteOf(kId));
                PES6_CALL(0xAFBAB0, siteA); // Pes6Util_ByteBelowTwelveGivesOne(id)
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 255);
                r.s32(v1, r.u32(v1) + k);
                if (r(v1) == r(v0))
                    r.s32(a0, 1);
                else
                {
                    r.u64(a0, byteOf(kId));
                    PES6_CALL(0xAFBAB0, siteB);
                    r.u64(v0, r(v0) & 0xFF);
                    r.s32(a0, r.u32(v0) + k);
                }
                sll(v1, a0, 3);
                r.s32(v0, 0x590000);
                addu(v1, v1, a0);
                r.s32(v0, r.u32(v0) + uint32_t(-6736));
                sll(v1, v1, 6);
                return Flow::Next;
            }

            // The loop over the ten mates: tester(p, record) per mate, records `step` bytes apart. Found = the tester
            // answered yes (v0 = 0 after the original's sltu / xori pair); Next = all ten tried.
            Flow scanMates(int counter, int record, int32_t step, uint32_t tester, uint32_t testSite, uint32_t backSite,
                           uint32_t head)
            {
                for (;;)
                {
                    r.u64(a0, r(s2));
                    r.u64(a1, r(record));
                    PES6_CALL(tester, testSite);
                    r.u64(v0, r(v0) != 0 ? 1 : 0); // sltu v0, zero, v0
                    r.u64(v0, r(v0) ^ 1);          // xori v0, v0, 1
                    if (!r(v0))
                        return Flow::Found;
                    r.s32(v0, r.u32(counter) + 1);
                    r.u64(counter, r(v0) & 0xFFFF);
                    r.u64(v0, r.s(counter) < 10);
                    r.s32(record, r.u32(record) + uint32_t(step));
                    if (!r(v0))
                        return Flow::Next;
                    PES6_BACK(backSite, head);
                }
            }

            // a mate was found: the pass event (0x961C80, kind 64) for him
            Flow passEventAndWinKeep(int record, uint32_t site)
            {
                r.u64(a1, g.read<uint8_t>(r.u32(record)));
                r.u64(a0, r(s2));
                r.s32(a2, 64);
                r.u64(a3, 0);
                PES6_CALL(0x961C80, site); // Pes6Player_SetPendingEvent(p, mate id, 64, 0)
                return Flow::Next;
            }
            // ... and then the answer 1
            Flow passEventAndWin(int record, uint32_t site)
            {
                Flow f = passEventAndWinKeep(record, site);
                if (f != Flow::Next)
                    return f;
                return leaveWith(1);
            }

            // 0x95C610. A queued pass blocks a new one: when the gate byte 0xCB5397 is set and the key 0x9916B0 counts
            // fewer records than allowed (2, or 4 when his squad record has the tendency flag +0x78 / +0x79), the tick
            // ends with 0.
            Flow queuedRequestGate()
            {
                r.u64(v0, g.read<uint8_t>(kGateByte));
                if (r(v0))
                {
                    const uint32_t team = byteOf(kTeam), row = squadRow();
                    r.s32(a0, kSquadTable);
                    r.s32(a1, team * 105);
                    r.s32(v1, row);
                    r.s32(s0, 2);
                    r.u64(v0, bit7(g.read<uint8_t>(row + 0x78)));
                    bool wide = r(v0) != 0;
                    if (!wide)
                    {
                        r.u64(v0, bit7(g.read<uint8_t>(row + 0x79)));
                        wide = r(v0) != 0;
                    }
                    if (wide)
                    {
                        r.s32(s0, r.u32(s0) + 2);
                        PES6_BACK(0x95C6D0, 0x95C680);
                    }
                    r.u64(a0, r(s2));
                    PES6_CALL(0x9916B0, 0x95C680); // Pes6Table_CountLeadingKeyMatches
                    r.u64(v0, r(v0) & 0xFF);
                    r.u64(at, r.s(v0) < r.s(s0));
                    r.u64(v0, r(at) ? 1 : 0);
                }
                else
                    r.u64(v0, 0);
                if (r(v0))
                    return leaveNo();
                return Flow::Next;
            }

            // 0x95C6AC. No new pass while the side's flag 0xCB53BD is set or a request with the key 2 is queued
            // (0xC050E0).
            Flow sideAndQueueGate()
            {
                r.u64(v1, side());
                r.s32(v0, kSideBlockedA);
                addu(v0, v0, v1);
                r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                if (r(v0))
                    return leaveNo();
                r.u64(a0, r(s2));
                r.s32(a1, 2);
                PES6_CALL(0xC050E0, 0x95C6D8); // Pes6Table_HasKeyAndWord(p, 2)
                if (r(v0))
                    return leaveNo();
                return Flow::Next;
            }

            // 0x95C6E8. The play phase: 0 = no pass; 1 = the pass is vetoed by a percent roll on his passing skill / 10;
            // 2 and up = the runner-ahead pass 0x95D320 may play at once (answer 1).
            Flow phaseGate()
            {
                r.s32(v0, 0xCB0000);
                r.s32(v1, 1);
                r.u64(v0, g.read<uint8_t>(kPhase));
                if (r(v0) == r(v1))
                {
                    squadRatingArgument(kSquadPassSkill, 30);
                    PES6_CALL(0x288670, 0x95C750); // Pes6Attribute_Rescale(passing, 30)
                    r.s32(v1, 0x66666667);
                    mult(v1, v0);
                    srl(v1, v0, 31);
                    r.u64(v0, c->hi);
                    sra(v0, v0, 2);
                    addu(v0, v0, v1);
                    r.u64(a0, uint64_t(int64_t(int16_t(r.u32(v0)))));
                    PES6_CALL(0xBBB780, 0x95C77C); // Pes6Random_RollPercentBelow(skill / 10)
                    if (r(v0))
                        return leaveNo();
                    return Flow::Next;
                }
                if (!r(v0))
                    return leaveNo();
                r.u64(a1, r(s1) & 0xFF);
                r.u64(a0, r(s2));
                PES6_CALL(0x95D320, 0x95C794); // Pes6Ai_CarrierPassToRunnerAhead(p, halved)
                if (r(v0))
                    return leaveWith(1);
                return Flow::Next;
            }

            // 0x95C7AC. Only the side's man on the ball (0xCB56AB) plays; plan 6, 3 and 13 of the side and action class 14
            // forbid; plan 12 sets s3 (the "plan 12" odds rule). s5 = the sector heading of the aim.
            Flow ownerAndPlanGate()
            {
                r.u64(a0, side());
                r.s32(v1, kBallOwnerOfSide);
                r.u64(v0, byteOf(kId));
                addu(v1, v1, a0);
                r.u64(v1, g.read<uint8_t>(r.u32(v1)));
                if (r(v1) != r(v0))
                    return leaveNo();
                r.u64(a0, r(s2));
                PES6_CALL(0x967760, 0x95C7D4); // Pes6Ai_BestSectorHeading
                r.u64(a0, side());
                r.s32(v1, kSidePlan);
                r.u64(s5, r(v0) & 0xFFFF);
                r.s32(v0, 12);
                addu(v1, v1, a0);
                r.u64(v1, g.read<uint8_t>(r.u32(v1)));
                r.u64(s3, 0);
                if (r(v1) == r(v0))
                {
                    r.u64(s3, 1);
                    r.u64(v1, byteOf(kActionClass));
                }
                else
                {
                    r.s32(v0, 6);
                    if (r(v1) == r(v0))
                        return leaveNo();
                    r.s32(v0, 3);
                    if (r(v1) == r(v0))
                        return leaveNo();
                    r.s32(v0, 13);
                    if (r(v1) == r(v0))
                        return leaveNo();
                    r.u64(v1, byteOf(kActionClass));
                }
                r.s32(v0, 14);
                if (r(v1) == r(v0))
                    return leaveNo();
                return Flow::Next;
            }

            // 0x95C848. s0 = the record of the opposing side's first man (0x591E4F[side ^ 1]). Unless the team phase is
            // 5, when that man is ahead of the carrier (direction * x) the carrier looks at a cone along his aim
            // (16384 minus a tenth of 256 * his attack rating wide, 6 m deep): an opponent in it sets s4 = 1.
            Flow opposingFirstManLane()
            {
                r.u64(v0, r(a0) & 0xFF);
                r.s32(v1, 0x590000);
                r.u64(a0, r(v0) ^ 1);
                r.s32(v1, r.u32(v1) + 7759);
                sll(a0, a0, 1);
                r.s32(v0, 255);
                addu(v1, v1, a0);
                r.u64(v1, g.read<uint8_t>(r.u32(v1)));
                if (r(v1) == r(v0))
                    r.s32(a0, 1);
                else
                {
                    r.s32(v0, 23);
                    div(int32_t(r.u32(v1)), 23);
                    r.u64(a0, c->hi);
                }
                sll(v1, a0, 3);
                r.s32(v0, 0x590000);
                addu(v1, v1, a0);
                r.s32(v0, r.u32(v0) + uint32_t(-6736));
                r.u64(a0, byteOf(kId));
                sll(v1, v1, 6);
                addu(s0, v0, v1);
                PES6_CALL(0x98ED30, 0x95C894); // Pes6Match_GetTeamPhase(id)
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 5);
                if (r(v1) != r(v0))
                {
                    r.s32(v0, uint32_t(g.read<int16_t>(carrier() + kGoalDirection)));
                    c->f[0] = g.read<float>(r.u32(s0) + kPosX);
                    c->f[1] = floatOf(kPosX);
                    toFpu(2, r.u32(v0));
                    c->f[2] = FPU_CVT_S_W(int32_t(r.u32(v0)));
                    c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
                    c->f[0] = FPU_MUL_S(c->f[0], c->f[2]);
                    if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                    {
                        squadRatingArgument(kSquadAttack, 40);
                        PES6_CALL(0x288670, 0x95C920); // Pes6Attribute_Rescale(attack, 40)
                        sll(v1, v0, 8);
                        r.s32(v0, 0x66666667);
                        mult(v0, v1);
                        srl(a2, v1, 31);
                        r.u64(v1, c->hi);
                        r.u64(a1, halfOf(kAimHeading));
                        r.s32(v0, 16384);
                        r.u64(a0, r(s2));
                        r.s32(a3, 0x240000);
                        sra(v1, v1, 2);
                        addu(v1, v1, a2);
                        subu(v0, v0, v1);
                        r.u64(a2, r(v0) & 0xFFFF);
                        PES6_CALL(0x952420, 0x95C960); // Pes6Ai_IsConeClear(p, aim, width, 6 m)
                        if (!r(v0))
                            r.u64(s4, 1);
                    }
                }
                return Flow::Next;
            }

            // 0x95C9BC. With a blocked cone (s4) and the side's "push forward" flag set, a carrier whose body already
            // faces his aim does not pass; then the ball must be on somebody's feet (0x591E4C).
            Flow coneAndBallGates()
            {
                if (!r(s4))
                    PES6_BACK(0x95C9BC, 0x95C9A4);
                else
                {
                    r.u64(v1, side());
                    PES6_BACK(0x95C9C4, 0x95C978);
                    r.s32(v0, g.read<uint32_t>(r.u32(gp) + uint32_t(kForwardFlagTablePtr)));
                    addu(v0, v0, v1);
                    r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                    if (r(v0))
                    {
                        r.u64(v1, halfOf(kBodyHeading));
                        r.u64(v0, halfOf(kAimHeading));
                        if (r(v1) == r(v0))
                            return leaveNo();
                    }
                }
                r.s32(v0, 0x590000);
                r.u64(v0, g.read<uint8_t>(kBallOwner));
                if (!r(v0))
                    return leaveNo();
                r.u64(a0, r(s2));
                return Flow::Next;
            }

            // 0x95C9CC. Players in action kind 3 or 25 whose body is within 45 degrees of the aim do not pass; the
            // forward pass of 0x95C080 may play at once (answer 1); a player in pitch zone C does not pass.
            Flow actionAndOfferGates()
            {
                PES6_CALL(0x9630A0, 0x95C9CC); // Pes6Player_ByteAt16IsKind3Or25
                if (r(v0))
                {
                    r.u64(a1, halfOf(kBodyHeading));
                    r.u64(a0, halfOf(kAimHeading));
                    PES6_CALL(0x9B3070, 0x95C9E0); // Pes6Heading_Distance(aim, body)
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < 8193);
                    if (r(at))
                        return leaveNo();
                }
                r.u64(a0, r(s2));
                PES6_CALL(0x95C080, 0x95CA00); // Pes6Ai_CarrierOfferForwardPassToMate
                if (r(v0))
                    return leaveWith(1);
                r.u64(a0, r(s2));
                PES6_CALL(0x98F750, 0x95CA18); // Pes6Player_TestPitchZoneC
                if (r(v0))
                    return leaveNo();
                return Flow::Next;
            }

            // 0x95CA28. The odds N (s0): 2 + (99 - his passing rating) / 5, halved under plan 12 (s3); otherwise the
            // team phase scales it through a table of code addresses (x2, x2/3, /2, /3 or unchanged); a halved tick
            // halves it again.
            Flow baseOdds()
            {
                squadRatingArgument(kSquadPassSkill, 30);
                PES6_CALL(0x288670, 0x95CA70); // Pes6Attribute_Rescale(passing, 30)
                r.s32(a0, 99);
                r.s32(v1, 0x66660000);
                subu(a0, a0, v0);
                r.u64(v0, r(v1) | 0x6667);
                mult(v0, a0);
                srl(v1, a0, 31);
                r.u64(v0, c->hi);
                sra(v0, v0, 1);
                addu(v0, v0, v1);
                r.s32(s0, r.u32(v0) + 2);
                if (r(s3))
                    halveInto(s0);
                else
                {
                    r.s32(v0, 0xCB0000);
                    r.u64(v0, g.read<uint8_t>(kPhase));
                    r.u64(at, r(v0) < 6);
                    if (r(at))
                    {
                        r.s32(v1, 0xCB0000);
                        sll(v0, v0, 2);
                        r.s32(v1, r.u32(v1) + uint32_t(-25712));
                        addu(v0, v0, v1);
                        r.s32(v0, g.read<uint32_t>(r.u32(v0)));
                        switch (r.u32(v0)) // jr v0: the entries were checked before the first change
                        {
                        case 0x95CAF0: // x2
                            sll(s0, s0, 1);
                            break;
                        case 0x95CAF8: // x2/3
                            r.s32(v0, 0x55550000);
                            sll(v1, s0, 1);
                            r.u64(v0, r(v0) | 0x5556);
                            mult(v0, v1);
                            srl(v1, v1, 31);
                            r.u64(v0, c->hi);
                            addu(s0, v0, v1);
                            break;
                        case 0x95CB1C: // /2
                            halveInto(s0);
                            break;
                        case 0x95CB34: // /3
                            r.s32(v0, 0x55550000);
                            r.u64(v0, r(v0) | 0x5556);
                            mult(v0, s0);
                            srl(v1, s0, 31);
                            r.u64(v0, c->hi);
                            addu(s0, v0, v1);
                            break;
                        default: // 0x95CB50: unchanged
                            break;
                        }
                    }
                }
                if (r(s1))
                    halveInto(s0);
                return Flow::Next;
            }

            // 0x95CD64 + 0x95CD2C: after the pass event for a mate who is already running forward, a second request
            // (0xC04E00) for his own record.
            Flow requestForRunner()
            {
                r.s32(v0, 255);
                if (r(v1) == r(v0))
                    r.s32(a0, 1);
                else
                {
                    r.s32(v0, 23);
                    div(int32_t(r.u32(v1)), 23);
                    r.u64(a0, c->hi);
                }
                sll(v1, a0, 3);
                r.s32(v0, 0x590000);
                addu(v1, v1, a0);
                r.s32(v0, r.u32(v0) + uint32_t(-6736));
                sll(v1, v1, 6);
                r.u64(a1, 0);
                addu(a0, v0, v1);
                PES6_CALL(0xC04E00, 0x95CD5C); // Pes6Ai_PostCarrierKickRequest(record, 0)
                return leaveWith(1);
            }

            // 0x95CCD0. A far mate was accepted (0x947F60) and the pass event posted. When his timer (+0x124) is in
            // the window 16.8 M .. 37.7 M and he faces within 33.75 degrees of his own aim (0x2A) - or, in the second
            // window up to 67 M and 23 degrees - the request for him follows. Otherwise the answer is 1 all the same.
            Flow farMateAccepted()
            {
                Flow f = passEventAndWinKeep(s4, 0x95CCDC);
                if (f != Flow::Next)
                    return f;
                const uint32_t rec = r.u32(s4);
                r.s32(v0, g.read<uint32_t>(rec + kMateTimer));
                r.s32(at, 0x1000000);
                r.u64(at, r(at) | 1);
                r.u64(at, r(v0) < r(at));
                bool first = false;
                if (!r(at))
                {
                    r.s32(at, 0x2400000);
                    r.u64(at, r(v0) < r(at));
                    if (r(at))
                    {
                        r.u64(a1, g.read<uint16_t>(rec + kAimHeading));
                        r.u64(a0, g.read<uint16_t>(rec + kMateBearing));
                        PES6_CALL(0x9B3070, 0x95CD10); // Pes6Heading_Distance(mate bearing, mate aim)
                        r.u64(v0, r(v0) & 0xFFFF);
                        r.u64(at, r.s(v0) < 6144);
                        first = r(at) != 0;
                    }
                }
                if (!first)
                {
                    // 0x95D138: the wider window
                    r.s32(v0, g.read<uint32_t>(rec + kMateTimer));
                    r.s32(at, 0x1000000);
                    r.u64(at, r(at) | 1);
                    r.u64(at, r(v0) < r(at));
                    if (r(at))
                    {
                        PES6_BACK(0x95D148, 0x95CD64);
                        return leaveWith(1);
                    }
                    r.s32(at, 0x4000000);
                    r.u64(at, r(v0) < r(at));
                    if (!r(at))
                    {
                        PES6_BACK(0x95D158, 0x95CD64);
                        return leaveWith(1);
                    }
                    r.u64(a1, g.read<uint16_t>(rec + kAimHeading));
                    r.u64(a0, g.read<uint16_t>(rec + kMateBearing));
                    PES6_CALL(0x9B3070, 0x95D164);
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < 5888);
                    if (!r(at))
                    {
                        PES6_BACK(0x95D174, 0x95CD64);
                        return leaveWith(1);
                    }
                    r.u64(v1, g.read<uint8_t>(rec));
                    PES6_BACK(0x95D17C, 0x95CD2C);
                }
                else
                    r.u64(v1, g.read<uint8_t>(rec));
                return requestForRunner();
            }

            // 0x95CB6C. The dice 1-in-N (s0). A hit within 36.1 m along the pitch scans the ten mates with the carrier
            // pass test 0x9484D0 (ids from the end of his team block down) and passes to the first that fits (answer 1).
            // Everything else goes on to the far scan.
            Flow nearScan()
            {
                r.u64(a0, r(s0));
                PES6_CALL(0xBBB8C0, 0x95CB6C); // Pes6Random_Below(N)
                if (!r(v0) && absBelow(kPosX, 0x46106400))
                {
                    Flow f = candidateRecord(10, 0x95CBA0, 0x95CBBC);
                    if (f != Flow::Next)
                        return f;
                    r.u64(s4, 0);
                    addu(s3, v0, v1);
                    f = scanMates(s4, s3, -int32_t(kRecordStride), 0x9484D0, 0x95CBEC, 0x95CC28, 0x95CBE8);
                    if (f == Flow::Found)
                        return passEventAndWin(s3, 0x95CC10);
                    if (f != Flow::Next)
                        return f;
                }
                return farScan();
            }

            // 0x95CC30. Beyond 36.1 m along the pitch and with the side's "push forward" flag clear: the ten mates are
            // scanned with the feasibility test 0x947F60; the first that fits gets the pass event and, when his own
            // timer and heading fit, a request.
            Flow farScan()
            {
                if (!absBelow(kPosX, 0x46106400, true))
                {
                    r.u64(v1, side());
                    r.s32(v0, g.read<uint32_t>(r.u32(gp) + uint32_t(kForwardFlagTablePtr)));
                    addu(v0, v0, v1);
                    r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                    if (!r(v0))
                    {
                        Flow f = candidateRecord(10, 0x95CC6C, 0x95CC88);
                        if (f != Flow::Next)
                            return f;
                        r.u64(s3, 0);
                        addu(s4, v0, v1);
                        f = scanMates(s3, s4, -int32_t(kRecordStride), 0x947F60, 0x95CCB8, 0x95CD74, 0x95CCB4);
                        if (f == Flow::Found)
                            return farMateAccepted();
                        if (f != Flow::Next)
                            return f;
                    }
                }
                return secondDice();
            }

            // 0x95CD80. A second roll under N; a hit inside 36.1 m scans the mates with 0x9470E0 (through-ball receiver).
            Flow secondDice()
            {
                r.u64(a0, r(s0));
                PES6_CALL(0xBBB8C0, 0x95CD80); // Pes6Random_Below(N)
                if (!r(v0) && absBelow(kPosX, 0x46106400))
                {
                    Flow f = candidateRecord(10, 0x95CDB4, 0x95CDD0);
                    if (f != Flow::Next)
                        return f;
                    r.u64(s3, 0);
                    addu(s4, v0, v1);
                    f = scanMates(s3, s4, -int32_t(kRecordStride), 0x9470E0, 0x95CE00, 0x95CE3C, 0x95CDFC);
                    if (f == Flow::Found)
                        return passEventAndWin(s4, 0x95CE24);
                    if (f != Flow::Next)
                        return f;
                }
                // 0x95CE48: with the side flag set and the aim within 56.25 degrees (10240) of the body the pass goes
                // on to the phase check; otherwise a third roll under 2N.
                r.u64(v1, side());
                r.s32(v0, g.read<uint32_t>(r.u32(gp) + uint32_t(kForwardFlagTablePtr)));
                addu(v0, v0, v1);
                r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                if (!r(v0))
                    return thirdDice();
                r.u64(a1, halfOf(kBodyHeading));
                r.u64(a0, halfOf(kAimHeading));
                PES6_CALL(0x9B3070, 0x95CE64); // Pes6Heading_Distance(aim, body)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 10240);
                if (!r(at))
                    return thirdDice();
                return phaseScan();
            }

            // 0x95D184. A roll under 2N, kind 3 / 25 players and action 2 (< 64 ticks) are skipped; a hit scans the mates
            // with 0x947760 (open and in range).
            Flow thirdDice()
            {
                sll(a0, s0, 1);
                PES6_CALL(0xBBB8C0, 0x95D184); // Pes6Random_Below(2N)
                if (r(v0))
                {
                    PES6_BACK(0x95D18C, 0x95CE7C);
                    return phaseScan();
                }
                r.u64(a0, r(s2));
                PES6_CALL(0x9630A0, 0x95D194); // Pes6Player_ByteAt16IsKind3Or25
                if (r(v0))
                {
                    PES6_BACK(0x95D19C, 0x95CE7C);
                    return phaseScan();
                }
                r.u64(v1, byteOf(kActionClass));
                r.s32(v0, 2);
                if (r(v1) == r(v0))
                {
                    r.u64(v0, halfOf(kActionTimer));
                    r.u64(at, r.s(v0) < 64);
                    if (!r(at))
                    {
                        PES6_BACK(0x95D1C0, 0x95CE7C);
                        return phaseScan();
                    }
                }
                Flow f = candidateRecord(10, 0x95D1C4, 0x95D1E0);
                if (f != Flow::Next)
                    return f;
                r.u64(s0, 0);
                addu(s3, v0, v1);
                f = scanMates(s0, s3, -int32_t(kRecordStride), 0x947760, 0x95D210, 0x95D24C, 0x95D20C);
                if (f == Flow::Found)
                    return passEventAndWin(s3, 0x95D234);
                if (f != Flow::Next)
                    return f;
                PES6_BACK(0x95D254, 0x95CE7C);
                return phaseScan();
            }

            // 0x95CE7C. In team phase 4 with the side flag 0xCB5372 clear, or with action class 2 for 64 ticks or more,
            // the through-pass rating loop follows; otherwise the forward-target scan (0x946810, ids from the team
            // block's second man up) comes first.
            Flow phaseScan()
            {
                r.u64(a0, byteOf(kId));
                PES6_CALL(0x98ED30, 0x95CE7C); // Pes6Match_GetTeamPhase(id)
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 4);
                if (r(v1) == r(v0))
                {
                    r.u64(v1, side());
                    r.s32(v0, kSideFlag);
                    addu(v0, v0, v1);
                    r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                    if (!r(v0))
                        return throughPassRating();
                }
                r.u64(v1, byteOf(kActionClass));
                r.s32(v0, 2);
                if (r(v1) != r(v0))
                    return forwardTargetScan();
                r.u64(v0, halfOf(kActionTimer));
                r.u64(v0, r.s(v0) < 64);
                if (r(v0))
                    return forwardTargetScan();
                return throughPassRating();
            }

            // 0x95D25C
            Flow forwardTargetScan()
            {
                Flow f = candidateRecord(1, 0x95D25C, 0x95D278);
                if (f != Flow::Next)
                    return f;
                r.u64(s0, 0);
                addu(s3, v0, v1);
                f = scanMates(s0, s3, int32_t(kRecordStride), 0x946810, 0x95D2A8, 0x95D2E4, 0x95D2A4);
                if (f == Flow::Found)
                    return passEventAndWin(s3, 0x95D2CC);
                if (f != Flow::Next)
                    return f;
                r.u64(a3, byteOf(kTeam));
                PES6_BACK(0x95D2EC, 0x95CED4);
                return throughPassRating();
            }

            // 0x95CED4. The last chance: odds s0 = the team's tactic byte + (passing rating / 5) (+50 when a roll
            // under 0x962900(p, 1) hits), /10 under the plans 13, 6, 5, 3, 2 of his side; the pass is only tried while
            // somebody is on the ball, the carrier is not in action 2, no kind 3 / 25, a roll under 120 beats s0 and
            // the sector of the aim is within 90 degrees of the aim; then the ten mates are rated (0x9462B0): 2 posts
            // the pass event, 1 a request of kind 3.
            Flow throughPassRating()
            {
                const uint32_t team = byteOf(kTeam), slot = byteOf(kSlot);
                r.u64(a3, team);
                r.s32(a2, kTacticByTeam);
                r.s32(v0, kSquadTable);
                r.u64(a0, slot);
                r.s32(a1, 40);
                r.s32(t0, team * 15);
                r.s32(a3, team * 45);
                r.s32(a2, kTacticByTeam + team * 360);
                r.s32(v1, team * 26880);
                r.u64(s0, g.read<uint8_t>(r.u32(a2)));
                r.u64(v0, g.read<uint8_t>(kSquadTable + team * 26880 + slot * 840 + kSquadRating76));
                r.u64(a0, r(v0) & 0x7F);
                PES6_CALL(0x288670, 0x95CF34); // Pes6Attribute_Rescale(long pass, 40)
                r.s32(v1, 0x66666667);
                mult(v1, v0);
                srl(v1, v0, 31);
                r.u64(v0, c->hi);
                r.s32(a0, 60);
                sra(v0, v0, 1);
                addu(v0, v0, v1);
                addu(s0, s0, v0);
                PES6_CALL(0xBBB8C0, 0x95CF60); // Pes6Random_Below(60)
                r.u64(s3, r(v0));
                r.u64(a0, r(s2));
                r.s32(a1, 1);
                PES6_CALL(0x962900, 0x95CF70); // Pes6Tactic_RowSlotLookup(p, 1)
                r.u64(v0, r(v0) & 0xFF);
                r.u64(at, r.s(s3) < r.s(v0));
                if (r(at))
                    r.s32(s0, r.u32(s0) + 50);

                r.u64(a0, side());
                r.s32(v1, kSidePlan);
                r.s32(v0, 13);
                addu(v1, v1, a0);
                r.u64(v1, g.read<uint8_t>(r.u32(v1)));
                bool cautious = false;
                for (const uint32_t plan : {13u, 6u, 5u, 3u, 2u})
                {
                    r.s32(v0, plan);
                    if (r(v1) == r(v0))
                    {
                        cautious = true;
                        break;
                    }
                }
                if (cautious)
                {
                    r.s32(v0, 0x66666667);
                    mult(v0, s0);
                    srl(v1, s0, 31);
                    r.u64(v0, c->hi);
                    sra(v0, v0, 2);
                    addu(s0, v0, v1);
                }

                r.s32(v0, 0x590000);
                r.u64(v0, g.read<uint8_t>(kBallOwner));
                if (!r(v0))
                    return leaveNo();
                r.u64(v1, byteOf(kActionClass));
                r.s32(v0, 2);
                if (r(v1) == r(v0))
                    return leaveNo();
                r.u64(a0, r(s2));
                PES6_CALL(0x9630A0, 0x95D024); // Pes6Player_ByteAt16IsKind3Or25
                if (r(v0))
                    return leaveNo();
                r.s32(a0, 120);
                PES6_CALL(0xBBB8C0, 0x95D034); // Pes6Random_Below(120)
                r.u64(at, r.s(v0) < r.s(s0));
                if (!r(at))
                    return leaveNo();
                r.u64(a1, halfOf(kAimHeading));
                r.u64(a0, r(s5));
                PES6_CALL(0x9B3070, 0x95D04C); // Pes6Heading_Distance(sector heading, aim)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 16385);
                if (!r(at))
                    return leaveNo();

                Flow f = candidateRecord(1, 0x95D064, 0x95D080);
                if (f != Flow::Next)
                    return f;
                r.u64(s0, 0);
                addu(s3, v0, v1);
                for (;;)
                {
                    r.u64(a0, r(s2));
                    r.u64(a1, r(s3));
                    r.u64(a2, r(s1));
                    PES6_CALL(0x9462B0, 0x95D0B4); // Pes6Ai_ThroughPassReceiverRating(p, mate, halved)
                    r.u64(v1, r(v0) & 0xFF);
                    r.s32(v0, 2);
                    if (r(v1) == r(v0))
                    {
                        r.u64(a1, g.read<uint8_t>(r.u32(s3)));
                        r.u64(a0, r(s2));
                        r.s32(a2, 80);
                        r.u64(a3, 0);
                        PES6_CALL(0x961C80, 0x95D108); // Pes6Player_SetPendingEvent(p, mate id, 80, 0)
                        return leaveWith(1);
                    }
                    r.s32(v0, 1);
                    if (r(v1) == r(v0))
                    {
                        r.u64(a2, g.read<uint8_t>(r.u32(s3)));
                        r.u64(a0, r(s2));
                        r.s32(a1, 3);
                        PES6_CALL(0xC04830, 0x95D0F0); // Pes6Match_FindOrAddEventRecord(p, 3, mate id)
                        return leaveWith(1);
                    }
                    r.s32(v0, r.u32(s0) + 1);
                    r.u64(s0, r(v0) & 0xFFFF);
                    r.u64(v0, r.s(s0) < 10);
                    r.s32(s3, r.u32(s3) + kRecordStride);
                    if (!r(v0))
                        return leaveNo();
                    PES6_BACK(0x95D124, 0x95D0AC);
                }
            }

            Flow run()
            {
                r.u64(s4, 0);
                r.u64(s2, r(a0));
                r.u64(s1, r(a1));
                Flow f = queuedRequestGate();
                if (f != Flow::Next) return f;
                f = sideAndQueueGate();
                if (f != Flow::Next) return f;
                f = phaseGate();
                if (f != Flow::Next) return f;
                f = ownerAndPlanGate();
                if (f != Flow::Next) return f;
                f = opposingFirstManLane();
                if (f != Flow::Next) return f;
                f = coneAndBallGates();
                if (f != Flow::Next) return f;
                f = actionAndOfferGates();
                if (f != Flow::Next) return f;
                f = baseOdds();
                if (f != Flow::Next) return f;
                return nearScan();
            }
        };

        // 0x95C5E0.
        Result carrierTryPassToMate(Guest &g)
        {
            // the odds table is read at run time; an entry that is not one of the original's five labels is declined
            // before anything is touched
            for (uint32_t i = 0; i < 6; ++i)
            {
                const uint32_t target = g.read<uint32_t>(kPhaseOddsTable + 4 * i);
                if (target != 0x95CAF0 && target != 0x95CAF8 && target != 0x95CB1C && target != 0x95CB34 && target != 0x95CB50)
                    return Result::Declined;
            }
            Frame frame{g, 112, 96, 6};
            if (!frame.enter())
                return Result::Declined;
            TryPassTick tick(g);
            if (tick.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0x95D310);
        }
    }

    void addAtoms3Rewrites()
    {
        auto at3x = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns) {
            Rewrite r{.name = name, .group = "at3x", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        };
        at3x("Pes6Ai_CarrierShouldPassToMate", 0x9458A0, carrierShouldPassToMate, 1u << v0);
        at3x("Pes6Ai_CarrierTryPassToMate", 0x95C5E0, carrierTryPassToMate, 1u << v0);
    }
}
