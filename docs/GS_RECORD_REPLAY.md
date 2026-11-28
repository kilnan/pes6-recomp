# GS record and replay (sessions 44-45)

The validation tool for the fast renderer of `docs/GS_FAST_RENDERER.md` (§3.3 "the oracle", step 1): record what the
GS renderer receives during a scripted run, then feed it to any renderer without the game, deterministically, and
measure it. The fast renderer itself is not started.

## Where it records

One level above the device traces of `docs/GS_VULKAN.md` §3.4: at the `GSRasterBackend` interface (the frontend's
decoded calls), so the same recording drives the exact Metal renderer, the CPU backend, and later the fast renderer:

```
game → VIF/GIF → GS frontend (gs_frontend.cpp) ──► GSRecordBackend (PS2X_GS_RECORD) ──► real backend
                                                    └─ writes every call + its data, gzip
```

Recorded: the starting local memory (4 MiB), `Submit` (state only when it changed, then the vertices), `LoadClut`,
`BeginTransfer`, `UploadImage` (with the pixels), `Flush`, `TextureFlush`, `Sync`, `Present` (the request with the
display registers, and an FNV-1a hash of the picture the recording backend returned), `ClearFramebuffer`,
`ConsumeLocalToHostBytes`, `WriteVram`, `Reset`, and one `VSYNC` record per guest vblank. Reads (`ReadVram`,
`SnapshotVram`, `GetTransferSnapshot`) are passed through and not recorded. Format: `runtime/gs/gs_record.h`
(structs as raw bytes: a trace is valid for a replayer built from the same headers; the header carries the struct
sizes and the replayer refuses a mismatch).

Start-up state: the GS register state needs nothing (every `Submit` carries its full draw state); the CLUT buffer
(and CBP0/1 for the conditional loads) is backend state: saved as raw values with the new optional
`GSRasterBackend::SaveClutState` / `RestoreClutState` (CPU backend and Metal renderer); for a backend without them the
last 16 `LoadClut` calls are re-issued instead. A
recording never starts in the middle of an image transfer (it waits for the next call after it).

The recorder holds one lock around "write the record + make the call", so the order in the file is exactly the order
the backend saw, also when the presentation thread calls `Present` while the game thread submits.

## Recording

```
PS2X_GS_RECORD=work/gsrec/<name>.trace.gz   # file (gzip level 1)
PS2X_GS_RECORD_START=<vblank>               # guest vblank to start at (default 0)
PS2X_GS_RECORD_SECONDS=<s>                  # length (default 10), counted in vblanks at
PS2X_GS_RECORD_HZ=<hz>                      # 50 (default) — the guest clock, not the wall clock
```

Use it with a scripted headless run and **synchronous presentation once per vblank**, so the recorded frames are
whole and their hashes reproducible:

```
PS2X_REALTIME=1 PS2X_HEADLESS_PRESENT=1 PS2X_PRESENT_SYNC=1 PS2X_GS_BACKEND=metal \
PS2X_PAD_SCRIPT=<script> PS2X_MC_ROOT=<private card copy> \
PS2X_GS_RECORD=work/gsrec/x.trace.gz PS2X_GS_RECORD_START=9300 PS2X_GS_RECORD_SECONDS=10 \
  work/harness-build/pes6_headless work/boot/SLES_542.03 disc/<iso> 240 work/disc
```

(`work/optsave/run.sh <name> <seconds> <pad script>` wraps this with a private memory card copy.) The log says
`[gs:rec] started at vblank ...` and `[gs:rec] done: vblanks a..b, N primitives, M presents, X MB raw`.
Recording costs little GPU time but the trace is big when the game uploads a lot (menus: ~0.7 MB of texture uploads
per frame).

## Replaying

```
ninja -C work/harness-build gs_replay          # once (not part of the default build)
work/harness-build/gs_replay <trace.gz> [metal|soft|fast] [--frames <dir>] [--every <n>] [--csv <file>] [--repeat <n>]
```

- `metal` = the exact GPU renderer (`GSHwRenderer` + Metal device; `PS2X_GS_SCALE` and the other `PS2X_GS_*`
  switches apply as in the game), `soft` = the CPU backend.
- Per presented frame (= per vblank of the recording): primitives, uploaded bytes, **GPU time** (the Metal device's
  busy time of the command buffers completed in that frame; `GSHwRenderer::GpuNanoseconds()`), wall time, and whether
  the picture is **identical** to the one recorded (hash). `--csv` writes them; the summary prints medians/p95.
