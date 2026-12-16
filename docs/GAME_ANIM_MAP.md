# PES6: how a player's animation (motion) is chosen — a reading map

Static reading of `work/dis/main.dis` and `work/dis/game.dis` (the `17_game` overlay), plus `docs/function_names.tsv`,
`docs/rewrite_catalog.tsv`, `docs/GAME_PLAYERS.md` and the rewritten sources under `recomp/game/`. The original survey was static. The checks in §6 used the two match pads.
Marks: **F** = read in the code, **I** = inferred from code and names, **?** = guess.

Method for the counts: every `jal 0x<target>` in the two disassemblies was found; the containing function is the nearest
earlier instruction after a `jr ra` plus delay slot (I: boundary heuristic, indirect `jalr` calls are not counted); the
motion id is the last instruction that wrote `a1` before the call (`li` = literal, `move`/`andi` = a register, `lhu`/`lw`
= a load). So the counts are exact for direct calls, the "how the id is chosen" split is approximate (F for the
literals, I for the rest).

## 0. The picture in one screen

```
pad / AI  --(button word +0xB0/+0xB4, aim +0x6C/+0x70, requested speed/heading)-->  per-player state (info = 0x58E5B0 + 0x240*id)
0xACFAB0 (action state machine)  ->  handler of the action class info+0x16  (95 classes, GAME_PLAYERS.md section 8)
    each handler / its helper picks a clip for the motion record M = *(info+4)
         0x209A00(M, id, startFrame)               "request": writes +0x30 id, +0x38 frame, +0x04 descriptor   [F]
         0x207390(M, mode)                         "commit": makes the request the live clip (blend length mode) [F]
         0x2084C0 / 0x208610 (M)                   switch to the descriptor's follow-up motion               [F]
         0x208970 / 0x208750 (M, id, mirror)       locomotion switch that remaps the frame between related clips [F]
         0x2075B0 / 0x207780 (M, id, frame, f)     direct start (used mostly by scenes, B4xxxx-BBxxxx)       [I]
every tick afterwards: 0x937180 / 0x930240 (ApplyActionMotion / ApplyMotionMovement) read the clip's per-frame
    keys (0x208330) and turn them into position / heading / speed; 0x207D10 / 0x207D80 / 0x2079F0 ask "is the clip done?".
```

Key point (F): **the AI never names a motion.** It sets commands and aims (GAME_AI.md section 16, AI_API.md). The motion
id is chosen inside the action-class handlers and their shared helpers, by `if (current motion == X) ... start Y` chains.
There is no single "choose motion" table. The choice is distributed over about 440 functions.

## 1. The primitives (the "motion record" at info+4 and the actor fields)

Actor fields touched by the starters (F, from the disassembly of 0x209A00 / 0x207390 / 0x208350 and `game_h7.cpp`):

| Field | Meaning |
|---|---|
| `+0x04` | pointer to the motion descriptor of the current id (`0x208310(id)`) |
| `+0x28` | float, per-tick frame step = `*(float*)*(gp-32420)` (the global time step, 1.2 in PAL per GAME_BALL.md) |
| `+0x2D` | mirror parity byte (checked by 0x208750) |
| `+0x30` | u16 current motion id; **0 = none** (I: 0x207D80 returns 0 for it, 0xAB3CB0 treats 0/447 as "stopped") |
| `+0x34` | u16 integer frame, `32767` is a sentinel meaning "motion over / not started" (0x207D10, 0x207BE0) |
| `+0x38` | float frame |
| `+0x4C/+0x4D/+0x50/+0x51` | step counter, "has a pending commit", "id changed" (set to 1 by 0x209A00 when the id differs), another flag |
| `+0x52..+0x5A` | saved descriptor state restored by the commit |

Starter / commit family, with static call counts (game overlay + main):

