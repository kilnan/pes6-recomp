# GS on the GPU with Vulkan: feasibility, prototype, plan

Status (24/11/2026, session 39). Companion to `docs/GS_METAL.md` (the design; this file only adds what Vulkan changes).

**Result in one line:** MoltenVK on the M3 exposes `VK_EXT_fragment_shader_interlock` with
`fragmentShaderPixelInterlock` (ordered), it really orders same-pixel fragments (tested), and a Vulkan device written
against the unchanged core (`gs_hw_renderer.cpp`) and unchanged shader (`gs_hw_shader_common.h`) renders PES6 —
menus and the 3D entrance — **byte-identical to the Metal device** at every one of 1529 sync points of a 120 s run,
and on a recorded 1.9 GB trace (307 checkpoints) in both memory modes (zero copy and the discrete-GPU "mirror" mode).

Everything lives in `work/vk/` (nothing in `ext/PS2Recomp`, the patch, `recomp/` or `work/harness-build` was changed).

## 1. What was installed (Homebrew, reversible)

| Package | Version | Why |
|---|---|---|
| `molten-vk` | 1.4.2 | Vulkan 1.4 on Metal (ICD in `/opt/homebrew/etc/vulkan/icd.d`) |
| `vulkan-loader` | 1.4.363 | `libvulkan` |
| `vulkan-headers` | 1.4.363 | headers |
| `vulkan-tools` | 1.4.363 | `vulkaninfo` |
| `shaderc` | 2026.4 | GLSL → SPIR-V at run time (`libshaderc_shared`) |

`glslang`, `spirv-tools`, `spirv-headers` were already installed. Undo: `brew uninstall shaderc vulkan-tools molten-vk vulkan-loader vulkan-headers`.
Full `vulkaninfo` was not kept; `work/vk/bin/vkprobe --features` prints the relevant part.

## 2. Features (Apple M3, MoltenVK 1.4.2, Vulkan 1.4.357 device / 1.4.363 instance)

From `work/vk/bin/vkprobe` (output in `work/vk/runs/probe.txt`):

| Feature | M3 / MoltenVK | Use in the GS renderer |
|---|---|---|
| `VK_EXT_fragment_shader_interlock`: **pixel** / sample / shading-rate | **yes** / yes / no | same-pixel order (= Metal raster order groups) |
| `fragmentStoresAndAtomics` | yes | SSBO writes + atomics from the fragment shader |
| `storageBuffer8BitAccess` / `16BitAccess` | yes / yes | `VRAM_ST8`/`VRAM_ST16` as real byte/half stores (atomic fallback exists) |
| `shaderInt8/16/64` | yes / yes / yes | not needed |
| `shaderFloat64` | **no** | not needed: Z is already float-float |
| `shaderBufferInt64Atomics` | no | not needed |
| `bufferDeviceAddress` | yes | not needed (descriptors suffice) |
| `VK_EXT_external_memory_host` | yes (16 KiB alignment) | zero-copy import of the runtime's 4 MiB array |
| `timelineSemaphore`, `synchronization2`, `dynamicRendering` | yes | dynamic rendering = render pass without attachments |
| subgroups | 32 wide, vote/ballot/arith/shuffle/quad in fragment+compute | only for a future compute rasteriser |
| `maxStorageBufferRange` | 4 GiB | |
| memory types | 1 heap; DEVICE_LOCAL, DEVICE_LOCAL+HOST_VISIBLE+COHERENT+CACHED | UMA |

## 3. Tests

### 3.1 Ordered interlock (`vkprobe`)

N overlapping quads in **one draw call**; every fragment does a variable amount of ALU work (so later quads tend to
arrive first), then inside `beginInvocationInterlockARB()/endInvocationInterlockARB()` an order-dependent
read-modify-write of an SSBO (hash chain + "last primitive id" check). The CPU computes the expected chains. A
variant discards some fragments *before* the critical section (the shape of the GS shader).

| Case (256×256) | wrong pixels | order violations |
|---|---|---|
| interlock, 512 full-screen quads | **0** / 65536 | 0 |
| interlock, 512 full-screen, discard before the critical section | **0** | 0 |
| interlock, 4096 random rectangles | **0** | 0 |
| interlock, 4096 random, discard | **0** | 0 |
| control: no interlock, 512 full-screen | 2 994 | 14 238 |
| control: no interlock, 4096 random | 22 253 | 191 904 |