- `--frames <dir>` writes the presented pictures as PNG (`frame_<vblank>.png`, every n-th with `--every`) for diffing
  against another backend's replay.
- `--repeat n` replays n times (timings of the last pass) to warm caches/pipelines.
- `--hashes <file>` (session 46): one line per presented frame, `vblank native-hash xN-hash WxH`; at `PS2X_GS_SCALE=N`
  the N-times picture is hashed too (and written as `hframe_<vblank>.png` with `--frames`). Two backends at the same scale
  are compared by comparing the files (`work/gsrec/s46/xncheck.sh <N>` does exact vs fast on every trace).
- `--async` (session 46): presents as the window does (`gsHwSetAsyncPresentation`); a frame counts as identical when it
  matches the recording's picture of this presentation or of one of the 3 before, and the summary says how many were late.

Source: `recomp/tools/gs_replay.cpp` (target in `recomp/CMakeLists.txt`); recorder:
`ps2xRuntime/src/lib/gs/gs_record_backend.cpp` + `include/runtime/gs/gs_record.h` in `recomp/patches/ps2recomp-local.patch`.
`work/optsave/trace_stats.py <trace>` prints the record counts and bytes per type.

Debugging switches: `PS2X_GS_RECORD_CHECK=<n>` stores a hash of local memory after every n-th call and every
presentation (slow: a GPU wait each time); the replayer reports the first call after which its memory differs and
the record types just before it. `PS2X_GS_RECORD_DUMP_AT=<call>|all` and `GS_REPLAY_DUMP_AT=<call>` dump local memory at
a checked call.

## Recordings (work/gsrec/, game data: never in the repository)

Recorded headless, real time, synchronous presentation, private card copy, Metal; 10 s = 500 vblanks each. The 3D
traces were recorded again in session 45 after the rounding fix below (the session-44 ones are in `work/gsrec/old_s44/`
and do not replay exactly). Replay: `gs_replay <trace> metal|fast --repeat 2` on the M3; GPU ms = busy time of the GPU
per presented frame (median / p95), best of three rounds (the machine was shared with other jobs; under GPU contention
both renderers measure up to 2-3x slower); the recording presents at most once per vblank, so a "frame" here is one
vblank or two.

