# Phase 2 interim status (kept up to date at each milestone)

Last update: after the INTC_STAT fix. Nothing is left running between steps.

## Done
1. **CRI file read completes.** Cause: the runtime's `ChangeThreadPriority` returned 0 instead of the previous
   priority; CRI saves that value to restore after its critical sections, so the main thread kept priority 1
   and the CRI worker threads never ran. Patched in the runtime.
2. **Stack corruption (jump to 0x54, lost `$s2`) found.** Cause: `INTC_STAT` was stored as a plain value.
   The SDK vsync wait (0x105880) clears the VBLANK bit by writing 1, then waits for it; it saw its own write,
   returned at once and left `SetVSyncFlag` pointing at two dead stack locals. The next vblank wrote flag=1
   and the tick count (e.g. 0x54) into live frames. Patched: write-1-to-clear, bit raised at vblank.
   Side effect of the bug: `0_TEXT.AFS` was never mounted (loop register clobbered). Now all 5 archives mount.
3. **First real overlay load through 0x1FCEE0:** bootset.ovl, loaded by the game from OVER.AFS, activated by
   our hook.
4. **Full offline link:** 22 images, 0 errors, about 9 minutes at 3 jobs, 192 MB binary.
5. **Headless frame capture:** PNG every N vblanks (`PS2X_HEADLESS_FRAME_DIR`). Frames so far are black;
   checked against a VRAM dump: the display buffer really is cleared to black.

Other runtime fixes made on the way (all in `recomp/patches/ps2recomp-local.patch`): bound SDK handlers must
get `pc = ra` before they run; SPU2 AutoDMA paced at playback rate (CRI IOP thread was starving AUDIO.IRX);
DMAC interrupts gated on the D_STAT mask and drained in the scheduler loop; interrupt handlers not
descheduled half-way; callback stacks kept out of the main stack.

## Open
- After bootset loads the screen stays black and no further overlay is requested (checked to vblank 850).
- PCSX2 reference session (now allowed) not yet run.
- `recomp/setup.sh` scratch run: steps 1–3 passed on a clean clone (patch applies, recompiler and runtime
  build); step 4 failed on a missing `mkdir` (fixed, not yet re-run).

## Tools added
`PES6_PROBE`, `PES6_PROBE_ABI`, `PES6_RANGE_TRACE`, `PES6_WATCH_MEM`, `PES6_TRACE_SDK`, `PS2X_IOP_TRACE`,
`PS2X_HEADLESS_VRAM`, `PS2X_HEADLESS_RAMDUMP`.