Segment test (render-to-texture shape: pass A writes, pass B reads the same memory transposed):
end rendering + `vkCmdPipelineBarrier(FRAGMENT→FRAGMENT, SHADER_WRITE→READ|WRITE)` + begin rendering: **0** wrong of
4.2 M; control (both in one rendering, no barrier): 3.6 M wrong. So the pass split used by the Metal device works
through MoltenVK (as on Metal, there is no valid in-pass alternative for this kind of hazard in Vulkan either).

### 3.2 Synthetic GS tests (`gstest_vk`)

`work/gsmetal/test/gstest.cpp` (session 32), unchanged, compiled with its device factory pointed at the Vulkan
device: CPU backend vs `GSHwRenderer` + Vulkan, byte-exact on the whole 4 MiB. All cases identical in both memory
modes (upload CT32/T8, flat sprite, Gouraud triangle, textured sprite, T8+CLUT32 STQ, T4+CLUT16 bilinear blend into
CT16S, 300 triangles with Z/alpha test/blend, CLUT kept after overwrite, the "wait" test). The
`render-to-texture+feedback` case fails intermittently **on Metal too** (old `gstest` binary: 60–74 bytes, varying):
it is the documented in-primitive feedback race (GS_METAL.md, "Limits"), not a Vulkan issue.

### 3.3 The game: Metal and Vulkan side by side (`PS2X_GS_VK=tee`)

`work/vk/bin/pes6_vk` is the normal headless game (objects of `work/harness-build`, read-only) linked with a hook
that chooses the device. In `tee` mode both devices get every batch: Metal renders into the runtime's memory (and
presents), Vulkan into a private copy; at every `WaitIdle` the two 4 MiB images are compared, then the copy is
re-synchronised (so CPU-side writes — transfers, clears, CLUT bakes — are included).

Run `work/vk/runs/tee1` (120 s, `mc_cross_all` pad script, snapshots every 5): boot, memory card, title, main menu,
mode select, team select, match settings, **stadium entrance (3D)**: 4 585 submits, **1 529 waits compared,
1 529 identical, 0 bytes different**. Screens: `work/vk/runs/tee1_montage.png`.

Image comparison *between runs* (Vulkan-only vs Metal-only, same binary) is not a valid check: two Metal-only runs
already differ from frame ~1891 on (fade/animation phase; `compare_vs_tee1.txt` in each run folder), so the
side-by-side mode is the reference test.

### 3.4 Trace replay (`PS2X_GS_VK=rec` + `vkreplay`)

The recorder wraps the Metal device and writes what a `GSHw::Device` receives (`work/vk/gs_trace.h`): the start
state, every batch, the 8 KiB pages the CPU changed between batches, and a hash of local memory after every
`WaitIdle`. `vkreplay <trace> vk|metal` replays it on one device and checks the hashes. It needs no runtime and no
game code (only the device), so **the same trace can be replayed on a Windows PC** to test a GPU/driver before the
game builds there.

Trace `work/vk/traces/menus_entrance.trace` (1.9 GB, game data: stays in `work/`): 3 979 submits, 307 waits,
9.2 M vertices, menus to the entrance.

| Device | identical waits |
|---|---|
| Metal | 307 / 307 |
| Vulkan, imported memory | 307 / 307 |
| Vulkan, mirrored memory (discrete-GPU path) | 307 / 307 (up 4.2 MB, down 1.27 GB = 307 × 4 MiB) |

### 3.5 Speed (MoltenVK vs native Metal)

Replay of the 1.9 GB trace, wall time for the whole trace (307 waits). The machine was shared with three other game
runs (load average 60–120), so only interleaved runs are comparable:

| Runs | Metal | Vulkan (MoltenVK, import) |
|---|---|---|
| back to back, lighter load (2 repeats each) | 18.4 / 20.0 / 20.2 s | 22.1 / 22.7 / 23.1 s |
| interleaved metal/vk ×3, heavy load (`runs/ab_replay.txt`) | 33.2 / 34.7 / 25.0 s (mean 31.0) | 33.1 / 31.7 / 29.0 s (mean 31.3) |
| Vulkan, mirror mode (same series) | | 29.4 s |
| Vulkan without interlock (measurement only) | | 27.5 s, **50/307 identical** (wrong from wait 5) |

