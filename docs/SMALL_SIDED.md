# Small-sided mode (5 v 5 / 7 v 7, first person): feasibility (6/12)

Study only, no code changed, no emulator run. Sources: `work/dis/game.dis`, `work/dis/main.dis`, `training_free`
disassembled from `work/gen/training_free/image.elf`, the function maps `work/funcmaps/*.csv`, the generated code
(`work/gen/*/raw`), and the docs `GAME_INTERNALS.md`, `GAME_AI.md` (overview, §7, §11, §15), `GAME_PLAYERS.md`,
`GAME_BALL.md`, `MEMORY_MAP.md`, `ELEVEN_HUMANS.md`, `GAME_CAMERA.md` §8, `REWRITE.md`. Scan scripts were throwaway
(constant scans over the objdump listings, described in §3.1 so they can be redone).

Legend as elsewhere: **[F]** verified (live or by a verified rewrite), **[R]** read in the disassembly here, **[I]**
inferred from code/data shape, **[?]** open. Addresses are PAL SLES-542.03; `game.ovl` 0x930000+, `training_free`
(slot 5, the second half of the match engine) 0x8F6000+, resident ELF below.

What already exists for the "one human in first person" part: `PES6_LOCK` (one pad locked on one player,
`ELEVEN_HUMANS.md` A, full match [F]) and `PES6_CAM=player1st` (our own camera, `GAME_CAMERA.md` §8 [F]). Neither
depends on the number of players or on the pitch size: the first-person camera computes its pose from the locked
player and the ball and contains no pitch constant [R: `pes6_camera.cpp`].

## 1. Fewer players

### 1.1 How the game already copes [R]

- **"On the pitch" is one predicate**: `0xBDB8B0(p)` = info record `+0x2C` = 1 **and** squad record `+0xD4` = 1 **and**
  squad `+0xF8` = 0 **and** (net play or squad `+0x14` = 0) **and** action class `+0x16` != 255 (squad record =
  `0x592980 + team·0x6900 + slot·0x348`). It is called from **163 sites** (81 in `game.ovl`, 82 in `training_free`):
  the AI's loops (lines, presser, overlap, offside line of §7.3 in GAME_AI, set pieces `0x944A50`/`0x953400`) skip
  absent players through it.
- **The control tick** skips players whose info `+0x2C` is 0 (`0xAD0A20`, GAME_PLAYERS §2 [F]).
- **Absent players are switched off**: `0xC36020` (called from `0xC35600`) walks the 22 players; for each one not on
  the pitch it clears info `+0x2C` (`sb zero,44(v1)` at `0xC361BC`) and decides from squad `+0xF8` and the status
  `0x277360(squad+0xF0)` whether he comes back (`+0xD4` = 1) or stays off (`+0xD4` = 0). Reading: `+0xF8` = off for
  treatment (injury) [I].
- **The 7-player rule**: `0xBCC670(team)` counts, over the 11 line-up positions (`0x591A90 + 139·team`, byte +7..),
  the players on the pitch (`+0xD4`) plus those off for treatment who can return; **`slti v0,s4,7` at `0xBCC834`**:
  7 or more → 0 (fine). Fewer → 2 if a substitute can still bring the side back (subs left = `0x591BC3` max −
  `0x591EF8[team]` used, bench slots ≥ 11 available), else 1. `0xBCC980` asks it for both teams (1 wins over 2).
  Callers: `0xBFBB00` (a match-flow step: result 1 → next step 43, 2 → 31, 0 → 46; flags `0x5922E8/E9` per team)
  and `0xC36020`. Reading: 43 = the match is stopped/abandoned, 31 = forced substitution [I]; the result awarded
  for an abandoned match is not traced [?].
- **Substitutions**: queue `0x9A1580`, executed by `0x9A0F10` (swaps squad slots over 32 entries, clears `+0xF8`);
  `0x591EF8[team]` counts them (GAME_INTERNALS §9b) [R/I].

