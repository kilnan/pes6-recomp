# Linux build and Vulkan on NVIDIA: one-hour trial on Vast.ai (24 November)

One rented machine, about one hour, to answer three questions: does the project build and run on Linux, how fast
is a fast x86 CPU compared with the M3, and does a real NVIDIA GPU give the Vulkan features a GS device needs
(fragment shader interlock above all). Everything used is in `work/linux/` (not committed): the patched-runtime copy,
the Linux harness CMake file, the bootstrap script, the Vulkan test.

## Machine, time, cost

| | |
|---|---|
| Instance | Vast.ai offer 62221348, Texas, verified, reliability 0.996 |
| CPU | AMD Ryzen 9 9950X3D2 (Zen 5, 16 cores / 32 threads, 2 CCDs, boost 5.66 GHz); the container sees 32 threads but its cgroup quota is **15.4 CPUs** |
| GPU | NVIDIA GeForce RTX 5070 (12 GB), driver 595.112.07, Vulkan 1.4.329 |
| RAM / disk | 93 GiB / 40 GB |
| Image | `nvidia/cuda:12.6.3-base-ubuntu24.04` with `NVIDIA_DRIVER_CAPABILITIES=all`; clang 18.1.3, cmake 3.28, lld |
| Price | $0.243/h (instance + 40 GB disk) |
| Time / cost | **32 minutes** (created 14:15, destroyed 14:47), **$0.14** (credit 5.377 → 5.238); spending cap was $1.50 |

The slowest part was the upload of the 1.5 GB disc image from home (~10 Mbit/s up, ~13 minutes); the code and
generated sources went as one 79 MB `tar.zst` (512 MB of generated C++). The build, the Vulkan tests and the first
runs overlapped with that upload.

## 1. Linux build: yes, with no source change

What was needed (all in `work/linux/`, nothing in `ext/PS2Recomp`, the patch, `recomp/` or `recomp/runtime`):

- **Runtime (`work/linux/PS2Recomp`, a copy of `ext/PS2Recomp` as patched today): no change.** The patch already
  builds `gs_hw_nodevice.cpp` instead of the Metal device and skips the GameController pad source when not
  `APPLE`; raylib 5.5 is fetched as on the Mac. Configure with the same options as `recomp/setup.sh` plus
  `-DGLFW_BUILD_WAYLAND=OFF` (X11 dev headers installed instead; GLFW loads libX11 at run time, a headless run never
  opens a window). Build `ps2_runtime ps2_iop raylib`.
- **x86 needs `-march=native` (or at least `-msse4.1 -mssse3`)**: the runtime and the generated code use SSE4.1/SSSE3
  intrinsics (`_mm_extract_epi32`, `_mm_blendv_epi8`, `_mm_shuffle_epi8`, `_mm_mullo_epi32`, ...). On the Mac they
  come from sse2neon and no flag is needed. Checked on the Mac before renting with
  `clang++ -target x86_64-apple-macos13 -march=x86-64-v3 -fsyntax-only` over all 75 runtime/IOP files, the harness
  and two generated files: clean.