So MoltenVK is at par to ~15% slower than native Metal on the same work, the mirror mode costs little on UMA, and the
interlock itself costs ~10–15% here (and is what makes the output right: without it 257 of 307 checkpoints differ).
"GPU time" is not comparable between the two (Metal sums overlapping `GPUStartTime..GPUEndTime` per command buffer,
Vulkan uses top/bottom timestamps).
The short trace `traces/menus150.trace` (334 MB, first 150 waits, cut with `cut_trace.py`) replays 150/150 identical
in ~9 s: the one to copy to other machines.

Two things found on the way:
- **SPIRV-Cross puts `raster_order_group(0)` on every resource accessed inside the critical section.** The first
  version called `gs_commit`, which computes the address of an upload pixel inside the critical section, so the
  swizzle table got the order group as well — and with it every texture address lookup of the shading half (the
  session-35 trap). The entry point now computes that address before `beginInvocationInterlockARB()`; the generated
  MSL (`MVK_CONFIG_SHADER_DUMP_DIR`) then has the order group only on the three frame/Z views. GPU time of the replay
  dropped from ~16.6 s to ~13.8 s. A native driver does not do this (only the code between begin/end is ordered),
  but the rule "nothing but frame/Z memory inside the critical section" is the right one for every backend.
- **Fast math off**: MoltenVK compiles MSL with fast math unless `MVK_CONFIG_FAST_MATH_ENABLED=0`; the device sets it
  (the float-float Z and bit-identity need IEEE arithmetic, as `MTLMathModeSafe` in the Metal device).
- Pipeline creation takes 1–7 s (shaderc -O + SPIRV-Cross + Metal compile of an 11 600-line MSL shader). A
  `VkPipelineCache` saved to disk (or precompiled SPIR-V: the defines are deterministic) removes it from start-up.

## 4. The prototype (`work/vk/`)

| File | Content |
|---|---|
| `vk_util.h` | instance (portability enumeration), buffers, shaderc compile, MoltenVK defaults |
| `vkprobe.cpp` | feature dump, interlock and segment tests (§3.1) |
| `gs_vk_device.{h,cpp}` | **the Vulkan `GSHw::Device`** (~900 lines with statistics and both memory modes) |
| `vk_hook.cpp` | device selection for the game binary: `PS2X_GS_VK=vk` (default) / `metal` / `tee` / `rec` |
| `gs_trace.h`, `vkreplay.cpp`, `cut_trace.py` | trace format, replayer, trace cutter (§3.4) |
| `build.sh`, `link.sh`, `run.sh` | build (snapshot in `work/vk/snap`: headers, hw sources, runtime libs of 13:56), link with `work/harness-build` objects (read-only), headless run with timeout |
| `runs/`, `traces/` | results (logs, montage, comparisons), traces |

How the game binary gets the Vulkan device without touching the runtime: `vk_hook.o` defines
`GSHw::CreateMetalDevice()`/`CreateMetalDeviceReference()` and comes before `libps2_runtime.a` on the link line, so
the linker never takes `gs_metal_device.mm.o` from the archive; the Metal device is compiled separately from the
snapshot with its factories renamed (`-DCreateMetalDevice=CreateMetalDeviceImpl`). Run with
`PS2X_GS_BACKEND=metal PS2X_GS_VK=vk|tee|metal|rec` (`work/vk/run.sh` sets it).

Switches of the Vulkan device: `PS2X_GS_VK_MIRROR=0|1` (memory mode, default: import on an integrated GPU with
`VK_EXT_external_memory_host`, mirror otherwise), `PS2X_GS_VK_INFLIGHT=n` (3), `PS2X_GS_VK_TIMING=1`,
`PS2X_GS_VK_DEVICE=i`, `PS2X_GS_VK_ATOMIC_STORES=1` (8/16-bit writes as atomics), `PS2X_GS_VK_NOINTERLOCK=1`
(measurement only, wrong output), `PS2X_GS_VK_FULLRT=1`, `PS2X_GS_VK_O0=1`, `PS2X_GS_VK_DUMP_GLSL/SPV=<file>`.

## 5. Design of the Vulkan backend

### 5.1 `gs_hw_device.h` on Vulkan