### 1.2 Starting with N players

No menu or data option for fewer than 11 [I]. The workable lever is the same state the game uses for a sent-off or
injured player: before the kick-off, for every starter to drop, **squad `+0xD4` = 0** (the resident match set-up
`0x256440` writes `+0xD4` and clears `+0xD5..D7` [R]; a hook right after it, or at the first match tick, is the place).
`0xC36020` then switches the object off, and every AI loop skips him through `0xBDB8B0`.
- **7 v 7** passes the 7-player rule as is (7 is not < 7). One red card or injury then triggers it (as in a real
  match) unless it is overridden.
- **5 v 5** needs `0xBCC980` (or `0xBCC670`) overridden to return 0, else the flow goes to step 43/31 at the first
  check. One small override, opt-in.
- Editing the team/formation data the match loads (11 slots in the line-up `0x591A90`, roles, grid cells) cannot
  express "fewer than 11": every table has 11 or 10 fixed entries (§1.3). Removing players is the way; the data is
  then rewritten for the ones left (§2).
- Open [?] (one headless run each, by an agent with emulator budget): is `0xC35600` run before the kick-off (else the
  removed men stand at the kick-off and are drawn until the first stoppage; fallback: clear info `+0x2C` ourselves),
  the entrance scene (11 walk out; `PES6_SKIP_ENTRANCE` avoids it), the radar dots, the kick-off taker pair.

### 1.3 Where 11 / 22 is assumed (all fixed-size, none breaks with absent players) [R unless marked]

| What | Where | With fewer players |
|---|---|---|
| ids 1..11 home, 12..22 away, keeper = 1 / 12 | player table `0x58E5B0` (23 × 0x240), `0xAD0720`, `0x9983C0` | unchanged: absent ids are inactive |
| formation slot `(id − 2) % 11` → 10 cells per team | `0x9E20D0`, cells `0xCB5644/0xCB564E + 20·team` | cells of absent men unused; the others keep their 11-a-side cells (§2) |
| 7 × 15 grid (depth bands 3,847 from −13,465 step 256; width bands 2,494 from −8,729 step 166) | s16 tables `0xCAA8E8/0xCAA900`, `0xCAA920/0xCAA930` | unchanged; pitch-sized (§3) |
| marking: 10 slots | `0x90D6F0` MarkingAssignment, `0xCB5348[10]` | pairs only present attackers/defenders [I] |
| 22 order/marker slots, 22 × 0x40 AI entries | `0xCB595C`, `0xCB52A0 + 0x6BC` | fixed arrays, entries unused |
| stamina, lines, threat: "all 22", "the 10 outfield" | `0x989920`, `0x907230`, `0x911160` | filtered by `0xBDB8B0` / activity [I] |
| 11 line-up positions, the 7 rule | `0xBCC670` | §1.1 |
| player switch: the 11 of the team, best 8 | `0x9983C0` | excludes inactive (GAME_PLAYERS §9) |
| role adjusters and role-chosen jobs | roles `+0x10` 8..40; MainPresser picks among the centre-backs of `0x9192A0`, ForwardRunner/BehindRunner by role ≥ 29, FlankRunners roles 1, 2, 6-9, CoverWingers role tables `0x92E000/0x92E010` | **a missing role = a job nobody does** (no centre-back → no presser) [I]: give the men left the roles the jobs need (§2) |

Below 7: the abandon rule above (`0xBCC834`); nothing else found that counts players [R: every function with an
11-loop and a compare with 7 that reads `+0xD4`/`+0xF8` or calls `0xBDB8B0` was checked; the others are state
machines or set-piece layouts].

## 2. Formations for 5 / 7

