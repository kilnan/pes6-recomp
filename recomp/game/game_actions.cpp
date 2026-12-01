// Phase 4, the third block of the game logic: the per-player action state machine (docs/GAME_PLAYERS.md §6,
// docs/REWRITE.md §25). In game.ovl (installed when the overlay is activated).
//   0xACFAB0  Pes6Player_ActionTick: one tick of one active player, called by 0xAD0A20. Three stages:
//             1. who drives it: the control mode (0xAD0720, or the network hook when 0x591C09 == 5) and its control
//                code through the jump table 0xCAB3E0 (pad commands, the AI, the restart taker's helpers);
//             2. the action: the player's action class (+0x16) picks one of 66 handlers (a chain of compares in the
//                original; 14 classes go through the hook table at 0x592310);
//             3. ten per-player countdowns, -1 per tick while not 0.
// Written in the style of the players group (Regs, every call through the function table, every backward branch a
// real checkpoint): each line leaves a register as the original does (REWRITE.md §1, §11).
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
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void ze32(int r, uint32_t v) { SET_GPR_ZE32(c, r, v); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
        };
        enum : int
        {
            at = 1, v0 = 2, v1 = 3, a0 = 4, a1 = 5, s0 = 16, s1 = 17, spr = 29, ra = 31
        };
        // a JAL at `site` (its delay slot already done); FAIL is what the enclosing function returns on a stop
#define PES6_CALL_OR(target, site, FAIL)                                                                               \
    do                                                                                                                 \
    {                                                                                                                  \
        c->branch_pc = (site);                                                                                         \
        c->in_delay_slot = false;                                                                                      \
        if (!g.call((target), (site)))                                                                                 \
            return FAIL;                                                                                               \
    } while (0)
        // a JALR at `site` to the function in v0 (an indirect call, as the recompiled code dispatches it)
#define PES6_CALLR_OR(site, FAIL)                                                                                      \
    do                                                                                                                 \
    {                                                                                                                  \
        g.flush();                                                                                                     \
        const uint32_t t_ = R.u32(v0);                                                                                 \
        SET_GPR_U32(c, ra, (site) + 8u);                                                                               \
        c->pc = t_;                                                                                                    \
        if (!g.rt()->dispatchGuestBranch(g.rdram(), c, t_, (site), (site) + 8u, PS2Runtime::GuestBranchKind::IndirectCall, "JALR")) \
            return FAIL;                                                                                               \
    } while (0)
        // a backward branch at branchPc to head (its delay slot already done)
