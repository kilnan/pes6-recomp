// Phase 4, "the code rewritten, one piece at a time" (docs/REWRITE.md): a game function translated by the recompiler
// (work/gen, func_XXXXXXXX) is replaced by C++ written by hand, with real names and the types of
// recomp/runtime/pes6_game_types.h. Each replacement is opt-in and checked against the original on the same state.
//
//   PES6_REWRITE=<list>          run the rewrites instead of the originals (all | group | hex address, comma separated)
//   PES6_REWRITE_VERIFY=<list>   differential check: on every call the original and the rewrite run on the same copy of
//                                the state and their effects are compared; the game always continues with the
//                                original's result, so a verified run is the same run as without the switch
//
// What a rewrite must reproduce (the contract, checked by PES6_REWRITE_VERIFY):
//   - result: every RAM byte the original writes above the stack pointer (globals, the caller's data), the return
//     registers, the callee-saved registers (s0-s7, gp, sp, fp, ra, f20-f31), pc, FCR31, VU0 CLIP flags;
//   - stack: the bytes the original leaves below sp (its frame and its callees' frames). Dead for the game, but part of
//     the RAM that the state hash and the save states see, so they are written as the original leaves them;
//   - time: the emulated cycles the original charges (8 per call, 32 per backward branch) and the guest calls it
//     makes, in order (the dispatch history), so the emulated clock and everything that follows from it stay the same;
//   - scratch: temporary registers (at, v0/v1 when not returned, a0-a3, t0-t9, f0-f19, VU0 vf/ACC, HI/LO) are compared
//     and reported, never required: no caller reads them after a call.
//
// Two ways to keep the emulated time identical:
//   - atomic (Rewrite::atomic): before running, the scheduler's fast path is checked for the whole cost (maxCycles):
//     no event, slice end or IOP turn can fall inside, so the original would not have stopped either; else the
//     original runs (counted as "gate");
//   - resumable: every place where the original can stop (a call, a backward branch) is a real checkpoint in the
//     rewrite too (Guest::call, Guest::backEdge with a resume pc); when it says "stop", the guest state is the one the
//     original has at that point, the rewrite returns and the rest runs in the original code (counted as "resumed").
#pragma once
#include "pes6_game_types.h"
#include "ps2_runtime.h"

#include <cstdint>
#include <cstring>
#include <vector>

namespace pes6::rewrite
{
    // the undo log of a differential check (rewrite.cpp); nothing when no check runs
    void recordUndo(uint8_t *rdram, uint32_t addr, uint32_t size);

    enum class Result
    {
        Done,     // finished, pc = ra
        Declined, // not handled (nothing changed): the original runs
        Resumed,  // stopped at a checkpoint or a call: the original continues from ctx->pc
    };
    struct NativeVariant;
    // The machine as a rewrite sees it: guest memory, registers, the emulated clock.
    class Guest
    {
    public:
        Guest(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) : rdram_(rdram), ctx_(ctx), rt_(rt), entryRa_(uint32_t(_mm_cvtsi128_si32(ctx->r[31]))) {}

        uint8_t *rdram() const { return rdram_; }
        R5900Context *ctx() const { return ctx_; }
        PS2Runtime *rt() const { return rt_; }

        // registers (low 32 bits, as the game's C code uses them)
        uint32_t reg(int r) const;
        uint64_t reg64(int r) const;
        __m128i reg128(int r) const { return ctx_->r[r]; }
        uint32_t sp() const { return reg(29); }
        float fpr(int f) const { return ctx_->f[f]; }

        // plain RAM only (no I/O, no scratchpad): isPlainRam() first, a rewrite declines otherwise
        static bool isPlainRam(uint32_t addr, uint32_t size);
        // reads: RAM, or the scratchpad (0x70000000, e.g. the draw code's matrices)
        template <class T>
        T read(uint32_t addr) const
        {
            if ((addr & 0xF0000000u) == 0x70000000u)
            {
                T v;
                std::memcpy(&v, scratchpad() + (addr & 0x3FFFu), sizeof(T));
                return v;
            }
            return game::guestRead<T>(rdram_, addr);
        }
        const uint8_t *scratchpad() const;
        template <class T>
        void write(uint32_t addr, const T &v)
        {
            recordUndo(rdram_, addr, sizeof(T));
            game::guestWrite(rdram_, addr, v);
        }
        void write64(uint32_t addr, uint64_t v) { write(addr, v); }
        void write128(uint32_t addr, __m128i v) { write(addr, v); }

