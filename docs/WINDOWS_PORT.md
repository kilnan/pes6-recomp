# Windows build notes (PC "Scatolotto": Windows 10 22H2, Ryzen 5 3400G 4C/8T, 14 GB, Vega 11)

> **In the repo:** the sources that lived in `work/win/` on the PC are committed in `windows/` (same layout: `windows/harness/`, `windows/include/`, `windows/d3d12test/`, `windows/scripts/`); the changes to shared files are in `ext` (through `recomp/patches/ps2recomp-local.patch`) and `recomp/runtime/`, all behind `_WIN32` (or `__APPLE__`), so the Mac build is unchanged. On the PC, copy `windows/` to `work/win/` before using the scripts; their absolute `C:\pes6` paths are the PC's.

## Results (measured, 6 December)

- `work/win/harness-build/pes6_headless.exe` (224 MB, all 23 images) builds and **runs the game** with the software GS
  (`PS2X_GS_BACKEND=soft`). Disc files from the verified ISO (sha256 4a030c61...) with Windows' bsdtar
  (`C:\Windows\System32\tar.exe`; Git Bash's GNU tar cannot read ISO9660) + `recomp/tools/mk_boot_elf.py`.
- Headless, real time, `mc_to_match.txt`: logos, main menu, General Settings reached (frames checked by eye).
- Headless, deterministic (`PS2X_REALTIME=`), `mc_to_match.txt`, 6 bands, 660 s: vblank 8001, **entrance scene of a
  match** (overlays `game` + `enter` active; players, stadium, crowd render correctly in the dumped frames).
- Windowed (`PES6_WINDOWED=1`, `PES6_SKIP_INTRO=title`): raylib/GLFW Win32 window with OpenGL comes up, the game runs to
  the memory card screen (60 s, no input given). Pad/keyboard not tested yet.
- **Speed is the problem**: the software rasterizer (GSCpuBackend::WritePixel/SampleTexture/ReadTexture, measured
  with a sampling profiler, `work/win/harness/win_diag.cpp`) is ~6x slower than the M3 on the logo screen: 6.6 game
  fps with 3 bands, 17.8 with 6 bands, 3.3 with 1 (M3: ~49). `-march=native` (AVX2) changed nothing; a fast `lroundf`
  (UCRT's goes through the FP environment; called per channel per bilinear sample) gave +30%. EE exception transfers
  are not the cause (~55/s). Not resolved.
- **D3D12 ROV trial** (`work/win/d3d12test/rovtest.cpp`, LINUX_VULKAN_TRIAL.md §4): on the Vega 11 (FL 12_1, SM 6.5)
  `ROVsSupported=1` and the ordered read-modify-write is **exact** for 32-, 16- and 8-bit elements (0 of 1,048,576
  pixels wrong; 256 overlapping full-screen quads, v = v*31 + i; narrow elements = ordered load + atomic xor), while
  the plain-UAV version is wrong in 53% (32-bit) to ~100% (16/8-bit) of pixels. ~2.5 G fragments/s (32-bit, ROV).
  Vulkan is not an option on this GPU (no VK_EXT_fragment_shader_interlock); a D3D12 GS device is.

## Direct3D 12 GS device (7 December): `PS2X_GS_BACKEND=hw`

`work/win/harness/gs_d3d12_device.cpp` is the counterpart of `gs_metal_device.mm` for the hardware GS renderer
(`gs_hw_renderer.cpp`, unchanged). It defines `GSHw::CreateMetalDevice` (the name the frontend calls for
`PS2X_GS_BACKEND=hw|metal`), so the runtime archive's `gs_hw_nodevice.cpp` is simply not linked.

- **Results (Vega 11):**
  - Exact against the CPU renderer (`PS2X_GS_VERIFY=1`, deterministic, `mc_to_match.txt`): 12 of 12 snapshots,
    **0 VRAM bytes** differ. This covers only the boot dialogs and menus (verify mode is slow: vblank 408 in 200 s). It
    is not verified on 3D scenes.
  - Deterministic run, `mc_to_match.txt`: vblank 8002, the match entrance, in **400 s** (660 s with the 6-band software
    GS). The frame looks identical to the software one.
  - Real time, `mc_to_match.txt`: menus at a steady **50 fps** (software: 6–18). It reaches the stadium in 150 s, but
    3D runs at only **2–6 fps** (28k primitives and about 120 barriers per frame). The GPU is busy for 25–65% of the time
    (`PS2X_GS_D3D12_TIMING=1` + `PS2X_GS_HWSTATS=1`), about 140 ms per frame, so both the GPU and the CPU side are
    limits. Not investigated further.
- **Memory:**
  - GS local memory is wrapped without a copy, using `ID3D12Device3::OpenExistingHeapFromAddress` plus a placed buffer
    (`newBufferWithBytesNoCopy` on the Mac).
  - That call refuses heap memory (`_aligned_malloc`, E_INVALIDARG) and accepts `VirtualAlloc` memory
    (`work/win/d3d12test/heaptest.cpp`), hence the `ps2_memory.cpp` change below.
  - The GPU is UMA (`D3D12_FEATURE_ARCHITECTURE`), so this is plain system memory for both sides.
- **Shader:**
  - `gs_hw_shader_common.h` behind an HLSL prelude, compiled with FXC as vs_5_1/ps_5_1.
  - Frame/Z goes through a `RasterizerOrderedByteAddressBuffer` (u0); texture reads go through an unordered alias of
    the same buffer (u1).
  - 16- and 8-bit stores are an ordered load plus an atomic xor of the element's bits; nibbles use atomic and/or.
  - Root SRVs: swizzle table, vertices, states, CLUT, staging, records. A UAV barrier separates segments.
  - Compiled with `D3DCOMPILE_IEEE_STRICTNESS`: every instruction is `precise`, no `mad`.
  - `fma` is replaced by Dekker's exact product in float (`PS2X_GS_D3D12_FMA=double`: double arithmetic, same results,
    no faster).
  - The five float divisions are routed textually through a correctly rounded `gs_fdiv`; the shared file stays as it
    is, and a division that is no longer found is reported.
  - `linear` (an HLSL keyword) is renamed by a macro.
- **Compile time:** FXC needs about 65–100 s for the pixel shader at any optimization level. The bytecode is cached in
  `%LOCALAPPDATA%\pes6-recomp\gs_d3d12_<hash>.cso` (`PS2X_GS_D3D12_CACHE=<dir>|0`), so only the first start waits.
- **Exactness depends on the CPU side not fusing either:**
  - With `-march=native`, clang contracted `a*b+c` into FMA in the runtime (for example `lerpChannel` in
    `gs_cpu_backend.cpp`), and verify showed 7716 pixels off by 1–14 at the edges of bilinear text.
  - The runtime is now built with `-ffp-contract=off` (build.sh), after which the difference is 0.
  - Note for the Mac: arm64 clang also contracts by default, and the runtime is not built with
    `-ffp-contract=off` there.
- **Not done:**
  - `PS2X_GS_SCALE` (`InitializeHiRes`), which returns false.
  - `PS2X_GS_VERIFY=gpu` (the reference device returns null, so the CPU shadow is used).
  - The fast renderer: now ported, see the next section.
  - Pad: only the keyboard and `PS2X_PAD_SCRIPT` were tested in the window; no gamepad is attached to this PC.
- **Window with `hw`** (7 December, `run.sh window PS2X_GS_BACKEND=hw PES6_SKIP_INTRO=title`):
  - Async presentation works in the window (`[gs:hw] async present`: shown = queued, none=0).
  - With `mc_to_match.txt`: menus and team select run at 50 fps; the stadium is reached and drawn correctly at 4–4.5 fps.
  - Keyboard (default keymap): arrows move the menu cursor; tested by sending real key events to the window.
    - GLFW on Win32 maps keys from the scan code. A synthetic key event with scan code 0 is ignored, so injection
      tools must pass the scan code.
  - Screenshots: `work/win/runs/winhw/window_menu.png`, `window_match.png`, `work/win/runs/winkey/keyboard_down.png`.
  - Note: `timeout` on `run.sh window` kills bash but not `pes6_headless.exe`; stop it with `taskkill //F //IM pes6_headless.exe`.
- **Switches:** `PS2X_GS_D3D12_NOROV=1` (plain UAV; measurement only, wrong output), `PS2X_GS_D3D12_DEBUG=1` (debug
  layer), `PS2X_GS_D3D12_TIMING=1` (GPU time for the `gpu=` statistic), `PS2X_GS_D3D12_OPT=0..3`,
  `PS2X_GS_D3D12_DUMP=<file>` (the HLSL source), `PS2X_GS_METAL_INFLIGHT` (batches in flight, default 3).
- **Tests outside the game:** `work/win/d3d12test/shadertest.cpp` compiles the shaders and initializes the device;
  `disasm.cpp` disassembles a cached `.cso`.

## Fast renderer on Direct3D 12 (7 December): `PES6_GS_RENDERER=fast`

- `work/win/harness/gs_fast_d3d12.cpp` ports `gs_fast_metal.mm` at scale 1:
  - Targets are R32Uint textures, read and written through ROVs in the pixel shader.
  - Pool of decoded textures; Load/Store/Decode/DecodeRT/Convert as compute kernels.
  - Page tracking and shadow decode copies, as on the Mac.
  - Presentation copies an async snapshot (readback buffer) to the CPU presenter.
  - Shaders are compiled with FXC like the exact device and cached as `%LOCALAPPDATA%\pes6-recomp\gs_fast_*.cso`.
- **Left out:** scale > 1, lean/skin/own/interp/final, menus, TEX_NATIVE, dedup and stale tracking. `GpuNanoseconds` returns 0.
- **Result:** works on the first run. Menus look right and run at ~49 fps; the stadium is drawn correctly.
  - Not checked bit-exact against the exact renderer.
- **Speed in the match** (headless, `mc_to_match.txt`):
  - Default: 2.5–3.4 fps at 14–17k prims per frame, the same as the exact device.
  - With `PS2X_VU1_THREAD=1`: 4–5 fps at 8.5k prims per frame and ~2.2 fps at 28k prims per frame (different scenes).
- **The renderer is not the limit.** The `PES6_WIN_PROFILE` profile shows one busy thread:
  - `VU1FastHost::runFast` and VU1Fast ops: ~45%.
  - `IopEmulator::runCpu` (the IOP is interpreted here; see the next section for the recompiled IOP): ~40%.
  - `D3D12FastRenderer::draw`: ~3%.
  - The other threads are idle.

## Recompiled VU1 and IOP on Windows (7 December)

- **IOP:**
  - `work/win/iopaot/iop_aot.dll` is built from `iop_aot.cpp`, generated on the Mac by `tools/iop_aot.py`.
  - The source came from the Mac over the LAN (sha256 471714ce...); it is not part of the package.
  - Build: `clang++ -std=c++20 -O2 -ffp-contract=off -I ext/PS2Recomp/ps2xIOP/include -shared -static -Wl,--export-all-symbols`.
  - Use: put the DLL next to the exe with `PES6_IOP_AUDIO_AOT=1`, or pass its path. It attaches AUDIO, LIBSD, SDRDRV and CRI_ADXI.
- **VU1:**
  - `work/win/vu1aot/vu1_aot.dll` is built from `work/vu1aot/vu1_aot.cpp`: `-O2 -ffp-contract=off` against `src/lib/vu`, then linked as above.
  - Compiling the 7.7 MB file takes 80 minutes on this PC.
  - Use: `PS2X_VU1_AOT=<dll>`. It loads 1301 pair addresses, both accurate and fast code.
  - Neither DLL imports anything from the exe, only the CRT.
- **Match, headless, `mc_to_match.txt`, fast renderer, all with `PS2X_VU1_THREAD=1 PS2X_VU1_MODE=fast`:**

  | | ~28k prims/frame | 10–18k prims/frame |
  |---|---|---|
  | no AOT | ~2.2 fps | 2.5–3.4 fps (run without the thread) |
  | + IOP AOT + `PES6_IOP_MODULES=min` | 3–4.3 fps | 4–7 fps |
  | + IOP AOT + VU1 AOT | 3.4–4.3 fps | 4–9 fps |

  - The IOP-only run shared the CPU with the VU1 compile, so the VU1 AOT gain over it (~10–20%) is uncertain.

## Native layer on the GPU (7 December): `PES6_NATIVE=all PES6_NATIVE_SKIN=all PES6_NATIVE_GPU=all`

Step 5 of the Mac's plan, done first because it is the one that matters for speed. It runs at x1 without our renderer
(NATIVE_PORT.md §2.10/§2.18 predate it).

- **What `gs_fast_d3d12.cpp` gained** (ported from `gs_fast_metal.mm`):
  - Shaders: `lean_vs`/`lean_fs` (the GPU's rasterizer and texture unit, then the GS pixel tests and blending through
    the same ROV read-modify-write as `fast_fs`; the texture is sampled first, in uniform control flow) and `lean_expand`
    (texture -> RGBA8). `native_skin` with the z clipper, in HLSL (no struct ternaries, no references).
  - Host side: `SubmitSkin` (resident meshes in a 16 MiB upload buffer), `SubmitStrip` -> `drawLean`, the
    `PES6_NATIVE_GPU=all` sprite and triangle routes, `leanEligible` (x1 only), lean textures kept across submits by
    decode generation + TEX0/TEXA/CLUT hash (256 MiB cache).
  - Root signature: + t6 (lean vertices / skin output), t7 SRV table (lean texture), s0 sampler table (8 samplers in a
    sampler heap), u4 UAV table (`lean_expand` output). The skin output is a default-heap buffer per submit (UAV for
    `native_skin`, then a non-pixel-shader resource for `lean_vs`).
  - Left out: the drawn-texture planes (scale > 1), lines as quads, wide/16:9, texture packs, menus, our renderer.
- **Gotcha:** a UAV barrier after every `native_skin` dispatch made it 3x slower (5-6 fps); the parts write separate
  ranges, so only the transition before the draws is kept.
- **Picture:** players, kits, numbers, stadium and crowd look right in the dumped frames (not bit-exact by design).
- **Match, realtime headless, `mc_to_match.txt`, both AOTs, VU1 thread:**
  - `PES6_NATIVE=all` (host transform, VU1 skipped for the objects): 9-21 fps (was 4-9).
  - `+ PES6_NATIVE_SKIN=all PES6_NATIVE_GPU=all`: 15-20 fps. All parts are transformed on the GPU (players 152k,
    stadium 159k parts, 24.7k z-clipped).
  - Deterministic (`PS2X_REALTIME=`, `mc_cross_all.txt`, 600 s, same switches), guest vblanks per host second
    (window from the frame dumps every 200 vblanks):

    | | entrance 4000-5400 | match 6400-10000 | match 6400-11600 | vblank reached |
    |---|---|---|---|---|
    | before (fast renderer only, no AOT) | 17 | 10.3 | - | 10058 |
    | native layer on the GPU | 29.8 | 32.1 | 34.9 | 15458 |

    (Linux 9950X3D, SW renderer: 50.3 / 47.2 / 43.2 and 23258; M3 session 35: 35.7 / 28.2 and 17858.)
  - The profile now shows the EE thread waiting about half the time and the GS thread in `win32u` (GPU waits): the
    integrated Vega 11 is the limit.
  - **Correction (later the same day):** the `win32u` time was not GPU waits. `PS2X_GS_FASTSTATS=1` (now prints a
    `[gs:fast] lean:` line) showed ~420 lean texture expansions per second with the 256 MiB cache always full, each a
    new `CreateCommittedResource`. Two fixes:
    1. Evicted lean textures go to a free list keyed by size and are reused once their fence has passed (no new
       allocations after the first minute). Match: mostly 25 fps (the game's own in-match rate), dips to 17-19.
    2. `PES6_TEX_NATIVE` (on by default, `=0` turns it off), ported from `gs_fast_metal.mm` unchanged: a texture whose
       pages can be read from local memory is known by a hash of its texels (`texContentHash`), its pool decode is
       made only when something reads the pool (`ensureDecoded`), and the lean cache key uses that hash (with TEX0's
       address bits masked, plus CLAMP and the texture size). The game reloading the same texture at a new address no
       longer costs a decode and an expansion. In the match: ~38 expansions/s instead of ~1500/s, and the realtime
       match holds 25.0 fps almost throughout (`PES6_TEX_NATIVE=0` on the same build: dips to 7, 15, 17, 19).
    - With `PES6_TEX_NATIVE` on, many more triangle fans reach the GPU path's eligibility check (up to ~7000/s in
      some stretches, vs. a handful with it off) and fall back to the emulated path. The Mac: these are the stadium
      light glares (NATIVE_PORT.md "Passo 4"), lean only with our own target by design (step 3 below); the higher
      count is most likely just that they used to be rejected earlier, not a visibility change.
    - `[gs:fast] lean fallback:` (with `PS2X_GS_FASTSTATS=1`) counts the fallbacks by reason and the textures known
      by content.

## Our renderer on Direct3D 12 (8 December): `PES6_RENDERER=own[:players][:msaa][:scene]`

Steps 1-2 of the Mac's plan (NATIVE_PORT.md 3.1), on top of the native layer on the GPU.

- **Step 1, `own:players`** (phase 1a): the lit model parts (part type 2/3, not shadows) are drawn with `own_vs`/`own_fs`:
  the game's light per pixel from the interpolated normal (native_skin already writes it into the vertex pads), float
  colour, then the same GS pixel pipeline as `lean_fs` (now `lean_core`, shared). Lean textures get a full mip chain
  when our renderer is on (`lean_mip`, a box filter per level through typed UAV loads of RGBA8, checked at start), and
  our parts sample them with 8x anisotropic samplers (sampler heap 8..11). The constants of the part come from the skin
  constants buffer (root SRV t8, index in b0 word 15).
- **Step 1, `:msaa`** (phase 1b): a run of our parts into the same target goes into a pass of its own with 4x MSAA
  (`PES6_OT_MSAA=2/4/8`) colour (RGBA8) and hardware depth (D32, the GS Z / zdiv, GEQUAL/GREATER), depth seeded from
  the GS Z (`own_zinit_fs`), PSOs per blend x Z test x Z write made when first needed; `own_comp` (compute) then puts
  the samples' mean over the GS pixel and their max depth into the GS Z where coverage >= 1/2. No resolve resources:
  the kernel reads the MSAA textures directly.
- **Step 2, `:scene`** (phase C) **differs from the Mac on purpose:** Metal draws the whole scene in an MSAA pass and
  reads the attachment in the fragment shader for the GS blend; D3D12 has no such read (and no MSAA UAVs on this
  driver). So the scene is drawn into a **supersampled copy** of the GS target and Z (R32_UINT UAVs, 2x2 by default,
  `PES6_SCENE_SCALE=1..4`) with exactly the same ordered read-modify-write as on the target itself: every GS test,
  blend, DATE, alpha-fail mode and frame format as in `lean_core` (which now divides the pixel by the scale for the
  scissor and the GS pixel, b0 word 14). A run starts at a model part and takes the following lean draws into the
  same target; `scene_seed` copies the target in, `scene_resolve` writes the samples' mean back (exact where the samples
  agree) and their max Z. Costs four times the fragments of those draws.
