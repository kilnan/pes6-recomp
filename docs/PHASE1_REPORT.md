# Phase 1 report: function maps, multi-image recompilation, headless boot

Date: 2026-11-22. Legend as in Phase 0: **[F]** verified here, **[I]** inference, **[?]** not determined.
No full build of the generated C++ was run (by instruction); only subsets.

## 1. Function maps (27 code images)

Tool: `tools/funcmaps.py` → `work/funcmaps/<image>.csv`, `validation.json`, `table.md`.

- **Sources of starts.** pes6decomp inventories (local input data only, revision `f53cdc2`), plus `jal`
  targets, plus cross-image `jal` targets. The "address after a `jr ra`" heuristic is used only where no
  inventory exists (in practice: `https.ovl`), or where something stores that address.
- **Totals [F].** 34,083 functions over 27 images; 24,958 in the 22 offline images, of which 24,806 come
  from the inventory and 152 from our analysis.
- **Data in text fixed [F].** `0x371180–0x372AE0` of the resident ELF is SDK data (library ident strings,
  tables, and kernel-mode code blobs linked for `0x8007xxxx`). It is no longer mapped; the 32 recompiler
  errors of Phase 0 are gone.
- **Validation [F].** Every `jal`/`j` in the 22 offline images was checked: 104,743 calls inside the own
  image, 55,279 into the resident image, 18,498 into an overlay range. **0 targets fail** (each lands on a
  function start of the resident image or of at least one image that can occupy that address). 888 call
  sites have more than one candidate image; they are resolved at run time by design.
- **Network images.** 396 bad targets, 393 of them in `https.ovl` (DNAS: data or encrypted code in text).
  Out of scope.
- **Coverage.** Functions cover 95.3%–99.9% of each image's text bytes; the rest is padding and data
  islands [I: not inspected one by one].
- **Three bugs found in my own heuristics along the way** (all fixed): splitting GCC functions at inner
  `jr ra`; treating a delay slot as a function head; losing never-called stubs when the heuristic was dropped.

## 2. Multi-image recompilation

Design: `docs/DESIGN_OVERLAYS.md`. Decision: **thin layer around stock PS2Recomp, no fork of the
recompiler.** Its generated code already routes every `jal`/`j`/`jalr`/`jr` through one address-indexed
table, so overlays only need distinct symbols and a table that follows what is loaded.

- **Recompiler [F].** Stock `ps2_recomp` run once per image (overlays wrapped as minimal ELFs): 34,044
  functions, 358,765 resumable entry points, 681 MB of C++, about 7 s for all 27 images. Unhandled
  instructions: 0 in the 26 non-DNAS images, 1,258 in `https.ovl`. 2,162 functions use the recompiler's
  run-time fallback for unresolved indirect jumps.
- **Post-processing [F].** Each image goes into `namespace img_<name>`; functions are merged into
  translation units keyed by guest address (16 KB buckets), so adding a function rebuilds one file.
- **Run-time layer [F]** (`recomp/runtime/`): one dense table for `0x100000–0xD40000`; activation from the
  MWo3 header at the hook on `0x1FCEE0`; eviction by memory-range overlap; hook on slot release `0x1FC850`.
- **Static initialisers [F].** The table `[hdr+0x18, hdr+0x1C)` is empty in all 37 overlays, so the original
  routine (still called by the hook) only flushes the cache and clears BSS.
- **Function pointers [F, static scan, upper bounds].** Offline-overlay data: 4,339 words pointing into the
  same overlay, 661 into another overlay's range, 49 into the resident image. Resident data: 799 to resident
  functions, 145 into overlay ranges. All resolve through the same table at call time.
- **Self-test [F].** `pes6_headless --selftest`: bootset then mc_conv in the same slot, one leaf function of
  each executed through the table, eviction verified. 9 of 9 checks pass.
- **Compile-time data point [F].** 5,705 functions (resident subset + two overlays, about 75 MB of C++)
  build in about 1 minute with 3 jobs at `-O1`. Extrapolated [I]: all offline images in roughly 10 minutes.

Upstream patch set: `recomp/patches/ps2recomp-local.patch` (145 lines, against `e563698`): headless run
mode, and a fix for interrupt/callback stacks being carved out of a main stack that sits at the top of RAM.
PS2Recomp is GPL-3.0; a binary linked with it is GPL-3.0 if distributed.

## 3. Headless boot

**Does PS2Recomp's runtime build on macOS arm64? Yes [F]** (library `ps2_runtime` + `ps2_iop`, via
sse2neon; raylib is fetched and linked but no window is opened in headless mode).

