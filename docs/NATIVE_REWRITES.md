# Native game logic and verification

## Selection

`PES6_REWRITE=all` includes the six verified groups in round 8.
`PES6_REWRITE=all,legacy` selects the same registry with its earlier
implementations. Add a native group explicitly to opt that group back in.
A bare PC or an old group name still selects the old entry. The same
selection rules apply to `PES6_REWRITE_VERIFY`. During a differential
run a native request on either list selects the variant. Keep both lists
consistent to check one version. With both variables unset the registry
remains off. No launcher or application default changed.

## Boundary

Keep the translated function as the oracle and the verified rewrite as the
ordinary implementation. Start with one closed computation. Its input is a
typed view of EE RAM and ordinary values. Its output is a value or a small
list of writes. Only its entry adapter knows about Guest and R5900Context.
Use 32-bit guest addresses, fixed-width fields, explicit signedness and
static assertions on offset and stride. Read fields with memcpy through
guestRead after checking the whole range, including the last byte. Avoid
type-punning, host pointers in guest records and snapshots across callbacks.
Route stores through the undo-aware writer in verification builds.

For a future pair of converted functions, call the typed child directly
from the typed parent. Pass the same RAM view and local arguments. Inline
only inside a region with a known cycle bound, with no possible callbacks,
hooks, competing overrides or scheduler stops. Retain the JAL cost, dispatch
history and backwards-edge accounting. Check the budget before entry.
When a stop is possible, materialize the guest frame and live values at the
exact call or loop label and use Guest::call or backEdge. Resume via the
existing scheduler. Preflight unsupported cases before any writes. Never
restart an already mutated function from its entry. Keep indirect and
overlay-dependent calls dispatched until their target and effects are known.

## Acceptance

1. List inputs, result lanes, writes, call sites, costs and possible exits.
   For every outgoing edge prove which registers are overwritten before use
   in **all** callers. Include delay slots, high halves, HI/LO, FPU flags,
   indirect callers, interrupt paths and save-state observation. Unknown
   edges use the full ABI. A caller-saved designation alone proves nothing.
2. Inside a closed pair allow dead scratch values to disappear. At each
   externally visible boundary compare the complete live state. Any future
   relaxation needs a per-edge mask with a documented proof, a strict run
   reporting the differences and a test poisoning the ignored lanes. Never
   mask PC, costs, observable flags, a live return lane or any RAM bytes.
   Even a dead spill can change the next hash. Keep the existing verifier
   strict for this experiment.
3. Differential check against the translated function, including branch
   cases and matching scheduler stops. Run both complete reference matches
   without verification, first selected and then with the ordinary registry.
   Compare all of statehash.txt (EE RAM, scratchpad, IOP and more) and
   scenes.txt with cmp. Require completed calls on both pads. Exercise
   exceptional paths separately. Keep the experiment opt-in until reviewed.
4. Benchmark identical inputs, ABI and compiler options. Report ns per call,
   coverage and fallbacks separately. Measure whole-frame cost independently
   before deciding whether to expand.

## Order and risks

Start with the frequent roster predicate BDB730. Other candidates for
review are BDB8B0 (one extra class exclusion), pose and clock readers, then
the bounded scans in 987210. Confirm mode-specific calls first. Leave
virtual pads, callbacks, random decisions, motion dispatch and I/O until
their suspension points are explicit. Repeated reads can observe aliases.
Use unsigned wrapping and explicit extension for EE integer operations,
ps2_math for float corner cases and disable contraction. Preserve the order
of comparisons, writes, random draws and time charges.

For WebAssembly use offsets into linear memory, no cached JS views across
memory growth, and keep the typed core independent of SIMD intrinsics and
host exceptions. On iOS and Android build the same C++ ahead of time,
isolate vector ABI code in the adapter and validate alignment, floating
point and integer conversions on each target. Replay the same pads and
compare the same hashes on each backend. Smaller dispatch overhead and
lower power use are hypotheses. No mobile or browser speed follows from a
Mac measurement. Porting the runtime, renderer and audio remains separate.