| Interface | Vulkan |
|---|---|
| `Initialize(vram, size, swizzle, defines)` | instance + device (interlock, `fragmentStoresAndAtomics`, 8/16-bit storage if present, dynamic rendering, `external_memory_host` in import mode); local memory buffer; swizzle SSBO; one descriptor set layout with 10 storage buffers; GLSL prelude + defines + `kGSHwShaderCommon` + entry → shaderc → pipeline (no vertex input, no attachments, dynamic viewport/scissor) |
| local memory | **import**: `VkImportMemoryHostPointerInfoEXT` on the runtime's array (UMA: Apple, Intel/AMD iGPUs), zero copy as in Metal. **mirror**: device-local buffer; the runtime's array is the CPU copy (below) |
| `Submit(batch)` | per in-flight slot (3): wait its fence, copy the arrays into host-visible buffers (grown by powers of two, descriptor set rewritten only then), record: [upload of CPU-changed pages] → per segment `vkCmdBeginRendering` (render area fitted to the quads, as Metal) / bind / push 2/size / `vkCmdDraw` / `vkCmdEndRendering`, `FRAGMENT→FRAGMENT` barrier between segments, final `FRAGMENT→TRANSFER|HOST` barrier; timestamps; `vkQueueSubmit` with the slot fence |
| `WaitIdle()` | wait the slot fences; mirror: copy the buffer to a host-cached staging buffer, wait, `memcpy` into the runtime's array, keep it as the reference for the next diff |
| `QueueSnapshot()/LatestSnapshot()` (session 37) | 3 host-visible snapshot buffers, `vkCmdCopyBuffer` + fence per slot; `LatestSnapshot` polls the fences (same thread as `QueueSnapshot`); in mirror mode pending CPU writes are uploaded first |
| `GpuNanoseconds()` | timestamp queries per command buffer |

Mirror-mode rule (no unified memory): the GPU copy is authoritative while work is queued; the CPU only touches local
memory after `WaitIdle` (the renderer guarantees it, as for Metal). `WaitIdle` downloads 4 MiB; the next `Submit`
compares the CPU array with the downloaded reference per 8 KiB page and uploads only changed pages (4.2 MB in the
whole trace). Download could also be limited to the pages written since the last wait (the core tracks them) —
worth it on PCIe; on a ReBAR GPU, `HOST_VISIBLE|DEVICE_LOCAL` memory makes the copy a `memcpy`.

### 5.2 Shaders

The common subset needed **no change**: a GLSL 4.50 prelude maps `float2…uint4`, `INLINE`, `RES_DECL`/`RES` (empty:
resources are globals), and the access functions on SSBOs:
`vram` (coherent, frame/Z), `vram16`/`vram8` (coherent 16/8-bit views of the same buffer, or atomic and/or on the word),
`texv` (read-only view for textures/CLUTs), `swz`, `stw`, `clutw`, `stgw` (bytes extracted from words), `recf`;
`VRAM_NIB` with `atomicAnd/atomicOr`. The entry point: `gs_shade` → `if (mode == 0) discard` → upload address →
`beginInvocationInterlockARB()` → `gs_pixel_commit` / `gs_write_at` → `endInvocationInterlockARB()`. Vertex shader:
pass-through from an SSBO indexed by `gl_VertexIndex`, `flat` outputs.

**Rule: the frame/Z views (`vram`, `vram16`, `vram8`) must be declared `coherent`.** The interlock orders execution,
not caches: on NVIDIA (RTX 5070, `docs/LINUX_VULKAN_TRIAL.md`, test `work/linux/vktest/vkorder.cpp`) loads in the
critical section without `coherent` come from the SM's non-coherent L1 and the result is as wrong as with no
interlock at all; with `coherent` it is exact at 32/16/8 bits. MoltenVK/M3 was exact either way in our tests, so the
Mac cannot catch a missing `coherent` — keep it mandatory in every Vulkan/GL prelude (D3D12 ROVs are coherent by
definition). The read-only texture view stays non-coherent: what it reads was written in an earlier segment, made
visible by the barrier. Cost measured there: interlock ≈ 2× the GPU time of the unordered shader on the synthetic
test (here on the M3 the whole-trace cost was ~10–15%; the real GS shader does most of its work before the
critical section). Compiled at start-up with shaderc (the
defines contain the swizzle offsets from the CPU backend's tables; they are deterministic, so SPIR-V could also be
built offline).

