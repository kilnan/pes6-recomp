// The AI API's on-ball verbs (docs/AI_API.md §6): what a policy tells the player on the ball, typed, and compiled into
// exactly the Intent fields the game's own AI writes for that action. Measured on a whole CPU-vs-CPU match
// (PES6_AIAPI_CAT, 8.769 on-ball calls of 0x96F290): on the ball the game's AI never writes the action class/action,
// the speed or the targets of the off-ball actions; it acts only through the pad-like commands, like a human:
//   +0xB0 buttons  the stick (4 direction bits, pitch-absolute) | 0x800 R1 sprint | 0x200 R2
//   +0xB4 pressed  one tick: 0x4000 X pass, 0x1000 TRIANGLE through ball, 0x2000 CIRCLE lofted ball / cross,
//                  0x8000 SQUARE shot; 0x800 / 0x200 taps of R1 / R2
//   +0x48 target   the receiver (written with the kick command; a shot keeps the old value)
//   +0x4C          the kick's variant (1, 2, 3 seen with passes, through balls and crosses) [?]
//   +0x6C/+0x70    the run-to point (rarely moved on the ball: 24 calls in the match)
// The execution layer (the class handlers: 2/19 dribble, 25 sprint dribble, 5 pass, 6 through, 9 lofted, 4 shot) turns
// these into the action; kick power and height are its own (no other field changes when the kick is ordered).
#pragma once
#include "ai_api.h"

#include <cstdint>

namespace pes6::aiapi::verbs
{
    // the stick, in pitch coordinates: E = +x (towards x = +13465), S = +z
    enum class Dir : uint8_t
    {
        None,
        N,
        NE,
        E,
        SE,
        S,
        SW,
        W,
        NW,
    };
    constexpr int16_t kOnBallDecision = 12; // 0xC661A0 (GAME_AI.md §2): the decision of every CPU player on the ball
    enum class Kick : uint8_t
    {
        None,
        Pass,    // X        0x4000
        Through, // TRIANGLE 0x1000
        Lofted,  // CIRCLE   0x2000 (long ball, cross)
        Shot,    // SQUARE   0x8000
    };
    constexpr uint32_t kBtnUp = 0x10u, kBtnRight = 0x20u, kBtnDown = 0x40u, kBtnLeft = 0x80u, kBtnDirs = 0xF0u;
    constexpr uint32_t kBtnR2 = 0x200u, kBtnR1 = 0x800u;
    constexpr uint32_t kBtnThrough = 0x1000u, kBtnLofted = 0x2000u, kBtnPass = 0x4000u, kBtnShot = 0x8000u;

    constexpr uint32_t dirBits(Dir d)
    {
        switch (d)
        {
        case Dir::N: return kBtnUp;
        case Dir::NE: return kBtnUp | kBtnRight;
        case Dir::E: return kBtnRight;
        case Dir::SE: return kBtnDown | kBtnRight;
        case Dir::S: return kBtnDown;
        case Dir::SW: return kBtnDown | kBtnLeft;
        case Dir::W: return kBtnLeft;
        case Dir::NW: return kBtnUp | kBtnLeft;
        default: return 0u;
        }
    }
    inline bool dirFromBits(uint32_t b, Dir &d)
    {
        for (int i = 0; i <= 8; ++i)
            if (dirBits(Dir(i)) == (b & kBtnDirs))
                return d = Dir(i), true;
        return false; // (opposite bits together: not a stick position)
    }
    // the 8-way stick position nearest a pitch direction (dx, dz); None for a zero vector
    inline Dir dirToward(float dx, float dz)
    {
        if (dx == 0.0f && dz == 0.0f)
            return Dir::None;
        const float ax = dx < 0 ? -dx : dx, az = dz < 0 ? -dz : dz;
        const int sx = ax > 0.4142f * az ? (dx > 0 ? 1 : -1) : 0, sz = az > 0.4142f * ax ? (dz > 0 ? 1 : -1) : 0;
        static const Dir k[3][3] = {{Dir::NW, Dir::W, Dir::SW}, {Dir::N, Dir::None, Dir::S}, {Dir::NE, Dir::E, Dir::SE}};
        return k[sx + 1][sz + 1];
    }
    constexpr uint32_t kickBit(Kick k)
    {
        return k == Kick::Pass ? kBtnPass : k == Kick::Through ? kBtnThrough : k == Kick::Lofted ? kBtnLofted : k == Kick::Shot ? kBtnShot : 0u;
    }

