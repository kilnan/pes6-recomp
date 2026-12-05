// The measured boundary of the restart takers' decisions made outside 0x96F290 (docs/AI_API.md §10): the CPU taker's
// code the restart classes' handlers call (kp_map2, PES6_AIAPI=map on a whole CPU-vs-CPU match, 0x96F290 and 0x9E02F0
// watched as nesting guards):
//   0xBEF810  the throw-in (class 44's handler 0x9F2940): the receiver and the throw command (31 calls)
//   0xBF14F0  the goal kick (class 45's handler 0x9F0150 via 0x9EFCA0): the kick's direction and receiver (8 calls)
//   0xBF1590  the placed kick's aim (class 48's handler 0x9E8460: free kicks, and inside 0xBF14F0) (139 calls)
//   0x961AB0  a first-time kick ordered from class 22's handler 0xA2E740 (36 calls)
//   0x944A50 / 0x953400 / 0x949160  the set-piece code called directly (the keeper holding the ball, classes 135/136/140;
//            class 22): only the set-piece memory (+0x202/+0x20C of the others, 0xCB5xxx)
// Same macros as ai_api_keeper_fields.h. Included several times with different macro definitions (no guard).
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

// ---- Intent: the taker's own record
AIAPI_INTENT(uint16_t, dir2C, 0x02C, "a direction (0xBEF810, 1 call; 81 readers outside)")
AIAPI_INTENT(uint16_t, kickDir, 0x02E, "the placed kick's direction (0xBF1590: 131 calls; 11 readers)")
AIAPI_INTENT(uint8_t, target, 0x048, "the receiver (0xBEF810 1, 0xBF14F0 8, 0xBF1590 4, 0x961AB0 11 calls)")
AIAPI_INTENT(uint8_t, unk_04E, 0x04E, "[?] (0xBEF810, 1 call)")
AIAPI_INTENT(uint8_t, unk_050, 0x050, "[?] (2 calls)")
AIAPI_INTENT(uint8_t, unk_062, 0x062, "a countdown (0xBF1590, 139 calls)")
AIAPI_INTENT(uint16_t, unk_094, 0x094, "[?] (3 calls)")
AIAPI_INTENT(uint32_t, unk_09C, 0x09C, "[?] (0xBF14F0, 8 calls)")
AIAPI_INTENT(uint32_t, unk_0A0, 0x0A0, "[?] (0xBF14F0, 8 calls)")
AIAPI_INTENT(uint16_t, unk_0A8, 0x0A8, "[?] (0xBF14F0, 8 calls)")
AIAPI_INTENT(uint32_t, buttons, 0x0B0, "the stick (0xBEF810, 6 calls)")
AIAPI_INTENT(uint32_t, pressed, 0x0B4, "the kick / throw command (0xBEF810 6, 0x961AB0 34 calls)")
AIAPI_INTENT(uint8_t, unk_21D, 0x21D, "[?] (0x961AB0, 1 call)")
AIAPI_INTENT(uint8_t, unk_21E, 0x21E, "[?] (0x961AB0, 1 call)")
AIAPI_INTENT(uint16_t, unk_228, 0x228, "[?] (0xBF1590, 138 calls)")
AIAPI_INTENT(uint16_t, unk_22E, 0x22E, "[?] (0xBF1590, 106 calls)")

// ---- the set-piece memory in the records (as in ai_api_fields.h)
AIAPI_MEMORY(0x202, 1, "per-player flag of the set-piece code (0xBEF810 8, 0x944A50 22 calls)")
AIAPI_MEMORY(0x20C, 1, "per-player flag of the set-piece code")

// ---- other RAM
AIAPI_GLOBAL(0x00376A98, 16, Shared, "Pes6Random_State and its neighbour")
AIAPI_GLOBAL(0x003EA778, 4, Shared, "the second generator")
AIAPI_GLOBAL(0x00591E53, 4, World, "match state 0x591E53..56 (0xBF14F0: 0x591E54, 4 calls)")
AIAPI_GLOBAL(0x00591F44, 0x33C, World, "per-player 0x24-byte entries (0xBF14F0/0xBF1590)")
AIAPI_GLOBAL(0x00CB52A0, 0xCA0, Memory, "the decision layer's work area (0xCB5370..71, 0xCB5374..7B, 0xCB56AB..B2)")

#undef AIAPI_INTENT
#undef AIAPI_BALL_INTENT
#undef AIAPI_MEMORY
#undef AIAPI_OTHER
#undef AIAPI_GLOBAL
#undef AIAPI_SQUAD
#undef AIAPI_BALL
