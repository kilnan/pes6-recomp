// Three small decisions of the ball carrier's tick (match overlay), rewritten readable, group "at2x":
//   0x957D00 Pes6Ai_PickPassTargetFromTeamWishes   the team-mate the carrier has in mind as the receiver
//   0x950B20 Pes6Ai_CarrierPickFlankCarryTable     which wing the carrier runs up (the flank carry table 0 or 1)
//   0x949D10 Pes6Ai_CarrierShouldKickAway          "get rid of it now"
// The carrier's tick 0x957640 calls the first two every tick (plan +0x1E0 follows), the plan handlers call the third.
//
// How they are written: as game_plan2.cpp / game_planpick.cpp. The decision is written as named steps with the gates
// commented in football terms; every guest call goes through the function table at its own original call site
// (PES6_CALL), every taken backward branch of the original (including the unconditional `b` to an earlier address) is a
// PES6_BACK with the original resume label, the frame and the callee-saved registers are the original's at every call.
// All registers the original leaves (scratch ones with their 128-bit upper halves untouched, HI/LO, f0-f20, the FPU
// accumulator, FCR31) are reproduced by the instruction-named Cpu helpers below, "footprint" lines.
// Metres = value / 256, degrees = value * 360 / 65536, headings are u16 (0x10000 = a full turn).
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include "ps2_runtime_macros.h"

#include <cstring>

namespace pes6::rewrite
{
    namespace
    {
        enum : int
        {
            at = 1, v0 = 2, v1 = 3, a0 = 4, a1 = 5, a2 = 6, a3 = 7, t0 = 8, s0 = 16, s1 = 17, s2 = 18, s3 = 19, s4 = 20,
            s5 = 21, s6 = 22, spr = 29, ra = 31
        };

        // The register effects of the instructions as the recompiled code writes them (low 64 bits; the upper halves
        // stay), named after the instructions.
        struct Cpu
        {
            Guest &g;
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            int64_t s64(int r) const { return GPR_S64(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            uint32_t lbu(int r, uint32_t a)
            {
                const uint8_t v = g.read<uint8_t>(a);
                SET_GPR_ZE32(c, r, v);
                return v;
            }
            uint32_t lhu(int r, uint32_t a)
            {
                const uint16_t v = g.read<uint16_t>(a);
                SET_GPR_ZE32(c, r, v);
                return v;
            }
            void lh(int r, uint32_t a) { s32(r, uint32_t(int32_t(int16_t(g.read<uint16_t>(a))))); }
            uint32_t lw(int r, uint32_t a)
            {
                const uint32_t v = g.read<uint32_t>(a);
                s32(r, v);
                return v;
            }
            void sb(uint32_t a, int r) { g.write<uint8_t>(a, uint8_t(u32(r))); }
            void sw(uint32_t a, int r) { g.write<uint32_t>(a, u32(r)); }
            void lwc1(int f, uint32_t a) { c->f[f] = g.read<float>(a); }
            void swc1(uint32_t a, int f) { g.write<float>(a, c->f[f]); }
            void li(int r, int32_t v) { s32(r, uint32_t(v)); }
            void lui(int r, uint32_t imm) { s32(r, imm << 16); }
            void move(int r, int s) { u64(r, (*this)(s)); }
            void addiu(int r, int s, int32_t imm) { s32(r, u32(s) + uint32_t(imm)); }
            void addu(int r, int a, int b) { s32(r, u32(a) + u32(b)); }
            void subu(int r, int a, int b) { s32(r, u32(a) - u32(b)); }
            void sll(int r, int s, int n) { s32(r, u32(s) << n); }
            void srl(int r, int s, int n) { s32(r, u32(s) >> n); }
            void sra(int r, int s, int n) { s32(r, uint32_t(int32_t(u32(s)) >> n)); }
            void andi(int r, int s, uint16_t m) { u64(r, (*this)(s) & m); }
            void xori(int r, int s, uint16_t m) { u64(r, (*this)(s) ^ m); }
            void or_(int r, int a, int b) { u64(r, (*this)(a) | (*this)(b)); }
            void slti(int r, int s, int32_t imm) { u64(r, s64(s) < int64_t(imm) ? 1u : 0u); }
            void slt(int r, int a, int b) { u64(r, s64(a) < s64(b) ? 1u : 0u); }
            void sltu(int r, int a, int b) { u64(r, (*this)(a) < (*this)(b) ? 1u : 0u); }
            // div rs, rt (HI, LO as the recompiled code leaves them)
            void div(int rs, int rt)
            {
                const int32_t dividend = int32_t(u32(rs)), divisor = int32_t(u32(rt));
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
            void divu(int rs, int rt)
            {
                const uint32_t dividend = u32(rs), divisor = u32(rt);
                if (divisor != 0)
                {
                    c->lo = uint64_t(int64_t(int32_t(dividend / divisor)));
                    c->hi = uint64_t(int64_t(int32_t(dividend % divisor)));
                }
                else
                {
                    c->lo = ~uint64_t(0);
                    c->hi = uint64_t(int64_t(int32_t(dividend)));
                }
            }
            // mult rd, rs, rt (rd = 0: the two-operand form, HI/LO only)
            void mult(int rd, int rs, int rt)
            {
                const int64_t p = int64_t(int32_t(u32(rs))) * int64_t(int32_t(u32(rt)));
                c->lo = uint64_t(int64_t(int32_t(p)));
                c->hi = uint64_t(int64_t(int32_t(p >> 32)));
                if (rd != 0)
                    s32(rd, uint32_t(int32_t(p)));
            }
            void mfhi(int r) { u64(r, c->hi); }
            void fbits(int f, uint32_t b) { std::memcpy(&c->f[f], &b, 4); }
            void mtc1(int f, int r) { fbits(f, u32(r)); }
            void cvtsw(int fd, int fs)
            {
                int32_t t;
                std::memcpy(&t, &c->f[fs], 4);
                c->f[fd] = FPU_CVT_S_W(t);
            }
            void cvtws(int fd, int fs)
            {
                const int32_t t = FPU_CVT_W_S(c->f[fs]);
                std::memcpy(&c->f[fd], &t, 4);
            }
            void mfc1(int r, int f)
            {
                uint32_t b;
                std::memcpy(&b, &c->f[f], 4);
                s32(r, b);
            }
            void abs(int fd, int fs) { c->f[fd] = FPU_ABS_S(c->f[fs]); }
            void add(int fd, int a, int b) { c->f[fd] = FPU_ADD_S(c->f[a], c->f[b]); }
            void sub(int fd, int a, int b) { c->f[fd] = FPU_SUB_S(c->f[a], c->f[b]); }
            void mul(int fd, int a, int b) { c->f[fd] = FPU_MUL_S(c->f[a], c->f[b]); }
            void adda(int a, int b) { c->f_acc = FPU_ADD_S(c->f[a], c->f[b]); }
            void mula(int a, int b) { c->f_acc = FPU_MUL_S(c->f[a], c->f[b]); }
            void madd(int fd, int a, int b) { c->f[fd] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[a], c->f[b])); }
            void msub(int fd, int a, int b) { c->f[fd] = FPU_SUB_S(c->f_acc, FPU_MUL_S(c->f[a], c->f[b])); }
            void fcc(bool v) { c->fcr31 = v ? (c->fcr31 | 0x800000u) : (c->fcr31 & ~0x800000u); }
            bool clt(int a, int b)
            {
                const bool v = FPU_C_OLT_S(c->f[a], c->f[b]);
                fcc(v);
                return v;
            }
            bool cle(int a, int b)
            {
                const bool v = FPU_C_OLE_S(c->f[a], c->f[b]);
                fcc(v);
                return v;
            }
            // lui + ori building a float constant in a register, then mtc1 into f (the register keeps the constant)
            void fconst(int f, int r, uint32_t bits)
            {
                s32(r, bits);
                fbits(f, bits);
            }

            // The game's squad-table address arithmetic: row = 0x592980 + 26880 * team, the byte at
            // row + 840 * slot + offset (an attribute 0..99). Leaves what the code before the call to the rescale
            // 0x288670 leaves: a0 = byte & 0x7F, a1 = the rescale base, a2 = 105 * team, v0 = byte, v1 = row.
            void squadByte(uint32_t player, uint32_t offset, int32_t rescaleBase)
            {
                const uint32_t team = g.read<uint8_t>(player + 0x12), slot = g.read<uint8_t>(player + 0x11);
                const uint32_t row = 0x592980u + 26880u * team;
                const uint32_t value = g.read<uint8_t>(row + 840u * slot + offset);
                s32(a2, 105u * team);
                s32(v1, row);
                u64(v0, value);
                u64(a0, value & 0x7F);
                li(a1, rescaleBase);
            }
        };

