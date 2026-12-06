# Pitch geometry map: every place the game encodes the pitch (7/12)

First step towards a real smaller pitch (`SMALL_SIDED.md` path (c)). Goal: understanding, not a patch. Static only, no
emulator run. Tool: `tools/pitch_constants.py` (decodes the ELF images itself, ~5 s); site list: `docs/pitch_sites.csv`
(addresses, values, labels, category; no game bytes). Images: resident `main`, `game.ovl` (0x930000+),
`training_free` (slot 5, the second half of the match engine, 0x8F6000+). `--images all` adds the other overlays.

Legend: **[F]** verified (live or by a verified rewrite), **[R]** read in the code here, **[I]** inferred, **[?]** open.
Every per-site meaning in the CSV is **[I]** (value + instruction context); categories from docs/rewrites are [F]/[R],
from the call graph [I].

```
tools/pitch_constants.py                         # summary: counts per image, category, label, encoding; data tables
tools/pitch_constants.py --csv docs/pitch_sites.csv --funcs f.csv --data d.csv
tools/pitch_constants.py --func 0x9E20D0         # the sites of one function with use and axis
tools/pitch_constants.py --min-conf high --images all
```

## 1. Vocabulary: the pitch in game units [R; units F, MEMORY_MAP]

256 units per metre, origin = centre spot, x along the pitch, z across, y vertical (negative = up). The pitch is
2·13,465 × 2·8,729 = **105.2 × 68.2 m**.

| Label | Value | Meaning | Sites |
|---|---|---|---|
| L | 13,465 | goal line (half length) | 590 exact + 385 derived |
| W | 8,729 | touchline (half width) | 308 + 369 |
| PA / PAW | 9,241 / 5,160 | penalty-area line (L − 16.5 m) / half width (20.16 m) | 254 + 94 / 242 |
| GA / GAW | 12,057 / 2,344 | goal-area line (L − 5.5 m) / half width (9.16 m) | 82 + 136 / 109 |
| SPOT | 10,649 | penalty spot (L − 11 m) | 69 + 82 |
| POSTI / POSTO | 939 / 951 | post, inner / outer half width (goal 7.33 m) | 97 / 83 |
| BAR, BAR2 | 624 / 640 (y, negative) | crossbar underside / top | 40 |
| NET | 13,935 | back of the net (L + 1.84 m) | 18 + 2 |
| L/2, W/2, 2L, 2W | 6,732.5, 4,364.5, 26,930, 17,458 | quarter line (kick-off focus), normalisers | 130 |
| squared, /5, reciprocal | L², W², L/5, 2L/5 ... | distances², render units | 20 |

**Derived** = base ± d, d a multiple of 8 up to 2,048 (nearest base; when another axis' base also fits both are
listed, `PA+512/W+1024`, and the operand's axis, when known, puts the right one first). Common margins: L−128 (clamp
0.5 m inside, 61), L−256 (keeper line, 40), L+1,024 / W+1,024 (4 m outside the lines, 92), W−512 (56), W−1,536, W−2,048,
GA±128/384/640, SPOT+128/W+2,048 = 10,777 (the formation normaliser of `0x9E20D0`, GAME_AI §7.2). Confidence: high =
odd or .5 values (rare elsewhere), medium = exact even names, low = generic values (640, 624, 2,344, 4,224 ...), kept
only when the same function has a stronger site.

**Not found as constants** [R]: the halfway line and the centre (x = 0, z = 0: sign tests), the centre circle (2,342
/ 9.15 m: 0 sites), the corner arc (1 m), the corner spot z 8,457 (= W−272: 0 sites; computed or from data [?]; its x
13,433 = L−32 has 13), the offside line (computed from players, `0x907230`, GAME_AI §11).

## 2. Counts [R: tool output, 7/12]

