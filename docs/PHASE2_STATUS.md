# Phase 2 status: file loading, first overlay, full link, frame capture

## 24 November: local multiplayer, up to 8 controllers on one team (session 41)

- **Up to 8 controllers [F]:** every host pad (all GLFW joysticks, or all GameController.framework pads with
  `PS2X_PAD_SOURCE=gc`) becomes a PS2 controller in PES6's own order (1 = port 1, 2 = port 2, 3-5 / 6-8 = slots B-D of
  a multitap on port 1 / port 2), with hot-plug (a reconnected pad gets its number back) and a log line per change.
  Keyboard: shared with controller 1 (default) or its own controller (`PS2X_PAD_KEYBOARD=<1-8>`).
- **Multitap emulated:** PES6's libmtap (one SIF RPC server, 0x80000900) and libpad are answered by the runtime per
  port *and* slot (before: slot A only, and port 2 mirrored port 1). `PS2X_MULTITAP=both|1|2|none`.
- **Verified headless with scripted pads [F]:** Exhibition with 8 controllers plugged in, 4 on HOME + 2 on AWAY: six
  numbered cursors in the match. **Master League: all 8 controllers on the user's team** (ML's Player Settings
  refuses AWAY: the opponent is always the CPU), and all 8 cursors on that team in the first ML match. Pulling a
  controller out and back in shows on the Player Settings screen.
- Pad scripts drive any controller (`P<n>:` prefix, `PS2X_PAD_CONNECT`, `UNPLUG`). Not yet tried with several real
  pads. Details: session 41 below.

## 24 November: higher internal resolution, progressive picture, frame rate (session 39)

- **Internal resolution ×N (`PS2X_GS_SCALE=2..8`, default 1 = unchanged) [F].** First the study: in 420 s of menus,
  entrance, match and training PES6 renders into two buffers only (3D frame FBP 0, CT32 + Z16S; display FBP 0x80,
  CT16S) and reads exactly one drawn texture: the frame→display copy (16 point-sampled 1:1 strips). No shadow maps,
  blur, bloom or CLUT from a drawn buffer (`PS2X_GS_RTTLOG=1`). So the upscaler keeps the renderer's model: GS local
  memory exists N² times ("planes", same swizzled layout, plane 0 = local memory itself), plane i+j·N holds every pixel
  sampled at (x+(i+½)/N, y+(j+½)/N); the GPU draws each segment once at N× size into the planes; drawn textures are
  sampled across the planes as one N× texture, uploads/CLUTs go to every plane; CPU-side operations run on every plane;
  presentation interleaves the N² presented planes. Design: `docs/GS_METAL.md`.
- **Scale 1 identical [F]:** `PS2X_GS_VERIFY=gpu` (session-35 shader as shadow): 215 snapshots through menus and
  entrance + 257 in the match, **0 pixels and 0 bytes of local memory different**.
- **Cost [F, machine heavily loaded by other jobs]:** GPU time per game frame in the match (deterministic, median):
  ×1 23.8 ms, ×2 40.7 ms (first version with an extra exact native pass: 51.1 ms); ×3/×4 did not reach the match in
  the same time (all-phase median 35 / 45 ms vs 15 at ×1). The match budget is 40 ms (25 frames/s): **×2 is at the
  limit, ×3 and ×4 are too slow on the M3** in the match. Menus stay at ~46–48 images/s at ×2 like ×1. Real-time
  match speed could not be measured meaningfully (load average 20–120 from other agents' builds and runs: even ×1 fell
  to 8 frames/s in the match); repeat `work/upscale/seq.sh` on an idle machine. Window at ×2 [F]: 45 presentations/s,
  but building the 2× picture costs ~16 ms per vblank on the window thread (×1: ~2.4 ms); the game thread is not
  affected.
- **Progressive picture by default [F]:** the game draws whole 512×448 frames; the two read circuits (DY 73/72, PMODE
  ALP 0x7f = the console's flicker filter) read the same buffer and the presenter already ignored their offset, so the
  full buffer ("weave") is the exact progressive picture. `PS2X_DEINTERLACE` now defaults to `off` (was `bob`).
- **Frame rate [F]:** (1) PES6 PAL has a **60 Hz mode** in its boot dialog ("Set Video Mode to NTSC(60Hz)"): the match
  then draws 30 frames/s instead of 25, at the speed the game was designed for. The runtime now follows the mode the
  game sets (`PS2X_VBLANK_HZ=auto`: SetGsCrt NTSC → 59.94 Hz, PAL → 50 Hz). (2) The match logic advances one step per
  vblank: the main loop waits `interval` vblanks (byte 0x4FDC11; the match sets 2) and the game then advances
  `interval` steps; **drawing every vblank (50 images/s) keeps the game speed** (`PES6_FRAME_INTERVAL_MAX=1`) but only
  while the host renders 50 frames/s; otherwise the match runs in slow motion. Opt-in. (3) Frame interpolation: not
  done (no motion vectors in the GS stream; would need the native-renderer route in `docs/TODO.md`).
- **Found on the way:** `PES6_SKIP_ENTRANCE=1` leaves the frame interval at 1 in the match (the skip bypasses the
  code that doubles it), so every skip-entrance run so far drew the match at "50 Hz" and ran slower than real time
  when the host could not keep up. The thin light straight lines on the pitch/stadium (reported by session 38) are
  the shared diagonal of two-triangle quads drawn twice (inclusive edges with a 1e-4 epsilon, as the CPU backend) under
  blending; at ×2 they are one fine pixel wide. Not changed (both renderers would have to switch to a fill rule).
- No widescreen option in PES6 (searched all languages in `E_TEXT.AFS`: only "Adjust screen position" and camera
  "Wide"); a projection patch was not attempted.
- Try: `PS2X_GS_SCALE=2 recomp/play.sh`. Details: session 39 below.

## 24 November: the match memory map (session 40)

- **`docs/MEMORY_MAP.md` (new)**: where the match lives in RAM, with a confidence level per field, and
  **`recomp/runtime/pes6_state.{h,cpp}` (new)**: reads it at every frame start (0x1210E0, once per vblank in the match)
  and writes one JSON line per frame with `PES6_STATE_DUMP=<file>`. Hooked from `main.cpp` (2 lines); source list and
  zlib in `recomp/CMakeLists.txt`. No runtime/ext change.
- **Verified on captured frames [F]** (`work/mmap/verify_*.png`): the 22 player positions (0x58E5B0 + id·0x240, +0xE0),
  the ball (`*0x3E7574` +0x10), the camera (world→screen at 0x3FB2B0 in render units = (−x, y, z)/5; eye/target at
  0x520590/0x5205A0), the **skeletons** (player → info → model record → instance; pose layer 0 at instance +0x140, 19
  bones × 0x110, joint = row 3 × ≈0.128 through the root matrix at instance +0x50), **the human-controlled player**
  (player +0x47 = pad 0–7, 8 = AI; pad cursor table 0x592800, 8 × 0x28, +0x10 = player id), shirt numbers (squad
  record +0x10 + 1), database ids (squad +0x46 → names in the option data), velocities (speed +0x1C, direction +0x28,
  1/256 unit × 1.2 per vblank), the clock (0x591E0C, −1 per vblank in play, matches the HUD time).
- Built on `ext/pes6decomp`'s names (match players, squads, ball, context, scene stack), which turned out to be right
  wherever checked.
- **Open [?]:** the score (0x591EF8[team] is the goal counter by its code, but writing it does not change the HUD;
  no goal happened in the runs), play-state events (foul/throw-in/goal/replay/pause), the meaning of the action ids
  (+0x16/+0x18), stamina scale (squad +0xD8 [I]), a per-matrix check of the VU1 bone palette, and where the AI
  decides. Details: session 40 below.

## 24 November: the broken faces and the player spikes fixed (session 38)

- **Cause [F]: VIF0 was half emulated.** PES6 morphs faces (eyes, mouth, nose) and hands on **VU0**: the EE
  (0x141660, called per morph target from 0x1414xx) sends a VIF0 packet `UNPACK V4-16` (the deltas) +
  `UNPACK S-32` (the weight) + `MSCAL` + `FLUSHE`, then copies VU0 data memory to the scratchpad (toSPR, MADR
  0x11004000) and adds each result vector to the base position whose index is in its W word; the sum is converted
  (`VFTOI4`) and uploaded to VU1 as `UNPACK V3-32`. The runtime's VIF0 only wrote 32-bit UNPACKs (`vl == 0`) and
  treated `MSCAL` as an unknown code that ended the packet, so **the morph microprogram never ran** and the morphed
  vertices came out of stale VU0 memory: in a line-up close-up 2,095 of the player vertices of one frame had
  position (0,0,0) (+ a few units), i.e. they sat on their bone's origin, and dozens of face triangles fanned into one
  point under the chin. That is the "faccia sminchiata" (nose/mouth cone, eyes pulled apart) and the wedge spikes.
  Stale indices from the same copy are very likely what corrupted a player model in session 31 [I].
- **Fix (patch, `ps2_vif1_interpreter.cpp`, `ps2_runtime.cpp`):** VIF0 `UNPACK` now does every format (V1-V4 x
  32/16/8, V4-5), USN, the write mask, MODE (offset/difference) with ROW/COL and STCYCL skipping/filling, same rules
  as VIF1 (VU0 data memory = 256 qwords, no TOPS on VIF0); VIF0 `MSCAL`/`MSCALF`/`MSCNT` run the VU0 microprogram
  synchronously on the EE context's COP2 registers (as `VCALLMS` does; ITOP from ITOPS). No header changed (relink
  only); the VU1 AOT module is still valid (`loaded, 1096 compiled pair addresses`).
- **Verified [F]:** same line-up shot before/after (`work/spk/compare/lineup_before_r2_006402.png` →
  `lineup_after_f1_006404.png`; also `lineup_before_r1_006371.png`) and kick-off close-up
  (`kickoff_before_r2_008004.png` → `kickoff_after_f1_008006.png`): normal faces and hands. Player vertices at the
  origin in the dumped frame: 2,095 → 0. `PS2X_VU1_VERIFY=1 PS2X_GS_VERIFY=gpu` (400 s, menus → line-up):
  VU1 800,000 programs and **VU0 16,384 programs** (the morph, which never ran before) with 0 mismatches,
  470 GS snapshots with 0 pixels / 0 VRAM bytes different.
- Not this bug: faint 1-pixel vertical/horizontal lines over the pitch in some match shots are in the before runs
  too (pitch/board seams, GS side). VIF1's V4-5 UNPACK writes the 5-bit fields unshifted (PCSX2 shifts them to
  8 bits); PES6 sends no V4-5 to VIF1 in the frames checked, so it was left alone. Details: session 38 below.

## 24 November: full speed in the window too, and the pad fixed (session 37)