What is used from it: memory, EE scheduler (threads, semaphores, vblank, INTC), syscall HLE, SIF/RPC HLE,
the IOP emulator running the game's own IRX modules, CD sector reads from the ISO.
What is not usable as is: it has no headless mode (patched), rejects the retail ELF (one program header
lies outside RAM; worked around with a one-header copy), its `sceCdSearchFile` resolves against a host
folder (replaced by an ISO9660 lookup with real sector numbers), and SDK functions must be bound by
address because the ELF is stripped.

### How far it gets [F] (`recomp/run_headless.sh`, resident subset 5,616 of 10,134 functions)

1. crt0, `SetupThread`/`SetupHeap`, libkernl start-up (one routine overridden: it scans BIOS kernel RAM).
2. `sceSifInitRpc`, IOP heap, `sceCdInit`, `sceCdMmode`.
3. IOP reboot with `DNAS300.IMG`, then **16 original IRX modules load and start in the IOP emulator**:
   SIO2MAN, MTAPMAN, PADMAN, MCMAN, MCSERV, LIBSD, SDRDRV, CRI_ADXI, USBD, USBKEYBD, CDVDSTM, DEV9,
   AVETCP, DEVGLUE, AVEPPP, AVEDHCP.
4. GS mode set twice: PAL, interlaced, then field mode (`GsSetCrt interlaced=1 videoMode=3 frameMode=0`).
5. Pad and memory-card RPC binds (`0x80000100/101`, `0x80000400`).
6. CRI start-up: `ROMLIST.DIR` read from the ISO, DVCI registers the five AFS archives
   (`DVCI: Total 5 files`), PS2RNA allocates its IOP buffers.
7. The game's vblank interrupt handler (`0x14AA30`) runs each vblank and calls its callback table.

### Where it stops, and why

- **Stop point [F].** The game loads AFS partition 0 (`0_SOUND.AFS`) and polls its status in the loop at
  `0x1807D0` (`0x181290` → `0x15C5A0`). The status stays at 2 ("reading") and never reaches 3. Only one
  `sceCdRead` is ever issued (the one for `ROMLIST.DIR`). No overlay is requested before this completes,
  so **the first overlay load was not reached**.
- **Cause [?].** Not determined. Observed [F]: the two CRI worker threads (ids 5 and 6) run once; the
  vblank handler polls them (`iReferThreadStatus`, 136 times in 8 s) and wakes them only twice. Candidates
  [I]: thread scheduling/priority behaviour of the runtime under a main thread that never blocks; or the
  CRI read path needing a libcdvd call that is not bound or behaves differently under HLE.
- **Second problem [F].** In some runs, after about 10 s, the main thread returns to address `0x54`
  (a saved return address on its stack is overwritten). It only appears once the vblank handler is compiled
  in. The callback-stack overlap I found and patched was real but is not (or not the only) cause.

### SDK bindings in use

62 functions bound to runtime handlers: 32 from names in the local symbol data, 30 identified here by
their SIF RPC ids and command numbers (`recomp/harness/sdk_extra_bindings.txt`, with evidence per line).
Two game-specific overrides: the libkernl kernel scan, and `sceSifSearchModuleByName("dev9")` returning
"not found", which is also how the game learns there is no network adapter.

## 4. What is needed next, in order

1. **Make the CRI file read complete.** Trace thread states and semaphores around ADXM/DVCI; compare with
   CRI ADX sources recovered by other decomp projects. Everything else waits on this.
2. **Find the `0x54` corruption.** A memory watch on the main stack slot (`0x1FFFBE8`) in the harness.
3. **First real overlay load** through `0x1FCEE0` (bootset, then title) once files load.
4. **Full offline link** (all 22 images) when the machine is free: about 10 minutes of compile.
5. **Renderer decision** (see below), then pad input and the movie.
6. Memory card as host files, ADX audio output, then `game.ovl` and VU1.

A PCSX2 debugger session would shorten steps 1 and 2 considerably (reference thread and semaphore
behaviour of the real kernel).

## 5. Decisions for the user

1. **Renderer for milestone 2:** PS2Recomp's own software GS (already linked; slow, by its README),
   PCSX2's GS embedded as a library (most compatible, GPL, more integration work), or paraLLEl-GS
   (unproven on macOS). Recommendation: start with the built-in one to see pictures, decide after.
2. **Use of pes6decomp data.** The maps depend on its inventories (addresses only, kept out of the repo).
   Its licence is unclear. Fine for private use; a blocker to check before publishing anything.
3. **GPL-3.0.** Accepting PS2Recomp's runtime as the base makes any distributed build GPL-3.0.
4. **When to run the full compile** of all offline images (about 10 minutes at 3 jobs, about 700 MB of
   generated C++ already on disk).
