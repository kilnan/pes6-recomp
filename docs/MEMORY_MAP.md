# PES6 (SLES-54203) match memory map

The match state in guest RAM, for the native renderer, a new UI/HUD, per-player control and the gradual
decompilation. Everything here is for this exact disc (PAL, SLES-542.03); addresses below 0x900000 are in the
resident ELF / its BSS, 0x930000–0xCCD980 is `game.ovl` (the match overlay), 0x0E07000+ is the big heap.

Code form of this map: `recomp/runtime/pes6_state.{h,cpp}` (reader + JSON dump, see "Reader" at the end).
Verification pictures: `work/mmap/verify_*.png`. Analysis scripts: `work/mmap/*.py`.

Confidence: **[F]** verified here (overlay on a captured frame, value series against the HUD, or a write
experiment), **[D]** taken from the `ext/pes6decomp` project (names/addresses there; checked for plausibility, not
independently proven), **[I]** inference from code or data shape, **[?]** open.

Names like `Pes6MatchPlayers` are pes6decomp's descriptive names (not original symbols); new names introduced here
are marked *(new)*.

## How it was found

- Headless runs (`work/mmap/run.sh`, deterministic pacing; whole runs still differ from each other, so every run is its own sample; `mc_cross_all.txt`: menus → exhibition Austria vs Austria →
  kick-off; the CROSS presses also play the match), with `PES6_STATE_RAMDUMP` (gzip RAM images at chosen frame
  starts, also several consecutive frames) and `PS2X_HEADLESS_FRAME_DIR` (the displayed frame at the same vblank).
- Value series between dumps (clock against the HUD time, position deltas against speed fields), searches for
  unique fields (the human-controlled player), scans for 4×4 matrices (orthonormal rows) to find skeletons,
  static reading of the code that touches each field (`work/dis/main.dis`, `work/dis/game.dis`,
  `work/mmap/absrefs.py` lists absolute data references per function).
- Every position/camera field was checked by projecting it with the camera found and drawing it over the captured
  frame (`work/mmap/overlay.py`, `skel.py`).

## Units and coordinate systems

| | |
|---|---|
| Game ("logic") units [F] | ~255 per metre [D]. x along the pitch (goal lines at ±13465 [D]; goalkeepers at kick-off at x = ±13209), z across, **y vertical with negative = up** (ball resting: y = −28 [D, F]). Pitch centre = origin. Home team (team 0) starts at x < 0. |
| Logic rate [F] | One logic step per vblank (50 Hz PAL) in the match: positions change every vblank and the step equals speed/256 × 1.2 (dt = 1.2, PAL scaled to NTSC speed [D]). The picture is drawn at 25 Hz. |
| Angles [F] | u16, 0x10000 = full turn. The direction of a planar velocity is `atan2(-dz, dx)` (z is "south"): `vx = v cos a`, `vz = −v sin a`. |
| Render units [F] | `render = (−x, y, z) / 5` (game → the space the camera and the model instances use). Verified: every player's model-instance root translation equals its game position mapped this way; the overlays use it. |
| Model units [F] | Player skeletons are in model units, ×0.125 (and a per-player height factor ≈ 0.123–0.128) to render units; hip height ≈ 445 model units, y negative = up. |
| Screen [F] | `[xr yr zr 1] · M(0x3FB2B0)` → `(X/W, Y/W)` in GS primitive coordinates centred on (2048, 2048); in the 512×512 display buffer / headless capture: `px = X/W − 1792`, `py = Y/W − 1792` (checked against the centre circle and the halfway line, which coincide exactly). |

## 1. Match state

### Scene

| Address | Type | Field | Conf. |
|---|---|---|---|
| 0x510FD0 | {u32 id, u32 frames} × 3 | `Pes6SceneStack`; level 0 id **8 = match** (also during kick-off/half-time), 4 = menus, 9 = entrance (enter.ovl), 5 = match select | [D], 8 [F] |
| 0x3E9988 | u32 | `Pes6MatchScene_Phase` (8 throughout play in the runs) | [D] |
| 0x3FAE64 | u8 | index of the per-frame scene handler called by the frame start 0x1210E0 (0 in the match) | [I] |

### Clock and half