**3,113 sites in 865 functions**: game.ovl 2,493 in 681, main 265 in 120, training_free 355 in 64. 2,045 sites are
exact named values (close to the 2,160 of SMALL_SIDED §3.1, whose list held a few extra values), 1,068 derived.
Encodings: float `lui`+`ori` 2,941 (94.5%), a float `lui`/`ori` stored straight to memory 98, float `lui` only 42 (all
BAR/BAR2 and two round lengths), integer `li`/`slti` 32. Uses (next reader of the register): compare 1,245, compare of
an `abs.s` value (symmetric test) 681, scale/divide 413, offset 323, store 116, unread in the window 311. Axis known for
700 sites (operand loaded from ball +0x10/+0x18, player +0xE0/+0xE8, aim +0x6C/+0x70 ...). Other overlays (`--images
all`): 147 sites in 54 functions (training modes, result screen, league/master league), category "menus/other modes".

| Category (functions / sites) | goal line | touchline | box | goal area | spot | goal frame | halves | other |
|---|---|---|---|---|---|---|---|---|
| rules (13 / 29) | 18 | 3 | 0 | 3 | 0 | 5 | 0 | 0 |
| ball/goal physics (10 / 51) | 16 | 6 | 6 | 1 | 0 | 18 | 4 | 0 |
| players/actions (319 / 1,225) | 435 | 278 | 193 | 99 | 59 | 117 | 37 | 7 |
| AI (253 / 823) | 104 | 180 | 268 | 131 | 57 | 12 | 62 | 9 |
| keeper (62 / 269) | 145 | 11 | 57 | 15 | 1 | 39 | 0 | 1 |
| set pieces (20 / 131) | 50 | 19 | 32 | 22 | 5 | 0 | 3 | 0 |
| camera (17 / 82) | 24 | 30 | 14 | 7 | 5 | 0 | 0 | 2 |
| replay/presentation (40 / 128) | 18 | 47 | 19 | 21 | 17 | 1 | 5 | 0 |
| rendering/stadium (4 / 9) | 0 | 0 | 0 | 0 | 2 | 6 | 0 | 1 |
| unknown (127 / 366) | 165 | 71 | 34 | 28 | 7 | 42 | 19 | 0 |
| **total (865 / 3,113)** | 975 | 645 | 623 | 327 | 153 | 240 | 130 | 20 |

How the category is set (column `cat_src`): 139 seeds (doc-named functions, the 49 distinct handlers of the 66 action
classes in `game_actions.cpp`, the 14 hooked handlers below, keeper functions of AI_API §9), 3 address ranges, then the call graph
(jal, function-pointer tables and address-taken callbacks): the nearest seeded root above, or a seeded sink called
(`0xC00440` whistle, `0x9E1D30` flow state), or the majority of the callers; main's leftovers by the decomp's domain
estimate (`ext/pes6decomp/config/domains.txt`). 139 of the 865 functions are mentioned in our docs, 78 have a name.
"players/actions" is large because the action handlers sit above most shared helpers: it means "reached first from
an action class", not a finer meaning [I].

## 3. Per category (top functions; full list from `--funcs`)

### 3.1 Rules: out of play, goal, offside, restarts [R unless marked]

| Function | Sites | Values | Note |
|---|---|---|---|
| `0x93F720` BallFlowCheck | 2 | L, W (compare) | from `Pes6Ball_Update`; the only function of the ball tick that tests **both** lines: the touchline candidate of SMALL_SIDED §3.2 [I] |
| `0x9B21E0`, `0x9B20D0`, `0x9B22D0` | 1 each | L | goal-line test, crossing point, `|x| ≤ L` (SMALL_SIDED §3.2) |
| `0x9B13D0`, `0x9B17F0`, `0x9B1FF0`, `0x9B2300`, `0x9B2B30` | 2-4 | L, POSTI | ball-out cluster: `|x| > L` and `|z| < 939` = goal vs goal kick / corner [I] |
| `0xBC2630` OffsideFreeKick | 6 | L−128, GA, W−128 | clamps the free-kick spot |
| `0xC001F0` | 4 | L | calls the whistle `0xC00440` |
| `0x9E4D10`, `0x9EF5F0`, `0x8F62B0` (tf) | 1 each | L−160, GA−640, L | call the flow-state setter |

