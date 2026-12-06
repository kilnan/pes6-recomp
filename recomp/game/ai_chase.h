// The original AI's ball chase (decision 37 "go for the ball", also decision 41), rewritten readable (docs/GAME_AI.md
// §13): the tuning points a mod uses. Group aibhv (part of the "Classic AI, deciphered" variant: PES6_REWRITE=aiclassic).
// With the defaults the rewrites are the original (unit-level differential tests, docs/REWRITE.md §29-§30).
#pragma once
#include <cstdint>

namespace pes6::ai
{
    // 0x970590, the chase core: the switch between the ground chase (0x970BE0) and the header chase (0x970F70) [F code]
    struct ChaseTuning
    {
        int32_t cpuWaitFrames = 240;    // a CPU-kept man (+0x24 = 1) in class 7 at level 0 waits until the clock
                                        //   0x5926D8 reaches 0x2AE670(this) ticks (PAL: 200), and only for a loose ball
        float liftHeight = -128.0f;     // a ball in action 3 whose path height is at or above this (y grows down) ...
        int32_t liftSpeed = 4096;       //   ... or whose ball +0x50 is at least this: go up (ground -> air)
        uint8_t alwaysUpLevel = 3;      // level 0x591BBC (5 for a man not kept by the CPU) below this: always go up
        float wideBand = 6681.0f;       // ball action 6: the level test only while |ball z| is below this
        int32_t headBaseCm = 148;       // head height: -(headScale * (headBaseCm + squad +0x8C >> 2)) / headDiv
        int32_t headScale = 144;
        int32_t headDiv = 183;
        int32_t meetFrames = 224;       // air -> ground: the meeting frame (ball +0x68) must be below
                                        //   0x2AE670(0x2AE670(this)), or the table 0x5926DC[t] when t < tableBelow
        int32_t tableBelow = 33;
    };
    ChaseTuning &chaseTuning();

    // 0x970BE0, the ground chase: the action class it starts and the steering [F code]
    struct GroundChaseTuning
    {
        float leadTicks = 32.0f;        // the class-15/22/23 target: position + this x velocity (+0x9C/+0xA0)
        int32_t nearBelow = 0x14400;    // a ball man whose 0xAA3540 is below this starts class 15, else 22
        uint32_t runButtons = 0x40000;  // +0xB0 when a class is started (the stick is OR-ed in after)
    };
    GroundChaseTuning &groundChaseTuning();
}
