// Prototype (docs/MOD_AI.md): the interface an alternative AI ("mod AI") plugs into. NOT in the normal build.
//   read : Snapshot, a read-only copy of the match state taken at the start of each match tick (0xAD0A20)
//   write: PadIntent, what a human would do with a controller (stick + buttons), fed into a virtual pad
// The game then turns the pad into the player's intent (0x99E470), actions, animations, physics and rules, exactly as
// for a human, so the policy cannot break the game's invariants (it can only play badly).
#pragma once
#include <cstdint>

namespace pes6::modai
{
    struct PlayerSnap
    {
        uint8_t id = 0;          // 1..22 (1-11 home, 12-22 away)
        uint8_t team = 0;        // +0x12
        uint8_t active = 0;      // info+0x2C != 0: on the pitch this tick
        uint8_t controller = 8;  // +0x47: pad 0..7, 8 = CPU
        uint8_t actionClass = 0; // +0x16 (7 = ball at feet)
        int16_t goalDir = 0;     // +0x14: +1/-1, the goal it attacks is at x = 13465 * goalDir
        float x = 0, y = 0, z = 0; // +0xE0/+0xE4/+0xE8 (about 255 units per metre, x = the long axis)
        int32_t speed = 0;       // +0x1C, 1/256 unit per tick
        uint16_t heading = 0, moveDir = 0; // +0x26 / +0x28 (0x10000 = full turn)
    };
    struct BallSnap
    {
        float x = 0, y = 0, z = 0; // +0x10.. (y negative = up, -28 on the ground)
        int32_t speed = 0;         // +0x50
        uint16_t dir = 0;          // +0x58
        uint8_t state = 0;         // +0x62: 0 dead, 1 air, 2 rolling, 3 at feet, 4 placed
    };
    struct Snapshot
    {
        uint64_t tick = 0;        // match ticks seen by the hook
        uint8_t setPiece = 0;     // 0x591F24: 0 open play, else the restart under way
        uint8_t feetOwner = 0;    // 0x591E4C: the player the ball is attached to (0 none)
        uint8_t lastTouch = 0;    // 0x591E57
        uint16_t cameraQuarter = 0; // 0x59274A (the game turns the pad by it)
        int16_t goalsLeft = 0, goalsRight = 0, minutes = 0, seconds = 0; // HUD copies (0xCCBD04..)
        BallSnap ball;
        PlayerSnap p[23];         // index = id (0 = referee, unused)
    };
    // the controller a policy drives: stick in [-1, 1] on screen axes (x right, y down), PS2 buttons (active high,
    // libpad bits: 0x4000 CROSS, 0x8000 SQUARE, 0x2000 CIRCLE, 0x1000 TRIANGLE, 0x0800 R1, ...)
    struct PadIntent
    {
        float sx = 0, sy = 0;
        uint16_t buttons = 0;
    };
    // a world direction (dx, dz) for a policy that thinks in pitch coordinates: the host maps it to the stick
    struct WorldIntent
    {
        float dx = 0, dz = 0;  // 0, 0 = stick at rest
        uint16_t buttons = 0;
    };
    class Policy
    {
    public:
        virtual ~Policy() = default;
        virtual const char *name() const = 0;
        // `self` = the player under the pad's cursor (0xFF: none, e.g. during some restarts)
        virtual WorldIntent decide(const Snapshot &s, uint8_t self) = 0;
    };
}
