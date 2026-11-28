# GS on the GPU with Vulkan: feasibility, prototype, plan

Status (24/11/2026, session 43: the device is in the runtime, §7; session 39: prototype, §1–6). Companion to `docs/GS_METAL.md` (the design; this file only adds what Vulkan changes).

**Result in one line:** MoltenVK on the M3 exposes `VK_EXT_fragment_shader_interlock` with
`fragmentShaderPixelInterlock` (ordered), it really orders same-pixel fragments (tested), and a Vulkan device written
against the unchanged core (`gs_hw_renderer.cpp`) and unchanged shader (`gs_hw_shader_common.h`) renders PES6 —
menus and the 3D entrance — **byte-identical to the Metal device** at every one of 1529 sync points of a 120 s run,
and on a recorded 1.9 GB trace (307 checkpoints) in both memory modes (zero copy and the discrete-GPU "mirror" mode).

**Session 43 in one line:** the device now lives in the runtime (`PS2X_GS_BACKEND=vulkan`, CMake `PS2X_VULKAN`,
`recomp/patches/ps2recomp-vulkan.patch`), supports `PS2X_GS_SCALE=N`, builds on Linux, and is byte-identical to Metal on
the Mac at ×1 and ×4 (tee and traces); on an RTX 4090 it is exact in ordering (`coherent` + interlock) but ~3% of the
bytes differ from Metal by mostly one level (not FMA contraction, §7.4). It generated the first x1/x4 training pairs on
a Vast instance (§7.5).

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

## 7. In the runtime (session 43)

### 7.1 Where it is

`recomp/patches/ps2recomp-vulkan.patch`, applied on top of `ps2recomp-local.patch` + `ps2recomp-audio.patch`
(`git -C ext/PS2Recomp apply ../../recomp/patches/ps2recomp-vulkan.patch`; `recomp/setup.sh` does not apply it yet).
Working copy: `work/vkint/PS2Recomp` (= ext/PS2Recomp of 24/11 17:50 + this patch + the neural agent's lockstep patch
`work/neural/lockstep.patch`, which is NOT in the Vulkan patch); `work/vkint/mkpatch.sh` regenerates the patch against
`work/vkint/base`. Files:

| File | Content |
|---|---|
| `src/lib/gs/hw/gs_vk_device.cpp` | the device (prototype of §4 + high-resolution planes + optional NoContraction) |
| `src/lib/gs/hw/gs_vk_util.h` | instance, buffers, shaderc, `spvNoContraction` |
| `src/lib/gs/hw/gs_hw_vulkan.h` | factories: `CreateVulkanDevice`, `CreateTeeDevice`, `CreateRecordingDevice` |
| `src/lib/gs/hw/gs_hw_vk_debug.cpp` | tee (compare two devices) and rec (trace) wrappers |
| `src/lib/gs/hw/gs_hw_trace.h` | trace format v2 (`GSTRACE2`: scale, plane pages, hashes over all planes) |
| `src/lib/compat/dispatch/dispatch.h` | `dispatch_apply_f` with std::thread for non-Apple builds (the ×N presentation uses libdispatch) |
| `src/lib/gs/gs_frontend.cpp` | `PS2X_GS_BACKEND=vulkan` (+ test modes), under `#ifdef PS2X_HAVE_VULKAN` |
| `ps2xRuntime/CMakeLists.txt` | `option(PS2X_VULKAN)`: Vulkan + shaderc, `PS2X_HAVE_VULKAN`; compat include path when not APPLE |

Nothing in `gs_hw_renderer.cpp`, `gs_hw_shader_common.h`, `gs_hw_device.h`, the Metal device or the presentation
changed: the core and the shader are shared unchanged. Merge points with the graphics work of session 42
(`work/aa/PS2Recomp`: fill rule, filters, FXAA): (1) `ps2xRuntime/CMakeLists.txt`, the `if(APPLE) … else() … endif()`
block of the Metal device (this patch adds two lines in `else()` and the `PS2X_VULKAN` block after it);
(2) `gs_frontend.cpp` `makeDefaultBackend()` (a block before the Metal branch); (3) the fill rule needs nothing here: it
reaches the shader through the renderer's `defines` string and `gs_hw_shader_common.h`, which the Vulkan device
compiles as they are (to be re-verified with tee after the merge); (4) `gs_cpu_backend.cpp` in session 42 also calls
`dispatch_apply_f`: the compat header covers it on Linux; (5) `ps2_runtime.cpp`/`EeScheduler.cpp` are touched only by
the lockstep patch, not by this one.