        // FPU division as the recompiled div.s: the PS2 result and the sticky divide-by-zero flag of FCR31
        float fdiv(float a, float b);

        // time: a call the rewrite does itself (an inlined SDK routine): 8 cycles and its entry in the dispatch
        // history, as JAL does; backward branches of the original that the rewrite does not need to stop at
        void inlinedCall(uint32_t target);
        void backEdges(uint32_t n);
        // Include pending charges in the scheduler budget. A direct JAL is
        // permitted only while its exact native slot is still on top.
        bool canCharge(uint32_t edges, uint32_t calls = 0) const;
        bool linked(const NativeVariant &child) const;
        void direct(const NativeVariant &child); // after linked + canCharge, no further exits

        // a backward branch of the original where it can stop: the cycles so far are charged, then a real checkpoint;
        // true = stop now (pc set to resumePc: the caller returns and the original resumes there)
        bool backEdge(uint32_t resumePc);
        // a call of a guest function through the function table (so its own overrides and rewrites apply), as JAL at
        // callSite: ra = callSite + 8. The guest state must be the original's at that call (frame written, sp set).
        // false = the callee or the scheduler stopped: return at once, the original resumes at callSite + 8.
        bool call(uint32_t target, uint32_t callSite)
        {
            // These legacy wrappers pass the delay slot. Use the actual
            // JAL for both branch_pc and the return label, even on a yield.
            // Keep the pairs here so literal calls fold at compile time.
            if (isDelaySlot(target, callSite))
            {
                callSite -= 4;
                ctx_->branch_pc = callSite;
            }
            return dispatchCall(target, callSite);
        }
        // return to the caller (pc = ra): charges what is left
        void ret();
        // charge the cycles counted so far (before a real checkpoint or call)
        void flush();
        // hand the rest of the function to the original from one of its resume labels (a return address of one of its
        // calls, or a loop head: the `case 0x...:` of its switch in work/gen). The guest state must be the original's
        // at that label. Done when it returned to the caller, Resumed when it stopped.
        Result continueInOriginal(uint32_t label);
        void setOriginal(PS2Runtime::RecompiledFunction f) { orig_ = f; }

    private:
        static constexpr bool isDelaySlot(uint32_t target, uint32_t site)
        {
            switch (site)
            {
            case 0x94110C: case 0x9418A4: return target == 0x9B3070; // carrier shot
            case 0x94172C: return target == 0x9B34C0;
            case 0xA09300: return target == 0x997EB0; // second slot
            case 0xAA32A0: return target == 0x9B33A0; // side cell
            case 0xAA3B78: return target == 0x207390; // turn clip
            case 0xB865EC: return target == 0xBD3BA0; // late focus transition
            case 0xB865F8: return target == 0xBD3BE0;
            default: return false;
            }
        }
        bool dispatchCall(uint32_t target, uint32_t callSite);
        uint8_t *rdram_;
        R5900Context *ctx_;
        PS2Runtime *rt_;
        uint32_t cycles_ = 0, checkpoints_ = 0;
        PS2Runtime::RecompiledFunction orig_ = nullptr;
        uint32_t entryRa_;
    };

    using RewriteFn = Result (*)(Guest &);

    // A variant shares the registered name, address and verifier contract.
    // slot is a host registry index, never stored in guest memory.
    struct NativeVariant
    {
        uint32_t pc;
        const char *group;
        RewriteFn run;
        int slot = -1;
    };
    NativeVariant *nativeMatch(uint32_t pc);
    NativeVariant *nativeTables(uint32_t pc);
    NativeVariant *nativeClock(uint32_t pc);

    struct Region
    {
        uint32_t addr, size;
    };