| Address | Role | Sites (functions) | Rewritten? |
|---|---|---|---|
| `0x209A00` | request motion: id (a1), start frame (a2, unsigned int, a negative value is read as unsigned halved and doubled); stores id, frame, `+0x34=0`, fetches the descriptor; the frame is zeroed if outside the clip (limit word at table+0x2FD8+4*id for id < 1434, descriptor nonzero for id >= 1434) [F]. No commit, no buffer flip. | 1356 (442) + 15 (10) main | **rewritten [V]** (`game_motionstart.cpp`, group mox, with 0x2084C0, 0x208610, 0x208750, 0x209540, 0x2075B0, 0x207780, 0x208970) |
| `0x207390` | `Pes6Anim_CommitMotion`: second arg = blend length (literals 2,3,4,5,6,8,10,12,16,20; 4 in 70 %) [F]. | 788 (287) + 14 (11) | **active** (`game_h7.cpp`) |
| `0x208350` | variant of 0x209A00 taking a float frame in f12 and committing with mode 4 [F]. | 3 (2) | no |
| `0x2084C0`, `0x208610` | follow-up: reads `desc+6` (next id) and `desc+4` (frame offset, `%10000` when > 10000), mirror = bit 7 of `desc+0`, frame from `0x207AC0`, then commit 4 [F]. 2084C0 commits, 208610 is its sibling without the same tail [I]. | 78 (32) / 207 (114) | no |
| `0x208970` | `Pes6Anim_SwitchLocomotionMotion`: same locomotion group, keep/remap the frame (groups include 194-199, 1032-1036) [F]. | 57 (16) + 4 | no |
| `0x208750` | switch with mirror byte a2 and special ids 908, 915, 696, 191, 182, 704 that clamp the frame window [F]. | 19 (7) | no |
| `0x209540` | set id from a 10000-based value (`%10000`) with frame 0, then follow-up logic [I]. | 109 (50) | no |
| `0x2075B0`, `0x207780` | direct start (id a1, frame a2, flag a3): restores the saved state, fetches the descriptor, sets `+0x4D/+0x4E` [F]. Their callers are overwhelmingly the scene code B4xxxx-BBxxxx with ids 1000-1199 [F]. | 471 (75) / 19 (15) | no |
| `0x209820` | re-reads the descriptor after the clip bank changed and rescales the frame [I]. | 135 (54) | no |
| `0x207D10`, `0x207D80`, `0x2079F0` | tests: "at start" (frame below one scaled step, flags clear), "within +-step of frame a1", "finished" [F/I]. | 581, 357, 60 | no |
| `0x207AC0`, `0x207BE0`, `0x207920` | start-frame for a follow-up, clamp frame to the descriptor window (`desc+1/+2` doubled), progress 0..10000 [F by TSV]. | 4, -, 68 | no |

Rewrite coverage of the callers (F, from `rewrite_catalog.tsv` status active): of 442 functions that call 0x209A00, only 18
are rewritten, covering 115 of the 1356 sites (8 %). The big rewritten ones are `Pes6Player_FreeMovement` 0x97DF20
(29 sites), `Pes6Player_ControlBall` 0xACA520 (14), `Pes6Player_RecoverToPlay` 0xACCFD0 (12), `Pes6Player_Dribble` 0xABA120
(11, 43 KB), `Pes6Player_Pass` 0xA7C090 (10), `Pes6Player_StandingTackle` 0xAF3230 (8). The rest runs as recompiled guest code.

## 2. Who calls the starters, by area (game overlay, 0x209A00 sites)

Id column: how the id reaches `a1` (counts of the 1356 sites: **791 literal `li`**, 257 `move`, 168 `andi` of a register
(a 16-bit id held in `s0`/`s1`), 77 loaded from memory, ~55 not resolved) [F]. 311 distinct literal ids, range 1..1449.