| trace | content | start | gz MB | primitives | presents | exact (`metal`) = recording | exact GPU ms | fast (`fast`) = recording | fast GPU ms |
|---|---|---|---|---|---|---|---|---|---|
| `menu.trace.gz` | main menu (animated), `PES6_SKIP_INTRO=title` | vblank 1400 | 140 | 77 402 | 414 | **414/414** (CPU backend too) | 2.83 / 8.72 | **414/414** | 1.36 / 3.38 |
| `closeup.trace.gz` | entrance close-ups (players' faces), `mc_to_match.txt` | scene 9.5 + 2700 | 104 | 1 349 182 | 309 | **309/309** | 7.29 / 11.94 | **309/309** | 2.61 / 4.39 |
| `match_wide.trace.gz` | match in play, wide camera (`work/optsave/pad/match_noent.txt`) | scene 8 + 1800 | 89 | 1 575 753 | 328 | **328/328** (CPU backend 324/328) | 7.87 / 15.00 | **328/328** | 2.29 / 3.66 |
| `match_wide_fastlive.trace.gz` | the same, recorded **with the fast renderer** live (`PES6_GS_RENDERER=fast`) | scene 8 + 1800 | 63 | 917 261 | 479 | **479/479** | | **479/479** | |
| `menus_fastlive.trace.gz` | menus (settings, formation, loading into the match), 20 s, recorded **with the fast renderer** live | vblank 3500 | 42 | 319 472 | 859 | **859/859** | | **859/859** | |
| `pause_menu.trace.gz` | pause menu and its command list over the match | scene 8 + 3200 | 21 | 186 734 | 230 | **230/230** | | **230/230** | |

`match_wide_fastlive` and `menus_fastlive` are the live checks of the fast renderer: the game ran with it, its presented
pictures were hashed, and the exact renderer replaying the same calls produces the same pictures bit for bit.

Start by scene instead of vblank (the entrance length varies a lot between runs: 9/5 → 8 took 4377 vblanks in one
run and 6676 in another): `PS2X_GS_RECORD_START=armed PES6_GS_RECORD_SCENE=<scene>[.<level 1>][+<vblanks>]`
(scene stack, see `docs/MEMORY_MAP.md`; 8 = match, 9 = entrance, 4 = menus). With `mc_to_match_noentrance.txt` or
`match_noent.txt` also set `PES6_SKIP_ENTRANCE=1`, otherwise the run stays in the entrance (scene 9) and the recording
never starts.

**Fixed in session 45 [F]: why the 3D recordings did not replay exactly.** Not missing GS state: the **FPU rounding
mode**. The VU1 interpreter (`ps2_vu1_core.cpp`, `ps2_vu1_fast.cpp`) switches the thread to `FE_TOWARDZERO` while a VU1
program runs (the VU rounds toward zero), and XGKICK hands the GIF packet to the GS frontend inside that window. The
raster backends set triangles up on the CPU in `float` (`denom`, `1/|denom|`, the vertex offsets; `GSHwRenderer::drawLocked`,
`GSCpuBackend::DrawTriangle`), so a primitive kicked by the VU1 got slightly different set-up bits than the same
primitive replayed by `gs_replay` (round to nearest): ±1 level and alpha 0x80↔0xff on a few pixels where bilinear
weights or perspective-divided texture coordinates sit on a rounding boundary. Only PATH1 (VU1) primitives were
affected, which is why the menu (EE-built sprites) replayed exactly and every 3D trace did not. How it was found:
`PS2X_GS_RECORD_CHECK=1` with dumps (`PS2X_GS_RECORD_DUMP_AT=all`) put the first difference after call 9 of a 3-vblank
trace (a T8 + CT32 CLUT, bilinear, ST/Q tristrip; the session-44 note said "after a LoadClut", which was a
coincidence), local memory identical just before it, and the new `OpClutCheck` records (hash of `SaveClutState` after
every checked call) showed the CLUT state identical all along; same inputs + same code + same GPU → something outside
the inputs: `GS_REPLAY_ROUND=zero` (replayer under `FE_TOWARDZERO`) made that trace replay 111/111 checks identical.
Fix: `GS::` vertex kick (`gs_frontend.cpp`) switches to `FE_TONEAREST` around `buildDrawBatch` + `Submit` when the
caller's mode differs, and restores it (an `fegetround` per primitive; `fesetround` only on the VU1 path). The pictures
change by at most one level on those few pixels compared to before the fix; the result no longer depends on the
thread that kicked the primitive. Excluded on the way (session 44 and 45): CLUT buffer, fill rule, CBP0/1, TEXA,
TEXCLUT, the HW renderer's lazy CLUT reads, uninitialised vertex/state bytes, shader compile options (identical:
`MTLMathModeSafe` in both), build flags (`gs_replay` links the same `libps2_runtime.a`).

Open: the CPU backend replays `match_wide` 324/328 (Metal 328/328): four frames where the CPU and GPU arithmetic still
disagree somewhere; not investigated.

Not recorded yet: an in-game replay. The pause menu has "Replay" one line above "Quit Match", but scripted Up presses
on that menu moved the cursor one or two lines (runs `work/optsave/rec_replay*`); a script that checks the cursor or a
goal replay is needed.

## The fast renderer in the replayer (session 45)

- `gs_replay <trace> fast` replays with the fast renderer prototype (`docs/GS_FAST_RENDERER.md`, "Prototype"); GPU time
  is its own command buffers' busy time. `PS2X_GS_FASTSTATS=1` prints its counters (passes, target loads/stores with
  the reason, texture decodes, pool use).
- Pictures: `gs_replay <trace> metal --frames A`, `gs_replay <trace> fast --frames B`, then
  `recomp/tools/gs_frame_diff.py A B` (identical frames, share of differing pixels, PSNR, worst frames). With the
  default settings the fast renderer is bit-exact on every trace, so the hash column already says it; the diff tool is
  for variants that are not (e.g. `PS2X_GS_FAST_RASTER=box` is exact too; the plain-triangle experiment of the
  session, without the one-pixel growth, gave 0.04-0.14% of pixels different, PSNR 35-55 dB).
- Still to add: per-draw bisection (stop after draw *i* of frame *f* on both backends and compare local memory), more
  recordings (team select, Master League screens, training, half-time, an in-game replay).
- Session 46: ×2 and ×3 are checked against the exact renderer at the same scale (`--hashes`, `xncheck.sh`): identical on
  all six traces (`docs/GS_FAST_RENDERER.md`, "Session 46").
- `PS2X_GS_RECORD_CHECK` traces now also carry `OpClutCheck` records (hash of `SaveClutState` after every checked call);
  the replayer reports the first call after which its CLUT state differs. `GS_REPLAY_ROUND=zero` replays under
  round-toward-zero (diagnostic of the fix above).
