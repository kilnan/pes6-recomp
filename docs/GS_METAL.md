# GS on the GPU (Metal): design

Status and measurements are in `docs/PHASE2_STATUS.md` (sessions 32+). This file is the design.

## Why

The session-19 profile put the GS CPU rasteriser at ~74% of the game thread (IOP ~16%, translated EE code and the VU1
interpreter ~10%). Three raster bands (`PS2X_GS_THREAD=1 PS2X_GS_BANDS=3`) gave ~1.7×, and the machine has only four
performance cores. The pixel work has to leave the CPU.

## Choice: GS local memory on the GPU, not a GSdx-style texture/render-target cache

The classic hardware renderer (PCSX2 GSdx "HW") keeps render targets and textures as GPU textures, converts formats on
the way in and out, and has to guess when a frame buffer is reused as a texture, when local memory must be read back,
and how to emulate blending, destination alpha, FBA, 16-bit targets, CLUTs, etc. with fixed-function units. Every guess
is a source of visual differences, and each one is a separate piece of work.

This port takes the other road, the one ParaLLEl-GS (Themaister) takes with Vulkan compute:

- **The 4 MiB GS local memory stays the single source of truth, in its real swizzled layout.** On Apple Silicon CPU and
  GPU share memory, so the runtime's own GS memory array is wrapped as a Metal buffer without a copy
  (`newBufferWithBytesNoCopy`; the allocation is now 64 KiB aligned). No texture cache, no render-target cache, no
  format conversion: the GPU reads textures and CLUTs from local memory and writes pixels into it, exactly where the GS
  would.
- **The GPU runs the GS pixel pipeline per fragment**, as a port of the CPU backend: texture sampling with every PSM
  (CT32/24/16/16S, T8/T4/T8H/T4HL/T4HH, Z formats), CLUT lookup (CSM1/CSM2, CSA, 16/32-bit entries), TEXA, wrap modes
  including region clamp/repeat, bilinear, TFX, fog, alpha test with AFAIL, destination alpha test, Z test and write
  with format clamping, `(A-B)*C>>7+D` blending with PABE, FBA, FBMSK, and the write in the frame's own format.
  The rasteriser only selects candidate pixels: each fragment re-evaluates coverage and attributes with the same
  arithmetic as `GSCpuBackend::DrawTriangle/DrawSprite` (same barycentric formula and epsilon, Z interpolated in
  double precision emulated with float pairs), so both renderers agree **bit for bit**.
- **Ordering.** Two fragments of the same pixel must read-modify-write in primitive order. Metal *raster order groups*
  give exactly that for the frame/Z accesses. Accesses to a different pixel layout over the same memory (a texture
  that was just rendered, an upload, a CLUT source) need a barrier; the core tracks which 8 KiB pages each operation
  reads and writes, with a "pixel-space key" (base, width, layout class) so that same-layout writes don't break the
  batch, and splits the work into segments. On Apple GPUs a memory barrier inside a render pass did not order
  fragment work (tested), so a segment boundary ends the render pass and starts a new one (cheap: there are no
  attachments to store or load).
- **Read-back is free**: anything the CPU reads (presentation, VIF1 read-back DMA, `ReadVram`, local-to-host and
  local-to-local transfers, snapshots) waits for the GPU and then uses the CPU backend on the same memory.

Mapping to the points of the original brief:

| Brief | Here |
|---|---|
| vertices and GS state accumulated in batches, drawn with Metal | one command buffer per FINISH/present/limit; one draw call per segment, state per primitive in a buffer (no pipeline changes) |
| texture cache by (TBP, TBW, PSM, CLUT), invalidated on VRAM writes | not needed: textures are read from local memory as the GS does; the "invalidation" is the page hazard tracking |
| render targets in Metal textures | the frame/Z buffers are local memory itself; any FBP/FBW/PSM works, including 16-bit, and render-to-texture is exact |
| GPU→CPU sync only when needed | waits only when the CPU reads local memory; FINISH just commits |