| Address | Type | Field | Conf. |
|---|---|---|---|
| 0x591E0C | u32 | `Pes6MatchClock_Remaining`: ticks left in the half; −1 per vblank **while the ball is in play only** (stops at fouls/throw-ins) | [F] |
| 0x591DB8 | u32 | ticks per half *(new)* (15000 = 5 real minutes with the default match length) | [I] |
| — | — | HUD time = (T − remaining) / T × 45 min (+45:00 in the 2nd half). Checked: remaining 14916 → "00:15", 14814 → "00:33" | [F] |
| 0x591E10 | s16 | `Pes6MatchClock_Extra`: stoppage-time ticks (100 → 150 after a foul in the run) | [D], [I] meaning |
| 0x591DCD | u8 | `Pes6MatchContext_Half` (0 = 1st) | [D] |
| 0x591DC4 | u32 | match frame counter (+1 per vblank) | [D], [F] |
| 0x591F13 / 0x591F12 | u8 | set when the half's time runs out / cleared when extra time ends (from `Pes6MatchClock_Update` 0x270C50) | [D] |

### Score, teams, game mode

| Address | Type | Field | Conf. |
|---|---|---|---|
| 0x591EF8 | u8[2] | **goals per team** *(new)* (index = team). Read by the accessors 0x3107E0 / 0x311550; its value indexes the goal list below. Zeroed at match set-up (0x1F9CD0, 0x271720) | [I]; a write test (2–1 held for 100 frames, run m5) changed it but **not the HUD** (still 0–0): the HUD keeps its own copy, updated on the goal event, or this is the goal-list count and the score lives elsewhere. No goal happened in the runs, so it is unconfirmed [?] |
| 0x591AE2 + team·0x8B + n·8 | 8-byte records | goal list per team *(new)*: n-th goal; bytes +0/+1 read by accessors 0x3107A0/0x310760 (scorer/time [?]) | [I] |
| 0x591BB0 / 0x591BB2 | u16 | team ids, home / away (read by `Pes6MatchSetup_PrepareTeams` 0x241320); 0 = Austria in the runs | [I] |
| 0x591BB4 | u8 | `Pes6MatchContext_Stadium` | [D] |
| 0x591C09 | u8 | `Pes6MatchContext_GameMode` (0 = exhibition in the runs) | [D] |
| 0x591BB0… | | `Pes6MatchContext` (match settings and state, ~0x800 bytes) | [D] |

### Play state (in play, foul, throw-in, goal, replay, pause)

| What | Where | Conf. |
|---|---|---|
| ball dead / in play | ball state +0x62 = 0 (dead: kick-off, foul, out of play) vs 1/2/3; the clock only runs in play | [F] |
| last ball action | ball +0x84 (u16) and its frame counter +0x88: 0x5 after passes, 0x1 after kicks/shots, 0xF after the ball went dead (foul/out) | [I] |
| touch history | ball +0x8C (actions) / +0x96 (actor ids), 10 entries, newest first | [D], actors [F] |
| set pieces, goal, replay, pause | **[?]** not separated yet: candidates are the context bytes 0x591F2C (read by 0x3106B8 with values 0–3), 0x591DB7 (gates several AI queries), 0x591F2E (counter) | [?] |

## 2. Players

### Match player table `Pes6MatchPlayers`, 0x58E5B0, 23 × 0x240 bytes

Index = match object id % 23; **ids 1–11 = team 0 (home), 12–22 = team 1 (away)** [F]; entry 0 is a separate
object (at (0, 0, −2560) at kick-off: the referee [I]; the referee/linesmen as objects 23–26 come from 0x299FE0 [D]).

| Offset | Type | Field | Conf. |
|---|---|---|---|
| +0x00 | u8 | match object id | [F] |
| +0x04 | ptr | `info` (0x80-byte record in 0x58DA30 + id·0x80): +0x00 → per-player model record (stride 0x380, at 0x1D8F010 + …), whose **+0x10 = model instance** (section 5) | [F] |
| +0x11 | u8 | squad slot (0–10 starters) | [D], [F] |
| +0x12 | u8 | squad / team (0, 1) | [D], [F] |
| +0x13 | u8 | side | [D] |
| +0x14 | s16 | `goalDirection` +1 / −1 (team 0 = +1 in the 1st half) | [D], [F] |
| +0x16 | u8 | `role` [D]; behaves like the current action class (see Action / animation) | [D], [I] |
| +0x18 | u8 | sub-action (see Action / animation) | [I] |
| +0x1C | s32 | **speed**, 1/256 unit per tick; step = speed/256 × 1.2 per vblank (191 moving samples, error < 1 unit) | [D], [F] |
| +0x26 | u16 | direction used when the ball is at the player's feet [D]; not the movement direction | [D] |
| +0x28 | u16 | **movement direction** (matches the measured displacement in 85% of samples, the rest are turning frames) | [F] |
| +0x2A | u16 | `angle` (0 / 0x8000 by team at kick-off) | [D] |
| +0x47 | u8 | **controller: pad 0–7 controlling this player, 8 = none (AI)** *(new)*; written from the pad cursor table (section 6) by 0x2AE78C and game.ovl 0xAD0780 | [F] (pad 0 = the player under the "1" cursor in 4/4 frames; 8 = all others) |
| +0xE0 | float[3] | **position** (game units; feet, y = 0 on the ground) | [D], [F] |
| +0x1D8 | u16 | per-player frame counter (+1 per vblank) | [I] |
| other | | +0x6C–0x78, +0x88–0xA8 change with movement (targets/AI positions [I]); +0x10C–0x1B0 packed 16-bit pairs changing every frame (AI evaluation tables [I]) | [?] |