Float behaviour on native drivers: SPIR-V allows the driver to contract `a*b+c` into an FMA. The C++/Metal pair
already differs by 1–3 levels in 3D for this reason (GS_METAL.md "Limits"); on NVIDIA/AMD/Intel expect the same
order of difference, and 2D (no barycentrics) should stay exact. If needed: `precise` on the barycentric/STQ
expressions (a GLSL-only prelude cannot add it to the common code; a small text substitution on the shader source at
start-up, or a `GS_PRECISE` macro in the common header), or `VK_KHR_shader_float_controls2`.

### 5.3 Synchronisation

- in flight: 3 command buffers (fences), as `PS2X_GS_METAL_INFLIGHT`; `Submit` blocks only when all are busy.
- FINISH: commit without waiting (unchanged core).
- read-back (local-to-host, local-to-local, `ReadVram`, clears): `WaitIdle` (+ download in mirror mode).
- presentation: session-37 asynchronous snapshots (copy queued behind the work, newest completed one shown); headless
  frame dumps stay synchronous.
- one queue; `vkQueueSubmit` under a mutex (game thread submits, presenting thread queues snapshots).

### 5.4 If there is no interlock

Order of preference:
1. **Direct3D 12 with rasterizer-ordered views** (ROV is required by feature level 12_1, so every current AMD,
   NVIDIA and Intel GPU on Windows has it). The common subset is already in HLSL's own type names
   (`float2`, `uint4`); a prelude with `RasterizerOrderedByteAddressBuffer` for frame/Z is the same amount of work as
   the GLSL one. This is the fall-back for AMD's Windows Vulkan driver if it still lacks the extension.
2. **Compute rasteriser with tile binning** (ParaLLEl-GS style): one workgroup per tile walks the primitives in order
   and calls `gs_fragment` per pixel — needs no interlock at all and runs on any Vulkan 1.1 GPU, but it is a new
   front half (binning, primitive setup in compute, load balancing): 4–8 weeks, and slower in dense 3D.
3. **Overlap splitting**: break a segment wherever a primitive's bounding box overlaps an earlier one in the same
   pass (the core already has the boxes); exact, trivial, fine for 2D menus, too many passes for the stadium (overdraw ~28).
Spin locks per pixel with atomics are not an option in Vulkan (no forward-progress guarantee between fragments).

GPU support of `VK_EXT_fragment_shader_interlock` (to be checked with `vkprobe --features` / `vulkaninfo` on each
target): NVIDIA (Maxwell and later, Windows/Linux) yes — confirmed on an RTX 5070 under Linux by the parallel trial
(`docs/LINUX_VULKAN_TRIAL.md`), which also found that the frame/Z buffers **must be `coherent`** there (stale L1
otherwise): this device declares the three frame/Z views `coherent` and keeps the texture view non-coherent
(read-only, ordered by the segment barriers); Intel (Gen9 and later, Windows and Mesa ANV) yes; AMD
RADV (Mesa, Linux/Steam Deck) yes since 2023 (MR 22250); **AMD's Windows driver: not confirmed** — test on a real
card, fall back to D3D12 ROV (1) if absent; Apple via MoltenVK yes (this study).

### 5.5 Presentation

Today the window shows a CPU-converted frame through raylib (`UpdateTexture` on an OpenGL texture), fed from the
GPU snapshot buffers. That path works unchanged with a Vulkan device on Windows (the snapshot is in host memory):
**no interop needed** for the first version, raylib/GLFW stay on OpenGL. Cost: one 4 MiB copy + CPU conversion of
the display rectangle per vblank (as on the Mac today). Later, for upscaling and zero-copy presentation: a Vulkan
swapchain on the GLFW window (`glfwCreateWindowSurface`, raylib cannot draw to it, so UI/overlays would move to
Vulkan or Dear ImGui-Vulkan), or `VK_KHR_external_memory_win32` + `GL_EXT_memory_object_win32` to share the
converted image with raylib's GL context.

### 5.6 Windows build in general

- **Compiler**: the upstream runtime already has `WIN32`/`MSVC` branches in its CMake. Use **clang-cl** (LLVM
  toolset in Visual Studio) rather than cl.exe for the 665 generated chunks: same front end and float behaviour as on
  the Mac, GNU extensions accepted, much faster on huge translation units. MSVC link with `/STACK` as needed.