The rules are cheap: **29 sites in 13 functions**. They decide *that* the ball is out; where play restarts is placed
by the set-piece and presentation code below.

### 3.2 Ball and goal frame [R; meaning I]

| Function | Sites | Values | Note |
|---|---|---|---|
| `0xAA1110` | 13 | POSTO, POSTI, NET, NET+128, L, L−128 | ball vs post/net (SMALL_SIDED [I]) |
| `0xC6ACA0` | 10 | POSTO, BAR2 (y), L, W | called by `Pes6Ball_Update`: goal frame (posts, bar) |
| `0x996190`, `0x993FE0`, `0x993DF0` | 8, 7, 3 | PAW, PA, L, L/2, W | ball-tick helpers (zones of the ball) |
| `0xAA1E10`, `0xAA2020`, `0xAA1818` (unknown), `0xAA0960` (unknown, 8 POSTO) | 2-10 | L−24, POSTO, NET | the same cluster as `0xAA1110` [I] |

Ball physics proper has no pitch bounds (GAME_BALL §3) [F]. **Correction to SMALL_SIDED §3.2**: `0xBA27F0` (37 sites,
21 × POSTI) is not a ball/post collision but the handler of **action class 253** (`game_actions.cpp` kActions [F]): a
player near the goal mouth (|z| < 939, |x| vs L and NET) [I: player vs goal frame]. 104 functions use goal-frame
values (240 sites): keeper (39), action handlers (117), the ball cluster.

### 3.3 Players / actions (319 / 1,225) [R; meaning I]

The 66 action-class handlers of `0xACFAB0` (GAME_PLAYERS §8) and their helpers. Heaviest: `0xBA27F0` class 253 (37),
`0xA87E80` (35, under class 48 `0x9E8460`), `0x97DF20` class 7 ball at feet (23: 14 × POSTO, shooting/aiming at the
posts [I]), `0xA92890` (19), `0xA6A700` (17), `0xBA65E0` (17, under class 224), `0xBB7170`/`0xBBECD0` (16 each: NET,
POSTO, L−640, under class 51), `0xA46AB0` class 27 (15). **14 classes (46, 50, 51, 70-75, 78, 79, 81, 225, 226) go
through the hook table `0x592310..0x592344`, filled by `0xB2A4E0`** [R]: 73 `0xB6CE80`, 74 `0xB77910`, 46 `0xC33120`,
50 `0xB4FC20`, 72 `0xB57A60`, 79 `0xC1A550`, 51 `0xB3E340`, 70 `0xBFD930`, 71 `0xB67060`, 81 `0xBA5390`, 225
`0xB47740`, 75 `0xB82510`, 226 `0xBEC4F0`, 78 `0xBDE750` (their bodies are full of GA/GAW/SPOT/NET: set-piece and
keeper-like special actions [I]); plus `0x5922F8` → `0xBF5B70` (§3.7).

### 3.4 AI (253 / 823) [F for the named, R/I for the rest]

| Function | Sites | Values |
|---|---|---|
| `0x94CD70` (under PlayerTick) | 24 | PAW, GAW, PA, W/2, GA−128 |
| `0x942A90` | 16 | W−1024, GA+384, GAW |
| `0x9E20D0` FormationPoint [F] | 15 | −L/2, GA × GAW (corner focus), L, W, 10,777, L−128, W−128 (clamps) |
| `0x906220` DefensiveLineHeight (tf) | 15 | PA, SPOT, L, W, GA−128 |
| `0x90BD80` GoalSideSpot (tf) [F] | 14 | GA, GA+512, PA |
| `0x90D6F0` MarkingAssignment (tf) [F] | 14 | PAW, GAW, W/2, 2L |
| `0x912530` DefensivePoint (tf) [F] | 10 | L/2, L, GA−512 |
| behaviours `0xC5FEF0..0xC69BB0`, `0x98B050..0x98E4F0` | — | GAW, PAW, W−1024 ... |