    struct Rewrite
    {
        const char *name;        // the game's name for it (or what it does)
        const char *group;       // PES6_REWRITE=<group>
        uint32_t addr;           // the original
        RewriteFn run;
        bool atomic;             // see above: runs whole after the fast-path check, else falls back to the original
        uint32_t maxCycles;      // an upper bound of the emulated cycles of one call, callees included
        uint32_t maxCheckpoints; // ... and of the checkpoints (PS2X_REALTIME probe)
        uint32_t stackBytes;     // how far below sp the original and its callees write
        uint32_t returns;        // result registers: bit 2 = v0, bit 3 = v1
        std::vector<Region> writes; // the RAM it may write besides the stack (checked against a whole-RAM compare)
        // optional: a tighter bound for this call from the state at entry (the fast-path check is then less often
        // refused near an IOP turn or an event)
        uint32_t (*cyclesFor)(const uint8_t *rdram, const R5900Context *ctx) = nullptr;
        // the overlay the function belongs to (pes6_images.cpp names: "game", ...); nullptr = the resident ELF. An
        // overlay's rewrite is installed each time the overlay is activated (onImageActivated)
        const char *image = nullptr;
        // the check compares (and restores) the whole RAM at every call: for functions that write more than the
        // declared regions, e.g. those handing their tail to the original (continueInOriginal)
        bool wholeRam = false;
        // bytes it writes through the pointers in a0..a3 (outputs in the caller's frame), checked as declared regions
        uint8_t argOutBytes[4] = {0, 0, 0, 0};
        // the check stops both legs when they call one of these functions (docs/REWRITE.md §21): for functions whose
        // tail does I/O (DMA kicks, hardware waits) that the check cannot run twice. The call is dispatched (8 cycles,
        // the dispatch history) and stopped as a checkpoint at that dispatch would stop it (pc = the callee, ra = the
        // return label); the legs are compared there and the game continues from the original's stop. Like the windowed
        // check, a run with these stops is not the reference run (the scheduler's round trip costs cycles).
        std::vector<uint32_t> stopAt;
        // ... and these, read from the state at entry (e.g. the functions of a task list)
        void (*stopTargets)(const uint8_t *rdram, std::vector<uint32_t> &out) = nullptr;
        // more RAM it writes, from the state at entry (e.g. through a pointer in a register argOutBytes does not cover)
        void (*regionsFor)(const uint8_t *rdram, const R5900Context *ctx, std::vector<Region> &out) = nullptr;
    };

    // pes6_rewrite.cpp: the registry and the switches. installRewrites runs before the other overrides
    // (pes6_overrides.cpp), so their wrappers sit on top of the rewrites.
    void add(const Rewrite &r);
    void installRewrites(PS2Runtime &runtime);
    // pes6_images.cpp, after an overlay's table entries are written: (re)installs that overlay's rewrites
    void onImageActivated(PS2Runtime &runtime, const char *image);