        // sd ra / sq s-registers / swc1 f20 below sp: the 128-bit s registers sit under ra, f20 at +0.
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

            void restoreAndReturn(uint32_t jrPc) const
            {
                auto *c = g.ctx();
                const uint32_t sp = g.sp();
                SET_GPR_U64(c, ra, g.read<uint64_t>(sp + raOffset));
                for (int i = floats - 1; i >= 0; --i)
                    c->f[20 + i] = g.read<float>(sp + 4 * i);
                for (int i = saved - 1; i >= 0; --i)
                    SET_GPR_VEC(c, s0 + i, g.read<__m128i>(sp + raOffset - 16 * (saved - i)));
                SET_GPR_S32(c, spr, int32_t(sp + size));
                c->branch_pc = jrPc;
                c->in_delay_slot = false;
                g.ret();
            }
        };

        // Where a decision is: still going, stopped at a scheduler checkpoint (the original resumes), or finished.
        enum class Flow { Next, Stopped, Finished };

#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call((target), (site))) return Flow::Stopped; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Flow::Stopped; } while (0)

        // ---- callees (names from docs/function_names.tsv) ---------------------------------------------------------
        constexpr uint32_t fnFirstIdOfTeam = 0xAFBAB0;      // Pes6Util_ByteBelowTwelveGivesOne: 1 or 12, the team's first man
        constexpr uint32_t fnIsOnPitch = 0xBDB8B0;          // Pes6Player_IsOnPitch
        constexpr uint32_t fnRandomBelow = 0xBBB8C0;        // Pes6Random_Below(n)
        constexpr uint32_t fnConeClear = 0x952420;          // Pes6Ai_IsConeClear(p, heading, width, dist2): 1 = clear
        constexpr uint32_t fnSqrtScaled = 0x9631C0;         // Pes6Math_SqrtOfScaledQuotientMinusQuotient(d, 8000, w)
        constexpr uint32_t fnPostPassRequest = 0xC04830;    // Pes6Match_FindOrAddEventRecord(p, type, receiver)
        constexpr uint32_t fnSqrt = 0x1CD9E0;               // sqrt (f12 -> f0)
        constexpr uint32_t fnHeadingDistance = 0x9B3070;    // Pes6Heading_Distance(a, b)
        constexpr uint32_t fnRescale = 0x288670;            // rating above 40 rescaled
        constexpr uint32_t fnFramesToTicks = 0x2AE670;      // frames -> ticks (not random)
        constexpr uint32_t fnSetCarryTables = 0x953060;     // Pes6Ai_SetCarryTables(table): the flank carry table 0 / 1
        constexpr uint32_t fnPlayInAttackingHalf = 0x98F530; // Pes6Ai_IsPlayMidpointInAttackingHalf
        constexpr uint32_t fnPlayBeyondMidAttackLine = 0x98F410; // Pes6Ai_IsPlayBeyondMidAttackLine
        constexpr uint32_t fnTeamPhase = 0x98ED30;          // Pes6Match_GetTeamPhase(id)
        constexpr uint32_t fnCarrierPressed = 0x905270;     // (p): the carrier is covered / pressed (unnamed)
        constexpr uint32_t fnDribbleLevel = 0x962BC0;       // Pes6Player_DribbleLevel(p)
        constexpr uint32_t fnMinIndexedWordBelow = 0x9909D0; // Pes6Ai_MinIndexedWordBelow(p, limit)
        constexpr uint32_t fnCountMatesInCone = 0x990590;   // Pes6Ai_CountMatesInCone(p, heading, width, dist2, mode)
        constexpr uint32_t fnPitchZoneB = 0x98F6C0;         // Pes6Player_TestPitchZoneB

        // ---- data (addresses are written out where they are used: 0x58E5B0 player records of 576 bytes, 0x5A2164 tactic
        // percentages of 360 bytes per team, 0x592980 squad table, 0xCB5382 the play phase, 0xCB5360 the side's deadline word,
        // 0xCB5372 the side's flank flag, 0xCB5386 the side's stored carry heading, 0x591E90 the goal line x per side) -----
        constexpr uint32_t kRecordStride = 576;
        constexpr uint32_t kHandlerTable = 0xC9A390;        // 4 words: the check handler of each wish level 0..3

        // player record fields
        constexpr uint32_t kId = 0x00, kRole = 0x10, kSlot = 0x11, kTeam = 0x12, kSide = 0x13, kGoalDir = 0x14,
                           kClass = 0x16, kBodyHeading = 0x26, kAimHeading = 0x2A, kPosX = 0xE0, kPosZ = 0xE8,
                           kVelX = 0xF0, kBearingTo = 0x128, kDist2To = 0x158, kPlan = 0x1E0, kReceiver = 0x1E8,
                           kWish = 0x218, kWishAccepted = 0x219, kReceiverId = 0x21A, kCooldown = 0x21B,
                           kLastWish = 0x21C, kLastCandidate = 0x21D, kHysteresis = 0x21E;
        constexpr uint32_t kSpeedWord = 0x11C;              // u32 (unsigned): how fast the pressure comes

        // ==============================================================================================================
        // 0x957D00 Pes6Ai_PickPassTargetFromTeamWishes(carrier)
        //
        // Every team-mate record has a "wants the ball" level 0..3 in +0x218. Each tick (but not in plans 10 and 14):
        //   1. a cooldown of 10 ticks (+0x21B) after a receiver was accepted keeps the choice;
        //   2. the eleven records of his team are scanned (the team's first man from 0xAFBAB0, records on the pitch);
        //      the highest level wins, ties are drawn at random;
        //   3. a drawn mate that is the carrier himself, or while the hysteresis counter (+0x21E) is running and the
        //      level has not risen (it is re-evaluated after at most 3 ticks), changes nothing;
        //   4. the check handler of the level (table 0xC9A390, p and the mate) may refuse: the choice is remembered
        //      (+0x21C level, +0x21D mate, counter 1);
        //   5. when it accepts, the receiver is stored (+0x1E8, +0x219 level, +0x21A id, cooldown 1) and a pass
        //      request is posted (0xC04830, type 0..3): type 0 / 1 = to the feet (1 = a mate who has room), 2 / 3 =
        //      into space; chosen from the distance to him (36 m), whether the cone to him is clear, and whether the
        //      mate outruns the distance left to the goal line he attacks within the flight time.
        // ==============================================================================================================
        struct PassTargetPicker
        {
            Guest &g;
            R5900Context *c;
            Cpu R;
            explicit PassTargetPicker(Guest &guest) : g(guest), c(guest.ctx()), R{guest, guest.ctx()} {}

            uint32_t sp() const { return R.u32(spr); }
            uint32_t player() const { return R.u32(s5); }

            // The pass request tail: the flight time of the ball over distance s0 plus 30 ticks, times what the mate
            // runs towards the goal line he attacks, against the distance left to it (f20).
            struct Lead
            {
                int32_t window;                        // the third argument of 0x9631C0 (96 near, 32 far)
                uint32_t sqrtSite;                     // the call site of 0x9631C0
                uint32_t typeIfAhead, typeIfNot;       // the pass request types
                uint32_t siteIfAhead, siteIfNot;       // the call sites of 0xC04830
                uint32_t backIfAhead, backIfNot;       // the backward branches to the common exit
            };

            Flow passRequestByLead(const Lead &L)
            {
                R.move(a0, s0);
                R.li(a1, 8000);
                R.li(a2, L.window);
                PES6_CALL(fnSqrtScaled, L.sqrtSite);
                R.addiu(v0, v0, 30);
                R.lh(v1, R.u32(s2) + kGoalDir);
                R.mtc1(0, v0);
                R.lui(v0, 0x43c0); // 384.0
                R.mtc1(2, v0);
                R.cvtsw(0, 0);
                R.lui(v0, 0x59);
                R.lwc1(1, R.u32(v0) + 7148); // K
                R.mtc1(3, v1);
                R.cvtsw(3, 3);
                c->f[1] = g.fdiv(c->f[2], c->f[1]); // 384 / K
                R.lwc1(2, R.u32(s2) + kVelX);
                R.mul(2, 3, 2);   // his speed along the attack direction
                R.sub(1, 2, 1);   // minus 384 / K
                R.mul(0, 0, 1);   // times the flight time: what he gains
                const bool outrunsTheLine = R.clt(20, 0);
                R.lbu(a2, R.u32(s2) + kId);
                R.move(a0, s5);
                if (outrunsTheLine)
                {
                    R.li(a1, int32_t(L.typeIfAhead));
                    PES6_CALL(fnPostPassRequest, L.siteIfAhead);
                    PES6_BACK(L.backIfAhead, 0x957F68);
                }
                else
                {
                    R.li(a1, int32_t(L.typeIfNot));
                    PES6_CALL(fnPostPassRequest, L.siteIfNot);
                    PES6_BACK(L.backIfNot, 0x957F68);
                }
                return Flow::Finished;
            }