### Squad records `Pes6MatchSquads`, 0x592980, [2][32] × 0x348 bytes

Record = 0x592980 + team·32·0x348 + slot·0x348 (team and slot from the match player).

| Offset | Type | Field | Conf. |
|---|---|---|---|
| +0x10 | u8 | **shirt number − 1** *(new)* (slot order 1, 4, 3, 2, 5, 8, 6, 7, 10, 9, 11 = the line-up card) | [F] |
| +0x46 | u16 | **player id in the option-file database** [D]; resolves to the right names (Macho, Scharner, …, Wallner) through the option data (`*(0x530C40 + 5·4)` + id·124, UTF-16 name at +0, shirt name at +0x20) | [F] |
| +0x96 | u8[0x39] | abilities (7-bit) | [D] |
| +0xD8 | u32 (16.16) | **energy** *(new)*: falls slowly for the players on the pitch (≈1 unit per 100 vblanks), constant for the substitutes; start values 80–180 differ per player | [I] (stamina; scale not tied to the HUD bar yet) |

Also: `Pes6MatchLineups` 0x58CE10 (u16 [2][32] ids per side) [D]; `Pes6MatchPlayerState` 0x5F1E14 [D].

### Action / animation

| What | Where | Conf. |
|---|---|---|
| animation layers | model instance +0x140: 4 × {pose buffer, layer descriptor} (section 5); the descriptor (e.g. 0x1D8F940) holds {pose, animation data pointer, time (float), weight (float), rate}; the animation data pointer identifies the clip | [I] |
| action class | match player **+0x16** (u8): changes together with the layer-0 clip in 12 of 13 clip changes over 48 consecutive frames (values 0x07 = default locomotion, 0x0C, 0x0F, 0x16, 0x43, 0x45 seen). pes6decomp calls it `role` (`Pes6MatchPlayer_HasRole` compares it with 0x10/0x11/0x14) | [I] |
| sub-action | +0x18 (u8: 0x01, 0x02, 0x07, 0x20, 0x40, 0x50 seen), changes with clip changes | [I] |
| current animation and frame | layer 0 descriptor: clip pointer (+0x04) and time in seconds (+0x08; frame = time × 50, or × 30 in the clip's own rate [?]) | [I] |

## 3. Ball

`Pes6Ball_Current` = `*(u32*)0x3E7574` (0x5A0B90 in every run) [D, F]. Layer of `include/pes6/ball.h` in pes6decomp.

| Offset | Type | Field | Conf. |
|---|---|---|---|
| +0x10 | float[3] | **position** | [D], [F] (overlay) |
| +0x20 | float[3] | position on the previous tick | [D] |
| +0x30 | float | vertical velocity, 1/256 unit per tick, negative = up | [D], [F] (Δy series) |
| +0x50 | s32 | horizontal speed, 1/256 unit per tick | [D], [F] (Δ = speed/256·1.2 along −dir) |
| +0x58 | u16 | direction of travel (same convention as players: `vz = −v sin`) | [D], [F] |
| +0x62 | u8 | state: 0 dead, 1 air, 2 rolling, 3 at feet, 4 placed | [D], 0/1/2 [F] |
| +0x6A / +0x6C | u16 / u8 | curl counter / direction | [D] |
| +0x74 | s32 | spin (sign = top/back spin) | [D] |
| +0x84 / +0x88 | u16 / s32 | last action / frames since | [D] |
| +0x96 | u8[10] | **ids of the last players to touch it**, newest first (0xFF none) | [D], [F] (= the nearest player after passes) |

Possessor: there is no separate "owner" while dribbling in these runs (state stays 1/2 and the dribbler keeps
re-touching): use `touchActors[0]` (+0x96) and, if state = 3, the ball is at that player's feet. 0x591E18
(`Pes6MatchState.owner` [D]) held the kick-off taker and was 0 afterwards [?].

Context bytes 0x591E4C–0x591E56 hold small per-team lists of player ids that follow the ball (nearest/marking
players [I]); 0x591E57 = last touch [D, F].

## 4. Camera

### Camera module (render units), 0x3FB0A0–0x3FB410

Recomputed by `func_0012A110` whenever the dirty byte 0x3FB402 is set; getters 0x129B60–0x129C60 return the
matrices below.

| Address | Content | Conf. |
|---|---|---|
| 0x3FB230 (= copy at 0x3FB270) | **world → view** (row vectors, render units); set by 0x12A0D0 (dirty flag) | [F] (the eye maps to (0,0,0), the target to (0,0,distance)) |
| 0x3FB3B0 | its inverse (view → world): the translation row is the eye in render units. (Session 16 called it the "view matrix used for rendering": it is the camera-to-world matrix.) | [F] |
| 0x3FB1B0 | view → screen (`sceVu0ViewScreenMatrix`, 0x104398): focal 1430 (x) / 1906.67 (y), centre 2048 | [F] |
| 0x3FB2B0 | **world → screen** = world→view · view→screen; `[xr yr zr 1]·M` → (X/W, Y/W) GS coordinates | [F] (all overlays) |
| 0x3FB2F0 | world → screen without the 2048 offset (for clipping) | [I] |
| 0x3FB330 | normalised projection (5.586 = 1430/256, 7.448 = 1906.67/256) | [I] |
| 0x3FB0F0 | float focal length 1430 (horizontal FOV = 2·atan(256/1430) = 20.3°, vertical 2·atan(256/1906.7) = 15.3° over the 512-line buffer) | [I] |

### Match camera state (game units), 0x520540 (current) and 0x520460 (previous frame)

| Address | Content | Conf. |
|---|---|---|
| 0x520590 | **eye** (game units) | [F] |
| 0x5205A0 | **target** (game units; on the optical axis) | [F] |
| 0x5205B0 | distance eye–target (game units) | [F] |
| 0x5205C0 | forward unit vector (render axes) | [F] |
| 0x5205D0 | pitch (rad), yaw, roll | [F] (session 16) |
| 0x5205E0 | camera-to-world matrix (render units), passed to 0x12A0D0 every frame (session 17) | [F] |
| 0x520570 | near 50, far 16000, focal 1430 | [I] |

## 5. Skeletons and the poses that reach VU1

Chain from a match player to its skeleton [F]:
`player (0x58E5B0 + id·0x240) +0x04 → info, info +0x00 → model record (stride 0x380), record +0x10 → model
instance` (the "model object"; also in the JSON as `model`).

### Model instance (one per player; heap, e.g. 0x1E12460)

| Offset | Type | Field | Conf. |
|---|---|---|---|
| +0x00 | u8[8] | header (04 01 01 00 02 03 03 05), then pointers to the layer table | [I] |
| +0x50 | float[4][4] | **root matrix, render units**: rotation about y (the player's facing) + translation = the player's position mapped to render units (−x/5, y/5, z/5) | [F] |
| +0x90 | float[4][4] | identity (local offset [?]) | [I] |
| +0x140 | 4 × {ptr pose, ptr layer descriptor} | **animation layers**; **layer 0 = the pose that is drawn** | [F] (overlay, below) |
| +0x160 | 5 × {ptr part model, ptr part instance} | model parts (body, head, …; the part model is the mesh, e.g. 0x1B06100 in session 31) | [I] |

### Pose buffer (per layer): 19 bones × 0x110 bytes

| Offset | Type | Field | Conf. |
|---|---|---|---|
| +0x00 | float[4][4] | **bone matrix in model space** (rows = axes, row 3 = joint position; model units: hips ≈ (−4, −445, −26), feet ≈ y −40, head ≈ y −650; y negative = up) | [F] |
| +0x40 | float[4] | joint position (copy) | [I] |
| +0x50… | float[4] | rotation quaternions (current/previous/blended), +0x70 weights 1/30 | [I] |
| +0x100 / +0x104 / +0x108 | ptr | links: +0x104 = next bone, +0x108 = parent bone (the skeleton overlays draw bone → +0x108) | [F] (shapes are anatomical) |

**World position of a joint** (render units) = `[t·s, 1] · root`, with t = row 3 of the bone matrix of **layer 0** and
s ≈ 0.125 × the player's height factor (0.123–0.13; 0.128 used in the overlay; exact per-player value: the ratio
between the part palette's and the pose's joint positions, e.g. 0.1294 for one player). Full bone transform:
`B(layer 0) · diag(s) · root`; screen: `· M(0x3FB2B0)`.

Verified: `work/mmap/verify_skeletons.png` (run m5, RAM at vb 4600, frame vb 4601): all 22 skeletons of layer 0
sit on the players, including a running player's extended rear leg and a standing player's arms/knees/feet.
Layers 1–3 are blend sources (another clip, e.g. the next step) and do not match the picture; the part palettes
match only standing players at the frame start (they are one drawn frame behind, see below).

### Layer descriptor (e.g. 0x1D8F940)

`+0x00` pose buffer, `+0x04` animation clip data pointer (identifies the clip; clips live in the motion bank around
0x0772000/0x10265EC/0x11C9xxx in the runs), `+0x08` float time in seconds (+0.02 per vblank), `+0x0C` weight, `+0x10`
clip duration (s) [I].

### What reaches VU1

- Part instance (`fffe0003` header) **+0x1C → skinning palette: 19 × float[4][4] (stride 0x40)** = the bone matrices
  in model space × per-axis player scale (row norms 0.125–0.129: height and build), e.g. hips (−0.52, −58.5, −3.1)
  [F: values = layer-0 matrices × scale for players that do not move; one drawn frame behind for moving players].
  +0x20 = end of the palette.
- VU1 program 0x10 (session 38) receives bone matrices that are "orthonormal × model scale" with the view
  premultiplied by the EE and W = view Z: i.e. `palette · root · worldToView(0x3FB230)` [I: consistent with the
  matrices above; a per-matrix comparison against `PS2X_VU1_PROGDUMP` was prepared (`work/mmap/bonetrace.py`) but
  not run, because the diagnostic runtime build was too slow on the shared machine].
- The packets themselves are built in the scratchpad (0x70000000, 0x1435B0 per part, session 31), not in RAM: they
  are not in a RAM image.

### Which model belongs to which player

Through the chain above (match player → info → model record → instance) [F]; the instance's root translation
equals that player's position (checked for all 22, every dump). The referee/linesmen have their own instances (the
same scan finds ~91-matrix blocks for them) [I].

