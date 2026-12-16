// Running decision for 0xAF8870. Keep the low-level clip implementations
// and their private frame helpers in the same translation unit.
#include "game_runmotion.cpp"

namespace pes6::rewrite {
namespace {
struct RunDecision : RunningMotion {
    using RunningMotion::RunningMotion;

    struct Request {
        uint64_t player, aim, bearing, speedLimit, distance;
    };

    // The full incoming values have to survive a scheduler stop. After
    // steering, s3 contains the new travel heading in 16-bit turn units.
    Flow prepare(const Request &input) {
        p = uint32_t(input.player);
        r.u64(s6, input.distance); r.u64(s4, input.player);
        r.u64(s3, input.aim); r.u64(s2, input.bearing);
        r.u64(a2, input.distance); r.u64(s0, input.speedLimit);
        PES6_CALL(0xAFF630, 0xAF88B0);
        if (r(v0)) return Flow::Leave;

        constexpr unsigned maximumStep = 512;
        r.u64(a0, rd16(p + kMoveDir)); r.u64(a1, input.aim); r.s32(a2, maximumStep);
        PES6_CALL(0x9B32D0, 0xAF88C8);
        const auto steered = uint16_t(r(v0));
        r.u64(s3, steered);

        const auto penalty = 12 * rd8(p + kAgility);
        r.u64(a0, input.speedLimit); r.s32(v0, kFullSpeedLimit);
        r.s32(v1, penalty); r.s32(a1, kFullSpeedLimit - penalty);
        PES6_CALL(0xA13E50, 0xAF88EC);
        const auto capped = r(v0);
        r.u64(s0, capped); r.u64(a0, input.player); r.u64(a1, capped);
        PES6_CALL(0xA9B270, 0xAF88FC);
        r.u64(s1, r(v0)); // speed available after accounting for the nearest opponent

        r.u64(a0, input.bearing); r.u64(a1, steered);
        PES6_CALL(0x9B30B0, 0xAF890C);
        const auto gap = uint16_t(r(v0));
        loadRecord(a0);
        r.u64(s5, gap); r.u64(s8, gap);
        return Flow::Next;
    }

    // Only the matched id (763 on a miss) survives the guest compare chain.
    Flow advance(unsigned clip) {
        r.u64(v0, clip); r.s32(v1, clip);
        switch (clip) {
        case 182: return turn182();
        case 39: case 42: case 554: case 692: case 52: case 51:
            return carrierTurnClips();
        case 103: return run103();
        case 104: return run104();
        case 105: return run105();
        case 106: case 109: return run109or106();
        case 107: return run107();
        case 108: return run108();
        case 110: return run110();
        case 367: return turn367();
        case 3: return reverse3();
        case 19: return clip19();
        case 193: return clip193();
        case 700: return clip700();
        case 282: return clip282();
        case 188: return clip188();
        case 187: return clip187();
        case 183: return clip183();
        case 194: case 195: case 196: case 197: case 43: case 45:
            return directionalTurns();
        case 49: return clip49();
        case 24: return clip24();
        case 408: case 18: return clip408or18();
        case 36: return clip36();
        case 763: return clip763();
        default:
            r.s32(v1, 763); r.u64(a1, rd16(p + kFacing));
            return Flow::Decide;
        }
    }

    Flow chooseTurn() {
        const auto heading = r(s3);
        r.u64(a1, rd16(p + kFacing)); r.u64(a0, heading);
        PES6_CALL(0x9B3070, 0xAF9A54);
        const auto error = uint16_t(r(v0));
        r.u64(a1, rd16(p + kFacing)); r.u64(s7, error); r.u64(a0, r(s2));
        PES6_CALL(0x9B3070, 0xAF9A64); // bearing gap, still a checkpoint
        const auto state = rd16(p + kTurnState);
        r.u64(v1, state);
        if (state != kTurnStateRight && state != kTurnStateLeft) {
            r.s32(v0, kTurnStateLeft); r.u64(a0, rd16(p + kFacing));
            return afterTurnState();
        }
        // A running turn needs a small steering error, enough speed and
        // travel within 45 degrees of the body.
        r.u64(v0, error); r.u64(at, error < kBand28);
        if (error >= kBand28) return clearTurnState();
        const auto speed = int32_t(rd32(p + kSpeed));
        r.s32(v0, speed); r.u64(at, speed <= 2048);
        if (speed <= 2048) return clearTurnState();
        r.u64(a1, rd16(p + kMoveDir)); r.u64(a0, rd16(p + kFacing));
        PES6_CALL(0x9B30B0, 0xAF9AB4);
        const auto drift = uint16_t(r(v0));
        r.u64(v0, drift); r.u64(at, drift < 32);
        if (drift >= 32) return clearTurnState();
        r.u64(a0, r(s4)); r.u64(a1, error); r.u64(a2, heading);
        PES6_CALL(0xA0CFA0, 0xAF9AD4);
        return r(v0) ? startTurnToHeading(0xAFA220) : chooseTransitionClip();
    }

    Flow evaluate() {
        const Request request{r(a0), r(a1), r(a2), r(a3), r(t0)};
        const auto setup = prepare(request);
        if (setup != Flow::Next) return setup;
        const auto keep = advance(rd16(r.u32(a0) + kRecMotion));
        return keep == Flow::Decide ? chooseTurn() : keep;
    }
};

// Continue the active turn, steer and cap speed, then advance the live
// running clip or choose a transition using the heading error.
Result decideRun(Guest &g) {
    Frame frame{g, 176, 144, 9, 0};
    if (!frame.enter()) return Result::Declined;
    if (RunDecision(g).evaluate() == Flow::Stopped) return Result::Resumed;
    return frame.restoreAndReturn(0xAFAF58);
}
} // namespace

void addRunDecisionRewrites() {
    Rewrite r{"Pes6Player_UpdateRunningMotion", "rmx", 0xAF8870, decideRun,
              false, 400000, 50000, 4096, (1u << v0) | (1u << v1), {}};
    r.image = "game";
    r.wholeRam = true;
    add(r);
}
} // namespace pes6::rewrite