#define PES6_BACK_OR(branchPc, head, FAIL)                                                                             \
    do                                                                                                                 \
    {                                                                                                                  \
        c->branch_pc = (branchPc);                                                                                     \
        c->in_delay_slot = false;                                                                                      \
        if (g.backEdge(head))                                                                                          \
            return FAIL;                                                                                               \
    } while (0)

        constexpr uint32_t kHi59 = 0x00590000u;
        constexpr uint32_t kModeTable = 0x00CAB3E0u;     // u32[16]: the control code by mode (game.ovl)
        constexpr uint32_t kFlowFlagA = 0x00591DD1u;     // u8: != 0 = the commands are cut to the direction keys
        constexpr uint32_t kFlowFlagB = 0x00591DD2u;     // u8: the same
        constexpr uint32_t kPadDirKeys = 0x00591E7Cu;    // u32: the driven player's direction keys (+0xB0 & 0xF0)
        constexpr uint32_t kHeldCommands = 0x00591E14u;  // u32: cleared with the flags above
        constexpr uint32_t kNetHooks = 0x005E3944u;      // {fn, arg} x2: the network mode's hooks (0x591C09 == 5)
        constexpr uint32_t kGoalDirF = 0x00CB5324u;      // float: the player's goal direction (+0x14) as a float

        // the control code of each mode (the targets of the jump table; 12, 13 and 15 do nothing)
        enum class Ctl
        {
            Restart,  // 0xACFBA4, mode 0: the restart taker, by 0x983130's kind
            Pad,      // 0xACFCBC, modes 1..8: the pad commands (0x99E470)
            CpuMate,  // 0xACFCEC, mode 9: the AI for a human's team mate (+0x24 = 2)
            Cpu,      // 0xACFD10, mode 10: the AI
            CpuKeep,  // 0xACFD54, mode 11: the commands kept from the last tick
            Net,      // 0xACFD8C, mode 14: the network hook
            None,     // 0xACFDBC
            Unknown
        };
        Ctl ctlOf(uint32_t target)
        {
            switch (target)
            {
            case 0xACFBA4u: return Ctl::Restart;
            case 0xACFCBCu: return Ctl::Pad;
            case 0xACFCECu: return Ctl::CpuMate;
            case 0xACFD10u: return Ctl::Cpu;
            case 0xACFD54u: return Ctl::CpuKeep;
            case 0xACFD8Cu: return Ctl::Net;
            case 0xACFDBCu: return Ctl::None;
            default: return Ctl::Unknown;
            }
        }

        // the action handlers by class (+0x16), in the order of the original's chain of compares: v1 is left with the
        // last constant compared (= the class when one matches, 7 when none does). hook != 0: JALR through the word
        // at 0x590000 + hook. The class that matches nothing runs 0x9CD440 (call at 0xAD0464).
        struct ActionCase
        {
            uint8_t cls;
            uint32_t site, handler;
            uint16_t hook;
        };
        constexpr ActionCase kActions[] = {
            {78, 0xAD05C4u, 0, 9028},         {75, 0xAD05ACu, 0, 9020},         {226, 0xAD0594u, 0, 9024},
            {225, 0xAD057Cu, 0, 9016},        {81, 0xAD0564u, 0, 9012},         {71, 0xAD054Cu, 0, 9008},
            {70, 0xAD0534u, 0, 9004},         {51, 0xAD051Cu, 0, 9000},         {79, 0xAD0504u, 0, 8996},
            {72, 0xAD04ECu, 0, 8992},         {50, 0xAD04D4u, 0, 8988},         {46, 0xAD04BCu, 0, 8984},
            {74, 0xAD04A4u, 0, 8980},         {73, 0xAD048Cu, 0, 8976},         {224, 0xAD0474u, 0xBA74A0u, 0},
            {255, 0xAD0454u, 0xB27BC0u, 0},   {253, 0xAD0444u, 0xBA27F0u, 0},   {40, 0xAD0434u, 0xA53EA0u, 0},
            {39, 0xAD0424u, 0xA53EA0u, 0},    {37, 0xAD0414u, 0xA65BD0u, 0},    {69, 0xAD0404u, 0xACC100u, 0},
            {65, 0xAD03F4u, 0xA6C360u, 0},    {10, 0xAD03F4u, 0xA6C360u, 0},    {29, 0xAD03E4u, 0xA527E0u, 0},
            {27, 0xAD03D4u, 0xA46AB0u, 0},    {26, 0xAD03C4u, 0xA28AD0u, 0},    {23, 0xAD03B4u, 0xA2A4C0u, 0},
            {38, 0xAD03A4u, 0xA53EA0u, 0},    {42, 0xAD0394u, 0xA380B0u, 0},    {24, 0xAD0384u, 0xACCFD0u, 0},
            {22, 0xAD0374u, 0xA2E740u, 0},    {64, 0xAD0364u, 0xA43A90u, 0},    {54, 0xAD0354u, 0x9E65D0u, 0},
            {53, 0xAD0344u, 0xBAA070u, 0},    {21, 0xAD0334u, 0xA8FD80u, 0},    {67, 0xAD0324u, 0xA35BF0u, 0},
            {15, 0xAD0324u, 0xA35BF0u, 0},    {20, 0xAD0314u, 0xC03440u, 0},    {66, 0xAD0304u, 0xA3C700u, 0},
            {36, 0xAD02F4u, 0xA65BD0u, 0},    {18, 0xAD02E4u, 0xACF1E0u, 0},    {17, 0xAD02D4u, 0xB7C940u, 0},
            {16, 0xAD02C4u, 0xB23230u, 0},    {49, 0xAD02B4u, 0xB940B0u, 0},    {48, 0xAD02A4u, 0x9E8460u, 0},
            {47, 0xAD0294u, 0x9EE9B0u, 0},    {43, 0xAD0284u, 0x9F1470u, 0},    {14, 0xAD0274u, 0xB18620u, 0},
            {12, 0xAD0264u, 0xAF3230u, 0},    {45, 0xAD0254u, 0x9F0150u, 0},    {44, 0xAD0244u, 0x9F2940u, 0},
            {33, 0xAD0234u, 0xA3AAA0u, 0},    {31, 0xAD0224u, 0xA3DC60u, 0},    {30, 0xAD0214u, 0xA392F0u, 0},
            {32, 0xAD0204u, 0xA3EB60u, 0},    {34, 0xAD01F4u, 0xA56850u, 0},    {68, 0xAD01E4u, 0xAE6F90u, 0},
            {13, 0xAD01E4u, 0xAE6F90u, 0},    {11, 0xAD01D4u, 0xA813A0u, 0},    {9, 0xAD01C4u, 0xA95C30u, 0},
            {8, 0xAD01B4u, 0xA70B00u, 0},     {6, 0xAD01A4u, 0xA7C090u, 0},     {5, 0xAD01A4u, 0xA7C090u, 0},
            {3, 0xAD0194u, 0xAB7970u, 0},     {2, 0xAD0184u, 0xABA120u, 0},     {4, 0xAD0174u, 0xAD7000u, 0},
            {251, 0xAD0174u, 0xAD7000u, 0},   {1, 0xAD0164u, 0xAC8D40u, 0},     {25, 0xAD0154u, 0xAB6280u, 0},
            {19, 0xAD0144u, 0xAC5020u, 0},    {7, 0xAD0134u, 0x97DF20u, 0},
        };

        // the per-player countdowns (u8 fields), in the original's order; each: the backward branch of its decrement
        // stub and the check it returns to
        struct Countdown
        {
            uint16_t field;
            uint32_t stub, next;
        };
        constexpr Countdown kCountdowns[] = {
            {98, 0xAD06B8u, 0xAD05D8u},  {62, 0xAD06C0u, 0xAD05E4u}, {99, 0xAD06C8u, 0xAD05F0u}, {101, 0xAD06D0u, 0xAD05FCu},
            {65, 0xAD06D8u, 0xAD0608u},  {63, 0xAD06E0u, 0xAD0614u}, {68, 0xAD06E8u, 0xAD0620u}, {70, 0xAD06F0u, 0xAD062Cu},
            {64, 0xAD06F8u, 0xAD0638u},  {258, 0xAD0700u, 0xAD0644u},
        };

        // =============================================================================================================
        // Stage 1 helpers. Each returns false when the original would stop there (the caller returns Resumed).

        // "commands seen": +0xB8 (kept) = +0xB0, and the direction keys of +0xB0 to 0x591E7C
        void keepCommands(Guest &g, Regs &R, bool keep)
        {
            const uint32_t p = R.u32(s0);
            R.s32(v1, g.read<uint32_t>(p + 0xB0u));
            R.s32(v0, kHi59);
            if (keep)
                g.write<uint32_t>(p + 0xB8u, R.u32(v1));
            R.s32(v1, g.read<uint32_t>(p + 0xB0u));
            R.u64(v1, R(v1) & 0xF0u);
            g.write<uint32_t>(kPadDirKeys, R.u32(v1));
        }
        // 0x591DD1 / 0x591DD2 set: 0x591E14 cleared and the commands cut to the direction keys, then back to `head`
        bool cutCommands(Guest &g, Regs &R, R5900Context *c, uint32_t branchPc, uint32_t head)
        {
            const uint32_t p = R.u32(s0);
            R.s32(v0, kHi59);
            g.write<uint32_t>(kHeldCommands, 0u);
            R.s32(v0, g.read<uint32_t>(p + 0xB0u));
            R.u64(v0, R(v0) & 0xF0u);
            g.write<uint32_t>(p + 0xB0u, R.u32(v0));
            R.s32(v0, g.read<uint32_t>(p + 0xB4u));
            R.u64(v0, R(v0) & 0xF0u);
            g.write<uint32_t>(p + 0xB4u, R.u32(v0)); // (b's delay slot)
            PES6_BACK_OR(branchPc, head, false);
            return true;
        }
        bool flowFlagSet(Guest &g, Regs &R)
        {
            R.s32(v0, kHi59);
            R.ze32(v0, g.read<uint8_t>(kFlowFlagA));
            if (R(v0) != 0u)
                return true;
            R.s32(v0, kHi59);
            R.ze32(v0, g.read<uint8_t>(kFlowFlagB));
            return R(v0) != 0u;
        }

        // mode 0 (0xACFBA4): the restart taker. Commands cleared; then 0x983130(p) says who moves it:
        // 4 the pad (0x99E470), 3 the set-piece code (0x953400, 0x944A50), 1 the AI, 2 0x983260(p, 12) then the AI,
        // 0 0x983260(p, 37); every kind ends with 0x9E02F0(p) (the restart's own step). Then the action stage.
        bool ctlRestart(Guest &g, Regs &R, R5900Context *c)
        {
            const uint32_t p = R.u32(s0);
            g.write<uint32_t>(p + 0xB4u, 0u);
            R.s32(v0, kHi59);
            g.write<uint32_t>(p + 0xB0u, 0u);
            R.s32(v1, kHi59);
            R.ze32(v0, g.read<uint8_t>(kFlowFlagA));
            g.write<uint32_t>(kPadDirKeys, 0u); // (bnez's delay slot)
            bool cut = R(v0) != 0u;
            if (!cut)
            {
                R.s32(v0, kHi59);
                R.ze32(v0, g.read<uint8_t>(kFlowFlagB));
                cut = R(v0) != 0u;
            }
            if (cut && !cutCommands(g, R, c, 0x00AD0668u, 0x00ACFBD0u))
                return false;
            R.u64(a0, R(s0));
            PES6_CALL_OR(0x00983130u, 0x00ACFBD0u, false);
            R.u64(v1, R(v0) & 0xFFu);
            R.s32(v0, 4);
            if (R(v1) == R(v0))
            {
                R.u64(a0, R(s0));
                PES6_CALL_OR(0x0099E470u, 0x00ACFC98u, false);
                g.write<uint8_t>(p + 0x24u, 0);
                g.write<uint8_t>(p + 0x1D5u, 0);
            }
            else if (R.s32(v0, 3), R(v1) == R(v0))
            {
                R.u64(a0, R(s0));
                PES6_CALL_OR(0x00953400u, 0x00ACFC6Cu, false);
                R.u64(a0, R(s0));
                PES6_CALL_OR(0x00944A50u, 0x00ACFC74u, false);
                keepCommands(g, R, true);
            }
            else if (R.s32(v0, 1), R(v1) == R(v0))
            {
                R.u64(a0, R(s0));
                PES6_CALL_OR(0x0096F290u, 0x00ACFC48u, false);
                keepCommands(g, R, true);
            }
            else if (R.s32(v0, 2), R(v1) == R(v0))
            {
                R.u64(a0, R(s0));
                R.s32(a1, 12);
                PES6_CALL_OR(0x00983260u, 0x00ACFC40u, false);
                R.u64(a0, R(s0));
                PES6_CALL_OR(0x0096F290u, 0x00ACFC48u, false);
                keepCommands(g, R, true);
            }
            else if (R(v1) == 0u)
            {
                R.u64(a0, R(s0));
                R.s32(a1, 37);
                PES6_CALL_OR(0x00983260u, 0x00ACFC1Cu, false);
                keepCommands(g, R, true);
            }
            R.u64(a0, R(s0)); // (0xACFCA8, or the default's b delay slot)
            PES6_CALL_OR(0x009E02F0u, 0x00ACFCACu, false);
            return true;
        }

        // modes 1..8 (0xACFCBC): the pad commands, +0x24 and +0x1D5 cleared; 0xA07B40() != 0 -> 0x983260(p, 37)
        bool ctlPad(Guest &g, Regs &R, R5900Context *c)
        {
            const uint32_t p = R.u32(s0);
            R.u64(a0, R(s0));
            PES6_CALL_OR(0x0099E470u, 0x00ACFCBCu, false);
            g.write<uint8_t>(p + 0x24u, 0);
            g.write<uint8_t>(p + 0x1D5u, 0); // (the call's delay slot)
            PES6_CALL_OR(0x00A07B40u, 0x00ACFCC8u, false);
            if (R(v0) != 0u)
            {
                R.u64(a0, R(s0));
                R.s32(a1, 37);
                PES6_CALL_OR(0x00983260u, 0x00ACFCDCu, false);
            }
            return true;
        }

        // =============================================================================================================
        // 0xACFAB0 (a0 = the player)
        Result actionTick(Guest &g)
        {
            R5900Context *c = g.ctx();
            Regs R{c};
            const uint32_t sp = g.sp() - 48u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 48u) || !Guest::isPlainRam(p, sizeof(game::MatchPlayer)))
                return Result::Declined;
            for (uint32_t m = 0; m < 16u; ++m) // (a table entry the recompiled switch does not know: the original runs)
                if (ctlOf(g.read<uint32_t>(kModeTable + 4u * m)) == Ctl::Unknown)
                    return Result::Declined;
            R.s32(spr, sp);
            R.s32(v0, 0x00CC0000u);
            g.write64(sp + 32, g.reg64(ra));
            g.write128(sp + 16, g.reg128(s1));
            g.write128(sp + 0, g.reg128(s0));
            R.u64(s0, R(a0));
            g.write<uint8_t>(0x00CBCDF4u, 0); // (the call's delay slot: 0xCC0000 - 12812)
            PES6_CALL_OR(0x00BBB4F0u, 0x00ACFAC8u, Result::Resumed);

            // ---- stage 1: the control mode (s1)
            R.ze32(v0, g.read<uint8_t>(p));
            if (R(v0) == 0u)
                R.s32(s1, 15); // the referee
            else
            {
                R.s32(v0, kHi59);
                R.s32(v1, 5);
                R.ze32(v0, g.read<uint8_t>(0x00591C09u));
                if (R(v0) != R(v1))
                {
                    R.u64(a0, R(s0));
                    PES6_CALL_OR(0x00AD0720u, 0x00ACFAF8u, Result::Resumed);
                    R.u64(s1, R(v0));
                }
                else
                {
                    // the network match: its hook may take the player (13 = no, the usual mode then)
                    PES6_CALL_OR(0x00B29CB0u, 0x00ACFB08u, Result::Resumed);
                    if (R(v0) == 0u)
                    {
                        R.u64(a0, R(s0));
                        PES6_CALL_OR(0x00AD0720u, 0x00ACFB18u, Result::Resumed);
                    }
                    else
                    {
                        R.s32(v0, 0x005E0000u);
                        R.s32(v0, kNetHooks);
                        R.s32(a0, g.read<uint32_t>(kNetHooks + 4u));
                        R.s32(v0, g.read<uint32_t>(kNetHooks));
                        R.u64(a1, R(s0));
                        PES6_CALLR_OR(0x00ACFB38u, Result::Resumed);
                        R.s32(v1, 13);
                        if (R(v0) == R(v1))
                        {
                            R.u64(a0, R(s0));
                            PES6_CALL_OR(0x00AD0720u, 0x00ACFB4Cu, Result::Resumed);
                        }
                    }
                    R.u64(s1, R(v0));
                }
            }
            g.write<uint32_t>(p + 0x238u, 0u);
            R.s32(v0, 0x00CB0000u);
            R.s32(v1, uint32_t(int32_t(g.read<int16_t>(p + 0x14u))));
            c->f[0] = ps2::fromInt(int32_t(R.u32(v1)));
            g.write<float>(kGoalDirF, c->f[0]);
            R.s32(a0, g.read<uint32_t>(p + 4u));
            PES6_CALL_OR(0x00209830u, 0x00ACFB74u, Result::Resumed);
            R.u64(at, R(s1) < 16u ? 1u : 0u);
            Ctl ctl = Ctl::None;
            if (R(at) != 0u)
            {
                R.s32(v1, 0x00CB0000u);
                R.s32(v0, R.u32(s1) << 2);
                R.s32(v1, kModeTable);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, g.read<uint32_t>(R.u32(v0)));
                ctl = ctlOf(R.u32(v0)); // (jr v0: the recompiled switch)
            }
            switch (ctl)
            {
            case Ctl::Restart:
                if (!ctlRestart(g, R, c))
                    return Result::Resumed;
                break;
            case Ctl::Pad:
                if (!ctlPad(g, R, c))
                    return Result::Resumed;
                break;
            case Ctl::CpuMate:
                R.s32(v0, 2);
                R.u64(a0, R(s0));
                g.write<uint8_t>(p + 0x24u, 2); // (the call's delay slot)
                PES6_CALL_OR(0x0096F290u, 0x00ACFCF4u, Result::Resumed);
                keepCommands(g, R, false);
                break;
            case Ctl::Cpu:
                R.u64(a0, R(s0));
                PES6_CALL_OR(0x0096F290u, 0x00ACFD10u, Result::Resumed);
                if (flowFlagSet(g, R) && !cutCommands(g, R, c, 0x00AD068Cu, 0x00ACFD38u))
                    return Result::Resumed;
                keepCommands(g, R, true);
                break;
            case Ctl::CpuKeep:
                R.s32(v1, g.read<uint32_t>(p + 0xB8u));
                R.s32(v0, g.read<uint32_t>(p + 0xB0u));
                if (R(v0) != R(v1))
                    g.write<uint32_t>(p + 0xB0u, R.u32(v1)); // (bnel's delay slot)
                if (flowFlagSet(g, R) && !cutCommands(g, R, c, 0x00AD06B0u, 0x00ACFDBCu))
                    return Result::Resumed;
                break;
            case Ctl::Net:
                R.s32(v0, 0x005E0000u);
                R.s32(v0, kNetHooks);
                R.s32(a0, g.read<uint32_t>(kNetHooks + 12u));
                R.s32(v0, g.read<uint32_t>(kNetHooks + 8u));
                R.u64(a1, R(s0));
                PES6_CALLR_OR(0x00ACFD9Cu, Result::Resumed);
                keepCommands(g, R, true);
                break;
            default:
                break;
            }

            // ---- stage 2: the action handler of the class (+0x16)
            R.ze32(v0, g.read<uint8_t>(p + 0x16u));
            const ActionCase *hit = nullptr;
            for (const ActionCase &a : kActions)
            {
                R.s32(v1, a.cls);
                if (R(v0) == R(v1))
                {
                    hit = &a;
                    break;
                }
            }
            if (hit == nullptr && R(v0) != 0u)
                R.s32(v1, 7); // (the chain's last li before beqzl)
            R.u64(a0, R(s0));
            if (hit != nullptr && hit->hook != 0u)
            {
                R.s32(v0, kHi59);
                R.s32(v0, g.read<uint32_t>(kHi59 + hit->hook));
                PES6_CALLR_OR(hit->site, Result::Resumed);
            }
            else if (hit != nullptr)
                PES6_CALL_OR(hit->handler, hit->site, Result::Resumed);
            else if (R(v0) == 0u)
                PES6_CALL_OR(0x00ACA520u, 0x00AD0124u, Result::Resumed);
            else
                PES6_CALL_OR(0x009CD440u, 0x00AD0464u, Result::Resumed);

            // ---- stage 3: the countdowns
            for (const Countdown &k : kCountdowns)
            {
                R.ze32(v1, g.read<uint8_t>(p + k.field));
                if (R(v1) != 0u)
                {
                    R.s32(v1, R.u32(v1) - 1u);
                    g.write<uint8_t>(p + k.field, uint8_t(R.u32(v1))); // (b's delay slot)
                    PES6_BACK_OR(k.stub, k.next, Result::Resumed);
                }
            }
            R.u64(ra, g.read<uint64_t>(sp + 32));
            SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 16));
            SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
            R.s32(spr, sp + 48u);
            c->branch_pc = 0x00AD0710u; // (its jr ra)
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }
#undef PES6_CALL_OR
#undef PES6_CALLR_OR
#undef PES6_BACK_OR
    }

    void addActionRewrites()
    {
        // one tick of one player: the AI and the action handlers cost far more than the fast window (verify with
        // PES6_REWRITE_VERIFY_WINDOW=1)
        Rewrite tick{"Pes6Player_ActionTick", "actions", 0x00ACFAB0u, &actionTick, false, 400000, 20000, 64, 0, {}};
        tick.image = "game";
        tick.wholeRam = true;
        add(tick);
    }
}