The AI is box-centred: the penalty area and goal area (399 sites) outnumber the goal line (104). The resident
`match/ai` domain (main 0x30D230+, 66 functions, 120 sites) is the same kind of code [I: domain estimate]. The
readable rewrites carry their own copies: **117 literal pitch values in 25 files of `recomp/game`** (tuning structs
`FormationTuning`, `DefensiveTuning`, `OffBallTuning`, ThreatRating ...).

### 3.5 Keeper (62 / 269) [F for the seeds, AI_API §9/§13]

`0x9E02F0` state machine, `0xC567F0` keeper AI, the selectors `0xC3C0D0`, `0xC443E0`, `0xC4E110`, `0xC51660` and
helpers (`0x9D8100` 13: PA × PAW, the box; `0xC45FB0`, `0xC43870`, `0xC424B0` ...). Mostly the goal line with small
offsets (L±16..256: positioning on the line, 145 sites), the posts and the bar (39): the keeper is the code most
tied to the goal's size. `0xC4ADB0` (21: L, POSTI) and `0xC48CA0` (L−56, BAR) in the same address block are
probably keeper too but have no caller (indirect) [?].

### 3.6 Set pieces and restart arrangement (20 / 131) [R; meaning I]

`0x953400` SetPiecePrepare (12) and `0x944A50` Execute (GAME_AI §3); `0xC68E00` FreeKick, `0xC68B80` GoalKick
(`0x96D1A0`: GA, GA−512, GAW: the goal-area corner, where goal kicks are taken). The wrappers `0xB78ED0/F00/F30/F60` (one per restart type) call a
training_free placer then the team job `0x915000(type)`: `0x928720`, `0x929860`, `0x92A540`, `0x92B990`, `0x927970`,
`0x926200` keep everyone inside **(±14,489, ±9,753) = L+4 m × W+4 m** and pick places from GA, PA, L (e.g.
`0x927280`: keepers, id 1/12, decision 6) [R].

### 3.7 Presentation, stoppages, replays (40 / 128) [R; meaning I]

`0xBF5B70` (hook `0x5922F8`) runs a 116-case switch on `0xCBCAD1` and below it `0xB3D420` (35 sites) writes a point
`0xCBCAD8/0xCBCADC` from the corner (L, W), (L/2, W), (GA+128, W−1,280), SPOT tests ...: a director of the stoppage
scenes (who walks where, where the camera looks) [I]. Replay auto cameras `0x205960/0x206930/0x206F80` (W, 2W).
Main `match/presentation` domain `0x2FBF50+` (PAW, L) [I].

### 3.8 Camera (17 / 82) [F for the named]

`0x200120` vertical cams (PA × 6, W), `0x1FD160` Player cam (L, W), `0x2041F0` (GA, GAW), `0x203250`, the set-piece
camera `0x2A6B20` → `0x2A58E0` (L × 7, W × 6), `0x2ACD70`, `0x203AA0/0x203FD0` (L+1,792: 7 m behind the goal),
game.ovl `0xBBD190` (17, many derived). The default side camera `0x1FE124` and our first-person camera have none.

### 3.9 Rendering, HUD [R]

Rendering knows almost nothing of the pitch: 9 sites (goal net `0x19FF30`: POSTO, BAR2; two L/5 render-unit values).
The **radar has no immediates**: it reads (L, W) per mode from the data table `0xCA89F0` (§4). The markings and the
goals are model data (§5).

### 3.10 Unknown (127 / 366)

