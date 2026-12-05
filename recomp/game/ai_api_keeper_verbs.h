// The AI API's keeper verbs (docs/AI_API.md §9): what a policy answers to each of the four questions the keeper's
// step 0x9E02F0 asks (KeeperAsk), typed, compiled into exactly the KeeperIntent fields the game's own keeper code
// writes for that answer. The fields a verb does not own are the layer's bookkeeping (random draws, countdowns,
// timers): carried over as decided by the policy (the reference: as the game decided them).
#pragma once
#include "ai_api.h"

#include <cstdint>

namespace pes6::aiapi::kverbs
{
    constexpr uint32_t kActs = 0x10000u; // +0xB0: the keeper acts (0x9BFEB0)

    // a keeper action as the choosers of 0x9DFF20 start it (dive, catch, punch, come out, hold the ball: the classes
    // 131..173, measured in the catalogue PES6_AIAPI_CAT, docs/AI_API.md §9.3)
    struct ActionStart
    {
        uint8_t cls = 0;
        int16_t action = 0;
        uint16_t motion = 0; // +0xA4 the motion (animation) id
        int32_t speed = 0;
        uint16_t heading = 0, moveDir = 0, dir2C = 0, dir2E = 0, u38 = 0;
        uint8_t target = 0, u50 = 0, u66 = 0;
        float atX = 0, atZ = 0; // +0x88/+0x8C
        uint16_t u94 = 0;
        uint32_t u98 = 0;
        int32_t u20 = 0;
    };

    // the Action question as a whole (0x9DFF20) or one of its four choosers (§13): the same answer, the action package
    inline bool isActionAsk(KeeperAsk a) { return a == KeeperAsk::Action || a == KeeperAsk::Hands || a == KeeperAsk::Dive || a == KeeperAsk::Claim || a == KeeperAsk::Save; }

    struct KeeperVerb
    {
        KeeperAsk ask = KeeperAsk::Count;
        bool hold = true;       // no answer of its own: the fields stay as they are
        bool act = false;       // Stance: act now (+0xB0 bit 0x10000)
        bool engaged = false;   // Stance: the answer 0x9BFEB0 returns (1 in 6.515 of 28.332 calls; not the same as the bit) [?]
        int16_t pointCase = -1; // React: the case of the point question (+0x4A), -1 = keep
        bool setPoint = false;  // React / Point: the point (the ball object's slot)
        float px = 0, py = 0, pz = 0;
        enum class Aim : uint8_t { Keep, Point, Explicit } aim = Aim::Keep; // Point: the run-to point +0x6C/+0x70
        float ax = 0, az = 0;
        bool setButtons = false; // React: the command word (bit 0x10000: act)
        uint32_t buttons = 0;
        bool start = false;     // Action: start an action (write its fields)
        bool started = false;   // Action: the answer 0x9DFF20 returns (1 = an action was started; the hold-the-ball path
                                // writes an action's fields and returns 0 [F: 1 call in the first 9.000 vblanks])
        bool stop = false;      // Hands (0xC51660): stop the chooser chain without an action (0x9DFF20 tests the low byte for 255)
        int64_t stopRet = 255;  // the value returned for it (as the game returned it)
        ActionStart a;
    };

    inline KeeperVerb stance(bool act, bool engaged = false)
    {
        KeeperVerb v;
        v.ask = KeeperAsk::Stance, v.hold = false, v.act = act, v.engaged = engaged;
        return v;
    }
    inline KeeperVerb react(int pointCase) { KeeperVerb v; v.ask = KeeperAsk::React, v.hold = false, v.pointCase = int16_t(pointCase); return v; }
    inline KeeperVerb position(float x, float z, float y = -28.0f)
    {
        KeeperVerb v;
        v.ask = KeeperAsk::Point, v.hold = false, v.setPoint = true, v.px = x, v.py = y, v.pz = z, v.aim = KeeperVerb::Aim::Point;
        return v;
    }
    inline KeeperVerb noAction(KeeperAsk ask = KeeperAsk::Action) { KeeperVerb v; v.ask = ask, v.hold = false; return v; }
    inline KeeperVerb stopChain(KeeperAsk ask = KeeperAsk::Hands, int64_t ret = 255)
    {
        KeeperVerb v = noAction(ask);
        v.stop = true, v.stopRet = ret;
        return v;
    }
    inline KeeperVerb startAction(const ActionStart &a, bool started = true, KeeperAsk ask = KeeperAsk::Action)
    {
        KeeperVerb v;
        v.ask = ask, v.hold = false, v.start = true, v.started = started, v.a = a;
        return v;
    }