Costs: every fragment does swizzle address arithmetic and its own blending in the shader, and same-pixel overlap
serialises through the raster order group. On an M3 this is far below the CPU cost (see the status file).

## Components

```
GS frontend (gs_frontend.cpp)            unchanged register/GIF handling; PS2X_GS_BACKEND=metal picks the renderer
  └─ GSHwRenderer  (gs_hw_renderer.{h,cpp})   API-INDEPENDENT CORE
       - state packing: GSDrawState -> 16-word record (gs_hw_device.h: GSW_*), deduplicated
       - primitive records: triangle set-up (as DrawTriangle), sprite stepping (as DrawSprite), Bresenham lines
       - raster quads (bounding boxes) -> vertex buffer
       - hazard tracking per 8 KiB page (gs_hw_pages.h) -> segments
       - host-to-local uploads: bytes to a staging buffer, an "upload" quad writes them in the destination format
       - CLUT: entry descriptors (where each of the 512 entries comes from), read at draw time; entries whose source is
         about to be overwritten are "baked" (GPU idle, value read on the CPU) - 256-byte block granularity
       - sync decisions: what waits for the GPU, what goes to the CPU backend
       - PS2X_GS_SNAP snapshots, PS2X_GS_VERIFY shadow renderer, PS2X_GS_HWSTATS
  └─ GSHw::Device  (gs_hw_device.h)           THIN API LAYER (interface)
       Initialize(vram, size, swizzle tables, shader defines)   wrap memory, compile shader, build pipeline
       Submit(Batch)                                             copy arrays, encode segments, commit
       WaitIdle()
     └─ Metal: gs_metal_device.mm (~450 lines, with the timing statistics and the reference device)
  └─ shader logic: gs_hw_shader_common.h      SHADING-LANGUAGE-NEUTRAL (common subset of MSL and GLSL)
       + a per-API prelude (types, resource access functions) and entry points (in the device file)
       + constants generated from the C++ enums (GSHwRenderer::ShaderDefines), so C++ and shader cannot disagree
       + swizzle tables probed from the CPU backend's own read functions (GSHwRenderer::BuildSwizzleTables)
```

### Per-batch data (what a device receives)

| Array | Content |
|---|---|
| vertices | 32-byte raster-quad corners: x, y, state index, record index, flat colour/Z/fog |
| states | 16 words per state record (frame, Z, scissor, TEST, ALPHA, flags+kind, fog colour, TEX0, CLAMP, TEXA, CLUT version) |
| records | triangle: 3 × 16 floats (screen xy, Z as hi+lo, fog, rgba, s/t/q, u/v, winding, 1/|denom|); sprite: 8 floats |
| clut | CLUT versions: 512 entries × 2 words (source descriptor, or a baked value) |
| staging | upload payloads |
| segmentEnds | vertex index of each barrier |

Plus two buffers that live for the whole run: local memory (shared, no copy) and the swizzle tables.

### Sync points

| Event | What happens |
|---|---|
| FINISH | commit the batch (no wait) |
| present (window, every vblank) / frame capture | commit, wait, copy local memory, convert on the presenting thread |
| local-to-host (VIF1 DIR=0 read-back, fix 8) | commit, wait, CPU backend does the transfer |
| local-to-local, ClearFramebuffer, WriteVram | commit, wait, CPU backend |
| ReadVram, SnapshotVram | commit, wait |
| upload or draw over the source of a live CLUT entry | commit, wait, bake those entries (rare after block granularity: ~0 per second in menus) |
| > 300k vertices queued | commit (no wait) |

## Where the GPU time goes, and the shader's two halves (session 36)

Measured with `PS2X_GS_METAL_TIMING=1` (per command buffer: queue, GPU and completion time from
`MTLCommandBuffer.GPUStartTime/GPUEndTime`, time the game thread blocked on the in-flight limit) and with
measurement-only shader variants (`PS2X_GS_METAL_EXP=noop|cover|notex|nowrite|norog`, wrong output):