| Area (function addresses) | Sites / funcs | How the id is chosen |
|---|---|---|
| Free movement, class 7 (`0x979000-0x97DFFF`): `0x97DF20` (29), `0x97A6D0` (23), `0x979270` (22), `0x97BD60` (13), `0x97CF20/97C490/97D840` | 102 / 10 | Literal ids in a chain keyed by the **current** motion (`info+0x30`) and by heading error (`0x9B30B0`). `0x979270` is a 5 KB "what to do next" chain (compares `+0x30` against 2, 200, 192, 188, 708, 707, 709, 36, 706, 276, 1, 913, 915, 19, 193, 182, ...). Start-of-flow picks 1161 or 447 (idle / ready) through `s1`, then `andi a1,s1`. [F] |
| Keeper (`0x9B9000-0x9D7FFF`, `0xC1xxxx-0xC5xxxx`) | 86 + 44 / 56 | Literals per sub-action: hold 344, 302, dive 669/670/678, distribution 606/607/639-642/998/999, ready 419/423, get-up 1000. Movement through `0xC20600` -> `0xAA7B70`/`0xAF8870`. [F ids from GAME_PLAYERS M(n)] |
| Set pieces (`0x9E0000-0x9FFFFF`): `0x9E8460 take_placed_kick` (32, 18 KB), `0x9EDAB0` (17, always id 238), `0x9F9150` (16), `0x9E65D0 penalty_take` (10) | 122 / 29 | Mostly literals (447, 1111, 704, 238, 302, 50, 707, 423) and 80 sites pass a register chosen earlier in the same function (kick type). [F] |
| Shared helpers A0-A2: `0xA25190` (18, random `0xBBB8C0` between variants), `0xA0Bxxx`, `0xA11DD0` turn-to-heading, `0xA09A50/A09C00` sharp / running turn | 73 / 23 | Heading error through `0x9B30B0`, ids 19, 193, 183, 187, 727-733, 768/769/774, 897-899, 0xB7/0xBB/0x13/0xC1. [F] |
| Ball actions A3-A7: tackles, feints `0xA43A90` (10), `0xA5BA90` (10), `0xA7C090` pass (10) | 63 / 25 | Literals 154/155/156/163, 132, 644, 678, 681, 712, 923. [F] |
| Pass / lofted / approach A8-AA: `0xA8C2B0 StartPassMotion` (19), `0xA99F00` (26), `0xA981F0` (9), `0xAA4A30` (10), `0xAA6970`, `0xAA8B90`, `0xAAC150` | 150 / 26 | Literal families chosen by angle bands; `0xA8C2B0` tests candidate kick motions against the ball with `0xA22C50` (contact sampling). [F] |
| Dribble / control / recover AB-AC: `0xAC5020 turn_with_ball` (17), `0xACA520` (14), `0xACCFD0` (12), `0xABA120` (11) | 79 / 15 | Literals 50, 111, 408, 478, 24, 38, 25, 506, 554, 558; `0x99DFF0` rounds to eight directions first. [F] |
| Shoot / aerial AD-AE: `0xAD7000`, `0xAE02D0`, `0xAE6F90 slide tackle` | 46 / 27 | Literals 734, 654, 692, 9, 266, 204, 587, 239/240/245. [F] |
| **Running core AF-B1**: `0xAF8870` (28, 10 KB), `0xAFE670` (21), `0xAFCBF0` (12), `0xAF3230` (8), `0xAFF630` (6 + commits), `0xB13270` trap (9), `0xB00DF0` receive | 123 / 27 | The 103-110 run family and 182/191/199/367/692 turns as literals in nested angle / speed bands (section 3). [F] |
| Contact reaction B2-B3, `0xB23230` | 17 / 9 | 447, 1111, 925, 382, 383. [F] |
| Goal reaction and scripted scenes B4-BF: `0xB5A300` (17), `0xBD1A60` (16, loads the id with `lhu`), `0xB73760` (15), `0xBEC640` (12), `0xB6D3E0` (10), `0xB72500` (10) | 243 + 90 + 114 / 190 | Literal ids 1033-1036, 1096-1121, 1161-1166, 1320-1346, 1434-1442 (the extended scene range); the id is often the loaded field of a scene script step (`lhu`/`move`). [F ranges, I for the script table] |
| Main image (menus / ball contact): `0x2802C0`, `0x283390` (ball-player contact reactions 793, 799, 817, 264, 265), four init sites with id 0 | 15 / 10 | Literals; id 0 at init = clear. [F] |

Direct handler membership is small: summing sites inside the 95 class handlers of GAME_PLAYERS.md section 8 gives only 300
of 1356; the rest sits in shared helpers (the 0x97A..0x97D, 0xA9..0xAF ranges) called from several classes. [F]

## 3. The chooser functions (those that pick among many motions)

All sizes from the function boundaries above (bytes; ~4 bytes per instruction).

