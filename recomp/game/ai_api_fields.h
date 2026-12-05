// The measured boundary of the decision layer (docs/AI_API.md §2): every byte 0x96F290's call tree changed in a whole
// CPU-vs-CPU match (PES6_AIAPI=map), by class. Included several times with different macro definitions (no guard).
//   AIAPI_INTENT(type, name, offset, what)   the player's own record, read by the execution layer: the Intent
//   AIAPI_MEMORY(offset, size, what)         any player's record, read only by decision-layer code: its memory
//   AIAPI_GLOBAL(addr, size, kind, what)     other RAM
//   AIAPI_SQUAD(offset, size, kind, what)    the same bytes of every squad record (0x592980, 2 x 32 x 0x348)
//   AIAPI_BALL(offset, size, kind, what)     the ball object (*0x3E7574)
// kind: Memory (decision-layer code only), Shared (a game service the decision layer uses: the random generators,
// scratch of shared helpers), World (read by the execution layer or the rest of the game: outputs beyond the player's
// record). Who reads what: PES6_AIAPI=reads, tools/ai_boundary.py; docs/AI_API.md §2 has the readers per field.
#ifndef AIAPI_INTENT
#define AIAPI_INTENT(type, name, off, what)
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

// ---- Intent: the player's own record, read outside the decision layer
AIAPI_INTENT(uint8_t, actionClass, 0x016, "action class: the decision layer starts some actions itself (372 calls)")
AIAPI_INTENT(int16_t, action, 0x018, "the action within the class")
AIAPI_INTENT(int16_t, unk_01A, 0x01A, "[?] next to the action (read by 42 execution functions)")
AIAPI_INTENT(uint8_t, target, 0x048, "target player 1..22 (receiver)")
AIAPI_INTENT(uint8_t, unk_04C, 0x04C, "direction target present (4) [I]")
AIAPI_INTENT(uint8_t, unk_04E, 0x04E, "[?]")
AIAPI_INTENT(uint8_t, unk_04F, 0x04F, "[?] (2.903 calls)")
AIAPI_INTENT(uint8_t, unk_062, 0x062, "a countdown (-1 per tick in 0xACFAB0)")
AIAPI_INTENT(float, aimX, 0x06C, "the point to go to, x: read with 0x9B3480 by 78 execution functions (class handlers)")
AIAPI_INTENT(float, aimZ, 0x070, "the point to go to, z")
AIAPI_INTENT(float, homeX, 0x074, "the positioning's point (0x912D50 via 0xCB531C), x; outside the AI only 0xBE86B0 reads it")
AIAPI_INTENT(float, homeZ, 0x078, "the positioning's point, z")
AIAPI_INTENT(uint32_t, unk_090, 0x090, "[?] (10.627 calls, 28 readers)")
AIAPI_INTENT(uint32_t, unk_09C, 0x09C, "[?]")
AIAPI_INTENT(uint32_t, unk_0A0, 0x0A0, "[?]")
AIAPI_INTENT(uint32_t, unk_0AC, 0x0AC, "[?] (1 call)")
AIAPI_INTENT(uint32_t, buttons, 0x0B0, "the commands held, pad-like bits (the pad path 0x99E470 writes the same word for a human)")
AIAPI_INTENT(uint32_t, pressed, 0x0B4, "the commands new this tick (0x4000 pass, 0x8000 shoot, ... [I])")
AIAPI_INTENT(uint32_t, held, 0x0B8, "the commands kept (0xACFAB0 mode 10 copies +0xB0 here after the AI)")
AIAPI_INTENT(int16_t, unk_1CC, 0x1CC, "[?]")
AIAPI_INTENT(int16_t, unk_1CE, 0x1CE, "[?]")
AIAPI_INTENT(int16_t, unk_1D0, 0x1D0, "[?]")
AIAPI_INTENT(int16_t, unk_1D2, 0x1D2, "[?] (written, no reader seen)")
AIAPI_INTENT(uint8_t, unk_1D4, 0x1D4, "[?]")
AIAPI_INTENT(uint8_t, unk_1D5, 0x1D5, "[?] (14 readers)")
AIAPI_INTENT(uint8_t, unk_1DB, 0x1DB, "[?] read by 0x96B4A0 (per-player preparation of the tick)")
AIAPI_INTENT(uint8_t, decision, 0x1DD, "the CPU's decision 0..55 (GAME_AI.md §2), 9 readers outside")
AIAPI_INTENT(uint8_t, substep, 0x1DE, "the decision's sub-step (read outside by 0x98C060 only)")
AIAPI_INTENT(uint32_t, unk_1E8, 0x1E8, "[?] read by 0x96BA80, 0x98A8B0")
AIAPI_INTENT(uint8_t, unk_201, 0x201, "4 = set by 0x96F290 outside classes 16/21/7/43; read by 0x979270, 0x97DF20, 0xBA27F0")
AIAPI_INTENT(uint8_t, unk_203, 0x203, "[?] read by 0x96B4A0, 0x97DF20")
AIAPI_INTENT(uint8_t, unk_21D, 0x21D, "[?] read by 0xBBB260 (team preparation)")