    // the action package as it is in the keeper's record (to start a class whose handler works the rest out)
    inline ActionStart actionFrom(const KeeperIntent &k)
    {
        ActionStart a;
        a.cls = k.actionClass, a.action = k.action, a.motion = k.motion, a.speed = k.speed, a.heading = k.heading, a.moveDir = k.moveDir;
        a.dir2C = k.unk_02C, a.dir2E = k.unk_02E, a.u38 = k.unk_038, a.target = k.target, a.u50 = k.unk_050, a.u66 = k.unk_066;
        a.atX = k.unk_088, a.atZ = k.unk_08C, a.u94 = k.unk_094, a.u98 = k.unk_098, a.u20 = k.unk_020;
        return a;
    }
    // typed keeper actions (docs/AI_API.md §13), each an ActionStart the choosers of 0x9DFF20 also produce:
    //   save()   class 150 with action 0 and nothing else (measured: 0x9DFF20 starts it so for shots/high balls, the class
    //            handler in 0x9E02F0 = execution works out the save: the dive, the catch, the parry)
    //   ready    = stance(true): the keeper acts (+0xB0 = 0x10000 exactly): 0x9DFF20 (execution) then moves a CPU keeper
    //            in class 130 to 157, the "set" state from which the choosers start the actions
    inline KeeperVerb save(const KeeperIntent &now, KeeperAsk ask)
    {
        ActionStart a = actionFrom(now);
        a.cls = 150, a.action = 0;
        return startAction(a, true, ask);
    }

    // the fields each answer owns
#define AIAPI_KVERB_STANCE(X) X(buttons) X(unk_024) X(ret)
#define AIAPI_KVERB_REACT(X) X(pointCase) X(pointX) X(pointY) X(pointZ) X(buttons)
#define AIAPI_KVERB_POINT(X) X(pointX) X(pointY) X(pointZ) X(aimX) X(aimZ)
#define AIAPI_KVERB_ACTION(X)                                                                                          \
    X(actionClass) X(action) X(motion) X(speed) X(heading) X(moveDir) X(unk_02C) X(unk_02E) X(unk_038) X(target)       \
        X(unk_050) X(unk_066) X(unk_088) X(unk_08C) X(unk_094) X(unk_098) X(unk_020) X(ret)

    inline void encode(const KeeperVerb &v, KeeperIntent &k)
    {
        if (v.hold)
            return;
        switch (isActionAsk(v.ask) ? KeeperAsk::Action : v.ask)
        {
        case KeeperAsk::Stance:
            k.buttons = v.act ? (k.buttons | kActs) : (k.buttons & ~kActs);
            k.ret = v.engaged ? 1 : 0;
            break;
        case KeeperAsk::React:
            if (v.pointCase >= 0)
                k.pointCase = uint8_t(v.pointCase);
            if (v.setPoint)
                k.pointX = v.px, k.pointY = v.py, k.pointZ = v.pz;
            if (v.setButtons)
                k.buttons = v.buttons;
            break;
        case KeeperAsk::Point:
            if (v.setPoint)
                k.pointX = v.px, k.pointY = v.py, k.pointZ = v.pz;
            if (v.aim == KeeperVerb::Aim::Point)
                k.aimX = v.px, k.aimZ = v.pz;
            else if (v.aim == KeeperVerb::Aim::Explicit)
                k.aimX = v.ax, k.aimZ = v.az;
            break;
        case KeeperAsk::Action:
            k.ret = v.stop ? v.stopRet : v.started ? 1 : 0;
            if (v.start)
            {
                const ActionStart &a = v.a;
                k.actionClass = a.cls, k.action = a.action, k.motion = a.motion, k.speed = a.speed, k.heading = a.heading;
                k.moveDir = a.moveDir, k.unk_02C = a.dir2C, k.unk_02E = a.dir2E, k.unk_038 = a.u38, k.target = a.target;
                k.unk_050 = a.u50, k.unk_066 = a.u66, k.unk_088 = a.atX, k.unk_08C = a.atZ, k.unk_094 = a.u94, k.unk_098 = a.u98;
                k.unk_020 = a.u20;
            }
            break;
        default:
            break;
        }
    }