- **Why the window was slow while the headless runs reached 50 vblanks/s [F].** The window loop latched the displayed
  frame every vblank through `GS::latchHostPresentationFrame`, which on the Metal renderer meant `Flush` (push the
  game's half-built batch) + `Sync` (wait for the whole GPU queue) + a 4 MiB copy, all while holding the renderer
  mutex. The game thread waited on that mutex: **37.5% of its time in `__psynch_mutexwait`**, the GPU was drained
  ~40 times a second (`waitIdle` 31-47% of wall time), batches were cut into 57 small command buffers/s instead of
  25 large ones. The headless runs never presented, so they never paid it. Also: `play.sh` did not use the VU1 AOT
  module that the session-36 numbers had.
- **Fix:** the window presents asynchronously. A GPU blit copies local memory into one of 3 snapshot buffers behind
  the work already submitted (no wait, no flush, `try_lock` only), and the window shows the newest finished copy
  with the display registers of its moment (≤ 1 presentation late). `play.sh`: Metal by default, AOT VU1 module
  when present. `PS2X_PRESENT_SYNC=1` = old behaviour, `PS2X_PRESENT_STATS=1` = timing.
- **Speed, real time, play.sh conditions, same binary [F]** (presentation emulated without a window,
  `PS2X_HEADLESS_PRESENT=1`; game frames/s, 25 = full speed in a match): match 18.8 → **25.0**, training after the
  match 36.9 → **49.9**, entrance 22.6 → 25.5; paced sleep (headroom) in the match 2% → 26%. Identical to a run
  with no presentation at all.
- **Pad:** (1) [F] the game never left digital mode: the emulated pad listed only one mode, so PES6's pad task
  (0x155680) never called `scePadSetMainMode` and ignored the sticks; now digital + analog are listed and the game
  switches to analog (ID 0x73) at boot; verified: the left stick alone now moves the menu cursor, before it did
  not. (2) [I: found in GLFW's code, not tested on the pad, which was not connected] GLFW's macOS joystick code stores button values in a signed `char`:
  pressure-sensitive buttons (the Nimbus is MFi: face buttons, D-pad, shoulders report 0-255) read as *released*
  from half pressure up, so a firm press arrived as two presses (the double input in menus) and a held D-pad as
  released (no direction in a match). Patched at configure time. (3) Input is read on the window thread after the
  event poll and latched until the game reads it; stick dead zone; Nimbus menu button = START.
- **Pad calibration tool:** `recomp/pad_calibrate.sh` (guided, writes `recomp/gamepad_mappings.txt` and
  `work/runs/padcal.txt`). `PS2X_PAD_SOURCE=gc` = Apple GameController.framework (untested: no pad connected).
  `PS2X_PAD_LOG=1` logs what the game reads. Details: session 37 below.

## Night of 24 November: full speed in the match (session 36)

- **The match runs at full PAL speed with Metal: 50 vblanks/s and 25 game frames/s (the game's own rate in a
  match), entrance 50.3 vblanks/s too**, deterministic runs. Before: match 37.9 vblanks/s (match proper 43.4 / 22.5
  frames/s, ~16.5 frames/s in the heaviest stretches), entrance 34.0. The runs are paced to the host clock, so 50 is
  the ceiling; the scheduler now reports how long it sleeps ahead of the clock (`PS2X_PACING_STATS=1`): ~20% in
  the match, i.e. there is headroom.
- **The bottleneck was the GPU, not the game thread's VU1.** Per-command-buffer timing showed the GPU busy >100%
  (140 ms of GPU per entrance frame) and the game thread blocked ~55% on the 3-buffer limit. Measurement variants
  of the shader located the cost: Metal's raster order group made overlapping fragments wait *before* texture
  sampling. The fragment shader is now split (shading with no frame/Z pointer in sight, then the ordered
  read-modify-write): 140 → 42 ms per frame. Plus smaller exact changes (see `docs/GS_METAL.md`).
- **Identical output [F]:** `PS2X_GS_VERIFY=gpu` (new) runs the session-35 shader as a shadow GPU renderer on the same
  commands: **902 snapshots from boot through menus, entrance, match and training, 0 pixels and 0 bytes of local
  memory different**. Synthetic test byte-identical. CPU-vs-GPU verify and `PS2X_VU1_VERIFY=1` (0 mismatches in
  800,000 programs) also clean with the new VU1 thread.
- **VU1 on its own thread (`PS2X_VU1_THREAD=1`, opt-in):** VIF1/VU1/GS work of a DMA kick runs on a worker, the EE
  waits only where it could observe that work. Exact by construction (every observation point syncs; verified
  as above); a little more headroom in the match proper (paced sleep 29% vs 18%), not elsewhere. Off by default.
- New bottleneck (match, sync mode, game thread): VU1 34% (AOT code 25%), EE runtime 17% (`advanceEeTimers` 7%,
  now cheaper), IOP 11%, idle/pacing ~19%. The entrance's GPU load is still the highest (42 ms per frame).
- Try it: `PS2X_GS_BACKEND=metal recomp/play.sh` (rebuilds the runtime on first start). Fallbacks:
  `PS2X_GS_METAL_REF=1` (session-35 shader), `PS2X_GS_METAL_FULLRT=1`. Details: session 36 below.

## Night of 23–24 November: audio, SPU2 emulation (session 34)

- **The game has sound [F]:** menu music, menu and in-game sound effects, stadium/crowd ambience and the mono ADX
  streams the game decodes during a match (`E_SOUND.AFS`, the commentary clips [I]: 642 mono decode calls in a 420 s
  run; they go through the same CRI path as the music, not listened to) reach the output. Window build: through the speakers (raylib audio stream). Headless: `PS2X_WAV_OUT=<file>`.
- **How PES6 makes sound [F].** Nothing is high-level: the game's own IOP modules run in the IOP interpreter and
  program the SPU2 hardware.
  - `LIBSD.IRX` (Sony's driver, real code) talks to the SPU2 registers at 0x1F900000 and IOP DMA channels 4/7.
  - `AUDIO.IRX` (Konami, RPC 0x770): sound effects and jingles as SPU2 ADPCM voices on core 0. The EE uploads the
    banks (≈1.8 MB at boot/menu, `sceSdVoiceTrans`), the driver keys voices on/off, polls ENVX, sets reverb on both
    cores (`sceSdSetEffectAttr`).
  - Music, crowd and commentary are CRI ADX (`0_SOUND.AFS` stereo 24 kHz, `E_SOUND.AFS` 13,051 mono clips). They are
    decoded **on the EE** (ADXB, 0x15B028 stereo / 0x15AA80 mono), mixed and upsampled to 48 kHz by CRI's PSM on the
    IOP (`CRI_ADXI.IRX`) and streamed to core 1 by AutoDMA (`sceSdBlockTrans`, 0x200-halfword blocks: 0x100 left,
    then 0x100 right).
- **Choice: (a) register-level SPU2 emulation** rather than HLE of Konami's RPC. Everything above already runs; only
  the hardware was missing. An HLE of RPC 0x770 would have covered the effects only, not CRI's AutoDMA stream.
  - `ps2xIOP/src/emulator/spu2/spu2.{h,cpp}` (new): 2 MB sound RAM, 2 cores × 24 voices (PS-ADPCM, loop flags,
    ADSR, volume sweep, noise, pitch modulation, ENDX/ENVX/NAX), manual and DMA transfers, AutoDMA input queue,
    MMIX/VMIX mixing with core 0 into core 1, reverb (PS1 algorithm at 24 kHz on the work area), IRQA → INTC line 9.
    Runs on IOP cycles (768 per 48 kHz sample), stepped from the IOP loop; output to a sink
    (`ps2x/iop/spu2_output.h`, C linkage).
  - Hooks (small): `iop_memory.{h,cpp}` routes 0x1F900000–0x1F9007FF to the SPU2 and lets it run the DMA;
    `iop_emulator.cpp` steps it and queues its IRQ; `ps2xIOP/CMakeLists.txt`. All in
    **`recomp/patches/ps2recomp-audio.patch`** (applied after the local patch by `setup.sh`; `git apply -R --check`
    makes it idempotent). `PS2X_AUDIO=0` = no SPU2 at all (registers back to plain storage, as before).
  - Host side: `recomp/runtime/pes6_audio.{h,cpp}` (new) + 3 lines in `recomp/harness/main.cpp` + the source list in
    `recomp/CMakeLists.txt`. It compiles out (`__has_include`) when the runtime lacks the patch.
- **Bugs met on the way [F]:**
  - STATX must read 0 until the first DMA: `sceSdInit` waits for `STATX & 0x7FF == 0` after the core reset and, if it
    times out, never enables its DMA interrupts. The DMA completions were then dropped (`handled=0`) and the boot
    hung again at the sound upload (scene 0, sub-state 8).
  - AutoDMA completion is paced by the SPU2 itself: the completion comes when the input queue is down to 512 frames,
    so the CRI stream neither starves nor runs ahead (0 input underruns in the menu and match runs).
- **Speakers and timing.** The SPU2 produces exactly 48,000 frames per second of *guest* time. With
  `PS2X_REALTIME=1` (as `play.sh`) guest time follows the host clock even when frames drop, so the sound is real time
  (`[audio] … 100% of real time` in every real-time run, menus and match). The reader keeps
  `PS2X_AUDIO_LATENCY_MS` (default 100 ms) queued by resampling within ±2 %; if the guest is slower than real time
  (only without real-time pacing) the buffer empties, the output fades out in ~3 ms and resumes after refilling: short
  gaps, no continuous crackle (window run without `PS2X_REALTIME`, guest at ~60 %: ~2.5 gaps/s). Bursts over 4× the
  target are dropped.
- **Verification [F]** (`recomp/tools/wav_check.py`: per-second RMS/peak, spectral flatness, spectrogram PNG):
  - Menu music = CRI stream: the AutoDMA data cross-correlates at **0.99999** with ffmpeg's decode of the ADX entry
    the game was streaming (`0_SOUND.AFS` entry 54), lag exactly 5.000 s.
    That track is noisy by nature (flatness 0.3–0.5 in ffmpeg's decode too).
  - Effects: harmonic one-shots with a reverb tail (boot jingle at 8 s, `work/audio/runs/boot_se.png`).
  - Match run (`work/audio/runs/m1.wav`, 600 s, menus → match → training): sound throughout, clipping only in a
    few loud moments (goal/celebration: up to 143 samples in one second), never noise-like.
  - Speed: two parallel 420 s match runs, real-time pacing, 3 bands: 3,626 game frames with audio vs 3,706 without
    (−2 %, within run-to-run noise).
  - Window build: `play.sh` with the audio build, stream open, 0 underruns, queue 93–114 ms.
- **Not done / open:** Gaussian interpolation (Hermite instead) and the SPU2's FIR around the reverb; voice output
  areas in sound RAM (0x400–0xBFF) are not written; the SPU2 IRQ (IRQA) is emulated but whether PES6 uses it
  was not checked [?]; SPDIF/CDDA input is ignored. No time-stretching for a guest slower than real time (gaps instead).
- **Try it:** apply the patch to `ext/PS2Recomp` (`recomp/setup.sh` does it, or
  `git -C ext/PS2Recomp apply recomp/patches/ps2recomp-audio.patch`) and run `recomp/play.sh`; or use the test
  build as is: `PES6_RT_BUILD=work/ps2runtime-build-audio PES6_HARNESS_BUILD=work/harness-build-audio recomp/play.sh`.
  Switches: `PS2X_AUDIO=0`, `PS2X_AUDIO_VOLUME=0..1`, `PS2X_AUDIO_LATENCY_MS`, `PS2X_WAV_OUT`, `PS2X_SPU2_NOREVERB=1`,
  `PS2X_SPU2_TRACE=1`, `PS2X_SPU2_TRACE_REGS=1`, `PS2X_SPU2_ADMA_DUMP=<file>`. Work files: `work/audio/`
  (tested tree `work/audio/PS2Recomp`, runs and WAVs in `work/audio/runs/`, `run.sh`, `mkpatch.sh`).

## Night of 24 November: VU1 made fast (session 35)

- The VU1 interpreter was 85% of the game thread in the match. A new executor (`ps2_vu1_fast.{h,cpp}`, default)
  runs the same machine model with pre-decoded pairs, results written at issue (the stall model keeps reads exact),
  event-driven cycles and specialised FMAC ops. **Bit-identical**: `PS2X_VU1_VERIFY=1` runs every VU program on both
  executors and compares state, VU memory and GIF packets; 0 mismatches over ~7 million programs.
- Speed (deterministic, guest vblanks/s and game frames/s): match **12.4 → 35.0 vblanks/s, 10 → 28.6 frames/s**
  with Metal (×2.8), 11.5 → 28.2 with the software renderer; entrance +65% / +108%. Menus were already at 50.
- Optional, also exact: VU1 microcode compiled ahead of time from what the game ran (`recomp/vu1_aot.sh emit`,
  then `build`; load with `PS2X_VU1_AOT=work/vu1aot/vu1_aot.dylib`): another +9% (Metal) / +19% (software) in the
  match (38.2 vblanks/s, 31 frames/s with Metal).
- Back to the old interpreter: `PS2X_VU1_FAST=0`. Try it: `recomp/play.sh` (the first start rebuilds the runtime).
- New bottlenecks: VU1 is still ~47% of the game thread; with Metal the game thread now waits ~25% for the GPU
  queue (3 command buffers in flight); then EE runtime, IOP. Details: session 35 below.

## Night of 23–24 November: the GS on the GPU (sessions 32–33)

- `PS2X_GS_BACKEND=metal` draws the GS on the Mac's GPU (design: `docs/GS_METAL.md`). The software renderer is still the
  default and the fallback. Menus, entrance and match (players, pitch, HUD, radar) render on Metal; 2D screens are
  bit-identical to the software renderer, 3D differs by 1–3 levels of floating-point rounding (session 32).
- Speed: entrance +14–18%, match +6% (deterministic) to +47% (real time, different scenes). The three raster threads
  are no longer needed, but the frame rate is now bound by the game thread, mostly the VU1 interpreter.
- Deinterlacing in the presentation (both renderers): `PS2X_DEINTERLACE=bob` (default), `adaptive`, `blend`, `off`.
- Try it: `PS2X_GS_BACKEND=metal recomp/play.sh` (the first start rebuilds the runtime and relinks, ~2–3 minutes).
- Changes are in `recomp/patches/ps2recomp-local.patch` (applied to `ext/PS2Recomp`), `recomp/CMakeLists.txt` (Metal
  frameworks; build folders overridable), `recomp/play.sh` (comments only). Work files: `work/gsmetal/`.

## Summary of the night of 22–23 November

**Where it stands.**
- The game boots to the main menu with saves on a host memory card (`mc0/`), at full PAL speed in menus.
- An exhibition match starts, and since the last fix of the night (SQRT.S, below) **the stadium renders in full**:
  stands, crowd, roof, floodlights, the goal net and the stadium caption ("Ayase-Nakano Stadium").
  - Frames: `work/snap13/snap_02101.png`, `snap_02301.png`, `snap_02501.png`.
  - Drawn vertices rose about 7× (≈700k per 2M vertex kicks).
- That run only reached the entrance scene within its 330 s, because rendering is now much heavier. Whether players
  show at kick-off is the first thing to check next.

**Bugs found and fixed tonight** (all local, in `recomp/patches/ps2recomp-local.patch` unless noted):
1. **VU1: JR/JALR used a stale register value.** The interpreter applied the "branch reads the old VI" rule to
   JR/JALR too, so `IADDIU vi1,…; JALR vi1` jumped into the wrong code. This one fix took the in-match picture from
   black to the pitch. Conditional branches keep the old rule; no case in this game was found where it matters.
2. **VU1: a bad GIF packet no longer stops the program** (it is dropped, as the hardware keeps going). Programs now
   always run to their end instead of being cut after 65,536 cycles; on hardware the VIF waits for VU1 to finish.
3. **GS: Z is clamped to the Z-buffer format** (16/24-bit) before the test and the write.
4. **Recompiler: VCALLMSR** read past a 16-entry array instead of the CMSAR0 register.
5. **Runtime: float→int conversion (CVT.W.S)** rounded to nearest; the EE truncates and saturates. This shifts
   sin/cos table lookups.
7. **Recompiler: SQRT.S read the wrong register.** The EE's `SQRT.S fd, ft` takes its operand from the *ft* field;
   the translator used fs.
   - Every vector normalisation in the game took sqrt of the wrong register. In the camera code that register was
     0, so forward = (target − eye)/0, atan2 gave ±π/2, and the pitch was clamped at −89°.
   - 78 sites were patched in the generated code, and the translator is fixed. **This was the camera bug.**
6. **Recompiler/runtime: 7 MMI instructions** (PEXEW, PEXEH, PEXCW, PEXCH, PROT3W, PINTH, PINTEH; PREVH too) were
   not to the EE manual. The game uses only PROT3W.

**What is ruled out** (checked, fine): Z test/format as the cause of black frames, late fade/clear passes, VU float
clamping, FTOI saturation, DIV by zero, CLIP and other flag latencies, the VIF double buffer (MSCAL/MSCNT/TOPS),
VU0 multiply-accumulate broadcast, the FPU multiply-add ACC, and the libvu0 matrix inverse.

**Kick-off with players reached (session 24, `work/snap27/snap_01901.png`)**, using `PES6_SKIP_ENTRANCE=1` with
`mc_to_match_plus.txt`. Two more fixes made it possible: VIF1 read-back DMA (session 22) and the Start-based
entrance skip (session 24).

**Open (next):**
1. Spikes on the players (a few skinned vertices); then actual play with pad input.
2. Speed: with full scenes the guest runs well below real time. The session-19 profile puts the GS CPU rasteriser
   at ~74% of the game thread and IOP emulation at ~16%. Session 27: 3 raster bands (`PS2X_GS_THREAD=1
   PS2X_GS_BANDS=3`) give ~1.7× more frames, byte-identical in the menus. Black players in the match camera with
   bands are still to be checked.
3. The remaining 5 bad GIF packets per run (VU address 0x3f10).
4. PMADDW (wrong but unused).
5. Rebuild ps2xRecomp before regenerating code.

**For the user:**
- The ps2xRecomp binary must be rebuilt (`ninja -C work/ps2recomp-build`) before regenerating code, so that fixes 4
  and 6 also reach freshly generated code. They are already patched into the current generated sources.
- PCSX2 is still not usable from the command line (Gatekeeper; quarantine left untouched as instructed).
- Movies are still skipped (`PES6_PLAY_MOVIES=1` plays them).

---

Date: 2026-11-22/23. Legend: **[F]** verified here, **[I]** inference, **[?]** not determined.
Nothing is left running. No pictures other than black frames yet (historical note; see the summary above).

## Session 2 update (read this first; the sections further down are the earlier state)

**"Queue 2 never drains" was not the wall [F].** With probes on the loader functions, the loader pipeline works:
thread 8 (prio 28) reads, thread 9 (29) processes, thread 10 (30) runs callbacks, and the main thread yields to
them every frame because `0x1210E0` (frame start) does `WaitSema(sem[0])`, which thread 8 only signals after a
vblank callback (`0x1800E0`) has released it. All six boot files go through and `Pes6File_AllChannelsIdle`
returns 1 (call 18, about 20 s of guest time). The earlier "never" came from runs that were too short / slower.

**The real wall: boot sub-state 8 waits for a sound upload that never finishes [F].** Scene 0 (`0x1B4850`) is a
10-step machine (sub-state at `0x510FD8`); step 8 polls `0x2D32A0` → `0x26DFF0`, which waits for the sound
upload machine at `0x2558D0` (state at `0x58C5E8`). That machine sends commands to Konami's `AUDIO.IRX`
(RPC 0x770): `0x21` chunk size, `0x23` start, then polls `0x1B` until the IOP says the chunk is in SPU2 RAM.
The third chunk never completes: the IOP side calls `sceSdVoiceTrans(0, 0, iop=0, spu=0x5400, size=0)`, gets
-100 and retries forever. Address and size come from EE globals `0x5843A0/0x5843A8`, filled by
`0x251A70(0x8000)` → `0x255B80` → `j sceSifAllocIopHeap`.

Three causes, all fixed:

1. **Tail jumps bypassed every runtime override [F].** The stock recompiler turns `j func` into a direct C++ call,
   so `replaceFunction` (SDK handlers, overlay hooks, probes) never saw those calls. 1,134 such sites in main
   alone. `0x255B80` reached the game's own `sceSifAllocIopHeap` (an RPC to a heap server the runtime does not
   emulate), which returned 0. Fix: `recomp/tools/postprocess.py` routes tail jumps to a function start through
   `runtime->lookupFunction()`. Needs a full regeneration + rebuild (`recomp/regen_full.sh`, then ninja).
2. **IRX modules got the wrong `start(argc, argv)` [F].** The IOP loader passed (argument byte count, raw bytes);
   MODLOAD passes argv[0] = path plus one string per NUL-separated item. `CRI_ADXI.IRX` is loaded with
   `thpri=39 sdinit=0 spucore=1` and saw none of it. Fixed in `iop_emulator.cpp` (patch).
3. **`look_ctype_table` returned 0 [F]**, so `isdigit()` was false in every IRX: even with proper argv, CRI could
   not parse `spucore=1`. Now returns the class bits. Result: CRI prints "SPU CORE Number = 1" and its AutoDMA
   moved to core 1 (DMA 0x1F801500), leaving core 0 to `AUDIO.IRX`'s voice transfers, as on the console [I: the
   game asks for core 1 explicitly, so sharing core 0 cannot have been intended].

**After those fixes [F]:** the upload finishes, scene 0 returns, the game enters scene 1 (`0x2CBE20`) and then
loops at `0x2CE068` retrying the EE FILEIO client init `0x10A1E8` (it binds IOP RPC 0x80000001, which nothing
serves here). Bound to the runtime's `sceFsInit` (`sdk_extra_bindings.txt`). Next stop [F]: bootset code runs and
returns to `0x8F9A44`, which was never recompiled: **every overlay's text range was 0x40 bytes short**
(`tools/funcmaps.py` ended text at `load + tsz`; the MWo3 size counts from `load + 0x40`, so text really ends at
`load + 0x40 + tsz`, checked against the header's bss address for all 35 overlays). Fixed; this needs step 4 of
`setup.sh` (function maps + recompile all images) and a full rebuild.

The same off-by-0x40 was in `recomp/tools/mk_image_elf.py` (the ELF wrapper's .text section); fixed too, all 21
offline overlays recompiled (`recompile_images.py . <names>`; note zsh does not word-split `$VAR`, list them).

**FIRST PICTURE [F]** (run `work/runs/q3_05.log`, 150 s): scene 1 runs for 3,665 frames and shows the PAL
video-mode dialog: a framed box with "Current Video Mode: PAL (50Hz)" and four options (Continue / PAL 50Hz /
change to PAL 60Hz / ...). Frames: `work/frames_o/frame_000300.png` (already up at frame 300) and
`work/frames_o/frame_002900.png` (identical: the game is waiting for a button). Box, borders, gradients and the
red selection outline render; **the text is garbled** (glyphs lose columns/strokes, e.g. "Cuuren?Mrdo dir M:zAL(50H;"),
so font texture upload/sampling (4-bit CLUT glyphs or the capture of the interlaced field) needs a look [?].
`bootset.ovl` is still the only overlay loaded; title comes after this dialog.

Next steps, in order: (1) pad input (the dialog needs a confirm; or a debug switch to auto-press), (2) the
garbled text, (3) title overlay / movie, (4) speed.

### Session 3 (overnight, autonomous)

**Pad input works [F].** The game uses Sony libpad (EE) talking to `PADMAN.IRX` over RPC 0x80000100/101 and
opens 2 ports × 4 multitap slots; our IOP has no SIO2, so the real PADMAN never sees a controller. The runtime's
own libpad is now bound at the game's libpad addresses (`sdk_extra_bindings.txt`, 23 functions, identified by
behaviour: Init binds 0x80000100, PortOpen called 8×, GetState 8× per frame, Read copies the buffer and returns
its length, Set/GetReqState write/read byte 0x71). Headless input: `PS2X_PAD_SCRIPT=<file>`, lines
`<vblank> <hold> <BUTTON>[+BUTTON]` (examples in `recomp/harness/pad/`). With `CROSS` at vblank 400 the PAL dialog
closes, scene 2 (Boot) starts and loads `defaultdataset`, `memorycard` and `ime` (ime is a network-group image and
not linked: warning only so far). Next screens: memory-card dialogs ("MEMORY CARD (PS2) slot 1 ...", Yes/No):
`work/frames_p/frame_000540.png`, `work/frames_p/frame_000710.png`. Also `PS2X_HEADLESS_FRAME_ON_CHANGE=1` writes a
frame when the picture changes (threshold still too sensitive).

**Garbled text: FIXED [F].** Real cause (the LQ/SQ fix below was a genuine bug but not this one): the VIF1
interpreter, after a DIRECT that leaves a GIF IMAGE transfer unfinished, sent *every following byte* to the GS as
pixels, including the next DMA tag's VIFcodes (NOP + DIRECTHL 0x200). The upload dump starts with
`00000000 51000200`. So every glyph-cache upload was 8 bytes (16 texels) late. Now the continuation is only
taken from DIRECT/DIRECTHL payloads (or from the rest of a DIRECT cut at a buffer end); `ps2_vif1_interpreter.cpp`.
Text and colours are right: `work/frames_s/frame_000300.png` (PAL dialog: "Start Game / Test NTSC(60Hz) / ..."),
`work/frames_s/frame_000600.png` ("MEMORY CARD slot 1-A / Memory card (PS2) not found. ...").

**Past the memory-card check to the logos [F].** Script `recomp/harness/pad/to_title_c.txt`: CROSS on the PAL
dialog, CROSS on "Memory card (PS2) not found", DOWN+CROSS = Cancel on "Check memory card (PS2) again? Retry/Cancel"
(Retry loops). Then `title.ovl` loads, scene 3 runs the logo sequence: KONAMI logo (`work/frames_u/frame_001350.png`,
`frame_001550.png`; thin diagonal seam between its two triangles = minor rasteriser gap) and the JFA licence screen
(`work/frames_v/frame_003000.png`).

**Freeze on the JFA screen: scheduler livelock [F].** The vblank handler (main thread, prio 24) was dispatched
over and over at `0x14AA58` without progress: its time slice had run out while CRI's threads (prio 16/18) were
Ready, so every call inside the handler hit `checkpointDue()` → "reschedule", but the local patch that never
deschedules an interrupt handler sent it straight back → same checkpoint. Vblank counter frozen, all per-frame work
stopped. Fix: `checkpointDue()` renews the slice instead of asking for a reschedule while an interrupt handler runs.
Found with the new `PS2X_SCHED_TRACE_LIVELOCK=1` / `PS2X_SCHED_TRACE_AFTER=<vblank>` traces. (Also made the deadline
batch exception-safe; it was not the cause but could lose events.)

**MAIN MENU REACHED [F]** (run `work/runs/m_03.log`, 200 s, script `recomp/harness/pad/to_menu_a.txt`).
Two more fixes were needed after the logos:
1. *Movie.* The intro movie is a Sony ezmpeg-style player (`0x135C40`: setup `0x1354E0` creates an idle thread
   and a decode thread at prio 41, play loop `0x135840`, cleanup `0x135370`). The decoder only gets CPU on a console
   because the feeding main thread (prio 21) blocks on disc reads; here reads finish at once, the decoder starves,
   the movie never advances and START is ignored (skip needs ≥11 decoded frames). For now the play loop returns
   at once ("movie finished"; `recomp/runtime/pes6_overrides.cpp`, `PES6_PLAY_MOVIES=1` restores it). [I: no
   IPU/MPEG decode exists in the runtime yet, so playing it is future work.]
2. *Vblank lost after the movie.* The movie cleanup does `DisableIntc(VBLANK_START)` and re-enables it only if its
   own `EnableIntc` had returned 0 ("already enabled") and `RemoveIntcHandler` returned non-zero (handlers left).
   The runtime returned `KE_OK` (0) for both, so VBLANK_START stayed off and the game's own vsync handler (same
   cause) died: frozen black screen. Now Enable/DisableIntc/Dmac return 1 when the state changed, 0 otherwise, and
   RemoveIntcHandler returns the handlers left for that cause, as the BIOS does.

Screens, all looked at (`work/frames_m2/`): `frame_001900.png` title "PES 6 / PRESS ANY BUTTON";
`frame_002400.png` "Game Level" (Beginner … Top Player); `frame_002800.png` **main menu** (MATCH, MASTER LEAGUE,
LEAGUE, CUP, TRAINING, EDIT, OPTIONS, INTERNATIONAL CHALLENGE, RANDOM SELECTION MATCH, NETWORK);
`frame_003600.png` Player Settings; `frame_004000.png` Select Team. Overlays loaded on the way: bootset,
defaultdataset, memorycard, ime (not linked, warning only), title, leagueWork, select, select1.

### Session 4 (overnight, toward a match)

**Pre-match screens all work [F]** (`work/frames_g1/`, script `recomp/harness/pad/to_match_a.txt` = menu script +
CROSS every 250 vblanks): Select Team (Austria vs Austria), Strip Selection, General Settings, formation screen
("Match Start"), "Exhibition Austria / Austria" loading screen. `formation.ovl`, `realconditionE.ovl`, **`game.ovl`**
and `enter.ovl` load; scene 9 (Enter: players' entrance). The 3D part is black.

**Wall: VU1 XGKICK [F, cause open].** Right after `game.ovl` loads VU1 reports "reserved lower ... 0xFFFFFFFB",
which is PS2Recomp's sentinel for an XGKICK whose GIF packet would exceed 64 KB, i.e. the GIFtag VU1 kicks from
its data memory is garbage. VU1 code memory is intact (only one microprogram set, 15,816 bytes, uploaded at boot
and identical to the copy in the ELF at 0x3BF698); MSCAL entry points used: 0x80, 0xA00, 0x700, 0x480, 0x680.
So the data VU1 builds or receives (VIF UNPACK, TOPS/ITOP double buffering, or the VU1 program's own computation)
is wrong for the 3D path. Narrowed down [F]: the packet VU1 kicks at VU address 0x1E00 starts with zero qwords
(no GIFtag was ever written there) and runs into vertex data; no VIF UNPACK or MPG is cut at a buffer end
(`PS2X_VIF_TRACE_UNPACK`, `PS2X_VIF_TRACE_MPG`). Next: instruction-level comparison of the VU1 program at the kick
sites (pc 0x2E40, 0x2AB8, 0x2208, 0x1ED8) — which VI register gives the kick address, and which SQ/ISW should have
written the GIFtag there. A reference trace (PCSX2) would make this far quicker.

Further facts from the full-speed runs (scene 9 is now reached in ~150 s with `recomp/harness/pad/mc_to_match.txt`):
- The VU1 program is the same 15,816-byte set and is **re-uploaded every frame** (code generation +8 per frame);
  in-match entry points are MSCAL 0x80, 0xA00, 0x680 (code words `40000029 000002ff` etc. = branch + NOP).
- In-match VIF1 streams (`PS2X_VIF_TRACE_UNPACK=1` lists each distinct UNPACK once): per object, V4-16/V2-16 headers
  at TOPS+0x00/0x20, vertex streams with STCYCL CL=4 WL=1 (positions V3-32 at +0x40, normals V3-16 at +0x50,
  UVs V2-16 at +0x70, masked S-16 at +0x40), then V4-32 templates written *absolutely* to 0x1E00 (1 qword) and
  0x3E00 (9 qwords) and to 0x1FD0/0x3FD0 (3 qwords). TOPS alternates 0x000/0x200 (double buffering works).
- So the GIFtag template IS uploaded to 0x1E00, yet the qword is zero when the VU kicks from there: either the VU1
  program (or a later write) clears it before the kick, or the kick happens before that frame's template upload.
  CL/WL addressing and the write mask in the UNPACK code look right on reading. Next: a per-instruction VU1 trace
  between MSCAL and the failing XGKICK (pc 0x2E40), with the VI register that holds the kick address.

**Memory card backed by `mc0/`: WORKS, saves persist [F].** Save path: Save on the "Option File has not been
loaded" dialog → "Enter user name" → on-screen keyboard (`ime.ovl`, now linked) → "Saving option file…" →
"Finished saving option file." (`work/frames_mc3/`). The card holds `mc0/BESLES-54203PES6OPT/` (option file
1,191,936 bytes, `icon.sys`, `icon_view`). Next boot: "Loading option file…" → "Option file loaded."
(`work/frames_mc4/`). The folder is chosen with `PS2X_MC_ROOT` (new; `recomp/run_headless.sh` sets it to the project's
`mc0/`, card 2 = `mc1/`); without it the runtime used `mc0/` next to the ELF (`work/boot/mc0`). `mc0/` and `mc1/` are
now in `.gitignore` (game saves, never committed). Details of the earlier step:

**Memory card bound [F].** The game's libmc (Sony, talks to MCSERV over RPC
0x80000400) is now bound to the runtime's libmc, which keeps the card as files in the host folder `mc0/` (`mc1/`
for slot 2). Functions identified by the RPC command they send (`sdk_extra_bindings.txt`). Result: the card is found
(8 MB free, formatted), the "not found / Retry" dialogs are gone, and the game shows "Checking memory card (PS2)…" then
"The Option File has not been loaded … Save / Cancel" (`work/frames_mc1/`, `work/frames_mc2/`). Choosing Save leads
to "Enter user name", which uses `ime.ovl` (on-screen keyboard); that image was excluded with the network group, so
it is now built too (`recomp/regen_full.sh`). Note the boot script changes with a card present:
`recomp/harness/pad/mc_probe.txt` (Cancel) / `mc_save.txt` (Save).

**Speed: full PAL speed in boot and menus [F].** Measured from frame timestamps (`work/frames_sp*/`):
~30 vblanks per host second before, **50.0 after** (PAL rate). Changes:
1. *PAL vblank rate.* The scheduler paced vblanks at 60 Hz; PES6 sets the GS to PAL. `PS2X_VBLANK_HZ` (new;
   `run_headless.sh` sets 50). At 60 Hz every vblank-driven clock in the game ran 20% fast.
2. *Real-time catch-up* (`PS2X_REALTIME`, on in `run_headless.sh`). Guest time advanced 8 cycles per dispatched
   function, so the game's busy-wait for the next vblank needed ~700k dispatches per PAL frame (> 20 ms on the host):
   ~30 vblanks/s whatever was on screen. Now, when the host clock has passed the next scheduled event, guest time
   jumps to it (checked every 1024 checkpoints). Same screens reached; with the option file on the card the boot
   goes straight to the title and the main menu is up at vblank ~2250 (45 s).
3. *GS texture cache* 16 pages instead of one (each miss copied 8 KB), and bilinear sampling exactly on a texel
   centre returns the point sample (bit-identical, checked by comparing frames). These cut GS time but were not the
   limit in the menus. The software GS (single thread) is the next limit for heavy 3D.

### Session 5 (VU1 instruction-level trace; no match frame yet)

New switches (patch): `PS2X_VU1_TRACE=1` keeps the last 8,192 VU1 instruction pairs (pc, raw words, VI registers,
VF results, Q) of the running microprogram and of the previous one, and dumps both at the first failed XGKICK;
`PS2X_VU1_WATCH=<hex byte address>` logs every change of that VU1 data qword; `PS2X_VIF_TRACE_ITOP=1` logs ITOP and
MSCAL (with TOP/ITOP) in order; `PS2X_VIF_TRACE_UNPACK=1` also prints the data of the template UNPACKs and the result
of masked UNPACKs.

Facts [F]:
- Per object the EE sends: UNPACK of **zeros** (1 qword) to 0x1E00, UNPACK of a 9-qword GS template (GIFtag NLOOP=4
  EOP, A+D) to 0x3E00, then `ITOP 0x1E0` → MSCAL 0x80, `ITOP 0x3E0` → MSCAL 0xA00/0x680. TOPS alternates 0x000/0x200.
- Program at 0x80 (ITOP 0x1E0): `XITOP vi13` → 0x1E0, `LQ vf1, 0(vi13)` reads the zeroed qword at 0x1E00 as a flag,
  then pre-processes the input lists (ILW/ISW over TOP+0x40…) and ends with the E bit at 0x1F0. It writes nothing
  to 0x1E00–0x1E8F.
- Program at 0xA00 (ITOP 0x3E0): `XITOP vi12` → 0x3E0, builds output with SQ/ISW at vi12+0x208… (= 0x1E80…, the
  address wraps at 16 KB), `IADDIU vi12, vi12, 0x200`, `XGKICK vi12` → **0x1E00**, whose first qwords are the zeros
  the EE wrote → the GIF parser walks into vertex data. Address wrap, CL/WL, write masks, MPG/UNPACK completeness
  all check out.
- Other failures (timing-dependent with real-time pacing) show the clip routine (pc 0x3720–0x3828, SQD loops) writing
  ±FLT_MAX vertices through wrapping pointers, and Q = FLT_MAX at program start (a division by zero in the previous
  program), i.e. the transformed vertices are already wrong before clipping.

Open question [?]: with this VIF sequence the second program's packet must start at 0x1E00 (ITOP 0x3E0 + 0x200,
wrapped), yet the EE clears that qword. Either the zero qword is a valid empty GIFtag on hardware and the real
GIFtag is written further in by the VU program (our run writes floats there instead → upstream float/transform
error, consistent with Q = FLT_MAX and the ±FLT_MAX vertices), or XITOP/ITOP latching differs from hardware. Next:
compare the transform section of program 0xA00 instruction by instruction (MULA/MADD/ITOF/DIV/ERSQRT results vs
inputs in the trace) to find the first wrong VF value; a PCSX2 VU1 reference trace would settle it quickly.

Checked afterwards [F]: the transform looks sane in the trace. The view-projection rows loaded by program 0x80 are
(0.707, 0.707, -0.0123, -0.0123), (0, 0.0175, 0.9998, 0.9998), (0.707, -0.707, 0.0123, 0.0123),
(104.0, -3603.3, 1047.6, 1047.6): a normal perspective matrix (w column = z column). Values that looked like NaN are
FTOI4 results (GS 12.4 fixed-point integers seen as floats). Negative Q (e.g. -81) = vertices behind the camera,
which then go through the clipper (that is where the ±FLT_MAX values come from). So no single wrong VU instruction
was found yet; the open point is still why the packet that program 0xA00 kicks from 0x1E00 has no GIFtag (the EE
zeroes 0x1E00 and the program writes from +0x80).

### Session 6: first in-match frames (from the draw buffer)

**First in-match frames [F]** — taken straight from the buffer the match renders into, with the new
`PS2X_HEADLESS_DRAWBUF=<fbp hex>,<fbw>,<psm hex>,<w>,<h>` (here `0,8,0,512,448`): `work/frames_g4/draw_007371.png`
(stadium caption "Amerigo Atlantis"), `draw_007973.png` (the pitch's grass texture), `draw_009179.png`,
`draw_009633.png` ("Exhibition / Austria – Austria" caption over the scene). Also two displayed frames with full-screen
effect quads: `work/frames_g3/frame_008826.png`, `frame_009026.png`.

What the traces show [F]:
- `PS2X_GS_FBSTATS=1` (new; prints primitive counts per framebuffer every 200,000 primitives): in the match the game
  draws ~167k textured triangle strips into FBP 0 (PSMCT32, 512 wide) and copies to the displayed buffer FBP 0x80
  (PSMCT16S) with ~10k textured sprites. The displayed buffer stays black in most captured frames, so the copy pass
  (sprites sampling FBP 0, or the 32→16-bit format path) is the next thing to check.
- **One triangle of each quad is missing** (diagonal cut) in every in-match capture, also for the 2D captions; the
  menus' quads are fine. Not the triangle rasteriser's edge test and not ADC decoding (bit 47 of the high word is
  honoured). Candidates: Z test on the second triangle, or a vertex dropped by VU1 clipping/strip restart.
- Candidate 1 from the coordinator checked: both the XGKICK parser and the GS GIF parser already treat a GIFtag with
  NLOOP=0, EOP=0 as empty and read the next quadword as a new tag. The UNPACK to 0x1E00 is absolute (FLG/+TOPS bit
  clear) and exactly one quadword. Most XGKICKs in the match are valid (packets at 0x3E10, 0x3F00, 0x1F00 alternate
  with the double buffer); only a minority fail (12 in a 150 s run), so VU1 is largely working and the remaining
  failures (kick from ITOP+0x200 when ITOP=0x3E0) are not what keeps the screen black.
- `PS2X_VU1_KICKDUMP=1` (new) dumps VU1 memory at kicks of the 0xA00 program.

### Session 7: the "missing half" was a capture race; captions render fully

- **Not a rasteriser bug [F].** `PS2X_GS_TRACE_TRI=1` (new) logs large triangles with vertices, colours, STQ/UV,
  TEST/ZBUF and per-pixel outcomes: both triangles of every in-match quad are rasterised (one with positive, one
  with negative area), every inside pixel passes alpha/destination-alpha/Z tests and is written, and both have the
  same attributes. The diagonal cut came from `PS2X_HEADLESS_DRAWBUF`/the presentation capture reading VRAM from the
  host thread while the game thread was still drawing.
- **Race-free snapshots [F].** `PS2X_GS_SNAP=<dir>,<display fbp hex>,<source fbp hex>,<source fbw>,<every>` (new)
  saves, from inside the GS, the finished frame (FBP 0, when the copy to the display buffer starts) and the display
  buffer (FBP 0x80, PSMCT16S, when the copy ends). In-match frames, complete: `work/snap1/snap_02161.png`
  ("Exhibition / Austria – Austria"), `work/snap1/snap_01961.png` ("Rotterdam Stadion" stadium caption and
  "Comments: Christian Jeanpierre" commentator caption). The display copy is correct: `work/snap2/disp_02161.png`
  equals `work/snap2/snap_02161.png`.
- **Remaining wall (solved in session 11):** the 3D scene (pitch, stands, players) is not in the finished frames; only the 2D captions are.
  ~167k textured strips go to FBP 0 per 200k primitives, so 3D is being submitted, but it does not survive to the
  end of the frame (overdrawn, Z-rejected against a 16-bit Z buffer, or degenerate from the VU1 output). Next: trace
  the 3D strips specifically (the small ones; the trace above only logs triangles with area > 20k px²), and check
  the Z buffer clear and depth range used by the 3D pass.
- Presentation capture (`PS2X_HEADLESS_FRAME_DIR`) should be taken on the game thread (at the GS display switch) to
  avoid the race; not done yet.

### Session 8: the 3D pass is not blacked out later; its vertices are garbage from the start

- **Longer run past the entrance [F].** `recomp/harness/pad/mc_to_kickoff.txt` (new: `mc_to_match` plus CROSS every
  200 vblanks from 6,150 to 14,000) reaches vblank 13,958 in 300 s with game.ovl and enter.ovl loaded. Snapshots
  (`work/snap3`, `work/snap4`, every 60/100 display copies) show captions, then black frames; never pitch or players.
  Only ~2,900 display copies happen in ~14,000 vblanks, i.e. in-match frames are far slower than real time.
- **No late fade or clear [F].** `PS2X_GS_PASSLOG=<every>` (new) logs, for every N-th frame, each primitive to FBP 0
  that covers ≥ 1/8 of the screen, with ALPHA/TEST/FBMSK/ZBUF/TEX0 and the FBP 0 mean brightness *before* it. In
  the in-match frame 2800 (6,365 primitives to FBP 0, 398 "big") the brightness is 0.0 before every big primitive
  and at the end: nothing is drawn and then lost; nothing visible is drawn at all.
- **Z is not the cause [F].** The 3D pass uses TEST=0x3000d, i.e. ZTE=1, ZTST=ALWAYS (the 0x5000d GEQUAL pass is
  the 2D caption layer, z=2795, all pixels pass). ZBUF zbp=0xc0, PSMZ16S, ZMSK=0. Still fixed on the way: Z is now
  clamped to the Z format's maximum (0xFFFF for Z16/Z16S, 0xFFFFFF for Z24) before the test and the write, as on
  the GS; before, a Z16 buffer kept the wrapped low 16 bits while the test used the full value.
- **The real wall [F]: the 3D vertices are saturated.** The big 3D strips have X at exactly 0 or 4095 (the
  12.4 fixed-point extremes), Z at exactly 0xFFFFFF or 0..128, and vertex colour 0,0,0,0 (with TFX=MODULATE, so
  black even where they land). That is the signature of FTOI4/FTOI0 on huge or infinite floats (saturating to
  0x7FFFFFFF / 0x80000000), so the VU1 transform is producing inf/huge values: a zero divisor (Q), an unloaded or
  mis-unpacked matrix in VU1 data memory, or a VU1 instruction that mishandles a value [I]. This fits the earlier
  observation that some XGKICKs fail. Next: `PS2X_VU1_TRACE` on one in-match 3D program, find the first VF register
  that becomes inf/huge, and check where its inputs come from (UNPACK with STROW/STCOL/mask, the matrix upload,
  DIV/RSQRT and Q).
- Movies: still skipped (`PES6_PLAY_MOVIES=1` plays them).

### Session 9: where the first FLT_MAX comes from

- **The VU interpreter's float rules check out [F].**
  - Results that overflow are clamped to ±FLT_MAX (`normalizeResult`), and inf/NaN inputs are treated as ±FLT_MAX
    (`normalizeOperand`).
  - FTOI0/4/12 saturate to INT32_MAX/MIN.
  - DIV by zero gives ±FLT_MAX and sets D/I.
  - So no inf/NaN can come out of the interpreter. The saturated GS vertices (session 8) are FLT_MAX values,
    produced by the game's own code from bad inputs.
- **New switch:** `PS2X_VU1_TRACE_HUGE=<skip>` (with `PS2X_VU1_TRACE=1`). After `<skip>` program starts, it dumps
  the last 300 instruction pairs and all VF registers the first time (up to 3) a VF result reaches |v| ≥ 1e30.
  `recomp/run_headless.sh` now rebuilds `ps2_runtime` before the harness.
- **Chain of events [F] (runs s_14, s_15, in-match program at 0x140):**
  1. **Clip routine.** The first FLT_MAX comes from the clip routine (pc 0x3948–0x3a38).
     - `LQ vf16, 7(vi3)` with vi3=0xd92 reads qword 0x199 (the address wraps), which is all zeros.
     - `DIV Q, vf0.w, vf16.z` then divides by 0, so Q=FLT_MAX, and the vertex built from Q is ±FLT_MAX.
  2. **Clip output overwrites a pointer table.** The clip routine's output reaches VU1 qword 0x17f.
     - `PS2X_VU1_WATCH=17f0` shows pc 0x3758 writing `7f7fffff ff7fffff 7f7fffff …` and zeros there.
     - That same qword holds an entry of a pointer table at 0x17c–0x17f. The EE/VIF writes it with x=0x8134, and
       programs 0x0858/0x0ba0/0x1190 only update its z lane.
  3. **The next program reads the bad pointer.** Program 0x140's loop (pc 0x2ba0–0x2e20, `IBNE vi2, vi3`, vi2
     incremented first) reads the entry with `ILW.x vi4, 0(vi2)`. For vi2=0x17f it gets 0 instead of 0x8134.
     `LQ vf7, 0(vi4)` then reads the integer header at qword 0 (1, 0, 4, 344), and `DIV Q, vf0.w, vf7.z` divides by
     a denormal, i.e. 0.
  4. **Q leaks into the next program.** Q=FLT_MAX carries into the next program start. At 0x28e0–0x28e8 an upper
     op uses Q before the new DIV is ready. These values end up in the GS packets as saturated X/Z, and in the
     GIFtag area: a bad tag at 0x1e00 contains `7f7fffff`.
- **So the root is the clip routine's input [I]:**
  - either the clip working buffer (around qword 0x18a–0x199 after wrapping) should have been filled first, by an
    UNPACK or an earlier program;
  - or the clip routine should not have been entered for this primitive, because the CLIP flag judgement differs
    (CLIP/FCAND/FCOR with the 3-deep flag history and its timing);
  - or a pointer it uses (vi5/vi12 = 0x58a/0xd8a, i.e. qword 0x18a) is wrong.
- **Next:**
  1. Watch qwords 0x18a–0x199 together with the UNPACK destinations (the UNPACK trace only prints the first few
     today; make it windowed).
  2. Compare the CLIP flag pipeline against the VU spec: the CLIP result becomes visible to FCAND 4 cycles later,
     and FCAND/FCOR read the 24-bit history.
  3. A PCSX2 VU1 dump at the same point would settle it.

### Session 10: VU timing hazards audited; none explains the zero input

How the interpreter models each hazard (`ps2_vu1_core.cpp`), and whether the failing paths depend on it:

- **(a) CLIP → FCAND/FCOR/FCGET [F].** CLIP results go through the flag pipeline with `kFmacLatency` = 4.
  - A pipeline entry commits when `readyCycle <= m_cycle`, and the time is advanced one cycle at a time, so entries
    commit in issue order.
  - Flag reads do not stall, so they see the old flags until then, as on hardware.
  - The clipper's decision: two CLIPs at 0x36b0/0x36b8, then `FCGET vi1` at 0x36d8 (5 and 4 cycles later), so both
    results are visible, as on hardware.
  - The vertex being clipped is `vf15 = 0` (loaded by `LQI vf15, (vi5)` from a zero qword). CLIP of (0,0,0,0) sets
    no flags whatever the latency, so the clip decision is not the cause.
- **(b) MAC/status reads (FSAND/FMAND…) [F].** These flags take the same 4-cycle path. The order and sticky handling
  look right (current Z/S/U/O at bits 0–3, sticky bits at 6–11; DIV sets D/I).
  - Program 0x140's `FSAND vi1, 0x2` at 0x2c80 reads the sign flag; the input data is the problem, not the flag
    timing.
- **(c) VI branch hazard [F].** It is implemented: `readBranchVi` returns the old value when the instruction just
  before the branch wrote that VI (IADDIU/ISUBIU/IADD…/ILW-class set `delaysNextBranchRead`).
  - Program 0x140's loop: `IADDI vi2` at 0x2ba0, `IBNE vi2, vi3` at 0x2e20, far apart, so not affected.
  - Clipper: the `IAND vi4` → `IBEQ vi4` and `IAND vi1` → `IBNE vi1` pairs are 2 instructions apart, so not
    affected either.
- **(d) ILW/ISW to a VI used next [F].** ILW is modelled as a 4-cycle VI write with an interlock (stall), so the
  next reader gets the new value. That only changes timing, not values.
  - In 0x140, the `ILW.x vi4, 0(vi2)` at 0x2cc8 is used 19 pairs later.
- **(e) Q from DIV [F].** Q is written 7 cycles after DIV (13 for RSQRT). Reads in between see the old Q; WAITQ
  stalls until it is written.
  - The stale-Q case (an upper op at 0x28e8 right after `DIV` at 0x28e0) reads the previous program's FLT_MAX. It
    would do the same on hardware: it is a consequence, not a cause.

**So timing is not the root cause.** The clipper (entry 0x3600, a Sutherland–Hodgman loop over planes with
`LQI (vi5)`) is handed an input polygon of zeros at qwords 0x18a–0x199 (vi5 = 0x593…, the address wraps).

- `PS2X_VU1_WATCH=1930` (run s_16) shows the only writers of qword 0x193:
  - pc 0x0d58, which stores a z-lane counter 0x594, 0x994, 0xd94, … (+0x400 per program run);
  - pc 0x32d8, which stores zeros.
- No transformed vertex is ever written there. So either the caller passes the wrong buffer pointer (vi5/vi12 =
  0x58a), or the transform stage writes the clip-space vertices somewhere else.
- The +0x400 per run counter is a register that persists across MSCALs; it is harmless only because addresses wrap
  at 16 KB.

**New tool:** `tools/vudis.py <vu1code.bin> <start> <end>` disassembles the VU lower ops (integer, branch,
load/store, flag ops, DIV, XGKICK). Use it with `PS2X_HEADLESS_RAMDUMP=<path>`, which also writes `<path>.vu1code`
and `.vu1data`. An in-match dump is in `work/runs/s_17.ram*`.

**Next:**
1. Find who sets vi5 before the clipper is entered: program 0x140 starts at 0x2ab8, sets vi1 = 0x7a6 and does
   `JALR vi1`, i.e. dispatches through a table.
2. Check that pointer against the VIF TOPS double buffer: TOPS alternates 0x000/0x200, and the `+TOPS` UNPACKs land
   relative to it.
3. A mismatch between the TOPS the EE expects and the one the VU reads (XTOP) would hand the clipper the other,
   empty buffer.

**VIF double buffer checked [F].**
- OFFSET sets DBF=0 and TOPS=BASE; MSCAL/MSCNT latch TOP=TOPS and then toggle (TOPS = BASE+OFFSET or BASE). This
  matches the hardware rules.

**New finding: the VU1 cycle budget cuts programs [F].**
- The runtime calls `execute`/`resume` with a fixed 65,536-cycle budget per MSCAL/MSCNT.
- Programs that run longer stop mid-way. Nothing continues them until the next VIF code arrives:
  - an MSCAL then abandons the unfinished program;
  - an MSCNT resumes it with the new TOP/ITOP.
- On hardware the VIF waits for VU1 to finish, so this is a real divergence.
- In-match, `[VU1 budget]` (new log) counts over-budget runs: 53 after ~200 s (s_19), 1,138 after 300 s (s_18).
- The game mostly uses MSCNT: only about a dozen MSCAL program starts in a whole run, against tens of thousands of
  continuations.

**Not on by default.** `PS2X_VU1_RUN_TO_END=1` (new) runs every program to its E bit, with a 4M-cycle safety cap.
- With it on, some runs still never end. They are the ones aborted by a bad-GIFtag XGKICK (the `0xFFFFFFFB`
  "reserved" stop at pc 0x2b10/0x2e28/0x2aa0/0x2e40/0x2b30), plus a few that loop (e.g. pc 0x1bc0).
- Guest speed then drops a lot, so the default stays as before until those are understood.

**Next (in order):**
1. With `PS2X_VU1_RUN_TO_END=1`, trace the first over-budget run before any XGKICK failure: what it loops on, and
   whether it finishes when given more cycles.
2. Then check whether the clipper's zero input goes away once no program is cut off.

### Session 11: the pitch renders (JR/JALR hazard fix)

- **Bad XGKICK no longer aborts the program [F].** As on hardware, the VU keeps running. A packet with an
  impossible GIFtag is dropped, and `[VU1 xgkick] dropped bad packets: N` is logged at powers of two.
  `PS2X_VU1_XGKICK_ABORT=1` restores the old stop.
- **The VIF side in run-to-end mode needs no change [F].** MSCAL/MSCALF/MSCNT call the VU1 interpreter
  synchronously from the VIF stream, so with `PS2X_VU1_RUN_TO_END=1` the VIF already waits for the program's end.
  FLUSH/FLUSHE/FLUSHA find VU1 idle, and XGKICK packets have already reached the GS.
- **The cut-off is not the root cause [F].** With run-to-end on, the first dropped packet (pc 0x2e40) comes before
  the first over-budget run. The long runs (0.7M and 3.7M cycles) are loops whose counters run to 0xFFFF on
  garbage, i.e. a consequence.
- **Root cause found [F]: the VI branch hazard was also applied to JR/JALR.**
  - Program 0x140 starts at 0x2ab8 with `IADDIU vi1, vi0, 0x7a6` followed by `JALR vi1`. Since the instruction just
    before had written vi1, `readBranchVi` returned vi1's *old* value: 0x4578, left over from the previous program.
  - So JALR jumped to 0x2bc0 (0x4578×8 masked) instead of 0x3d30. It skipped the routine that loads vi2/vi3/vi6
    from the batch header, so the loop ran from 4 to 4 (wrapping), with vi6 = 0x30c7 (stale).
  - The rest followed from that: reads of integer data as floats, DIV by a denormal, FLT_MAX vertices, the
    clipper's zero input, the overwritten pointer table, and the bad GIFtags.
  - The game's own code only makes sense if JALR sees the new value. JR/JALR now read the current VI; conditional
    branches keep the stale-value rule. `PS2X_VU1_JR_HAZARD=1` restores the old behaviour.
- **Result (run s_22, run-to-end on).** The in-match frames show the pitch: grass texture, white lines, the edge
  of the stands, the HUD ("1st 00:00", score 0–0 with flags) and the radar with the players' dots
  (`work/snap7/snap_05401.png` … `snap_06401.png`).
  - About 6,400 displayed frames in 14,000 vblanks, against ~2,900 before.
  - Bad GIFtags dropped from thousands to 5, all at VU addr 0x3f10 (pc 0x1f58/0x2270/0x2528/0x2860/0x2b20).
  - The same run with the old 65,536-cycle cut (s_23) also shows the pitch, with no over-budget runs at all. So the
    JALR fix alone is enough. Run-to-end is now the default anyway, because it matches hardware;
    `PS2X_VU1_BUDGET_CUT=1` brings back the cut.
  - The players themselves are not visible yet. The small dots on the pitch may be the radar or tiny models; not
    checked. Those 5 packets, from a different set of programs (probably the
    skinned player models), are the next suspect.

### Session 12: the 5 remaining bad packets; players still not visible

- **The conditional-branch stale rule is not involved [F].**
  - `PS2X_VU1_TRACE_HAZARD=1` (new) logs every conditional branch that reads a stale VI value different from the
    current one. Over a full in-match run (s_27) it logged **none**.
  - In the in-match microcode, the only conditional branches placed right after a write to their VI are the clip
    idiom `FCAND/FCOR vi1, mask ; IBNE vi1, vi0`. FC* ops do not arm the stale rule, so the branch sees the new vi1,
    as the idiom needs.
  - `PS2X_VU1_NO_BRANCH_HAZARD=1` (new, experiment) turns the rule off entirely. One run (s_26) had 0 bad packets,
    but the repeat (s_28) had the usual 5, so that was timing variance. Real-time pacing makes runs not exactly
    repeatable.
- **What the 5 bad packets are [F].** They are always at VU addr 0x3f10, from program 0xd0 and its siblings.
  - The program's entry (MSCAL 0xd0) does `XITOP vi12` (0x3e0), then `IADDI vi1, vi12, 1 ; XGKICK vi1`, i.e. it
    kicks the EE's GS template at ITOP+1. Then it alternates output buffers with `vi12 = 0x1f0 / += 0x200`.
  - After the E bit at 0x1ee0, an MSCNT continues at 0x1ef0 with the same sequence but *without* XITOP. vi12 is still
    the output pointer (0x2bf0 → 0x3f0), so it kicks 0x3f1, which holds vertex data written by pc 0x2bb0.
  - Either the VIF stream at that point should be an MSCAL (re-entering with XITOP), or something before the E bit
    should reset vi12 [?].
  - It happens only 5 times per run, at the start of the match, so it is probably not why the players are missing.
- **Frames [F].** The pitch, lines, HUD and radar render steadily. Some frames are black (fades/cuts) and the grass
  brightness varies.
  - The white dots with dark rings on the pitch may be players, the ball or shadows seen from far away, or radar
    markers; not determined.
  - No player meshes are visible. The camera seems very close to the turf, so it may simply be the pre-kick-off
    camera.
- **Next:**
  1. Find where player models are drawn: GS primitive stats by texture (TBP) during the match, and whether any
     skinned-model VU program runs at all (count MSCAL/MSCNT per program).
  2. Bone palette: watch the UNPACKs that carry matrices for those programs.
  3. Check the camera: let the match run past kick-off with pad input and see whether the view changes.

### Session 13: players are culled, because almost everything is outside the view

New diagnostic switches (patch):

| Switch | What it prints |
|---|---|
| `PS2X_VU1_PROGSTATS=<n>` | VU1 runs per entry point and kind (MSCAL/MSCNT), every n runs |
| `PS2X_GS_PASSLOG` (extended) | per frame, primitives to FBP 0 by (texture TBP, prim type): count, tiny (< 4 px²), area, bbox |
| `PS2X_GS_KICKSTATS=1` | vertex kicks that draw vs ADC (no-draw) kicks, by primitive type |
| `PS2X_VU1_TRACE_CLIP=<skip>,<count>` | a running histogram of the CLIP planes hit, plus individual CLIP inputs/flags |

Findings [F]:
- **Every program is entered by MSCAL; no MSCNT in-match.**
  - Entries 0x10, 0x70, 0xd0, 0xe0, 0x130, 0x140, 0x150. 0x130 and 0x150 always run in pairs; 0x150 is a skinning
    program (it loads 4 bone-matrix rows `LQ vf24..27, 0..3(vi8)`, with vi8 taken from the batch header).
  - So skinned models *are* sent and processed. The 0x1ef0 continuation from session 12 is rare. On hardware MSCNT
    latches TOP/ITOP and toggles DBF exactly like MSCAL, which is what we do; it does not touch VU registers.
- **Very little is drawn.** Each in-match frame has only ~150–250 primitives to FBP 0, almost all large pitch
  strips.
  - Per texture: grass/line textures 0x2000–0x2220, 0x2b20/0x2c40, 0x3b60/0x3ba0 (58+52 small strips), and the HUD.
  - None of them is "tiny" (degenerate): no collapsed player meshes, so "bone matrices zero → a dot" is ruled out.
- **95% of triangle-strip vertices are kicked with ADC set** (no-draw): about 1.87M no-draw against about 90k
  drawing kicks per 2M kicks.
  - The programs set ADC from `FCAND vi1, 0x3ffff` (any of the last 3 CLIP judgements), so these are culled
    triangles.
- **The culling is correct for the coordinates the programs compute.** 97–99% of all CLIPs report a plane hit,
  spread over ±x, ±y and −z.
  - Program 0x140 clip-space samples: x ≈ −10,000…−37,000 and y ≈ ±15,000, with w ≈ 1,100–1,200, i.e. 10–30× outside
    the frustum. Program 0xd0's are 1.5–2.5× outside.
  - The CLIP arithmetic itself checks out: |x| > |w| per plane, history shifted by 6 bits.
- **Conclusion: the camera is wrong, not the VU.**
  - The view-projection rows (session 5): (0.707, 0.707, −0.012, −0.012), (0, 0.017, 0.9998, 0.9998),
    (0.707, −0.707, 0.012, 0.012), (104, −3603, 1048, 1048). That is a camera looking almost straight down, rotated
    45°, about 1,050 units above the pitch.
  - That matches the frames: grass filling the screen, thick diagonal pitch lines, no stands. Players and the
    stadium fall outside such a view (or are only a few pixels wide), so they are culled.
  - A broadcast camera would look across the pitch. The EE computes this matrix, so the suspects are EE-side: COP2
    macro-mode (VU0) ops or FPU ops in the camera code (trig/sqrt/div, `VMULA/VMADD`, `VDIV/VSQRT/VRSQRT`), or a
    camera mode/state that never advances.

**Next:**
1. Find the EE code that builds the camera matrix: watch the VU1 upload of the 4 rows at VU1 qwords 0x1ec–0x1ef (the
   `LQ vf6..9, 492..495(vi0)` in program 0x150) back to its EE source address, then to the function that writes it.
2. Check that function's COP2/FPU instructions against the recompiler's implementation (rounding, clamping,
   operand order, ACC handling).
3. Let the match run past kick-off with pad input, to see whether the camera ever moves.

### Session 14: camera matrix traced; two EE-side bugs fixed (VCALLMSR, CVT.W.S)

- **Where the matrix comes from [F].**
  - New switch `PS2X_VIF_WATCH_QW=<qword>[,<max>]` logs every VIF1 UNPACK that covers a VU1 qword: the source
    words, where the source lies (RDRAM/SPR/other), and the qwords as floats.
  - The 4 rows program 0x150 reads (0x1ec–0x1ef) come from a V4-32 UNPACK of 4 qwords per batch (plus a 13-qword
    block at 0x1e0, and a 3-qword one at 0x1ed). The source buffer is neither RDRAM nor scratchpad, i.e. a copy
    made by the DMA path.
  - The same view matrix sits in RDRAM in the DMA packet area (0x43ca00, 0x43ca40, …; 8+ copies per frame):
    rows (0.707, −0.707, 0.0123), (0, 0.0175, 0.9998), (−0.707, −0.707, 0.0123), translation (−2980, 417, 1153).
  - **Reading [I]:** the depth axis is (0.0123, 0.9998, 0.0123), i.e. the camera looks straight along world Y
    (vertical), and the horizontal axes are at exactly 45°. That is what a look-at gives when the eye is directly
    above the target: the horizontal eye offset is zero, so the yaw falls back to a degenerate 45°. So the bad input
    is the camera position math (trig/sqrt of the camera pitch/distance) on the EE, not the matrix multiply.
- **Fixed: VCALLMSR read the wrong register [F].**
  - The recompiler translated `VCALLMSR $vi27` as `ctx->vi[27] & 0x1FF`. `vi[]` has 16 entries, so this read past
    the array instead of reading CMSAR0.
  - It is used by the game's VU0 micro-call helper at 0x102788 (`ctc2 $a0, $vi27 ; vcallmsr`).
  - Fixed in `vu_translation_helpers.cpp` (now uses `ctx->vu0_cmsar0`). The one generated site in
    `work/gen/main/src/main_chunk_00040.cpp` was patched in place; the ps2xRecomp binary still has to be rebuilt
    before the next regeneration (`ninja -C work/ps2recomp-build`).
  - VU0 microcode itself runs through the same interpreter as VU1 (`executeVU0Microprogram`), and since session 11
    without the cycle cut-off.
- **Fixed: CVT.W.S rounded to nearest [F].**
  - `FPU_CVT_W_S` was `nearbyintf` (round to nearest even). The EE truncates toward zero and saturates
    (PCSX2: exponent above 0x9D gives 0x7FFFFFFF or 0x80000000).
  - That moves table indices and sin/cos quadrant selection by one whenever the fraction is ≥ 0.5.
  - Fixed in `ps2_runtime_macros.h` (`ps2_cvt_w_s`); the harness was fully rebuilt.
- **Result (run s_38) [F]:** the in-match view changed. A slanted band of grass, with a dark textured area (probably
  stands) top left, black bottom right, HUD and radar, and two small blue markers.
  - The frames from about display copy 6,900 on are identical (the game may be waiting, e.g. on the kick-off
    input).
  - At one point drawing vertex kicks rose to 280k per 2M kicks (from about 90k), then fell back.
  - Players are still not visible; the camera still looks wrong.
- **Checked, look right [F]:**
  - VU0 macro ops VMULA/VMADDA/VMSUBA with broadcast (field select, dest-mask lane order);
  - FPU MADD/MSUB/ADDA/MULA use the ACC as on the EE;
  - RSQRT.S is fs/sqrt(ft);
  - DIV.S by zero gives ±max.
- **Not checked yet:** the EE camera code itself; whether the FPU add/mul honour the EE's round-toward-zero and
  clamping (`ps2_fadd/ps2_fmul`); C.LT/C.LE mapping (0x34/0x36 are decoded as C.OLT/C.OLE, which is equivalent
  without NaNs); QMFC2/QMTC2 interlock; CFC2/CTC2 of Q/R/I.
- **Next:**
  1. Find the camera-update function: search RAM for the eye/target vectors (eye ≈ −Rᵀ·t from the matrix above),
     then the code that writes them.
  2. Trace its float inputs (FPU registers) per instruction for one frame, looking for the first value that is
     zero or wrong (sin/cos/atan2/sqrt).
  3. Pad input past kick-off once the camera is sane.

### Session 15: camera traced to its struct; MMI exchange ops fixed

- **Pad past kick-off [F]:** `recomp/harness/pad/mc_kickoff_start.txt` (new) is the usual route, then CROSS until
  vblank 9,000, START at 9,500 and 10,000, CIRCLE every 300 vblanks.
  - The in-match view now moves (run s_39, `work/snap12/`): the grass band scrolls, and a brown strip with white
    lines comes into view (probably the running track or the stands' edge).
  - Still seen from almost straight above; still no players.
- **Camera struct [F]:** in the s_39 RAM dump the camera's world-to-view matrix is at 0x3fb3b0:
  - right (−0.707, 0, 0.707), up (0.707, 0.01745, 0.707), forward (−0.0123, 0.9998, −0.0123), translation
    (−1515, −1160, 3816);
  - next to it, a projection matrix at 0x3fb330 (focal 5.586/7.448, i.e. a narrow broadcast-like field of view)
    and the screen constants (2048, 2048, 32768).
  - Eye = (1515, −1160, −3816). The height of 1,160 is identical in every run.
  - Forward is exactly 1° from vertical (0.01745 = sin 1°, 0.9998 = cos 1°) and the yaw is exactly 45°. Two "round"
    angles suggest a degenerate input: a clamped pitch, or a look-at whose target is right below the eye [I].
- **Writer [F]:** `PES6_RANGE_TRACE=100000-371000 PES6_WATCH_MEM=3fb3e0` (the watch now reports each distinct writer
  once) shows the struct is written by 0x103cd0.
  - That function is the libvu0 inverse-matrix routine: it transposes the 3×3 with PEXTLW/PEXTUW/PCPYLD/PCPYUD and
    computes −Rᵀt with VMULAx/VMADDAy/VMADDz.
  - I checked each of those instructions against the EE manual; they are correct. So the bad values are already in
    its input, the camera's world matrix.
  - Before the match it is called from the projection/camera setup around 0x142bxx (return address 0x142d34), which
    also builds the projection from FPU math (div.s/mul.s/cvt.s.w, constants at 0x40b0xx).
  - In-match (run s_41) the inverse is reached on two paths, with the next dispatches showing return addresses
    0x1cf0fc and 0x1d32ac: the game's camera code that builds the world matrix.
  - The entrance camera-path player is off at that point: the enable byte 0x3E9A1C = 0, 0x592754 = 0, and enter.ovl's
    0x92F0D0 = 0. So this is the match camera itself.
- **Fixed in the recompiler/runtime [F]:** MMI exchange/rotate/interleave ops did not match the EE manual (checked
  against PCSX2's semantics):
  - `PEXEW` (w2,w1,w0,w3), `PEXEH`, `PEXCW` (w0,w2,w1,w3), `PEXCH`, `PROT3W` (w1,w2,w0,w3; it rotated all four);
  - `PINTH` (rt low halfwords with rs *upper* halfwords), `PINTEH` (even halfwords), `PREVH` (reverses within each
    doubleword, not across the register).
  - Of these the game uses only PROT3W, once (0x12b58c, unpacking a float vector before mtc1). The generated line was
    patched in place; the others are fixed in the macros and the translator.
  - `PMADDW` is also wrong (32-bit products summed instead of 64-bit HI/LO results) but unused; noted, not fixed.
  - Still to rebuild before the next regeneration: ps2xRecomp (`ninja -C work/ps2recomp-build`).
- **Next:**
  1. Find the camera world matrix's source: the caller at 0x142bxx gets it from the camera object. Watch the eye
     position fields (−1160 is a good key: search for `0xc4910000` near the struct) to find who computes the eye.
     That will lead to the trig (newlib `__kernel_sinf/cosf` at 0x11C1B0/0x11B7F8, which use CVT.W.S, fixed in
     session 14) or to the entrance camera-path player (`Pes6CameraPath_Update` 0x203180, keyframed paths, enable
     byte 0x3E9A1C).
  2. Check whether the game is still in the entrance camera-path mode (0x3E9A1C set, 0x592754 = finished?) instead
     of the match camera; Cross/Start skips the entrance (flag 0x1000 in 0x92F0D0) per the decomp notes.

### Session 16: the match camera's pitch is clamped at −89°

The chain, from the GS back to the game camera [F]:

1. **0x3FB3B0, view matrix used for rendering.** Written by libvu0's inverse (0x103cd0), called from the
   camera-module recompute `func_0012A110`. That function runs whenever the dirty byte 0x3FB402 is set; it also
   builds the projection from tanf (0x11D550) and the FOV fields at 0x3FB0F0…0x3FB120.
2. **0x3FB230, input matrix of the recompute.** Set only through `func_0012A0D0(QMat*)`, which copies the matrix and
   sets the dirty byte.
   - The in-match callers (watch on 0x3fb260, run s_42) are the main camera, reached through `func_001A4150` called
     from 0x120e90, and a per-object path in `func_00191xxx`.
   - The per-object path translates by positions from a table at 0x397680 with y − 80; probably goal nets, shadows
     or the like.
3. **The main camera's state block at 0x520540–0x520630 (s_39 RAM dump):**
   - flags (1, 1, 0.03528, 1) at 0x520560;
   - near/far-like values (50, 16000, 1430) at 0x520570;
   - camera position (7577, −5800, 19080) twice at 0x520590/0x5205a0. That is 5× the eye derived from the view
     matrix (1515, −1160, 3816 with the z sign flipped), i.e. world units;
   - forward (0.0123, 0.9998, −0.0123) at 0x5205c0;
   - **angles (−1.553, 2.356, 0) at 0x5205d0**: pitch −1.553 rad = −89° (the clamp limit; 0.01745 = sin 1°) and yaw
     2.356 rad = 135°;
   - the matrix itself at 0x5205e0–0x520610.

**Conclusion [I]:** the camera code computes a pitch at or beyond −90° and clamps it to −89°. So its look-at target
is (nearly) straight below the camera position. The 45°/135° yaw is what atan2 gives on equal or degenerate
horizontal components.

Which input is wrong is still open:
- **(a) The camera target** (ball/player position), possibly zero or (x, ·, z) equal to the eye's. The eye is not
  above the origin (x = 7577, z = 19080 in world units), so "everything at (0,0,0)" alone does not explain it.
- **(b) The camera distance/height parameters**, e.g. a per-camera-type table, giving zero horizontal distance.
- **(c) The trig** used to place the camera.

The value 0.03528 at 0x520568 (2.0° if it is a FOV in radians) is suspicious too.

`func_001A4150` → `func_001A4210` reads parameters at offsets 0x60/0x68/0x6C of its first argument (FOV through
tanf, clamped at 200 = 0x43480000; a distance/height pair clamped to ≥ 1.0 and min-gap 100). Next: dump that
argument's struct in-match, and check where those parameters come from: an AFS file, or the option-file defaults
created fresh in `mc0/`.

### Session 17: the camera bug was SQRT.S; the stadium renders

- **Camera state [F].** `PES6_PROBE_EVERY=<n>` (new: every n-th call it prints f12/f13 and 32 floats behind
  a0–a3/t0) shows the main camera passes its matrix from 0x520430 to the setter 0x12A0D0 about every frame.
- **Where the pitch comes from [F].** A watch on the pitch at 0x5205d0 shows it is computed as exactly −π/2
  (0xbfc90fdb) by `func_001A3C90`/`func_001A4xxx` through atan2f (0x11D610 → 0x1193C0), then clamped to −89° by
  0x1a4c80.
- **The camera code [F]:**
  - forward = target (0x5205a0) − eye (0x520590);
  - length² by VU0 (`vmul/vaddy/vaddz`), then `sqrt.s $f3, $f1` (0x460100c4);
  - then forward /= length, and yaw/pitch through atan2.
  - The recompiler translated that `sqrt.s` as `f3 = sqrt(f0)`; f0 had just been set to 0 for the compare. So the
    length was 0, the normalised vector ±max, and the pitch −π/2.
- **Fix [F].** The EE's `SQRT.S fd, ft` reads **ft** (PCSX2: `Fd = sqrt(|Ft|)`); MIPS reads fs.
  - All 78 `sqrt.s` sites in `work/gen` are patched (they appeared in the disassembly as `c1 0x…04`, i.e. the
    disassembler didn't know the EE form either).
  - `fpu_translator.cpp` is fixed for the next regeneration.
- **Result (run s_46) [F]:** after rebuilding, the entrance shows the full stadium: stands with crowd, roof, lights,
  goal net, the stadium caption, the Exhibition card, the PES6 logo. Vertex kicks that draw rose from about 90k to
  about 700k per 2M.
  - Within 330 s the run got only to the entrance (≈2,500 display copies), so players at kick-off are not yet
    checked.
- **The night's hypotheses, settled:**
  - why target and eye (0x5205a0/0x520590) were identical in the RAM dump was not determined [?]. It may be a
    consequence of the broken normalisation; re-check with the fix in place;
  - no AFS/option-file parameter problem was involved: the pitch was wrong from the first frame of the menus on;
  - the cause was a single mistranslated instruction.

### Session 18: toward kick-off; speed is now the wall

- **Long runs [F].**
  - s_47 (900 s, `mc_kickoff_long.txt`: CROSS every 150 vblanks), s_49 (900 s) and s_50 (1,500 s, both with
    `PES6_SKIP_ENTRANCE=1`) all show the full front end and the match entrance in detail.
  - The front end: KONAMI/JFA logos, title, main menu, team select, strip selection, general settings.
  - The match entrance: a night fly-over of the city lights to the stadium ("Haze Hills"), then stands with crowd,
    banners, flares and smoke, a KONAMI scoreboard, floodlights, the goal with net, Reebok/Canon ad boards, a
    corner flag, stewards next to the goal (small 3D people), and the stadium captions ("Nakhon Ratchasima",
    "Estadio Gran Chaco", random stadium per match).
  - Frames: `work/snap14/`, `work/snap15/`, `work/snap16/` (e.g. `snap16/snap_01951.png`, `snap15/snap_02301.png`).
- **Kick-off not reached [F].** No run got past the entrance.
  - Guest speed with full scenes is about 1.5–2.5 displayed frames per host second (2,150–2,400 display copies in
    900–1,500 s), and the entrance alone lasts several thousand guest frames.
  - The CROSS presses do not end the entrance early.
  - `PES6_SKIP_ENTRANCE=1` (new override in `recomp/runtime/pes6_images.cpp`: enter.ovl's skip check 0x9087F0
    reports Cross) is installed when enter.ovl activates, but the entrance still plays. Either the sequencer only
    honours the skip at shot boundaries, or calls reach the original body; not determined [?].
- **So players are not yet confirmed.** Small 3D people (stewards) do render, which suggests skinned/character
  models work in principle [I].
- **Next:**
  1. Make the entrance skip effective: set the skip flag 0x1000 in 0x92F0D0 directly, or turn "Entrance Scene"
     off in General Settings via the pad script (it is the first row on that screen).
  2. Then players at kick-off.
  3. Then speed: profile the GS CPU rasteriser and the VU1 interpreter, which now carry ~700k vertices per 2M kicks.

### Session 19: entrance skip attempts; first speed profile

- **"Entrance Scene: No" through the pad script: not reliable [F].**
  - `recomp/harness/pad/mc_to_match_noentrance.txt` (new) adds DOWN/RIGHT/UP on the General Settings screen.
  - In s_53 the screen appeared after the CROSS at vblank 4050, but inputs at 4110–4170 were ignored (the screen was
    still fading in), and the setting stayed "Yes".
  - With later times (s_54) the run was slower and the same inputs landed on the strip-selection screen instead
    (they swapped the strips).
  - Time-based pad scripts can't hit a screen whose arrival time varies by seconds between runs. A
    screen-triggered input (e.g. on a snapshot hash or a known RAM state) would be needed.
- **Skip flag set from the frame-start hook: breaks the match [F].**
  - `PES6_SKIP_ENTRANCE=1` now also wraps 0x1210E0 (frame start). While enter.ovl's header is at 0x8F6000 it sets
    0x1000 in 0x92F0D0.
  - In s_55 the flag was written *before* enter.ovl was activated, i.e. while its image was still being loaded.
    From then on FBP 0 shows only static vertical colour stripes (`work/snap19/snap_01751.png` onward), and the
    game keeps running without drawing the match.
  - Fix for next time: set the flag only after the "activated enter" event (pes6_images), or only once the
    entrance's shot sequencer (0x9089C0) has run. The 0x9087F0 replacement did not change anything either, so the
    entrance skip is still open.
- **Speed profile [F]** (`sample`, 15 s, s_55 during the entrance, 10,280 samples per thread).
  - The game thread (EE code, VU1, GS and IOP all run on it):

    | Part | Samples | Share of the game thread |
    |---|---|---|
    | GS CPU backend | ~7,640 | ~74% |
    | IOP emulation (interpreter, DMA, memory) | ~1,670 | ~16% |
    | Scheduler/timers | ~280 | ~3% |
    | Recompiled EE game code | ~70 | <1% |
    | Other | ~300 | ~3% |

  - The GS share splits into WritePixel 1,999, SampleTexture (+ texel lambda) 2,290, ReadTexture 1,138,
    LookupCLUT 980, Submit 753, plus Z/colour reads and writes (WriteZ16S, WriteCT16S/CT32, ReadCT32, ReadZ16S).
  - VU1 functions did not reach the sampler's 5-sample threshold. Recompiled EE code is negligible.
  - The main thread is idle (semaphore wait).
  - **Conclusion:** the GS rasteriser is the bottleneck by far. The obvious wins:
    1. run the GS on its own thread (it already has `Submit`/`Flush`; the main thread is idle);
    2. per-primitive texture setup: CLUT lookup and texture page cache per texel are the hot spots;
    3. tile-parallel rasterisation across 2–3 threads (the machine limit is ≤ 4).
  - IOP at 16% is second: batching the IOP interpreter further, or HLE for the sound driver.

### Session 20: entrance skip works, the next scene is broken; GS on its own thread

- **Entrance skip [F].** The frame-start hook now sets the skip flag only once enter.ovl has been *activated*
  (`g_enterActive`, set in pes6_images) and 30 frames have passed.
  - In s_56 the flag was set right after activation (log line "entrance skip flag set"). One stadium frame
    followed (`work/snap20/snap_01901.png`), then FBP 0 showed the static vertical colour stripes
    (`snap_01951.png` onward).
  - So the stripes in s_55 were **not caused by the early write**: they are what comes after the entrance.
  - Without the skip, no run ever got past the entrance, so the stripes never showed. This post-entrance scene
    (kick-off / line-up) is the next rendering bug [F]. Its cause is not determined [?].
- **GS on its own thread [F].** `PS2X_GS_THREAD=1` (new `gs_threaded_backend.{h,cpp}`) wraps the CPU backend.
  - Queued, in order (the caller continues): primitives, CLUT loads, transfers, uploads (copied), VRAM writes,
    texture flushes.
  - Drained first, then run on the caller's thread: Present, ReadVram, SnapshotVram, local-to-host reads,
    ClearFramebuffer, Flush/Sync (FINISH, presentation), Reset/Initialize.
  - GetTransferSnapshot does not drain: it only feeds the debug history and is called per GIF tag, so draining
    there would serialise the threads.
  - **Bit-identical [F]:** with deterministic pacing (`PS2X_REALTIME=`) and the same pad script, all 322 snapshots
    common to the single-thread and threaded runs are byte-identical (menus: logos, title, menus, team select).
  - **Speed in menus [F]:** in 150 s the threaded run got to vblank 3,758 against 3,308 (+14%). Both ran at the
    same time, so this is a rough figure.
  - **In-match A/B (gsC single-thread vs gsD threaded) [F]:** both ran at the same time, 900 s each.
    - gsD (threaded) ended with 25 snapshots (≈2,400 display copies, vblank 7,358).
    - gsC (single-thread) had 24 snapshots and vblank 9,459 when stopped, having run somewhat longer.
    - **Result: no measurable in-match gain in this setup.** The two runs and another agent's emulators shared the
      CPU, and Flush/Sync at every FINISH and frame present still makes the game thread wait for the GS.
    - Next: measure each on its own, and present from a double-buffered copy so the game thread doesn't wait.

### Session 21: the stripes after the entrance

- **They are real frame-buffer content, not a display-circuit problem [F].**
  - The source frame (FBP 0) and the display copy (FBP 0x80) both hold the stripes.
  - In the first striped frame all 448 rows are identical: one row of ~510 different colours repeated down the
    screen (`work/snap21/snap_02031.png` onward).
  - So the display registers (DISPFB/PMODE/SMODE2) are not the cause. Our snapshot reads FBP 0, which really
    contains this image.
- **Sequence at the transition [F]** (runs s_57, s_59; `PS2X_GS_PASSLOG` now also prints UV/STQ, texture size and
  frame format per large primitive, and transfers that touch the low VRAM area or read VRAM back).
  1. The frame after the skip is a full 3D scene: 1,383–1,534 primitives to FBP 0 and ~40 textures, including
     about a dozen small labels in pairs (TBP 0x2600–0x2780), probably player name tags [I].
  2. Then the game reads the display buffer back to EE memory, one row per call: 253× `sceGsExecStoreImage` →
     local→host transfer, SBP 0x1000 (= FBP 0x80), PSMCT16S, 512×1, source y = 0, 2, 4, … (every other line).
     These go through the HLE `sceGsExecStoreImage` in `Kernel/Stubs/GS.cpp`.
  3. From the next frame on, FBP 0 gets ~181 primitives per frame and ends up as the stripes. No host→local upload
     into FBP 0 was seen, so the stripes are *drawn*.
- **Reading [I]:** the game captures the last frame (a freeze frame for the transition to kick-off) and redraws it
  from the captured copy. Every row ending up the same means the captured image either comes back with every row
  the same (readback or the HLE row loop), or is drawn with a V coordinate that never changes.
  - The readback itself looks right: the transfer uses SSAY, and SBP matches the display buffer.
  - Next: dump the EE destination buffer of the 253 `sceGsExecStoreImage` calls and check its rows differ. Then
    find the upload of that buffer as a texture and the sprite that draws it (its T/V values).
  - `GsImageMem.vram_addr × 2048 / 256` in `sceGsExecLoadImage/StoreImage` gives SBP 0x1000 here, which is
    consistent with FBP 0x80, so the unit is probably right.
- **Pad timing [F].** A run with two jobs in parallel was slower and missed the title-screen press (s_58 stayed on
  the title). Use `mc_kickoff_long.txt` (presses keep coming) and one heavy run at a time.

### Session 22: the stripes were a missing VIF1 read-back DMA; fixed

- **Not the HLE StoreImage [F].** Logging in `sceGsExecStoreImage` showed no calls. The 253 row read-backs were
  plain GIF transfers (TRXDIR=1) followed by a **VIF1 DMA towards memory** (D1_CHCR.DIR=0, normal mode, 64 qwords =
  one 512-pixel 16-bit row).
- **Cause [F].** The runtime's DMA start code had no DIR check for VIF1. It treated the read as a normal send, so
  the EE never received the image. It sent the destination buffer's old contents to VIF1 as if they were VIF
  codes, and the game then drew from an uninitialised capture buffer.
- **Fix (patch, `ps2_memory.cpp`/`.h`, `ps2_runtime.cpp`) [F].** A VIF1 DMA start with DIR=0 in normal mode now:
  1. runs pending GIF/VIF transfers first;
  2. pulls `qwc×16` bytes from the GS local-to-host buffer through a new `setGsReadbackCallback`, wired to
     `GS::consumeLocalToHostBytes`;
  3. writes them to MADR;
  4. advances MADR, clears STR/QWC, raises D_STAT bit 1 and queues the DMA-end cause.

  `PS2X_GS_PASSLOG` logs the first reads (`[vif1:read] madr=0x151b6d0 qwc=64 got=1024 bytes`).
- **Result (run s_61) [F]:** no more stripes. After the entrance the screen shows the captured stadium frame,
  redrawn correctly (`work/snap24/snap_03621.png` onward: stands, crowd, banners, flag).
  - The frame then stays unchanged for the rest of the run (until ~3,670 display copies, vblank 12,900+) while CROSS
    is pressed every 150 vblanks.
  - So the game holds this freeze frame and waits for something: loading, or an input other than CROSS [?].
  - Next: look at the game state (overlays, loader channels with `tools/pes6_state.py`, pad reads) during the
    freeze. Then kick-off and the players.

### Session 23: the freeze after the entrance

- **Not a blocked load [F]** (run s_62: RAM dump plus thread table at the end, in the freeze).
  - `tools/pes6_state.py`: all four loader channels idle, sound-upload state 0, boot wait 0.
  - Scene stack (9, 8979 frames), (5), (0): scene 9 has been running for ~9,000 frames.
  - Overlays resident: modules 2, 7, 17 (game.ovl), 30.
  - EE threads: the main thread (prio 24) and the loader threads 16–18 are *ready* (not blocked).
  - Thread 2 (entry 0x145120, prio 20) waits on wait type 2, id 8; threads 13/14 (0x15f540/0x15f648) wait on
    semaphores (type 1); 12 and 15 are dormant. That looks like an idle pattern, not a stuck CD/RPC/sound wait.
    SIF RPC counters keep rising (sceSifCallRpc ~1,500).
- **The "freeze" is a static scene that keeps being drawn [F].**
  - Each frame still sends ~181 primitives (the stadium) and the display copy runs (11,000 copies by the end of
    s_62). Camera and content don't change.
  - In every such frame, ~41 textured primitives with six textures (TBP 0x2000, 0x20e0, 0x2120, 0x21a0, 0x2220,
    0x2d60) have zero area at exactly the screen centre (2048, 2048) (s_61 pass log, frame 10210).
  - Something is drawn but collapsed to one point: models with a zero/degenerate transform, or UI elements whose
    scale animation stays at 0 [I]. That is the best lead for the "nothing happens" state.
- **Button probe [F].** `recomp/harness/pad/mc_freeze_probe.txt` (new) cycles START, CIRCLE, TRIANGLE, SQUARE, R1,
  L1, SELECT and CROSS every 250 vblanks after vblank 11,200.
  - In that run (s_63) display copies stopped at ~2,200 (night stadium with floodlight,
    `work/snap26/snap_02201.png`) while vblanks continued to 25,961. The main thread ended in status 0 at the frame
    start (0x1210E0), so this run behaved differently and is inconclusive.
- **Next:**
  1. Find who draws the collapsed primitives. Log the GIF/VU program and its matrices for the TBP 0x2000-class
     batches in the freeze; check whether they are player models (skinning program 0x150, bone palette) or 2D
     elements.
  2. Check what scene 9 waits for (its update function from the scene table).

### Session 24: kick-off with players

- **Why the old skip got stuck [F]** (read from enter.ovl's code).
  - `0x9088C0` (skip update) calls the button check `0x9087F0`: 2 = Start, 1 = Cross.
  - On Start it sets 0x1000 in 0x92F0D0 and returns 1. On Cross it first asks `0x90F520` whether the shot may be
    skipped (if not, it returns 0); otherwise it does the same.
  - The ten callers in the entrance's shot code increment the step byte 0x92F0A4 only when this returns 1.
  - The old frame-start hook set 0x1000 from outside, so the function was never asked and the step never advanced:
    scene 9 stayed in a static shot forever. The 0x9087F0 override returned Cross (1), which 0x90F520 refused.
- **Fix [F].** With `PES6_SKIP_ENTRANCE=1` the 0x9087F0 override now reports **Start**. The external flag hook is
  kept only as `PES6_SKIP_ENTRANCE=flag`.
- **Result (run s_65) [F]: kick-off with players.** `work/snap27/snap_01901.png`:
  - the night stadium with roof lights, the corner flag, ad boards, the PES6 logo;
  - two Austria players in red (numbers 9 and 11) at the centre spot with the ball and shadows;
  - the controlled-player marker "1".
  - Visible artifact: a few thin spikes from the players' arms/shoulders, a handful of skinned vertices pulled far
    out (bone weights/matrices for some vertices) [?].
- **PAL dialog timing [F].** A run whose single first CROSS (vblank 400) came before the PAL dialog was ready sat
  on it for 45 min (s_64). `mc_to_match_plus.txt` now presses CROSS at 400/550/700/850/1000.
- **Diagnostics added:** `PS2X_VU1_DUMP_PROG=<pc>,<skip>,<every>` dumps 64 qwords of VU1 data from TOP at program
  starts (for the bone-palette check).

### Session 25: kick-off in the match camera; the player spikes

- **Reliable route [F].** `recomp/harness/pad/mc_cross_all.txt` (new) presses CROSS at 400–1000, START at 2050, then
  CROSS every 150 vblanks to 24,000. With `PES6_SKIP_ENTRANCE=1` it reaches kick-off in every run so far.
  - s_67 frames (`work/snap28/snap_01851.png`, `snap_01901.png`) show the kick-off in the normal match camera: the
    centre circle, both forwards with the ball, the referee, more players on both sides, the radar with all the
    players' dots, and a sunny stadium (random weather/stadium).
  - The time-based pad scripts with fewer presses drifted (s_64 sat on the PAL dialog, s_66 on team select).
- **The spikes [F/I].** Thin triangles stretch from the players' heads, shoulders and arms to points well away
  from the body, in skin colour (`work/snap29/snap_02301.png`).
  - The skinning program's input (VU1 dump of program 0x150 at its first start, `PS2X_VU1_DUMP_PROG`) has
    4-qword vertex records. The W lane of the position/normal qwords holds a mix of flag-like values
    (0x8004, 0x8018 with bit 15 = ADC-like) and stale floats (2236.07, 0.894…). The current upload doesn't write W
    (V3 unpacks leave it untouched in this runtime).
  - **Tried:** fill W of V3 unpacks with the next element of the stream (PCSX2 behaviour). The spikes stayed
    exactly the same, so that is not the cause. The change is kept as opt-in only (`PS2X_VIF_V3_FILLW=1`).
  - `PS2X_GS_SPIKES=<n>` (new) logs long thin triangles to FBP 0 (3D only, not axis-aligned). In-match it mostly
    caught stadium geometry, so it needs a screen-area filter to isolate the player spikes.
- **Next:**
  1. Isolate one spike triangle on a player: filter to the player texture (TBP of the kit) and the on-screen area.
  2. Then trace its vertices back through program 0x150: which bone index/weight the bad vertex has, and whether
     the strip's ADC (W bit 15 written by the program) marks it as a restart.
  3. Pad: after kick-off CROSS is pressed every 150 vblanks; whether play starts is not yet checked in a long
     enough run.

### Session 26: spike checks (USN, ITOF) and the spike logger

- **USN / ITOF checked, both correct [F].**
  - UNPACK takes `zeroExtend` from bit 14 of the VIFcode (USN) and applies it to 8/16-bit formats (`extend8/16`).
    The skinning input dump shows sign-extended 16-bit positions (e.g. `ffffffa6`).
  - ITOF0/4/12/15 convert with ×1, /16, /4096, /32768.
- **The skinning program (0x150, from the s_62 VU1 code dump) [F].**
  - It reads one 4×4 bone matrix per batch (`LQ vf24..27, 0..3(vi8)`, vi8 from the batch header), so it does rigid
    per-batch skinning: one bone per vertex batch.
  - It loops over the batch list (`IBNE vi2, vi3`) and dispatches through a jump table by vertex format
    (`JALR vi1`, vi1 = header + 0x9f).
- **Spike logger (`PS2X_GS_SPIKES`) [F].** Now limited to triangles fully on screen, 3D (STQ), not axis-aligned,
  with lit vertex colour, and tagged with the last VU1 program started (`g_ps2xLastVu1ProgramPc`).
  - In s_70/s_71 the thin triangles it found were the players' shadows (programs 0x130/0x150, black with alpha
    10–20) and stadium geometry (0x140/0xe0/0xd0). None of them is a skin-coloured player spike.
  - So the visible player spikes are either not "thin" by its measure (they are wedge-shaped) or drawn under
    another program tag. Not isolated yet [?].
- **Speed limits the pad test [F].** Kick-off is reached only at ~2,100 display copies, near the end of a 30-minute
  run (s_71: 1,800 s). There was no time left in a run to see play after kick-off.
- **Next:**
  1. Log by texture instead of shape: in the kick-off frame, list the textures the skinning programs draw with
     and log every triangle of the kit/skin texture with an edge > 60 px.
  2. Speed before longer pad tests: present without waiting for the GS, and the IOP (16%).

### Session 27: GS rasterisation across 3 threads (row bands)

- **`PS2X_GS_THREAD=1 PS2X_GS_BANDS=n` (new, patch) [F].** `GSThreadedBackend` runs n workers. Each owns a
  `GSCpuBackend` that draws only the rows y % n == k (`SetBand`, row-interleaved so the load is even), all
  sharing VRAM.
  - Every worker walks the same command list, so the order of primitives per pixel is unchanged.
  - The workers meet at a barrier before VRAM writes (transfers, uploads, WriteVram; done by worker 0 alone,
    then another barrier), before a CLUT load, and before the first primitive after a render-target (FBP) change.
    That keeps uploads and render-to-texture ordered across bands. Other bands drop their texture page cache on
    each transfer.
  - Debug instrumentation (snapshots, pass log, stats, spike/triangle traces) runs only in band 0.
- **Byte-identical [F]:** with deterministic pacing (`PS2X_REALTIME=`), all 269 snapshots common to the
  single-thread run and the 3-band run match byte for byte (memory-card dialog, logos, title, menus, team select).
- **Not draining on FINISH broke frames [F].** The text in the memory-card dialog disappeared even with one band,
  for a reason not found. It is kept only as opt-in `PS2X_GS_NODRAIN_FINISH=1`. The game thread still waits for
  the GS at every FINISH.
- **Speed (single runs, same pad script and entrance skip) [F]:**
  - 3 bands: **3,651 display copies in 1,200 s**, getting past kick-off into the match camera with the HUD
    (`work/snapS3/snap_03651.png`).
  - Single-thread, same 1,200 s (spd0): **2,101 display copies**, ending at the kick-off close-up.
  - So 3 bands give ~1.74× as many display copies in the same time. In the heavy match scenes the gain is larger,
    because both runs spend the same ~10 minutes in the light front end.
- **To check:** in the last 3-band frames the players in the match camera are black silhouettes (`snapS3/
  snap_03651.png`), while the kick-off close-up two frames earlier is correctly coloured. Whether this is a banding
  artefact (e.g. a texture or CLUT read across bands without a barrier) or the game's own lighting is not
  determined [?]. The single-thread run s_67 showed coloured players in the match camera.

### Session 28: render-to-texture barriers (opt-in) and the FINISH drain

- **Render-to-texture detection (opt-in `PS2X_GS_RTT=1`) [F].** In the band producer: before a textured
  primitive whose TEX0 TBP range (or CBP page) overlaps a frame/Z page drawn since the last barrier, all bands meet
  at a barrier and drop their texture page cache. The CPU backend does the same cache invalidation in
  single-thread mode.
  - With it, the 3-band and single-thread runs still differ in 19 of 278 deterministic menu snapshots: the title
    screen's fade-in level (`snap_01891` …). Without it they are identical (269/269).
  - So it stays opt-in until the title-fade difference is understood. It may be a feedback read of the target
    being drawn (rows written by other bands) [?].
- **Black players with bands:** not re-checked. The 3-band run with RTT on (spd3b, 1,300 s) wandered into a
  training mode (`training_free` overlay active: the CROSS mashing picked another menu path) and only reached the
  kick-off close-up, where the players are correctly coloured.
- **Drain on FINISH:** unchanged; still drains by default. The hint to raise FINISH (CSR bit / interrupt) only once
  the queue has drained, rather than draining up front, is not implemented yet.
- **Next:**
  1. Deterministic in-match comparison of single-thread vs bands, to settle the black players.
  2. Deferred FINISH: raise CSR.FINISH/IRQ from the worker when the queue reaches the FINISH marker.
  3. Spikes.

### Session 29: feedback primitives drawn by one worker (not yet verified)

- **Implemented (patch), not verified [F].** With `PS2X_GS_RTT=1`, a textured primitive whose TEX0 pages (or CBP)
  lie inside its own frame or Z buffer (feedback: fades, blur, downsampling) is drawn by worker 0 alone, over all
  rows, between two barriers. The other bands drop their texture caches. Other render-to-texture overlaps keep
  the barrier + cache flush from session 28.
- **Verification interrupted:** the deterministic menu comparison (single-thread vs 3 bands, both with
  `PS2X_GS_RTT=1`) was stopped before the single-thread reference finished, so the 278/278 check is still open.
  RTT therefore stays opt-in. Rerun: `PS2X_GS_RTT=1 PS2X_REALTIME=` with `to5700` pad timing, `PS2X_GS_SNAP` every
  10, then compare `snap_*` hashes.
- The black-players in-match comparison was not run.

### Session 30: playable window (`recomp/play.sh`)

- **`recomp/play.sh` (new):** builds incrementally, then starts the harness in **window mode** (`PES6_WINDOWED=1`).
  That is the runtime's raylib window, which presents the GS display buffer centred and scaled at **4:3**
  (`PS2X_ASPECT_43=1`, new). It runs until the window is closed. Settings:
  - `PS2X_VBLANK_HZ=50` (PAL), `PS2X_REALTIME=1`, memory card `mc0/`;
  - `PS2X_GS_THREAD=1 PS2X_GS_BANDS=3`, `PS2X_KEYMAP=pes`;
  - no entrance skip (press Start in the entrance to skip it);
  - movies still skipped.

  The log goes to `work/runs/play.log`.
- **Input [F]** (`ps2_pad.cpp`, the backend the game's libpad uses):
  - **Gamepad:** the first gamepad raylib/GLFW sees (not only #0), in the standard layout: south = Cross,
    east = Circle, west = Square, north = Triangle, shoulders = L1/R1, triggers = L2/R2, menu = Start, view = Select.
    The left stick is the PS2 left stick.
  - The gamepad found (or "no gamepad") is reported once in the log: `[pad] using gamepad N: "<name>"`.
  - Extra SDL_GameControllerDB mappings are loaded from `recomp/gamepad_mappings.txt` if that file exists
    (`PS2X_GAMEPAD_MAPPINGS`).
  - **Keyboard** (always active): arrows = D-pad, Z/X/A/S = Cross/Circle/Square/Triangle, Q/W = L1/R1,
    1/3 = L2/R2, Enter = Start, Right Shift = Select.
- **Audio [F]:** raylib opens the audio device (Core Audio, miniaudio). The runtime has no SPU2 output, so the game
  is silent.
- **Test [F]:** 140 s with a scripted CROSS/START (PAL dialog, title, menu). In that time the window run went from
  boot through the menus. Left idle on the title, it started the attract-mode demo match (Austria vs Italy,
  kick-off with players, `work/snapW/`), at a much higher frame rate than the headless runs.
- **Nimbus [F/?]:** the SteelSeries Nimbus (vendor 0x0111, product 0x1420) is paired but was *not connected*
  during the test, so the log said "no gamepad". Whether GLFW sees it once connected (it's an MFi controller) is
  untested. The `[pad]` line in `work/runs/play.log` will tell. If it's seen without a mapping, add the
  SDL_GameControllerDB line for it to `recomp/gamepad_mappings.txt`.

**Next steps (as of the main menu):** (1) an exhibition match: MATCH → teams → kick-off, loading `game.ovl`
(the biggest image, 4,577 functions); expect new walls there; (2) memory card: the game reports "not found" (libmc
goes to MCSERV/MCMAN, and there is no SIO2); a host-folder card via `mc0/` would allow saves; (3) movies: IPU/MPEG
decoding, or keep the skip; (4) speed (still a debug-heavy build); (5) small GS issue: thin seams between the two
triangles of full-screen quads (KONAMI logo).

### Session 31: crash in the entrance with `play.sh` (toSPR DMA from VU0 memory)

- **Symptom [F].** With `recomp/play.sh` (no entrance skip) the game stopped right after the players came out of the
  tunnel: `[guest-branch:missing-target] JALR source=0x1607cc target=0x3000ffb1`. The same crash was already in
  `work/runs/gsB.log` (headless, no skip, CROSS every 150 vblanks). Headless it reproduces every time at vblank
  ~5,100, right after a CROSS press during the entrance (s31a–d, `work/snap31a/pad.txt` = the `to5700` pad script).
- **The jump [F].** 0x1606D0 is a CRI server routine (run from the vblank callback list, record 0x50D448 →
  0x155D00). At 0x1607C0 it calls an optional user callback stored at 0x37BA50. Nothing in the resident ELF or in
  game/enter.ovl ever writes that word (it is 0 in the ELF's BSS), so the value was a stray write.
- **The stray write [F]** (`PES6_RANGE_TRACE=100000-d40000 PES6_WATCH_MEM=37ba50`, RAM dump at the stop).
  - It happened inside 0x1440E0, a helper that appends one 16-byte VIF packet `{a1|0x30000000, a2, a3, t0}`;
    0x3000FFB1 is one of those packets.
  - 0x1440E0 was called in the loop at 0x143900 (0x1435B0, packet build for one model part into the scratchpad at
    0x70000000). Its count `[part+20]` was 0x439F6A6A, a float, so the loop ran ~284,000 times: the pointer left the
    16 KB scratchpad, the runtime folded 0x70004000+ onto RAM 0x4000, and packets covered 0x4000–0x458C80, the whole
    resident data/BSS. The CRI callback word was one victim.
  - The bad part: model 0x1B06100, part 43 at 0x1B17F20 had 16 bytes (+0x10..+0x1F) replaced with four floats
    (220.6, 318.8, 2468.3, 2468.3). Watch on 0x1B17F34: written by 0x103DA8 called from **0x141810**.
- **Cause [F].** At 0x141788 the game sends VU0 data memory to the scratchpad with **toSPR (channel 9, MADR =
  0x11004000, SADR 0x2000)**. Then 0x1417E4 reads each copied record's index (`[+12]`) and stores a vector to
  `0x70000000 + i*16` (i < 512) or to `s2 + i*16` in main RAM. `PS2Memory::tryProcessScratchpadDma` only accepted a
  main-RAM MADR; for 0x11004000 it returned false and the copy never happened. The indices were stale scratchpad
  bytes, so the stores went to random RAM (here into a loaded player model), and drawing that model overran the
  scratchpad. With `PES6_SKIP_ENTRANCE=1` this code path (a VU0 effect during the shot that CROSS skips) was not
  reached, which is why the headless runs passed.
- **Fix (patch, `ps2_memory.cpp`) [F].** SPR DMA (both directions) now also accepts a MADR in VU memory
  (`mapVuMemory`: VU0/VU1 code and data); writes to VU code memory bump the code generation as `write128` does.
- **Verified [F].**
  - s31e (same pad timing as the crash, plus `mc_cross_all.txt`, 3 GS bands, no skip): no stray write at the
    watched part, no missing target. Frames in `work/snap31e/`: tunnel (`snap_04001`), walk-out and line-up on the
    pitch (`snap_04501`), team sheet (`snap_05281`), **kick-off and play in the match camera, 1st 00:44, 0-0**
    (`snap_06001`), then a goal and the scorer close-up (`snap_06601`, `snap_07101`).
  - s31f (final build, no tracing, `mc_cross_all.txt`, 3 bands, 450 s): no missing target up to vblank 22,358;
    the match is running in the match camera (`work/snap31f/snap_05801` 1st 00:11, `snap_06081` 1st 01:01, 0-0).
  - The known face/arm spikes are still there.
- **Diagnostics added:** `PS2X_WATCH_DMA=lo-hi` (patch): logs VIF1 read-back and SPR-from DMA writes overlapping a
  RAM range. `PES6_CHECK_PART=1` (`pes6_overrides.cpp`): reports 0x1435B0 calls whose part has an implausible record
  count, with the part and model headers.

### Session 32: the GS on the GPU (Metal), `PS2X_GS_BACKEND=metal`

Design: `docs/GS_METAL.md`. Software stays the default; the switch falls back to it if Metal cannot start.

- **Architecture [F].** GS local memory (the runtime's 4 MiB array, now 64 KiB aligned) is wrapped as a Metal buffer
  without a copy (unified memory). A fragment shader runs the GS pixel pipeline directly on it, in the real swizzled
  layout: no texture cache, no render-target cache, no format conversion, read-back for free. Same-pixel order comes
  from raster order groups; operations that alias memory in another layout (render-to-texture, uploads, CLUT sources)
  are separated by page hazard tracking. Split into an API-independent core (`gs_hw_renderer.cpp`,
  `gs_hw_pages.h`, `gs_hw_shader_common.h`, the latter in the common subset of MSL and GLSL) and a ~280-line Metal
  device (`gs_metal_device.mm`); `docs/GS_METAL.md` lists what a GL 4.6/Vulkan device needs.
- **Exactness [F].** Coverage and attributes are evaluated per pixel with the CPU backend's own arithmetic (same
  barycentric formula and epsilon, Z interpolated in double precision emulated with float pairs, sprite stepping,
  swizzle tables probed from the CPU read functions). A synthetic test (`work/gsmetal/test/gstest`: uploads, CT32/T8/T4
  textures, CLUT32/16, bilinear, blending into CT16S, 300 random triangles with Z/alpha test, CLUT kept after its source
  is overwritten, render-to-texture) matches the CPU backend byte for byte in all of local memory, except one
  feedback case inside a single sprite (see the design doc).
- **In the game, same command stream [F]** (`PS2X_GS_VERIFY=1`: the CPU backend runs on a shadow copy with the same
  commands, and every snapshot compares the two):
  - Run `work/gsmetal/runs/ver2` (deterministic, every 10th frame): **all 2D screens are bit-identical, frame and the
    whole 4 MiB of local memory**: 370 snapshots from boot through the PAL/memory-card dialogs, logos, title, menus,
    team select, strip/formation screens and the loading screen.
  - In 3D (entrance, `ver2` from snapshot 3711; match, `work/gsmetal/runs/ver3`, real-time with entrance skip, 713
    snapshots of which 366 identical) the frames differ by **1–3 levels per channel on most pixels and by more than 8
    on at most a few pixels per frame** (max one pixel at 122). That is floating-point rounding: the CPU compiler and
    the Metal compiler fuse multiply-adds in different places (bilinear weights, S/Q, barycentrics), which moves a
    texel or a rounding step now and then. A test with fused multiply-add disabled in Metal made things worse (the
    CPU side uses them too). No structural difference: geometry, textures, CLUTs, blending, Z, fog, HUD, render-to-
    texture and the VIF1 read-back freeze frame all match.
  - Side by side (CPU | Metal | difference ×8): `work/gsmetal/compare/ver_*.png` (menus `ver_00901`…`ver_03401`,
    entrance `ver_03711`, `ver_03801`, `ver_04191`, match `ver_match_03436`).
- **Bugs found on the way (mine):** state words of uploads overlapped the scissor words; a CLUT bake submitted the
  staging bytes of a pending upload; in-pass memory barriers do not order fragment work on Apple GPUs (pass split
  instead); CLUT hazards had to go down to 256-byte blocks (CLUTs are packed several per page: page granularity
  made 2,600 GPU waits per 200k primitives, blocks ~0).
- **Speed [F]** (realtime pacing as `play.sh`, headless, `mc_cross_all.txt`, one run at a time, 600 s each,
  `PS2X_GS_OPSTATS=fps` counts game frames = display copies):

  | Phase | Software, 3 bands | Metal | Gain |
  |---|---|---|---|
  | **Real-time pacing** (as `play.sh`; game frames per second = display copies, `PS2X_GS_OPSTATS=fps`) | | | |
  | menus (title → team select) | 47.0 | 49.2 | +5% (both near the 50 cap) |
  | entrance (enter.ovl → match camera) | 10.5 | 12.4 | +18% |
  | match | 7.5 | 11.0 | +47% (the two runs did not show the same scenes: 9,900 vs 8,000 primitives per frame) |
  | **Deterministic** (`PS2X_REALTIME=`: the same guest work in both; guest vblanks per host second) | | | |
  | menus, vblanks 1,000–3,400 | 49.1 | 50.2 | +2% |
  | entrance, vblanks 4,008–5,408 | 18.6 | 21.2 | +14% |
  | match, vblanks 6,408–10,808 | 12.1 | 12.8 | +6% |
  | vblanks reached in 600 s | 10,808 | 11,558 | +7% |

  Runs: `work/gsmetal/runs/spdSW`, `spdHW` (real-time) and `detSW`, `detHW` (deterministic); same binary
  (`work/gsmetal/bin/pes6_v6`/`_v5`), `mc_cross_all.txt`, no entrance skip, one run at a time.
  **The gain is small because the GS was no longer the critical path with 3 bands: the game thread is.** With Metal the
  three raster threads disappear (the GPU is busy ~10-30% of the time, `PS2X_GS_HWSTATS`), so the cores are free, but each frame still
  waits for the game thread, which is now dominated by the VU1 interpreter (below).

- **New profile (Metal, in the match, `sample` 6-8 s) [F]:** the GS is gone from the game thread (renderer core
  <1%); the game thread is now the VU1 interpreter (~65-70%: `commitReadyPipelines` alone ~30%, then
  `calculatePairReadyCycle`, `run`, `execUpper`, `markPairWrites`, FMAC exactness), then IOP and EE. ~7% was `getenv`
  called per VU1 instruction, VIF command, vertex kick and transfer by debug hooks: those lookups are now cached
  (runtime-wide; the software renderer gets it too). An early-out in `commitReadyPipelines` (skip until the earliest
  pending entry is due) did not help, because some entry becomes due almost every cycle; reverted.
  **Next for speed: the VU1 interpreter's per-cycle pipeline bookkeeping** (`advanceOneCycle` scans ~50 pipeline
  slots every cycle, including stall cycles).

### Session 33: deinterlacing

- PES6 PAL sets `SMODE2 = 0x1` (interlaced, FFMD=0: field mode), both read circuits on the same buffer (FBP 0x80,
  CT16S) with DISPLAY DY 73/72 and PMODE ALP 0x7f (the console's 50% two-line flicker filter). The game draws whole
  frames into a 512×448 buffer, so the buffer has no combing.
- The presentation used to show only the current field's lines, doubled, alternating every vblank: the "even/odd
  lines" the user saw in the window.
- `PS2X_DEINTERLACE` (CPU presentation, so both renderers): `bob` (default: current field's lines, the others
  interpolated, 50 images/s with the half-line offset), `adaptive` (other field's line where the picture did not move,
  interpolation where it did), `blend` (pairs of lines averaged), `off`/`weave` (the whole buffer: sharpest for PES6),
  `double` (old behaviour).

### Session 35: the VU1 interpreter, made fast (bit-identical)

Code: `ext/PS2Recomp/ps2xRuntime/src/lib/vu/ps2_vu1_fast.{h,cpp}` (new), small hooks in `ps2_vu1_core.cpp` and
`include/runtime/ps2_vu1.h` (two friend declarations and one member declaration: no layout change), one line in
`ps2xRuntime/CMakeLists.txt`; all in `recomp/patches/ps2recomp-local.patch`. Script `recomp/vu1_aot.sh`. Work files:
`work/vu/` (private copy of PS2Recomp, builds `work/ps2runtime-build-vu`, binaries `work/vu/bin/`, runs `work/vu/runs/`).

- **What PES6 runs on VU1 [F]** (`PS2X_VU1_FASTSTATS`): one microcode image, uploaded at the start of the entrance
  and never changed, with 5-8 entry points (0x140, 0x10, 0xe0, 0xd0, 0x90; 0x140 alone is ~40% of the work);
  ~1,100 distinct instruction pairs are executed. In the match VU1 executes **~1 million pairs per guest frame**
  (~14-26 M pairs per host second) at 1.01-1.03 cycles per pair, i.e. almost no stalls. No VU0 microprograms.
- **Where the old interpreter spent its time [F]** (Metal, match, `sample`): VU1 was **85%** of the game thread;
  `commitReadyPipelines` alone 35% (it scans the 51 delayed-write slots every cycle, and with one VF write per pair
  of latency 4 something is due on almost every cycle), `calculatePairReadyCycle` 13%, the run loop 8%, `execUpper`
  + the long-double flag recomputation ~13%, `markPairWrites` 4%, and a 64 KiB `memset` per XGKICK (`m_xgkick = {}`).
- **The fast executor** (default; `PS2X_VU1_FAST=0` = the old interpreter, unchanged):
  1. *Pre-decoded pairs*: one record per pc (handlers for the upper and lower op, operand fields, the flat list of
     register lanes whose readiness gates issue, the readiness marks the pair leaves, pipeline waits), validated
     against the two instruction words on every fetch, so uploads need no invalidation.
  2. *Results at issue*: VF/VI/ACC results and LSU stores are written when the pair executes instead of going through
     the delayed-write queues. Exact because the stall model is untouched: every instruction that reads a lane waits
     until the lane's last write is due, so it reads the same value either way; memory is only read later (LQ/ILW)
     or by PATH1 after the cycle's commit. The one exception in the instruction set (OPMULA/OPMSUB reading crossed
     lanes outside DEST) is detected per code upload: such an image runs on the old interpreter (PES6 has none).
     MAC/status/clip (FIFO, 4 cycles), Q and P keep their delayed timing (they are read without stalls). The
     end-of-program drain still lasts until the last delayed write would have landed (cycle counts identical).
  3. *Event-driven cycles*: cycles on which nothing is due and no PATH1 transfer is running are skipped.
  4. *Specialised FMAC ops*: per opcode and operand source, DEST lanes only; flags straight from the float result
     when it is a normal number below FLT_MAX (then the exact result has the same sign and no Z/U/O), else the old
     exact computation. XGKICK no longer clears the 64 KiB packet buffer.
- **Ahead-of-time compiled microprograms (evaluated, kept as an option)**: `PS2X_VU1_AOT_EMIT=<file.cpp>` makes the
  runtime write C++ for every pair it executed (same handlers, constant operands, static fall-through, branch
  targets as gotos, each pair checks its instruction words and hands over to the interpreter on any difference);
  `recomp/vu1_aot.sh emit|build` produces `work/vu1aot/vu1_aot.dylib` (only the game's own microcode is in it: it
  stays in `work/`), `PS2X_VU1_AOT=<dylib>` loads it (refused if built against other runtime headers:
  `VU1Fast::abiSignature`). It is exact too, but **not faster** than the pre-decoded interpreter (within ±10%,
  see the table): ~1 MB of straight-line code for 1,100 pairs against a compact handler loop. Static timing
  (dropping the readiness checks inside basic blocks) would be the next step for it; not worth it now (below).
- **Identity [F]** (`PS2X_VU1_VERIFY=1`: every VU program runs on the old interpreter, on a copy of the VU and of its
  data memory, and on the fast executor; registers, flags, Q/P/I/R, pipelines, cycle count, the whole VU data
  memory and every GIF packet are compared, then the packets go to the GS): deterministic runs with
  `mc_cross_all.txt` through entrance and match, **0 mismatches** in each:
  - pre-decoded + bitmask pipelines (first version): 2,100,000 programs (`work/vu/runs/ver1`);
  - results at issue (final interpreter): 1,600,000 (`ver3`) and 1,200,000 (`ver2`);
  - final interpreter + AOT module: 2,400,000 programs, ~3.25 GB of GIF packets (`ver5`).
  The delayed-write sequence numbers (`m_nextWriteSequence`, `m_*LatestWrite`) are not compared: they are
  bookkeeping with no effect once a program has drained.
  Whole-run frame comparisons between executors are not meaningful: whole runs are not reproducible even with
  `PS2X_REALTIME=` (runs whose VU executors were proven identical program by program still diverge early: the
  first 1,024 VU1 programs produced 1,665,064 GIF bytes in `ver3` and 1,667,664 in `ver5`), so identity is checked
  per program, in-process, which covers VU memory, VU state and every GIF packet, i.e. everything VU1 contributes
  to a frame.
- **Speed [F]**: deterministic runs (`PS2X_REALTIME=`, same guest work), `mc_cross_all.txt`, one run at a time, 600 s,
  same binary `work/vu/bin/pes6_final` (`work/vu/speed.sh`, runs `work/vu/runs/d{HW,SW}_{old,fast,aot}`,
  `work/vu/phasefps.py`); guest vblanks per host second / game frames per second (`PS2X_GS_OPSTATS=fps`):

  | Phase | Metal: old | Metal: fast | Metal: fast + AOT | Software 3 bands: old | SW: fast | SW: fast + AOT |
  |---|---|---|---|---|---|---|
  | menus (vblank 1000-3400) | 50.2 / 49.3 | 50.2 / 49.4 | 50.2 / 49.3 | 49.1 / 48.6 | 49.1 / 48.4 | 48.1 / 47.8 |
  | entrance (4008-5408) | 20.6 / 11.0 | **34.0 / 18.0** (+65%) | 34.0 / 18.1 | 17.2 / 9.6 | **35.7 / 18.0** (+108%) | 39.9 / 21.7 |
  | match (6408-11108 Metal, 6408-10508 SW) | 12.4 / 10.0 | **35.0 / 28.6** (×2.8) | **38.2 / 31.1** (×3.1) | 11.5 / 9.0 | **28.2 / 22.1** (×2.5) | **33.5 / 26.2** (×2.9) |
  | vblanks reached in 600 s | 11,108 | 24,008 | 24,008 | 10,508 | 17,858 | 21,158 |

  Menus were already at the 50 Hz cap. In the match the game draws one frame every ~1.2 vblanks; at 38 vblanks/s
  the deterministic guest runs at ~76% of real time with Metal (it was 25%). Real-time pacing (as `play.sh`,
  Metal, 420 s, `work/vu/runs/rHW_*`): match 10.8 frames/s (old) → 38.4 (fast) / 31.4 (fast +
  AOT), entrance 13.6 → 22.6 / 19.5; these runs do not show the same scenes (8,500 / 4,200 / 6,700 primitives per
  frame in the match), so only the deterministic table compares like with like.
- **New profile (Metal, match, fast executor) [F]**: `sample`, 10 s in the deterministic match (`work/vu/selfprof.py`, self time
  per area of the game thread). Old interpreter: VU1 85%. Fast executor: **VU1 47%** (the run loop itself 23%:
  issue checks, readiness marks, pc/branch/E-bit handling and the cycle step; FMAC handlers ~10%; flag FIFO commit
  3%; PATH1 copy 1%), **waiting for the GPU 25%** (`MetalDevice::Submit` blocks in `dispatch_semaphore_wait`: three
  command buffers are already in flight, called from `GSHwRenderer::Flush` on register writes), EE runtime 9%
  (`advanceEeTimers` 3%, VIF1, scheduler, dispatch), GS front end 5%, translated EE code 5%, IOP 5%. With the
  software renderer: VU1 45%, waiting for / pushing to the raster threads 26% (`GSThreadedBackend::push` 8.5%,
  mutex/condvar waits 17%), EE runtime 11%.
  **New bottlenecks, in order:** (1) still VU1 (~1.1 M pairs per game frame at ~16 ns per pair, against ~80 ns before; next: static timing
  in the AOT code, or fusing issue/retire per basic block); (2) the GPU queue depth / submission granularity with
  Metal (the game thread stalls on the 3-buffer limit: more in-flight buffers or fewer, larger submits); (3) the
  EE-side runtime (timers, VIF1 unpack, scheduler checkpoints) and the IOP, each ~5-10%.
- **Housekeeping.** `recomp/setup.sh`: re-applying the local patch on a tree where it was applied before failed
  ("already exists") because the patch's new files are intent-to-add in the index and `checkout -- .` keeps them;
  it now resets the index, restores tracked files, deletes the files the patch creates and applies with
  `--intent-to-add` (checked on a clean clone: the regenerated diff is identical to the patch, and the audio patch
  applies on top). `recomp/patches/ps2recomp-local.patch` was regenerated from ext's full diff and excludes the audio
  files (`ps2recomp-audio.patch` is separate). `ps2_vu1.h` only gained friend declarations, so its mtime was set back
  to keep `play.sh` from recompiling the 660 generated-code objects (the object layout is unchanged).

### Session 36: full speed in the match (GPU raster order, VU1 thread)

Code: in `recomp/patches/ps2recomp-local.patch` — `ps2xRuntime/src/lib/gs/hw/` (`gs_hw_shader_common.h`,
`gs_metal_device.mm`, `gs_hw_renderer.cpp`, `gs_hw_device.h`, `gs_hw_nodevice.cpp`, new `gs_hw_shader_ref.h`),
`include/runtime/gs/gs_hw_renderer.h`, new `src/lib/ps2_vif1_async.{h,cpp}`, hooks in `ps2_memory.cpp`,
`ps2_runtime.cpp`, `gs/gs_frontend.cpp`, `gs/ps2_gif_arbiter.cpp`, `Kernel/Stubs/Helpers/Support.h`,
`Kernel/EeScheduler.cpp`, `CMakeLists.txt`. No header that the generated code includes changed (no relink of the
660 objects beyond the usual). Work files: `work/perf/` (private PS2Recomp copy, runtime build
`work/ps2runtime-build-perf`, binaries `work/perf/bin/`, runs `work/perf/runs/`, `phases.py`, `gpuexp.sh`,
`merge.sh`, synthetic test `work/perf/gstest/`).

- **Where the time went [F].** `PS2X_GS_METAL_TIMING=1` (new): per command buffer queue/GPU/completion time from
  `GPUStartTime/GPUEndTime`, vertices, passes, time blocked on the in-flight semaphore. Entrance: ~8 buffers/s,
  140k raster vertices and ~130 passes each, **140 ms of GPU each, GPU busy 110-130% (buffers overlap), game thread
  blocked 55-60%**. The session-35 profile had read this wait as "GPU 10-30% busy"; that number came from lighter
  scenes. `PS2X_GS_HWSTATS` now also counts pixel areas: ~8 Mpx of fragments per frame in the entrance, ~90%
  bilinear T8 with a 32-bit CLUT, 80% of the raster quads covered.
- **Measurement variants** (`PS2X_GS_METAL_EXP`, wrong output, `work/perf/runs/x_*`), ms of GPU per entrance frame:
  empty fragment shader 6, coverage only 7.5, no texture sampling 41, no frame/Z access 120, no raster order group
  40, all 140. Pass count and quad waste were cheap; texture sampling was expensive only together with the raster
  order group: Metal makes a fragment wait for the earlier fragments of its pixel at a point before the sampling, so
  with ~28 layers of overdraw the dependent texture/CLUT load chains ran one after the other.
- **Fix: the fragment shader in two halves.** `gs_shade` (scissor, coverage, Z/colour/fog/UV, texture,
  fog blend, alpha test, frame/Z bit addresses) runs on a resource set whose frame/Z pointers are null; then
  `gs_commit`/`gs_pixel_commit` does the frame and Z loads (independent of each other), DATE/Z tests, blend and
  stores. 140 → 42 ms per frame. The arithmetic is unchanged; the only reordering is that reads with no effect
  (frame read before a Z-test-never return, Z read before the DATE test) happen earlier or not at all.
  Smaller exact changes: page sizes as shifts; the in-page swizzle offset per PSM as generated code (`GS_SWZ_OFF`);
  texture state loaded once per fragment; one load for both halves of a 32-bit CLUT entry when they come from the
  same word; passes sized to their quads (+11% in the entrance on its own, before the split). Tried and dropped: a
  second `MTLBuffer` over local memory for texture reads (Apple GPU caches are not coherent between two mappings
  of the same pages: textures read stale data even with fences); moving address computation out of the ordered
  part alone (no gain while the wait was early).
- **Identity [F].** Synthetic test (`work/perf/gstest`) byte-identical in all of local memory, including the
  feedback case. `PS2X_GS_VERIFY=gpu` (new): the session-35 shader (`gs_hw_shader_ref.h`) runs as a shadow Metal
  renderer on its own copy of local memory with the same commands; run `work/perf/runs/v_gpu` (deterministic,
  every 10th frame, 330 s through menus, entrance, match and training): **902 snapshots, 0 frame pixels and 0 bytes
  of the 4 MiB different**. CPU shadow (`PS2X_GS_VERIFY=1`) with the VU1 thread on (`v_cpu_async`): 471 snapshots,
  2D identical, 7 3D snapshots with 1 differing pixel (the known float rounding of session 32).
- **VU1 on a worker thread (`PS2X_VU1_THREAD=1`, opt-in; `ps2_vif1_async.{h,cpp}`).** In this runtime a VIF1 or
  GIF DMA completes in zero guest time: the kick walks the chain, copies the payload, marks the channel done and
  queues its interrupt, then runs VIFcodes, VU1 microprograms and GIF packets before the store returns. With the
  switch, the EE side of the kick is unchanged and the payload processing (PATH3 packets, VIF1 data, arbiter drain,
  same chunking and order) goes to a worker. The EE waits for the worker ("sync") before anything that could
  observe its work: VU1 micro/data memory (also toSPR/fromSPR there), writes to VIF1/GIF registers, VIF1/GIF
  FIFOs, GS privileged registers, VIF1 read-back DMA, the GIF fast paths, `applyGsDispEnv`; `GIF_STAT` only while
  a queued job may contain MSKPATH3 (any word with that opcode byte); VIF1 register reads return the EE-written
  register map, so they need none. Kicks while VU1's D/T bits are enabled run synchronously (MSCAL writes
  VPU-STAT into the EE context). Safety nets: every public GS front-end and GIF-arbiter entry called from another
  thread syncs too, and counts it (`PS2X_VU1_THREAD_STATS=1`: jobs, worker busy %, waits per reason): **0 net
  syncs** in all runs, i.e. no path was missed. `PS2X_VU1_VERIFY=1` with the thread on: 800,000 programs, 0
  mismatches. Gain: modest (match proper: paced sleep 29% vs 18%); the main wait left is `GIF_STAT` polling,
  because the game's packets often contain an MSKPATH3-looking word. Off by default.
- **Small:** `advanceEeTimers` (every scheduler checkpoint, 7% of the game thread) caches GIF_STAT's slot in the
  register map instead of a hash lookup per call. `PS2X_PACING_STATS=1`: share of host time the scheduler sleeps
  because guest time is ahead of the clock (the headroom at 50 vblanks/s).
- **Speed [F]** (deterministic, `PS2X_REALTIME=`, `mc_cross_all.txt`, Metal, VU1 fast + AOT, 600 s, one run at a
  time; `work/perf/phases.py`; windows as session 35; "match proper" = until training starts at vblank ~8108;
  vblanks/s, game frames/s, paced sleep):

  | Phase | session 35 (`b_aot`) | session 36 (`f_sync`) | session 36 + VU1 thread (`f_async`) |
  |---|---|---|---|
  | menus | 49.1 / 49.1 | 50.2 / 49.3 (65%) | 50.2 / 49.3 (65%) |
  | entrance (4008-5408) | 34.0 / 18.0 | **50.3 / 25.9** (35%) | 50.3 / 26.8 (41%) |
  | match (6408-11108) | 37.9 / 30.8 | **50.1 / 40.5** (29%) | 50.1 / 40.6 (25%) |
  | match proper (6408-8108) | 43.4 / 22.5 | **50.0 / 25.3** (18%) | 50.0 / 25.3 (29%) |
  | training (11108-24008) | 60.0 / 60.3 (catching up) | 50.0 / 50.2 (28%) | 50.0 / 50.3 (35%) |

  Runs are paced to the host clock: 50 vblanks/s is the ceiling (session 35's 60/s in training was catch-up after
  falling behind). In a match the game draws one frame per two vblanks, so 25 frames/s is full speed.
- **New profile** (match, sync mode, `sample` 10 s, `work/perf/runs/prof_sync`): game thread VU1 34% (AOT code
  25%, flag/commit 6%), idle (pacing) 19%, EE runtime 17% (`advanceEeTimers` 7% before the fix, checkpoint,
  dispatch), IOP 11%, translated EE 7%, GS front end 5%. The GPU is no longer waited on in the match; in the
  entrance it still is the largest single cost (42 ms per frame).
- **Next:** VU1 static timing in the AOT code; making `GIF_STAT` waits rarer with the VU1 thread (parse VIFcodes
  instead of scanning words); the entrance's GPU load (triangle-shaped raster instead of bounding quads, ~20%
  fewer fragments).

### Session 37: speed in the window, the pad

Code: in `recomp/patches/ps2recomp-local.patch` — `ps2xRuntime/src/lib/ps2_runtime.cpp` (window loop, headless
presentation emulation, presentation statistics, analog values in pad scripts), new `gs/hw/gs_hw_present.h`,
`gs/hw/gs_hw_renderer.cpp`, `gs/hw/gs_hw_device.h`, `gs/hw/gs_metal_device.mm`, `ps2_pad.cpp`, new `ps2_pad_host.h`,
new `ps2_pad_gc.mm`, `Kernel/Stubs/Pad.cpp`, `ps2xRuntime/CMakeLists.txt`. No header the generated code includes
changed (relink only). Also `recomp/play.sh`, `recomp/CMakeLists.txt` (GameController framework), new
`recomp/pad_calibrate.sh` + `recomp/tools/pad_calibrate.c`, new pad script `recomp/harness/pad/mc_stick_match.txt`.
Work files: `work/win/` (private PS2Recomp copy, runtime build `work/ps2runtime-build-win`, `link.sh`, `run.sh`,
`ab.sh`, `winrun.sh`, binaries `pes6_m*`, runs in `work/win/runs/`).

- **Reproducing the window without a window.** `PS2X_HEADLESS_PRESENT=1` (new) makes the headless loop do what the
  window loop does for the picture: at most 60 times a second, when the vblank changed, `latchHostPresentationFrame`
  + copy. `PS2X_PRESENT_STATS=1` (new) reports loops/s, latches/s and the time in latch/copy/upload/draw/swap, in the
  window and headless. Runs: `work/win/run.sh` = play.sh's conditions (real time, PAL, Metal, `PS2X_GS_THREAD=1`,
  3 bands, PES keymap) with `mc_cross_all.txt`, 300 s, one at a time.
- **Cause [F].** Window presentation on the Metal renderer = `Flush()` + `Sync(Presentation)` (= `WaitIdle` on the
  GPU queue) + 4 MiB copy, under the renderer's mutex, ~40 times a second. Measured (`ab_sync`):
  latch 9.5-12 ms each, 42-46% of the window thread; `waitIdle` 31-47% of wall time; 57 command buffers/s of ~5k
  vertices (the presentation flushed the game's half-built batch) instead of 25/s of ~50k; game thread
  (`sample`, match): **37.5% `__psynch_mutexwait`**, VU1 36%, i.e. it waited for the presenter, which waited for
  the GPU. Headless runs never latch (only for frame captures), hence 50 vblanks/s there. Not the cause: raylib's
  60 fps limiter and GL draw (window thread only), deinterlacing (CPU, window thread, ~2 ms), SPU2 (100% real time
  in both), `PS2X_GS_THREAD`/bands (unused with Metal), build type (both Release runtime, -O1 generated code).
  Secondary: play.sh did not load the VU1 AOT module (the session-36 numbers had it); the module in
  `work/vu1aot/` is valid for the current headers ("loaded, 1096 compiled pair addresses").
- **Fix: asynchronous presentation** (window thread only; on by default, `PS2X_PRESENT_SYNC=1` = old way).
  `gsHwSetAsyncPresentation()` marks the presenting thread; on it the hardware renderer's `Flush` and
  `Sync(Presentation)` do nothing, and `Present` (a) if the renderer mutex is free (`try_lock`: the game thread may
  hold it while blocked on the GPU queue) queues a GPU blit of all local memory into one of 3 shared snapshot
  buffers (`Device::QueueSnapshot`), ordered after everything submitted; (b) presents the newest *completed*
  snapshot (`LatestSnapshot`) with the display registers recorded when it was queued, through the CPU presenter
  (deinterlacing unchanged), reading the buffer in place. The picture is at most one presentation (~20 ms) late;
  the first frame falls back to the synchronous path. Frame captures to files (`PS2X_HEADLESS_FRAME_DIR`,
  `PS2X_GS_SNAP`) stay synchronous. Present cost now ~2 ms per vblank on the window thread, 0 on the game thread.
- **Speed [F]** (real time, play.sh conditions, same binary `work/win/pes6_m2`, `PS2X_HEADLESS_PRESENT=1`,
  `work/perf/phases.py`; vblanks/s are always 50 in real time, so game frames/s and paced sleep are what move;
  a match draws one frame per 2 vblanks, 25 frames/s = full speed):

  | Phase | sync present (= old window) | async present | async + AOT VU1 (= new play.sh) | no present + AOT |
  |---|---|---|---|---|
  | menus | 48.8 (57%) | 49.1 (61%) | 49.2 (68%) | 49.2 (57%) |
  | entrance | 22.6 (33%) | 24.8 (33%) | 25.5 (36%) | 26.5 (41%) |
  | match proper | **18.8 (2%)** | 24.6 (27%) | **25.0 (26%)** | 25.1 (26%) |
  | match + training (6450-11108) | 26.4 (2%) | 35.4 (12%) | 39.7 (22%) | 40.2 (23%) |
  | training after it (11108-15000) | 36.9 (3%) | 40.4 (9%) | **49.9 (19%)** | 49.6 (20%) |

  Runs `work/win/runs/ab_*` (`ab.sh`; `sample` profiles in `ab_sync/`, `ab_async/`). Game thread with async
  presentation: waiting 1.6% (was 38%), VU1 60%, IOP 10%, EE 10%.
- **Real window [F]** (`work/win/winrun.sh` = play.sh's environment, the rebuilt `work/harness-build` binary, 75 s
  each in the menus, `PS2X_PRESENT_STATS=1`; runs `work/win/runs/win_async`, `win_sync`): latch **8.6 ms per vblank
  synchronous (43-45% of the window thread) vs 2.4 ms asynchronous (12%)**, the rest is raylib's 60 fps wait;
  50 presentations/s, 50 game frames/s in the menus either way (menus are light). The match itself was measured
  with the headless emulation above, which reproduces the same latch cost (9.5-12 ms sync, 1.9-2.0 ms async).
- **Pad, what was wrong [F]:**
  1. *Digital mode.* PES6's pad task (0x155680, the libpad sample state machine) reads `scePadInfoMode(CURID)`;
     if it is not 7 it walks the mode table (`PAD_MODETABLE`) looking for 7 and calls `scePadSetMainMode(.., i, 1)`.
     The stub listed one mode (the current one, digital 4), so the game never asked for analog: ID 0x41, sticks
     ignored. The table now lists digital (4) and DualShock (7) like a real DualShock 2; the game switches to analog
     at boot (`[pad] scePadSetMainMode port 0: analog (0x73) (lock 1)`), every read since has ID 0x73.
  2. *GLFW on macOS, pressure-sensitive buttons.* `cocoa_joystick.m` (GLFW 3.4 inside raylib 5.5) does
     `const char value = getElementValue(js, button) - button->minimum; state = value > 0`. `char` is signed on
     arm64 macOS; MFi pads (the Nimbus) report face buttons, D-pad and shoulders as pressure 0-255, so from half
     pressure up the button reads as released. A firm press = press, release, press, release: **the double input
     in menus**; a D-pad held firmly = released: **no direction in a match** (together with point 1).
     `ps2xRuntime/CMakeLists.txt` now edits the fetched source at configure time (`long` instead of `char`,
     idempotent, `pes6-recomp: patched GLFW cocoa_joystick.m` in the configure log).
  3. GLFW's built-in mappings for 0x0111/0x1420 (two firmware versions): version 1 has `guide:b12` and no `start`
     (the Nimbus's only middle button is "menu"), version 0 has `start:b12` and non-inverted Y axes. The pad
     backend now also maps raylib's MIDDLE (guide) to START. Which version the user's pad reports is logged now:
     `[pad] using gamepad 0: "Nimbus" guid 0300000011010000201400000X000000, mapped as a gamepad`.
  4. *Sampling.* The pad was read by the game thread straight from raylib (not thread-safe; raylib's state only
     changes when the window thread polls events in `EndDrawing`). Now the window thread samples right after the
     poll (`ps2PadHostSample`), and the game thread reads that snapshot; buttons held at any sample since the last
     `scePadRead` are reported at least once (a tap between two reads is no longer lost). Stick dead zone
     `PS2X_PAD_DEADZONE` (default 0.12, radial, rescaled); stick bytes span 0x00-0xFF.
  5. Byte layout checked: data[4..7] = RX, RY, LX, LY (DualShock 2 order), Y down = 0xFF.
- **Pad, tools:** `PS2X_PAD_LOG=1` logs every change of what the game reads (ID, pressed mask, sticks) with the
  read number; headless pad scripts take `LX=`, `LY=`, `RX=`, `RY=` (0-255) next to button names.
  `recomp/pad_calibrate.sh` (needs the pad connected; opens a small window): guided sequence of 21 controls
  (Space skips, Backspace redoes), records the raw GLFW element of each (button/hat/axis, inverted axes,
  half-axis triggers) and anything else that moved at the same time, writes the SDL_GameControllerDB line to
  `recomp/gamepad_mappings.txt` (old one kept as `.bak`; play.sh loads it) and a report to `work/runs/padcal.txt`,
  then 20 s of checking with the new mapping (presses counted per PS2 button: a double input shows as 2).
  `PS2X_PAD_SOURCE=gc`: Apple GameController.framework as the source (`ps2_pad_gc.mm`, extended gamepad profile,
  Y inverted to PS2 convention) — **untested, the Nimbus was not connected** during the session.
- **Analog verified headless [F].** `recomp/harness/pad/menu_stick.txt` (to the main menu, then the *left stick only*
  pushed down 3× and right once): with the new runtime the menu cursor moves (EXHIBITION → LEAGUE → TRAINING →
  INTERNATIONAL CHALLENGE), with the old one it does not move at all (`work/win/runs/menu_crop.png`, runs
  `menu_new`/`menu_old`). In a match (`mc_stick_match.txt`, runs `stick5_*`) the game reads ID 0x73 and the stick
  bytes, but the camera follows the ball, so frame captures alone do not prove the run direction [?]. Scripted
  8-vblank CROSS taps arrive as exactly one press each (`PS2X_PAD_LOG`). The double input and the GLFW fix could not
  be tested on the real pad (not connected); the cause is in GLFW's code as quoted.

### Session 38: the face/hand spikes (VIF0 UNPACK formats and MSCAL, VU0 morph)

Code: `recomp/patches/ps2recomp-local.patch` — `ps2xRuntime/src/lib/ps2_vif1_interpreter.cpp` (VIF0 UNPACK, VIF0
MSCAL/MSCALF/MSCNT, hook `g_ps2xVif0MscalHook`), `ps2_runtime.cpp` (installs the hook), plus two diagnostics.
Work files: `work/spk/` (private PS2Recomp copy, runtime build `work/ps2runtime-build-spk`, `link.sh`, `run.sh`
(deterministic, Metal), binaries `pes6_d1/d2` (diagnostics) and `pes6_f1` (fix), runs in `work/spk/runs/`,
pictures in `work/spk/compare/`, analysis scripts below).

- **How it was found.**
  1. `PS2X_VU1_PROGDUMP` (new): VU state + VU1 data memory before and after every VU1 program in a vblank window
     (`work/spk/progdump.py` reads it). A full VU disassembler (upper + lower, `work/spk/vudis2.py`, on the s_62 code
     dump) gave the pipeline: entry 0x10 (B 0x160) = skinning with matrices premultiplied by the EE, formats by
     `header.y/2`: rigid, 2, 3, 4 bones (weights ITOF12 in qword 2), and variants with a colour index in position W;
     0x60/0x70 = lighting, 0x90 = UV transform, 0xd0/0x140 = projection, clipping, strips, XGKICK. Entry 0x150
     (view matrix multiplied on VU1) is not used in these scenes. Position W of the matrices equals Z (the game puts
     view Z in W for clipping): intended.
  2. `work/spk/skincheck.py` recomputes the skinning in float64 from the input memory: **0 differences** over ~40k
     vertices per frame (all formats), weights sum to 1, bone matrices orthonormal × model scale. So VU1 skinning
     was right and so were the matrices.
  3. `work/spk/stripplot.py` rebuilds the strips of program 0xd0 in screen space: in the face, many triangles of
     one batch meet in one point under the chin (`work/spk/compare/strips_before_fan.png`). `findv.py`: dozens of
     different vertices sit on that point; their input position (qword 0 of the record) is (0,0,0) or (1..10,0,0),
     while normal, UV and colour index are normal.
  4. `PS2X_VIF_LOG=<from>,<to>` (new): every VIF1 UNPACK in a window. Static meshes come as V3-16, these as
     **V3-32** from the scratchpad: computed by the EE. The code that writes them (0x1415B0/0x1415F4: `LQC2`,
     `VFTOI4.xyz`, `SQC2` over 0x70000000) and the morph loop above it (0x141660: VIF0 packet with
     `UNPACK V4-16`, `UNPACK S-32` weight, `MSCAL 0x10`, `FLUSHE`; toSPR from VU0 memory; 0x103DA8 adds each record
     to the base vector at its index) led to `PS2Memory::processVIF0Data`: UNPACK handled only `vl == 0` and
     `MSCAL` fell into the "unknown code: stop" branch.
- **Fix [F].** `vif0Unpack()` (all formats, USN, mask, MODE 1/2 with ROW, COL, STCYCL; V3 leaves W as VIF1 does) and
  VIF0 MSCAL/MSCALF/MSCNT → `executeVU0Microprogram` on the current EE context (the scheduler's, else the main one),
  synchronously, ITOP = ITOPS. No PS2Memory/PS2Runtime layout change (the hook is a global function pointer).
- **Verification [F].** Before: runs `r1`, `r2`, `r3`; after: `f1` (330 s, frames every 10 vblanks), `v1`
  (`PS2X_VU1_VERIFY=1 PS2X_GS_VERIFY=gpu`, 400 s: VU1 800,000 programs, VU0 16,384, 0 mismatches; 470 snapshots
  identical), `h1` (the rebuilt `work/harness-build/pes6_headless` with the AOT module: loads, 1096 pairs).
  Player vertices at (0,0,0) in the dumped frame 6400: 2,095 → 0 (crowd billboards keep their small offsets, as
  before). Pictures: `work/spk/compare/` (line-up and kick-off, before/after).
- **Left:** faint straight lines over the pitch in some shots (present before the fix; GS seams, not geometry);
  VIF1 V4-5 not shifted to 8 bits (unused here); VIF0 MSCAL runs to the end at once (no VU0 busy time; the game
  waits with FLUSHE anyway).
- **Tools added:** `PS2X_VU1_PROGDUMP=<file>,<vblank from>,<vblank to>[,<pc hex>...]`, `PS2X_VIF_LOG=<from>,<to>`;
  scripts `work/spk/{progdump,skincheck,bonecheck,bonepair,meshplot,frameplot,stripplot,findv,montage}.py`,
  `work/spk/vudis2.py`.

Earlier analysis, kept for the record: `PS2X_GS_TEXDUMP=<dir>` (new) dumps every indexed
texture through its CLUT plus prims/transfer logs. The glyph cache (PSMT4 128×128 at TBP 0x2040, re-uploaded whole
every frame from EE RAM) is intact but every glyph sits 16 texels (8 bytes) right of where the game's UVs expect
it. Cause: the recompiler's LQ/SQ/LQC2/SQC2 did not clear the low 4 address bits (the R5900 ignores them), so code
relying on that wrote 8 bytes off. Fixed in `ps2xRecomp` `instruction_translator.cpp` (patch); needs all images
recompiled.

Also added (diagnostics, all env-gated, in the patch): formatted IOP `printf` (was printing the raw format
string), `PS2X_IOP_TRACE_HW` (SPU2/DMA register writes), `PS2X_IOP_TRACE_WAKE`, `PS2X_IOP_BREAK=addr,...`
(+`_MAX`, logs IOP registers at given PCs), timer-handler and DMA-completion lines under `PS2X_IOP_TRACE`.
`tools/pes6_state.py <ram.bin>` prints scene stack, loaded modules, boot/sound states and loader channels.

The patch also now contains the previous session's uncommitted IOP batching change (advance the IOP in
2,048-cycle batches); it is why guest time runs near 46 frames per host second on this machine now.

**PCSX2 [F]:** still unusable from the command line after the user opened it once. Even `PCSX2 -help` sits at
0% CPU with a 204 KB footprint; `sample` shows the main thread inside "Rosetta Runtime Routines" before any
PCSX2 code runs, inside and outside the tool sandbox. A freshly built x86_64 test binary runs fine under Rosetta,
so Rosetta itself works. While it hangs, `syspolicyd` logs `Unable to initialize qtn_proc: 3` and
`dispatch_mig_server returned 268435459` (exec policy check for the quarantined app). The quarantine flag is
still `0181` (the "user approved" bit 0x40 is not set), and still no `~/Library/Application Support/PCSX2`
exists, i.e. the app never got as far as writing settings when opened by hand either [I]. Route stopped as
instructed; quarantine not touched.

### Session 39: internal resolution, progressive picture, frame rate

Code: in `recomp/patches/ps2recomp-local.patch` — `gs/hw/gs_hw_renderer.cpp` (planes, `GSF_HITEX`, per-plane CPU
backends, high-resolution presentation, `PS2X_GS_RTTLOG`), `gs/hw/gs_metal_device.mm` (high-resolution pipeline and
pass, plane snapshots), `gs/hw/gs_hw_shader_common.h` (sample position as a parameter of `gs_shade`; `GS_HIRES`
sampling), `gs/hw/gs_hw_device.h`, `gs/hw/gs_hw_present.h`, `include/runtime/gs/gs_hw_renderer.h`,
`include/runtime/gs/gs_cpu_backend.h` (`PresentInPlace`), `gs/gs_cpu_backend.cpp` (deinterlace default),
`ps2_runtime.cpp` (window draws the high-resolution picture, `hframe_*.png` captures), `Kernel/EeScheduler.cpp` +
`Kernel/Syscalls/System.cpp` (`PS2X_VBLANK_HZ=auto`). No header the generated code includes changed. Harness:
`recomp/runtime/pes6_overrides.cpp` (`PES6_FRAME_INTERVAL_MAX`/`_LOG`). Work files: `work/upscale/` (private
PS2Recomp copy and baseline `base/`, runtime build `work/ps2runtime-build-up`, `link.sh`, `run.sh`, `det.sh`, `seq.sh`,
`gpuframe.py`, `tools/sbs.py`, game.ovl disassembly `game.dis`, runs in `runs/`).

- **What PES6 draws into and reads back [F]** (`PS2X_GS_RTTLOG=1`, run `runs/rtt1`, 420 s, menus → entrance → match →
  training): render targets FBP 0x000 (CT32, FBW 8) with Z at 0x0C0 (Z16S), FBP 0x080 (CT16S, the display), plus a few
  single clears; one render-to-texture signature, the frame→display copy: `prim6 T 0000/8/00 512x512 lin0 -> F 080/8/0a
  abe1 al44`, sprites x −0.5..31.5 (+32 steps) × y −0.5..511.5 with u 0..32, v 0..512 (point sampling, 1:1, blended with
  the frame's alpha). Nothing else. The VIF1 read-back after the entrance (session 22) is the only CPU read.
- **Design** (`docs/GS_METAL.md`, "Higher internal resolution"): planes of local memory; plane 0 is local memory itself,
  planes 1..N²−1 one extra buffer; one high-resolution pass per segment replaces the native pass; `gs_shade` takes the
  sample point (natively `x+0.5` as before, every term exact, so scale 1 is unchanged); `GSF_HITEX` primitives
  (texture pages last written by a draw, page map cleared by uploads) sample the planes as one N× texture; uploads
  write every plane; CLUTs and uploaded textures are read from plane 0; local-to-local, clears, single writes and
  CPU uploads run on every plane (one `GSCpuBackend` per plane); presentation runs the CPU presenter on each plane in
  parallel and interleaves; the async snapshot copies only the bytes the display reads from planes 1... A first
  version kept an exact native pass next to the planes: at ×2 that pass was half of the GPU time (51 ms per match
  frame vs 41 without), so native local memory now holds plane 0's samples when N > 1.
- **Identity at scale 1 [F]:** `PS2X_GS_VERIFY=gpu`, deterministic, `runs/v1` (no skip: menus, entrance, 215
  snapshots) and `runs/v2` (entrance skipped: match, 257 snapshots): 0 differing pixels, 0 differing bytes.
- **GPU cost [F]** (`det.sh`, deterministic, entrance skipped, `PS2X_GS_METAL_TIMING`; `gpuframe.py` = GPU busy time
  per game frame in 2-s windows with ≥3000 primitives per frame; the GPU was shared with other agents' Metal/Vulkan
  tests and the load average was 30–120, so treat as indicative):

  | scale | match, GPU ms per frame (median / p90) | all phases (median) |
  |---|---|---|
  | 1 (`d1`) | 23.8 / 41.2 | 15.4 |
  | 2, first version with native pass (`d2`) | 51.1 / 65.2 | — |
  | 2, all samples in plane 0 (`d2s`, measurement only) | 38.5 / 58.5 | — |
  | 2 (`d2n`, final) | 40.7 / 59.0 | 18.9 |
  | 3 (`d3n`) | did not reach the match in 240 s | 35.0 |
  | 4 (`d4n`) | did not reach the match in 240 s | 45.3 |

  A match frame has 40 ms at 25 frames/s: ×2 is at the limit on this M3, ×3/×4 are not playable in the match.
  Real time (play.sh conditions, `seq.sh`, no entrance skip, load average 12–40 during the runs, so far below the
  session-36/37 numbers for both): menus ×1 47.5 / ×2 45.8 images/s (21% paced sleep each); match ×1 7.7 / ×2 7.0
  images/s, both limited by the shared CPU, not by the scale. Window at ×2: 45 presentations/s, latch 16 ms per vblank
  (the 4 plane presentations + interleave on the window thread; ×1: 2.4 ms).
- **Progressive [F]:** SMODE2 = 1 (interlaced, field mode); both circuits read FBP 0x80 with the same DBX/DBY, the
  presenter places both at the top-left (the DY 73/72 offset that makes the console's two-line flicker filter is not
  emulated), so blending them changes nothing and `weave` = the whole progressive frame the game drew. Default now
  `off`; `bob`/`adaptive`/`blend`/`double` remain.
- **Frame rate [F/I]:**
  - The main loop (0x13E5C8) waits until `interval` vblanks have passed (byte 0x4FDC11, mode 0x4FDC12, setter
    0x13E2D0); menus 1, the match doubles it (game.ovl 0xC394FC–0xC3952C: saves the old value, sets 2× and mode 2);
    `PES6_FRAME_INTERVAL_LOG=1` shows 2 during the entrance and match of a normal run.
  - The logic advances `interval` steps per drawn frame (e.g. 0x13AE70 loops `interval` times; session 40: the clock
    0x591E0C goes −1 per vblank). Check [F]: with interval 1 (`runs/fa`) the HUD clock advanced 33 s in ~188 drawn
    frames = 5.7 steps per HUD second, i.e. 30,800 steps = 10.3 min at 50 steps/s for 90 HUD minutes: PES6's default
    10-minute match. So one step = one vblank and drawing every vblank keeps the game speed.
  - `PES6_FRAME_INTERVAL_MAX=1` (new, opt-in) caps the byte where the wait reads the counter (0x14AAA0): the match is
    then drawn at 50 images/s. It needs twice the per-second work of today's match (session 36/37: 25 frames/s with
    ~26% paced sleep, i.e. ~34 frames/s at most); below 50 the match runs slower than real time. Not the default.
  - 60 Hz: the boot dialog offers NTSC (60Hz) (`E_TEXT.AFS` entry 1, all languages). `PS2X_VBLANK_HZ=auto` makes the
    runtime follow SetGsCrt (videoMode 2 → 59.94 Hz, 3 → 50 Hz). Checked [F] (`runs/n60`, pad script
    `work/upscale/pad/ntsc_probe.txt` = DOWN, DOWN, CROSS on the dialog, then the usual script): the game calls
    SetGsCrt(NTSC), the dialog shows "Current Video Mode: NTSC(60Hz)", the runtime switches to 59.94 Hz, menus run at
    60 images/s (54.9 counted), the match keeps interval 2 (30 images/s target) and draws a normal 512×448 picture.
    Speed in the match could not be judged under the load (14 images/s, as low as PAL then).
  - Frame interpolation: not attempted (the GS stream has no motion information; the clean route is the native
    renderer in `docs/TODO.md`, which can interpolate the 50 Hz logic state).
  - `PES6_SKIP_ENTRANCE=1` bypasses the doubling: those runs drew the match at interval 1.
- **Seams [F]:** the thin light straight lines (most visible across the stadium and on full-screen overlays) are the
  shared diagonal of two-triangle quads covered by both triangles (inclusive edges + 1e-4 epsilon, the CPU backend's
  rule, kept for bit-identity) and blended twice. At ×2 they are half as wide. A fill rule (GS: top-left) in both
  renderers would remove them; left for later (`docs/TODO.md`).
- **Widescreen:** no 16:9 option in the game (all `E_TEXT.AFS` languages searched); not patched.
- **Pictures** (native left, enlarged without filtering; ×2 right; run `runs/r2`): `work/upscale/compare/`
  `menu_{crop,full}.png`, `ingresso_*.png` (entrance), `schieramento_*.png` (line-up), `primo_piano_*.png` (close-up),
  `partita_larga_*.png` (match camera). Edges, net, stadium truss, lines and players are sharp; HUD text and 1:1 sprites
  are unchanged in shape (no seams between the 32-pixel strips of the frame copy or between HUD sprites). The faces in
  these captures are still the pre-session-38 ones (the private tree did not have that fix).

### Session 40: the match memory map

Files: `docs/MEMORY_MAP.md`, `recomp/runtime/pes6_state.{h,cpp}`, 2 lines in `recomp/harness/main.cpp`, source + `z`
in `recomp/CMakeLists.txt`. Work files `work/mmap/` (private build `pes6_mm` from a snapshot of the harness objects
and runtime libraries in `work/harness-build-mm`, `build.sh`, `run.sh`, analysis scripts, verification pictures,
pruned RAM images `runs/m2ram`, `runs/m5ram`).

- **Method.** RAM images (gzip, `PES6_STATE_RAMDUMP`) at chosen frame starts, also 48 consecutive frames, next to the
  frame captured at the same vblank; overlays of every field on the frame. Clock and speeds checked as series.
- **Findings worth knowing beyond the map:**
  - The match logic steps **every vblank** (50 Hz), the picture is drawn at 25 Hz.
  - The camera module matrices (session 16): 0x3FB230 is world→view, **0x3FB3B0 is its inverse** (view→world; its
    translation row is the eye), 0x3FB2B0 = world→screen. Render units = game units (−x, y, z)/5.
  - The headless capture is the 512×512 display buffer: pixel = GS coordinate − 1792 on both axes.
  - Pose layer 0 is what is drawn; the per-part skinning palettes (part instance +0x1C, 19 × 4×4, per-axis
    player scale) lag one drawn frame behind at the frame start.
  - `PES6_SKIP_ENTRANCE=1` with `mc_cross_all.txt` reaches the match scene at vblank ~4170 (vs ~8230 with the
    entrance); with `PES6_STATE_MATCHREL=1` the dump windows count from the match start.
- **Not done:** the VU1 per-matrix comparison (`PS2X_VU1_PROGDUMP` exists only in the `ps2runtime-build-spk`
  library; the run with it was too slow on the loaded machine: load average ~105, 20% of real time); a run with a
  goal; play-state events; AI decision point (the readers of +0x47 are listed in the map).
- **Switches added:** `PES6_STATE_DUMP`, `PES6_STATE_EVERY`, `PES6_STATE_ALL`, `PES6_STATE_RAMDUMP`,
  `PES6_STATE_LOG`, `PES6_STATE_POKE`, `PES6_STATE_MATCHREL` (see the map).

### Session 41: local multiplayer, up to 8 controllers (multitap)

Code: in `recomp/patches/ps2recomp-local.patch` — `ps2xRuntime/src/lib/Kernel/Stubs/Pad.{cpp,h}` (libpad HLE per
port *and* slot, plug/unplug, libmtap HLE), `ps2_pad.cpp` (host side: all pads, assignment, keyboard), `ps2_pad_host.h`,
`ps2_pad_gc.mm` (all GameController.framework pads), `ps2_runtime.cpp` (pad scripts per controller). Harness: new
`recomp/runtime/pes6_mtap.cpp` (binds the game's libmtap by address), one call in `pes6_overrides.cpp`, one source in
`recomp/CMakeLists.txt`. No header the generated code includes changed (relink only). New pad scripts
`recomp/harness/pad/mp_exh_8pads.txt`, `mp_ml_8pads.txt`. Work files: `work/mp/` (private PS2Recomp copy
`PS2Recomp/` + `base/`, runtime build `work/ps2runtime-build-mp`, `link.sh` = harness-build objects + private runtime
into `work/harness-build-mp`, `run.sh`, scripts in `pad/`, runs in `runs/`, screenshots `*.png`).

- **How PES6 finds controllers [F]** (static analysis of the resident ELF, confirmed by the runs):
  - The pad manager (0x155510) calls `sceMtapInit` (0x154CB8) until 1, `scePadInit`, `sceMtapPortOpen(0)` and `(1)`
    until 1, then `scePadPortOpen(port, slot)` for 2 ports × 4 slots into 8 records of 320 bytes at 0x50D8C0
    (index port·4+slot). At start-up (0x2E9380) it also opens libmtap ports 2 and 3 (the memory-card side of a
    multitap) and retries until they answer 1.
  - libmtap is Sony's newer single-server version: SIF RPC 0x80000900, function 1 PortOpen, 2 PortClose, 3
    GetConnection, 4 (two arguments, unused here), 5 module version (wants 0x31x), 6 set the shared status buffer.
  - 0x155140 builds the connected-slot mask (gp−0x5B38): per controller port, `sceMtapGetConnection == 1` → slots
    A-D (0xF << 4·port), else slot A only. It runs at boot and again from three places in menus (0x24A418, 0x26B804,
    0x26BA7C), so the multitap is re-detected.
  - Every frame 0x154550 reads 8 logical controllers through 0x1551D0: logical → record by the table at 0x3C73A0 =
    {0,4,1,2,3,5,6,7}, i.e. **controller 1 = port 1 slot A, 2 = port 2 slot A, 3-5 = port 1 slots B-D, 6-8 = port
    2 slots B-D**; `scePadGetState` per slot, the mode set-up (0x155680) when a pad becomes stable, `scePadRead`.
  - Before: libpad was HLE'd for slot A only (`kPadSlotCount = 1`), the multitap went to the real MTAPMAN.IRX in the
    IOP interpreter, which has no SIO2 to talk to; and port 2 read the same host pad as port 1 (headless scripts drove
    both ports alike).
- **What the runtime does now:**
  - libpad HLE per port/slot (2 × 4). A slot is plugged in when a host controller sits there (window), or when the
    pad script drives it (headless); `scePadGetState` reports DISCONNECTED otherwise. Plugging in/out is seen by the
    game: the slot restarts digital and the game's pad task sets it to analog again (`[pad] game: port N slot X
    controller plugged in/unplugged`). `scePadGetSlotMax` = 4 behind an open multitap.
  - libmtap HLE (`sceMtapInit/PortOpen/PortClose/GetConnection` in Pad.cpp, bound by address in
    `pes6_mtap.cpp`): ports 0-3 open; GetConnection = 1 for a controller port with the multitap (`PS2X_MULTITAP=both`
    default, `1`, `2`, `none`), 0 for the memory-card side (cards stay single). The memory-card screen then says
    "slot 1-A" [F] (loading/saving was not tried with it).
  - Host side (`ps2_pad.cpp`, window thread): all GLFW joysticks 0-15 (read with `glfwGetGamepadState`, raylib's
    limit of 4 pads no longer applies) or all GameController.framework pads (`PS2X_PAD_SOURCE=gc`). A pad that
    appears takes the controller number it had before in this session if free, else the lowest free one; a pad
    that disappears frees it. Log: `[pad] controller 2 (port 2 slot A) <- gamepad 1 "..." guid ..., mapped as a
    gamepad` / `[pad] controller 2 (port 2 slot A): ... disconnected`. Controller 1 is always plugged in.
    `PS2X_PAD_KEYBOARD=shared` (default, as before: keyboard drives controller 1 together with its pad),
    `=<1-8>` (keyboard is its own controller there; pads skip that number), `=off`. Presses are latched per
    controller as in session 37.
  - Pad scripts: `P<n>:` (n = controller 1-8) or `1A`..`2D:` before the button list, e.g. `3100 8 P2:LEFT`;
    controllers named anywhere in the script are plugged in from the start, `PS2X_PAD_CONNECT=P2,P3,...` plugs in
    idle ones, `UNPLUG` pulls one out for the hold time. `PS2X_PAD_LOG=1` now logs every controller (`1A`, `2A`,
    `1B`...).
- **Exhibition [F]** (runs `work/mp/runs/exh2`, `exh6`, deterministic `PS2X_REALTIME=`, `PES6_SKIP_ENTRANCE=1`):
  8 controllers in Player Settings (`work/mp/exh_player_settings_8pads.png`); controllers 1-4 moved to HOME, 5-6 to
  AWAY, 7-8 left in the middle (`exh_player_settings_4home_2away.png`); in the match **cursors 1, 2, 3, 4 on the
  home team and 5, 6 on the away team** (`exh_match_6cursors.png`, `_b.png`). 1P vs 2P without multitap
  (`PS2X_MULTITAP=none`, run `exh5`): cursors 1 and 2. One run (`exh3`, controller 2 pressed CROSS on its row in
  Player Settings just before controller 1 confirmed) had only cursor 1 in the match; without that press all
  cursors were there. Not investigated further [?].
- **Master League [F]** (runs `ml2`-`ml7`, script `mp_ml_8pads.txt`): ML → New Game opens its own Player Settings
  screen first. **All 8 controllers can stand on HOME (the user's club)** (`work/mp/ml_player_settings_8home.png`);
  a controller pushed towards AWAY does not move there (`ml_player_settings_7home_8away_refused.png`): in ML the
  opponent is always the CPU.
  **In the first ML match (run `ml7`, kick-off at vblank ~10400) all 8 cursors 1-8 are on the user's team**
  (`work/mp/ml_match_8cursors.png`, `_b.png`; the radar shows 8 coloured rings). So the whole group can play the
  same career together, up to 8 people.
- **Route through a new ML in scripts** (useful later): New Game is UP from "Load Data"; the 7 environment questions
  and the team/league screens take CROSS; the "Topics" help list after the league intro is left with UP (wraps to
  OK) + CROSS (CROSS on a topic opens its text, CIRCLE closes it); the ML hub starts on Locker Room, LEFT once =
  "To next match".
- **Not tested:** real pads (only one Nimbus exists here and it was not connected): the GLFW/GameController
  multi-pad code, hot-plug of real devices and the keyboard as its own controller ran only as far as the build;
  the single-pad case goes through the same new code. Whether a new ML asked for Player Settings again before
  later matches, and what "Load Data" of an ML save shows, was not checked [?].
- **Shared build [F]:** `work/harness-build/pes6_headless` (rebuilt 15:37 from ext with this work and the other
  sessions' changes) gives the same 8 controllers and 6 cursors with `mp_exh_8pads.txt`
  (`work/mp/exh_match_6cursors_official_build.png`, run `work/mp/runs/official`).
- **Hot-plug as the game sees it [F]** (run `unplug`, `pad/unplug.txt`): controller 3 pulled out on Player Settings
  → its row empties (`work/mp/exh_controller3_unplugged.png`); plugged in again 200 vblanks later → its icon is back
  (`exh_controller3_replugged.png`); log `[pad] game: port 1 slot B controller unplugged / plugged in`.
- **Speed note:** the machine was heavily loaded (load average up to ~115) by other work; real-time runs then
  drift against vblank-timed scripts (loads take more vblanks), so all verification runs here are deterministic.

## Where things stand

| Goal | State |
|---|---|
| 1. CRI file read completes | **Done [F].** All five AFS archives mount; 12 disc reads in the first minute |
| 2. Return-address corruption (jump to 0x54) | **Cause found and fixed [F].** The jump showed in 6 run logs, all before the fix; the 5 runs since (25 s to 7 min) are clean, and the archive that the same bug made the game skip now mounts |
| 3. First real overlay loads through 0x1FCEE0 | **bootset done [F]**; title not reached |
| 4. Full offline link | **Done [F].** 22 images, 24,958 functions, 0 errors, about 9 minutes at 3 jobs, 192 MB binary |
| 5. First frames as PNG | **Capture works [F]; frames are black.** Checked against a VRAM dump: the display buffer (512×512, 16-bit, at FBP 0x80) really is cleared to black |
| PCSX2 reference run | **Blocked [F]:** macOS has not yet been told to open the app (see "For the user") |
| `recomp/setup.sh` on a clean clone | **Proven [F]** after fixing four script bugs; the scratch build reaches the same point as the working tree |

## The wall

After bootset.ovl is loaded, the boot state machine (around `0x1B4984`) waits for the game's four loader
queues to drain (`0x17F900`). Queue 2 never drains [F]. Six file requests were issued (`0x40000` bootset,
`0x11ABA`, `0x30000`, `0x30001`, `0x10034`, `0x10035`); no bootset code has run yet (0 dispatches into
`0x8F6000–0x930000`).

What I know [F]:
- The game's loader threads are created with priorities 28, 29, 30 (`0x17FE98`). The main thread runs at 24
  (set by CRI's thread setup at `0x16002C`).
- The main loop waits for the next frame by spinning on a vblank counter (`0x13E608`), it does not block.
- At every snapshot the three loader threads are Ready and not running.
- Letting starved threads run for one time slice at a time (an experiment switch, not real EE behaviour) did
  not make queue 2 drain within 100 s, so starvation alone is not the explanation.
- Guest time is slow: 2–10 vblanks per wall-clock second (5–25× slower than a console), and it varies
  between runs.

What I do not know [?]: how the loader threads get CPU time on a real console, and what queue 2 is waiting
for. A thread list with priorities and states from PCSX2 at the same point would answer the first directly.

## Bugs found on the way (all in PS2Recomp's runtime, all patched locally)

Patch: `recomp/patches/ps2recomp-local.patch` against `e563698`. Each item names how it showed up.

1. **`ChangeThreadPriority` returned 0 instead of the previous priority.** CRI saves the return value around
   its critical sections and passes it back; restoring priority 0 is rejected, so the main thread stayed at
   priority 1 and CRI's worker threads never ran. This was the stalled file read.
2. **`INTC_STAT` was a plain register.** It is write-one-to-clear. The SDK vsync wait (`0x105880`) clears the
   VBLANK bit and then waits for it; it saw its own write, returned at once and left `SetVSyncFlag` pointing
   at two stack locals. The next vblank wrote flag = 1 and the vblank count into frames that were live by
   then. That was both the jump to 0x54 (0x54 = 84 = the vblank count) and a clobbered `$s2` that made the
   game skip mounting `0_TEXT.AFS`. Found with a dispatch-history ring and the register values in it.
3. **Handlers bound by address re-entered forever.** A runtime handler expects `pc = ra` to be set before it
   runs (the stock recompiler's wrapper does that). Mine did not, so a handler that waited or ran a guest
   callback was called again on resume: 36 million `sceSifBindRpc` and 500,000 `sceSifCallRpc` calls from
   single call sites. This was my bug, in `recomp/runtime/pes6_overrides.cpp`.
4. **SPU2 AutoDMA completed at bus speed.** CRI's IOP thread refilled without pause, never slept, and starved
   Konami's `AUDIO.IRX` threads, whose RPC server (id 0x770) was then never registered. Now paced at
   48 kHz stereo.
5. **DMA completion interrupts.** They were only delivered on the next guest write to a DMAC register, and
   were gated by the `EnableDmac` syscall state instead of the D_STAT mask. PES6 disables channel 1 by
   syscall and re-enables it by toggling D_STAT, then waits without touching DMAC registers.
6. **Interrupt handlers could be descheduled half-way** when they readied a higher-priority thread.
7. **Callback stacks were carved out of the main thread's stack** (both at the top of RAM).
8. **No headless mode, no frame capture.** Added (`PS2X_HEADLESS`, `PS2X_HEADLESS_FRAME_DIR`).

Two switches are experiments and off by default: `PS2X_EE_STARVATION_RELIEF`, `PS2X_IOP_STARVATION_RELIEF`.

## What runs now [F]

crt0 → libkernl → IOP reboot → 17 original IRX modules in the IOP emulator (the 16 from before plus
`AUDIO.IRX`, whose server now registers) → GS set to PAL interlaced → pad and memory-card binds → CRI file
system mounts 0_SOUND, 0_TEXT, E_SOUND, E_TEXT, OVER → Konami audio driver initialises (its status poll loop exits [I: status 7 not read directly]) →
VIF1 display lists are sent and completed (1,890 completion-handler calls in one 45-second run) → the game requests
overlay 9 → bootset.ovl is read from OVER.AFS by the game's loader and passes through `0x1FCEE0`, where our
hook activates it (434 table entries) → the boot state machine continues to its "all loads finished" wait.

## Tools added

| Switch | Use |
|---|---|
| `PES6_PROBE=addr,…` (`PES6_PROBE_MAX`) | count/log calls of guest functions, with thread id and registers |
| `PES6_PROBE_ABI=1` | check callee-saved registers and log return values of probed functions |
| `PES6_RANGE_TRACE=lo-hi` | count every dispatch into an address range |
| `PES6_WATCH_MEM=addr` | report between which two dispatches a word changed (needs a range trace) |
| `PES6_TRACE_SDK=1` | log calls of bound SDK handlers |
| `PS2X_IOP_TRACE=1` | IOP thread table, RPC registrations, SPU2 DMA starts |
| `PS2X_HEADLESS_FRAME_DIR`, `_FRAME_EVERY` | PNG of the GS presentation frame every N vblanks |
| `PS2X_HEADLESS_VRAM=1`, `PS2X_HEADLESS_RAMDUMP=path` | dump GS memory / guest RAM |
| `tools/pcsx2_reference.py` | PCSX2 run with a private data folder, overlay-slot timeline over PINE (untested) |

Frames (all black, looked at): `work/frames_b/frame_000400.png`, `work/frames_e/frame_000900.png`;
decoded display buffer: `work/frames_b/vram_fb_16s.png`.

## PCSX2

Not usable yet. Started from the command line (`-testconfig`, `-help`, with `-datapath` set to
`work/pcsx2-data`) the process sits at 0% CPU and never creates its data folder. The app still carries the
macOS quarantine flag and is an Intel build running under Rosetta; `CoreServicesUIAgent` was up, which is
what shows the "downloaded from the internet, open?" dialog. I stopped every process I started and did not
remove the quarantine flag myself. Nothing was written to the user's own PCSX2 configuration (no
`~/Library/Application Support/PCSX2` exists).

Prepared for afterwards: `work/pcsx2-data/inis/PCSX2.ini` (BIOS path, private memory-card/state/log folders,
PINE on, audio muted, no update check, setup wizard marked done) and `tools/pcsx2_reference.py`. Neither is
tested; the ini keys are from the binary's strings and may need adjusting.

## For the user

1. **Open PCSX2 once by hand** (double-click `/Applications/PCSX2.app`, confirm "Open" in the macOS dialog,
   then quit it; no need to go through its setup wizard). After that the scripted reference run can start.
2. **Speed.** The headless build runs 5–25× slower than a console on this machine while it is busy. That is
   tolerable for boot debugging, not for play. It will have to be addressed (build flags, the runtime's
   per-call scheduler checks, the IOP interpreter) but not before pictures.

## Next steps, in order

1. PCSX2 reference at the same boot point: thread list (ids, priorities, states), which overlay ids load in
   the first minute, and how long the black phase really lasts on a console.
2. With that, fix whatever keeps loader queue 2 from draining; then bootset should run and request title.
3. First non-black frame; then the movie (skip or FFmpeg) and pad input.
4. Speed.

## setup.sh on a scratch clone [F]

Run on a fresh `git clone` of this repository with only the ISO linked in (under a different file name).
Result: all five steps pass, the self-test passes 9 of 9, and a 100-second boot mounts the five archives,
does 12 disc reads and activates bootset.ovl, the same as the working tree.

Four bugs in my scripts surfaced and are fixed: a missing `mkdir`; extraction failing on a second run
(read-only files); the runtime patch not being re-applied when it changed; and `run_headless.sh` assuming
the ISO's file name. Times on this (busy) machine at 3 jobs: clones and tool builds about 12 minutes, the
full harness build 18–25 minutes (9 minutes when the machine was quieter).
