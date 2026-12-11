# Web port (WebAssembly and WebGPU), 10-11 December

Goal of phase 0: does the whole game build to WebAssembly, and how big and how fast is it, before any graphics work.
Sources in `web/`; output in `work/web/` (never committed); Emscripten SDK in `work/emsdk` (1.6 GB).

## Build

`web/build.sh runtime` then `web/build.sh harness` (all 23 images). Emscripten (emsdk latest, Node 24.21).

- **No shared source changed.** It follows the Windows port: the SSE intrinsics of the runtime and the generated code
  compile through Emscripten's SSE-on-WebAssembly-SIMD headers (`-msimd128 -msse4.1 -mssse3`); `-pthread`;
  `-fwasm-exceptions` (the EE dispatcher throws); `-ffp-contract=off`.
- Shims in `web/include`: `dispatch/dispatch.h` (serial `dispatch_apply_f`) and `mach-o/dyld.h`
  (`_NSGetExecutablePath` fails, callers fall back to `.`).
- Stubs: `windows/harness/apple_stubs.cpp` and `pes6_stereoview_stub.cpp` reused as they are, plus
  `web/harness/web_stubs.cpp` (`gsFastRendererWanted` = false: software GS only).
- Runtime: raylib with `PLATFORM=Web`; zlib from Emscripten's port (`embuilder build zlib`).
- Link: pthread pool of 16, 64 MB main stack, 32 MB pthread stacks, 1 GB initial memory that can grow to 4 GB.
- Node only (`PES6_WEB_ENV=node`): `-sNODERAWFS=1` (real file system) and `web/harness/node_env.js` (copies the
  process environment into `getenv`).
- Time on the M3: runtime about 1 minute; harness **4 minutes** (6 jobs; native: 9-25 minutes).

## Size

| | Bytes |
|---|---|
| `pes6_headless.wasm` | 243 MB |
| gzip -6 | 30.1 MB |
| **brotli -9** | **19.5 MB** |
| `pes6_headless.js` | 0.45 MB |

Native arm64 binary: 199 MB.

## Speed (M3, Node 24, software GS)

Same conditions for both: deterministic guest time (`PS2X_REALTIME=`), software GS with 3 bands (`PS2X_GS_THREAD=1
PS2X_GS_BANDS=3`), `mc_cross_all.txt`, private copy of `mc0/`, 90 s. Native: `work/harness-build-aistudy`.

| | Vblanks in 90 s | GS fps in the menus | Audio produced |
|---|---|---|---|
| Native arm64 | 4,358 (match entrance reached) | 41-50 | 97% of real time |
| **WebAssembly in Node** | **3,458** (still in the menus) | **26-31** | **77% of real time** |

- WebAssembly runs at about **0.65-0.8x native**. The software rasterizer dominates the menus; a browser version would
  draw through WebGPU instead, as the Mac (Metal) and Windows (D3D12) builds do.
- Runs: `work/web/runs/first` (WebAssembly), `work/web/runs/native`.

## Phase 1: browser page (10 December) [measured]

The game runs in Chromium from a page. Files:
- `web/page/index.html` and `pes6.js`: the page.
- `web/page/audio_worklet.js`.
- `web/harness/web_main.cpp`: the entry point.
- `web/serve.py`: the development server, with the COOP/COEP headers that SharedArrayBuffer needs.

Run it with `web/serve.py [port] [--iso <path>]` and open `http://localhost:8642/`.

- **Second executable `pes6_web`**, alongside the Node one; both share one object library, so the generated code is
  compiled once.
  - `-sPROXY_TO_PTHREAD`: `main()` runs in a pthread and the browser's main thread stays free.
  - `-sWASMFS` with the OPFS backend mounted at `/opfs`.
  - `-sMODULARIZE` (`createPes6`).
  - `recomp/harness/main.cpp` is compiled with `main` renamed to `pes6_main` (`PES6_WEB_PAGE`) and calls
    `pes6WebAttach(runtime)`: the only change to it.
- **The ISO.**
  - The user picks it once. It is copied into OPFS, the browser's private storage: 1.5 GB in 3.2 s.
  - `pes6.js` extracts with a small ISO9660 reader: `SYSTEM.CNF`, `ROMLIST.DIR`, `OVER.AFS` and `IOP/*` into
    `/opfs/disc`, and the boot ELF with one program header, as `recomp/tools/mk_boot_elf.py` does.
  - The memory card is `/opfs/mc0` and persists.
  - Development: `?iso=pes6.iso` fetches it from the server (`--iso`), `?autostart` starts at once, and
    `?env=NAME=VALUE,...` passes options.
