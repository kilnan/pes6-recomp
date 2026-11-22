# Phase 2 status: file loading, first overlay, full link, frame capture

Date: 2026-11-22/23. Legend: **[F]** verified here, **[I]** inference, **[?]** not determined.
Nothing is left running. No pictures other than black frames yet.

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