- **Harness CMake (`work/linux/harness/CMakeLists.txt`)** instead of `recomp/CMakeLists.txt`: no `USE_SSE2NEON`
  and no sse2neon include on x86 (only on ARM), no Apple frameworks; the three static libraries linked inside
  `-Wl,--start-group/--end-group` (GNU ld/lld resolve archives in order), plus `Threads`, `dl`, `m`; `runtime/*.cpp`
  globbed (today's `pes6_state.cpp` included). Sources from a snapshot of `recomp/` taken at 14:10
  (`work/linux/recomp`).
- **VU1 AOT module**: `vu1_aot.cpp` compiled as a `.so` (`-fPIC -shared`, no `-arch arm64`); `dlopen` works
  unchanged. The ABI `static_assert` passed, i.e. today's `vu1_aot.cpp` matches today's runtime.
- **Packing trap**: macOS `tar` adds AppleDouble `._*` files (`com.apple.provenance` xattrs); the glob of runtime
  sources picked them up and clang failed on them. Use `COPYFILE_DISABLE=1 tar ...` (or delete `._*` on arrival).
- Script: `work/linux/bootstrap.sh deps | runtime | harness | aot | vk | run <name> <secs> [env]`.

**Build times** (clean, clang 18, 32 jobs on a 15.4-CPU quota):

| Step | Linux 9950X3D2 | M3 (from PHASE2_STATUS) |
|---|---|---|
| apt packages | 8 s | - |
| runtime + IOP + raylib (incl. raylib clone) | 21 s | - |
| harness: 660 generated files + harness, 205 MB binary | **198 s** | ~9 min at 3 jobs (quiet machine), 18-25 min busy |
| VU1 AOT module (one 1.3 MB file, -O2) | 71 s | - |

## 2. Speed: software renderer, deterministic run

Same conditions as the session-35 table ("SW: fast", `work/vu/speed.sh`): `PS2X_REALTIME=` (guest time does not
follow the clock, same guest work in every run), software GS with 3 raster bands (`PS2X_GS_THREAD=1
PS2X_GS_BANDS=3`), `mc_cross_all.txt`, private copy of `mc0/`, 600 s, `PS2X_GS_OPSTATS=fps`; windows and numbers
from `work/vu/phasefps.py` (guest vblanks per host second / game frames per second). Two runs at a time, each pinned
to its own CCD with `taskset`; the cgroup was not throttled during the runs (`cpu.stat` unchanged). Logs:
`work/linux/runs/`. The ISO was verified on arrival (same MD5 prefix as the local copy).

| Phase | M3, session 35 (SW fast) | **Linux 9950X3D2, SW fast** | M3, session 35 (SW + AOT) | Linux, SW + AOT |
|---|---|---|---|---|
| menus (vblank 1000-3400) | 49.1 / 48.4 | 45.3 / 45.0 (second run: 50.2 / 48.9) | 48.1 / 47.8 | 43.5 / 43.0 (40.5 / 39.7) |
| entrance (4008-5408) | 35.7 / 18.0 | **50.3 / 26.1** (46.8 / 25.0) | 39.9 / 21.7 | 43.8 / 23.1 (35.7 / 18.9) |
| match (6408-11550) | 28.2 / 22.1 (6408-10508) | **47.2 / 39.0** (43.2 / 35.5) | 33.5 / 26.2 | 30.7 / 25.4 (31.1 / 25.7) |
| match, whole run | - | 37.8 / 35.8 (6408-21608) | - | 33.4 / 31.6 |
| vblanks reached in 600 s | 17,858 | **23,258** | 21,158 | 21,608 |

- **The Zen 5 desktop CPU runs the software renderer ~1.5x faster than the M3 in the match** (43-47 vs 28 vblanks/s
  in the same window) and the entrance at the 50 Hz cap. 600 s of guest work reach 23,258 vblanks vs 17,858.
  Caveats: the M3 numbers are from the session-35 binary (since then: cheaper EE timers, the VU1 thread (off by
  default), the VIF0 morph that now runs on VU0, the pad changes); the two Linux runs of the same binary differ by
  ~9% (other CCD, other tenant on the host's second GPU); the menus window is capped at 50 and includes disc loads.
  Native x86 SSE instead of sse2neon on NEON can change float corner cases (`min/max` with NaN, etc.): not checked
  against the M3 output here (no frame dumps compared).
- **The VU1 AOT module is slower on x86 (-25..-35% in the match), the opposite of the M3 (+19%).** Confirmed with
  the CCDs swapped (`lSW_fast_b` / `lSW_aot_b`, 330 s): fast 43.2, AOT 31.1 vblanks/s in the same window. The module
  was loaded (`1096 compiled pair addresses`) and built with clang 18 `-O2 -march=native`. Not investigated (likely
  the huge switch-dispatch functions compiled worse by clang for x86, or the extra word checks); on x86 leave AOT off
  until profiled.

## 3. Vulkan on a real NVIDIA GPU: interlock yes, but only with `coherent` buffers

### Getting Vulkan inside the container

The container exposes the driver (`NVIDIA_DRIVER_CAPABILITIES=all`): `/etc/vulkan/icd.d/nvidia_icd.json`,
`libGLX_nvidia.so.0`, `libnvidia-glvkspirv`, `/dev/nvidia*`. With that manifest **`vkCreateInstance` fails
(`VK_ERROR_INCOMPATIBLE_DRIVER`; loader: "Could not get 'vkCreateInstance' via 'vk_icdGetInstanceProcAddr' for ICD
libGLX_nvidia.so.0")**: the GLX entry point wants an X server. Fix: a manifest pointing at the EGL library, which
works headless:

```
{"file_format_version":"1.0.1","ICD":{"library_path":"libEGL_nvidia.so.0","api_version":"1.4.329"}}
VK_DRIVER_FILES=/path/egl_icd.json ./vkorder
```

(5 minutes; the same applies to any headless NVIDIA container or CI.)

### What the device offers (`work/linux/vkorder_rtx5070.txt`, `work/linux/vulkaninfo_rtx5070.txt`)

- `VK_EXT_fragment_shader_interlock`: **pixel, sample and shading-rate interlock all supported**.
- `fragmentStoresAndAtomics`, `storageBuffer8BitAccess` + `shaderInt8`, `storageBuffer16BitAccess` + `shaderInt16`,
  `shaderInt64`, `shaderFloat64`, `shaderBufferInt64Atomics`, timeline semaphores, buffer device address.
- `maxStorageBufferRange` 4 GiB - 1; a 3.5 GiB device-local storage buffer written by fragment shaders at its far end
  works.
- Float controls (f32): signedZeroInfNanPreserve yes, denormPreserve **no**, RTE rounding yes. Same as MoltenVK on
  the M3. The GS shader's float-float Z arithmetic needs no denormals preserved, but this is worth knowing.
- `VK_EXT_external_memory_host` (min alignment 4 KiB): the guest's 4 MiB GS memory could be imported as a host
  buffer, but on a discrete GPU that memory is system RAM over PCIe; a Vulkan device should keep local memory in
  VRAM (heap 0, 12 GB) and copy on the sync points instead of the Mac's zero-copy wrap. Resizable BAR is on here:
  memory type 4 is device-local + host-visible + coherent over the whole 12 GB heap, so the CPU can read/write VRAM
  directly (slow reads, but fine for uploads and occasional read-backs).
- `VK_EXT_rasterization_order_attachment_access`: no (not needed: the GS frame/Z live in a storage buffer).

### The ordering test (`work/linux/vktest/`)

`vkorder.cpp` (headless, no window, no surface; shaders `order.vert`/`order.frag` pre-compiled to SPIR-V `*.inc`
with `glslc`) draws N heavily overlapping quads in one draw call into a render pass **without attachments**. Every
fragment does a non-commutative read-modify-write of its pixel in a big device-local storage buffer (the GS
local-memory model: `v = v*K + prim + 1`), in 32-, 16- and 8-bit element views of the same buffer (as the Metal
device's `vram/vram16/vram8`; 16/8-bit = neighbouring pixels share a word, PSMCT16/PSMT8), with and without
`beginInvocationInterlockARB()/endInvocationInterlockARB()` (`layout(pixel_interlock_ordered) in`), plus an
`atomicAdd` coverage counter per pixel. The CPU computes the exact expected result in primitive order.
Options: `VKORDER_COHERENT=1` (buffers declared `coherent`), `VKORDER_ATTACH=1` (dummy R8 colour attachment, write
mask 0).

Results on the RTX 5070 (512x512, 256 quads, 37.8 M fragments per draw, 5 iterations):

| Shader | Interlock | 32-bit | 16-bit | 8-bit | GPU ms/draw (32-bit) |
|---|---|---|---|---|---|
| plain buffers | yes | **wrong** (~150k px per draw) | wrong | wrong | 0.81 |
| plain buffers | no | wrong | wrong | wrong | 0.34 |
| `coherent` buffers | **yes** | **exact** | **exact** | **exact** | 0.97 |
| `coherent` buffers | no | wrong (~32k px per draw) | wrong | wrong | 0.54 |
| `coherent` + dummy attachment | yes | exact | exact | exact | 0.97 |

Atomic coverage counts were exact in every case (so coverage and the atomics are right; only the ordered RMW
differs). Larger runs, coherent + interlock: 1024x1024 x 512 quads (302 M fragments, 1 GiB buffer) and 2048x2048 x
1024 quads (2.4 G fragments, 3.5 GiB buffer): exact (without interlock they also happened to come out right there:
large quads overlap less in time, so the 512x512 case is the sensitive one; on MoltenVK the same 512x512 test without
interlock is wrong in ~30% of pixels and exact with it).

**Finding: on NVIDIA, interlock alone is not enough. The storage buffers must be declared `coherent`.** Without it
the loads inside the critical section are served from the SM's non-coherent L1 and see stale values written by
fragments that ran on another SM, so even interlocked fragments compute from old data; the result is as wrong as
with no interlock at all. With `coherent` the interlocked RMW is exact for 32-, 16- and 8-bit elements. Metal device
memory has no such split (and MoltenVK passed the plain version), so **a Vulkan port of the GS shader must declare
the vram/vram16/vram8 buffers `coherent`** (cost here: ~+20% GPU time on this synthetic test; interlock itself
~2x over the unordered shader, cf. Metal's raster order groups). An attachment-less render pass is fine.

## 4. DirectX: not testable on Vast (Linux containers)

What a future D3D12 trial needs:
- a Windows VM with a real GPU and a WDDM driver: AWS EC2 `g4dn.xlarge` (T4, Windows Server AMI with the NVIDIA
  GRID/gaming driver) or `g5.xlarge` (A10G), Azure NVads A10 v5 (partitioned A10, GRID driver) or NCasT4_v3; a few
  tenths of a dollar per hour plus the Windows licence, billed per second on AWS; remote desktop (RDP/Parsec/NICE DCV)
  only to look, the test itself can run from a console;
- the Windows build first (MSVC or clang-cl; VU1 AOT as a DLL; `_WIN32` paths in raylib/GLFW are upstream);
- D3D12 Rasterizer Ordered Views (`RasterizerOrderedByteAddressBuffer`, `ROVsSupported` in
  `D3D12_FEATURE_DATA_D3D12_OPTIONS`) are the counterpart of interlock; the same test (overlapping quads, ordered
  RMW, 32/16/8-bit) written in HLSL, compiled with DXC. Expect the same coherence point: ROV accesses are
  globally coherent by definition (`globallycoherent` not needed for ROVs), unlike plain UAVs.
- Alternative without Windows: Linux + Wine + VKD3D-Proton on an NVIDIA GPU (ROVs map to
  `VK_EXT_fragment_shader_interlock`, shown above to work) - useful for development, not a substitute for a real
  Windows driver check.

## Cleanup

Game data (disc image, extracted files, generated sources, runs) deleted on the instance (`rm -rf /root/pes6`,
checked) before `vastai destroy instance 62355558 -y`; `vastai show instances`: no instances. The local 75-minute
safety timer was stopped afterwards. Final credit $5.24.