            // The receiver is accepted: remember him, start the cooldown, measure and post the request.
            Flow acceptReceiver()
            {
                const uint32_t p = player();
                R.sb(p + kWishAccepted, s0);
                R.lui(v1, 0x59);
                R.li(v0, 1);
                R.sb(p + kReceiverId, s1);
                R.sb(p + kCooldown, v0);
                R.addiu(v1, v1, 7824); // 0x591E90
                R.lh(a1, R.u32(s2) + kGoalDir);
                R.lwc1(1, R.u32(s2) + kPosX);
                R.lbu(a0, R.u32(s2) + kSide);
                R.lbu(v0, R.u32(s2) + kId);
                R.mtc1(0, a1);
                R.xori(a0, a0, 1);
                R.cvtsw(2, 0);
                R.sll(a0, a0, 2);
                R.addu(v1, v1, a0);
                R.sll(v0, v0, 2);
                R.addu(v0, v0, s5);
                R.lw(s3, R.u32(v0) + kDist2To);   // squared distance to the receiver
                R.lwc1(0, R.u32(v1));             // x of the goal line the receiver's opponents defend
                R.mula(2, 0);
                R.msub(20, 2, 1);                 // f20 = dir * (goal line x - receiver x): the distance left
                // the distance in game units: sqrt of the unsigned squared distance (halved with the low bit kept
                // when it does not fit a signed int, then doubled back as a float)
                if (R.s64(s3) >= 0)
                {
                    R.mtc1(0, s3);
                    R.cvtsw(12, 0);
                }
                else
                {
                    R.srl(v1, s3, 1);
                    R.andi(v0, s3, 1);
                    R.or_(v1, v1, v0);
                    R.mtc1(0, v1);
                    R.cvtsw(12, 0);
                    R.add(12, 12, 12);
                }
                PES6_CALL(fnSqrt, 0x958064);
                R.cvtws(0, 0);
                R.lbu(v0, R.u32(s2) + kId);
                R.lui(at, 0x510);   // (36 m)^2 = 0x5100000 / 65536 ... in game units squared
                R.sltu(at, s3, at);
                R.mfc1(s0, 0);      // s0 = the distance
                R.sw(p + kReceiver, v0);
                if (R(at) == 0)
                    return farRequest();
                // within 36 m: is the cone to him clear?
                R.andi(v0, s1, 0xFF);
                R.move(a3, s3);
                R.sll(v0, v0, 1);
                R.move(a0, s5);
                R.addu(v0, v0, s5);
                R.lhu(a1, R.u32(v0) + kBearingTo);
                R.li(a2, 2048); // an 11.25 degree cone towards him, as far as he is
                PES6_CALL(fnConeClear, 0x9580A0);
                if (R(v0) == 0)
                    return farRequest(); // an opponent in the cone: into space
                const Lead near{96, 0x9580B8, 1, 0, 0x958114, 0x95812C, 0x95811C, 0x958134};
                return passRequestByLead(near);
            }

            Flow farRequest()
            {
                const Lead far{32, 0x958144, 2, 3, 0x9581A0, 0x9581B8, 0x9581A8, 0x9581C0};
                return passRequestByLead(far);
            }

            // 957F28: the check handler of the best level (the four words copied into the frame at +144), p and the
            // drawn mate; it accepts (v0 != 0) or not
            Flow askHandler()
            {
                R.andi(v1, s0, 0xFF);
                R.sll(v1, v1, 2);
                R.addu(v1, v1, spr);
                R.lw(v1, R.u32(v1) + 144);
                R.li(a0, 0);
                if (R(v1) != 0)
                {
                    R.move(a0, s5);
                    R.move(a1, s2);
                    PES6_CALL(R.u32(v1), 0x957F44); // jalr v1 (the handler of the level)
                    R.move(a0, v0);
                }
                if (R(a0) != 0)
                    return acceptReceiver();
                // refused: remember the level and the mate, the hysteresis counter starts at 1
                const uint32_t p = player();
                R.sb(p + kLastWish, s0);
                R.li(v1, 1);
                R.sb(p + kLastCandidate, s1);
                R.sb(p + kHysteresis, v1);
                return Flow::Finished;
            }

            // The hysteresis: a counter (+0x21E) counts the ticks since the last refusal; a higher level than last
            // time, or the third tick, resets it and the mate is asked again; ticks 1 and 2 leave it as it is.
            Flow hysteresis()
            {
                const uint32_t p = player();
                R.addiu(v1, v1, 1);
                R.sb(p + kHysteresis, v1);
                R.lbu(v1, p + kLastWish);
                R.slt(v1, v1, s3);
                if (R(v1) != 0)
                {
                    R.sb(p + kHysteresis, 0);
                    PES6_BACK(0x957FD4, 0x957FB0);
                }
                R.lbu(v1, p + kHysteresis);
                R.slti(at, v1, 3);
                if (R(at) == 0)
                {
                    R.sb(p + kHysteresis, 0);
                    PES6_BACK(0x957FDC, 0x957FC0);
                }
                R.lbu(v1, p + kHysteresis);
                if (R(v1) == 0)
                {
                    PES6_BACK(0x957FC4, 0x957F28);
                    return Flow::Next;
                }
                return Flow::Finished; // still waiting: keep the last choice
            }

            // The random draw among the mates that share the highest level (s3 = the level; a0 = how many).
            Flow drawCandidate()
            {
                const uint32_t p = player();
                PES6_CALL(fnRandomBelow, 0x957EC4);
                R.sll(a0, v0, 2);
                R.lbu(v1, p + kId);
                R.addu(a0, a0, spr);
                R.lbu(s1, R.u32(a0) + 160);
                if (R(s1) == R(v1))
                    return Flow::Finished; // he drew himself
                R.li(v1, 255);
                if (R(s1) == R(v1))
                    R.li(a1, 1);
                else
                {
                    R.li(v1, 23);
                    R.div(s1, v1);
                    R.mfhi(a1);
                }
                // the record of the drawn mate (id % 23, 255 counts as 1)
                R.sll(v1, a1, 3);
                R.lui(a0, 0x59);
                R.addu(a1, v1, a1);
                R.addiu(a0, a0, -6736);
                R.lbu(v1, p + kHysteresis);
                R.sll(a1, a1, 6);
                R.addu(s2, a0, a1);
                if (R(v1) != 0)
                {
                    Flow f = hysteresis();
                    if (f != Flow::Next)
                        return f;
                }
                return askHandler();
            }

            // The ids of the mates at the highest level go into the list at sp+160 (ids copied from sp+208).
            Flow listTopWishers()
            {
                R.li(a0, 0);
                R.li(v1, 0);
                R.addiu(a1, spr, 160);
                R.andi(s3, s0, 0xFF);
                for (;;)
                {
                    R.lw(v0, R.u32(s2));
                    if (R(s3) == R(v0))
                    {
                        R.lw(v0, R.u32(s1));
                        R.addiu(a0, a0, 1);
                        R.sw(R.u32(a1), v0);
                        R.addiu(a1, a1, 4);
                        PES6_BACK(0x957F84, 0x957EB0);
                    }
                    R.addiu(v1, v1, 1);
                    R.slti(v0, v1, 11);
                    R.addiu(s2, s2, 4);
                    R.addiu(s1, s1, 4);
                    if (R(v0) == 0)
                        break;
                    PES6_BACK(0x957EBC, 0x957EA0);
                }
                return drawCandidate();
            }

            // The highest wish level of the eleven (s0).
            Flow highestWish()
            {
                R.li(s0, 0);
                R.li(a0, 0);
                R.move(a1, s2);
                for (;;)
                {
                    R.lw(v1, R.u32(a1));
                    R.andi(v0, s0, 0xFF);
                    R.slt(at, v0, v1);
                    if (R(at) != 0)
                        R.andi(s0, v1, 0xFF);
                    R.addiu(a0, a0, 1);
                    R.slti(v0, a0, 11);
                    R.addiu(a1, a1, 4);
                    if (R(v0) == 0)
                        break;
                    PES6_BACK(0x957E88, 0x957E64);
                }
                return listTopWishers();
            }