## 6. Control: pads, cursors, AI

### Pad cursor table *(new)*, 0x592800, 8 × 0x28 bytes (index = pad 0–7)

| Offset | Type | Field | Conf. |
|---|---|---|---|
| +0x00 | u8 | pad present/index (0 for the active pad, 0xFF unused) | [I] |
| +0x0C | u8 | 1 for the active pad (side/team flag [?]), 0xFF unused | [?] |
| +0x0E | u8 | counter (cursor-change timer [?]) | [?] |
| +0x10 | u8 | **id of the player under this pad's cursor** (0xFF none); equals the player whose +0x47 is this pad, at every dump | [F] |
| +0x11 | u8 | previous / candidate cursor player | [I] |

Writers: game.ovl `0xAD0720` (cursor assignment: sets player +0x47 = 8, then searches this table for an entry
whose +0x10 is the player and copies the pad index), resident `0x2AE750` region (same from a 40-byte record).
Entry 8 (0x592940) is not a pad (0x00 0xFF … header) [?].

Menu side: `Pes6PadAssign` 0x3AA200 (8 × 0x34, side per pad from the side-select screen) [D]; it is read by the
menus (0x23FFA0–0x24E000), not by game.ovl.

### Human vs AI

- The per-player switch is the byte +0x47 (8 = AI). Functions in game.ovl that read it (candidates for the place
  where AI and human input part ways; not traced): 0xA426D0, 0xA6FCB0 (several reads), 0x99E470, 0x9F2940,
  0xA06F90 (16 callers), 0xA92890, 0xAB6xxx, 0xADA2xx, 0xB2A0xx, 0xBF14xx, 0xC32688; resident 0x163700–0x163E60,
  0x1A73E8, 0x1AB984, 0x27038C, 0x2B0EA0, 0x325A9C. **[?]**
