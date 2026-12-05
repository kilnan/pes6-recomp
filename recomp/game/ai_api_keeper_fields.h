// The measured boundary of the keeper's decision layer (docs/AI_API.md §9): the keeper's decision calls inside its
// mode-0 step 0x9E02F0 (PES6_AIAPI=map on a whole CPU-vs-CPU match), by class. Same macros as ai_api_fields.h, plus
//   AIAPI_BALL_INTENT(type, name, offset, what)   ball object bytes that are part of the keeper's Intent
//   AIAPI_OTHER(offset, size, what)               the same bytes of the other players' records (outputs, not memory)
// Included several times with different macro definitions (no guard).
#ifndef AIAPI_INTENT
#define AIAPI_INTENT(type, name, off, what)
#endif
#ifndef AIAPI_BALL_INTENT
#define AIAPI_BALL_INTENT(type, name, off, what)
#endif
#ifndef AIAPI_OTHER
#define AIAPI_OTHER(off, size, what)
#endif
#ifndef AIAPI_MEMORY
#define AIAPI_MEMORY(off, size, what)
#endif
#ifndef AIAPI_GLOBAL
#define AIAPI_GLOBAL(addr, size, kind, what)
#endif
#ifndef AIAPI_SQUAD
#define AIAPI_SQUAD(off, size, kind, what)
#endif
#ifndef AIAPI_BALL
#define AIAPI_BALL(off, size, kind, what)
#endif

// ---- Intent: the keeper's own record, read outside the keeper's decision layer (kp_map1 + kp_reads1: calls that
// changed the byte in the match / functions reading it outside)
AIAPI_INTENT(uint8_t, actionClass, 0x016, "action class: 0x9DFF20's choosers start the keeper actions (147 calls; 135/136/137/140/143/145/150/157/173)")
AIAPI_INTENT(int16_t, action, 0x018, "the action within the class (10 calls)")
AIAPI_INTENT(int32_t, speed, 0x01C, "speed, 1/256 unit per tick (set when an action starts, 12 calls)")
AIAPI_INTENT(int32_t, unk_020, 0x020, "[?] (5 calls, 10 readers)")
AIAPI_INTENT(uint8_t, unk_024, 0x024, "who holds it (0x9BFEB0: 0 = pad), read by 0x983130")
AIAPI_INTENT(uint16_t, heading, 0x026, "body direction (2 calls)")
AIAPI_INTENT(uint16_t, moveDir, 0x028, "direction of travel (10 calls)")
AIAPI_INTENT(uint16_t, unk_02C, 0x02C, "[?] a direction (94 calls, 81 readers)")
AIAPI_INTENT(uint16_t, unk_02E, 0x02E, "[?] (8 calls)")
AIAPI_INTENT(uint16_t, unk_038, 0x038, "[?] (12 calls, 44 readers)")
AIAPI_INTENT(uint16_t, unk_03A, 0x03A, "[?] (7 calls)")
AIAPI_INTENT(uint8_t, unk_03E, 0x03E, "[?] (15 calls)")
AIAPI_INTENT(uint8_t, unk_046, 0x046, "[?] a random byte 0x9DDCF0 draws (92 calls); 0x9E02F0 reads it")
AIAPI_INTENT(uint8_t, target, 0x048, "target player (7 calls)")
AIAPI_INTENT(uint8_t, pointCase, 0x04A, "the case of the point question 0xC567F0 (0x9DDCF0/0x9DF1F0/0x9DFC70 set it, 662 calls): 0 stand, 8 (32.312 point calls), 7, 16, ...")
AIAPI_INTENT(uint8_t, unk_04E, 0x04E, "[?] (1 call, 43 readers)")
AIAPI_INTENT(uint8_t, unk_04F, 0x04F, "[?] 0xC567F0 via 0x9DA300 (261 calls)")
AIAPI_INTENT(uint8_t, unk_050, 0x050, "[?] set with an action (10 calls)")
AIAPI_INTENT(uint8_t, unk_062, 0x062, "a countdown (557 calls)")
AIAPI_INTENT(uint8_t, unk_066, 0x066, "[?] (16 calls)")
AIAPI_INTENT(float, aimX, 0x06C, "the point to go to, x (0xC567F0 copies the ball object's point slot here; 13.129 calls)")
AIAPI_INTENT(float, aimZ, 0x070, "the point to go to, z")
AIAPI_INTENT(float, unk_088, 0x088, "[?] a point x (98 calls; 4 readers outside)")
AIAPI_INTENT(float, unk_08C, 0x08C, "[?] a point z")
AIAPI_INTENT(uint32_t, unk_090, 0x090, "[?] (13 calls, 29 readers)")
AIAPI_INTENT(uint16_t, unk_094, 0x094, "[?] (5 calls)")
AIAPI_INTENT(uint32_t, unk_098, 0x098, "[?] (66 calls)")
AIAPI_INTENT(uint32_t, unk_0A0, 0x0A0, "[?] (700 calls, 34 readers)")
AIAPI_INTENT(uint16_t, motion, 0x0A4, "the action's motion (animation) id: 0x9E02F0 hands it to 0x209A00 (50 calls)")
AIAPI_INTENT(uint32_t, unk_0AC, 0x0AC, "[?] a timer (141 calls)")
AIAPI_INTENT(uint32_t, buttons, 0x0B0, "the commands: bit 0x10000 = the keeper acts (0x9BFEB0), as for the outfield the pad-like bits (1.349 calls)")
AIAPI_INTENT(int16_t, unk_1CE, 0x1CE, "the point as integers, x (79 calls)")
AIAPI_INTENT(int16_t, unk_1D0, 0x1D0, "the point as integers, z")
AIAPI_INTENT(uint8_t, unk_1D5, 0x1D5, "[?] (1.059 calls, 14 readers)")
AIAPI_INTENT(uint8_t, unk_1D6, 0x1D6, "[?] (written, no reader seen)")
AIAPI_INTENT(uint8_t, unk_239, 0x239, "[?] (541 calls, 12 readers)")