## Original experiment at BDB730 (h01–h16)

In these builds only the explicit group `nativeroster` in PES6_REWRITE or
PES6_REWRITE_VERIFY selects the adapter in game_native_roster.cpp.
Plain `all`, `logic1` and an address select the existing implementation.
The typed predicate tests object activity and three squad flags. The
adapter preserves the guest stack and reconstructs the last field lookup
for legacy callers. Mode 5 can invoke two probes and is left to the
original. No caller or second function is converted.

[F] Run `python3 tools/rewrite_roster_bench.py` after building the aistudy
headless target. The temporary driver uses both compiled RewriteFn entries
and the real Guest methods. It compares all GPRs, PC and RAM on 22 synthetic
players (18 available and one rejection at each gate) and checks that mode 5
declines without modifying RAM or GPRs. The timed loop includes setup, an
indirect call, stack stores and consumption of the result. It excludes
dispatcher lookup, logging, verifier, mode 5 and scheduler work.

[F] Mac arm64, aistudy -O2 and FP contraction off, h01 objects. One warm-up
batch per path, then 15 alternating pairs of 2,200,000 calls each. Median
**179.058 ns** for logic1 and **99.986 ns** for nativeroster (44.2% lower).
Ranges 143.721–240.183 and 62.662–122.558 ns respectively. Other workloads
were active. The synthetic input distribution and host load limit inference
about a match. Raw pairs are in work/codex/g6a/bench.log.

[F] Repeating with the reusable driver on h16 objects gave 108.317 and
67.892 ns per call (37.3% lower). The native entry was faster in 12 of 15
pairs. The ranges were 74.711–258.097 and 36.456–219.287 ns under varying
load. See work/codex/g6a/bench-recheck.log. These are medians of batch
means, including the identical loop overhead.

[F] h01 with `PES6_REWRITE=nativeroster`,
`PES6_REWRITE_VERIFY=nativeroster` and `PES6_REWRITE_VERIFY_WINDOW=1`
through vb4800 made 156010 calls. All 143873 comparisons matched,
including whole RAM, stack, scratch registers, costs and calls. The gate
skipped 12137 calls. No case declined or stopped during a comparison.
The verifier's separate clocks report 5026 ns for translated EE and 7754
ns for the new entry. They include window control and asymmetric undo
logging on the new entry. They compare against a different baseline from
the two warmed batches above, which measure logic1 versus nativeroster.

[F] With only `nativeroster` enabled, both LOGIC matches were IDENTICO by
byte comparison of the entire statehash and scene files. The human pad
matched c2_crossref (639 hashes, 26 scenes) and completed 10164441 of
10164441 calls. CPU matched wz_default3 (1239 hashes, 35 scenes) and
completed 19640976 of 19640976 calls. Neither run declined, gated or
resumed a call. See work/codex/g6a/native-audit.txt. Mode 5 is covered
only by the synthetic rejection check. No scratch relaxation or direct
caller conversion is enabled, and no FPS gain was measured.

## Round 8, typed match calculations

[F] The selection uses self samples from both h18 and i24. Resolve the
`slot<I>` frames with the registration log from the same binary. Intersect
with the 800 active addresses before ranking. The residual lists in
REWRITE §§54–55 already exclude these entries. The first three are
285100 (432), 973EC0 (363) and 208210 (197). The full ranking and the
per-pad call counts are in `work/codex/g8a/rank.txt`.

[I] Choose bounded loops, groups of adjacent writes, and the leaves reached
by the hottest parents. This also covers some lower-ranked callees. Keep
culling with existing host overrides, motion dispatch, virtual-pad decisions,
random draws and moving-ball physics in the existing code.

### Entry contracts

All PCs are hex. Stack sizes below are bytes. Return to the incoming ra
unless a real call, branch or continuation takes over. Adapters keep the
full register contract including upper halves, FPU conditions and HI/LO.
Every store uses Guest, including the otherwise dead spills. Tables contain
32-bit EE offsets. Layout assertions cover indices and strides. Local RAM
views and registry slots exist only on the host.

