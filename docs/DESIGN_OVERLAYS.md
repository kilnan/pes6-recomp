# Overlay design: 27 code images in one native binary

## Facts this relies on (all checked against the binaries)

- The game has 27 code images: the resident ELF and 26 MWo3 overlays. Overlays are loaded
  verbatim at fixed addresses; nothing is relocated.
- Overlays share address ranges, and ranges of different slots overlap too
  (`game.ovl` text reaches 0xC9A2C0, covering the slots at 0xAE1800 and 0xB8F800).
  So a code address means nothing without knowing which image is in memory.
- Every overlay goes through one routine after its bytes are in RAM:
  `0x1FCEE0(a0 = load address, a1 = offset of BSS)`. It flushes the cache, clears BSS and
  runs the static-initialiser table `[hdr+0x18, hdr+0x1C)`. Both the disc path
  (callback `0x1FCDE0`) and the install-from-memory path (`0x1FCB10`) call it.
  In all 37 overlays on this disc the initialiser table is empty.
- PS2Recomp's generated code never calls another function by symbol across a call
  instruction. `jal`, `j`, `jalr` and `jr` all go through
  `runtime->dispatchGuestBranch(target address)`, which indexes one dense table by guest
  address. The only direct C++ calls are fall-throughs into the next function of the same
  image.

## Decision: thin layer, no fork of the recompiler

Because every transfer already goes through an address-indexed table, multi-image support
does not need changes to the recompiler. It needs (a) symbols that do not collide and
(b) a table whose contents follow what is loaded. Both are done outside upstream:

| Piece | Where | What it does |
|---|---|---|
| `recomp/tools/mk_image_elf.py` | ours | wraps an overlay as a minimal ELF so the stock recompiler reads it |
| `recomp/tools/recompile_images.py` | ours | runs stock `ps2_recomp` once per image |
| `recomp/tools/postprocess.py` | ours | puts each image's functions in `namespace img_<name>`, merges them into unity chunks, turns the generated table initialiser into a per-image entry list |
| `recomp/runtime/pes6_images.*` | ours | owns the dispatch table, activates/evicts images, hooks the loader |
| `recomp/patches/*.patch` | ours, applied to `ext/PS2Recomp` | only what cannot be done from outside (currently: headless run) |

PS2Recomp is GPL-3.0, so anything linked with its runtime is GPL-3.0 if distributed.
Upstream can be re-pulled at any time: re-apply the patches, re-run the tools.

## Run-time model

- One dense table covers guest addresses `0x00100000–0x00D40000` (4 bytes per slot entry
  index, one host pointer each, about 25 MB). It replaces the table the recompiler would
  generate.
- Each image has a constant entry list `{guest address, host function}`. It includes the
  function starts and every resumable entry point inside functions (the recompiler's
  functions are re-enterable at call-return points for its cooperative scheduler).
- **Resident image**: its entries are written once at start.
- **Activation**: the table slot for `0x1FCEE0` points at our hook. The hook reads the
  MWo3 header from guest memory at `a0` (magic, id, sizes), finds the image by id, then:
  1. evicts every active image whose memory range `[load, load+file+bss)` intersects the
     new one (clears its table entries);
  2. writes the new image's entries;
  3. calls the original recompiled `0x1FCEE0`, which clears BSS and runs static
     initialisers exactly as the game does. Initialisers are reached through `jalr`, so
     they already resolve to the new image.
- **Data-only overlays** (realcondition*, leagueWork, dlheaparea) take the same path; they
  have no entries, but they still evict overlapping code images.
- **Slot release**: `0x1FC850(slot)` zeroes a slot's memory. It is hooked to evict the
  images of that range, so a stale call fails loudly instead of running the wrong code.

## How each kind of transfer resolves

| Transfer | Resolution |
|---|---|
| `jal`/`j` inside an image | table lookup; entry belongs to the same image |
| `jal`/`j` resident → overlay, overlay → resident, overlay → overlay | table lookup; whatever image is active at that address. No static choice is made, so the 888 offline call sites whose target is a function start in more than one image need no special handling |
| Function pointers in data (vtables, callback tables) | they hold guest addresses; `jalr` looks them up in the table at call time. Static scan of words that equal a function start: 4,339 in offline-overlay data point into the same overlay, 661 into another overlay's range, 49 into the resident image; resident data holds 799 pointers to resident functions and 145 into overlay ranges. (Counts are upper bounds: a data word can equal a code address by chance, as in the `realcondition*` text tables.) |
| `jr` jump tables the recompiler could not resolve | recompiler's own fallback: dispatch by address inside the same function |
| `jr ra` | host return; the caller checks `ctx->pc` against its fall-through |
| Call to an address with no active image | runtime's missing-function report (address, caller); the harness stops there |

## Known limits

- An overlay evicted while one of its functions is still on the host stack keeps running
  old host code. The original would crash in that case, so this is not expected.
- Code built or patched at run time is not supported. None was found outside the
  network overlays (`https.ovl`/DNAS), which are out of scope.
- `NTGUI2EU.ELF` (network setup program) is not built.
- The network images (netlib, lobby, connect, https, ime) are translated but will not be
  linked in the offline build; their load requests have to be refused at the menu level.

## Status

Implemented in `recomp/`. `pes6_headless --selftest` places `bootset.ovl` and then `mc_conv.ovl` (same slot,
0x8F6000) in guest RAM, activates each through the routine the loader hook uses, and runs one leaf function of
each through the dispatch table: all 9 checks pass. The real loader path (`0x1FCEE0` reached by the game itself)
has not run yet, because the headless boot stops before the first overlay request (see `docs/PHASE1_REPORT.md`).
