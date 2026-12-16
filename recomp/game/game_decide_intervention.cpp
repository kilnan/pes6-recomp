// Entry policy for 0xA26180. Compile the existing low-level actions in this
// translation unit so the original Frame, Flow and private helpers stay local.
#include "game_intervene.cpp"

namespace pes6::rewrite {
namespace {
struct InterventionDecision : Intervene {
    using Intervene::Intervene;
    struct Chasers {
        uint8_t first, second;
        bool includes(uint8_t id) const { return first == id || second == id; }
        uint8_t other(uint8_t id) const { return first == id ? second : first; }
    };
    Chasers selected(uint8_t teamSide) const {
        const auto pair = kSelectedPair + 2 * teamSide;
        return {u8(pair), u8(pair + 1)};
    }

    // +0x110 is a square, +0x114 is the linear range. Keepers and anyone
    // within eight metres are considered even outside the selected pair.
    Flow eligibleChaser() {
        const auto role = u8(me() + kRole);
        r.u64(v0, role);
        if (!role) return Flow::Next;
        const auto range = u32(me() + kBallRange);
        r.s32(v0, range);
        r.u64(at, range <= 8 * 256);
        if (range <= 8 * 256) return Flow::Next;
        const auto id = u8(me() + kId);
        const auto pair = selected(side());
        r.s32(a0, side() * 2);
        r.u64(v1, id);
        r.u64(v0, id == pair.first ? pair.first : pair.second);
        return pair.includes(id) ? Flow::Next : leaveWith(0);
    }

    Flow yieldToFirstChaser() {
        r.u64(a0, side()); r.u64(a1, r(s4)); r.u64(a2, 0);
        PES6_CALL(kNearestEligiblePair, 0xA26798);
        // Refresh can reorder the pair. Even the record for id 255 has a
        // specific fallback slot, and recordOfId handles its HI/LO effects.
        const auto pair = selected(side());
        const auto id = u8(me() + kId);
        const bool first = id == pair.first;
        const auto mate = recordOfId(pair.other(id));
        const auto offset = mate - kMatchPlayers;
        r.u64(v0, id); r.u64(v1, pair.first);
        r.s32(a2, offset / kMatchPlayerSize); r.s32(a1, offset);
        r.s32(a0, kMatchPlayers); r.s32(s1, mate);
        if (first) PES6_BACK(0xA26890, 0xA267F4);

        const auto action = u8(mate + kClass);
        r.u64(a1, action); r.s32(a0, 13);
        r.u64(s6, u16(me() + kApproachHeading));
        if (first || action != 13) return Flow::Next;

        // A newly started tackle gets priority regardless of distance.
        const auto motion = u32(mate + kInfo);
        r.s32(v1, motion); r.s32(v0, 0x40400000);
        c->f[0] = 3.f; c->f[1] = f32(motion + 0x38);
        if (r.compare(FPU_C_OLT_S(c->f[1], 3.f))) return leaveWith(0);
        constexpr unsigned metreSquared = 256 * 256;
        const auto separation = u32(me() + kDistanceSqTo + 4 * u8(mate + kId));
        r.u64(v0, separation); r.u64(at, separation <= metreSquared);
        return separation <= metreSquared ? leaveWith(0) : Flow::Next;
    }

    Flow looseBall() {
        const auto owner = holder();
        r.u64(v0, owner);
        if (owner) return Flow::Next;
        const auto controlled = [&] {
            auto control = u8(me() + kControlState);
            r.u64(v0, control);
            return control != 0;
        };
        if (controlled()) {
            r.u64(a0, r(s4));
            PES6_CALL(kTrySlideTackle, 0xA2661C);
            if (r(v0)) return leaveWith(1);
            PES6_BACK(0xA26624, 0xA2636C);
        }
        // The slide attempt may have changed control. Re-read it before
        // using the 16-frame projection onto the own goal line.
        if (controlled()) return clearBallRollingAtGoal();
        const bool nearLine = r.s(s0) < 256;
        r.u64(v0, nearLine);
        if (nearLine) return clearBallRollingAtGoal();
        r.u64(a0, r(s4));
        PES6_CALL(kControlStatus, 0xA26384);
        if (!r(v0)) return clearBallRollingAtGoal();
        const auto action = u8(me() + kClass);
        r.u64(v1, action); r.s32(v0, 15);
        return action == 15 ? clearBallRollingAtGoal() : Flow::Next;
    }

    Flow defendGoal() {
        ballDistanceFromOwnGoalLine();
        PES6_TRY(looseBall());
        PES6_TRY(cpuKeptHoldsBack());
        const bool padControlled = r(a1) == 0;
        selectOpposingMan();
        return padControlled ? padManNearOwnGoal() : cpuKeptNearOwnGoal();
    }

    Flow challenge() {
        bool aligned = false;
        PES6_TRY(nearBallAlignedWithKick(aligned));
        if (!aligned) {
            PES6_TRY(ballOffTheKickLine());
            PES6_TRY(chooseTackleHeading());
            return tackleGates();
        }
        PES6_TRY(committedChallenge());
        PES6_TRY(planTheRun());
        return closeInOnTheBall();
    }

    Flow evaluate() {
        PES6_TRY(ballIsLive());
        PES6_TRY(opposingManInLine());
        PES6_TRY(ballWithinReach());
        PES6_TRY(defendGoal());
        PES6_TRY(eligibleChaser());
        PES6_TRY(yieldToFirstChaser());
        PES6_TRY(sampleBallAhead17());
        PES6_TRY(ballRollingIntoOwnGoal());
        PES6_TRY(partnerCloserAndInLine());
        PES6_TRY(opponentKickHeading());
        PES6_TRY(contestedOrLooseBall());
        PES6_TRY(distanceGates());
        PES6_TRY(opponentPlaysTheBall());
        PES6_TRY(ballAgainstKickLine());
        PES6_TRY(whoIsNearTheBall());
        PES6_TRY(blockTheLine());
        PES6_TRY(pointOnTheKickLine());
        const bool postImmediately = r(s5) != 0;
        if (!postImmediately) return challenge();
        PES6_TRY(postAtPoint(0xA277E0, s2, true));
        return leaveWith(1);
    }
};

// Defend the goal, resolve priority between the two chasers and select a
// block or a tackle from the projected kick line.
Result decideIntervention(Guest &g) {
    Frame frame{g, 368, 160, 9, 2};
    if (!frame.enter()) return Result::Declined;
    if (InterventionDecision(g).evaluate() == Flow::Stopped) return Result::Resumed;
    return frame.restoreAndReturn(0xA28608);
}
} // namespace

void addInterventionDecisionRewrites() {
    Rewrite r{"Pes6Player_TryBallIntervention", "ivx", 0xA26180, decideIntervention,
              false, 400000, 50000, 4096, 1u << v0, {}};
    r.image = "game";
    r.wholeRam = true;
    add(r);
}
} // namespace pes6::rewrite