- **Picture.** A presenter thread latches the GS presentation frame at each new vblank (as the headless loop's
  `PS2X_HEADLESS_PRESENT` does) into a double buffer in shared memory. Each animation frame, the page copies it to a 2D
  canvas.
- **Pad.**
  - Keyboard (the Mac window's keys) and the Gamepad API (standard mapping) are written into shared memory.
  - The presenter thread hands them to the pad override (`setPadOverrideStateFor`).
- **Audio.**
  - `pes6_audio.cpp` under `__EMSCRIPTEN__` + `PES6_WEB_AUDIO`: speakers on without raylib, and
    `pes6WebAudioPull` exposes its speaker callback, which does the drift resampling.
  - A pump thread keeps 64 ms in a ring buffer in shared memory, which an `AudioWorkletNode` plays (48 kHz).
  - Measured: 100% of real time, 0 underruns, about 100 ms queued, stable.
- **First run on an empty memory card:**
  1. the memory card dialog;
  2. "Game Level";
  3. the menus, the match entrance and the match, with keyboard input (cross pressed every 2-3 s by the test).

## Phase 2: WebGPU GS device (11 December) [measured]

`web/harness/gs_webgpu_device.cpp` (C++, GS thread) + `web/page/gs_webgpu.js` (WebGPU, browser main thread) +
`gs_common.wgsl` (generated at build). This is a device for the unchanged hardware GS renderer (`gs_hw_renderer.cpp`,
`PS2X_GS_BACKEND=hw`), like `gs_metal_device.mm` and the D3D12 one.

- **No ROV or interlock in WebGPU, so it is a compute rasterizer.**
  - Each primitive arrives as an axis-aligned quad (6 vertices, clipped to the scissor), and the per-pixel code
    decides exact coverage itself.
  - The device bins each segment's quads into 8x8 tiles in submission order.
  - One workgroup per tile, one invocation per pixel: it walks its tile's quads in order and calls `gs_fragment`.
  - One invocation owns one pixel position for the whole segment, so the order per pixel is the submission order,
    exactly what raster order groups give.
  - 16-, 8- and 4-bit stores are atomic and/or, because neighbouring pixels share a word.
  - Segments are separate dispatches, which WebGPU orders.
- **Shader.**
  - `web/tools/gs_wgsl.py` translates `gs_hw_shader_common.h` + the fill rule of `gs_fill_rule.h` (the C subset
    written for MSL/GLSL) to WGSL: 838 lines.
  - It handles ternaries as `select`, mutable parameters as local copies, declarations, single-statement bodies,
    reserved words (`as`), and parentheses around comparisons in arguments.
  - The page adds the constants and `GS_SWZ_OFF` from the renderer's shader defines, and the kernel.
  - Compiled without errors in Chromium on Metal. SwiftShader drops the device on this pipeline, so the tests use
    `--enable-gpu --use-angle=metal`.
- **Threads.**
  - WebGPU objects live on the browser's main thread.
  - `Submit` builds one malloc'd block (quads, states, records, CLUT, staging, tiles, lists, segments) and posts it with
    `MAIN_THREAD_ASYNC_EM_ASM` (FIFO); the page uploads, dispatches and frees it.
  - `WaitIdle` posts a readback of the 4 MB local memory and sleeps on a futex until the page has copied it back; the
    next `Submit` uploads it again.
  - Presentation: `QueueSnapshot` / `LatestSnapshot`, three slots copied asynchronously. The presenter thread enables
    `gsHwSetAsyncPresentation`.
- **Results** (M3, headless Chromium on Metal; `PS2X_GS_OPSTATS=fps` game frames):

  | | Menus | Match entrance (stadium) | Match |
  |---|---|---|---|
  | Software GS in the browser | 15-20 | ~13 | - |
  | WebGPU device, synchronous presentation | 46 | 8 | - |
  | WebGPU device, asynchronous presentation | 50 | 9 | - |
  | **+ native layer (`PES6_NATIVE=all`), the page's default** | **50** | **25** | **50** |

  - The picture is correct in menus, tunnel, stadium and the match (HUD, radar, transparencies).
  - Not compared bit for bit with the CPU renderer.
- **The GPU is not the limit.** With the dispatches skipped (`?gsnull`, measurement only), the game ran at the same
  9 fps in the stadium. The limit was the EE/VU1 work in WebAssembly; the native layer takes the VU1 model work off it.
  `PS2X_VU1_THREAD=1` helps less and unevenly (11-45 fps).
- **Defaults of the page** (`web_main.cpp`, all overridable with `?env=`): `PS2X_GS_BACKEND=hw` (the software GS if the
  page has no WebGPU), `PES6_NATIVE=all`, `PES6_SKIP_INTRO=title`, `PS2X_GS_THREAD=1`, `PS2X_GS_BANDS=3`.

## Play-test in a real Chrome window (11 December) [measured, cause open]

The user played in a normal Chrome window (M3, on battery, Low Power Mode off, WebGPU "Hardware accelerated" on
Metal). The picture freezes for seconds, then jumps forward; the sound keeps going.

- **Morning trace** (DevTools Performance, 20 s of menus; wasm names from a `--profiling-funcs` relink of the same
  build in `work/web/prof/`, function bodies identical):
  - EE thread: 75% in `EeScheduler::processPendingEvents` → `condition_variable::wait_until`, the pacing sleep
    (guest ahead of the host clock): the game had headroom.
  - Presenter thread: 84% asleep, 9% `GSCpuBackend::CopyFrameToHostRgba`, 4% `PresentFromLocalMemory`.
  - Audio pump and one more worker: `this_thread::sleep_for` (`_do_futex_wait`, a real sleep, not a spin).
  - Page main thread: 93.5% idle; rAF 60/s for the whole trace; compositor ~47 frames/s, submit-to-presentation
    24 ms. GPU process: short tasks only.
  - This trace shows no stall anywhere; whether the picture froze during it is not known.
- **Live measurement** (Claude in Chrome, timers wrapped around `mapAsync`/`submit`, the HUD sampled every second):
  - Normal stretches: 50 vblanks/s, HUD 47-50 fps, `mapAsync` of the 4 MB snapshot 1-5 ms median, max 34 ms, never
    more than 2 in flight.
  - One freeze, menus, 288-304 s: the game kept going (vblank +879 in 17 s), `mapAsync` kept completing 50 times a
    second (9-14 ms), the page's timers kept firing, but the **HUD text did not change for 16 s**. The HUD is
    written only by the rAF `tick` (`pes6.js`), so **`requestAnimationFrame` did not run for 16 s**; it then
    resumed (1.6 fps reported for that second).
  - The page tab was visible at the samples before and after; not sampled during the freeze.
- **Not consistent yet:** the user reports that during freezes key presses are heard at once (menu sounds) while the
  picture comes seconds later. The pad state is sent to the game from the same `tick`, so with rAF stopped no key
  would reach the game. Either the freezes the user saw were of another kind, or keys were not pressed during the
  measured one. Next measurement must log key sends too.
- **Earlier wrong guesses** (kept for the record): busy-wait spinning (it is a real sleep); slow GPU readback
  (`mapAsync` was fast during the freeze); presenter thread stuck (its vblank write is shown only through the
  rAF-driven HUD, so the HUD freezing does not show it).
- **Candidates for rAF stopping while timers run** (not tested): Chrome throttling BeginFrames when the window is
  occluded or the compositor has a frame pending on the GPU (the compute work and Chrome's own Graphite/Dawn
  compositor share the GPU); a two-instance run earlier in the morning made it worse.
- **Next, measurement:** a page recorder (rAF timestamps, frame `seq` changes, pad sends, `visibilityState`,
  timers), downloadable, left running while playing.
- **Next, design** (independent of the cause): send pads from the key/gamepad events or a timer, not from rAF; present
  through a WebGPU canvas (the snapshot is already on the GPU) instead of readback + `putImageData`.

### Page changes after the play-test (11 December) [presenter tested alone, then with the game]

`web/page/pes6.js`, `web/page/gs_webgpu.js`, no rebuild needed:
- **Pad sent at once.** Pads go to shared memory on every key event and every 8 ms (gamepads have no events), no
  longer from the rAF `tick`.
- **Presentation through WebGPU.** The picture is written to a texture on the GS device and drawn with one triangle
  into a `webgpu` canvas. The choice is made at the first picture, because the device appears only when the game
  starts its GS. `?present=2d` gives the old `putImageData` path.
  - Tested alone (headless Chrome, Metal) with a 320×224 gradient: orientation and colours correct, alpha forced to 1.
- **Heartbeat** every 50 ms: updates the HUD (now with the longest rAF gap of the last second) and draws from the
  timer when rAF has not run for 100 ms.
- **Recorder**, F9 downloads `pes6-rec-<time>.json`. It records:
  - every rAF and every new picture (marked `timer` when drawn by the heartbeat);
  - every pad send and key, focus and visibility changes;
  - every snapshot `mapAsync` time and every heartbeat gap over 100 ms.

### Second play-test and fixes (11 December) [measured with the game]

- **Game too fast after a hidden window.** Chrome stops a hidden page; the EE scheduler then paid the vblank debt as
  fast as it could (each vblank is due one period after the last in host time), for minutes: one key press moved
  the menu many times. Fix in the engine patch, off by default: `PS2X_PACING_MAX_LAG_MS=N` drops the debt past N ms
  (the page sets 100).
- **Frozen picture in logos and menus.** The cause is the asynchronous presentation snapshots of the WebGPU device
  (`QueueSnapshot`/`LatestSnapshot`, `copyBufferToBuffer` + `mapAsync`): they miss the GPU draws when no `WaitIdle`
  happens in between. The picture moved only in phases with readbacks (about 2 submits per vblank) and froze in
  phases without (1 submit per vblank). Some key presses change the phase, so it froze "after pressing a key".
  - Headless Chrome with a key script, animated logo phase: asynchronous 0 picture changes per second (with about
    19,000 GS items per second submitted), synchronous 45-49.
  - **Cause, found later the same day:** `QueueSnapshot` reused any slot that was neither queued nor the one last
    shown, including a completed copy that `LatestSnapshot` had not taken yet. The Metal device marks a copy newest
    when it completes; this one only when it is shown. When a copy takes more than one vblank (on the web, unless a
    `WaitIdle` has drained the queue), every completed slot was queued again before it could be shown. Fix: only
    free slots are queued.
  - After the fix, same key script, 75 s (picture changes per second in the menus; Chromium CPU time):

    | | Picture changes/s | Shown fps | CPU |
    |---|---|---|---|
    | Synchronous | 42-49 | 44-50 | 47.3 s |
    | **Asynchronous (default again)** | **45-50** | **49-51** | **42.7 s** |

  - Asynchronous is the default again: `web_main.cpp` no longer sets `PS2X_PRESENT_SYNC`. The page passes the option
    panel's choice (`pictureCopy`).
- **Frame skip and option panel** (F2 or the gear). The presenter thread latches a picture only every
  `frameSkip + 1` vblanks (`WebShared.frameSkip`, layout index 10, written by the page at run time;
  `PES6_WEB_FRAMESKIP` sets the start value). Each synchronous picture stops the GS for a readback and makes the
  next submit upload all of VRAM, so skipping pictures gives that time back to the game.
  - `auto` (default): one more picture skipped (up to 3 of 4) when the game is under 47 vblank/s, one less after
    5 s at 49.5 or more.
  - Headless, menus, skip fixed at 2: game 50 vblank/s, 16-17 pictures shown per second. Effect on match speed not
    measured yet.
  - Other options: sharp pixels (CSS `image-rendering: pixelated`), the HUD; at restart, synchronous or asynchronous
    copy (asynchronous by default) and WebGPU or 2D canvas presentation. Saved in `localStorage`.
- **Link with `-O2`** (wasm-opt on the whole module): about 1 minute and 3.7 GB of memory, 243 -> 216 MB. In the
  menus the Chromium CPU time was the same (47.8 s and 47.6 s in 75 s). Kept for the size; the match is not measured.
  - The test server's `If-Modified-Since` answers 304 for an older file. When switching to an older build on the same
    origin, Chromium kept the newer cached `pes6_web.js` with the older wasm (`LinkError`). Clear the cache in that case.
- **User's Chrome showed rAF at 30 Hz** (Energy Saver, likely). With a 50 Hz game that alone stutters.
- The WGSL files are generated by `web/build.sh harness` into the build directory (`serve.py` serves them from
  there); they are no longer kept in `web/page/`.

## Open

- **Exit hang.** After the time limit the Node process does not exit (pthreads keep it alive); it was killed by the
  alarm (exit 142).
- **Memory growth with pthreads.** Emscripten warns that `-pthread` + `ALLOW_MEMORY_GROWTH` slows JavaScript-side
  memory access. Worth checking whether a fixed size (for example 2 GB) is enough.
- **Next:**
  - Pause on `visibilitychange`.
  - 16:9 and our renderer: the fast renderer (`gs_fast_metal.mm`) needs framebuffer fetch / ROV. On WebGPU its targets
    could be compute-rasterized the same way as this device.
  - The native layer's GPU path (`PES6_NATIVE_GPU`).
  - The page: loading screen, settings, fullscreen, presentation through WebGPU instead of the 2D canvas.
  - Size: 19.5 MB brotli; loading in pieces.