| Entrance, one frame ≈ one command buffer (~140k raster vertices, ~130 passes) | GPU ms per buffer |
|---|---|
| session 35 shader | 140 |
| empty fragment shader (raster + 130 pass starts) | 6 |
| coverage test only | 7.5 |
| no texture sampling | 41 |
| no frame/Z read-modify-write | 120 |
| no raster order group (wrong when fragments overlap) | 40 |
| **session 36 shader** | **42** |

So the GPU was busy >100% of the time (several buffers overlap) and the game thread was blocked on the 3-buffer
limit about 55% of the time: the "GPU 10–30%" of session 32 was measured in light scenes. The cost was neither pass
overhead nor ALU work but the **raster order group**: Metal made each fragment wait for the earlier fragments of its
pixel before the texture sampling (8 Mpx per frame, ~90% bilinear T8 with a 32-bit CLUT, overdraw ~28 in the
entrance), so the long chains of dependent texture/CLUT loads of overlapping fragments ran one after the other.

The fragment shader is now in two halves:
- `gs_shade` (coverage, attributes, texture, fog, alpha test, frame/Z addresses: `gs_pixel_prepare`) is called with a
  resource set whose frame/Z pointers are null, so nothing in it can be tied to the raster order group;
- `gs_commit` / `gs_pixel_commit` is the ordered part: frame and Z loads (independent, both in flight), tests,
  blend, stores.
The arithmetic is unchanged (the CPU order of reads and early returns differs only where reads have no effect).
Smaller changes: page sizes as shifts instead of divisions; the in-page swizzle table offset per PSM generated as
code (`GS_SWZ_OFF`, it was a dependent load); the texture state loaded once per fragment (`GsTexState`); the two
halves of a 32-bit CLUT entry read with one load when both come from the same word (the usual case); every render
pass sized to the area its quads reach instead of 2048×2048 (`PS2X_GS_METAL_FULLRT=1` = old behaviour).

Identity: the synthetic test passes byte for byte; `PS2X_GS_VERIFY=gpu` runs the session-35 shader
(`gs_hw_shader_ref.h`) as a shadow renderer on the same commands (status file, session 36). `PS2X_GS_METAL_REF=1`
makes the session-35 shader the main one (fallback).

## Higher internal resolution: planes of local memory (session 39, `PS2X_GS_SCALE=N`)

What PES6 renders into, and reads back as a texture, was measured first (`PS2X_GS_RTTLOG=1`, 420 s through menus,
entrance, match and training): two render targets only, the 3D frame (FBP 0x000, CT32, 512 wide, Z16S at 0x0C0) and the
display buffer (FBP 0x080, CT16S); and **one** render-to-texture pattern, the copy of the frame into the display buffer:
sixteen 32x512 sprites, point sampled, texels mapped 1:1 to pixels, blended with the frame's alpha. No shadow maps, no
blur or bloom chain, no half-resolution post-processing, no CLUT taken from a drawn buffer. Besides that the game reads
the display buffer back once after the entrance (VIF1 DIR=0, 253 rows: the freeze frame while the match loads) and
uploads it again.