- The AI query API the decomp calls "ai" (0x30D230–0x3139A0: small accessors over the player table, squads, ball
  and context) is what the decision code calls [D].
- "One fixed footballer per pad" (TODO "22 players"): writing the cursor table (+0x10) and keeping it from being
  reassigned is the obvious lever; the switching logic (0xAD0720 and its 3 callers) has to be held off. Untested.

## Verification pictures (`work/mmap/`)

| File | What it shows |
|---|---|
| `verify_players_ball.png` | run m2, three moments (kick-off, 00:33, 02:11): the 22 player positions (+0xE0), object 0 and the ball (+0x10), projected with 0x3FB2B0 on the frame captured 1–3 vblanks later. Each marker sits at the player's feet / on the ball |
| `verify_controller_cursor.png` | four moments: the player with +0x47 = 0 (red) is the one under the "1" cursor each time; the HUD name card names the same player (Wallner = id 11, Kiesenebner = id 6) |
| `verify_skeletons.png` | run m5, vb 4600: layer-0 skeletons of all 22 players on the frame of vb 4601, with close-ups of a running and a standing player |
| `verify_json_reader.png` | the same frame drawn only from the `PES6_STATE_DUMP` JSON line of vb 4600 (positions, shirt numbers, velocity vectors, controller, ball, worldToScreen): end-to-end check of the reader |