            // The eleven records of the team: wish level to sp+256[i], id to sp+208[i]; 0 for a record off the pitch.
            Flow collectWishes()
            {
                for (;;)
                {
                    R.move(a0, s4);
                    PES6_CALL(fnIsOnPitch, 0x957E1C);
                    if (R(v0) == 0)
                    {
                        R.sw(R.u32(s0), 0);
                        PES6_BACK(0x957F70, 0x957E40);
                    }
                    else
                    {
                        R.lbu(v1, R.u32(s4) + kWish);
                        R.lbu(v0, R.u32(s4) + kId);
                        R.sw(R.u32(s0), v1);
                        R.sw(R.u32(s6), v0);
                    }
                    R.addiu(s3, s3, 1);
                    R.slti(v0, s3, 11);
                    R.addiu(s0, s0, 4);
                    R.addiu(s6, s6, 4);
                    R.addiu(s4, s4, int32_t(kRecordStride));
                    if (R(v0) == 0)
                        break;
                    PES6_BACK(0x957E50, 0x957E1C);
                }
                return highestWish();
            }

            // His own team's first record: 0xAFBAB0 gives 1 or 12 (255 would count as 1), index = id % 23.
            Flow findTeamStart()
            {
                const uint32_t p = player();
                R.lbu(a0, p + kId);
                PES6_CALL(fnFirstIdOfTeam, 0x957DB4);
                R.andi(v1, v0, 0xFF);
                R.li(v0, 255);
                if (R(v1) == R(v0))
                    R.li(a0, 1);
                else
                {
                    R.lbu(a0, p + kId);
                    PES6_CALL(fnFirstIdOfTeam, 0x957DCC);
                    R.andi(v1, v0, 0xFF);
                    R.li(v0, 23);
                    R.div(v1, v0);
                    R.mfhi(a0);
                }
                R.sll(v1, a0, 3);
                R.lui(v0, 0x59);
                R.addu(v1, v1, a0);
                R.addiu(s2, spr, 256);  // the wish levels
                R.addiu(s1, spr, 208);  // the ids
                R.addiu(v0, v0, -6736);
                R.sll(v1, v1, 6);
                R.li(s3, 0);
                R.addu(s4, v0, v1);
                R.move(s0, s2);
                R.move(s6, s1);
                return collectWishes();
            }

            // The cooldown: 1..10 ticks after an accepted receiver the choice is kept (the counter counts up, a
            // value of 11 resets it and the scan runs again at once).
            Flow cooldown()
            {
                const uint32_t p = player();
                R.lbu(v1, p + kCooldown);
                if (R(v1) == 0)
                    return Flow::Next;
                R.addiu(v1, v1, 1);
                R.sb(p + kCooldown, v1);
                R.lbu(v1, p + kCooldown);
                R.slti(at, v1, 11);
                if (R(at) == 0)
                {
                    R.sb(p + kCooldown, 0);
                    PES6_BACK(0x957DAC, 0x957D98);
                }
                R.lbu(v1, p + kCooldown);
                if (R(v1) == 0)
                    return Flow::Next;
                return Flow::Finished;
            }

            Flow run()
            {
                // the four check handlers of the levels are copied into the frame (sp+144..159)
                const uint32_t frameSp = sp();
                R.lui(v1, 0xCA);
                R.move(s5, a0);
                R.lwc1(3, kHandlerTable + 0);
                R.lw(a0, R.u32(a0) + kPlan);
                R.lui(v1, 0xCA);
                R.lwc1(2, kHandlerTable + 4);
                R.swc1(frameSp + 144, 3);
                R.lui(v1, 0xCA);
                R.lwc1(1, kHandlerTable + 8);
                R.swc1(frameSp + 148, 2);
                R.lui(v1, 0xCA);
                R.lwc1(0, kHandlerTable + 12);
                R.swc1(frameSp + 152, 1);
                R.li(v1, 10);
                R.swc1(frameSp + 156, 0);
                if (R(a0) == R(v1))
                    return Flow::Finished; // plan 10: nothing to pick
                R.li(v1, 14);
                if (R(a0) == R(v1))
                    return Flow::Finished; // plan 14
                Flow f = cooldown();
                if (f != Flow::Next)
                    return f;
                return findTeamStart();
            }
        };

        Result pickPassTargetFromTeamWishes(Guest &g)
        {
            Frame frame{g, 304, 128, 7, 1};
            if (!frame.enter())
                return Result::Declined;
            PassTargetPicker picker(g);
            if (picker.run() == Flow::Stopped)
                return Result::Resumed;
            frame.restoreAndReturn(0x9581EC);
            return Result::Done;
        }


        // ==============================================================================================================
        // 0x950B20 Pes6Ai_CarrierPickFlankCarryTable(carrier, mode)
        //
        // Chooses which of the two flank carry tables the carrier runs by (0x953060 loads table 0 or 1 for his side).
        //   mode 2     by the half of the pitch he stands in: z <= 0 -> table 1, else table 0; nothing else.
        //   mode 0     (every carrier tick) is re-decided only when the frame counter is a multiple of
        //              ticks(180 + 2 * (99 - skill) - 20 * phase - penalty) frames; skill = squad byte +0x74 rescaled,
        //              phase = the play phase 0..5, penalty = 50 when he faces a touchline (body within 22.5 degrees of
        //              0x4000 or 0xC000) and the cone that way is blocked (28 degrees, 16 m). Otherwise it returns.
        //   mode 1     and a due mode 0 go on, first one rule that applies wins:
        //   1. play in the attacking half (0x98F530), a dice 1 in (dribble rating / 5) and phase above 0: left of
        //      +22.1 m and facing within 45 degrees of 0x4000 -> table 1; right of -22.1 m and facing within 45 degrees
        //      of 0xC000 -> table 0 (the wing he is running towards);
        //   2. play not beyond the mid-attack line (0x98F410 = 0) and the team's three tactic percentages A, B, C
        //      (bytes at 0x5A2164 + 360 * team) not all zero: one dice over A + B + C and, within 9.2 m of the centre
        //      line: below A -> table (side == 0), below A + B -> table (side != 0), else nothing here;
        //   3. a covered carrier (0x905270) looks at ten mates (his team after the first man) that are on the pitch,
        //      not more than 8 m behind him in the attack direction, within 16.2 m of the centre line; the first
        //      one found decides: his bearing within 90 degrees of 0x4000 -> table 0, otherwise table 1;
        //   4. nobody found: a 1 in 32 dice lets the rest run; the spread (4096, 4096, 3072, 2048, else 1536 by the
        //      team phase) and, more than 9.2 m off the centre line, the wide-pitch rule: a cone of that spread (range
        //      s0, then half of it) towards the touchline he is beyond; a clear cone loads the table of that wing.
        // ==============================================================================================================
        struct FlankPicker
        {
            Guest &g;
            R5900Context *c;
            Cpu R;
            explicit FlankPicker(Guest &guest) : g(guest), c(guest.ctx()), R{guest, guest.ctx()} {}

            uint32_t p() const { return R.u32(s3); }

            // mode 2: z <= 0 -> table 1, else table 0
            Flow byHalfOfPitch()
            {
                R.lwc1(1, p() + kPosZ);
                R.fbits(0, 0);
                if (R.cle(1, 0))
                {
                    R.li(a0, 1);
                    PES6_CALL(fnSetCarryTables, 0x950C7C);
                }
                else
                {
                    R.move(a0, 0);
                    PES6_CALL(fnSetCarryTables, 0x950C6C);
                }
                return Flow::Finished;
            }