- **Realtime match (`mc_to_match.txt`)**: 25.0 fps almost throughout with `own:players:msaa:scene`, the same as without our
  renderer (the game's own in-match rate). Pictures: smooth lighting and antialiased edges on the players, glares and
  stadium as before.

- **Deterministic (`mc_cross_all.txt`, not realtime, vblanks/s over vblanks 6400-10000 / 6400-11600)**: `own` 40.9 / 40.6,
  `own:players:msaa:scene` 41.9 / 41.6 (32.1 before the texture fixes of the same day). The scene pass costs nothing
  measurable here.
- **Step 3, minimal (`PES6_OWN_TARGET=1 PES6_WIDE=1`, with `:scene`)**, as the Mac proposed: no FINAL / PRESENT_FRAME /
  GS_NORASTER / INTERP / neural.
  - The scene copy of the frame target is kept between frames (`m_hiT`, its colour/Z copies and the ref copies the
    resolve leaves), so the window can show it instead of the GS frame. Each scene run patches into it what changed in
    the target since the last resolve.
  - When the frame target is read for the display (its DecodeRT), `ot_rgba` writes our copy as RGBA8 into a buffer:
    what was drawn into the target since the last resolve (the HUD, at the GS resolution, stretched as accepted) comes
    from the target, everything else from our copy. The buffer goes to one of 3 readback slots.
  - At fence completion the slot itself is handed to the window as the hi-res picture (`gsHwPublishHiResView`, no CPU
    copy; the shown slot stays out of use until the next one replaces it), plus `gsHwSetScale(2)`. If nothing has
    been published for 250 ms (menus, other targets), the window goes back to the GS picture (`gsHwSetScale(1)`).
  - With `PES6_WIDE` the copy is `visible rows x S` high and 16:9 wide (`PES6_WIDE_ASPECT`), e.g. 1820x1024 at S=2
    for the 512 visible rows. The game draws the wider view itself through the existing projection override
    (`recomp/runtime/pes6_camera.cpp`, the same `PES6_WIDE`). `PES6_OT_MAXH` (default 1080) caps the copy's height.
  - One runtime change: the window keeps the hi-res picture's own aspect (`ps2_runtime.cpp`, see Source changes).
  - Diagnostics: `PES6_OT_NORB=1` skips the window copy entirely.
- **Window, Radeon Vega 11 (the Scatolotto's integrated GPU), `mc_to_match.txt`, fps of the match's play phase.**
  The game's in-match rate here is 50 fps; the loading screens before kickoff run at 25.

  | configuration | fps |
  |---|---|
  | native layer, without our renderer | 48-50 |
  | `own:players:msaa:scene` (window shows the GS frame) | 45-48 |
  | `+ OWN_TARGET + WIDE`, scene kept, no window copy (`PES6_OT_NORB`) | 40-47 |
  | `+ OWN_TARGET + WIDE`, first version (a CPU copy of every picture) | 31-36 |
  | the same with `PES6_OT_MAXH=720` | 35-40 |
  | `+ OWN_TARGET + WIDE`, the picture handed over without a copy (current) | 40-49, mostly 41-46 |

  The integrated GPU shares memory bandwidth with the CPU. What is left of the cost is the supersampled wide scene
  (about 4 fps) and the 7.5 MB readback per picture (about 2 fps). Pictures (`runs/hot1/frames/hframe_*.png`,
  headless): 16:9, the HUD in place, sharp players.
- **Where the time goes (8 December, window, `own:players:msaa:scene` + OWN_TARGET + WIDE at `PES6_SCENE_SCALE=1`).**
  Measured with `PES6_WIN_PROFILE`, two snapshots (at 200 s and 320 s) subtracted, so only the match counts. The match
  runs at 35-50 fps, a mean of 37-42 depending on the run.
  - EE thread: 83% busy. Of its time: game code 40%, EE dispatch/scheduler 9%, native layer CPU prep 8%
    (`objectPrepare`, `buildSkin`), memcpy etc. 5%, IOP AOT 4%, VU1 AOT under 1%. This is the limit.
  - Window thread: 77% busy, nearly all in the GS picture's CPU conversion (`PresentFromLocalMemory`, `ReadCT16S`,
    `CopyFrameToHostRgba`, through the async presentation's `PresentInPlace`). That picture is not drawn while the
    window shows ours.
  - GS thread: 50% busy (`WriteRow` 12%, the D3D12 renderer 10%, `ReadTexture` 5%). The GPU is not the limit at 1x.
  - `PES6_OT_SKIP_GS=1` (opt-in, `gs_fast_d3d12.cpp` `Present`): while our picture is shown, the GS picture is not
    converted. The displayed pages are still queued and read back, and the last converted picture is returned again.
    The window thread drops to ~10% busy, **but the game's frame rate falls to a mean of 27-29 fps** (three runs, with
    two variants of the skip; the control run without it: 37). The cause is not found yet: probably the timing between
    the window's presentation and the game's own 50/25 fps choice. So it stays off. A first try in
    `ps2_runtime.cpp`, which skipped the whole latch, did the same and was reverted.
  - **Follow-up (same evening): an A/B test at `PES6_SCENE_SCALE=2`, two 300 s runs back to back, with and without the
    skip. Both give ~30 fps in the match.**
    - The earlier gap does not reproduce. It was run-to-run variance.
    - The real finding: the PC is on the Windows **"Power saver"** plan. `typeperf` (`% Processor Performance`) puts the
      CPU at 31-40% of its nominal speed for the whole run, about 1.1-1.4 GHz.
    - `PS2X_PACING_STATS=1` shows the scheduler sleeping about 0% of the time, so the EE runs flat out. Guest vblanks
      still arrive at about 50/s, so the game drops rendered frames.
    - **9 December: at the user's request, the plan was switched to "High performance"
      (`powercfg /setactive 8c5e7fda-e8bf-4a96-9a85-a6e23a8c635c`).** The CPU now runs at 97-98% performance.
    - The match runs at a **flat 50 fps** at both `PES6_SCENE_SCALE=2` and `=1`, with 300 s runs.
    - The scheduler now sleeps 30% of the time at 2x and 43% at 1x, so the EE has headroom.
    - Earlier profiles and fps numbers in these notes were taken on "Power saver" (CPU at about 1/3 speed). Compare new
      measurements only with ones on the same plan.
  - `gs:fps` counts game frames (`gs_stats_backend.cpp`: the display copy's first sprite into FBP 0x80).

- Not done (the user decides): step 4 (HUD/menus in our renderer, NORASTER), FINAL, presentation without the readback
  (D3D12 to OpenGL sharing).

### Recording footage (9 December)

- **`PES6_REC=<file.raw>`** (opt-in): new harness file `win_recorder.cpp`, plus one call in `gs_fast_d3d12.cpp`'s
  publish callback (`pes6RecFrame`). It records our published picture as raw RGB frames, each with a timestamp.
  - By default the frames are 2x2 box-averaged: the 1820x1024 picture at 2x is stored at 910x512, about 3.6 GB a
    minute.
  - Options: `PES6_REC_FROM` (seconds after start), `PES6_REC_SECS`, `PES6_REC_HALF=0` (full size).
  - The callback copies the picture only while recording.
- **`work/win/rec/rawenc.exe <in.raw> <out.mp4> [fps] [kbps]`** encodes the raw file afterwards: constant 50 fps,
  H.264 through Media Foundation, NV12 converted by the tool. A minute takes a few seconds.
- What did not work:
  - Encoding in real time inside the game (MF, RGB32 or our own NV12 at 720p) dropped the game from 50 to 25-28 fps
    on this 4-core CPU.
  - Grabbing the screen (`work/win/rec/winrec.exe`, GDI) cost 22 ms a frame. It also captured whatever window was on
    top.
  - Raw frames keep the game at 48-50 fps.
- `work/win/rec/footage_pad.txt` is `mc_to_match.txt` plus kick-off, run, pass and shoot presses from vblank 9000.
  Without it the match stays at the kick-off.
- Result: `C:\pes6\partita_1min.mp4`, 60 s of a match at 2x, 910x512, 50 fps, 57 MB, no audio.

## Toolchain (what worked)

- **llvm-mingw 20261202** (clang 23.1.7, target `x86_64-w64-windows-gnu`, UCRT, libc++, lld), the portable zip from
  github.com/mstorsjo/llvm-mingw, unpacked in `work/win/llvm-mingw-20261202-ucrt-x86_64`. Why not clang-cl + MSVC:
  the VS 2019 Community on this PC is a broken install (an MSVC 14.28 folder with no compiler/headers/libs), and the
  VS 2017 Build Tools STL (14.16) has no C++20 (`std::bit_cast` is used all over `ps2_runtime_macros.h`).
  A MinGW target also keeps the Linux recipe almost as is (static `.a`, `--start-group`, winpthreads).
- CMake 4.4.4 (winget `Kitware.CMake`; needs `-DCMAKE_POLICY_VERSION_MINIMUM=3.5` for old subprojects), Ninja (winget),
  Python 3.12 (winget, for the disc tools), LLVM 23.1.7 (winget, installed but not used in the end).
- zlib 1.3.1 (ps2_runtime does `find_package(ZLIB REQUIRED)`): `work/win/zlib-src` -> static `work/win/zlib-install`.
- x86 flags: `-march=native` (no sse2neon), as in the Linux trial. The runtime is built with it **plus
  `-ffp-contract=off`** (needed for the D3D12 device to match the software GS exactly, see above). The harness objects
  are still `-msse4.1 -mssse3`: build.sh now says `-march=native`, and a reconfigure would rebuild all 718.
- The exe is self-contained: imports only system DLLs + the UCRT (`api-ms-win-crt-*`, part of Windows 10).

## How to build (Git Bash)

    bash work/win/build.sh zlib      # ~1 min
    bash work/win/build.sh runtime   # ps2_runtime + ps2_iop + raylib 5.5 (fetched), ~5 min
    bash work/win/build.sh harness   # 718 steps, 29 min at -j6 on the 3400G

Runtime configured like the Linux trial: `PS2X_BUILD_RECOMP/ANALYZER/TEST/STUDIO=OFF`, `PS2X_ENABLE_DEBUG_UI=OFF`,
`PS2X_ENABLE_FFMPEG=OFF`, `PS2X_ENABLE_SCCACHE=OFF`, `PS2X_ENABLE_AGRESSIVE_LOGS=OFF`. `CMAKE_CXX_FLAGS` for both the
runtime and the harness: `-msse4.1 -mssse3 -include work/win/win_compat.h -isystem work/win/include`.

## Files added (all under work/win/, plus this file)

- `build.sh`: the build steps above.
- `harness/CMakeLists.txt`: Windows variant of the harness CMake (from `work/linux/harness`): globs `recomp/runtime`
  (minus `pes6_stereoview.cpp`) and `recomp/game`, `PES6_NATIVE_LAYER=1`, game/native files `-O2 -ffp-contract=off` as on
  the Mac, archives in `--start-group`, `-static`, Windows libs (winmm gdi32 user32 shell32 opengl32 ole32 advapi32
  ws2_32 pthread), 64 MB main-thread stack (`--stack`; Windows' default is 1 MB).
- `harness/pes6_stereoview_stub.cpp`: `installStereoview` / `stereoviewHeadLook` / `stereoviewOn` that do nothing.
- `harness/apple_stubs.cpp`: the 19 symbols defined only in the macOS runtime files (`gs_fast_metal.mm` presenter
  and AVFoundation movies `gsHw*`, `ps2_neural.mm` `ps2Neural*`, `ps2xFlightRecRequest`), all answering "not there".
- `harness/win_math.cpp`: fast `lroundf`/`lround` (same results) overriding the UCRT ones.
- `harness/win_diag.cpp`: `PES6_WIN_THROWSTATS=<s>` (EE exception transfer counts) and `PES6_WIN_PROFILE=<file>`
  (sampling profiler: thread RIP histogram with module names; symbolize with llvm-nm, see notes in the file).
  It also calls `timeBeginPeriod(1)` at startup (`PES6_WIN_TIMER=0` turns it off); no measurable effect so far.
- `run.sh`: `prep <iso>` (disc files + boot ELF), `run <name> <secs> [env]` (headless), `window [env]`.
- `d3d12test/rovtest.cpp`: the D3D12 ROV trial (build: `clang++ -O2 rovtest.cpp -static -ld3d12 -ldxgi -ld3dcompiler`).
- `harness/gs_d3d12_device.cpp`: the Direct3D 12 GS device (see above); harness CMake adds it, the private
  `src/lib/gs/hw` include directory for that file only, and `d3d12 dxgi d3dcompiler`.
- `harness/gs_fast_d3d12.cpp` (7 December): the fast renderer on Direct3D 12 (see "Fast renderer" below); in the
  harness CMake with the same include/`-O2` properties as `gs_d3d12_device.cpp`. `apple_stubs.cpp` no longer defines
  `gsFastRendererWanted` (this file does).
- `d3d12test/heaptest.cpp` (existing-heap and UMA probe), `shadertest.cpp`, `disasm.cpp`.
- `win_compat.h` (force-included): `setenv`/`unsetenv` on `_putenv_s`, `mkdir(path, mode)` on `_mkdir`.
- `include/dispatch/dispatch.h`: `dispatch_apply_f` + `dispatch_get_global_queue` on `std::thread`
  (`gs_hw_renderer.cpp` includes libdispatch unconditionally; `gs_cpu_backend.cpp` already guards it).
- `include/dlfcn.h`: `dlopen`/`dlsym`/`dlerror`/`dlclose` on `LoadLibrary`/`GetProcAddress` (VU1 and IOP AOT loaders;
  both tested on 7 December, see "Recompiled VU1 and IOP").

## Source changes (6 files, minimal #ifdef; plus the harness-only win_recorder.cpp)

- `ext/PS2Recomp/ps2xRuntime/src/lib/ps2_runtime.cpp` (8 December): with `PES6_OWN_TARGET` the window keeps the hi-res
  picture's own aspect (16:9 with `PES6_WIDE`) instead of the GS frame's. Original in
  `work/win/orig/ps2xRuntime/src/lib/ps2_runtime.cpp`.

```diff
--- a/ext/PS2Recomp/ps2xRuntime/src/lib/ps2_runtime.cpp
+++ b/ext/PS2Recomp/ps2xRuntime/src/lib/ps2_runtime.cpp
@@ -3183,7 +3183,14 @@
         const float screenHeight = static_cast<float>(GetScreenHeight());
         // pes6-recomp patch: PS2X_ASPECT_43=1 shows the frame at 4:3 (the PS2's TV aspect) instead of square pixels
         static const bool aspect43 = std::getenv("PS2X_ASPECT_43") != nullptr;
+#ifdef _WIN32
+        // pes6-recomp (Windows, PES6_OWN_TARGET of gs_fast_d3d12.cpp): the hi-res picture keeps its own aspect (16:9 with
+        // PES6_WIDE), not the GS frame's
+        const float hiAspect = (g_hiTexShown && g_hiTexH != 0u) ? float(g_hiTexW) / float(g_hiTexH) : 0.0f;
+        const float shownWidth = hiAspect > 0.0f ? srcHeight * hiAspect : (aspect43 ? srcHeight * 4.0f / 3.0f : srcWidth);
+#else
         const float shownWidth = aspect43 ? srcHeight * 4.0f / 3.0f : srcWidth;
+#endif
         const float scale = std::min(screenWidth / shownWidth, screenHeight / srcHeight);
         const float dstWidth = shownWidth * scale;
         const float dstHeight = srcHeight * scale;
```

- Same file (9 December): **F11 toggles full screen** in the window loop, inside an `#ifdef _WIN32` block just before
  `BeginDrawing()`.
  - The monitor is switched to 1920x1080 by default. `PES6_FULLSCREEN_RES=WxH` picks another mode;
    `PES6_FULLSCREEN_RES=native` keeps the desktop's resolution.
  - Why: on the 4K desktop, the maximized window made the Vega 11 scale every frame to about 3840x2000, and play was
    no longer smooth. A small window was smooth. In full screen at 1080p the monitor does the scaling for free.
  - Alt+Enter is not used, because Enter is START.
  - F11 again restores the window's size, and maximizes it again if it was maximized.
  - Tested by sending F11 twice: the desktop went 3840x2160 → 1920x1080 → 3840x2160. The monitor offers 1080p only at
    60 Hz, so the 50 fps vs 60 Hz judder remains.
  - 10 December: F11 also asks for **50 Hz**, to match the game's 50 fps. `PES6_FULLSCREEN_HZ=n` picks the rate; `=0`
    keeps the driver's default (60 Hz). EnumDisplaySettings lists 1920x1080 at 50, 59 and 60 Hz.
    - The rate is set with `glfwSetWindowMonitor(glfwGetCurrentContext(), glfwGetWindowMonitor(...), 0, 0, w, h, hz)`
      right after `ToggleFullscreen()`. The GLFW functions are declared `extern "C"` at the top of the file, under
      `#ifdef _WIN32`.
    - The first version passed raylib's `GetWindowHandle()` to GLFW and crashed. On Windows that call returns the
      HWND, not the `GLFWwindow*`. Fixed with `glfwGetCurrentContext()`, which works because the window thread owns
      the context.
    - The log prints `[window] full screen 1920x1080 at 50 Hz`. A WMI query still read 59 Hz, so the 50 Hz switch
      is not confirmed.
  - 10 December: **V-Sync** on Windows. `PES6_VSYNC` is on by default (`=0` turns it off). With it on, the window uses
    `FLAG_VSYNC_HINT` and `SetTargetFPS(0)`; with it off, `SetTargetFPS(60)` as before. A/B: 49.9-50.4 fps with
    V-Sync, against about 49.5.
  - 10 December: `PES6_WIN_PACE=1` prints `[win:pace]` window frame-time statistics every 5 s, after `EndDrawing()`.

- `ext/PS2Recomp/ps2xRuntime/src/lib/ps2_memory.cpp` (7 December): on Windows, GS local memory comes from
  `VirtualAlloc`/`VirtualFree` instead of `_aligned_malloc`, so the D3D12 device can wrap it without a copy (still
  64 KiB aligned and zeroed). Belongs in `recomp/patches/ps2recomp-local.patch`.

```diff
--- a/ext/PS2Recomp/ps2xRuntime/src/lib/ps2_memory.cpp
+++ b/ext/PS2Recomp/ps2xRuntime/src/lib/ps2_memory.cpp
@@ -13,6 +13,15 @@
 uint32_t *g_ps2xGifStatFastSlot = nullptr; // pes6-recomp: the same slot for EeScheduler::checkpointDue's fast path
 #include <cstdlib>
 #include <new>
+#ifdef _WIN32 // pes6-recomp: VirtualAlloc for GS local memory
+#ifndef WIN32_LEAN_AND_MEAN
+#define WIN32_LEAN_AND_MEAN
+#endif
+#ifndef NOMINMAX
+#define NOMINMAX
+#endif
+#include <windows.h>
+#endif
 
 namespace
 {
@@ -20,7 +29,9 @@
     uint8_t *allocGsVram(size_t size)
     {
 #ifdef _WIN32
-        return static_cast<uint8_t *>(_aligned_malloc(size, 65536));
+        // pes6-recomp (Windows): VirtualAlloc, so the Direct3D 12 GS device can wrap it without a copy
+        // (ID3D12Device3::OpenExistingHeapFromAddress refuses heap memory); 64 KiB aligned, zeroed
+        return static_cast<uint8_t *>(VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
 #else
         return static_cast<uint8_t *>(std::aligned_alloc(65536, size));
 #endif
@@ -28,7 +39,8 @@
     void freeGsVram(uint8_t *p)
     {
 #ifdef _WIN32
-        _aligned_free(p);
+        if (p)
+            VirtualFree(p, 0, MEM_RELEASE);
 #else
         std::free(p);
 #endif
```


- `recomp/runtime/pes6_iopmods.cpp` (updated 7 December): `<mach-o/dyld.h>` only off Windows. On Windows `<dlfcn.h>` is
  the `work/win/include` shim. `PES6_IOP_AUDIO_AOT=<dll>` loads the recompiled IOP modules (`=1` means
  `iop_aot.dll` next to the exe). The first version printed "not supported"; the current diff is in its own block below.
- `recomp/runtime/pes6_camera.cpp`: CoreGraphics only on Apple; `PES6_WIDE_ASPECT=auto` stays 16:9 elsewhere.
- `ext/PS2Recomp/ps2xRuntime/src/lib/gs/hw/gs_hw_renderer.cpp`: `PS2X_GS_VERIFY` shadow VRAM with `_aligned_malloc` on
  Windows (no `aligned_alloc`; the buffer is never freed). Belongs in `recomp/patches/ps2recomp-local.patch`.

```diff
--- a/recomp/runtime/pes6_iopmods.cpp
+++ b/recomp/runtime/pes6_iopmods.cpp
@@ -17,8 +17,10 @@
 #include "runtime/ee_scheduler.h"
 #include "ps2x/iop/iop_aot.h"
 
-#include <dlfcn.h>
+#include <dlfcn.h> // Windows: work/win/include/dlfcn.h (LoadLibrary)
+#ifndef _WIN32
 #include <mach-o/dyld.h>
+#endif
 #include <cstdio>
 #include <cstdlib>
 #include <cstring>
@@ -124,6 +126,10 @@
         if (!e || !*e || std::strcmp(e, "0") == 0)
             return;
         std::string path = e;
+#ifdef _WIN32 // Windows build: =1 is iop_aot.dll, found next to the exe by LoadLibrary
+        if (path == "1")
+            path = "iop_aot.dll";
+#else
         if (path == "1")
         {
             char exe[4096];
@@ -151,6 +157,7 @@
                 return;
             }
         }
+#endif
         void *h = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
         using ListFn = const ps2x_iop_aot_module *const *(*)(uint32_t *);
         ListFn list = h ? reinterpret_cast<ListFn>(dlsym(h, "ps2x_iop_aot_modules")) : nullptr;
```

```diff
diff --git a/recomp/runtime/pes6_camera.cpp b/recomp/runtime/pes6_camera.cpp
index 7559471..2da4a4c 100644
--- a/recomp/runtime/pes6_camera.cpp
+++ b/recomp/runtime/pes6_camera.cpp
@@ -19,5 +19,7 @@
 #include <cstdlib>
 #include <cstring>
+#ifdef __APPLE__
 #include <CoreGraphics/CoreGraphics.h>
+#endif
 #include <iostream>
 #include <string>
@@ -59,8 +61,10 @@ namespace
                 if (std::strcmp(a, "auto") == 0)
                 {
+#ifdef __APPLE__ // elsewhere "auto" stays 16:9
                     const CGDirectDisplayID d = CGMainDisplayID();
                     const size_t w = CGDisplayPixelsWide(d), h = CGDisplayPixelsHigh(d);
                     if (w && h)
                         v = double(w) / double(h);
+#endif
                 }
                 else if (std::sscanf(a, "%lf:%lf", &x, &y) == 2 && x > 0.0 && y > 0.0)
diff --git a/ext/PS2Recomp/ps2xRuntime/src/lib/gs/hw/gs_hw_renderer.cpp b/ext/PS2Recomp/ps2xRuntime/src/lib/gs/hw/gs_hw_renderer.cpp
index c1f6824..13dd3b8 100644
--- a/ext/PS2Recomp/ps2xRuntime/src/lib/gs/hw/gs_hw_renderer.cpp
+++ b/ext/PS2Recomp/ps2xRuntime/src/lib/gs/hw/gs_hw_renderer.cpp
@@ -243,5 +243,9 @@ void GSHwRenderer::Initialize(uint8_t *vram, uint32_t vramSize)
     if (vram && std::getenv("PS2X_GS_VERIFY") && !m_shadow && !m_isShadow)
     {
+#ifdef _WIN32 // never freed; Windows has no aligned_alloc
+        m_shadowVram = static_cast<uint8_t *>(_aligned_malloc(vramSize, 65536));
+#else
         m_shadowVram = static_cast<uint8_t *>(std::aligned_alloc(65536, vramSize));
+#endif
         std::memcpy(m_shadowVram, vram, vramSize);
         if (std::strcmp(std::getenv("PS2X_GS_VERIFY"), "gpu") == 0)
```

- `ext/PS2Recomp/ps2xRuntime/src/lib/gs/gs_frontend.cpp` (7 December): the `PES6_GS_RENDERER=fast` switch is compiled
  on Windows too, so `gsFastRendererWanted()` / `GSFastRenderer::Create()` from `gs_fast_d3d12.cpp` are reached.
  Original saved in `work/win/orig/ps2xRuntime/src/lib/gs/gs_frontend.cpp`.

```diff
--- a/ext/PS2Recomp/ps2xRuntime/src/lib/gs/gs_frontend.cpp
+++ b/ext/PS2Recomp/ps2xRuntime/src/lib/gs/gs_frontend.cpp
@@ -159,7 +159,7 @@
         else
             std::fprintf(stderr, "[gs] PS2X_GS_BACKEND=%s: no hardware device here, using the software renderer
", which);
     }
-#ifdef __APPLE__
+#if defined(__APPLE__) || defined(_WIN32) // pes6-recomp (Windows): the fast renderer on Direct3D 12 (work/win/harness/gs_fast_d3d12.cpp)
     // pes6-recomp patch (session 45): PES6_GS_RENDERER=fast selects the fast renderer prototype (gs_fast_renderer.h)
     // instead of the exact one chosen above (which is only constructed here, not started); "accurate"/unset = exact
     if (gsFastRendererWanted())
```