    // game_camera.cpp, game_hud.cpp
    void addCameraRewrites();
    void addHudRewrites();
    void addCullRewrites();  // game_cull.cpp
    void add2dRewrites();    // game_2d.cpp
    void addSceneRewrites(); // game_scene.cpp
    void addLibmRewrites();  // game_libm.cpp
    void addBallRewrites();  // game_ball.cpp
    void addPlayerRewrites(); // game_players.cpp
    void addActionRewrites(); // game_actions.cpp
    void addMotionRewrites(); // game_motion.cpp
    void addAnimRewrites();   // game_anim.cpp
    void addAnim2Rewrites();  // game_anim2.cpp
    void addFoulRewrites();   // game_fouls.cpp
    void addAdxstmRewrites(); // cri_adxstm.cpp
    void addClass24Rewrites(); // game_class24.cpp
    void addFrameRewrites();  // game_frame.cpp
    void addClass7Rewrites(); // game_class7.cpp
    void addClass253Rewrites(); // game_class253.cpp
    void addClass2Rewrites(); // game_class2.cpp
    void addClass43Rewrites(); // game_class43.cpp
    void addClass5Rewrites(); // game_class5.cpp
    void addLogic1Rewrites(); // game_logic1.cpp
    void addClass4Rewrites(); // game_class4.cpp
    void addLogic2Rewrites(); // game_logic2.cpp
    void addClass14Rewrites(); // game_class14.cpp
    void addLogic3Rewrites(); // game_logic3.cpp
    void addClass0Rewrites(); // game_class0.cpp
    void addLogic4Rewrites(); // game_logic4.cpp
    void addClass12Rewrites(); // game_class12.cpp
    void addM1Rewrites(); // game_m1.cpp
    void addRunDecisionRewrites(); // game_decide_run.cpp
    void addLocomotionRewrites(); // game_locomotion.cpp
    void addMotionKeyRewrites(); // game_motion_keys.cpp
    void addSequenceCheckRewrites(); // game_sequence_checks.cpp
    void addMatchMetricRewrites(); // game_match_metrics.cpp
    void addMatchStepRewrites(); // game_match_steps.cpp
    void addPlayerSampleRewrites(); // game_player_samples.cpp
    void addChaserPairRewrites(); // game_chaser_pair.cpp
    void addPlayDecisionRewrites(); // game_play_decisions.cpp
    Result nativeRoster(Guest &); // game_native_roster.cpp, included by game_native_match.cpp
    void addControlRewrites(); // game_control.cpp
    void addMotionStartRewrites(); // game_motionstart.cpp
    void addInterventionDecisionRewrites(); // game_decide_intervention.cpp
    void addKeeper10Rewrites(); // game_keeper10.cpp
    void addKeeper9Rewrites(); // game_keeper9.cpp
    void addKeeper8Rewrites(); // game_keeper8.cpp
    void addKeeper7Rewrites(); // game_keeper7.cpp
    void addKeeper6Rewrites(); // game_keeper6.cpp
    void addKeeper5Rewrites(); // game_keeper5.cpp
    void addKeeper4Rewrites(); // game_keeper4.cpp
    void addKeeper3Rewrites(); // game_keeper3.cpp
    void addKeeper2Rewrites(); // game_keeper2.cpp
    void addJobs2Rewrites(); // game_jobs2.cpp
    void addForwardRunnerRewrites(); // game_forward.cpp
    void addKeeperRewrites(); // game_keeper.cpp
    void addCarrierTickRewrites(); // game_carriertick.cpp
    void addAtoms4Rewrites(); // game_atoms4.cpp
    void addAtoms3Rewrites(); // game_atoms3.cpp
    void addAtoms2Rewrites(); // game_atoms2.cpp
    void addAtoms1Rewrites(); // game_atoms1.cpp
    void addRequestRewrites(); // game_requests.cpp
    void addPlan1Rewrites(); // game_plan1.cpp
    void addPlan3Rewrites(); // game_plan3.cpp
    void addPlan14Rewrites(); // game_plan14.cpp
    void addPlan0Rewrites(); // game_plan0.cpp
    void addPlan12Rewrites(); // game_plan12.cpp
    void addPlanPickRewrites(); // game_planpick.cpp
    void addBuildUpDecisionRewrites(); // game_decide_plan2.cpp
    void addC07Rewrites(); // game_c07.cpp
    void addC06Rewrites(); // game_c06.cpp
    void addC05Rewrites(); // game_c05.cpp
    void addC04Rewrites(); // game_c04.cpp
    void addC03Rewrites(); // game_c03.cpp
    void addC02Rewrites(); // game_c02.cpp
    void addC01Rewrites(); // game_c01.cpp
    void addW29Rewrites(); // game_w29.cpp
    void addW28Rewrites(); // game_w28.cpp
    void addW27Rewrites(); // game_w27.cpp
    void addW26Rewrites(); // game_w26.cpp
    void addW25Rewrites(); // game_w25.cpp
    void addW24Rewrites(); // game_w24.cpp
    void addW23Rewrites(); // game_w23.cpp
    void addW22Rewrites(); // game_w22.cpp
    void addW21Rewrites(); // game_w21.cpp
    void addW20Rewrites(); // game_w20.cpp
    void addW19Rewrites(); // game_w19.cpp
    void addW18Rewrites(); // game_w18.cpp
    void addW17Rewrites(); // game_w17.cpp
    void addW16Rewrites(); // game_w16.cpp
    void addW15Rewrites(); // game_w15.cpp
    void addW14Rewrites(); // game_w14.cpp
    void addW13Rewrites(); // game_w13.cpp
    void addW12Rewrites(); // game_w12.cpp
    void addW11Rewrites(); // game_w11.cpp
    void addW10Rewrites(); // game_w10.cpp
    void addW09Rewrites(); // game_w09.cpp
    void addW08Rewrites(); // game_w08.cpp
    void addW07Rewrites(); // game_w07.cpp
    void addW06Rewrites(); // game_w06.cpp
    void addW05Rewrites(); // game_w05.cpp
    void addW04Rewrites(); // game_w04.cpp
    void addW03Rewrites(); // game_w03.cpp
    void addW02Rewrites(); // game_w02.cpp
    void addW01Rewrites(); // game_w01.cpp
    void addM13Rewrites(); // game_m13.cpp
    void addM12Rewrites(); // game_m12.cpp
    void addS13Rewrites(); // game_s13.cpp
    void addM11Rewrites(); // game_m11.cpp
    void addM10Rewrites(); // game_m10.cpp
    void addS12Rewrites(); // game_s12.cpp
    void addS11Rewrites(); // game_s11.cpp
    void addM9Rewrites(); // game_m9.cpp
    void addM8Rewrites(); // game_m8.cpp
    void addS10Rewrites(); // game_s10.cpp
    void addM7Rewrites(); // game_m7.cpp
    void addM6Rewrites(); // game_m6.cpp
    void addS9Rewrites(); // game_s9.cpp
    void addS8Rewrites(); // game_s8.cpp
    void addM5Rewrites(); // game_m5.cpp
    void addM4Rewrites(); // game_m4.cpp
    void addS7Rewrites(); // game_s7.cpp
    void addS6Rewrites(); // game_s6.cpp
    void addM3Rewrites(); // game_m3.cpp
    void addS5Rewrites(); // game_s5.cpp
    void addS4Rewrites(); // game_s4.cpp
    void addM2Rewrites(); // game_m2.cpp
    void addS3Rewrites(); // game_s3.cpp
    void addS2Rewrites(); // game_s2.cpp
    void addS1Rewrites(); // game_s1.cpp
    void addH7Rewrites(); // game_h7.cpp
    void addH6Rewrites(); // game_h6.cpp
    void addH5Rewrites(); // game_h5.cpp
    void addH1Rewrites(); // game_h1.cpp
    void addH2Rewrites(); // game_h2.cpp
    void addH3Rewrites(); // game_h3.cpp
    void addH4Rewrites(); // game_h4.cpp
    void addAiRewrites();     // game_ai.cpp
    void addSwitchRewrites(); // game_switch.cpp
    void addAiPositioningRewrites(); // ai_positioning.cpp
    void addAiTeamRewrites();        // ai_team.cpp
    void addAiBehaviourRewrites();   // ai_behaviours.cpp
    void addAiDecisionRewrites();    // ai_decision.cpp
    void addAiMarkingRewrites();     // ai_marking.cpp
    void addAiChaseRewrites();       // ai_chase.cpp
    void addAiJobsRewrites();        // ai_jobs.cpp
    void addAiRolesRewrites();       // ai_roles.cpp
    void addAiBehaviour2Rewrites();  // ai_behaviours2.cpp
    void addAiAirRewrites();         // ai_air.cpp
    void addAiTasksRewrites();       // ai_tasks.cpp
    void addAiThreatRewrites();      // ai_threat.cpp
    void addAiFreekickRewrites();    // ai_freekick.cpp
    void addAiAssignRewrites();      // ai_assign.cpp

    // unit_test.cpp: unit-level differential tests (docs/REWRITE.md §29). Capture of real inputs during a run
    // (PES6_UNIT_CAPTURE), replayed offline through the differential check (pes6_headless --unit)
    void unitCaptureInstall(PS2Runtime &runtime);
    void unitCaptureOnImage(PS2Runtime &runtime, const char *image);
    int unitReplay(const char *elf, const char *dir, const char *list);
    // branch coverage of a rewrite's paths in the unit tests: a rewrite counts the paths it takes (Coverage::hit) and
    // the replay prints them, so the samples are seen to reach every branch
    struct Coverage
    {
        const char *name;              // the rewrite
        const char *const *paths;      // path names
        uint64_t *hits;                // counters, one per path
        int count;
        Coverage(const char *n, const char *const *p, uint64_t *h, int c);
    };
    // rewrite.cpp: prints the final [rewrite] report; returns the comparisons that differed (compared = all of them)
    uint64_t verifySummary(uint64_t &compared);
}