| Group | PC | Inputs, output and effects |
|---|---|---|
| nativescan | 208210 | Signed word vs 64-bit id. v0 is index or 205. Keep v1 and the advancing a1. At most 204 back edges. |
| nativescan | C26720, 997EB0 | Key byte vs 22 typed entries in state 2 or eight cursor selections. v0 is membership. Preserve search cursors, up to 21 or 7 edges. |
| nativescan | 2B9280 | Pad and 64-bit input to remapped buttons in v0. Two banks of eight, 15 edges. |
| nativefields | 96B4A0 | Saturating age and two countdowns on the player. Frame 16. One possible back edge and a real call to 914CF0. |
| nativefields | 130A50 | Two packed rotations to bone +128/+144, advance both streams. Reconstruct vf4–6 and f0. Reject aliased streams and output. |
| nativefields | 1398B0 | Byte request to aligned packet span in v0. Update cursor and spill 416 bytes. Defer wrap, polling and retirement. |
| nativeroster | BDB730 | Active squad member in v0, frame 48. Share the original typed predicate with the two player adapters. |
| nativepitch | BDB8B0 | Additional action class test, frame 64. Both predicates defer mode 5. |
| nativepitch | 1CD6B0 | Signed pitch deltas to heading in v0 with ratio and remainder. Zero preserves HI/LO. One possible edge. Defer large ratios, INT_MIN and replaced jump targets. |
| nativepitch | 9B3480, 9B34C0 | Player and point or two points to masked bearing in v0. Frame 16, call 1CD6B0. |
| nativepitch | 9B3070, 9B30B0 | Two headings to shortest gap in full or coarse units, including half-turn tie. |
| nativepitch | BBB990, BBB9C0 | Phase and signed magnitude to cosine or sine projection in v0. Keep high and low product. |
| nativepitch | 9B33A0 | Player and integer target to squared planar distance in v0. Signed first product, unsigned accumulation. |
| nativepitch | 973EC0 | Player and refresh flag to ball, goal and two team lists at +10C. Frame 128. Keep sqrt at 1CD9E0 dispatched. Preserve team and fill checkpoints. Count sort edges locally, resume at 9741D0 if they do not fit. |
| nativeball | 284EA0 | Count up to 224 to six forecast arrays and working state at ball +1440. Frame 176. One real back edge between samples. |
| nativeball | 285100, 2DCA30 | State zero and ordinary time only. Zero speed and vertical velocity, set height to −28. Frame 528, 11 edges and replay flag query. The standalone query reads a signed word into v0. The old ball-state histogram counts only calls reaching its implementation. |
| nativeclip | 209830, 208310 | Unblended actor and bank to descriptor, tick, frame and reset byte. Frame 32, one descriptor query, possible reset edge. Standalone query returns the descriptor in v0. |
| nativeclip | 207BE0 | Actor, clock and clip to clamped frame. Preserve divide-by-zero flag and charge up to two edges. |

The direct paths are 973EC0 → {9B3480, 9B33A0, BDB730, 1CD6B0},
{9B3480, 9B34C0} → 1CD6B0, 284EA0 → 285100 → 2DCA30 and
209830 → 208310. Each uses the child's typed computation and reconstructs
state at the next observable boundary. The adapter checks the current
function table against the exact installed slot, including any override
or stop target. The original verifier leg always dispatches. A verified
child remains independently checkable outside the parent's comparison.
`canCharge` includes outstanding costs, 8 cycles and one history entry per
JAL, 32 cycles per backward edge, and every realtime probe. An uncertain
checkpoint takes the normal call with the frame materialized or declines
before mutations. The old entry remains the fallback for a declined variant.
`[native-rewrite]` counts direct child calls and entries handed to that
fallback. Normal end counters include both. The existing differential
checker counts a declined top-level variant as skipped. No masks changed.

### Standalone cases