    // the verb kinds (the proof's counters): 0 hold, 1 stance (no), 2 stance (act), 3 react, 4 point, 5 no action, 6 action,
    // 7 stop the chain
    inline int kindOf(const KeeperVerb &v)
    {
        if (v.hold)
            return 0;
        if (v.stop)
            return 7;
        switch (isActionAsk(v.ask) ? KeeperAsk::Action : v.ask)
        {
        case KeeperAsk::Stance: return v.act ? 2 : 1;
        case KeeperAsk::React: return 3;
        case KeeperAsk::Point: return 4;
        case KeeperAsk::Action: return v.start ? 6 : 5;
        default: return 0;
        }
    }

    // the reverse, for the proof: the verb the game's keeper code expressed in one answer
    inline KeeperVerb decode(KeeperAsk ask, const KeeperIntent &pre, const KeeperIntent &post)
    {
        KeeperVerb v;
        switch (isActionAsk(ask) ? KeeperAsk::Action : ask)
        {
        case KeeperAsk::Stance: v = stance((post.buttons & kActs) != 0u, post.ret == 1); break;
        case KeeperAsk::React:
            v = react(post.pointCase);
            if (post.pointX != pre.pointX || post.pointY != pre.pointY || post.pointZ != pre.pointZ)
                v.setPoint = true, v.px = post.pointX, v.py = post.pointY, v.pz = post.pointZ;
            if (post.buttons != pre.buttons)
                v.setButtons = true, v.buttons = post.buttons;
            break;
        case KeeperAsk::Point:
            v = position(post.pointX, post.pointZ, post.pointY);
            if (post.aimX == pre.aimX && post.aimZ == pre.aimZ)
                v.aim = KeeperVerb::Aim::Keep;
            else if (post.aimX != post.pointX || post.aimZ != post.pointZ)
                v.aim = KeeperVerb::Aim::Explicit, v.ax = post.aimX, v.az = post.aimZ;
            break;
        case KeeperAsk::Action:
            if (post.ret == 1 || post.actionClass != pre.actionClass || post.action != pre.action || post.motion != pre.motion ||
                post.speed != pre.speed || post.heading != pre.heading || post.moveDir != pre.moveDir || post.unk_02C != pre.unk_02C ||
                post.unk_02E != pre.unk_02E || post.unk_038 != pre.unk_038 || post.target != pre.target || post.unk_050 != pre.unk_050 ||
                post.unk_066 != pre.unk_066 || post.unk_088 != pre.unk_088 || post.unk_08C != pre.unk_08C || post.unk_094 != pre.unk_094 ||
                post.unk_098 != pre.unk_098 || post.unk_020 != pre.unk_020)
            {
                ActionStart a;
                a.cls = post.actionClass, a.action = post.action, a.motion = post.motion, a.speed = post.speed, a.heading = post.heading;
                a.moveDir = post.moveDir, a.dir2C = post.unk_02C, a.dir2E = post.unk_02E, a.u38 = post.unk_038, a.target = post.target;
                a.u50 = post.unk_050, a.u66 = post.unk_066, a.atX = post.unk_088, a.atZ = post.unk_08C, a.u94 = post.unk_094, a.u98 = post.unk_098;
                a.u20 = post.unk_020;
                v = startAction(a, post.ret == 1, ask);
                if (post.ret != 0 && post.ret != 1)
                    v.stop = true, v.stopRet = post.ret; // (fields written and the chain stopped)
            }
            else if (post.ret != 0)
                v = stopChain(ask, post.ret);
            else
                v = noAction(ask);
            break;
        default: break;
        }
        return v;
    }
}