Design (the ParaLLEl-GS idea, kept inside this renderer's "local memory is the truth" model):

- Local memory exists N^2 times, all in the real swizzled layout: **plane** `i + j*N` holds every pixel as sampled at
  `(x + (i + 0.5)/N, y + (j + 0.5)/N)` instead of the pixel centre. Plane 0 *is* the runtime's local memory; planes
  1..N^2-1 are one extra Metal buffer ((N^2-1) x 4 MiB).
- With N > 1 the device draws every segment once, at N times the size, instead of the native pass: fine pixel
  `(fx, fy)` = native pixel `(fx/N, fy/N)` of plane `(fx%N) + (fy%N)*N`. The fragment shader is the same GS pipeline
  (`gs_shade` takes the sample position as a parameter; natively it is `x + 0.5` as before), so coverage, Z, colour,
  fog, UVs are evaluated at the sub-pixel position: geometry edges and textures get the extra detail. One fine pixel is
  one memory location of one plane, so the raster order group orders exactly the same-pixel accesses.
- Sprites keep native-pixel coverage (their corners are whole native pixels): adjacent sprites and HUD strips cannot open
  gaps, and 1:1 HUD text stays crisp (`floor(u)` of a 1:1 sprite gives the same texel in every sample).
- Uploads and CLUTs: an upload quad writes its pixel into every plane, so uploaded textures and palettes are identical in
  all planes and are read from plane 0. CLUT entries are read from plane 0.
- **Drawn textures** (render-to-texture): the renderer keeps a page map of where draws wrote (`m_hiDetail`, cleared by
  uploads). A textured primitive touching such pages gets `GSF_HITEX`: it samples the planes as one N-times larger texture
  (fine texel `T = floor(u*N)` point, `u*N - 0.5` bilinear; fine texel `T` = native texel `T div N` of plane `T mod N`;
  clamp at fine resolution, repeat per native texel). For PES6's frame copy this maps every fine pixel exactly onto the
  fine texel rendered for it, so the display buffer is a full N-times copy of the frame.
- CPU-side operations (local-to-local transfers, clears, single writes, uploads outside 2048x2048) run on every plane
  with one CPU backend per plane, so a copied area keeps its detail. Local-to-host (the read-back) reads plane 0.
- Presentation: (session 39) every plane is presented with the normal CPU presenter (circuits, PMODE, deinterlacing), in
  parallel (`dispatch_apply`), and the N^2 pictures are interleaved into one `N*w x N*h` picture (`gsHwHiResFrame`;
  since session 42 in one pass, below), which the window draws (filter and AA: "Window picture") and the headless capture writes as `hframe_<vblank>.png` next to `frame_<vblank>.png`. The
  asynchronous snapshot also copies, from planes 1.., only the bytes the display reads.

Session 42: the N^2 CPU presentations are gone. `GSCpuBackend::PresentPlanesInterleaved` does what
`PresentFromLocalMemory` does (circuit choice, preferred source, the alpha rules of `CopyFrameToHostRgba`, PMODE
merge with BGCOLOR/MMOD/ALP, alpha normalisation) once: the memory offsets of every displayed pixel are computed with
the backend's own read functions (probe memories whose words hold their own index, so the offsets match by
construction), cached per display setup, and then each plane is gathered (one `dispatch_apply` job per plane) straight
into the interleaved picture. Cases it does not reproduce (field deinterlacing other than `off`, the black-frame
fallback for a display at FBP 0, formats other than CT32/24/16/16S) fall back to the old per-plane presentation, with a
log line. `PS2X_GS_HIRES_PRESENT=cpu` = the old way, `=check` = both, compared every time (log every 250 pictures):
0 differing pictures in 2750+ comparisons (boot, menus) plus the match frames of a ×2 run. The window thread's latch at
×2 went from ~16 ms to ~3.5 ms per vblank (most of what is left is the native plane-0 presentation and the copy).

Consequences: with N > 1 native local memory holds the samples of plane 0 (a quarter-pixel off the pixel centre at
2x) instead of the exact native rendering; the CPU read-back and the freeze frame see that (invisible), and
`PS2X_GS_VERIFY` comparisons are only meaningful at scale 1. With N = 1 nothing of this runs: same pipeline, same
passes; verified identical (status file, session 39).

## Window picture: filter and antialiasing (session 42)

The window (raylib, OpenGL) draws the presented picture (native, or the ×N picture) with
`ps2xRuntime/src/lib/ps2_present_post.inl`, on the GPU:

- **Filter** `PS2X_PRESENT_FILTER` (F1 cycles it while playing): `nearest` (default at scale 1: the old drawing, same
  calls, verified pixel-identical), `bilinear` (default at scale ≥ 2), `sharp`, `bicubic`, `metalfx`. The three
  shader filters read texels with `texelFetch` and weight them: `bilinear` = tent kernel, `bicubic` = Catmull-Rom,
  both **widened by the minification ratio when the window is smaller than the picture** (a ×2 picture of 1024×1024 in
  the default 640×448 window is shrunk ~2.3× vertically: plain hardware bilinear skips texels and the grass shimmers;
  the widened kernel is a proper resolve, antialiasing for free). `sharp` = exact area coverage of the window pixel
  (crisp texels, smooth borders when enlarging; a box average when shrinking).
- **`metalfx`**: Apple's MetalFX spatial scaler (`ps2_metalfx.mm`) from the picture to the window size. MetalFX is
  loaded at run time (`dlopen` + `NSClassFromString`, no link dependency); where it is missing the filter falls back to
  bilinear with a log line. The picture is taken from its CPU copy (the window already has it for the texture upload),
  upscaled asynchronously on its own command queue and shown when finished (at most one picture late; a picture is
  dropped if the previous upscale is still running); the result is read back and uploaded as a GL texture of the window
  size. `PS2X_AA` is not applied with it. Cost: 0.76–0.88 ms of GPU per picture (×1 → window, in the game), 0.5–7 ms
  offline for 512×511 → 1024×1022 with the GPU shared.
- **`neural` / `neural4`** (session 43, `ps2_neural.mm`, `docs/NEURAL_UPSCALE.md`, "In the game"): the ×1 picture through the
  small upscaler network (Core ML, Neural Engine), ×2 or ×4, then the widened bilinear resolve to the window. Core ML
  is loaded at run time like MetalFX; it runs on its own thread, the window shows the newest finished result (the
  bilinear picture until the model is loaded), pictures identical to the previous one are not upscaled again. Only at
  `PS2X_GS_SCALE=1`; no `PS2X_AA`. **F4** switches between `neural` and the filter used before it.
- **Antialiasing** `PS2X_AA` (F2): `off` (default) | `fxaa`: FXAA 3.11 quality (preset 12, luma from RGB) at the
  picture's own resolution into a render texture, then the filter. SMAA 1x was not done: it needs the area and search
  lookup textures (~180 KB of data from the reference implementation) and three passes.
- F3 toggles `PS2X_GS_TEX_FILTER=force-bilinear`; the overlay line at the top shows the three settings for 2 s.
- `PS2X_PRESENT_STATS=1` adds `[present] window GPU (...)` (GL timer queries around the drawing, never waited for)
  and `[present] MetalFX spatial: ... ms GPU per upscaled picture`.
- The texture filter is set only when it changes (setting it every frame made Apple's GL stall on the freshly updated
  texture: 4–10 ms of draw time in the first version).

Measured (window, M3): ×2 menus bilinear+fxaa 0.9–1.0 ms GPU per drawn frame, ×2 match bilinear 1.2–2.0 ms, ×1
nearest 0.5 ms; offline on a match frame (`work/aa/preview`, the same `.inl` on a captured `hframe`): 0.3–1.7 ms by
filter and window size (bicubic the dearest). Comparisons: `work/upscale/aa/`.

Choice of defaults: at ×2 the picture already has 4 samples per native pixel; with the widened bilinear the edges are
smooth and FXAA mostly softens texture detail (grass) further, so `PS2X_AA=off`. At ×1 the default stays the unchanged
picture. Recommended for playing at ×1 (full speed): `PS2X_PRESENT_FILTER=sharp PS2X_AA=fxaa` (crisp pixels with the
stair steps softened) or `metalfx` (sharper, edge-adaptive, keeps the aliasing of thin details); `bilinear` is the
softest.