No seeded root reaches them (indirect calls through RAM tables, e.g. `0x999150` called from main `0x22C790`). Top:
`0xC4ADB0` (keeper block, 21), `0x999150` (11: L, W), `0x927280` (tf, the restart placer family), `0xAA0960` (ball/goal
cluster), `0xB281B0` (10), `0xBC6240` (GA × GAW), `0xC10E10/0xC11480/0xC119D0/0xC18C50` (L, 2L, W, 2W: whole-pitch
normalisers, near the score/event handlers `0xC0F230`/`0xC10AB0` [?]).

## 4. Data tables holding pitch geometry [R: tool `--data` + bytes read here; meaning I]

| Address | Content | Users | Meaning |
|---|---|---|---|
| game `0xCA89F0` | (±L, ±W) pairs per radar mode | `0xC916B0`, `0xC91F90`, `0xC91580`, `0xC8C9A0` | radar scale (GAME_HUD §4; scale tables `0xCA8988`, `0xCA8A10/30`) |
| game `0xCAA8E8`, `0xCAA900`, `0xCAA920`, `0xCAA930` | s16 7 × 15 formation grid: depth bands 3,847 from −L (step 256), width bands 2,494 from −W (step 166) | `0x9E20D0`, `0x9DD310` | formation-editor cells (GAME_AI §7.2) [F] |
| game `0xCA92EC` | s16 −13,209 (L−256) | `0xC96390`, `0xC97870`, `0xC99300` | [?] |
| game `0xCB2214`, `0xCB23E8` | s16 5,160 | `0xBC13A0`, `0xBCE2A0`, `0xBD0170`, `0xBD13C0` | [?] may be unrelated |
| tf `0x92E070` | s16 12,057 × 2 | `0x90CFA0`, `0x91DC30`, `0x923EE0`, `0x929A80` | goal-area line [I] |
| main `0x3974C0` | two goal boxes: centre (∓13,687.5, −320, 0), corners (±247.5, ±320, ±951); then (∓13,673, −320, 0) | `0x18C6A0`, `0x18D510`, `0x18D7F0` (graphics) | goal volume x 13,440..13,935, y −640..0, z ±951: culling/drawing of the goals [I] |
| main `0x3CCB00` | 13,906, 13,906, 13,908, 13,908, 13,914, 13,923, 13,935 | `0x19FF30`, `0x1A0B90`, `0x1A0FA0` (graphics) | depth profile of the back of the net [I] |
| main `0x3ABD60` | (1.0, 0.4, 0.5, 0) then (±14,489, 0, ±9,753, 1) × 4 | `0x29AC30`, `0x29BD50`, `0x29C300`, `0x2A0350` (match objects, near the referee code `0x299FE0`) | four points 4 m outside the corners: lights/officials [?] |

Not pitch geometry but pitch-scaled: camera parameters per type (s16, `0x3A89F0`, GAME_CAMERA §7). Other overlays:
league/master-league/training tables of (±L, ±W) (`leaguecup 0xB32BE0`, `masterleague 0xB78F90`, `training_common
0xCFE160`, `training_challenge 0x828320..0x828440`).

## 5. Models: markings and goals [I unless marked]

- Lines, grass, stands, boards and the net are stadium models (type 6/1, drawn from `0x1826C8`, 27 groups at
  `*0x51FF38`; the net drawn after the players, GAME_INTERNALS §3.5-3.6, PORT_STATUS §7.2) [F]. No code draws a line:
  0 render-unit sites for the box/circle, 1 L/5 [R]. Whether the markings are separate parts or baked in the grass
  texture is still open (SMALL_SIDED §6.4, one texture dump answers it) [?]. Object ids of the line/goal parts: not
  known [?].
- The goal is also logic: the frame constants (§3.2, 240 sites) and the resident goal tables (`0x3974C0`,
  `0x3CCB00`) in game units, used by graphics code (`0x18C6A0`..., `0x19FF30`..., `0x1A03D0`): the net deforms in
  game units [I]. Moving a goal = moving the model (draw-matrix tweak in the `Pes6Model_Draw` hook) and these tables.