            // mode 0: is it time to decide again? Next = yes.
            Flow dueGate()
            {
                R.lhu(a0, p() + kBodyHeading);
                R.li(a1, 16384);
                PES6_CALL(fnHeadingDistance, 0x950B60);
                R.andi(v0, v0, 0xFFFF);
                R.slti(at, v0, 4097);
                bool facingTouchline = R(at) != 0;
                if (!facingTouchline)
                {
                    R.lhu(a0, p() + kBodyHeading);
                    R.li(a1, 0xC000);
                    PES6_CALL(fnHeadingDistance, 0x950B7C);
                    R.andi(v0, v0, 0xFFFF);
                    R.slti(at, v0, 4097);
                    facingTouchline = R(at) != 0;
                }
                if (facingTouchline)
                {
                    R.lhu(a1, p() + kBodyHeading);
                    R.move(a0, s3);
                    R.li(a2, 5120);
                    R.lui(a3, 0x40);
                    PES6_CALL(fnConeClear, 0x950BA0);
                    if (R(v0) == 0)
                        R.li(s0, 50); // blocked towards the touchline: decide later
                }
                R.squadByte(p(), 0x74, 30);
                PES6_CALL(fnRescale, 0x950BFC);
                R.lui(v1, 0xCB);
                R.li(a0, 99);
                R.lbu(v1, R.u32(v1) + 21378); // the play phase
                R.subu(v0, a0, v0);
                R.sll(v0, v0, 1);
                R.addiu(a0, v0, 180);
                R.sll(v0, v1, 2);
                R.addu(v0, v0, v1);
                R.sll(v0, v0, 2);
                R.subu(v0, a0, v0);
                R.subu(a0, v0, s0);
                PES6_CALL(fnFramesToTicks, 0x950C2C);
                R.lui(v1, 0x59);
                R.lw(v1, R.u32(v1) + 7620); // the frame counter
                R.divu(v1, v0);
                R.mfhi(v1);
                if (R(v1) != 0)
                    return Flow::Finished; // not due
                return Flow::Next;
            }

            // step 1: the attacking half. Next = go on with the tactic dice.
            Flow wingInAttackingHalf()
            {
                R.move(a0, s3);
                PES6_CALL(fnPlayInAttackingHalf, 0x950C90);
                if (R(v0) == 0)
                    return Flow::Next;
                R.squadByte(p(), 0x72, 40);
                PES6_CALL(fnRescale, 0x950CE8);
                R.s32(v1, 0x66666667);
                R.mult(0, v1, v0);
                R.srl(v1, v0, 31);
                R.mfhi(v0);
                R.sra(v0, v0, 2);
                R.addu(a0, v0, v1); // rating / 5
                PES6_CALL(fnRandomBelow, 0x950D0C);
                if (R(v0) == 0)
                    return Flow::Next;
                R.lui(v0, 0xCB);
                R.lbu(v0, R.u32(v0) + 21378);
                if (R(v0) == 0)
                    return Flow::Next; // phase 0
                R.lwc1(1, p() + kPosZ);
                R.fconst(0, v0, 0x45B0C800); // +22.1 m
                if (R.clt(1, 0))
                {
                    R.lhu(a0, p() + kBodyHeading);
                    R.li(a1, 16384);
                    PES6_CALL(fnHeadingDistance, 0x950EA8);
                    R.andi(v0, v0, 0xFFFF);
                    R.slti(at, v0, 8193);
                    if (R(at) != 0)
                    {
                        R.li(a0, 1);
                        PES6_CALL(fnSetCarryTables, 0x950EC0);
                        return Flow::Finished;
                    }
                    PES6_BACK(0x950EB8, 0x950D4C);
                }
                R.lwc1(1, p() + kPosZ);
                R.fconst(0, v0, 0xC5B0C800); // -22.1 m
                if (R.cle(1, 0))
                    return Flow::Next;
                R.lhu(a0, p() + kBodyHeading);
                R.li(a1, 0xC000);
                PES6_CALL(fnHeadingDistance, 0x950D70);
                R.andi(v0, v0, 0xFFFF);
                R.slti(at, v0, 8193);
                if (R(at) == 0)
                    return Flow::Next;
                R.move(a0, 0);
                PES6_CALL(fnSetCarryTables, 0x950D88);
                return Flow::Finished;
            }

            // step 2: the tactic percentages. Next = nothing chosen.
            Flow tacticDice()
            {
                R.lbu(a3, p() + kTeam);
                R.lui(a1, 0x5A);
                R.lui(v1, 0x5A);
                R.lui(v0, 0x5A);
                R.addiu(a1, a1, 8548);
                R.addiu(v1, v1, 8549);
                R.addiu(v0, v0, 8550);
                R.move(a0, s3);
                R.sll(a2, a3, 4);
                R.subu(a3, a2, a3);
                R.sll(a2, a3, 2);
                R.subu(a2, a2, a3);
                R.sll(a2, a2, 3); // 360 * team
                R.addu(a1, a1, a2);
                R.addu(v1, v1, a2);
                R.lbu(a1, R.u32(a1));
                R.addu(v0, v0, a2);
                R.lbu(v1, R.u32(v1));
                R.lbu(v0, R.u32(v0));
                R.addu(v1, a1, v1);
                R.andi(v1, v1, 0xFFFF);
                R.addu(v0, v1, v0);
                R.andi(s0, v0, 0xFFFF); // A + B + C
                PES6_CALL(fnPlayBeyondMidAttackLine, 0x950DF0);
                if (R(v0) != 0)
                    return Flow::Next;
                R.andi(a0, s0, 0xFFFF);
                if (R(a0) == 0)
                    return Flow::Next;
                PES6_CALL(fnRandomBelow, 0x950E0C);
                R.lbu(a0, p() + kTeam);
                R.andi(a1, v0, 0xFFFF);
                R.lui(v0, 0x5A);
                R.addiu(v0, v0, 8548);
                R.sll(v1, a0, 4);
                R.subu(a0, v1, a0);
                R.sll(v1, a0, 2);
                R.subu(v1, v1, a0);
                R.sll(a0, v1, 3);
                R.addu(v0, v0, a0);
                R.lbu(v1, R.u32(v0)); // A
                R.slt(v0, a1, v1);
                const bool belowA = R(v0) != 0;
                if (!belowA)
                {
                    R.lui(v0, 0x5A);
                    R.addiu(v0, v0, 8549);
                    R.addu(v0, v0, a0);
                    R.lbu(v0, R.u32(v0)); // B
                    R.addu(v0, v1, v0);
                    R.slt(at, a1, v0);
                    if (R(at) == 0)
                        return Flow::Next; // above A + B
                }
                R.lwc1(0, p() + kPosZ);
                R.abs(1, 0);
                R.fconst(0, v0, 0x45128000); // 9.2 m
                if (!R.clt(1, 0))
                    return Flow::Next;
                R.lbu(v0, p() + kSide);
                if (belowA)
                {
                    R.move(a0, v0);
                    R.u64(a0, R(a0) < 1 ? 1u : 0u); // side == 0
                    PES6_CALL(fnSetCarryTables, 0x950EFC);
                }
                else
                {
                    R.sltu(a0, 0, v0); // side != 0
                    PES6_CALL(fnSetCarryTables, 0x950E94);
                }
                return Flow::Finished;
            }

            // The wide-pitch rule: the spread by the team phase, two cones towards the touchline he is beyond.
            Flow widePitchRule()
            {
                R.lwc1(1, p() + kPosZ);
                R.fconst(0, v1, 0x45128000);
                if (!R.cle(1, 0))
                {
                    // beyond +9.2 m: cones towards 0x4000, the spread then half of it
                    R.mult(a3, s0, s0);
                    R.move(a0, s3);
                    R.li(a1, 16384);
                    R.li(a2, 5120);
                    PES6_CALL(fnConeClear, 0x951110);
                    if (R(v0) != 0)
                    {
                        R.move(a0, 0);
                        PES6_CALL(fnSetCarryTables, 0x951120);
                    }
                    R.srl(v0, s0, 1);
                    R.mult(a3, v0, v0);
                    R.move(a0, s3);
                    R.li(a1, 16384);
                    R.li(a2, 7680);
                    PES6_CALL(fnConeClear, 0x951138);
                    if (R(v0) == 0)
                    {
                        PES6_BACK(0x951140, 0x9510DC);
                        R.lwc1(1, p() + kPosZ);
                    }
                    else
                    {
                        R.move(a0, 0);
                        PES6_CALL(fnSetCarryTables, 0x951148);
                        R.lwc1(1, p() + kPosZ);
                        PES6_BACK(0x951150, 0x9510E0);
                    }
                }
                else
                    R.lwc1(1, p() + kPosZ);
                R.fconst(0, v1, 0xC5128000);
                if (!R.clt(1, 0))
                    return Flow::Finished;
                // beyond -9.2 m: cones towards 0xC000
                R.mult(a3, s0, s0);
                R.move(a0, s3);
                R.li(a1, 0xC000);
                R.li(a2, 5120);
                PES6_CALL(fnConeClear, 0x951164);
                if (R(v0) != 0)
                {
                    R.li(a0, 1);
                    PES6_CALL(fnSetCarryTables, 0x951174);
                }
                R.srl(v0, s0, 1);
                R.mult(a3, v0, v0);
                R.move(a0, s3);
                R.li(a1, 0xC000);
                R.li(a2, 7680);
                PES6_CALL(fnConeClear, 0x95118C);
                if (R(v0) == 0)
                    return Flow::Finished;
                R.li(a0, 1);
                PES6_CALL(fnSetCarryTables, 0x95119C);
                PES6_BACK(0x9511A4, 0x9510FC);
                return Flow::Finished;
            }