// ---- the decision layer's memory in the records (written for any player)
AIAPI_MEMORY(0x1D6, 1, "[?]")
AIAPI_MEMORY(0x1E0, 8, "behaviour state 0x1E0..0x1E7")
AIAPI_MEMORY(0x1EC, 0xC, "behaviour state 0x1EC..0x1F7")
AIAPI_MEMORY(0x202, 1, "per-player flag, written for the others (25.878 calls); read by the set-piece code 0x944A50/0x949160/0x9498C0")
AIAPI_MEMORY(0x208, 4, "[?] written (26.015 calls), no reader seen")
AIAPI_MEMORY(0x20C, 1, "per-player flag, written for the others; read by the set-piece code")
AIAPI_MEMORY(0x20E, 3, "[?] 0x20E..0x210")
AIAPI_MEMORY(0x21E, 1, "[?]")

// ---- other RAM
AIAPI_GLOBAL(0x00376A98, 16, Shared, "Pes6Random_State (0x151EA0) and its neighbour, also used outside")
AIAPI_GLOBAL(0x003EA778, 4, Shared, "a second generator (0xBBB780/0xBBB7F0/0xBBB8C0)")
AIAPI_GLOBAL(0x00390680, 1, Shared, "[?] scratch of a helper used everywhere (also 0x989920, 0xBBB260, 0x973CA0, 0x983130)")
AIAPI_GLOBAL(0x00390EFC, 2, Shared, "[?] the same")
AIAPI_GLOBAL(0x00396DBC, 2, Shared, "[?] the same")
AIAPI_GLOBAL(0x00396540, 0x40, World, "[?] read by 0x178308/0x178F98/0x179038 (main): a request queue")
AIAPI_GLOBAL(0x00591E53, 4, World, "match state block 0x591E18: [?] (67 readers)")
AIAPI_GLOBAL(0x00591E70, 4, World, "kMatchContact y (the contact point, 6 readers)")
AIAPI_GLOBAL(0x00CB52A0, 0xCA0, Memory, "the decision layer's work area (game.ovl bss): the positioning's point 0xCB531C, 0xC23BF0's table; "
                                        "read outside 0x96F290 only by other decision-layer entries (0x989920's 0xC047D0/0xC22E20 family, the set-piece code, the restart step 0x9E1EC0/0x9E20D0)")
AIAPI_SQUAD(0x0D8, 8, World, "[?] squad record +0xD8..+0xDF of the outfield players: read by 0x270EE0, 0x287650 (main), 0x9B0980, 0xA99360, 0xC31B90, 0xC76ED0 (match statistics?)")
AIAPI_BALL(0x068, 1, World, "ball +0x68 [?] (26 readers)")
AIAPI_BALL(0x1440, 0x20, World, "ball +0x1440..+0x145F [?] read by the ball physics 0x284380..0x285100 and 68 functions")

#undef AIAPI_INTENT
#undef AIAPI_MEMORY
#undef AIAPI_GLOBAL
#undef AIAPI_SQUAD
#undef AIAPI_BALL
