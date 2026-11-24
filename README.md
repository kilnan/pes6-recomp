# pes6-recomp

Private project: a static recompilation of **Pro Evolution Soccer 6 for PlayStation 2 (Europe,
SLES-54203)** into a native program, starting with the offline game (PAL, exhibition match, network
stubbed). Status: early. All 22 offline code images are translated and linked; headless, the game boots
through console and middleware start-up, mounts its archives and loads its first overlay. The screen is
still black. See `docs/PHASE2_STATUS.md` for the current state.

**This repository contains no game data and no generated code.** Everything derived from the disc lives
under ignored folders and is regenerated from your own disc image.

## Layout

| Path | Committed | Content |
|---|---|---|
| `docs/` | yes | `PHASE0_REPORT.md` (feasibility), `DESIGN_OVERLAYS.md`, `PHASE1_REPORT.md`, `PHASE2_STATUS.md`, `GS_METAL.md` (GS on the GPU) |
| `tools/` | yes | analysis scripts: AFS, overlays, code census, function maps |
| `recomp/tools/` | yes | per-image recompilation and post-processing |
| `recomp/runtime/` | yes | multi-image dispatch, loader hook, ISO file lookup, game overrides |
| `recomp/harness/` | yes | headless test program, SDK binding lists, subset seeds |
| `recomp/patches/` | yes | our changes to PS2Recomp, as a patch |
| `disc/` | no | your disc image (`*.iso`) |
| `bios/` | no | your console BIOS dump, only for PCSX2 reference runs |
| `elf/` | no | `SLES_542.03` copied from the disc |
| `work/` | no | extracted files, function maps, generated C++, builds, logs |
| `ext/` | no | third-party checkouts: PS2Recomp, pes6decomp |

## Regenerate everything

Requirements: macOS or Linux, Python 3, CMake, Ninja, a C++20 compiler, `bsdtar`, git.
Put your own disc image in `disc/`, then:

```sh
recomp/setup.sh
work/harness-build/pes6_headless --selftest work/boot/SLES_542.03 work/overlays
recomp/run_headless.sh work/runs/boot.log 10
```

`setup.sh` extracts the small disc files, clones the two third-party projects at pinned revisions, builds
the stock recompiler and the patched runtime, writes function maps for the 27 code images, recompiles
them to C++ and builds the headless harness with all 22 offline images (about 9 minutes at 3 jobs;
`PES6_SUBSET=1` builds a 1-minute boot subset instead). It can be re-run.

Frames: `PS2X_HEADLESS_FRAME_DIR=<dir> recomp/run_headless.sh <log> <seconds>` writes a PNG every 50 vblanks.
Debug switches are listed in `docs/PHASE2_STATUS.md`.

## Third-party code and licences

- **PS2Recomp** (ran-j), GPL-3.0: recompiler and runtime. Cloned into `ext/`, patched by
  `recomp/patches/ps2recomp-local.patch`. A binary linked with it is GPL-3.0 if distributed.
- **pes6decomp** (Subarasheese), licence unclear: only its function-address inventories and symbol
  addresses are read, as local input when generating maps and bindings. None of it is copied here.
- The game, its code and its data belong to their owners. Use your own copy.

This repository's own code is released under GPL-3.0 (see `LICENSE`), the licence of the PS2Recomp
code it patches and links with.
