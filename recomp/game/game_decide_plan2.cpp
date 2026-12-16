// The carrier's build-up policy. Reuse the private guest calls and the
// existing pass, shot and pressure actions in a single translation unit.
#include "game_plan2.cpp"

namespace pes6::rewrite {
namespace {
struct BuildUp : Plan2Tick {
    using Plan2Tick::Plan2Tick;
    using Step = Flow (Plan2Tick::*)();

    // A successful post and a scheduler checkpoint both end this sequence.
    // Only an undecided step can advance to the next priority.
    Flow untilDecision(std::initializer_list<Step> order) {
        for (auto step : order) {
            const auto outcome = (this->*step)();
            if (outcome != Flow::Next) return outcome;
        }
        return Flow::Next;
    }

    struct Lane {
        uint16_t heading;
        unsigned power, halfWidth, site;
    };
    Flow tryLane(Lane lane) {
        r.u64(a0, r(s2)); r.u64(a1, lane.heading);
        r.s32(a2, lane.power); r.s32(a3, lane.halfWidth);
        PES6_CALL(0x949020, lane.site);
        return r(v0) ? Flow::Leave : Flow::Next;
    }

    Flow findPassingLane() {
        const auto freeSector = uint16_t(r(s0));
        auto result = tryLane({freeSector, 80, 18432, 0x954E24});
        if (result != Flow::Next) return result;
        result = tryLane({halfOf(kAimHeading), 50, 14336, 0x954F80});
        if (result != Flow::Next) return result;

        // Each side has eight scored directions in a nine-byte row. Stop
        // at the first qualifying heading, preserving all three loop exits.
        constexpr unsigned levels = 3;
        for (unsigned level = 0; level < levels; ++level) {
            const bool home = side() == 0;
            const auto threshold = kHeadingThreshold + level;
            const auto scores = kHeadingListSide0 + (home ? 0 : 9);
            r.u64(s3, level); r.u64(v1, level); r.s32(v0, threshold);
            r.s32(a0, scores); r.s32(a1, 8); r.u64(a2, g.read<uint8_t>(threshold));
            PES6_CALL(0x952FE0, home ? 0x954FBC : 0x954FEC);
            const auto heading = uint16_t(r(v0));
            r.u64(s1, heading); r.u64(s4, heading); r.u64(v0, kNoHeading);
            if (heading != kNoHeading) {
                PES6_BACK(0x955000, 0x954E3C);
                return Flow::Next;
            }
            const bool another = level + 1 < levels;
            r.u64(s3, level + 1); r.u64(v0, another);
            if (another) PES6_BACK(0x955014, 0x954F94);
            else PES6_BACK(0x95501C, 0x954E3C);
        }
        return Flow::Next;
    }

    Flow settled() {
        const auto action = untilDecision({
            &Plan2Tick::shotPassOrCrossWhenHeld, &Plan2Tick::tryPressedPassOptions,
            &Plan2Tick::turnBackWhenTimerRan, &Plan2Tick::ownHalfBuildUpPass
        });
        if (action != Flow::Next) return action;
        const auto heading = uint16_t(r(s1));
        r.u64(s4, heading); r.u64(v0, kNoHeading);
        const auto pass = heading == kNoHeading ? findPassingLane() : passSearchWithHeading();
        return pass == Flow::Next ? pressureCheck() : pass;
    }

    Flow evaluate() {
        r.u64(s2, r(a0));
        const auto immediate = untilDecision({
            &Plan2Tick::startStage, &Plan2Tick::readAimSector,
            &Plan2Tick::letChooserAct, &Plan2Tick::switchPlanOrPassDice,
            &Plan2Tick::carryOnWhenOpen, &Plan2Tick::kickAheadOnSideFlag
        });
        if (immediate != Flow::Next) return immediate;
        const auto stage = wordOf(kStage); // +0x1E4, re-read after the chooser
        r.s32(v1, stage); r.s32(v0, 1);
        if (stage == 1) return settled();
        r.s32(v0, wordOf(kStageTimer)); // +0x1F4
        return releaseOrKickAhead();
    }
};

// Choose a plan-2 action, then search the best sector, current aim and
// three thresholds over the side's eight directions when no pass is set.
Result decideBuildUp(Guest &g) {
    Frame frame{g, 112, 96, 6, 0};
    if (!frame.enter()) return Result::Declined;
    if (BuildUp(g).evaluate() == Flow::Stopped) return Result::Resumed;
    return frame.restoreAndReturn(0x9550B0);
}
} // namespace

void addBuildUpDecisionRewrites() {
    Rewrite r{"Pes6Ai_CarrierPlan2Tick", "p2x", 0x954910, decideBuildUp,
              false, 400000, 50000, 4096, 1u << v0, {}};
    r.image = "game";
    r.wholeRam = true;
    add(r);
}
} // namespace pes6::rewrite