## 6. Patch strategy: one "pitch scale" by rewriting immediates?

**Mechanism [R].** The recompiled C++ has every immediate baked in (`SET_GPR_S32(ctx, 3, 18002 << 16)` then `| 25600`),
so patching the overlay bytes in RAM changes nothing for code; it must happen at recompile time:
1. **Static**: PS2Recomp already takes `[patches] instructions = [{address, value}]` per image `config.toml` and
   replaces the word before translation (`ps2_recompiler.cpp` ~2141). A table address → new `lui`/`ori` word is enough
   for 2,941 + 98 sites; the 42 `lui`-only sites (BAR heights) can only take values with a zero low half (7-bit
   mantissa: 2 m = 512 is exact). Not switchable: a separate build.
2. **Switchable (recommended)**: a small translator change (in `recomp/patches/ps2recomp-local.patch`) emitting
   `pitchK(siteIndex, originalBits)` for the listed `lui`/`ori`/`li` addresses; the runtime table holds the original
   bits unless `PES6_PITCH=...` is set, so the default path stays IDENTICO. Cost: one table load per constant.
3. **Data tables** (§4): patched in RAM after the overlay load (radar, grid, goal boxes, net profile, corner points).
4. **Rewrites**: the 25 `recomp/game` files (117 literals) must read the same table, else a rewrite switched on
   brings the old pitch back.

**The table cannot be "value × s".** Each site is `base + d`: L−128 is "0.5 m inside the goal line" (stays 128), PA is
"goal line − 16.5 m" (a small pitch has its own box), the keeper's L±16..256 follow the goal line, 10,777 (W+2,048)
is a normaliser. The tool decomposes every value; a patch table maps each **feature** (L, W, PA depth, PA width, GA,
spot, goal width/height/depth) to its new value and keeps or scales d per family. 477 sites are ambiguous across
axes (9,753 = PA+512 or W+1,024); the operand's axis resolves 141 of them today, the other 336 need a better axis
trace or a look at the function.

**What immediates cannot do.**
- Markings and goal models (§5): texture replacement + our own lines, goal models moved by draw matrix.
- Distances that are not pitch features: shot and pass ranges, pressing radii, kick power, the AI's "near the box"
  in metres, camera distances. They are not found by this scan and would make a 40 m pitch play like a corner of a
  105 m one.
- Values computed at run time (L·direction, focus ratios), constants in units the scan does not try (angles, other
  fixed-point scales), squared distances that are not a feature squared. The corner spot z (8,457) is one of them.
- Collisions with unrelated numbers (2,344, 5,160, 939 also mean other things): the low/medium sites need a look.
- The stadium stays: boards and stands at the old edge.

**Verdict [I].** Feasible for the logic as a switchable recompile-time table (~3,100 code sites, 865 functions, ~10
data tables, the rewrites), with goals and markings handled in the renderer. The work is not the mechanism but the
per-site decision (≈1,070 derived, ≈480 ambiguous) and the verification of 865 functions. Order that limits risk:
(1) goal frame + goal line only (rules §3.1, ball §3.2, keeper §3.5: ~90 functions) on a shortened pitch with
proportionally smaller goals; (2) touchline and the restart placers (§3.6, §3.7); (3) AI box geometry (§3.4);
(4) camera and presentation.

## 7. Open

1. The 127 unknown functions: their indirect callers (RAM tables filled at run time); a `PES6_RANGE_TRACE` run would
   classify them in one go.
2. Markings: separate texture or baked (texture dump); object ids of lines and goals.
3. The corner spot z 8,457 and the throw-in line (W + d): where they are computed.
4. `0x3ABD60` corner points and `0xCA92EC`, `0xCB2214`, `0xCB23E8`: users not read.
5. Axis trace: follow `lwc1`/`mov.s` chains further to resolve the 336 ambiguous sites without an axis.