| Function | Size | Reads (F unless marked) | Shape of the choice | Status |
|---|---|---|---|---|
| `0xAF8870 Pes6Player_UpdateRunningMotion` | 9968 B, 215 calls | motion id `+0x30`, frame, requested heading, `0x9B30B0` coarse angle (29 calls), speed `+0x20`, mirror `+0x2D` | **Angle bands + speed bands, literal ids.** Run clips 103-110 (eight literals, e.g. 108, 107, 103, 110, 104, 105, 109, 106 chosen at different thresholds), turns 182/191/199/367, 692, 554; continuing a turn through `0xAFF630`, speed via `0xAFB7C0`; frame remap via `0x208970`. No table. | **rewritten [V]** (`game_decide_run.cpp` with `game_runmotion.cpp`, group rmx, identical in both matches, 404/404 windowed). Steering at most 2.8° per tick, speed cap 6400 − 12 × agility lowered near an opponent; ≥135° reversal or slow turn, <28° continue, otherwise the clip decides |
| `0xAFF630 ContinueTurnMotion` | 4928 B | `+0x30`, frame, `+0x41` turn state and `+0x42` previous heading | Dispatch on the current id (184–189, 192, 695, 697, 698 and others), finishes the turn, calls 0x2084C0 / 0x208610 for follow-ups. | turntick, clip 276 has a guest tail |
| `0xAF71E0 SelectRunningTransition` | 3376 B | phase via `0x207920`, speed, heading difference, player attributes (`+0x1C/+0x20/+0x3F/+0x42`) | Picks the next run / turn clip at the end of a step; uses 0x208750. | runstep |
| `0xA99F00 UpdateLocomotionMotion` | 4608 B | `+0x30`, `0x5926DE/E0` (tick table, section 4), heading | Compare chain on the current id (188/189/191/276/423/692...), `0x937180`, `0xAF8870`. 14 of its 26 request sites pass id 0 (I: "clear, let the next step choose"). | locotick, partial |
| `0x97DF20 FreeMovement` (class 7) | 21008 B, 386 calls | aim `+0x6C/+0x70` via `0x9B3480`, substates, ball state `0x591E4C`, `0x591F24` | Substate machine (32/33/40, 0x97CD90 exits); ids 1,2,4,6,36,182,191,447,692,704. Calls `0x97A6D0`, `0x979270`, `0x97BD60`, `0xA99360`. | **active** |
| `0x97A6D0` / `0x979270` / `0x97BD60` | 5088 / 5216 / 1840 B | `+0x16`, `+0x30`, flow state `0x9E1C90`, `0xBF6280` | "Next motion" chains for class 7 and the restart flow (return to idle 447 / 1161 / 0). `0x979270` is called from 28 sites (also from the match flow at `0x9801xx`, `0x9F29CC`). | stopaim and stoprun (partial), startstride |
| `0xAFE670` | 4032 B, 74 calls | `0x9B30B0`, `0xB046A0`, random roll | Angle bands over ids 183/187/188/189/192/288/289/295/303/422/699/700 (backward and side movement). Only 2 callers (`0xA0B43C`, `0xB004F8`). | ballturn |
| `0xAA4A30`, `0xAA6970`, `0xAA5D60`, `0xAA7B70`, `0xAA74B0`, `0xAA8B90` | ~1.2-4.8 KB | `0x9B3070`, `0x930240` | Positioning steps / keeper movement: ids 702/703/747/748/908/909/913/914/711. `0xC20600` dispatches keeper movement through the nine-entry table `0xCB3700` (F, TSV). | partly named, no |
| `0xAC5020 turn_with_ball` | 15648 B | eight-way heading `0x99DFF0` (table `0xCAA2E0`), `0xA97770` | Eight directions x state, ids 24/38/39/42/50/51/554/558/706. | no |
| `0xABA120 Dribble` | 43728 B | everything about the carrier | Huge state machine, 966 calls; the motion part is ids 50/111/408/478 plus `0x209540`/`0x208610`. | **active** |
| `0xA8C2B0 StartPassMotion` | 12160 B | kick geometry, `0xA22C50` contact test, `0x9B30B0` (33 calls) | Tries candidate pass motions, keeps the first whose animated contact point meets the ball; random variant with `0xBBB8C0`. | no |
| `0xA22C50 EvaluateKickContactMotion`, `0xB0B6B0 TestMotionBallContact`, `0xB03AE0`, `0xB13270` | | contact point per motion (section 4), ball trajectory | **"Try candidates, test contact, keep the first that fits"** for kicks and receptions (trap ids 792/803/805/807/809/811 in `0xB00DF0`). | no |
| `0x9E8460 take_placed_kick` | 18304 B | kick kind, run-up, aim | Per set-piece kind, 32 request sites, ids 1, 10, 15, 201, 202, 238, 447, 704. | no |
| Scene scripts `0xB5A300`, `0xBD1A60`, `0xB73760`, `0xBEC640`, `0xB6D3E0`, `0xB65F60` (52 x 0x2075B0) | 1-5 KB | a per-scene step record (loaded `lhu` ids) | Script-driven: the id comes from the step list, not from geometry. Ids 1000-1199 celebrations, 1434+ extended. | no |

Consumers that read the chosen clip every tick (F by TSV): `0x930240 ApplyMotionMovement` (27 KB, **active**),
`0x936BC0 SampleMotionMovement`, `0x937180 ApplyActionMotion` (20 KB, 479 calls, mostly 0x930240 and `0xA00960`),
`0x93CD10 GetBallContactKey` (10.7 KB, a 1482-way compare chain over ids, table base `0xCA0000`), `0xA08020`
UsesImmediateMotionSpeed (**active**), `0xA09690 GetMotionFacing`.

## 4. The data