- **Format** [F, GAME_AI §7.2]: per team 10 depth bytes and 10 width bytes (`0xCB5644`, `0xCB564E`, stride 20), each a
  cell of the 7 × 15 grid (`byte = band·15 + step`); plus each player's role `+0x10` (8..40) and arrow `+0x1DC`. The
  writer of the cells is not in `game.ovl` (only `0x9E20D0` reads them; the copy comes through a pointer) [?]; writing
  them after the line-up is loaded is enough, the reader takes them every call.
- **Own positions**: two ways, both opt-in.
  1. write the cells of the men left (and their roles) at the kick-off: the original AI then spaces them by itself;
  2. with `PES6_REWRITE=aipos` (bit-identical rewrite, GAME_AI §7.5) use `FormationTuning` (slide, lateral shift,
     normalisers, clamps) and `setOffBallHook` to place each man freely (e.g. a 2-1-1 / 2-3-1 shape), keeping the
     original's slide with the ball.
- **Missing roles**: the dispatcher and behaviours work on any subset; what goes missing is the team jobs bound to a
  role (table in §1.3). With 5 or 7, give: 1 keeper, ≥ 1 centre-back role (presser, last man), wide roles 8-9 or
  15-16/22-23 for the overlap and flank runs, one role ≥ 29 for the runs in behind. Tuning that matters on a
  small team: `OffBallTuning` margins, `DefensiveTuning.roleSqueeze`, `MarkingTuning`, `PresserTuning` (GAME_AI §7.6,
  §13.3). The AI API (`AI_API.md`) can also drive a whole team if the original's shape is not good enough.

## 3. Pitch size

### 3.1 It is not one set of constants: it is ~2,200 scattered immediates [R]

PES6 builds every pitch coordinate as a float immediate (`lui` + `ori` + `mtc1`; in the generated code
`SET_GPR_S32(..., 18002 << 16)` then `| 25600` for 13,465). No table, no global. Units fit **256 per metre** exactly
for the markings (box 4,224 = 16.5 m, goal area 1,408 = 5.5 m, spot 2,816 = 11 m) [I]. Count of the float-immediate
sites (script: every `lui` with its `ori` within 5 instructions decoded as a float; `abs` value matched):

| Value | Meaning | game.ovl | resident | training_free | total |
|---|---|---|---|---|---|
| 13,465 | goal line (52.6 m) | 505 | 44 | 46 | 595 |
| 8,729 | touchline (34.1 m) | 237 | 38 | 36 | 311 |
| 9,241 | penalty-area line (goal line − 16.5 m) | 197 | 28 | 26 | 251 |
| 5,160 | penalty-area half width (20.2 m) | 184 | 32 | 26 | 242 |
| 6,732.5 | quarter length (kick-off focus, zones) | 39 | 9 | 29 | 77 |
| 12,057 / 10,649 | goal-area line / penalty spot | 61 / 63 | 9 / 0 | 12 / 6 | 151 |
| 13,337 / 8,601 / 13,209 | clamps (line − 128) / keeper line (− 256) | 56 / 16 / 34 | 0 | 5 / 2 / 7 | 120 |
| 8,217 | a zone edge (team phase 3 limit) [?] | 53 | 2 | 3 | 58 |
| 939 / 951 | inner / outer post half-width (3.67 m) | 96 / 76 | 1 / 7 | 0 | 180 |
| 13,721 / 13,935 | behind the goal line (net) | 14 / 18 | 0 | 0 | 32 |
| 12,441, 12,185, 13,401, 13,440, 9,497, 13,433 | other edges (corner spot 13,433 × 8,457 seen live) | 130 | 8 | 3 | 141 |
| **all** | | **1,779 sites in 594 functions** | **178 in 81** | **201 in 51** | **~2,160 in ~725** |

Plus: integer immediates (`li`) of the same values, ~15 sites; float words in `game.ovl` data (13,465 ×4, 8,729 ×4)
and the four s16 grid tables above; 2,344 (goal-area half width 9.16 m, also the corner focus z: 126 sites, ambiguous);
crossbar −624/−640 (2.44 m); derived values not identified yet (7,193, 7,705, 4,364.5, 10,265 ...) [?].