MetalFX against the supersampled truth (the 24 validation frames of `docs/NEURAL_UPSCALE.md`, PSNR on luma, same
crops; `work/aa/mfx/`): ×2 bilinear 28.89 / MetalFX 27.33 dB, ×4 bilinear 27.42 / MetalFX 26.81 dB (this computation
gives bilinear ~0.4 dB above the neural doc's table; compare differences, not absolutes). Like Lanczos and bicubic in
that table, MetalFX sharpens the ×1 aliasing (goal net dots, thin lines) instead of averaging it, so it loses PSNR
against a smooth supersampled target while looking crisper; the neural models gain +1.1 dB (×2) over bilinear.
Side by side with the neural crops: `work/upscale/aa/confronto_metalfx_neurale_{007000,003400}_x2.png`.

`PS2X_GS_TEX_FILTER=force-bilinear`: in the match it changes nothing (deterministic ×1 frames identical: every textured
3D triangle is already bilinear); in the menus a few hundred to a few thousand pixels change, without visible effect on
text or UI (sprites keep the game's filter).

## Fill rule (session 42, `PS2X_GS_FILL_RULE=top-left`, opt-in)

Both renderers use inclusive edges with a 1e-4 epsilon on the barycentric weights, so pixels on (or within the
epsilon of) an edge shared by two triangles are drawn twice: with blending, a thin lighter line along the shared
edges of the pitch's two-triangle quads and of full-screen fades. `PS2X_GS_FILL_RULE=top-left`
(`runtime/gs/gs_fill_rule.h`) evaluates each edge function in a canonical direction (from the endpoint with the
smaller y, then smaller x), so the two triangles sharing an edge see exactly opposite values and exactly one covers
each pixel; a pixel exactly on an edge goes to the triangle it is a top or left edge of. The code is one macro
compiled as C++ (CPU backend) and stringified into both Metal shaders, so the renderers keep agreeing. Attributes
still use the same barycentric weights at the pixel centre.

Coverage is tested at the pixel's integer position (x, y), not at the centre: PES6 puts full-screen quads at
-0.5..510.5, so with centre sampling their right/bottom edges fall exactly on pixel centres and the top-left rule
dropped the last column and row (seen on the title screen in the first version). At integer positions, axis-aligned
edges at whole or half pixels cover exactly what the inclusive rule covered; only shared (diagonal) edges change. This
also suggests the GS itself samples coverage at integer positions.

Checks: synthetic test (`work/aa/gstest`, an additive mesh of 216 jittered two-triangle quads with 1/16-pixel
vertices): top-left 0 pixels drawn twice and 0 holes, CPU = GPU byte for byte; inclusive 192 pixels drawn twice. In
the game (deterministic ×1 runs `work/aa/runs/tl2` vs `inc`): the title screen differs in 152 pixels (edges), the
match along quad edges, HUD box borders and model silhouettes (the inclusive picture is on average ~5 levels brighter
on those pixels, the double blending); no holes seen. It stays opt-in because the default must remain the verified
picture; a comparison with real hardware or PCSX2 on a GS dump would decide whether it becomes the default.

## Switches

| Switch | Effect |
|---|---|
| `PS2X_GS_BACKEND=metal` | hardware renderer (falls back to software with a log line if Metal is unavailable or fails) |
| `PS2X_GS_VERIFY=1` | run the CPU backend on a shadow copy with the same commands; `PS2X_GS_SNAP` snapshots then log `[gs:verify]` pixel/byte differences and write `vsnap_*.rgba` |
| `PS2X_GS_HWSTATS=1` | primitives, submits, barriers, waits, CLUT bakes per 200k primitives |
| `PS2X_GS_METAL_INPASS_BARRIER=1` | experiment: in-pass memory barriers instead of pass splits (wrong on Apple GPUs) |
| `PS2X_GS_OPSTATS=1` | (any backend) GS operation counts and two barrier/wait models, every 2 s |
| `PS2X_GS_VERIFY=gpu` | shadow is a second Metal renderer with the session-35 shader; snapshots compare the two GPU pipelines |
| `PS2X_GS_METAL_REF=1` | main renderer uses the session-35 shader (fallback) |
| `PS2X_GS_METAL_TIMING=1` | per command buffer: queue/GPU/completion µs, vertices, passes, blocked time, every 2 s |
| `PS2X_GS_METAL_INFLIGHT=n` | command buffers in flight (default 3) |
| `PS2X_GS_METAL_FULLRT=1` | every pass 2048×2048 (session 35) instead of fitted to its quads |
| `PS2X_GS_METAL_EXP=...` | measurement only, wrong output: `noop`, `cover`, `notex`, `nowrite`, `norog` |
| `PS2X_GS_SCALE=N` | (2..8, session 39) render at N times the resolution in N^2 planes of local memory; default 1 = native, unchanged. Since session 46 also with the fast renderer (`PES6_GS_RENDERER=fast`, same planes and pictures, `docs/GS_FAST_RENDERER.md`) |
| `PS2X_GS_HIRES_EXP=sameplane` | measurement only (wrong output): every high-resolution sample in plane 0 |
| `PS2X_GS_RTTLOG=1` | (study) textured primitives that read pages last written by a draw, and all render targets, every 10 s |
| `PS2X_GS_HWSTATS=1` | now also pixel areas per 2 s (quads, covered, textured, bilinear, paletted, 32-bit CLUT, blended, Z-tested) |
| `PS2X_GS_HIRES_PRESENT=cpu\|check` | (session 42) ×N picture: the old N^2 CPU presentations / both, compared (default: one pass for all planes) |
| `PS2X_PRESENT_FILTER=nearest\|bilinear\|sharp\|bicubic\|metalfx\|neural\|neural4` | (session 42/43) window scaling filter; default nearest at ×1, bilinear at ×N; F1 cycles, F4 = neural ↔ previous |
| `PS2X_NEURAL_MODEL`, `PS2X_NEURAL4_MODEL`, `PS2X_NEURAL_UNITS=ane\|all\|gpu\|cpu` | (session 43) Core ML models of `neural`/`neural4` (`.mlmodelc`/`.mlpackage`); compute units, default ane (all/gpu compete with the GS); `PES6_NEURAL_SIZE=small\|medium\|large` in play.sh / the app picks the ×2 model |
| `PS2X_AA=off\|fxaa` | (session 42) post-process antialiasing in the window; default off; F2 |
| `PS2X_GS_TEX_FILTER=game\|force-bilinear` | (session 42) textured triangles sampled bilinearly whatever TEX1 says (sprites keep the game's filter); F3 |
| `PS2X_GS_FILL_RULE=inclusive\|top-left` | (session 42) triangle fill rule of both renderers; default inclusive (unchanged) |

## Adding an OpenGL 4.6 or Vulkan device (Windows)

Nothing in the core changes; write a `GSHw::Device` and a prelude:

1. **Memory.** A 4 MiB SSBO (`std430 buffer Vram { uint vram[]; }`). There is no unified memory: keep the runtime's
   array as the CPU copy and mirror it. Uploads, CLUTs and draws only happen on the GPU, so the GPU copy is
   authoritative while work is queued; `WaitIdle()` must also copy the SSBO back to the CPU array (a 4 MiB
   `glGetBufferSubData` / `vkCmdCopyBuffer` to a host-visible buffer, ~1 ms) before the CPU backend touches it, and any
   CPU write (transfers done by the CPU backend, bakes do not write) must be copied back up. Simplest correct rule:
   after a CPU-side operation that may write (local-to-local, ClearFramebuffer, WriteVram), upload the whole 4 MiB
   (or the touched pages: the core already knows them). A persistently mapped coherent buffer
   (`GL_MAP_PERSISTENT_BIT|GL_MAP_COHERENT_BIT`, or Vulkan `HOST_COHERENT` memory on a ReBAR/UMA GPU) removes most of it.
2. **Ordering of same-pixel accesses.** Raster order groups correspond to *fragment shader interlock*:
   `GL_ARB_fragment_shader_interlock` (`layout(pixel_interlock_ordered) in; beginInvocationInterlockARB(); …
   endInvocationInterlockARB();` around `gs_write_pixel`) or Vulkan `VK_EXT_fragment_shader_interlock`
   (`fragmentShaderPixelInterlock`). NVIDIA (Maxwell+) and Intel support it; AMD exposes it on recent drivers only.
   Without interlock there are two fall-backs: (a) split every batch so that no two primitives in one draw overlap
   (the core can test bounding boxes; costly for dense 3D), or (b) the ParaLLEl-GS route: rasterise in a compute
   shader with tile binning, one workgroup per tile processing primitives in order. (b) is the robust long-term option
   and reuses `gs_hw_shader_common.h` unchanged (it only needs `gs_fragment` called in order per pixel).
3. **Barriers between segments.** `glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT)` between draw calls (works in GL,
   unlike Metal's in-pass barrier), or a Vulkan pipeline barrier fragment→fragment on the SSBO (outside a render pass,
   or a subpass self-dependency with `VK_DEPENDENCY_BY_REGION_BIT` not set).
4. **Render pass without attachments.** GL: an FBO with no attachments and `GL_FRAMEBUFFER_DEFAULT_WIDTH/HEIGHT` =
   2048. Vulkan: a render pass with zero attachments, or dynamic rendering with `renderArea` 2048×2048.
5. **Prelude.** Map the neutral names: `#define float2 vec2`, `float3 vec3`, `float4 vec4`, `uint2 uvec2`, `uint4 uvec4`,
   `INLINE` empty, `RES_DECL`/`RES` empty (resources are globals in GLSL); `VRAM_LD32(i)` = `vram[i]`,
   `TEX_LD32` the same; `VRAM_ST16`/`VRAM_ST8` cannot store 16/8 bits into an SSBO without
   `GL_EXT_shader_16bit_storage`/`8bit_storage`, so implement them as `atomicAnd`/`atomicOr` on the containing word
   (as `VRAM_NIB` already is); `fma` exists in GLSL 4.0+; `REC_LD` etc. are SSBO reads. In GLSL the common functions
   take no resource parameter: the prelude defines `RES_DECL` and `RES` as empty, which is why every access goes
   through these macros.
6. **Vertex stage.** Pass-through of the 32-byte quad corners (`gl_VertexID` into an SSBO, or a vertex buffer),
   `flat` outputs for the 5 integers; `gl_FragCoord.xy` gives the pixel.
7. **Framebuffer fetch is not used.** This design never relies on Apple's programmable blending (framebuffer fetch):
   blending, destination alpha, FBA and masks are all computed from the SSBO under the interlock, so a GL/Vulkan
   device does not need `EXT_shader_framebuffer_fetch` either. (A GSdx-style renderer would need it, or
   `GL_KHR_blend_equation_advanced`/texture-barrier ping-pong, for the `(A-B)*C` modes that fixed-function blending
   cannot express; that is one reason this design was chosen.)

## Limits and known differences

- In 3D scenes most pixels differ from the CPU backend by 1–3 levels (a few pixels per frame by more): the C++ and
  Metal compilers fuse multiply-adds in different places (bilinear weights, S/Q, barycentrics). 2D screens and the
  synthetic tests are bit-identical. Measured with `PS2X_GS_VERIFY=1` (status file, session 32).

- Feedback *inside one primitive* (a sprite sampling pixels it writes itself, e.g. a one-pixel blur offset): the CPU
  writes rows in order, the GPU in tiles. Between primitives the hazard tracking orders them. Real hardware differs
  from both (texture cache).
- The CPU backend keeps up to 16 texture pages cached until TEXFLUSH or a transfer; the GPU always reads memory. A
  game that renders into a texture without TEXFLUSH would see stale texels on the CPU backend, not on Metal. PES6
  sends TEXFLUSH.
- Triangle edges follow the CPU backend (inclusive edges with a 1e-4 epsilon), not the GS's top-left rule, so the thin
  seam on shared edges of blended two-triangle quads is the same on both; `PS2X_GS_FILL_RULE=top-left` (session 42,
  "Fill rule") removes it in both renderers.
- Dithering (DTHE), COLCLAMP off and SCANMSK are not implemented by either renderer.