| Item | Address / layout | Mark |
|---|---|---|
| Motion bank root | `*(gp-32420)` (call it MT). `MT[0]` = float time step. | F |
| Movement keys by id | `0x208330(id) = MT[1 + id]` (word per id); two-byte keys: angle byte (<< 8) and speed byte (x `+0x20`), odd frames interpolated (`0x936BC0`) | F (pointer), I (layout from TSV) |
| Descriptor by id | `0x208310(id) = word at MT + 0x178C + 4*id` | F |
| Descriptor layout | `+0` byte: bit 7 = mirror, bits 1..5 = class (`0x93CD10`); `+1`, `+2` start/end frame (halved); `+4` u16 frame offset / base id (values over 10000 mean `%10000`); `+6` u16 follow-up motion id; `+0x0D` group nibble (`0xA0C8D0`); `+0x10`, `+0x12` ball-contact interval (u16); `+0x14/+0x18` sample pointers (0x207EE0) | F for +0/+4/+6/+0x10/+0x12, I for the rest |
| Per-id integer table | `MT + 0x2FD8 + 4*id` for id < 1434: the turn / clip length in frames (used by `game_m2.cpp` "turn length = table entry - 2", and by 0x209A00 as frame limit; byte at the same slot read by 0x208750) | F |
| Contact tables | `0xCA0000+` per motion, read by `0x93CD10` after `0x208310`; for ids >= 1482 the bank-dependent `0xBC03A0 MapBankMotion` (bank resource ids 107-130, jump table `0xCB1D90`, base 1482) | F (access), ? (record layout) |
| Eight-way tables | `0xCAA2E0`, `0xC9A3D0` (octant -> heading word) | F |
| Keeper movement | nine-entry table `0xCB3700` by movement mode `+0x3A` | F (TSV) |
| Frames to ticks | the bytes `0x5926DC..0x5926FF` ([0,1,2,2,3,...27], GAME_AI.md section 16 notes): `0x5926E0` = ticks(4), `0x5926E4` = ticks(8), `0x5926E6` = ticks(10) are the constants used in the movement code | F |
| Scene script tables | `0xCB2610` (scripted group motion), `0xCB2930` (scene dispatcher) | I (GAME_PLAYERS.md) |
| Clip data | in memory around `0x0772000`, `0x10265EC`, `0x11C9xxx` (MEMORY_MAP.md layer descriptor `+4`) | I |

Motion id ranges (what they look like; most meanings are not confirmed, GAME_PLAYERS.md section 12 says the same):

| Range | Looks like | Evidence | Mark |
|---|---|---|---|
| 0 | none / reset (main init sites pass 0; 0xAB3CB0 treats 0 as stopped) | F | F |
| 1-60 | ball-contact actions and short states: 2 and 36 occur in the locomotion chains, 24/38/39/42/50/51 with the ball, 9/21-23/33-35 in pass and shot starters (GAME_PLAYERS: 9 lofted pass, 25 control) | F counts, I meaning | I |
| 103-110, 182, 183, 187-199, 276-295, 367 | locomotion: eight run clips 103-110, turns 182/191/199/193-197, backward 183/187, 276-295 free run / jog (GAME_PLAYERS: 277/279/281 jog, 287/290/292/294 run) | F (0x97C490, 0xAF8870) | I |
| 300-480 | keeper (344 hold, 302, 419/423 ready), referee 402, 447 = standing / ready (most frequent id, 51 literal sites, used for "stopped" in 0xAB3CB0), 408/478 dribble | F counts | I |
| 500-760 | tackles and interventions (554/558, 644, 678, 681, 692 very frequent), keeper dive 669/670/678, set-piece take 701-712, positioning 702/703/711/747/748 | F | I |
| 790-930 | reception contacts 792/803/805/807/809/811, ball-hit reactions 793/799/817 (main), 897-899 turns, 908-915 steps, 919/923/925 | F | I |
| 980-1011 | keeper distribution and dives (998/999/1000), more set-piece variants | F | ? |
| 1033-1036, 1096-1121, 1159-1166 | goal celebrations, shootout line-up (1161/1062), 1166 (37 sites), wait off pitch 1111 | F counts | I |
| 1320-1346 | scripted group motions | F | ? |
| **1434-1442, 1449** | "extended" ids: the code splits at 1434 (0x59A): below, the clip-length table and the standard sequence handler (`0xB31650`); at or above, the extended handler (`0xB2AD40`) and descriptor-nonzero check in 0x209A00 (F). 1434-1438 are the most used in scenes | F split, ? meaning | F/? |
| >= 1482 | bank-dependent ids mapped by `0xBC03A0` / `0x93CD10` | F | F |
| `%10000` values | ids in `desc+4` above 10000 reduce modulo 10000 (mirror / variant encoding) | F | I |

## 5. Proposed reading / rewrite order (top-down, like GAME_AI.md section 16)

Rule: the animation choice is a pure function of (current id, frame, requested heading/speed, mirror, a few ball and
flow flags) that ends in a `0x209A00` + `0x207390` pair, so each chooser can be verified by comparing the pair of calls
(id, frame, commit mode) per tick against the original. That is cheap to record (hook the two starters, or the live
guest) and needs no render.