// ---- the ball object's point slot (ball +0x1454/+0x1458/+0x145C): 0xC567F0 and the reaction choosers write the
// keeper's point here; 0xC567F0 copies it to +0x6C/+0x70, 0x9E02F0 to +0x88/+0x8C and +0x1CE/+0x1D0; the ball physics
// 0x284380..0x285100 also reads it (it is the ball's predicted point in other phases)
AIAPI_BALL_INTENT(float, pointX, 0x1454, "the keeper's point, x")
AIAPI_BALL_INTENT(float, pointY, 0x1458, "the keeper's point, y")
AIAPI_BALL_INTENT(float, pointZ, 0x145C, "the keeper's point, z")

// ---- other players' records (2 calls of 0x9DDCF0: the action of the player it reacts to)
AIAPI_OTHER(0x016, 1, "action class")
AIAPI_OTHER(0x018, 2, "action")
AIAPI_OTHER(0x046, 1, "[?]")
AIAPI_OTHER(0x062, 1, "countdown")

// ---- other RAM
AIAPI_GLOBAL(0x00376A98, 16, Shared, "Pes6Random_State and its neighbour (712 calls)")
AIAPI_GLOBAL(0x003EA778, 4, Shared, "the second generator")
AIAPI_GLOBAL(0x00390680, 1, Shared, "[?] scratch of a shared helper")
AIAPI_GLOBAL(0x00390EFC, 2, Shared, "[?] the same")
AIAPI_GLOBAL(0x00396DBC, 2, Shared, "[?] the same")
AIAPI_GLOBAL(0x00396540, 0x40, World, "[?] the request queue read by main (2 calls)")
AIAPI_GLOBAL(0x00591E53, 4, World, "match state 0x591E53..56 (19.781 calls, 66 readers)")
AIAPI_GLOBAL(0x00591E6C, 12, World, "kMatchContact x/y/z (6.203 calls)")
AIAPI_GLOBAL(0x00591F44, 0x33C, World, "per-player 0x24-byte entries 0x591F44..0x59227F (the keeper's view of the attackers? read by 0xA14EC0, 0xA0F130, 0xA46AB0, 0xAAFFD0, 0xABA120, 0xAF0120; 0x5920D4..F1 and 0x592274..7B only by the layer)")
AIAPI_BALL(0x068, 1, World, "ball +0x68 (73.559 calls)")
AIAPI_BALL(0x070, 1, World, "ball +0x70 (105 calls)")
AIAPI_BALL(0x078, 8, World, "ball +0x78..+0x7F (4.470 calls)")
AIAPI_BALL(0x1440, 0x14, World, "ball +0x1440..+0x1453 (the prediction next to the point slot)")

#undef AIAPI_INTENT
#undef AIAPI_BALL_INTENT
#undef AIAPI_MEMORY
#undef AIAPI_OTHER
#undef AIAPI_GLOBAL
#undef AIAPI_SQUAD
#undef AIAPI_BALL
