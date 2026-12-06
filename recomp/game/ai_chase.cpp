// The original AI's ball chase, rewritten readable (docs/GAME_AI.md §13, docs/REWRITE.md §30), group aibhv (part of
// the "Classic AI, deciphered" variant PES6_REWRITE=aiclassic):
//   0x970590  Pes6AiBhv_ChaseBall    (the chase core of decision 37 "go for the ball", also called by decision 41)
//   0x970BE0  Pes6AiBhv_ChaseGround  (its ground mode: the action class to start, the steering)
//
// How it is written: as ai_behaviours.cpp. The logic reads as the game does it; every call goes through the function
// table, every backward branch is a real checkpoint (with the registers live at its target), the frame and the
// callee-saved registers are the original's at every call. The callees include leaf functions (0x2AE670), so every
// scratch register the original writes is mirrored ("footprint" lines, no game logic).
#include "ai_chase.h"
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include "ps2_runtime_macros.h"

#include <cstring>

namespace pes6::ai
{
    namespace
    {
        ChaseTuning g_chase;
        GroundChaseTuning g_groundChase;
    }
    ChaseTuning &chaseTuning() { return g_chase; }
    GroundChaseTuning &groundChaseTuning() { return g_groundChase; }
}

namespace pes6::rewrite
{
    namespace
    {
        // ---- the data
        constexpr uint32_t kSquads = 0x00592980u, kSquadTeamStride = 0x6900u, kSquadPlayerStride = 0x348u;
        constexpr uint32_t kWithoutBall = 0x00591E67u; // u8[2] by team: 1 = the team does not have the ball
        constexpr uint32_t kSidePairs = 0x00591E4Fu;   // u8[2][2]: per side the first man to the ball, then the next
        constexpr uint32_t kBallOwner = 0x00591E4Cu;   // u8: the id on the ball, 0 = none
        constexpr uint32_t kLevel = 0x00591BBCu;       // u8: the CPU level of a CPU-kept man (< 3: always go up) [?]
        constexpr uint32_t kClock = 0x005926D8u;       // float: a clock (+1 per tick up to 500) [I]
        // u8[33] 0x5926DC: frames (60 Hz) -> ticks (PAL: 0,1,2,2,3,...,27), the table form of 0x2AE670 for n < 33
        constexpr uint32_t kTicksTable = 0x005926DCu;
        constexpr uint32_t kPathStep = kTicksTable + 0u;  // ticks(0) = 0: the path step looked at "now"
        constexpr uint32_t kCooldown = kTicksTable + 4u;  // ticks(4): the mode switch cooldown (+0x20E)
        constexpr uint32_t kNextCooldown = kTicksTable + 8u; // ticks(8): +0x4F for the second man (class 23) [?]
        constexpr uint32_t kPassWait = kTicksTable + 32u; // ticks(32): class 22, a pass: hand over while clock <= it
        constexpr uint32_t kTicksPerSecond = 0x00591BE4u; // u8: ticks per second
        constexpr uint32_t kBallPtr = 0x003E7574u;     // *(gp - 32252): the ball object
        constexpr uint32_t kRecords = 0x0058E5B0u;     // the player records, id * 0x240
        // the ball object
        constexpr uint32_t kBallAction = 0x84u;        // u16: what the ball is doing (1 a pass, 3 in the air, 6 ...) [I]
        constexpr uint32_t kBallLift = 0x50u;          // s32 [?]
        constexpr uint32_t kBallMeetStep = 0x68u;      // u8: the step of the meeting point (0xA14EC0) [I]
        constexpr uint32_t kBallPath = 0x7FCu;         // float[]: the predicted path's height by step (y grows down) [I]
        // the player record's chase fields
        constexpr uint32_t kChaseTimer = 0x20Eu, kChaseMode = 0x20Fu, kChaseStep = 0x210u;
        constexpr uint32_t kClass = 0x16u, kAction = 0x18u, kButtons = 0xB0u, kPressed = 0xB4u;
        constexpr uint32_t kTargetX = 0x9Cu, kTargetZ = 0xA0u, kTime = 0x114u;

        // the functions they call
        constexpr uint32_t fnNoChase = 0x962990u;      // (p): != 0 = no chase this tick [?]
        constexpr uint32_t fnInPlay = 0xA07B40u;       // the ball in play
        constexpr uint32_t fnTicks = 0x2AE670u;        // (n): n scaled by the tick length (PAL: n / 1.2), leaf
        constexpr uint32_t fnGroundChase = 0x970BE0u;  // (p): the ground chase
        constexpr uint32_t fnAirChase = 0x970F70u;     // (p): the header chase (state machine +0x210)
        constexpr uint32_t fnMeetingPoint = 0xA14EC0u; // (p, p): the predicted meeting point, != 0 = found
        constexpr uint32_t fnLevelGate = 0x9634B0u;    // 0 = the level test applies [?]
        constexpr uint32_t fnMeetLow = 0x9637C0u;      // (p): != 0 = stay on the ground at the meeting point [?]
        constexpr uint32_t fnStopped = 0xA07A50u;      // != 0 = no ground chase (also gates the pad cursors) [?]
        constexpr uint32_t fnIsBallMan = 0xA0DD50u;    // (p): p is his side's first man or one of the two support men
        constexpr uint32_t fnBallReach = 0xAA3540u;    // (p): below 0x14400 = near enough for class 15 [?]
        constexpr uint32_t fnShotChance1 = 0xA37D50u;  // (p, ball x, ball z): != 0 = press shoot [?]
        constexpr uint32_t fnShotChance2 = 0x970150u;  // (p, ball x, ball z): != 0 = press shoot [?]
        constexpr uint32_t fnChaseDir = 0x951980u;     // (p): the direction to steer (free 45 degree sectors) [I]
        constexpr uint32_t fnStickBits = 0x99E430u;    // (dir): the stick bits of +0xB0 for a direction [I]