            // The spread of the cones by the team phase of the carrier, then the wide-pitch rule.
            Flow spreadByPhase()
            {
                R.lbu(a0, p() + kId);
                PES6_CALL(fnTeamPhase, 0x951068);
                R.andi(a0, v0, 0xFF);
                if (R(a0) == 0)
                    R.li(s0, 4096);
                else
                {
                    R.li(v1, 1);
                    if (R(a0) == R(v1))
                        R.li(s0, 4096);
                    else
                    {
                        R.li(v1, 2);
                        if (R(a0) == R(v1))
                            R.li(s0, 3072);
                        else
                        {
                            R.li(v1, 3);
                            if (R(a0) == R(v1))
                                R.li(s0, 2048);
                            else
                                R.li(s0, 1536);
                        }
                    }
                }
                return widePitchRule();
            }

            // step 3: a covered carrier looks at the ten mates after his team's first man.
            Flow mateAheadOfCover()
            {
                R.lbu(a0, p() + kId);
                R.u64(s0, 255);
                PES6_CALL(fnFirstIdOfTeam, 0x950F10);
                R.andi(v1, v0, 0xFF);
                R.li(v0, 255);
                R.addiu(v1, v1, 1);
                if (R(v1) == R(v0))
                    R.li(a0, 1);
                else
                {
                    R.lbu(a0, p() + kId);
                    PES6_CALL(fnFirstIdOfTeam, 0x950F2C);
                    R.andi(v0, v0, 0xFF);
                    R.addiu(a0, v0, 1);
                }
                R.sll(v1, a0, 3);
                R.lui(v0, 0x59);
                R.addu(v1, v1, a0);
                R.addiu(v0, v0, -6736);
                R.sll(v1, v1, 6);
                R.move(s1, 0);
                R.addu(s2, v0, v1);
                for (;;)
                {
                    R.lw(v0, R.u32(s2) + 4);
                    R.lbu(v0, R.u32(v0) + 44);
                    if (R(v0) != 0 && R(s3) != R(s2))
                    {
                        // is this mate not more than 8 m behind him along the attack direction (x * dir)?
                        R.lh(v1, p() + kGoalDir);
                        R.fconst(1, v0, 0x45000000); // 2048 = 8 m
                        R.fbits(0, 0);
                        R.lwc1(3, p() + kPosX);
                        R.adda(0, 1);
                        R.lwc1(2, R.u32(s2) + kPosX);
                        R.mtc1(0, v1);
                        R.cvtsw(0, 0);
                        R.mul(1, 0, 3);
                        R.madd(0, 2, 0);
                        bool take = R.clt(1, 0);
                        if (take)
                        {
                            R.lwc1(0, p() + kPosZ);
                            R.abs(1, 0);
                            R.fconst(0, v0, 0x45814000); // 22.6 m
                            take = R.clt(1, 0);
                        }
                        if (take)
                        {
                            R.move(a0, s3);
                            PES6_CALL(fnCarrierPressed, 0x950FD8);
                            take = R(v0) != 0;
                        }
                        if (take)
                        {
                            R.lbu(v0, R.u32(s2) + kId);
                            R.sll(v0, v0, 1);
                            R.addu(v0, v0, s3);
                            R.lhu(a1, R.u32(v0) + kBearingTo);
                            R.li(a0, 16384);
                            PES6_CALL(fnHeadingDistance, 0x950FF8);
                            R.andi(v0, v0, 0xFFFF);
                            R.slti(at, v0, 16384);
                            if (R(at) == 0)
                                R.u64(s0, 1);
                            else
                                R.move(s0, 0);
                            break;
                        }
                    }
                    R.addiu(s1, s1, 1);
                    R.slti(v0, s1, 10);
                    R.addiu(s2, s2, int32_t(kRecordStride));
                    if (R(v0) == 0)
                        break;
                    PES6_BACK(0x951028, 0x950F60);
                }
                R.andi(v1, s0, 0xFFFF);
                R.li(v0, 255);
                if (R(v1) != R(v0))
                {
                    R.andi(a0, s0, 0xFF);
                    PES6_CALL(fnSetCarryTables, 0x951058);
                    return Flow::Finished;
                }
                R.li(a0, 32);
                PES6_CALL(fnRandomBelow, 0x951040);
                if (R(v0) != 0)
                    return Flow::Finished;
                return spreadByPhase();
            }

            Flow run()
            {
                R.andi(v1, a1, 0xFF);
                R.li(v0, 2);
                R.move(s3, a0);
                R.move(s0, 0);
                if (R(v1) == R(v0))
                    return byHalfOfPitch();
                if (R(v1) == 0)
                {
                    Flow f = dueGate();
                    if (f != Flow::Next)
                        return f;
                }
                Flow f = wingInAttackingHalf();
                if (f != Flow::Next)
                    return f;
                f = tacticDice();
                if (f != Flow::Next)
                    return f;
                return mateAheadOfCover();
            }
        };

        Result carrierPickFlankCarryTable(Guest &g)
        {
            Frame frame{g, 80, 64, 4, 0};
            if (!frame.enter())
                return Result::Declined;
            FlankPicker picker(g);
            if (picker.run() == Flow::Stopped)
                return Result::Resumed;
            frame.restoreAndReturn(0x9511C0);
            return Result::Done;
        }

        // ==============================================================================================================
        // 0x949D10 Pes6Ai_CarrierShouldKickAway(carrier) -> v0 = 1: clear it now, 0 keep it
        //
        // A chain of gates in the order of the original; the cones are 0x952420(p, heading, width, range^2) (1 = clear),
        // "presser within r" is 0x9909D0(p, r^2) (the nearer of the two opposing men the AI tracks is within r), a
        // keeper is id 1 or 12, positions are x along the pitch and z across, 1 m = 256.
        //   keeper only: a blocked 67.5 degree cone of 16 m along his body, or a presser within 8 m, or (aim within 45
        //          degrees of the body) his own id among the two targets 0x591E1A/1B -> 1; else on as an outfielder.
        //   1. dribble level (0x962BC0) below 2 -> 1.
        //   2. s0 = 1 ("room to hold it": a clear 42 degree cone of 10 m along the aim and no presser within 6.25 m).
        //   3. a keeper with the aim within 90 degrees of the body and |x| < 36.1 m -> 1. Then the pressure word
        //      (+0x11C, unsigned) below 881 898 (as float) with the aim more than 135 degrees off the body -> 1.
        //   4. room to hold it -> 0; three or more mates in a 78.75 degree cone of 2 m (0x990590) -> 0.
        //   5. deep in a corner (|x| above 32.1 m and |z| below 11.2 m, a presser within 4 m -> 1; |x| above 36.1 m,
        //      |z| below 26.1 m, aim within 82.5 degrees of the body and a presser within 10 m -> 1); in plan class 14
        //      (|x| above 28.1 m, |z| below 20.1 m) with the body more than 56 degrees off the side's stored carry
        //      heading and the 42 degree cone of 4 m... blocked -> 1.
        //   6. aim within 67.5 degrees of the body, presser within 2 m or the cone (range 0x510000) not clear: his
        //      attack rating / 3 gives a number of ticks (a table below rating 33, else 0x2AE670), plus the byte at
        //      0x591BE4, below the side's deadline word 0xCB5360[side] -> 1; zone B (0x98F6C0) with a presser within
        //      6.25 m -> 1; class 14 within 1 m of the goal line with a presser within 6 m -> 1.
        //   7. aim within 90 degrees of the body, a presser within 4 m, a heading ahead (x * dir < -24.1 m) -> 1;
        //      else: the side's deadline word still ahead of ticks(256), no flank flag (0xCB5372[side]) and not class 2 -> 1,
        //      anything else -> 0.
        // ==============================================================================================================
        struct KickAway
        {
            Guest &g;
            R5900Context *c;
            Cpu R;
            explicit KickAway(Guest &guest) : g(guest), c(guest.ctx()), R{guest, guest.ctx()} {}

            uint32_t p() const { return R.u32(s1); }
            Flow answer(int32_t value)
            {
                R.li(v0, value);
                return Flow::Finished;
            }