[F] `python3 tools/rewrite_roster_bench.py --native-test` links the same
aistudy objects against synthetic EE contexts. j03 passed the mode 5,
invalid extent, output alias, last-hit vs miss, sign extension, eight
octants, patched jump table, hook, verifier leg, pending event and exact
deadline checks. Five paired tests compare registers and all RAM before
timing. Medians in ns/call include setup and result consumption, one
warm-up and nine alternating pairs of 500,000 calls each.

| PC | Prior | Native |
|---|---:|---:|
| 130A50 | 130.544 | 61.746 |
| 1398B0 | 261.493 | 85.290 |
| BDB8B0 | 106.476 | 50.853 |
| 9B3070 | 15.696 | 18.811 |
| 9B30B0 | 14.381 | 13.098 |

[I] The short heading leaves have little work to remove and the fine
variant was slower in this trial. Other jobs were running. Use the paired
whole-process trials below for the decision on the set.

[F] A repeat with the extended fixtures gave 70.383 → 46.527, 150.172 →
48.261, 64.483 → 30.150, 15.534 → 15.039 and 14.302 → 16.447 in table
order. A zero-length forecast matched the previous implementation in
registers and RAM. A one-sample forecast returned after 368 cycles with
both dispatch history entries, all six columns, padding and live speed
checked. Replay declined without mutation. See `g8a/fixtures{,2}.log`.

[F] The final j06 objects passed the same fixtures, with 41.842 → 18.547,
91.437 → 32.943, 45.170 → 22.457, 13.385 → 13.541 and 13.286 → 13.838
ns/call respectively. The original 22-player BDB730 fixture also passed
(49.311 → 34.733 ns/call). Logs in `fixtures-final.log` and
`roster-final.log` under `work/codex/g8a`.

### Differential and match results

[F] Each group passed both full LOGIC matches alone in j03. The pairs
nativescan + nativefields (j01), nativepitch + nativeroster (j02), and
nativeball + nativeclip (j03) also passed. All six together in j03 passed
both alone and alongside the full registry. Every comparison used `cmp`
on the complete statehash and scene files. The references were
`c2_crossref` (human pad to vb32000, 639 hashes and 26 scenes) and
`wz_default3` (CPU to vb62000, 1,239 hashes and 35 scenes).

[F] Human pad with `PES6_REWRITE_VERIFY_WINDOW=1` to vb4800 for each pair.
871,071 identical comparisons including 611,687 whole-RAM checks and
3,391 matching stops. 2,946 stops were in 973EC0 and 445 in 284EA0.
All 445 forecast checks stopped inside the window. The full runs completed
26,638 human and 51,932 CPU forecasts. A separate 973EC0 check with
children enabled matched 10,012/10,012 and is excluded from the sum.
The per-address counts below use the three pairs. Self is h18+i24.
Match columns show human / CPU. Direct is a subset of calls. Fallback
counts a native decline before the previous entry runs.