        enum : int
        {
            at = 1, v0 = 2, v1 = 3, a0 = 4, a1 = 5, a2 = 6, a3 = 7, t0 = 8, s0 = 16, s1 = 17, s2 = 18, spr = 29, ra = 31
        };
        struct Cpu
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void ze32(int r, uint32_t v) { SET_GPR_ZE32(c, r, v); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            void fbits(int r, uint32_t bits) { std::memcpy(&c->f[r], &bits, 4); }
            void fcc(bool v) { c->fcr31 = v ? (c->fcr31 | 0x800000u) : (c->fcr31 & ~0x800000u); }
        };
        // mult by the /183 magic number, as the original leaves HI/LO
        void multMagic(R5900Context *c, int32_t v)
        {
            const int64_t r = int64_t(int32_t(0xB30F6353u)) * int64_t(v);
            c->lo = uint64_t(int64_t(int32_t(r)));
            c->hi = uint64_t(int64_t(int32_t(r >> 32)));
        }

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

        // =============================================================================================================
        // 0x970590 Pes6AiBhv_ChaseBall (a0 = the player)
        //   Nothing when 0x962990(p), when the ball is not in play, or when the ball is in action 6 and his team has
        //   it. A CPU-kept man (+0x24 = 1) at level 0 in class 7 waits for the clock 0x5926D8 to reach ticks(240), and
        //   only chases a loose ball. Then by mode +0x20F (0 starts as 1):
        //     1 ground: stays on the ground while the cooldown +0x20E runs or the other side holds the ball; goes up
        //       (0x970F70, mode 2) for a ball in the air (action 3) whose path now (step ticks(0)) is at or above -128 or
        //       with +0x50 >= 4096; otherwise the level test: when it applies (0x9634B0 false, or action 6 with
        //       |ball z| < 6681) a level below 3 goes up, else up only with a meeting point and 0x9637C0 false;
        //     2 air: stays up while the cooldown runs; comes down (0x970BE0, mode 1) for a ball in action 3 below
        //       -128 and +0x50 < 4096; otherwise the level test (a level below 3, or a meeting point and 0x9637C0
        //       false: the ball counts as high) or the head test: the path now, then (when the meeting
        //       step +0x68 is soon enough) at the meeting step, below his head height (squad +0x8C) -> down;
        //       a high ball is still chased on the ground (mode 1) when the other side holds it.
        //   Every switch writes the mode, +0x210 = 0 and the cooldown +0x20E = ticks(4) (table 0x5926DC).
        enum ChasePath : int
        {
            C_NoChase, C_NotInPlay, C_Action6Own, C_CpuLevel, C_CpuClass, C_CpuWait, C_CpuOwned, C_CpuLoose,
            C_OtherMode, C_Start, C_GroundStay, C_GroundLift, C_GroundKeep, C_GroundLowLevel, C_GroundNoMeet,
            C_GroundMeetUp, C_GroundMeetLow, C_AirStay, C_AirDrop, C_AirLowLevel, C_AirNoMeet, C_AirMeetHigh,
            C_AirMeetLow, C_HeadHigh, C_FramesTable, C_FramesTicks, C_MeetLate, C_MeetHigh, C_MeetDown, C_HighTackle,
            C_HighStayUp, C_Count
        };
        const char *const kChaseNames[C_Count] = {
            "noChase", "notInPlay", "action6Own", "cpuLevel", "cpuClass", "cpuWait", "cpuOwned", "cpuLoose",
            "otherMode", "start", "groundStay", "groundLift", "groundKeep", "groundLowLevel", "groundNoMeet",
            "groundMeetUp", "groundMeetLow", "airStay", "airDrop", "airLowLevel", "airNoMeet", "airMeetHigh",
            "airMeetLow", "headHigh", "framesTable", "framesTicks", "meetLate", "meetHigh", "meetDown", "highTackle",
            "highStayUp"};
        uint64_t g_chaseHits[C_Count];
        const Coverage g_chaseCov{"0x970590 Pes6AiBhv_ChaseBall", kChaseNames, g_chaseHits, C_Count};
        Result chaseBall(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const ai::ChaseTuning &T = ai::chaseTuning();
            const uint32_t sp = g.sp() - 64u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 64u) || !Guest::isPlainRam(p, sizeof(game::MatchPlayer)))
                return Result::Declined;
            auto hit = [](int path) { ++g_chaseHits[path]; };
            auto finish = [&]() -> Result {
                // footprint: the epilogue
                R.u64(ra, g.read<uint64_t>(sp + 48));
                SET_GPR_VEC(c, s2, g.read<__m128i>(sp + 32));
                SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 16));
                SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
                R.s32(spr, sp + 64u);
                c->branch_pc = 0x00970BCCu;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };
            // a switch: the new mode, a fresh header step and the cooldown
            auto setMode = [&](uint8_t mode) {
                const uint8_t cooldown = g.read<uint8_t>(kCooldown);
                R.s32(a0, mode); // footprint
                R.ze32(v1, cooldown);
                g.write<uint8_t>(p + kChaseMode, mode);
                g.write<uint8_t>(p + kChaseStep, 0);
                g.write<uint8_t>(p + kChaseTimer, cooldown);
            };
            auto withoutBall = [&]() {
                const uint8_t team = g.read<uint8_t>(p + 0x12u);
                const uint8_t wb = g.read<uint8_t>(kWithoutBall + team);
                R.ze32(a0, team); // footprint
                R.ze32(v1, wb);
                return wb;
            };
            // the level test of both modes: after the meeting point (s2) and the level (s1), it applies when
            // 0x9634B0 is false, or for a ball in action 6 inside the wide band
            auto levelTest = [&](uint32_t siteMeet, uint32_t siteGate, bool &applies) -> Result {
                R.u64(a0, R(s0));
                R.u64(a1, R(s0));
                PES6_CALL(fnMeetingPoint, siteMeet);
                const uint8_t control = g.read<uint8_t>(p + 0x24u);
                R.ze32(v1, control); // footprint
                R.u64(s2, R(v0) != 0u ? 1u : 0u);
                if (control == 1u)
                    R.ze32(v0, g.read<uint8_t>(kLevel));
                else
                    R.s32(v0, 5u);
                R.u64(s1, R(v0) & 0xFFu);
                PES6_CALL(fnLevelGate, siteGate);
                applies = R(v0) == 0u;
                if (!applies)
                {
                    const uint32_t ball = g.read<uint32_t>(kBallPtr);
                    const uint16_t action = g.read<uint16_t>(ball + kBallAction);
                    R.s32(a0, ball); // footprint
                    R.s32(v0, 6u);
                    R.ze32(v1, action);
                    if (action == 6u)
                    {
                        c->f[0] = g.read<float>(ball + 0x18u);
                        c->f[1] = FPU_ABS_S(c->f[0]);
                        R.u64(v0, 0x45D0C800u); // footprint
                        R.fbits(0, 0x45D0C800u);
                        applies = FPU_C_OLT_S(c->f[1], T.wideBand);
                        R.fcc(applies);
                    }
                }
                if (applies)
                {
                    R.u64(s1, R(s1) & 0xFFu);
                    R.u64(at, int64_t(R(s1)) < int64_t(T.alwaysUpLevel) ? 1u : 0u);
                }
                return Result::Done;
            };
            // the head height: -(144 * height in cm) / 183, height = 148 + squad +0x8C >> 2
            auto headHeight = [&](int32_t &scaled) {
                const uint8_t team = g.read<uint8_t>(p + 0x12u), slot = g.read<uint8_t>(p + 0x11u);
                const uint32_t squad = kSquads + team * kSquadTeamStride + slot * kSquadPlayerStride;
                const int32_t cm = T.headBaseCm + (g.read<uint8_t>(squad + 0x8Cu) >> 2);
                scaled = -(T.headScale * cm);
                multMagic(c, scaled); // footprint
                return scaled / T.headDiv;
            };

            // footprint: the prologue (frame of 64: ra, s0-s2 as quadwords)
            R.s32(spr, sp);
            g.write64(sp + 48, g.reg64(ra));
            g.write128(sp + 32, g.reg128(s2));
            g.write128(sp + 16, g.reg128(s1));
            g.write128(sp + 0, g.reg128(s0));
            R.u64(s0, R(a0));
            PES6_CALL(fnNoChase, 0x009705A4u);
            if (R(v0) != 0u)
            {
                hit(C_NoChase);
                return finish();
            }
            PES6_CALL(fnInPlay, 0x009705B4u);
            if (R(v0) == 0u)
            {
                hit(C_NotInPlay);
                return finish();
            }
            {
                const uint32_t ball = g.read<uint32_t>(kBallPtr);
                const uint16_t action = g.read<uint16_t>(ball + kBallAction);
                R.s32(v1, 6u); // footprint
                R.ze32(a0, action);
                if (action == 6u && withoutBall() == 0u)
                {
                    hit(C_Action6Own);
                    return finish();
                }
            }
            // ---- a CPU-kept man: at level 0 in class 7 he waits for the clock and a loose ball
            {
                const uint8_t control = g.read<uint8_t>(p + 0x24u);
                R.ze32(a0, control); // footprint
                R.s32(v1, 1u);
                if (control == 1u)
                {
                    const uint8_t level = g.read<uint8_t>(kLevel);
                    R.ze32(v1, level); // footprint
                    if (level != 0u)
                    {
                        hit(C_CpuLevel);
                        PES6_BACK(0x00970780u, 0x00970604u);
                    }
                    else
                    {
                        const uint8_t cls = g.read<uint8_t>(p + kClass);
                        R.ze32(a0, cls); // footprint
                        R.s32(v1, 7u);
                        if (cls != 7u)
                        {
                            hit(C_CpuClass);
                            PES6_BACK(0x00970790u, 0x00970604u);
                        }
                        else
                        {
                            R.s32(a0, uint32_t(T.cpuWaitFrames));
                            PES6_CALL(fnTicks, 0x00970798u);
                            const int32_t wait = int32_t(R.u32(v0));
                            c->f[1] = FPU_CVT_S_W(wait);
                            R.s32(v1, 0x00590000u); // footprint
                            c->f[0] = g.read<float>(kClock);
                            const bool early = FPU_C_OLT_S(c->f[0], c->f[1]);
                            R.fcc(early);
                            if (early)
                            {
                                hit(C_CpuWait);
                                return finish();
                            }
                            const uint8_t owner = g.read<uint8_t>(kBallOwner);
                            R.ze32(v1, owner); // footprint
                            if (owner != 0u)
                            {
                                hit(C_CpuOwned);
                                return finish();
                            }
                            hit(C_CpuLoose);
                            PES6_BACK(0x009707C4u, 0x00970604u);
                        }
                    }
                }
            }
            // ---- by mode (label 0x970604)
            const uint8_t mode = g.read<uint8_t>(p + kChaseMode);
            R.ze32(a0, mode); // footprint
            R.s32(v1, 2u);
            if (mode != 2u)
            {
                R.s32(v1, 1u); // footprint
                if (mode == 0u)
                {
                    hit(C_Start);
                    g.write<uint8_t>(p + kChaseMode, 1);
                    g.write<uint8_t>(p + kChaseStep, 0);
                }
                else if (mode != 1u)
                {
                    hit(C_OtherMode);
                    return finish();
                }
                // ---- mode 1, on the ground: stay while the cooldown runs or the other side holds the ball
                const uint8_t timer = g.read<uint8_t>(p + kChaseTimer);
                R.ze32(v0, timer); // footprint
                R.u64(a1, timer != 0u ? 1u : 0u);
                const uint8_t owner = g.read<uint8_t>(kBallOwner);
                R.ze32(v0, owner); // footprint
                if (owner != 0u)
                {
                    const uint8_t wb = withoutBall();
                    R.s32(v0, 1u); // footprint
                    if (wb == 1u)
                        R.u64(a1, 1u);
                }
                if (R(a1) != 0u)
                {
                    hit(C_GroundStay);
                    R.u64(a0, R(s0));
                    PES6_CALL(fnGroundChase, 0x009707D4u);
                    return finish();
                }
                // a ball in the air, high on its path or lifted: go up
                bool up = false;
                {
                    const uint32_t ball = g.read<uint32_t>(kBallPtr);
                    const uint16_t action = g.read<uint16_t>(ball + kBallAction);
                    R.s32(a0, ball); // footprint
                    R.s32(v0, 3u);
                    R.ze32(v1, action);
                    if (action == 3u)
                    {
                        const uint8_t step = g.read<uint8_t>(kPathStep);
                        R.s32(v1, 0xC3000000u); // footprint
                        R.fbits(0, 0xC3000000u);
                        R.s32(v0, ball + 4u * step);
                        c->f[1] = g.read<float>(ball + kBallPath + 4u * step);
                        up = FPU_C_OLE_S(c->f[1], T.liftHeight);
                        R.fcc(up);
                        if (!up)
                        {
                            const int32_t lift = g.read<int32_t>(ball + kBallLift);
                            up = !(lift < T.liftSpeed);
                            R.u64(v0, up ? 0u : 1u); // footprint
                        }
                    }
                }
                if (up)
                {
                    hit(C_GroundLift);
                    R.u64(a0, R(s0));
                    PES6_CALL(fnAirChase, 0x009706D0u);
                    setMode(2);
                    return finish();
                }
                bool applies;
                if (levelTest(0x009707E8u, 0x00970814u, applies) == Result::Resumed)
                    return Result::Resumed;
                if (applies)
                {
                    if (uint8_t(R(s1)) < T.alwaysUpLevel)
                    {
                        hit(C_GroundLowLevel);
                        up = true;
                    }
                    else if (R(s2) == 0u)
                    {
                        hit(C_GroundNoMeet);
                        PES6_BACK(0x009708ACu, 0x0097086Cu);
                        R.u64(at, 0u); // footprint (level >= alwaysUpLevel)
                    }
                    else
                    {
                        R.u64(a0, R(s0));
                        PES6_CALL(fnMeetLow, 0x009708B4u);
                        if (R(v0) == 0u)
                        {
                            hit(C_GroundMeetUp);
                            PES6_BACK(0x009708BCu, 0x00970878u);
                            up = true;
                        }
                        else
                        {
                            hit(C_GroundMeetLow);
                            R.u64(at, 0u); // footprint (level >= alwaysUpLevel)
                            PES6_BACK(0x009708C4u, 0x00970870u);
                        }
                    }
                }
                else
                    hit(C_GroundKeep);
                R.u64(a0, R(s0));
                if (up)
                {
                    PES6_CALL(fnAirChase, 0x00970878u);
                    setMode(2);
                }
                else
                    PES6_CALL(fnGroundChase, 0x0097089Cu);
                return finish();
            }
            // ---- mode 2, in the air: stay while the cooldown runs
            const uint8_t timer = g.read<uint8_t>(p + kChaseTimer);
            R.ze32(v0, timer); // footprint
            R.u64(v1, timer != 0u ? 1u : 0u);
            if (timer != 0u)
            {
                hit(C_AirStay);
                R.u64(a0, R(s0));
                PES6_CALL(fnAirChase, 0x009708CCu);
                return finish();
            }
            // a ball in the air, low on its path and not lifted: come down
            {
                const uint32_t ball = g.read<uint32_t>(kBallPtr);
                const uint16_t action = g.read<uint16_t>(ball + kBallAction);
                R.s32(a0, ball); // footprint
                R.s32(v0, 3u);
                R.ze32(v1, action);
                bool down = false;
                if (action == 3u)
                {
                    c->f[1] = g.read<float>(ball + kBallPath);
                    R.s32(v0, 0xC3000000u); // footprint
                    R.fbits(0, 0xC3000000u);
                    const bool high = FPU_C_OLE_S(c->f[1], T.liftHeight);
                    R.fcc(high);
                    if (!high)
                    {
                        const int32_t lift = g.read<int32_t>(ball + kBallLift);
                        down = lift < T.liftSpeed;
                        R.s32(v0, uint32_t(lift)); // footprint
                        R.u64(at, down ? 1u : 0u);
                    }
                }
                if (down)
                {
                    hit(C_AirDrop);
                    R.u64(a0, R(s0));
                    PES6_CALL(fnGroundChase, 0x0097074Cu);
                    setMode(1);
                    return finish();
                }
            }
            bool applies;
            if (levelTest(0x009708E0u, 0x0097090Cu, applies) == Result::Resumed)
                return Result::Resumed;
            bool high = false; // the ball counts as high (label 0x970B40), else the head test (0x970970)
            if (applies)
            {
                if (uint8_t(R(s1)) < T.alwaysUpLevel)
                {
                    hit(C_AirLowLevel);
                    R.u64(v0, 1u); // footprint
                    high = true;
                }
                else if (R(s2) == 0u)
                {
                    hit(C_AirNoMeet);
                    PES6_BACK(0x00970B94u, 0x00970964u);
                    R.u64(v0, 0u); // footprint (level >= alwaysUpLevel)
                }
                else
                {
                    R.u64(a0, R(s0));
                    PES6_CALL(fnMeetLow, 0x00970B9Cu);
                    if (R(v0) == 0u)
                    {
                        hit(C_AirMeetHigh);
                        PES6_BACK(0x00970BA4u, 0x00970B40u);
                        high = true;
                    }
                    else
                    {
                        hit(C_AirMeetLow);
                        R.u64(v0, 0u); // footprint (level >= alwaysUpLevel)
                        PES6_BACK(0x00970BACu, 0x00970968u);
                    }
                }
            }
            if (!high)
            {
                // the head test on the path now (step ticks(0))
                int32_t scaled;
                const int32_t head = headHeight(scaled);
                const uint32_t ball = g.read<uint32_t>(kBallPtr);
                const uint8_t step = g.read<uint8_t>(kPathStep);
                R.s32(a2, uint32_t(scaled)); // footprint
                R.s32(a1, uint32_t(scaled) >> 31);
                R.s32(a0, uint32_t(head));
                R.s32(v0, ball + 4u * step);
                R.s32(v1, ball);
                c->f[0] = g.read<float>(ball + kBallPath + 4u * step);
                c->f[1] = FPU_CVT_S_W(head);
                high = FPU_C_OLE_S(c->f[0], c->f[1]);
                R.fcc(high);
                if (high)
                    hit(C_HeadHigh);
                else
                {
                    // how soon the meeting must be: ticks(ticks(224)) (the table for ticks(224) < 33; PAL: 156)
                    R.s32(a0, uint32_t(T.meetFrames));
                    PES6_CALL(fnTicks, 0x00970A20u);
                    const bool table = int64_t(R(v0)) < int64_t(T.tableBelow);
                    R.u64(at, table ? 1u : 0u);
                    R.s32(a0, uint32_t(T.meetFrames));
                    if (table)
                    {
                        hit(C_FramesTable);
                        PES6_CALL(fnTicks, 0x00970A34u);
                        const uint8_t limit = g.read<uint8_t>(kTicksTable + R.u32(v0));
                        R.s32(v1, kTicksTable); // footprint
                        R.ze32(v0, limit);
                    }
                    else
                    {
                        hit(C_FramesTicks);
                        PES6_CALL(fnTicks, 0x00970A50u);
                        R.u64(a0, R(v0));
                        PES6_CALL(fnTicks, 0x00970A58u);
                    }
                    const uint32_t ball2 = g.read<uint32_t>(kBallPtr);
                    const uint8_t meet = g.read<uint8_t>(ball2 + kBallMeetStep);
                    R.s32(a0, ball2); // footprint
                    R.ze32(v1, meet);
                    const bool soon = int64_t(meet) < int64_t(R(v0));
                    R.u64(at, soon ? 1u : 0u);
                    if (!soon)
                    {
                        hit(C_MeetLate);
                        high = true;
                    }
                    else
                    {
                        // the head test again, at the meeting step
                        const uint8_t team = g.read<uint8_t>(p + 0x12u);
                        const int32_t head2 = headHeight(scaled);
                        R.s32(t0, team * 105u); // footprint
                        R.s32(a3, uint32_t(scaled));
                        R.s32(a2, uint32_t(scaled) >> 31);
                        R.u64(a1, c->hi);
                        R.s32(v0, uint32_t(head2));
                        c->f[0] = g.read<float>(ball2 + kBallPath + 4u * meet);
                        c->f[1] = FPU_CVT_S_W(head2);
                        high = FPU_C_OLE_S(c->f[0], c->f[1]);
                        R.fcc(high);
                        if (!high)
                        {
                            hit(C_MeetDown);
                            R.u64(a0, R(s0));
                            PES6_CALL(fnGroundChase, 0x00970B1Cu);
                            setMode(1);
                            return finish();
                        }
                        hit(C_MeetHigh);
                    }
                }
            }
            // ---- a high ball (label 0x970B40): on the ground when the other side holds it, else up
            {
                const uint8_t owner = g.read<uint8_t>(kBallOwner);
                R.ze32(v0, owner); // footprint
                if (owner != 0u)
                {
                    const uint8_t wb = withoutBall();
                    R.s32(v0, 1u); // footprint
                    if (wb == 1u)
                    {
                        hit(C_HighTackle);
                        R.u64(a0, R(s0));
                        PES6_CALL(fnGroundChase, 0x00970B70u);
                        setMode(1);
                        return finish();
                    }
                }
            }
            hit(C_HighStayUp);
            R.u64(a0, R(s0));
            PES6_CALL(fnAirChase, 0x00970BB4u);
            return finish();
        }

        // =============================================================================================================
        // 0x970BE0 Pes6AiBhv_ChaseGround (a0 = the player)
        //   Nothing when his team holds the ball or 0xA07A50 says so. By the action class +0x16:
        //     0, 7, 3, 1 (not yet on the ball): a ball man (0xA0DD50) starts class 15 when 0xAA3540 < 0x14400, else
        //       22; the others class 23; action +0x18 = 0, target +0x9C/+0xA0 = position + 32 x velocity (ints),
        //       +0x62 = 0, buttons +0xB0 = 0x40000;
        //     23: a ball man moves up to class 22; the side's second man gets +0x4F = ticks(8); +0xB0 = 0x40000;
        //     22: the side's second man (not the first) hands over to class 23 when the first man's +0x114 is below
        //       his own (for a pass, action 1, only while the clock 0x5926D8 <= ticks(32)), and
        //       gets +0x4F = ticks per second; +0xB0 = 0x40000;
        //     27: press shoot (+0xB4 = 0x8000) when 0xA37D50 or 0x970150 (p, ball x, ball z) says so;
        //     67, 15, 11, 14 and the rest: nothing.
        //   Then, unless shoot is pressed, the stick toward the ball: +0xB0 |= 0x99E430(0x951980(p)).
        enum GroundPath : int
        {
            G_TeamHasBall, G_Stopped, G_Start15, G_Start22, G_Start23, G_C23ToC22, G_C23Second, G_C23Other,
            G_C22First, G_C22NotSecond, G_C22PassWait, G_C22NoFirst, G_C22ToC23, G_C22Keep, G_C27Shot1, G_C27Shot2,
            G_C27None, G_Listed, G_OtherClass, G_Stick, G_NoStick, G_Count
        };
        const char *const kGroundNames[G_Count] = {
            "teamHasBall", "stopped", "start15", "start22", "start23", "c23ToC22", "c23Second", "c23Other",
            "c22First", "c22NotSecond", "c22PassWait", "c22NoFirst", "c22ToC23", "c22Keep", "c27Shot1", "c27Shot2",
            "c27None", "listed", "otherClass", "stick", "noStick"};
        uint64_t g_groundHits[G_Count];
        const Coverage g_groundCov{"0x970BE0 Pes6AiBhv_ChaseGround", kGroundNames, g_groundHits, G_Count};
        Result chaseGround(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const ai::GroundChaseTuning &T = ai::groundChaseTuning();
            const uint32_t sp = g.sp() - 32u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 32u) || !Guest::isPlainRam(p, sizeof(game::MatchPlayer)))
                return Result::Declined;
            auto hit = [](int path) { ++g_groundHits[path]; };
            auto finish = [&]() -> Result {
                // footprint: the epilogue
                R.u64(ra, g.read<uint64_t>(sp + 16));
                SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
                R.s32(spr, sp + 32u);
                c->branch_pc = 0x00970F5Cu;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };
            auto run = [&]() {
                R.s32(v1, 0x00040000u); // footprint
                g.write<uint32_t>(p + kButtons, T.runButtons);
            };
            // footprint: the prologue (frame of 32: ra, s0)
            R.s32(spr, sp);
            g.write64(sp + 16, g.reg64(ra));
            g.write128(sp + 0, g.reg128(s0));
            {
                const uint8_t owner = g.read<uint8_t>(kBallOwner);
                R.ze32(v1, owner); // footprint
                R.u64(s0, R(a0));
                if (owner != 0u)
                {
                    const uint8_t team = g.read<uint8_t>(p + 0x12u);
                    const uint8_t wb = g.read<uint8_t>(kWithoutBall + team);
                    R.ze32(a0, team); // footprint
                    R.ze32(v1, wb);
                    if (wb == 0u)
                    {
                        hit(G_TeamHasBall);
                        return finish();
                    }
                }
            }
            PES6_CALL(fnStopped, 0x00970C20u);
            if (R(v0) != 0u)
            {
                hit(G_Stopped);
                return finish();
            }
            // the classes in the order the original compares them (each constant loaded into v1, a3 for 1)
            const uint8_t cls = g.read<uint8_t>(p + kClass);
            R.ze32(a0, cls); // footprint
            static const uint8_t kChain[] = {0, 7, 3, 1, 23, 22, 67, 15, 27, 11, 14};
            int matched = -1;
            for (size_t i = 0; i < sizeof(kChain); ++i)
            {
                if (kChain[i] == 1u)
                    R.s32(a3, 1u); // footprint
                else if (i > 0)
                    R.s32(v1, kChain[i]);
                if (cls == kChain[i])
                {
                    matched = kChain[i];
                    break;
                }
            }
            switch (matched)
            {
            case 0:
            case 7:
            case 3:
            case 1:
            {
                // not yet on the ball: start a ball-meeting class toward position + lead x velocity
                R.u64(a0, R(s0));
                PES6_CALL(fnIsBallMan, 0x00970E38u);
                if (R(v0) != 0u)
                {
                    R.u64(a0, R(s0));
                    PES6_CALL(fnBallReach, 0x00970EF8u);
                    const bool near = int64_t(R(v0)) < int64_t(T.nearBelow);
                    R.u64(at, near ? 1u : 0u); // footprint
                    const uint8_t next = near ? 15u : 22u;
                    hit(near ? G_Start15 : G_Start22);
                    R.s32(v1, next); // footprint
                    g.write<uint8_t>(p + kClass, next);
                    g.write<uint16_t>(p + kAction, 0);
                    PES6_BACK(near ? 0x00970F1Cu : 0x00970F2Cu, 0x00970E54u);
                }
                else
                {
                    hit(G_Start23);
                    R.s32(v1, 23u); // footprint
                    g.write<uint8_t>(p + kClass, 23);
                    g.write<uint16_t>(p + kAction, 0);
                }
                const float x = g.read<float>(p + 0xE0u), vx = g.read<float>(p + 0xF0u);
                const float z = g.read<float>(p + 0xE8u), vz = g.read<float>(p + 0xF8u);
                R.fbits(2, 0u);
                c->f[3] = T.leadTicks;
                FPU_SET_ACC(c, FPU_ADD_S(c->f[2], x));
                c->f[0] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[3], vx));
                g.write<int32_t>(p + kTargetX, FPU_CVT_W_S(c->f[0]));
                FPU_SET_ACC(c, FPU_ADD_S(c->f[2], z));
                c->f[0] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[3], vz));
                const int32_t tz = FPU_CVT_W_S(c->f[0]);
                g.write<int32_t>(p + kTargetZ, tz);
                R.fbits(0, uint32_t(tz)); // footprint
                c->f[1] = vz;
                R.s32(a0, uint32_t(tz));
                g.write<uint8_t>(p + 0x62u, 0);
                run();
                break;
            }
            case 23:
            {
                R.u64(a0, R(s0));
                PES6_CALL(fnIsBallMan, 0x00970DF8u);
                if (R(v0) != 0u)
                {
                    hit(G_C23ToC22);
                    R.s32(v1, 22u); // footprint
                    g.write<uint8_t>(p + kClass, 22);
                    PES6_BACK(0x00970EE0u, 0x00970E08u);
                }
                const uint8_t side = g.read<uint8_t>(p + 0x13u), id = g.read<uint8_t>(p + 0x00u);
                const uint8_t second = g.read<uint8_t>(kSidePairs + 1u + 2u * side);
                R.s32(a0, 2u * side); // footprint
                R.ze32(a1, id);
                R.ze32(v1, second);
                if (id == second)
                {
                    hit(G_C23Second);
                    const uint8_t v = g.read<uint8_t>(kNextCooldown);
                    R.ze32(v1, v); // footprint
                    g.write<uint8_t>(p + 0x4Fu, v);
                    PES6_BACK(0x00970EF0u, 0x00970E2Cu);
                }
                else
                    hit(G_C23Other);
                run();
                break;
            }
            case 22:
            {
                const uint8_t side = g.read<uint8_t>(p + 0x13u), id = g.read<uint8_t>(p + 0x00u);
                const uint8_t first = g.read<uint8_t>(kSidePairs + 2u * side);
                R.ze32(a1, first); // footprint
                R.ze32(a0, id);
                R.s32(a2, 2u * side);
                R.s32(v1, kSidePairs + 2u * side);
                if (id == first)
                    hit(G_C22First);
                else
                {
                    const uint8_t second = g.read<uint8_t>(kSidePairs + 1u + 2u * side);
                    R.ze32(v1, second); // footprint
                    if (id != second)
                        hit(G_C22NotSecond);
                    else
                    {
                        const uint32_t ball = g.read<uint32_t>(kBallPtr);
                        const uint16_t action = g.read<uint16_t>(ball + kBallAction);
                        R.ze32(v1, action); // footprint
                        bool handOver = true;
                        if (action == 1u)
                        {
                            // a pass: only while the clock is at most ticks(32) (a u8, never negative: the
                            // original's unsigned-convert branch is dead)
                            const uint8_t limit = g.read<uint8_t>(kPassWait);
                            R.s32(a0, 0x00590000u); // footprint
                            R.ze32(v1, limit);
                            c->f[1] = g.read<float>(kClock);
                            R.fbits(0, limit);
                            c->f[0] = FPU_CVT_S_W(int32_t(limit));
                            handOver = FPU_C_OLE_S(c->f[1], c->f[0]);
                            R.fcc(handOver);
                            if (!handOver)
                                hit(G_C22PassWait);
                        }
                        if (handOver)
                        {
                            const uint32_t mine = g.read<uint32_t>(p + kTime);
                            R.s32(v1, 255u); // footprint
                            R.s32(a2, mine);
                            uint32_t idx = 1u;
                            if (first == 255u)
                            {
                                hit(G_C22NoFirst);
                                R.s32(a1, 1u); // footprint
                            }
                            else
                            {
                                idx = first % 23u;
                                R.s32(v1, 23u); // footprint
                                c->lo = uint64_t(int64_t(int32_t(first) / 23));
                                c->hi = uint64_t(int64_t(int32_t(first) % 23));
                                R.u64(a1, c->hi);
                            }
                            const uint32_t theirs = g.read<uint32_t>(kRecords + idx * 0x240u + kTime);
                            R.s32(a0, idx * 576u); // footprint
                            R.s32(v1, theirs);
                            const bool ahead = theirs < mine;
                            R.u64(at, ahead ? 1u : 0u);
                            if (ahead)
                            {
                                hit(G_C22ToC23);
                                R.s32(v1, 23u); // footprint
                                g.write<uint8_t>(p + kClass, 23);
                                PES6_BACK(0x00970ED4u, 0x00970DE0u);
                            }
                            else
                                hit(G_C22Keep);
                            const uint8_t tps = g.read<uint8_t>(kTicksPerSecond);
                            R.ze32(v1, tps); // footprint
                            g.write<uint8_t>(p + 0x4Fu, tps);
                        }
                    }
                }
                run();
                break;
            }
            case 27:
            {
                // a shot on the move: press shoot when either test says so
                uint32_t ball = g.read<uint32_t>(kBallPtr);
                R.s32(v0, ball); // footprint
                c->f[12] = g.read<float>(ball + 0x10u);
                c->f[13] = g.read<float>(ball + 0x18u);
                R.u64(a0, R(s0));
                PES6_CALL(fnShotChance1, 0x00970CC8u);
                bool shot = false;
                if (R(v0) != 0u)
                {
                    hit(G_C27Shot1);
                    shot = true;
                    R.s32(v0, 0x8000u); // footprint
                    g.write<uint32_t>(p + kPressed, 0x8000u);
                    PES6_BACK(0x00970EC8u, 0x00970CD8u);
                }
                ball = g.read<uint32_t>(kBallPtr);
                R.s32(v0, ball); // footprint
                c->f[12] = g.read<float>(ball + 0x10u);
                c->f[13] = g.read<float>(ball + 0x18u);
                R.u64(a0, R(s0));
                PES6_CALL(fnShotChance2, 0x00970CE4u);
                if (R(v0) != 0u)
                {
                    hit(G_C27Shot2);
                    shot = true;
                    R.s32(v1, 0x8000u); // footprint
                    g.write<uint32_t>(p + kPressed, 0x8000u);
                }
                if (!shot)
                    hit(G_C27None);
                break;
            }
            case -1:
                hit(G_OtherClass);
                break;
            default:
                hit(G_Listed);
                break;
            }
            // ---- the stick toward the ball, unless shoot is pressed (label 0x970EAC)
            R.s32(v1, g.read<uint32_t>(p + kPressed));
            R.u64(v1, R(v1) & 0x8000u);
            if (R(v1) == 0u)
            {
                hit(G_Stick);
                R.u64(a0, R(s0));
                PES6_CALL(fnChaseDir, 0x00970F34u);
                R.u64(a0, R(v0));
                PES6_CALL(fnStickBits, 0x00970F3Cu);
                R.s32(v1, g.read<uint32_t>(p + kButtons));
                R.u64(v1, R(v1) | R(v0));
                g.write<uint32_t>(p + kButtons, R.u32(v1));
                PES6_BACK(0x00970F4Cu, 0x00970EBCu);
            }
            else
                hit(G_NoStick);
            return finish();
        }
#undef PES6_CALL
#undef PES6_BACK
    }

    void addAiChaseRewrites()
    {
        struct Def
        {
            const char *name;
            uint32_t addr;
            RewriteFn fn;
        };
        const Def defs[] = {
            {"Pes6AiBhv_ChaseBall", 0x00970590u, &chaseBall},
            {"Pes6AiBhv_ChaseGround", 0x00970BE0u, &chaseGround},
        };
        for (const Def &d : defs)
        {
            Rewrite r{d.name, "aibhv", d.addr, d.fn, false, 4000000, 200000, 1024, 0, {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        }
    }
}