1. **Pin the primitives first** (small, pure, 3-6 KB total, unlock everything else): `0x208310`, `0x208330`,
   `0x207D10`, `0x207D80`, `0x2079F0`, `0x207AC0`, `0x207BE0`, `0x207920`, then the starters `0x209A00`, `0x2084C0`,
   `0x208610`, `0x208750`, `0x208970`, `0x209540`, `0x2075B0`, `0x207780`, `0x209820`. 0x207390 is already done.
   After this the rewritten callers could call native helpers instead of the PES6_CALL thunk (581 + 357 test sites,
   1356 request sites, 788 commit sites) and the descriptor / bank layout above can be confirmed (the unknown `+0x14/+0x18`).
2. **Locomotion chooser, the highest value per byte**: `0xAF8870` (10 KB) with its callees `0xAFF630`,
   `0xAF71E0`, `0xA0B8A0`, `0xA0C8D0` and its siblings `0xA99F00`, `0xAFE670`, `0xAB4A60`, `0xAA4A30`. These read the
   same few inputs and write literal ids; one run / turn table would describe them all. Record the (id, speed, angle)
   triples at the 28 sites of 0xAF8870 to turn the angle-band chain into a table.
3. **Class 7 (`0x97DF20`, already rewritten) and its callees**: `0x97A6D0`, `0x979270`, `0x97BD60`, `0x97CD90`,
   `0x97CC00`, `0x97C490`, `0x97CF20`. Finishes the free-movement part end to end (what a player does without the ball).
4. **With-ball motion**: `0xAC5020` (eight-way turn), then `0xA8C2B0` + `0xA22C50` + `0xB0B6B0` (candidate kick / pass
   motions tested against the animated contact point: this is the one place where the choice is a search, not a chain),
   then `0xB03AE0` / `0xB13270` / `0xB00DF0` (reception). `0xABA120`, `0xACA520` are already rewritten, so only their
   unnamed children remain.
5. **Keeper**: `0xC20600` (nine-entry dispatch) -> `0xAA7B70`, `0xAA5D60`, `0xAA74B0`, then dive / hold / distribution
   `0x9CE220`, `0x9C6BC0`, `0x9C57A0`, `0x9C8970`, `0x9D34E0`.
6. **Set pieces**: `0x9E8460` (18 KB, 32 sites), `0x9EDAB0`, `0x9F9150`, `0x9E65D0`.
7. **Scenes last** (B4-BF, ~450 sites): they are scripts (ids come from step records), not decisions. Better to read the
   script format (`0xBF4AF0` dispatcher, table `0xCB2930`, `0xBF4D80` event choice) and the step table than the 190 functions.
8. **Data tables in parallel**: identify the bank record layout (`MT+4`, `+0x178C`, `+0x2FD8`), dump the per-id class
   byte and the follow-up id (`desc+6`): from it a motion-name table can be produced by correlating ids with the
   action classes of GAME_PLAYERS.md (open item 1 of its list: no verified id-to-gesture mapping exists yet).

Open questions: what `a1 = 0` means in the 14 request sites of 0xA99F00 (? sentinel); whether the first argument of
0x207390 is a blend length or a mode (I: blend length, literals 2-20); how `desc+4 > 10000` encodes the variant (?); and
the actual semantic of the 1434+ ids (? scene / referee / ceremony banks).

## 6. Running and stopping (15/12)

[F] In `game_locomotion.cpp`, P is the match player (stride 0x240), M = *(P+4) the live motion,
D = *(M+4) its descriptor. An offset on M does not address the player. M+0x2D mirrors the step,
M+0x30 is the clip and M+0x38 the floating frame. P+0x1C and +0x20 hold current and requested
speed. P+0x26 is facing, +0x28 travel, +0x34 the running target, +0x36 the turn goal and +0x38
the angular step. P+0x3F locks the transition, +0x41 tracks its state and +0x42 caches a heading.
`0x9B3070` measures a gap in 65536 units per turn and `0x9B30B0` in 256.