    // One tick of the player on the ball.
    struct OnBall
    {
        bool hold = false;     // no new command: the commands stay as they are (the AI's early exits)
        Dir dir = Dir::None;   // the stick: the dribble's direction (and the kick's)
        bool sprint = false;   // R1 held
        bool r2 = false;       // R2 held [?]
        uint32_t tap = 0;      // R1 / R2 tapped this tick (kBtnR1, kBtnR2)
        Kick kick = Kick::None;
        int16_t receiver = -1; // +0x48, -1 = keep
        int16_t variant = -1;  // +0x4C, -1 = keep
        bool runTo = false;    // move the run-to point
        float toX = 0, toZ = 0;
        // the decision the player is in (+0x1DD/+0x1DE, read by 9 execution functions): 12/1 is the game's "on the
        // ball" behaviour; -1 = keep
        int16_t decision = kOnBallDecision, substep = 1;
    };

    // the verbs a policy calls
    inline OnBall dribble(Dir d, bool sprint = false) { OnBall v; v.dir = d, v.sprint = sprint; return v; }
    inline OnBall pass(uint8_t receiver, Dir d, Kick kind = Kick::Pass, int variant = -1)
    {
        OnBall v;
        v.dir = d, v.kick = kind, v.receiver = receiver, v.variant = int16_t(variant);
        return v;
    }
    inline OnBall shoot(Dir d) { OnBall v; v.dir = d, v.kick = Kick::Shot; return v; }
    inline OnBall clear(Dir d) { OnBall v; v.dir = d, v.kick = Kick::Lofted, v.receiver = 0; return v; } // a lofted ball to nobody
    inline OnBall hold() { OnBall v; v.hold = true; return v; }

    // the Intent fields a verb owns; the rest of the Intent is not the on-ball action (the AI's own bookkeeping: the
    // decision, the positioning point, its counters)
    inline void encode(const OnBall &v, Intent &out)
    {
        if (!v.hold)
        {
            out.buttons = dirBits(v.dir) | (v.sprint ? kBtnR1 : 0u) | (v.r2 ? kBtnR2 : 0u);
            out.pressed = kickBit(v.kick) | v.tap;
        }
        if (v.receiver >= 0)
            out.target = uint8_t(v.receiver);
        if (v.variant >= 0)
            out.unk_04C = uint8_t(v.variant);
        if (v.runTo)
            out.aimX = v.toX, out.aimZ = v.toZ;
        if (v.decision >= 0)
            out.decision = uint8_t(v.decision);
        if (v.substep >= 0)
            out.substep = uint8_t(v.substep);
    }

    // the reverse, for the proof: the verb the game's AI expressed in one on-ball call (pre = the record before the
    // call, post = what it decided). false = not expressible as a verb (a field or a bit the verbs do not own).
    inline bool decode(const Intent &pre, const Intent &post, OnBall &v)
    {
        v = OnBall{};
        if (post.buttons == pre.buttons && post.pressed == pre.pressed)
            v.hold = true;
        else
        {
            if (post.buttons & ~(kBtnDirs | kBtnR1 | kBtnR2))
                return false;
            if (!dirFromBits(post.buttons, v.dir))
                return false;
            v.sprint = (post.buttons & kBtnR1) != 0u;
            v.r2 = (post.buttons & kBtnR2) != 0u;
            const uint32_t k = post.pressed & ~(kBtnR1 | kBtnR2);
            v.tap = post.pressed & (kBtnR1 | kBtnR2);
            v.kick = k == 0u ? Kick::None : k == kBtnPass ? Kick::Pass : k == kBtnThrough ? Kick::Through : k == kBtnLofted ? Kick::Lofted
                     : k == kBtnShot ? Kick::Shot : Kick(255);
            if (v.kick == Kick(255))
                return false;
        }
        if (post.target != pre.target)
            v.receiver = post.target;
        if (post.unk_04C != pre.unk_04C)
            v.variant = post.unk_04C;
        if (post.aimX != pre.aimX || post.aimZ != pre.aimZ)
            v.runTo = true, v.toX = post.aimX, v.toZ = post.aimZ;
        v.decision = post.decision, v.substep = post.substep;
        return true;
    }

    // the fields that are the on-ball action (reset to the record before re-encoding, so that anything the verbs do
    // not express shows up as a difference) and the AI's own bookkeeping (carried over as decided)
#define AIAPI_VERB_ACTION_FIELDS(X)                                                                                    \
    X(actionClass) X(action) X(unk_01A) X(target) X(unk_04C) X(unk_04E) X(unk_04F) X(unk_062) X(aimX) X(aimZ) X(unk_090)  \
        X(unk_09C) X(unk_0A0) X(unk_0AC) X(buttons) X(pressed) X(decision) X(substep)
}