- **x64 instead of ARM**: the generated code uses `sse2neon` on Apple Silicon; on x64 it uses SSE directly
  (`USE_SSE2NEON` off) — check the MMI/VU paths for intrinsics only available through sse2neon.
- **Portability gaps of our patch**: `std::aligned_alloc` (not in MSVC; `_aligned_malloc`/`_aligned_free`, already
  done in `ps2_memory.cpp` for `_WIN32`, missing in `gs_hw_renderer.cpp`'s verify shadow), `dlopen`/`dlsym` in
  `ps2_vu1_fast.cpp` (→ `LoadLibraryW`/`GetProcAddress`), Objective-C++ files only under `APPLE` (already),
  GameController pad source (Windows: raylib/GLFW gamepads or XInput/SDL3), file paths with `/`.
- **VU1 AOT as a DLL**: `vu1_aot.sh build` → a CMake target producing `vu1_aot.dll` exporting
  `ps2x_vu1_aot_module` (`__declspec(dllexport)`, `extern "C"`); same header-hash check.
- **Vulkan**: Vulkan SDK (loader, headers, shaderc) from LunarG; ship `shaderc_shared.dll` or precompiled SPIR-V.
- **Launch script**: `play.ps1`/`play.bat` mirroring `recomp/play.sh` (environment, ISO path, memory card folder),
  later the double-click builder from TODO.md.
- **Tests on Windows**: `vkprobe.exe` (features + interlock), `vkreplay.exe` on a trace recorded on the Mac
  (bit-exact against Metal's hashes, timings), then the game. The same two programs build on Linux (only Vulkan and
  shaderc needed: `vk_util.h`, `gs_vk_device.cpp`, `vkreplay.cpp`, the three hw headers), so the NVIDIA box of
  `LINUX_VULKAN_TRIAL.md` can run the trace first; a shorter trace (menus only, `PS2X_GS_TRACE=<file>,0,300`) is
  easier to copy.

## 6. Plan and estimates

| Step | Work | Estimate | Risk |
|---|---|---|---|
| 1. Device into the runtime | move `gs_vk_device.cpp` + `vk_util.h` next to `gs_metal_device.mm`, `PS2X_GS_BACKEND=vulkan` in the frontend, CMake option `PS2X_VULKAN` (find_package(Vulkan), shaderc), Metal stays the default on Mac | 1 day | low (prototype is done and exact) |
| 2. Start-up and polish | pipeline cache / offline SPIR-V, device selection, error fall-back to software, statistics as `PS2X_GS_METAL_TIMING` | 1–2 days | low |
| 3. Mirror-mode efficiency | download only written pages, ReBAR detection | 1–2 days | low |
| 4. Windows build of the runtime + game | clang-cl, portability gaps above, raylib window, pads | 1–2 weeks | **medium–high**: first time the 665 generated chunks and the patch meet MSVC headers/x64 |
| 5. VU1 AOT DLL, launch scripts, builder | | 2–4 days | low |
| 6. Driver matrix | `vkprobe`/`vkreplay`/game on NVIDIA, AMD, Intel | 2–3 days with the hardware | **AMD Windows interlock** unknown; float contraction differences (cosmetic) |
| 7. (if AMD lacks interlock) D3D12 ROV device | HLSL prelude + D3D12 device, same core | 1–2 weeks | medium |
| 8. (optional) compute rasteriser | interlock-free path for any GPU | 4–8 weeks | high |

Steps 1–3 can be done entirely on the Mac (MoltenVK). Steps 4–6 need a Windows PC; the trace replayer lets step 6
start before step 4 is finished. A playable Windows build with Vulkan: about **3–4 weeks** of work, assuming the
target GPUs expose the interlock.

Performance outlook on Windows: on the Mac the same shader through MoltenVK is a little slower than native Metal
(§3.5). On discrete NVIDIA/AMD cards the fragment pipeline is several times wider than the M3's; the per-pixel
interlock is cheap on NVIDIA (ordered by the hardware since Maxwell), and the serialisation measured in session 36
was due to long dependent texture chains inside the ordered part, which the split shader already avoids. The
mirror-mode download (4 MiB per wait, ~0.3–0.5 ms over PCIe 4) adds a few ms per frame at most.