### 3.2 Where the main checks are [R]

- **Goal line / goal**: `0x9B21E0` (from `Pes6Ball_Update` `0x286A60`, GAME_BALL §2) compares the ball x with 13,465,
  `0x9B20D0` interpolates the crossing point, `0x9B22D0` = `|x| <= 13,465`; the cluster `0x9B13D0..0x9B2B30` (13,465 and
  939) raises the restarts: **`0xC00440(event, team)` is the referee's whistle** (sets `0x5926FD..0x592700`, the spot
  `0x591E58/60`, the restart type `0x591F24` through `0xBFFEF0`, flow state 10 via `0x9E1D30`). Events seen at its 12
  call sites: 2 and 3 from the ball-out cluster, 4 from `0xB966A0`, 5 from `0xBC2630`, 1 from `0xBC54E0`.
- **Offside**: `0xBC2630` takes the offending man's position, clamps it (13,337, 12,057, 8,601) and whistles event 5
  [I: offside free kick]; the decision is likely `0xBC2C10`, called first [?]. The offside line itself is `0x907230`
  (`0x591E90`, second-deepest) [R, GAME_AI §11].
- **Touchline**: not pinned down; the 8,729 sites in the ball/flow code (`0x93F720`) are the candidates [?].
- **Ball physics** has no pitch bounds (GAME_BALL §3) except the angle to goal (13,465 · direction); posts, bar and net
  collisions are `game.ovl` code full of 939/951/−624/13,935 (`0xBA27F0`: 21 post constants, `0xAA1110` net) [I].
- **AI**: the readable rewrites already carry their pitch constants as named tuning (`FormationTuning.focusMaxX/maxZ`,
  `DefensiveTuning.goalLineX`, `OffBallTuning.maxDepth`, ThreatRating, roles; 28 mentions in `recomp/game`) [F].
- **Cameras** (resident): Player cam `0x1FD160`, vertical cams `0x200120`, `0x203250`, `0x2041F0`, the replay auto
  camera `0x205960/0x206930/0x206F80`. The default side camera `0x1FE124` has none (it follows the ball). **Our
  first-person camera has none** [R].

### 3.3 Pitch mesh, lines, goals [I]

- The grass, its markings, stands, crowd, net and boards are stadium models (type-6 unlit parts, 8 models drawn from
  `0x1826C8`/`0x182620`, 27 groups at `*0x51FF38`; GAME_INTERNALS §3.5, GAME_CAMERA §7-8). Nothing in the code draws
  "lines": they come with the stadium's mesh/texture. Whether the markings are their own parts/texture or baked into
  the grass tiles is **[?]**: one look at an existing texture dump (`work/texdump*`, `PES6_TEX_DUMP`) answers it.
- So the pitch cannot be scaled as a parameter. Options: hide/replace the markings with `PES6_TEX_REPLACE` (texture
  pack by texel hash, exists) and draw our own lines in our renderer (it already draws the stadium parts on the GPU,
  `:stadium`, and has the world→screen matrix); move the goal models with a draw-matrix tweak in the
  `Pes6Model_Draw` hook (`0x142ED0`, the caller `ra` identifies the object).
- **Goals**: at x = ±13,465 in the logic (posts at |z| 939..951, bar y −624..−640, net to 13,935) and wherever the
  stadium model puts them; both must move together.

**Rough count of the places that would change for a real smaller pitch**: ~2,200 immediates in ~725 functions (three
code images), a few data tables, the goal/net models, the markings, plus the derived constants still unknown.

## 4. Small-sided rules