            // the keeper's gates (0x949D5C). Next = go on at 0x949D40 as an outfielder.
            Flow keeperGate()
            {
                R.lhu(a1, p() + kBodyHeading);
                R.move(a0, s1);
                R.li(a2, 12288);
                R.lui(a3, 0x100);
                PES6_CALL(fnConeClear, 0x949D68);
                if (R(v0) == 0)
                    return answer(1);
                R.move(a0, s1);
                R.lui(a1, 0x40);
                PES6_CALL(fnMinIndexedWordBelow, 0x949D80);
                if (R(v0) != 0)
                    return answer(1);
                R.lhu(a0, p() + kBodyHeading);
                R.lhu(a1, p() + kAimHeading);
                PES6_CALL(fnHeadingDistance, 0x949D98);
                R.andi(v0, v0, 0xFFFF);
                R.slti(at, v0, 8193);
                if (R(at) == 0)
                {
                    PES6_BACK(0x949DA8, 0x949D40);
                    return Flow::Next;
                }
                R.lbu(v1, p() + kId);
                R.lui(a0, 0x59);
                R.li(a1, 1);
                R.addiu(a0, a0, 7681);
                for (;;)
                {
                    R.lbu(v0, R.u32(a0) + 25); // 0x591E1A, 0x591E1B
                    if (R(v0) == R(v1))
                        return answer(1);
                    R.addiu(a1, a1, 1);
                    R.slti(v0, a1, 3);
                    R.addiu(a0, a0, 1);
                    if (R(v0) == 0)
                        break;
                    PES6_BACK(0x949DD8, 0x949DC0);
                }
                PES6_BACK(0x949DE0, 0x949D40);
                return Flow::Next;
            }

            // 0x949D40: dribble level and the lane test that sets s0.
            Flow dribbleAndLane()
            {
                R.move(a0, s1);
                PES6_CALL(fnDribbleLevel, 0x949D40);
                R.slti(at, v0, 2);
                if (R(at) != 0)
                    return answer(1);
                R.lhu(a1, p() + kAimHeading);
                R.move(a0, s1);
                R.li(a2, 7680);
                R.lui(a3, 0x64);
                R.li(s0, 1);
                PES6_CALL(fnConeClear, 0x949DF4);
                if (R(v0) != 0)
                {
                    R.move(a0, s1);
                    R.lui(a1, 0x19);
                    PES6_CALL(fnMinIndexedWordBelow, 0x94A04C);
                    if (R(v0) == 0)
                        PES6_BACK(0x94A054, 0x949E08);
                    else
                    {
                        R.move(s0, 0);
                        PES6_BACK(0x94A05C, 0x949E08);
                    }
                }
                else
                    R.move(s0, 0);
                return Flow::Next;
            }

            // 0x94A064: a keeper holds on while the aim is within 90 degrees of the body and he is within 35.3 m of
            // the centre line; otherwise it goes on at 0x949E24.
            Flow keeperAimGate()
            {
                R.lhu(a1, p() + kBodyHeading);
                R.lhu(a0, p() + kAimHeading);
                PES6_CALL(fnHeadingDistance, 0x94A068);
                R.andi(v0, v0, 0xFFFF);
                R.slti(at, v0, 16384);
                if (R(at) == 0)
                {
                    PES6_BACK(0x94A078, 0x949E24);
                    return Flow::Next;
                }
                R.lwc1(0, p() + kPosX);
                R.abs(1, 0);
                R.fconst(0, v0, 0x46106400);
                if (!R.clt(1, 0))
                {
                    PES6_BACK(0x94A09C, 0x949E24);
                    return Flow::Next;
                }
                return answer(1);
            }

            // 0x949E24: the pressure speed word (an unsigned count converted to float).
            Flow pressureGate()
            {
                R.lw(v0, p() + kSpeedWord);
                if (R.s64(v0) < 0)
                {
                    R.srl(v1, v0, 1);
                    R.andi(v0, v0, 1);
                    R.or_(v1, v1, v0);
                    R.mtc1(0, v1);
                    R.cvtsw(1, 0);
                    R.add(1, 1, 1);
                }
                else
                {
                    R.mtc1(0, v0);
                    R.cvtsw(1, 0);
                }
                R.fconst(0, v0, 0x49574390);
                if (R.clt(1, 0))
                {
                    R.lhu(a0, p() + kAimHeading);
                    R.lhu(a1, p() + kBodyHeading);
                    PES6_CALL(fnHeadingDistance, 0x94A0AC);
                    R.andi(v0, v0, 0xFFFF);
                    R.slti(v0, v0, 24576);
                    if (R(v0) == 0)
                        return answer(1);
                    PES6_BACK(0x94A0BC, 0x949E70);
                }
                return Flow::Next;
            }

            // 0x949E70: a held lane keeps it; three mates in the cone behind the aim keep it too.
            Flow crowdGate()
            {
                if (R(s0) != 0)
                    return answer(0);
                R.lhu(a1, p() + kAimHeading);
                R.move(a0, s1);
                R.li(a2, 14336);
                R.lui(a3, 4);
                R.li(t0, 2);
                PES6_CALL(fnCountMatesInCone, 0x949E88);
                if (R(v0) != 0)
                    return answer(0);
                return Flow::Next;
            }

            // 0x949E98 .. 0x94A0EC: the corner windows.
            Flow cornerGates()
            {
                R.lbu(v1, p() + kId);
                R.li(v0, 1);
                bool keeper = R(v1) == R(v0);
                if (!keeper)
                {
                    R.li(v0, 12);
                    keeper = R(v1) == R(v0);
                }
                if (keeper)
                {
                    R.lhu(a1, p() + kBodyHeading);
                    R.lhu(a0, p() + kAimHeading);
                    PES6_CALL(fnHeadingDistance, 0x94A0D0);
                    R.andi(v0, v0, 0xFFFF);
                    R.slti(at, v0, 16384);
                    if (R(at) != 0)
                        return answer(1);
                    PES6_BACK(0x94A0E0, 0x949EB4);
                }
                R.lwc1(0, p() + kPosX);
                R.abs(1, 0);
                R.fconst(0, v0, 0x46006400);
                if (!R.cle(1, 0))
                {
                    R.lwc1(0, p() + kPosZ);
                    R.abs(1, 0);
                    R.fconst(0, v0, 0x45328000);
                    if (R.clt(1, 0))
                    {
                        R.move(a0, s1);
                        R.lui(a1, 0x10);
                        PES6_CALL(fnMinIndexedWordBelow, 0x949F00);
                        if (R(v0) != 0)
                            return answer(1);
                    }
                }
                R.lwc1(0, p() + kPosX);
                R.abs(1, 0);
                R.fconst(0, v0, 0x46106400);
                if (!R.cle(1, 0))
                {
                    R.lwc1(0, p() + kPosZ);
                    R.abs(1, 0);
                    R.fconst(0, v0, 0x45D0C800);
                    if (R.clt(1, 0))
                    {
                        R.lhu(a1, p() + kAimHeading);
                        R.lhu(a0, p() + kBodyHeading);
                        PES6_CALL(fnHeadingDistance, 0x949F64);
                        R.andi(v0, v0, 0xFFFF);
                        R.slti(at, v0, 16896);
                        if (R(at) != 0)
                        {
                            R.move(a0, s1);
                            R.lui(a1, 0x64);
                            PES6_CALL(fnMinIndexedWordBelow, 0x949F80);
                            if (R(v0) != 0)
                                return answer(1);
                        }
                    }
                }
                R.lbu(v1, p() + kClass);
                R.li(v0, 14);
                if (R(v1) == R(v0))
                {
                    R.lwc1(0, p() + kPosX);
                    R.abs(1, 0);
                    R.fconst(0, v0, 0x45E0C800);
                    if (!R.cle(1, 0))
                    {
                        R.lwc1(0, p() + kPosZ);
                        R.abs(1, 0);
                        R.fconst(0, v0, 0x45A14000);
                        if (R.clt(1, 0))
                        {
                            R.lbu(v1, p() + kSide);
                            R.lui(v0, 0xCB);
                            R.addiu(v0, v0, 21382);
                            R.sll(v1, v1, 1);
                            R.addu(v0, v0, v1);
                            R.lhu(a1, R.u32(v0)); // the side's stored carry heading
                            R.lhu(a0, p() + kBodyHeading);
                            PES6_CALL(fnHeadingDistance, 0x94A008);
                            R.andi(v0, v0, 0xFFFF);
                            R.slti(at, v0, 10241);
                            if (R(at) == 0)
                            {
                                R.lhu(a1, p() + kAimHeading);
                                R.move(a0, s1);
                                R.li(a2, 7680);
                                R.lui(a3, 0x40);
                                PES6_CALL(fnConeClear, 0x94A02C);
                                if (R(v0) == 0)
                                    return answer(1);
                            }
                        }
                    }
                }
                return Flow::Next;
            }