| PC | Self | Identical | Calls | Direct | Fallback |
|---|---:|---:|---:|---:|---:|
| 285100 | 432 | 44867 | 5155397 / 9958270 | 2578709 / 5969220 | 2562318 / 3957898 |
| 284EA0 | 77 | 445 | 26720 / 52071 | 0 / 0 | 0 / 0 |
| 2DCA30 | 14 | 16466 | 5891941 / 11359410 | 2593079 / 6000372 | 0 / 0 |
| 209830 | 23 | 7848 | 612257 / 1204945 | 0 / 0 | 101924 / 170743 |
| 207BE0 | 17 | 6372 | 378912 / 792460 | 0 / 0 | 901 / 1981 |
| 208310 | 16 | 6144 | 887972 / 1567504 | 510333 / 1034202 | 0 / 0 |
| 1398B0 | 128 | 74535 | 3337383 / 6170990 | 0 / 0 | 0 / 0 |
| 130A50 | 76 | 77950 | 3625523 / 6316075 | 0 / 0 | 0 / 0 |
| 96B4A0 | 73 | 9604 | 584936 / 1150402 | 0 / 0 | 0 / 0 |
| 973EC0 | 363 | 10012 | 677199 / 1311938 | 0 / 0 | 0 / 0 |
| 1CD6B0 | 91 | 17355 | 13755972 / 25624226 | 13040662 / 24497839 | 22727 / 43046 |
| BDB8B0 | 73 | 130183 | 6621451 / 12090442 | 0 / 0 | 0 / 0 |
| 9B33A0 | 32 | 32281 | 3389443 / 6057842 | 1524574 / 2940439 | 0 / 0 |
| 9B30B0 | 31 | 125992 | 5463777 / 8767195 | 0 / 0 | 0 / 0 |
| BBB990 | 27 | 54523 | 3871190 / 6129916 | 0 / 0 | 0 / 0 |
| 9B3480 | 21 | 24574 | 2902162 / 5044487 | 1521068 / 2933862 | 6970 / 12214 |
| 9B34C0 | 19 | 24808 | 1249314 / 2367604 | 0 / 0 | 2232 / 4055 |
| 9B3070 | 17 | 94718 | 4389595 / 8181570 | 0 / 0 | 0 / 0 |
| BBB9C0 | 11 | 54073 | 3856373 / 6096835 | 0 / 0 | 0 / 0 |
| BDB730 | 101 | 24286 | 10164441 / 19640976 | 9326750 / 17925586 | 0 / 0 |
| 208210 | 197 | 6852 | 557567 / 1080465 | 0 / 0 | 159171 / 310475 |
| 2B9280 | 39 | 17011 | 888000 / 1752064 | 0 / 0 | 39404 / 76194 |
| C26720 | 28 | 7353 | 411234 / 765891 | 0 / 0 | 20355 / 38073 |
| 997EB0 | 22 | 2819 | 147294 / 235774 | 0 / 0 | 2464 / 3766 |

[F] At fixed registry size j03 with and without the six variants had
identical end counters at all 801 slots on both pads (800 unique entries).
The native set accounted for 78,846,053 / 143,719,354 calls including
31,095,175 / 61,301,516 direct and 2,918,466 / 4,618,447 fallback calls.
With only the selected groups some CPU counts differ by one or two calls
from the full registry, e.g. 8,767,195 vs 8,767,193 at 9B30B0. The solo and
paired counts for that address agree. See `work/codex/g8a/selected.txt`,
`reg.txt` and `case-counters.txt`.

### Live sample

[F] j05 used the j04 registry with sibling-call optimization disabled in
rewrite.cpp to retain the slot frames. The human pad played against basic
AI at 50 Hz with the presenter, SPU2 and no speakers. `sample` ran for
60 seconds at 1 ms intervals starting 20 seconds after entry to scene 8
(vb8367). No scene changes or exit samples. Exit status 0 at vb15500.
All 801 final counters parsed. See `g8a/profile-validation.txt`,
`share.txt` and `native-share.txt`.

| Scope | i24 | j05 |
|---|---:|---:|
| 24 PCs, self / guest leaves | 1002 / 11549 (8.68%) | 761 / 11311 (6.73%) |
| 24 PCs, self / logic leaves | 868 / 3832 (22.65%) | 716 / 3542 (20.21%) |
| 24 PCs, C++ self / logic leaves | 863 / 3832 (22.52%) | 604 / 3542 (17.05%) |
| 24 PCs, inclusive / active game thread | 1793 / 24942 (7.19%) | 1154 / 22424 (5.15%) |

[F] These PC counts include earlier entries and translated fallbacks.
Inlining can move a child's samples into its parent. Counting only the
linked text ranges of the three native units in j05 gives 108 direct
leaves (68 match, 24 tables, 16 clock) and 761 inclusive samples. That
is 0.48% self and 3.39% inclusive on the active game thread, or 0.34% and
2.41% of all 31,597 active CPU samples. Shared helpers fall outside those
text ranges. [I] The two live captures have different play sequences.
Use the paired counters for a cost comparison.