Mac game binary without a full harness rebuild: `work/vkint/link.sh` links the `work/harness-build` objects with
`work/vkint/rt-build` (runtime built with `-DPS2X_VULKAN=ON`) into `work/vkint/bin/pes6_vkint`; `work/vkint/run.sh` runs it
headless (default `PS2X_GS_BACKEND=vulkan PS2X_GS_VK=tee`).

### 7.2 Switches (in addition to §4)

| Switch | Effect |
|---|---|
| `PS2X_GS_BACKEND=vulkan` | the Vulkan device (falls back to software if it cannot start) |
| `PS2X_GS_VK=tee` | Apple: Metal renders and presents, Vulkan renders the same batches into a private copy; compared byte for byte (local memory and planes) at every renderer wait and every `PS2X_GS_TEE_EVERY` submits (default 8; the renderer itself waits rarely since the asynchronous presentation), `[gs:tee]` every 5 s; `PS2X_GS_TEE_DUMP=<dir>` dumps the first differences |
| `PS2X_GS_VK=metal` | the Metal device from the same binary (A/B) |
| `PS2X_GS_VK=rec` (combinable: `metal,rec`) | trace of the chosen device, `PS2X_GS_TRACE=<file>[,<first submit>\|t<seconds>[,<max MB>]]`, own sync point every `PS2X_GS_TRACE_EVERY` submits (16) |
| `PS2X_GS_SCALE=N` | N^2 planes in one device-local buffer (plane 0 at offset 0), always mirrored (plane 0 into the runtime's array, planes 1.. into `HiResPlanes()`); the high-resolution pipeline (same GLSL prelude, `GS_HIRES`, frame/Z views offset by `g_vb` = plane × words, `TEX_LD32P` = plane × words + i) replaces the native one |
| `PS2X_GS_VK_PRECISE=1` | every float add/sub/mul of the fragment shader decorated NoContraction (default off, §7.4) |

Replayer: `work/vkint/tools/gs_vkreplay.cpp` (`gs_vkreplay <trace> vk|metal [repeats] [chunk]`, scale from the trace,
`PS2X_REPLAY_DUMP=<dir>:<wait>,...` writes memory + planes); `work/vkint/tools/cut_trace.py` (v1 and v2).

### 7.3 Verification on the Mac (MoltenVK = Metal)

| Test | Result |
|---|---|
| tee ×1, 150 s, `mc_cross_all` (boot → memory card → menus → match load, imported memory) | **578/578 checks identical**, 4 608 submits |
| tee ×4, 180 s (menus; Vulkan planes mirrored) | **266/266 identical**, planes included |
| trace ×4 recorded with Metal in the match (lockstep, pad `work/neural/pad/g1.txt`, vblank ~4400–4790, 528 submits, 16.7 M vertices, 1.5 GB) | Vulkan **33/33** identical, Metal 33/33 |
| trace ×1 in the match (160 submits) | Vulkan imported **10/10**, mirrored **10/10** |

Traces: `work/vkint/traces/match_x1.trace`, `match_x4.trace`, `match_x4_cut.trace` (game data: stay in `work/`).
Speed of the ×4 replay on the M3: Vulkan 57 s wall / 54 s GPU vs Metal 51 s wall (same order as §3.5).

### 7.4 Linux + NVIDIA (RTX 4090, driver 595.112, Vast)

- Build: `work/vkint/linux/box.sh` (`deps icd runtime tools harness`), clang 18 `-march=native`, Ubuntu's
  `libshaderc-dev` (library name `shaderc`, not `shaderc_shared`: CMake tries both), the EGL ICD manifest of
  `LINUX_VULKAN_TRIAL.md`. Runtime 20 s, harness (23 images) ~2 min on a 7950X.
- `vkorder` on the 4090: interlock + `coherent` exact at 32/16/8 bits; plain buffers with interlock wrong (614k
  values), as on the 5070.
- Replay of the Metal traces: **×1 0/10, ×4 4/33 hashes identical.** Memory dumps (`PS2X_REPLAY_DUMP`) against Metal:
  ~3% of the bytes differ (×1 wait 5: 126 861 of 4 MiB, 99 363 of them by 1; all in the frame/Z pages), ×4 2–3% in
  every plane alike. Ordering is right (the differences are small values spread over the picture, not torn
  primitives). **Not FMA contraction:** with every add/sub/mul NoContraction (`PS2X_GS_VK_PRECISE=1`) only 13 bytes
  change; on the Mac the same decoration makes MoltenVK *differ* from Metal (so Metal's safe mode does contract, and
  MoltenVK matches it because it is the same compiler). Most likely cause: division and conversions (`a / b` in GLSL is
  only accurate to 2.5 ULP on NVIDIA; Metal safe mode divides correctly rounded). To do if bit-identity across vendors
  matters: a correctly rounded division in the shader (the common header writes `/` directly, so it would need a
  `GS_DIV(a, b)` macro there), then compare with the CPU backend rather than with Metal.
- Determinism (lockstep, Vulkan, two ×1 runs with the same pad script, 240 s): 258 common frames, 248 identical, 10
  differ (from vblank 9600, 69 pixels each, 48 dB: a small HUD element); ×1 vs ×4 runs agree (box-filtered ×4 vs ×1
  30–42 dB) up to ~vblank 7200 and drift apart in the match later (16 dB at 8000: other game state), so the data
  uses vblanks 2800–7600 only. Cross-platform (Linux Vulkan vs the Mac Metal run `g1_s4` of the neural agent, same pad
  script): some frames identical, many not (x86 SSE vs NEON game code, VU1 AOT on the Mac): pairs must come from one
  machine.
- Speed: 12 game instances at once (lockstep, non-realtime): ×4 ~33 vblanks/s each with the GPU at 100%, ×1 ~43/s
  each; CPU load ~11 of 30 — at ×4 the GPU is the limit.

### 7.5 Data for the neural upscaler

See `/Volumes/tiny-ssd/Projects/pes6-neural/README.md` for the format. `box.sh gen <P> <secs1> <secs4> seed:ent[:scales]…`
runs, for every seed, a ×1 and a ×4 lockstep run with `gen_pad.py <seed>` (`EVERY=40`, `PS2X_AUDIO=0`,
`PS2X_REALTIME=`, private `mc0`, no VU1 AOT: slower on x86), `ent` = 1 with the entrance, 0 `PES6_SKIP_ENTRANCE=1`.
`work/vkint/linux/select_pairs.py LO HI MIN` (run on the instance) keeps the ticks LO..HI present in both runs whose
box-filtered ×4 picture matches the ×1 picture by at least MIN dB (the `make_crops.py` guard) and writes the pull list;
`vast.sh pull` is the simpler variant without the PSNR filter.

Run of 24/11 (Vast offer 61065853, Netherlands: RTX 4090, Ryzen 9 7950X, 30-CPU quota, 31 GB, $0.46/h + $0.03/GB
traffic; instance 62387727, created 18:48, destroyed 19:54 = 66 min; credit 5.24 → 3.88, **$1.36** with traffic):
upload 78 MB code + 1.36 GB disc (10 min at ~18 Mbit/s, overlapped with the build) + 0.28 GB traces; seeds 101–136
(odd = with entrance), ×4 260 s / ×1 200 s per run, 12 runs at a time (~25 min for 72 runs; the ×4 runs reached
vblank 9500–13000, the ×1 runs 8200–9200). Ticks 2800–7600: 4 356 candidate pairs, **3 359 ≥ 22 dB** (34–121 per seed),
downloaded (8.4 GB, 15 min) to `/Volumes/tiny-ssd/Projects/pes6-neural/runs_vk/runs/g<seed>_s{1,4}/f/` (`frame_<t>.png`
512×512 ×1, `hframe_<t>.png` 2048×2048 ×4, same names as the neural agent's runs, so `make_crops.py OUT PER
runs_vk/runs/g101_s1:runs_vk/runs/g101_s4 …` works directly), with `pairs_psnr.txt` (box-PSNR of every candidate),
`jobs.txt`, `times.txt` and each run's `env.txt`/`log.txt`. Game data on the instance deleted before
`vastai destroy`; 0 instances afterwards. Rendered by the Vulkan device on NVIDIA: within this set ×1 and ×4 come from
the same renderer; against Metal-rendered pairs expect the ~1-level differences of §7.4.