RAM images and frames behind them: `work/mmap/runs/m2ram`, `m2frames`, `m5ram`, `m5frames` (game data, stay in
`work/`). Scripts: `mm.py` (dump reader), `overlay.py`, `skel.py`, `matscan.py` (4×4 matrix scan), `absrefs.py`
(absolute data references per function), `bonetrace.py` (VU1 bone matrices → RAM, needs a progdump), `build.sh` /
`run.sh` (private build `work/mmap/pes6_mm` from a snapshot of the harness objects in `work/harness-build-mm`).

## Reader (`recomp/runtime/pes6_state.{h,cpp}`)

Hooks the frame start 0x1210E0 (one call per vblank in the match, before the scene update) when one of these is set:

| Switch | Effect |
|---|---|
| `PES6_STATE_DUMP=<file>` | one JSON object per frame (JSON lines): scene, clock, half, score, team ids, pad cursors, 22 players (id, team, slot, shirt, dbId, controller, speed, directions, energy, model instance, position, velocity), ball, camera (eye, target, focal, world→view and world→screen matrices) |
| `PES6_STATE_EVERY=<n>` | every n-th frame only |
| `PES6_STATE_ALL=1` | also outside the match scene |
| `PES6_STATE_RAMDUMP=<dir>,<from>,<to>,<every>[,<burst>]` | gzip RAM images at `<burst>` consecutive frame starts from `<from>` every `<every>` |
| `PES6_STATE_LOG=<from>,<to>` | a log line per frame start (to line up with `[gs:snap]`) |
| `PES6_STATE_POKE=<from>:<to>:<hex addr>:<1/2/4/f>:<value>[;…]` | write a value at each frame start in the window (experiments) |
| `PES6_STATE_MATCHREL=1` | the windows count frame starts since the match scene began instead of vblanks |

`pes6::readState(rdram, MatchState&)` can be called from anywhere (e.g. a renderer thread at vblank); it takes no
lock, so a reader on another thread can see a half-updated frame.

## Open

- Score: confirm 0x591EF8 with a real goal (a run with a scripted shot, or a RAM diff around the scorer close-up
  of session 31), and find the HUD's copy.
- Play state (foul, throw-in, corner, goal kick, goal, replay, pause): a set of dumps around each event; the
  candidates are listed in section 1.
- Action ids: a table of +0x16/+0x18 values against what the players do (frames + dense dumps), and the clip
  table behind the layer-0 clip pointers.
- Stamina: tie squad +0xD8 to the HUD stamina bar (or to the player's stamina ability).
- Bones: one per-matrix comparison of `palette · root · worldToView` with the VU1 data (`PS2X_VU1_PROGDUMP`, entry
  0x10; `work/mmap/bonetrace.py` is ready) and the exact per-player scale factor (the palette is one drawn frame
  behind; the per-axis scale is in its row norms). The 19 bone names (order: pelvis/hips, thighs, knees, spine,
  chest, neck, clavicles, arms, head, feet, hands …) are not assigned yet.
- Control: which game.ovl function decides for AI players (the readers of +0x47 listed in section 6), and a test of
  "one fixed footballer per pad" (hold 0x592800+pad·0x28+0x10 and +0x47).
- Second pad: the cursor table has 8 entries; check entry 1 with a pad on port 2 (multiplayer work).
- Referee/linesmen (ids 0, 23–26) and the free object 28 (`Pes6MatchObj28_Position` 0x5E1A20) are not decoded.
- Heap addresses (model instances, palettes) change between runs; always follow the pointer chain.