### Whole-game measurements and decision

[F] Apple arm64, aistudy, `PS2X_BENCH`, unpaced and deterministic. j06
uses the same executable for `all,legacy` (0) and `all` (1). Both use the
human pad, no SPU2, a private card, and skip intros and replays. The
two series use 011001 and 100110. Medians use **six trials per setting**
in each mode. The full-process counters include the other CPU threads.
The rendered unit is one game vblank with Metal enabled. Cycles here are
host CPU cycles. They exclude GPU execution time.

* LOGIC uses vb5000–10000, spin skip, VU1 off and no GS uploads, as in
  `LOGIC=1`. The control match shows 784 and 5,784 calls of 271BA0 at
  the two boundaries, giving 5,000 match ticks.
* Rendering uses vb5000–7000, fast threaded VU1, ×2 Metal, own target,
  players, 2× MSAA setting, scene and grain, wide, own HUD and menus.
  Render offscreen without the independent wall-clock presentation loop.
  The live sample above includes that loop.

| j06 per tick or rendered vblank | Legacy | Native | Change |
|---|---:|---:|---:|
| LOGIC process, M instructions | 47.075 | 45.810 | −2.69% |
| LOGIC process, M cycles | 10.435 | 10.060 | −3.59% |
| LOGIC game thread, M instructions | 46.734 | 45.4745 | −2.70% |
| LOGIC game thread, M cycles | 10.186 | 9.815 | −3.64% |
| Metal process, M instructions | 116.780 | 115.980 | −0.69% |
| Metal process, M cycles | 34.945 | 36.305 | +3.89% |
| Metal game thread, M instructions | 78.315 | 77.004 | −1.67% |
| Metal game thread, M cycles | 20.771 | 20.698 | −0.35% |

[F] All 12 runs within each mode matched in scene sequence and final
EE/SPR/IOP. Wall medians were 15.65 → 15.10 s for LOGIC and 25.60 →
26.10 s with Metal. Rendered process cycles ranged from 25.04 to 41.29 M
legacy and 28.22 to 37.82 M native. LOGIC ranged from 10.11 to 10.93 M
and 9.85 to 10.85 M. Data in `work/codex/g8a/final-medians.txt`.
For reproduction use a new directory per series. Run each line again
with `--reverse` and a different directory.

```sh
bin=work/binsnap/pes6_headless_j06
python3 tools/rewrite_native_bench.py "$bin" work/logic-first all,legacy all --mode logic
python3 tools/rewrite_native_bench.py "$bin" work/metal-first all,legacy all --mode gpu --offscreen
```

[F] Two shorter series with asynchronous presentation used three trials
per configuration. Initial j03 with explicit groups reduced process
instructions/cycles by 2.69%/1.78% in LOGIC and 0.94%/0.86% with Metal.
On j06 the first rendered series gave −0.98% instructions and **+9.76%**
cycles. The reversed rendered series stopped after its first pair.
At vb7000 the EE hash on **legacy** differed from the three previous
legacy runs on the same j06 executable, as well as from the native runs.
SPR, IOP and scenes matched. This series is incomplete. Keep it separate
from the balanced offscreen results. Raw data in `g8a/bench`, `bench06`,
`bench06r`, `off06a` and `off06b`. [I] The cause is unresolved. A similar
repeated-control difference is recorded in PORT_STATUS under
`variance5200.txt`.

[F] After inclusion in `all`, j04 and j06 passed both full matches and
matched all 801 end counters per pad against j04 `all,legacy`. The final
`port_check` was IDENTICO on base, user, wide, hud, menus, menushd,
native, replay, patch, audio, noraster and gsoff. Catalogue regeneration
matched both TSVs byte for byte.

[I] Keep the six groups in `all` for the repeatable instruction reduction
in both modes and the lower LOGIC cycle median. The rendered process
cycle median increased and varied substantially under concurrent load.
No frame-rate gain established. The coordinator and user retain the
application decision. wasm32, iOS and Android were not measured or built.