| Entry | Decision observed in the code [F] |
|---|---|
| `AFE670` | Compare the ball bearing (P+0x10C) to travel. Up to 6144 units (33.75°) use the aligned family. From 24576 (135°) test reversal. In between, facing within 8192 of travel and a coarse aim change of at least 60 allow a side step. |
| `AFF630` | Brake, pivot or finish the current clip. When free to turn, compare aim to P+0x42. The usual minimum is 56 coarse units plus one per 72 speed units below 4352. Clips 1 and 2 can use 80, the restriction test 112. Clip 276 resumes at `AFFE78` after the trajectory bearing. |
| `AF71E0` | Preserve phase or switch feet. For 182/198 the speed thresholds include 5120 and 5376 less 12 times P+0x5C. A changed clip can start the lock from the tick table. |
| `A99F00` | Update the live clip, heading and transition. Specialised turns and descriptor searches resume at their guest call returns. |
| `AFCBF0` | Compare both players' travel, approach angles, P+0x114 ball ranges and masked squad ratings (+0x6C). A combined speed above 8192 opens the head-on test. After the early exits the guest chooses the reaction from `AFD060`, including 766/368 at frame 4 and 919 at 8 or 14. |
| `AF3230` | Existing class 12 standing tackle in `game_class12.cpp`. Its frame and substate dispatch is separate from the two-player approach test. |
| `97A6D0`, `979270` | Directed and ordinary stops use 1161 for selected flow 10, 12 and 14 states, otherwise 447 for class 7 or 0. The directed stop also uses 447 for an inactive player. Specialised directed cases resume at `97A844`. The ordinary stop rotates 188/191/192/910 by the signed step. Clip 708 coasts in three bands ending at frames 6 and 19. Both stops keep some guest follow-ups. |
| `97BD60` | Select a standing start, jog, pivot or running change using the requested speed at P+0x90, agility at +0x5C and the heading error. |
| `B2AD40` | D+0x1A gives an offset to a pair of halfwords per frame if nonzero and bit 0 of D+0x0D is set. Otherwise `208330` gives byte pairs indexed by (frame+1)/2. After `BAC710`, 297 straight cases and 236 fixed turns share the speed and `B341F0` movement step. One id exits directly. The remaining 135 event-dependent cases resume at `B2ADE4`. |

[I] The three stop destinations look like a special pose, a standing idle and a neutral reset.
A literal zero request alone does not establish what is visible on the next frame.

## 7. Sampling movement from a clip (`0x936BC0`)

[F] `game_motion_keys.cpp` reads the packed angle and speed keys returned by `0x208330`.
It truncates M+0x38 to a frame index and uses the even frame of the pair as the byte offset.
When an odd frame has a following key, it takes half of the angular gap in active steering
modes and averages the two scaled speeds. A zero first speed byte selects a zero sample.

[F] Steering mode 255 turns P+0x26 toward an angle relative to travel with a maximum step of
3072 turn units. Mode 128 applies the key angle less the requested turn step to P+0x28.
Other nonzero modes set travel relative to facing. M+0x2D reverses the angular adjustment
in the applicable mode. All three paths copy travel to P+0x42.

[F] The speed sample is scaled by P+0x20, optionally blended with P+0x1C, and then applied
directly or approached by at most one tick's step. The motion bank and descriptor window
select that rule. A zero speed byte and an upward limited step each take a backward branch
with an EE checkpoint. Both checkpoints are preserved in the rewrite.

## 8. Clip clock, contact keys and body orientation (15/12)

[F] `27AA10` gates the actor task and changes its final parameters for playback.
`270530` copies the aligned position at `P+E0` or requests the slot's recorded
position. `209830` keeps the descriptor at `M+04` in sync with `M+30`, advances
the blend at `M+48` using `M+4C` and advances or holds the clip clock. `2AE670`
converts frame durations using the motion bank step. The unit step preserves
the input register's high word.

[F] `93CD10` writes five bits of descriptor metadata and returns a pointer to a
contact key. A nonempty interval at descriptor offsets `10/12` changes the frame
index to an offset inside the interval. Below clip 1482 there are 599 explicit
ID matches. Of those, 498 index `C9F3C0` and step by six bytes per key. The
others include fixed addresses, held frames and three-key windows. Higher
IDs use the current bank via `BC03A0`. The keys stay in guest memory.

[F] `97C490` compares the requested direction with travel (`P+28`) using 256
units per turn. Its jogging paths brake at an error of 81 or more. At smaller
errors they turn the body (`P+26`) independently of travel. Sideways clips
offset facing by a quarter turn according to `M+2D`, backwards clips by half
a turn. The slow forward clip copies travel to `P+42` after `930240`. The
other longitudinal clips copy it before the call. See REWRITE §51 for checks.

[F] `99F490` alternates even and odd actor slots when detecting footsteps.
The next pass stores the ball and all 23 actor positions for displacement
tests. Some clip types use foot bones 12 and 13, selected by the mirror bit.
The two original effect emitters remain at `186430` and `186470`.

## 9. Replay poses and locomotion transitions (15/12)

[F] In `game_play_decisions.cpp`, `93FE50` reads two replay samples,
handles skipped samples and mirroring, and chooses linked or independent
poses. A sample carries an 11-bit motion ID and a signed yaw. For a linked
transition, `940600` reconstructs the earlier pose, walks the intermediate
keys and uses `131B90` to blend forward. The foot projection keeps the
vector accumulator before the final term when computing the root correction.

[F] `131B90` prepares both linked lists of bone transforms, calls `12B770`
for rotation and selects translation per node. The selective path retains
the first translation on tagged nodes. Blending can therefore appear both
directly under the player and inside a reconstructed transition.