            // 0x94A0F0 .. 0x94A3CC: heading close to the aim, the skill-based deadline.
            Flow deadlineGates()
            {
                R.lhu(a1, p() + kAimHeading);
                R.lhu(a0, p() + kBodyHeading);
                PES6_CALL(fnHeadingDistance, 0x94A0F4);
                R.andi(v0, v0, 0xFFFF);
                R.slti(at, v0, 12288);
                if (R(at) == 0)
                    return Flow::Next;
                R.move(a0, s1);
                R.lui(a1, 4);
                PES6_CALL(fnMinIndexedWordBelow, 0x94A110);
                if (R(v0) == 0)
                {
                    R.lhu(a1, p() + kAimHeading);
                    R.move(a0, s1);
                    R.li(a2, 7680);
                    R.lui(a3, 0x51);
                    PES6_CALL(fnConeClear, 0x94A12C);
                    if (R(v0) != 0)
                        return Flow::Next;
                }
                // ticks this carrier needs, by his attack rating / 3 (squad byte +0x81 rescaled)
                R.squadByte(p(), 0x81, 40);
                PES6_CALL(fnRescale, 0x94A184);
                R.s32(v1, 0x55555556);
                R.mult(0, v1, v0);
                R.srl(v1, v0, 31);
                R.mfhi(v0);
                R.addu(v0, v0, v1);
                R.slti(at, v0, 33);
                if (R(at) == 0)
                {
                    R.lbu(a2, p() + kTeam);
                    R.squadByte(p(), 0x81, 40);
                    PES6_CALL(fnRescale, 0x94A278);
                    R.s32(v1, 0x55555556);
                    R.mult(0, v1, v0);
                    R.srl(v1, v0, 31);
                    R.mfhi(v0);
                    R.addu(a0, v0, v1);
                    PES6_CALL(fnFramesToTicks, 0x94A298);
                }
                else
                {
                    R.squadByte(p(), 0x81, 40);
                    PES6_CALL(fnRescale, 0x94A1FC);
                    R.s32(v1, 0x55555556);
                    R.mult(0, v1, v0);
                    R.srl(a0, v0, 31);
                    R.mfhi(v1);
                    R.lui(v0, 0x59);
                    R.addiu(v0, v0, 9948);
                    R.addu(v1, v1, a0);
                    R.addu(v0, v0, v1);
                    R.lbu(v0, R.u32(v0)); // frames-to-ticks table
                }
                R.lbu(a1, p() + kSide);
                R.lui(v1, 0x59);
                R.lbu(v1, R.u32(v1) + 7140);
                R.lui(a0, 0xCB);
                R.addiu(a0, a0, 21344);
                R.sll(a1, a1, 2);
                R.addu(a0, a0, a1);
                R.addu(v0, v1, v0);
                R.lw(v1, R.u32(a0)); // the side's deadline
                R.sltu(at, v0, v1);
                if (R(at) != 0)
                    return answer(1);
                R.move(a0, s1);
                PES6_CALL(fnPitchZoneB, 0x94A340);
                if (R(v0) != 0)
                {
                    R.move(a0, s1);
                    R.lui(a1, 0x19);
                    PES6_CALL(fnMinIndexedWordBelow, 0x94A354);
                    if (R(v0) != 0)
                        return answer(1);
                }
                R.move(a0, s1);
                R.lui(a1, 0x24);
                PES6_CALL(fnMinIndexedWordBelow, 0x94A370);
                if (R(v0) == 0)
                {
                    PES6_BACK(0x94A378, 0x94A2D8);
                    return Flow::Next;
                }
                R.lbu(v1, p() + kClass);
                R.li(v0, 14);
                if (R(v1) != R(v0))
                {
                    PES6_BACK(0x94A388, 0x94A2D8);
                    return Flow::Next;
                }
                R.lbu(v1, p() + kSide);
                R.lui(v0, 0x59);
                R.addiu(v0, v0, 7824);
                R.lwc1(0, p() + kPosX);
                R.sll(v1, v1, 2);
                R.addu(v0, v0, v1);
                R.lwc1(1, R.u32(v0)); // the goal line the side attacks
                R.sub(0, 0, 1);
                R.abs(1, 0);
                R.fconst(0, v0, 0x43800000); // 1 m
                if (!R.clt(1, 0))
                {
                    PES6_BACK(0x94A3C4, 0x94A2D8);
                    return Flow::Next;
                }
                return answer(1);
            }

            // 0x94A2D8: the last gates.
            Flow lastGates()
            {
                R.lhu(a1, p() + kAimHeading);
                R.lhu(a0, p() + kBodyHeading);
                PES6_CALL(fnHeadingDistance, 0x94A2DC);
                R.andi(v0, v0, 0xFFFF);
                R.slti(at, v0, 16385);
                if (R(at) == 0)
                {
                    PES6_BACK(0x94A2EC, 0x94A044);
                    return answer(0);
                }
                R.move(a0, s1);
                R.lui(a1, 0x10);
                PES6_CALL(fnMinIndexedWordBelow, 0x94A2F8);
                if (R(v0) != 0)
                {
                    R.lh(v1, p() + kGoalDir);
                    R.s32(v0, 0xC5C0C800); // -24.1 m (lui + ori)
                    R.lwc1(1, p() + kPosX);
                    R.mtc1(0, v0);
                    R.mtc1(2, v1);
                    R.cvtsw(2, 2);
                    R.mul(1, 1, 2);
                    if (R.clt(1, 0))
                        return answer(1);
                }
                R.lbu(s0, p() + kSide);
                R.lui(v0, 0xCB);
                R.addiu(v0, v0, 21344);
                R.sll(v1, s0, 2);
                R.addu(v0, v0, v1);
                R.lw(s2, R.u32(v0));
                R.li(a0, 256);
                PES6_CALL(fnFramesToTicks, 0x94A3EC);
                R.sltu(at, v0, s2);
                if (R(at) == 0)
                {
                    PES6_BACK(0x94A3F8, 0x94A044);
                    return answer(0);
                }
                R.lui(v0, 0xCB);
                R.addiu(v0, v0, 21362);
                R.addu(v0, v0, s0);
                R.lbu(v0, R.u32(v0));
                if (R(v0) != 0)
                {
                    PES6_BACK(0x94A410, 0x94A044);
                    return answer(0);
                }
                R.lbu(v1, p() + kClass);
                R.li(v0, 2);
                if (R(v1) == R(v0))
                {
                    PES6_BACK(0x94A420, 0x94A044);
                    return answer(0);
                }
                return answer(1);
            }

            Flow run()
            {
                R.li(v0, 1);
                R.lbu(v1, R.u32(a0) + kId);
                R.move(s1, a0);
                bool keeper = R(v1) == R(v0);
                if (!keeper)
                {
                    R.li(v0, 12);
                    keeper = R(v1) == R(v0);
                }
                Flow f;
                if (keeper && (f = keeperGate()) != Flow::Next)
                    return f;
                if ((f = dribbleAndLane()) != Flow::Next)
                    return f;
                R.lbu(v1, p() + kId);
                R.li(v0, 1);
                keeper = R(v1) == R(v0);
                if (!keeper)
                {
                    R.li(v0, 12);
                    keeper = R(v1) == R(v0);
                }
                if (keeper && (f = keeperAimGate()) != Flow::Next)
                    return f;
                if ((f = pressureGate()) != Flow::Next)
                    return f;
                if ((f = crowdGate()) != Flow::Next)
                    return f;
                if ((f = cornerGates()) != Flow::Next)
                    return f;
                if ((f = deadlineGates()) != Flow::Next)
                    return f;
                return lastGates();
            }
        };

        Result carrierShouldKickAway(Guest &g)
        {
            Frame frame{g, 64, 48, 3, 0};
            if (!frame.enter())
                return Result::Declined;
            KickAway kick(g);
            if (kick.run() == Flow::Stopped)
                return Result::Resumed;
            frame.restoreAndReturn(0x94A43C);
            return Result::Done;
        }

#undef PES6_CALL
#undef PES6_BACK
    }

    void addAtoms2Rewrites()
    {
        auto at2x = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "at2x", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        at2x("Pes6Ai_PickPassTargetFromTeamWishes", 0x957D00, pickPassTargetFromTeamWishes);
        at2x("Pes6Ai_CarrierPickFlankCarryTable", 0x950B20, carrierPickFlankCarryTable);
        at2x("Pes6Ai_CarrierShouldKickAway", 0x949D10, carrierShouldKickAway, 1u << v0);
    }
}