| Rule | How | Cost |
|---|---|---|
| **Offside off** | override the event-5 whistle (`0xBC2630`, or the decision `0xBC2C10` once confirmed) to do nothing; optionally let the AI ignore the line (`OffBallTuning` margins / `setOffBallHook`; ThreatRating still rates by the line) | **cheap**: one override + one confirming run |
| **Rolling substitutions** | unlimited: reset `0x591EF8[team]` or raise `0x591BC3`; re-entry of a replaced man and a quick swap without a stoppage are not traced (`0x9A0F10` runs at stoppages) [?] | unlimited: cheap; true rolling: medium |
| **Kick-ins instead of throw-ins** | when the ball crosses the touchline, whistle a free kick (event of type 1) at the crossing spot instead of event 2/3 (remap in `0xC00440`'s caller or in `0xBFFEF0`); the free-kick layout (`0xC68E00`, wall) then runs as usual | **cheap-medium**: one remap; the wall/distance logic may need a tweak |
| No 7-player abandon (5 v 5) | `0xBCC980` → 0 | cheap |
| Smaller goals / no penalty area | part of the constant work of §3 | expensive |

## 5. Paths

| | (a) N v N on the normal pitch | (b) + own smaller area (rendering + rule checks) | (c) real smaller pitch |
|---|---|---|---|
| Work | remove starters (`+0xD4` hook), `0xBCC980` override (5 v 5), formation cells + roles for the men left, AI tuning (aipos/aiteam structs), offside off, kick-ins; with `PES6_LOCK` + `player1st` | (a) + our touchlines: our own out-of-play test calling `0xC00440` at the crossing spot; AI clamps (`FormationTuning.maxZ`, OffBallHook, RunToPoint); lines drawn by us, original markings hidden by texture replacement | a switchable constant pass over the generated code (site table → `pitchK(site, value)`, original value by default so `port_check` stays IDENTICO), the data tables, goals and net moved, our markings, then rule/AI/camera fixes for every missed constant |
| Estimate | **2-3 agent-nights** (1 build + 2 verify; runs by an agent with emulator budget) | **+2-3** (4-6 total) | **+8-12** (10-15 total), open-ended tail |
| Risks | kick-off/entrance with absent men (`0xC35600` timing), set pieces built for 11 (free-kick layout, corner markers), role-bound jobs nobody does, radar | **the goals pin the length**: without moving them the area can only be narrowed (e.g. 105 × 40 m); shortening needs the goal-line/post/net logic moved, i.e. most of (c); AI passes and clears into the old width → many restarts | missed or derived constants (silent wrong rules), ~725 functions to re-verify, AI distances tuned for 105 m (passes, shots, pressing), replays/cutscenes, stadium boards stay at the old edge |
| What the user sees | 5 or 7 a side on the full 105 × 68 pitch: correct play, but a lot of empty grass and long runs; 7 v 7 reasonable, 5 v 5 sparse | a long narrow field with our lines, boards far away; throw-ins/kick-ins at our lines | a real small pitch inside the stadium, small-sided goals at the right place, AI playing tight |

**Recommendation.** Do **(a) first, 7 v 7**: it uses only states the game already handles (sent-off/injured players),
no pitch change, and it is playable in first person with `PES6_LOCK` + `PES6_CAM=player1st` from day one; 5 v 5 adds
one override. Add offside off and kick-ins (cheap). Decide on (c) after playing (a): (b) buys little because the goals
fix the length, so the real step to "small-sided" is (c). If (c) is wanted, start with a read-only site table (the
scan above, each site tagged goal line/touchline/box/goal) and the goal-line/post/net cluster only (`0x9B13D0..
0x9B2B30`, `0xBA27F0`, `0xAA1110`, ~40 functions) on a shortened pitch, before touching the remaining ~680.

## 6. Open, for the agents with the emulator

1. `+0xD4` = 0 on 4 starters per side before the kick-off: are they switched off before the kick-off, drawn, on the
   radar; kick-off and first stoppage pass (`0xC35600` timing).
2. Same with 6 per side and `0xBCC980` → 0: no step 43/31.
3. Confirm event 5 = offside (`0xBC2630`) and the decision function (`0xBC2C10`).
4. Texture dump: are the markings a separate texture.