[F] `A0FC40` tests whether a locomotion change is possible. Clips 192
and 699 reject it immediately. Clips 17–19 and 36 check the body and ball
directions before applying a speed-dependent allowance. For 706–708 the
clip-end test can cause a restart via `209A00` and `207390`. The two
replay managers first ran beyond the normal short window. See REWRITE §52.

## 10. Action movement and stopping (15/12, Track A round 5)

[F] `game_control.cpp` uses byte offsets in decimal below. `1A5F20`
resolves a loaded bank in a table with 24-byte entries. `207BE0` reads
the actor's signed key at +52 and float frame at +56. The entry sentinel
is 32767. Descriptor bytes +1/+2 give start and end in pairs of frames.
Playback wraps only if start is below end. `130970` advances the two
translation streams at `3FB788` and `3FB78C` by 12 bytes and stores XYZ
at +160 and +176, preserving padding and the original float bits.

[F] `937180` uses clip id at actor +48 and compares the truncated frame
to twice the halfword at descriptor +8. The 373 explicit entries include
159 special cases that decline before changing guest state. Common rules
distinguish turning, stepping, holding until a key and waiting for clip
end. Separate call sites matter even when they all invoke `930240`.
Clip 934 can resume in EE after its first test. Out-of-range ids (1434
and above) call `93C1C0`.

[F] `A11DD0` selects and mirrors turns 897–899. `97CD90` resets the
movement class after boundary correction. The twenty exits previously
delegated by `979270` now finish in `finishFreeRun`. Clip 706 waits for
frame 24. Other exits can wait on `207D10`, request a clip with `209A00`
and commit it with `207390`. A timed restart selects substate 4 or 5
and derives the delay at player +98 from the level at +513. A scheduler
stop still resumes at the matching EE checkpoint.

[F] `2794B0` computes a local angle from two bone transforms. `27D0B0`
uses a pose matrix or a 272-byte auxiliary node to compute a world
position. `B13270` checks height, projected ball samples and the nearest
opponent before the trap search at `B135F0`. `B0B6B0` computes contact
geometry, speed and bearing before the motion-specific limits at
`B0B8F8`. `27DA80` filters contacts by distance, frame, last touch and
action, then hands the response to the solver at `27DE7C`. See REWRITE §53.

## 11. Pose, targeting and running turns (Track A round 6)

[F] `A09690` selects the player's body direction or a clip-specific
bone direction. Some turns apply a mirrored 5/16-turn offset.
`A0B8A0` checks alignment for turn animations. `279770` resolves the
look target, with a special case for id 31 and a fallback to the
ball. `27AAB0` propagates pose offsets across 23 actors. `207920`
reports progress between keys in ten-thousandths. `207EE0` interpolates
packed XYZ samples on odd frames before the last key and transforms
the local displacement into world coordinates.

[F] `AB4A60` switches within pairs 43/45, 194/195 and 196/197.
A switch can keep the current key or transfer the relative phase.
At `AB4EA8` the update of +40 and +66 from heading +38 is shared
even when the turn itself is skipped. Subsequent angle comparisons
can select a different speed limit. The steeper speed reduction
uses integer multiplication by 95 and division by 100.

[F] `A99F00` still calls the same helpers at guest call boundaries.
The twelve labels previously handed to the overlay now have C++ paths.
`game_match_choices.cpp` handles seven of them, including the reversal
search. `game_locomotion_finish.cpp` handles the pivot, side step,
spin and ball tracking cases and reuses the existing choice routine.
A scheduled stop can still resume translated code. See REWRITE §54.

## 12. Positioning steps and contact bearings (Track A round 7)

[F] `AA5D60` uses +60 as the step state, +52 as the target and +56
as the turn increment. It checks the current clip before continuing
a step. States 128 and 130 both use clip 908. In state 130, reaching
the target or changing the turn direction takes the player back to
128. The new target is still stored in the delay slot at `AA5F94`.
A stop at the preceding back edge must leave this write pending.

[F] `B04740` tests motion 802 against the predicted ball position.
It can refine the bearing with `9F4E50`, then recompute the contact
point. It rejects a required speed above 6400. A successful start
sets class 14 and substate 48. `B13270` preserves a raw bearing at
stack +670 and adjusts the bearing at +704 before the trap search.
`208310` reads a motion pointer from the current resource at
`+6028 + 4 × id`. `131B60` divides the time by the global scale
at `gp − 23508` using the guest floating-point division.

[F] `2871C0` selects the live or replay ball position. The live path
rereads the ball pointer for each axis. `BCBFA0` dispatches the
highlight sequence through the live table and can scan 23 actors.
Unknown table destinations retain the overlay path. See REWRITE §55.
