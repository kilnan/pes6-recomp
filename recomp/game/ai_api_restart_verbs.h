// The AI API's restart verbs (docs/AI_API.md §10): what a policy answers when a restart class's handler asks the
// taker's decision outside 0x96F290 (RestartAsk), typed, compiled into exactly the RestartIntent fields the game's own
// taker code writes. The kicks themselves (pass / lofted / shot commands from 0x96F290) are the on-ball verbs
// (ai_api_verbs.h). Fields a verb does not own (countdowns, the set-piece memory) are carried over as decided.
#pragma once
#include "ai_api.h"
#include "ai_api_verbs.h"

#include <cstdint>

namespace pes6::aiapi::rverbs
{
    enum class Kind : uint8_t
    {
        Hold,
        ThrowIn,   // receiver, stick, throw now
        GoalKick,  // receiver, the kick's direction
        PlacedAim, // receiver, the kick's direction, the two aim values +0x228/+0x22E [?]
        FirstTime, // receiver and kick command
        SetPiece,  // the set-piece code's memory only: nothing typed
    };
    struct RestartVerb
    {
        Kind kind = Kind::Hold;
        int16_t receiver = -1; // +0x48, -1 = keep
        int32_t kickDir = -1;  // +0x2E (0x10000 = full turn), -1 = keep
        int32_t dir2C = -1;    // +0x2C, -1 = keep
        bool command = false;  // write the stick / kick command words
        uint32_t buttons = 0, pressed = 0;
        int32_t aimA = -1, aimB = -1; // +0x228 / +0x22E, -1 = keep
    };
    // facing: +0x2C, the throw's direction (0x10000 = full turn; the game writes it in the tick of the throw)
    inline RestartVerb throwIn(uint8_t receiver, verbs::Dir d, bool now, int facing = -1)
    {
        RestartVerb v;
        v.kind = Kind::ThrowIn, v.receiver = receiver, v.command = true, v.dir2C = now ? facing : -1;
        v.buttons = now ? verbs::dirBits(d) | verbs::kBtnPass : 0u, v.pressed = v.buttons; // (before the throw: no command, as the game)
        return v;
    }
    inline RestartVerb goalKick(uint8_t receiver, uint16_t dir)
    {
        RestartVerb v;
        v.kind = Kind::GoalKick, v.receiver = receiver, v.kickDir = dir;
        return v;
    }
    inline RestartVerb placedAim(uint8_t receiver, uint16_t dir, int aimA = -1, int aimB = -1)
    {
        RestartVerb v;
        v.kind = Kind::PlacedAim, v.receiver = receiver, v.kickDir = dir, v.aimA = aimA, v.aimB = aimB;
        return v;
    }

    // the fields a verb owns (the rest: the taker code's bookkeeping, carried)
#define AIAPI_RVERB_OWNED(X) X(target) X(kickDir) X(dir2C) X(buttons) X(pressed) X(unk_228) X(unk_22E)

    inline void encode(const RestartVerb &v, RestartIntent &k)
    {
        if (v.kind == Kind::Hold || v.kind == Kind::SetPiece)
            return;
        if (v.receiver >= 0)
            k.target = uint8_t(v.receiver);
        if (v.kickDir >= 0)
            k.kickDir = uint16_t(v.kickDir);
        if (v.dir2C >= 0)
            k.dir2C = uint16_t(v.dir2C);
        if (v.command)
            k.buttons = v.buttons, k.pressed = v.pressed;
        if (v.aimA >= 0)
            k.unk_228 = uint16_t(v.aimA);
        if (v.aimB >= 0)
            k.unk_22E = uint16_t(v.aimB);
    }
    inline RestartVerb decode(RestartAsk ask, const RestartIntent &pre, const RestartIntent &post)
    {
        RestartVerb v;
        switch (ask)
        {
        case RestartAsk::ThrowIn: v.kind = Kind::ThrowIn; break;
        case RestartAsk::GoalKick: v.kind = Kind::GoalKick; break;
        case RestartAsk::PlacedAim: v.kind = Kind::PlacedAim; break;
        case RestartAsk::FirstTime: v.kind = Kind::FirstTime; break;
        default: v.kind = Kind::SetPiece; return v;
        }
        if (post.target != pre.target)
            v.receiver = post.target;
        if (post.kickDir != pre.kickDir)
            v.kickDir = post.kickDir;
        if (post.dir2C != pre.dir2C)
            v.dir2C = post.dir2C;
        if (post.buttons != pre.buttons || post.pressed != pre.pressed)
            v.command = true, v.buttons = post.buttons, v.pressed = post.pressed;
        if (post.unk_228 != pre.unk_228)
            v.aimA = post.unk_228;
        if (post.unk_22E != pre.unk_22E)
            v.aimB = post.unk_22E;
        return v;
    }
}
