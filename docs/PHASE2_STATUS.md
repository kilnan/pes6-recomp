# Phase 2 status: file loading, first overlay, full link, frame capture

## Summary of the night of 22–23 November (read this first)

**Where it stands.**
- The game boots to the main menu with saves on a host memory card (`mc0/`), at full PAL speed in menus.
- An exhibition match starts, and since the last fix of the night (SQRT.S, below) **the stadium renders in full**:
  stands, crowd, roof, floodlights, the goal net and the stadium caption ("Ayase-Nakano Stadium").
  - Frames: `work/snap13/snap_02101.png`, `snap_02301.png`, `snap_02501.png`.
  - Drawn vertices rose about 7× (≈700k per 2M vertex kicks).
- That run only reached the entrance scene within its 330 s, because rendering is now much heavier. Whether players
  show at kick-off is the first thing to check next.

**Bugs found and fixed tonight** (all local, in `recomp/patches/ps2recomp-local.patch` unless noted):
1. **VU1: JR/JALR used a stale register value.** The interpreter applied the "branch reads the old VI" rule to
   JR/JALR too, so `IADDIU vi1,…; JALR vi1` jumped into the wrong code. This one fix took the in-match picture from
   black to the pitch. Conditional branches keep the old rule; no case in this game was found where it matters.
2. **VU1: a bad GIF packet no longer stops the program** (it is dropped, as the hardware keeps going). Programs now
   always run to their end instead of being cut after 65,536 cycles; on hardware the VIF waits for VU1 to finish.
3. **GS: Z is clamped to the Z-buffer format** (16/24-bit) before the test and the write.
4. **Recompiler: VCALLMSR** read past a 16-entry array instead of the CMSAR0 register.
5. **Runtime: float→int conversion (CVT.W.S)** rounded to nearest; the EE truncates and saturates. This shifts
   sin/cos table lookups.
7. **Recompiler: SQRT.S read the wrong register.** The EE's `SQRT.S fd, ft` takes its operand from the *ft* field;
   the translator used fs.
   - Every vector normalisation in the game took sqrt of the wrong register. In the camera code that register was
     0, so forward = (target − eye)/0, atan2 gave ±π/2, and the pitch was clamped at −89°.
   - 78 sites were patched in the generated code, and the translator is fixed. **This was the camera bug.**
6. **Recompiler/runtime: 7 MMI instructions** (PEXEW, PEXEH, PEXCW, PEXCH, PROT3W, PINTH, PINTEH; PREVH too) were
   not to the EE manual. The game uses only PROT3W.

**What is ruled out** (checked, fine): Z test/format as the cause of black frames, late fade/clear passes, VU float
clamping, FTOI saturation, DIV by zero, CLIP and other flag latencies, the VIF double buffer (MSCAL/MSCNT/TOPS),
VU0 multiply-accumulate broadcast, the FPU multiply-add ACC, and the libvu0 matrix inverse.

**Kick-off with players reached (session 24, `work/snap27/snap_01901.png`)**, using `PES6_SKIP_ENTRANCE=1` with
`mc_to_match_plus.txt`. Two more fixes made it possible: VIF1 read-back DMA (session 22) and the Start-based
entrance skip (session 24).

**Open (next):**
1. Spikes on the players (a few skinned vertices); then actual play with pad input.
2. Speed: with full scenes the guest runs well below real time. The session-19 profile puts the GS CPU rasteriser
   at ~74% of the game thread and IOP emulation at ~16%. Session 27: 3 raster bands (`PS2X_GS_THREAD=1
   PS2X_GS_BANDS=3`) give ~1.7× more frames, byte-identical in the menus. Black players in the match camera with
   bands are still to be checked.
3. The remaining 5 bad GIF packets per run (VU address 0x3f10).
4. PMADDW (wrong but unused).
5. Rebuild ps2xRecomp before regenerating code.

**For the user:**
- The ps2xRecomp binary must be rebuilt (`ninja -C work/ps2recomp-build`) before regenerating code, so that fixes 4
  and 6 also reach freshly generated code. They are already patched into the current generated sources.
- PCSX2 is still not usable from the command line (Gatekeeper; quarantine left untouched as instructed).
- Movies are still skipped (`PES6_PLAY_MOVIES=1` plays them).

---

Date: 2026-11-22/23. Legend: **[F]** verified here, **[I]** inference, **[?]** not determined.
Nothing is left running. No pictures other than black frames yet (historical note; see the summary above).

## Session 2 update (read this first; the sections further down are the earlier state)

**"Queue 2 never drains" was not the wall [F].** With probes on the loader functions, the loader pipeline works:
thread 8 (prio 28) reads, thread 9 (29) processes, thread 10 (30) runs callbacks, and the main thread yields to
them every frame because `0x1210E0` (frame start) does `WaitSema(sem[0])`, which thread 8 only signals after a
vblank callback (`0x1800E0`) has released it. All six boot files go through and `Pes6File_AllChannelsIdle`
returns 1 (call 18, about 20 s of guest time). The earlier "never" came from runs that were too short / slower.

**The real wall: boot sub-state 8 waits for a sound upload that never finishes [F].** Scene 0 (`0x1B4850`) is a
10-step machine (sub-state at `0x510FD8`); step 8 polls `0x2D32A0` → `0x26DFF0`, which waits for the sound
upload machine at `0x2558D0` (state at `0x58C5E8`). That machine sends commands to Konami's `AUDIO.IRX`
(RPC 0x770): `0x21` chunk size, `0x23` start, then polls `0x1B` until the IOP says the chunk is in SPU2 RAM.
The third chunk never completes: the IOP side calls `sceSdVoiceTrans(0, 0, iop=0, spu=0x5400, size=0)`, gets
-100 and retries forever. Address and size come from EE globals `0x5843A0/0x5843A8`, filled by
`0x251A70(0x8000)` → `0x255B80` → `j sceSifAllocIopHeap`.

Three causes, all fixed:

1. **Tail jumps bypassed every runtime override [F].** The stock recompiler turns `j func` into a direct C++ call,
   so `replaceFunction` (SDK handlers, overlay hooks, probes) never saw those calls. 1,134 such sites in main
   alone. `0x255B80` reached the game's own `sceSifAllocIopHeap` (an RPC to a heap server the runtime does not
   emulate), which returned 0. Fix: `recomp/tools/postprocess.py` routes tail jumps to a function start through
   `runtime->lookupFunction()`. Needs a full regeneration + rebuild (`recomp/regen_full.sh`, then ninja).
2. **IRX modules got the wrong `start(argc, argv)` [F].** The IOP loader passed (argument byte count, raw bytes);
   MODLOAD passes argv[0] = path plus one string per NUL-separated item. `CRI_ADXI.IRX` is loaded with
   `thpri=39 sdinit=0 spucore=1` and saw none of it. Fixed in `iop_emulator.cpp` (patch).
3. **`look_ctype_table` returned 0 [F]**, so `isdigit()` was false in every IRX: even with proper argv, CRI could
   not parse `spucore=1`. Now returns the class bits. Result: CRI prints "SPU CORE Number = 1" and its AutoDMA
   moved to core 1 (DMA 0x1F801500), leaving core 0 to `AUDIO.IRX`'s voice transfers, as on the console [I: the
   game asks for core 1 explicitly, so sharing core 0 cannot have been intended].

**After those fixes [F]:** the upload finishes, scene 0 returns, the game enters scene 1 (`0x2CBE20`) and then
loops at `0x2CE068` retrying the EE FILEIO client init `0x10A1E8` (it binds IOP RPC 0x80000001, which nothing
serves here). Bound to the runtime's `sceFsInit` (`sdk_extra_bindings.txt`). Next stop [F]: bootset code runs and
returns to `0x8F9A44`, which was never recompiled: **every overlay's text range was 0x40 bytes short**
(`tools/funcmaps.py` ended text at `load + tsz`; the MWo3 size counts from `load + 0x40`, so text really ends at
`load + 0x40 + tsz`, checked against the header's bss address for all 35 overlays). Fixed; this needs step 4 of
`setup.sh` (function maps + recompile all images) and a full rebuild.

The same off-by-0x40 was in `recomp/tools/mk_image_elf.py` (the ELF wrapper's .text section); fixed too, all 21
offline overlays recompiled (`recompile_images.py . <names>`; note zsh does not word-split `$VAR`, list them).

**FIRST PICTURE [F]** (run `work/runs/q3_05.log`, 150 s): scene 1 runs for 3,665 frames and shows the PAL
video-mode dialog: a framed box with "Current Video Mode: PAL (50Hz)" and four options (Continue / PAL 50Hz /
change to PAL 60Hz / ...). Frames: `work/frames_o/frame_000300.png` (already up at frame 300) and
`work/frames_o/frame_002900.png` (identical: the game is waiting for a button). Box, borders, gradients and the
red selection outline render; **the text is garbled** (glyphs lose columns/strokes, e.g. "Cuuren?Mrdo dir M:zAL(50H;"),
so font texture upload/sampling (4-bit CLUT glyphs or the capture of the interlaced field) needs a look [?].
`bootset.ovl` is still the only overlay loaded; title comes after this dialog.

Next steps, in order: (1) pad input (the dialog needs a confirm; or a debug switch to auto-press), (2) the
garbled text, (3) title overlay / movie, (4) speed.

### Session 3 (overnight, autonomous)

**Pad input works [F].** The game uses Sony libpad (EE) talking to `PADMAN.IRX` over RPC 0x80000100/101 and
opens 2 ports × 4 multitap slots; our IOP has no SIO2, so the real PADMAN never sees a controller. The runtime's
own libpad is now bound at the game's libpad addresses (`sdk_extra_bindings.txt`, 23 functions, identified by
behaviour: Init binds 0x80000100, PortOpen called 8×, GetState 8× per frame, Read copies the buffer and returns
its length, Set/GetReqState write/read byte 0x71). Headless input: `PS2X_PAD_SCRIPT=<file>`, lines
`<vblank> <hold> <BUTTON>[+BUTTON]` (examples in `recomp/harness/pad/`). With `CROSS` at vblank 400 the PAL dialog
closes, scene 2 (Boot) starts and loads `defaultdataset`, `memorycard` and `ime` (ime is a network-group image and
not linked: warning only so far). Next screens: memory-card dialogs ("MEMORY CARD (PS2) slot 1 ...", Yes/No):
`work/frames_p/frame_000540.png`, `work/frames_p/frame_000710.png`. Also `PS2X_HEADLESS_FRAME_ON_CHANGE=1` writes a
frame when the picture changes (threshold still too sensitive).

**Garbled text: FIXED [F].** Real cause (the LQ/SQ fix below was a genuine bug but not this one): the VIF1
interpreter, after a DIRECT that leaves a GIF IMAGE transfer unfinished, sent *every following byte* to the GS as
pixels, including the next DMA tag's VIFcodes (NOP + DIRECTHL 0x200). The upload dump starts with
`00000000 51000200`. So every glyph-cache upload was 8 bytes (16 texels) late. Now the continuation is only
taken from DIRECT/DIRECTHL payloads (or from the rest of a DIRECT cut at a buffer end); `ps2_vif1_interpreter.cpp`.
Text and colours are right: `work/frames_s/frame_000300.png` (PAL dialog: "Start Game / Test NTSC(60Hz) / ..."),
`work/frames_s/frame_000600.png` ("MEMORY CARD slot 1-A / Memory card (PS2) not found. ...").

**Past the memory-card check to the logos [F].** Script `recomp/harness/pad/to_title_c.txt`: CROSS on the PAL
dialog, CROSS on "Memory card (PS2) not found", DOWN+CROSS = Cancel on "Check memory card (PS2) again? Retry/Cancel"
(Retry loops). Then `title.ovl` loads, scene 3 runs the logo sequence: KONAMI logo (`work/frames_u/frame_001350.png`,
`frame_001550.png`; thin diagonal seam between its two triangles = minor rasteriser gap) and the JFA licence screen
(`work/frames_v/frame_003000.png`).

**Freeze on the JFA screen: scheduler livelock [F].** The vblank handler (main thread, prio 24) was dispatched
over and over at `0x14AA58` without progress: its time slice had run out while CRI's threads (prio 16/18) were
Ready, so every call inside the handler hit `checkpointDue()` → "reschedule", but the local patch that never
deschedules an interrupt handler sent it straight back → same checkpoint. Vblank counter frozen, all per-frame work
stopped. Fix: `checkpointDue()` renews the slice instead of asking for a reschedule while an interrupt handler runs.
Found with the new `PS2X_SCHED_TRACE_LIVELOCK=1` / `PS2X_SCHED_TRACE_AFTER=<vblank>` traces. (Also made the deadline
batch exception-safe; it was not the cause but could lose events.)

**MAIN MENU REACHED [F]** (run `work/runs/m_03.log`, 200 s, script `recomp/harness/pad/to_menu_a.txt`).
Two more fixes were needed after the logos:
1. *Movie.* The intro movie is a Sony ezmpeg-style player (`0x135C40`: setup `0x1354E0` creates an idle thread
   and a decode thread at prio 41, play loop `0x135840`, cleanup `0x135370`). The decoder only gets CPU on a console
   because the feeding main thread (prio 21) blocks on disc reads; here reads finish at once, the decoder starves,
   the movie never advances and START is ignored (skip needs ≥11 decoded frames). For now the play loop returns
   at once ("movie finished"; `recomp/runtime/pes6_overrides.cpp`, `PES6_PLAY_MOVIES=1` restores it). [I: no
   IPU/MPEG decode exists in the runtime yet, so playing it is future work.]
2. *Vblank lost after the movie.* The movie cleanup does `DisableIntc(VBLANK_START)` and re-enables it only if its
   own `EnableIntc` had returned 0 ("already enabled") and `RemoveIntcHandler` returned non-zero (handlers left).
   The runtime returned `KE_OK` (0) for both, so VBLANK_START stayed off and the game's own vsync handler (same
   cause) died: frozen black screen. Now Enable/DisableIntc/Dmac return 1 when the state changed, 0 otherwise, and
   RemoveIntcHandler returns the handlers left for that cause, as the BIOS does.

Screens, all looked at (`work/frames_m2/`): `frame_001900.png` title "PES 6 / PRESS ANY BUTTON";
`frame_002400.png` "Game Level" (Beginner … Top Player); `frame_002800.png` **main menu** (MATCH, MASTER LEAGUE,
LEAGUE, CUP, TRAINING, EDIT, OPTIONS, INTERNATIONAL CHALLENGE, RANDOM SELECTION MATCH, NETWORK);
`frame_003600.png` Player Settings; `frame_004000.png` Select Team. Overlays loaded on the way: bootset,
defaultdataset, memorycard, ime (not linked, warning only), title, leagueWork, select, select1.

### Session 4 (overnight, toward a match)

**Pre-match screens all work [F]** (`work/frames_g1/`, script `recomp/harness/pad/to_match_a.txt` = menu script +
CROSS every 250 vblanks): Select Team (Austria vs Austria), Strip Selection, General Settings, formation screen
("Match Start"), "Exhibition Austria / Austria" loading screen. `formation.ovl`, `realconditionE.ovl`, **`game.ovl`**
and `enter.ovl` load; scene 9 (Enter: players' entrance). The 3D part is black.

**Wall: VU1 XGKICK [F, cause open].** Right after `game.ovl` loads VU1 reports "reserved lower ... 0xFFFFFFFB",
which is PS2Recomp's sentinel for an XGKICK whose GIF packet would exceed 64 KB, i.e. the GIFtag VU1 kicks from
its data memory is garbage. VU1 code memory is intact (only one microprogram set, 15,816 bytes, uploaded at boot
and identical to the copy in the ELF at 0x3BF698); MSCAL entry points used: 0x80, 0xA00, 0x700, 0x480, 0x680.
So the data VU1 builds or receives (VIF UNPACK, TOPS/ITOP double buffering, or the VU1 program's own computation)
is wrong for the 3D path. Narrowed down [F]: the packet VU1 kicks at VU address 0x1E00 starts with zero qwords
(no GIFtag was ever written there) and runs into vertex data; no VIF UNPACK or MPG is cut at a buffer end
(`PS2X_VIF_TRACE_UNPACK`, `PS2X_VIF_TRACE_MPG`). Next: instruction-level comparison of the VU1 program at the kick
sites (pc 0x2E40, 0x2AB8, 0x2208, 0x1ED8) — which VI register gives the kick address, and which SQ/ISW should have
written the GIFtag there. A reference trace (PCSX2) would make this far quicker.

Further facts from the full-speed runs (scene 9 is now reached in ~150 s with `recomp/harness/pad/mc_to_match.txt`):
- The VU1 program is the same 15,816-byte set and is **re-uploaded every frame** (code generation +8 per frame);
  in-match entry points are MSCAL 0x80, 0xA00, 0x680 (code words `40000029 000002ff` etc. = branch + NOP).
- In-match VIF1 streams (`PS2X_VIF_TRACE_UNPACK=1` lists each distinct UNPACK once): per object, V4-16/V2-16 headers
  at TOPS+0x00/0x20, vertex streams with STCYCL CL=4 WL=1 (positions V3-32 at +0x40, normals V3-16 at +0x50,
  UVs V2-16 at +0x70, masked S-16 at +0x40), then V4-32 templates written *absolutely* to 0x1E00 (1 qword) and
  0x3E00 (9 qwords) and to 0x1FD0/0x3FD0 (3 qwords). TOPS alternates 0x000/0x200 (double buffering works).
- So the GIFtag template IS uploaded to 0x1E00, yet the qword is zero when the VU kicks from there: either the VU1
  program (or a later write) clears it before the kick, or the kick happens before that frame's template upload.
  CL/WL addressing and the write mask in the UNPACK code look right on reading. Next: a per-instruction VU1 trace
  between MSCAL and the failing XGKICK (pc 0x2E40), with the VI register that holds the kick address.

**Memory card backed by `mc0/`: WORKS, saves persist [F].** Save path: Save on the "Option File has not been
loaded" dialog → "Enter user name" → on-screen keyboard (`ime.ovl`, now linked) → "Saving option file…" →
"Finished saving option file." (`work/frames_mc3/`). The card holds `mc0/BESLES-54203PES6OPT/` (option file
1,191,936 bytes, `icon.sys`, `icon_view`). Next boot: "Loading option file…" → "Option file loaded."
(`work/frames_mc4/`). The folder is chosen with `PS2X_MC_ROOT` (new; `recomp/run_headless.sh` sets it to the project's
`mc0/`, card 2 = `mc1/`); without it the runtime used `mc0/` next to the ELF (`work/boot/mc0`). `mc0/` and `mc1/` are
now in `.gitignore` (game saves, never committed). Details of the earlier step:

**Memory card bound [F].** The game's libmc (Sony, talks to MCSERV over RPC
0x80000400) is now bound to the runtime's libmc, which keeps the card as files in the host folder `mc0/` (`mc1/`
for slot 2). Functions identified by the RPC command they send (`sdk_extra_bindings.txt`). Result: the card is found
(8 MB free, formatted), the "not found / Retry" dialogs are gone, and the game shows "Checking memory card (PS2)…" then
"The Option File has not been loaded … Save / Cancel" (`work/frames_mc1/`, `work/frames_mc2/`). Choosing Save leads
to "Enter user name", which uses `ime.ovl` (on-screen keyboard); that image was excluded with the network group, so
it is now built too (`recomp/regen_full.sh`). Note the boot script changes with a card present:
`recomp/harness/pad/mc_probe.txt` (Cancel) / `mc_save.txt` (Save).

**Speed: full PAL speed in boot and menus [F].** Measured from frame timestamps (`work/frames_sp*/`):
~30 vblanks per host second before, **50.0 after** (PAL rate). Changes:
1. *PAL vblank rate.* The scheduler paced vblanks at 60 Hz; PES6 sets the GS to PAL. `PS2X_VBLANK_HZ` (new;
   `run_headless.sh` sets 50). At 60 Hz every vblank-driven clock in the game ran 20% fast.
2. *Real-time catch-up* (`PS2X_REALTIME`, on in `run_headless.sh`). Guest time advanced 8 cycles per dispatched
   function, so the game's busy-wait for the next vblank needed ~700k dispatches per PAL frame (> 20 ms on the host):
   ~30 vblanks/s whatever was on screen. Now, when the host clock has passed the next scheduled event, guest time
   jumps to it (checked every 1024 checkpoints). Same screens reached; with the option file on the card the boot
   goes straight to the title and the main menu is up at vblank ~2250 (45 s).
3. *GS texture cache* 16 pages instead of one (each miss copied 8 KB), and bilinear sampling exactly on a texel
   centre returns the point sample (bit-identical, checked by comparing frames). These cut GS time but were not the
   limit in the menus. The software GS (single thread) is the next limit for heavy 3D.

### Session 5 (VU1 instruction-level trace; no match frame yet)

New switches (patch): `PS2X_VU1_TRACE=1` keeps the last 8,192 VU1 instruction pairs (pc, raw words, VI registers,
VF results, Q) of the running microprogram and of the previous one, and dumps both at the first failed XGKICK;
`PS2X_VU1_WATCH=<hex byte address>` logs every change of that VU1 data qword; `PS2X_VIF_TRACE_ITOP=1` logs ITOP and
MSCAL (with TOP/ITOP) in order; `PS2X_VIF_TRACE_UNPACK=1` also prints the data of the template UNPACKs and the result
of masked UNPACKs.

Facts [F]:
- Per object the EE sends: UNPACK of **zeros** (1 qword) to 0x1E00, UNPACK of a 9-qword GS template (GIFtag NLOOP=4
  EOP, A+D) to 0x3E00, then `ITOP 0x1E0` → MSCAL 0x80, `ITOP 0x3E0` → MSCAL 0xA00/0x680. TOPS alternates 0x000/0x200.
- Program at 0x80 (ITOP 0x1E0): `XITOP vi13` → 0x1E0, `LQ vf1, 0(vi13)` reads the zeroed qword at 0x1E00 as a flag,
  then pre-processes the input lists (ILW/ISW over TOP+0x40…) and ends with the E bit at 0x1F0. It writes nothing
  to 0x1E00–0x1E8F.
- Program at 0xA00 (ITOP 0x3E0): `XITOP vi12` → 0x3E0, builds output with SQ/ISW at vi12+0x208… (= 0x1E80…, the
  address wraps at 16 KB), `IADDIU vi12, vi12, 0x200`, `XGKICK vi12` → **0x1E00**, whose first qwords are the zeros
  the EE wrote → the GIF parser walks into vertex data. Address wrap, CL/WL, write masks, MPG/UNPACK completeness
  all check out.
- Other failures (timing-dependent with real-time pacing) show the clip routine (pc 0x3720–0x3828, SQD loops) writing
  ±FLT_MAX vertices through wrapping pointers, and Q = FLT_MAX at program start (a division by zero in the previous
  program), i.e. the transformed vertices are already wrong before clipping.

Open question [?]: with this VIF sequence the second program's packet must start at 0x1E00 (ITOP 0x3E0 + 0x200,
wrapped), yet the EE clears that qword. Either the zero qword is a valid empty GIFtag on hardware and the real
GIFtag is written further in by the VU program (our run writes floats there instead → upstream float/transform
error, consistent with Q = FLT_MAX and the ±FLT_MAX vertices), or XITOP/ITOP latching differs from hardware. Next:
compare the transform section of program 0xA00 instruction by instruction (MULA/MADD/ITOF/DIV/ERSQRT results vs
inputs in the trace) to find the first wrong VF value; a PCSX2 VU1 reference trace would settle it quickly.

Checked afterwards [F]: the transform looks sane in the trace. The view-projection rows loaded by program 0x80 are
(0.707, 0.707, -0.0123, -0.0123), (0, 0.0175, 0.9998, 0.9998), (0.707, -0.707, 0.0123, 0.0123),
(104.0, -3603.3, 1047.6, 1047.6): a normal perspective matrix (w column = z column). Values that looked like NaN are
FTOI4 results (GS 12.4 fixed-point integers seen as floats). Negative Q (e.g. -81) = vertices behind the camera,
which then go through the clipper (that is where the ±FLT_MAX values come from). So no single wrong VU instruction
was found yet; the open point is still why the packet that program 0xA00 kicks from 0x1E00 has no GIFtag (the EE
zeroes 0x1E00 and the program writes from +0x80).

### Session 6: first in-match frames (from the draw buffer)

**First in-match frames [F]** — taken straight from the buffer the match renders into, with the new
`PS2X_HEADLESS_DRAWBUF=<fbp hex>,<fbw>,<psm hex>,<w>,<h>` (here `0,8,0,512,448`): `work/frames_g4/draw_007371.png`
(stadium caption "Amerigo Atlantis"), `draw_007973.png` (the pitch's grass texture), `draw_009179.png`,
`draw_009633.png` ("Exhibition / Austria – Austria" caption over the scene). Also two displayed frames with full-screen
effect quads: `work/frames_g3/frame_008826.png`, `frame_009026.png`.

What the traces show [F]:
- `PS2X_GS_FBSTATS=1` (new; prints primitive counts per framebuffer every 200,000 primitives): in the match the game
  draws ~167k textured triangle strips into FBP 0 (PSMCT32, 512 wide) and copies to the displayed buffer FBP 0x80
  (PSMCT16S) with ~10k textured sprites. The displayed buffer stays black in most captured frames, so the copy pass
  (sprites sampling FBP 0, or the 32→16-bit format path) is the next thing to check.
- **One triangle of each quad is missing** (diagonal cut) in every in-match capture, also for the 2D captions; the
  menus' quads are fine. Not the triangle rasteriser's edge test and not ADC decoding (bit 47 of the high word is
  honoured). Candidates: Z test on the second triangle, or a vertex dropped by VU1 clipping/strip restart.
- Candidate 1 from the coordinator checked: both the XGKICK parser and the GS GIF parser already treat a GIFtag with
  NLOOP=0, EOP=0 as empty and read the next quadword as a new tag. The UNPACK to 0x1E00 is absolute (FLG/+TOPS bit
  clear) and exactly one quadword. Most XGKICKs in the match are valid (packets at 0x3E10, 0x3F00, 0x1F00 alternate
  with the double buffer); only a minority fail (12 in a 150 s run), so VU1 is largely working and the remaining
  failures (kick from ITOP+0x200 when ITOP=0x3E0) are not what keeps the screen black.
- `PS2X_VU1_KICKDUMP=1` (new) dumps VU1 memory at kicks of the 0xA00 program.

### Session 7: the "missing half" was a capture race; captions render fully

- **Not a rasteriser bug [F].** `PS2X_GS_TRACE_TRI=1` (new) logs large triangles with vertices, colours, STQ/UV,
  TEST/ZBUF and per-pixel outcomes: both triangles of every in-match quad are rasterised (one with positive, one
  with negative area), every inside pixel passes alpha/destination-alpha/Z tests and is written, and both have the
  same attributes. The diagonal cut came from `PS2X_HEADLESS_DRAWBUF`/the presentation capture reading VRAM from the
  host thread while the game thread was still drawing.
- **Race-free snapshots [F].** `PS2X_GS_SNAP=<dir>,<display fbp hex>,<source fbp hex>,<source fbw>,<every>` (new)
  saves, from inside the GS, the finished frame (FBP 0, when the copy to the display buffer starts) and the display
  buffer (FBP 0x80, PSMCT16S, when the copy ends). In-match frames, complete: `work/snap1/snap_02161.png`
  ("Exhibition / Austria – Austria"), `work/snap1/snap_01961.png` ("Rotterdam Stadion" stadium caption and
  "Comments: Christian Jeanpierre" commentator caption). The display copy is correct: `work/snap2/disp_02161.png`
  equals `work/snap2/snap_02161.png`.
- **Remaining wall (solved in session 11):** the 3D scene (pitch, stands, players) is not in the finished frames; only the 2D captions are.
  ~167k textured strips go to FBP 0 per 200k primitives, so 3D is being submitted, but it does not survive to the
  end of the frame (overdrawn, Z-rejected against a 16-bit Z buffer, or degenerate from the VU1 output). Next: trace
  the 3D strips specifically (the small ones; the trace above only logs triangles with area > 20k px²), and check
  the Z buffer clear and depth range used by the 3D pass.
- Presentation capture (`PS2X_HEADLESS_FRAME_DIR`) should be taken on the game thread (at the GS display switch) to
  avoid the race; not done yet.

### Session 8: the 3D pass is not blacked out later; its vertices are garbage from the start

- **Longer run past the entrance [F].** `recomp/harness/pad/mc_to_kickoff.txt` (new: `mc_to_match` plus CROSS every
  200 vblanks from 6,150 to 14,000) reaches vblank 13,958 in 300 s with game.ovl and enter.ovl loaded. Snapshots
  (`work/snap3`, `work/snap4`, every 60/100 display copies) show captions, then black frames; never pitch or players.
  Only ~2,900 display copies happen in ~14,000 vblanks, i.e. in-match frames are far slower than real time.
- **No late fade or clear [F].** `PS2X_GS_PASSLOG=<every>` (new) logs, for every N-th frame, each primitive to FBP 0
  that covers ≥ 1/8 of the screen, with ALPHA/TEST/FBMSK/ZBUF/TEX0 and the FBP 0 mean brightness *before* it. In
  the in-match frame 2800 (6,365 primitives to FBP 0, 398 "big") the brightness is 0.0 before every big primitive
  and at the end: nothing is drawn and then lost; nothing visible is drawn at all.
- **Z is not the cause [F].** The 3D pass uses TEST=0x3000d, i.e. ZTE=1, ZTST=ALWAYS (the 0x5000d GEQUAL pass is
  the 2D caption layer, z=2795, all pixels pass). ZBUF zbp=0xc0, PSMZ16S, ZMSK=0. Still fixed on the way: Z is now
  clamped to the Z format's maximum (0xFFFF for Z16/Z16S, 0xFFFFFF for Z24) before the test and the write, as on
  the GS; before, a Z16 buffer kept the wrapped low 16 bits while the test used the full value.
- **The real wall [F]: the 3D vertices are saturated.** The big 3D strips have X at exactly 0 or 4095 (the
  12.4 fixed-point extremes), Z at exactly 0xFFFFFF or 0..128, and vertex colour 0,0,0,0 (with TFX=MODULATE, so
  black even where they land). That is the signature of FTOI4/FTOI0 on huge or infinite floats (saturating to
  0x7FFFFFFF / 0x80000000), so the VU1 transform is producing inf/huge values: a zero divisor (Q), an unloaded or
  mis-unpacked matrix in VU1 data memory, or a VU1 instruction that mishandles a value [I]. This fits the earlier
  observation that some XGKICKs fail. Next: `PS2X_VU1_TRACE` on one in-match 3D program, find the first VF register
  that becomes inf/huge, and check where its inputs come from (UNPACK with STROW/STCOL/mask, the matrix upload,
  DIV/RSQRT and Q).
- Movies: still skipped (`PES6_PLAY_MOVIES=1` plays them).

### Session 9: where the first FLT_MAX comes from

- **The VU interpreter's float rules check out [F].**
  - Results that overflow are clamped to ±FLT_MAX (`normalizeResult`), and inf/NaN inputs are treated as ±FLT_MAX
    (`normalizeOperand`).
  - FTOI0/4/12 saturate to INT32_MAX/MIN.
  - DIV by zero gives ±FLT_MAX and sets D/I.
  - So no inf/NaN can come out of the interpreter. The saturated GS vertices (session 8) are FLT_MAX values,
    produced by the game's own code from bad inputs.
- **New switch:** `PS2X_VU1_TRACE_HUGE=<skip>` (with `PS2X_VU1_TRACE=1`). After `<skip>` program starts, it dumps
  the last 300 instruction pairs and all VF registers the first time (up to 3) a VF result reaches |v| ≥ 1e30.
  `recomp/run_headless.sh` now rebuilds `ps2_runtime` before the harness.
- **Chain of events [F] (runs s_14, s_15, in-match program at 0x140):**
  1. **Clip routine.** The first FLT_MAX comes from the clip routine (pc 0x3948–0x3a38).
     - `LQ vf16, 7(vi3)` with vi3=0xd92 reads qword 0x199 (the address wraps), which is all zeros.
     - `DIV Q, vf0.w, vf16.z` then divides by 0, so Q=FLT_MAX, and the vertex built from Q is ±FLT_MAX.
  2. **Clip output overwrites a pointer table.** The clip routine's output reaches VU1 qword 0x17f.
     - `PS2X_VU1_WATCH=17f0` shows pc 0x3758 writing `7f7fffff ff7fffff 7f7fffff …` and zeros there.
     - That same qword holds an entry of a pointer table at 0x17c–0x17f. The EE/VIF writes it with x=0x8134, and
       programs 0x0858/0x0ba0/0x1190 only update its z lane.
  3. **The next program reads the bad pointer.** Program 0x140's loop (pc 0x2ba0–0x2e20, `IBNE vi2, vi3`, vi2
     incremented first) reads the entry with `ILW.x vi4, 0(vi2)`. For vi2=0x17f it gets 0 instead of 0x8134.
     `LQ vf7, 0(vi4)` then reads the integer header at qword 0 (1, 0, 4, 344), and `DIV Q, vf0.w, vf7.z` divides by
     a denormal, i.e. 0.
  4. **Q leaks into the next program.** Q=FLT_MAX carries into the next program start. At 0x28e0–0x28e8 an upper
     op uses Q before the new DIV is ready. These values end up in the GS packets as saturated X/Z, and in the
     GIFtag area: a bad tag at 0x1e00 contains `7f7fffff`.
- **So the root is the clip routine's input [I]:**
  - either the clip working buffer (around qword 0x18a–0x199 after wrapping) should have been filled first, by an
    UNPACK or an earlier program;
  - or the clip routine should not have been entered for this primitive, because the CLIP flag judgement differs
    (CLIP/FCAND/FCOR with the 3-deep flag history and its timing);
  - or a pointer it uses (vi5/vi12 = 0x58a/0xd8a, i.e. qword 0x18a) is wrong.
- **Next:**
  1. Watch qwords 0x18a–0x199 together with the UNPACK destinations (the UNPACK trace only prints the first few
     today; make it windowed).
  2. Compare the CLIP flag pipeline against the VU spec: the CLIP result becomes visible to FCAND 4 cycles later,
     and FCAND/FCOR read the 24-bit history.
  3. A PCSX2 VU1 dump at the same point would settle it.

### Session 10: VU timing hazards audited; none explains the zero input

How the interpreter models each hazard (`ps2_vu1_core.cpp`), and whether the failing paths depend on it:

- **(a) CLIP → FCAND/FCOR/FCGET [F].** CLIP results go through the flag pipeline with `kFmacLatency` = 4.
  - A pipeline entry commits when `readyCycle <= m_cycle`, and the time is advanced one cycle at a time, so entries
    commit in issue order.
  - Flag reads do not stall, so they see the old flags until then, as on hardware.
  - The clipper's decision: two CLIPs at 0x36b0/0x36b8, then `FCGET vi1` at 0x36d8 (5 and 4 cycles later), so both
    results are visible, as on hardware.
  - The vertex being clipped is `vf15 = 0` (loaded by `LQI vf15, (vi5)` from a zero qword). CLIP of (0,0,0,0) sets
    no flags whatever the latency, so the clip decision is not the cause.
- **(b) MAC/status reads (FSAND/FMAND…) [F].** These flags take the same 4-cycle path. The order and sticky handling
  look right (current Z/S/U/O at bits 0–3, sticky bits at 6–11; DIV sets D/I).
  - Program 0x140's `FSAND vi1, 0x2` at 0x2c80 reads the sign flag; the input data is the problem, not the flag
    timing.
- **(c) VI branch hazard [F].** It is implemented: `readBranchVi` returns the old value when the instruction just
  before the branch wrote that VI (IADDIU/ISUBIU/IADD…/ILW-class set `delaysNextBranchRead`).
  - Program 0x140's loop: `IADDI vi2` at 0x2ba0, `IBNE vi2, vi3` at 0x2e20, far apart, so not affected.
  - Clipper: the `IAND vi4` → `IBEQ vi4` and `IAND vi1` → `IBNE vi1` pairs are 2 instructions apart, so not
    affected either.
- **(d) ILW/ISW to a VI used next [F].** ILW is modelled as a 4-cycle VI write with an interlock (stall), so the
  next reader gets the new value. That only changes timing, not values.
  - In 0x140, the `ILW.x vi4, 0(vi2)` at 0x2cc8 is used 19 pairs later.
- **(e) Q from DIV [F].** Q is written 7 cycles after DIV (13 for RSQRT). Reads in between see the old Q; WAITQ
  stalls until it is written.
  - The stale-Q case (an upper op at 0x28e8 right after `DIV` at 0x28e0) reads the previous program's FLT_MAX. It
    would do the same on hardware: it is a consequence, not a cause.

**So timing is not the root cause.** The clipper (entry 0x3600, a Sutherland–Hodgman loop over planes with
`LQI (vi5)`) is handed an input polygon of zeros at qwords 0x18a–0x199 (vi5 = 0x593…, the address wraps).

- `PS2X_VU1_WATCH=1930` (run s_16) shows the only writers of qword 0x193:
  - pc 0x0d58, which stores a z-lane counter 0x594, 0x994, 0xd94, … (+0x400 per program run);
  - pc 0x32d8, which stores zeros.
- No transformed vertex is ever written there. So either the caller passes the wrong buffer pointer (vi5/vi12 =
  0x58a), or the transform stage writes the clip-space vertices somewhere else.
- The +0x400 per run counter is a register that persists across MSCALs; it is harmless only because addresses wrap
  at 16 KB.

**New tool:** `tools/vudis.py <vu1code.bin> <start> <end>` disassembles the VU lower ops (integer, branch,
load/store, flag ops, DIV, XGKICK). Use it with `PS2X_HEADLESS_RAMDUMP=<path>`, which also writes `<path>.vu1code`
and `.vu1data`. An in-match dump is in `work/runs/s_17.ram*`.

**Next:**
1. Find who sets vi5 before the clipper is entered: program 0x140 starts at 0x2ab8, sets vi1 = 0x7a6 and does
   `JALR vi1`, i.e. dispatches through a table.
2. Check that pointer against the VIF TOPS double buffer: TOPS alternates 0x000/0x200, and the `+TOPS` UNPACKs land
   relative to it.
3. A mismatch between the TOPS the EE expects and the one the VU reads (XTOP) would hand the clipper the other,
   empty buffer.

**VIF double buffer checked [F].**
- OFFSET sets DBF=0 and TOPS=BASE; MSCAL/MSCNT latch TOP=TOPS and then toggle (TOPS = BASE+OFFSET or BASE). This
  matches the hardware rules.

**New finding: the VU1 cycle budget cuts programs [F].**
- The runtime calls `execute`/`resume` with a fixed 65,536-cycle budget per MSCAL/MSCNT.
- Programs that run longer stop mid-way. Nothing continues them until the next VIF code arrives:
  - an MSCAL then abandons the unfinished program;
  - an MSCNT resumes it with the new TOP/ITOP.
- On hardware the VIF waits for VU1 to finish, so this is a real divergence.
- In-match, `[VU1 budget]` (new log) counts over-budget runs: 53 after ~200 s (s_19), 1,138 after 300 s (s_18).
- The game mostly uses MSCNT: only about a dozen MSCAL program starts in a whole run, against tens of thousands of
  continuations.

**Not on by default.** `PS2X_VU1_RUN_TO_END=1` (new) runs every program to its E bit, with a 4M-cycle safety cap.
- With it on, some runs still never end. They are the ones aborted by a bad-GIFtag XGKICK (the `0xFFFFFFFB`
  "reserved" stop at pc 0x2b10/0x2e28/0x2aa0/0x2e40/0x2b30), plus a few that loop (e.g. pc 0x1bc0).
- Guest speed then drops a lot, so the default stays as before until those are understood.

**Next (in order):**
1. With `PS2X_VU1_RUN_TO_END=1`, trace the first over-budget run before any XGKICK failure: what it loops on, and
   whether it finishes when given more cycles.
2. Then check whether the clipper's zero input goes away once no program is cut off.

### Session 11: the pitch renders (JR/JALR hazard fix)

- **Bad XGKICK no longer aborts the program [F].** As on hardware, the VU keeps running. A packet with an
  impossible GIFtag is dropped, and `[VU1 xgkick] dropped bad packets: N` is logged at powers of two.
  `PS2X_VU1_XGKICK_ABORT=1` restores the old stop.
- **The VIF side in run-to-end mode needs no change [F].** MSCAL/MSCALF/MSCNT call the VU1 interpreter
  synchronously from the VIF stream, so with `PS2X_VU1_RUN_TO_END=1` the VIF already waits for the program's end.
  FLUSH/FLUSHE/FLUSHA find VU1 idle, and XGKICK packets have already reached the GS.
- **The cut-off is not the root cause [F].** With run-to-end on, the first dropped packet (pc 0x2e40) comes before
  the first over-budget run. The long runs (0.7M and 3.7M cycles) are loops whose counters run to 0xFFFF on
  garbage, i.e. a consequence.
- **Root cause found [F]: the VI branch hazard was also applied to JR/JALR.**
  - Program 0x140 starts at 0x2ab8 with `IADDIU vi1, vi0, 0x7a6` followed by `JALR vi1`. Since the instruction just
    before had written vi1, `readBranchVi` returned vi1's *old* value: 0x4578, left over from the previous program.
  - So JALR jumped to 0x2bc0 (0x4578×8 masked) instead of 0x3d30. It skipped the routine that loads vi2/vi3/vi6
    from the batch header, so the loop ran from 4 to 4 (wrapping), with vi6 = 0x30c7 (stale).
  - The rest followed from that: reads of integer data as floats, DIV by a denormal, FLT_MAX vertices, the
    clipper's zero input, the overwritten pointer table, and the bad GIFtags.
  - The game's own code only makes sense if JALR sees the new value. JR/JALR now read the current VI; conditional
    branches keep the stale-value rule. `PS2X_VU1_JR_HAZARD=1` restores the old behaviour.
- **Result (run s_22, run-to-end on).** The in-match frames show the pitch: grass texture, white lines, the edge
  of the stands, the HUD ("1st 00:00", score 0–0 with flags) and the radar with the players' dots
  (`work/snap7/snap_05401.png` … `snap_06401.png`).
  - About 6,400 displayed frames in 14,000 vblanks, against ~2,900 before.
  - Bad GIFtags dropped from thousands to 5, all at VU addr 0x3f10 (pc 0x1f58/0x2270/0x2528/0x2860/0x2b20).
  - The same run with the old 65,536-cycle cut (s_23) also shows the pitch, with no over-budget runs at all. So the
    JALR fix alone is enough. Run-to-end is now the default anyway, because it matches hardware;
    `PS2X_VU1_BUDGET_CUT=1` brings back the cut.
  - The players themselves are not visible yet. The small dots on the pitch may be the radar or tiny models; not
    checked. Those 5 packets, from a different set of programs (probably the
    skinned player models), are the next suspect.

### Session 12: the 5 remaining bad packets; players still not visible

- **The conditional-branch stale rule is not involved [F].**
  - `PS2X_VU1_TRACE_HAZARD=1` (new) logs every conditional branch that reads a stale VI value different from the
    current one. Over a full in-match run (s_27) it logged **none**.
  - In the in-match microcode, the only conditional branches placed right after a write to their VI are the clip
    idiom `FCAND/FCOR vi1, mask ; IBNE vi1, vi0`. FC* ops do not arm the stale rule, so the branch sees the new vi1,
    as the idiom needs.
  - `PS2X_VU1_NO_BRANCH_HAZARD=1` (new, experiment) turns the rule off entirely. One run (s_26) had 0 bad packets,
    but the repeat (s_28) had the usual 5, so that was timing variance. Real-time pacing makes runs not exactly
    repeatable.
- **What the 5 bad packets are [F].** They are always at VU addr 0x3f10, from program 0xd0 and its siblings.
  - The program's entry (MSCAL 0xd0) does `XITOP vi12` (0x3e0), then `IADDI vi1, vi12, 1 ; XGKICK vi1`, i.e. it
    kicks the EE's GS template at ITOP+1. Then it alternates output buffers with `vi12 = 0x1f0 / += 0x200`.
  - After the E bit at 0x1ee0, an MSCNT continues at 0x1ef0 with the same sequence but *without* XITOP. vi12 is still
    the output pointer (0x2bf0 → 0x3f0), so it kicks 0x3f1, which holds vertex data written by pc 0x2bb0.
  - Either the VIF stream at that point should be an MSCAL (re-entering with XITOP), or something before the E bit
    should reset vi12 [?].
  - It happens only 5 times per run, at the start of the match, so it is probably not why the players are missing.
- **Frames [F].** The pitch, lines, HUD and radar render steadily. Some frames are black (fades/cuts) and the grass
  brightness varies.
  - The white dots with dark rings on the pitch may be players, the ball or shadows seen from far away, or radar
    markers; not determined.
  - No player meshes are visible. The camera seems very close to the turf, so it may simply be the pre-kick-off
    camera.
- **Next:**
  1. Find where player models are drawn: GS primitive stats by texture (TBP) during the match, and whether any
     skinned-model VU program runs at all (count MSCAL/MSCNT per program).
  2. Bone palette: watch the UNPACKs that carry matrices for those programs.
  3. Check the camera: let the match run past kick-off with pad input and see whether the view changes.

### Session 13: players are culled, because almost everything is outside the view

New diagnostic switches (patch):

| Switch | What it prints |
|---|---|
| `PS2X_VU1_PROGSTATS=<n>` | VU1 runs per entry point and kind (MSCAL/MSCNT), every n runs |
| `PS2X_GS_PASSLOG` (extended) | per frame, primitives to FBP 0 by (texture TBP, prim type): count, tiny (< 4 px²), area, bbox |
| `PS2X_GS_KICKSTATS=1` | vertex kicks that draw vs ADC (no-draw) kicks, by primitive type |
| `PS2X_VU1_TRACE_CLIP=<skip>,<count>` | a running histogram of the CLIP planes hit, plus individual CLIP inputs/flags |

Findings [F]:
- **Every program is entered by MSCAL; no MSCNT in-match.**
  - Entries 0x10, 0x70, 0xd0, 0xe0, 0x130, 0x140, 0x150. 0x130 and 0x150 always run in pairs; 0x150 is a skinning
    program (it loads 4 bone-matrix rows `LQ vf24..27, 0..3(vi8)`, with vi8 taken from the batch header).
  - So skinned models *are* sent and processed. The 0x1ef0 continuation from session 12 is rare. On hardware MSCNT
    latches TOP/ITOP and toggles DBF exactly like MSCAL, which is what we do; it does not touch VU registers.
- **Very little is drawn.** Each in-match frame has only ~150–250 primitives to FBP 0, almost all large pitch
  strips.
  - Per texture: grass/line textures 0x2000–0x2220, 0x2b20/0x2c40, 0x3b60/0x3ba0 (58+52 small strips), and the HUD.
  - None of them is "tiny" (degenerate): no collapsed player meshes, so "bone matrices zero → a dot" is ruled out.
- **95% of triangle-strip vertices are kicked with ADC set** (no-draw): about 1.87M no-draw against about 90k
  drawing kicks per 2M kicks.
  - The programs set ADC from `FCAND vi1, 0x3ffff` (any of the last 3 CLIP judgements), so these are culled
    triangles.
- **The culling is correct for the coordinates the programs compute.** 97–99% of all CLIPs report a plane hit,
  spread over ±x, ±y and −z.
  - Program 0x140 clip-space samples: x ≈ −10,000…−37,000 and y ≈ ±15,000, with w ≈ 1,100–1,200, i.e. 10–30× outside
    the frustum. Program 0xd0's are 1.5–2.5× outside.
  - The CLIP arithmetic itself checks out: |x| > |w| per plane, history shifted by 6 bits.
- **Conclusion: the camera is wrong, not the VU.**
  - The view-projection rows (session 5): (0.707, 0.707, −0.012, −0.012), (0, 0.017, 0.9998, 0.9998),
    (0.707, −0.707, 0.012, 0.012), (104, −3603, 1048, 1048). That is a camera looking almost straight down, rotated
    45°, about 1,050 units above the pitch.
  - That matches the frames: grass filling the screen, thick diagonal pitch lines, no stands. Players and the
    stadium fall outside such a view (or are only a few pixels wide), so they are culled.
  - A broadcast camera would look across the pitch. The EE computes this matrix, so the suspects are EE-side: COP2
    macro-mode (VU0) ops or FPU ops in the camera code (trig/sqrt/div, `VMULA/VMADD`, `VDIV/VSQRT/VRSQRT`), or a
    camera mode/state that never advances.

**Next:**
1. Find the EE code that builds the camera matrix: watch the VU1 upload of the 4 rows at VU1 qwords 0x1ec–0x1ef (the
   `LQ vf6..9, 492..495(vi0)` in program 0x150) back to its EE source address, then to the function that writes it.
2. Check that function's COP2/FPU instructions against the recompiler's implementation (rounding, clamping,
   operand order, ACC handling).
3. Let the match run past kick-off with pad input, to see whether the camera ever moves.

### Session 14: camera matrix traced; two EE-side bugs fixed (VCALLMSR, CVT.W.S)

- **Where the matrix comes from [F].**
  - New switch `PS2X_VIF_WATCH_QW=<qword>[,<max>]` logs every VIF1 UNPACK that covers a VU1 qword: the source
    words, where the source lies (RDRAM/SPR/other), and the qwords as floats.
  - The 4 rows program 0x150 reads (0x1ec–0x1ef) come from a V4-32 UNPACK of 4 qwords per batch (plus a 13-qword
    block at 0x1e0, and a 3-qword one at 0x1ed). The source buffer is neither RDRAM nor scratchpad, i.e. a copy
    made by the DMA path.
  - The same view matrix sits in RDRAM in the DMA packet area (0x43ca00, 0x43ca40, …; 8+ copies per frame):
    rows (0.707, −0.707, 0.0123), (0, 0.0175, 0.9998), (−0.707, −0.707, 0.0123), translation (−2980, 417, 1153).
  - **Reading [I]:** the depth axis is (0.0123, 0.9998, 0.0123), i.e. the camera looks straight along world Y
    (vertical), and the horizontal axes are at exactly 45°. That is what a look-at gives when the eye is directly
    above the target: the horizontal eye offset is zero, so the yaw falls back to a degenerate 45°. So the bad input
    is the camera position math (trig/sqrt of the camera pitch/distance) on the EE, not the matrix multiply.
- **Fixed: VCALLMSR read the wrong register [F].**
  - The recompiler translated `VCALLMSR $vi27` as `ctx->vi[27] & 0x1FF`. `vi[]` has 16 entries, so this read past
    the array instead of reading CMSAR0.
  - It is used by the game's VU0 micro-call helper at 0x102788 (`ctc2 $a0, $vi27 ; vcallmsr`).
  - Fixed in `vu_translation_helpers.cpp` (now uses `ctx->vu0_cmsar0`). The one generated site in
    `work/gen/main/src/main_chunk_00040.cpp` was patched in place; the ps2xRecomp binary still has to be rebuilt
    before the next regeneration (`ninja -C work/ps2recomp-build`).
  - VU0 microcode itself runs through the same interpreter as VU1 (`executeVU0Microprogram`), and since session 11
    without the cycle cut-off.
- **Fixed: CVT.W.S rounded to nearest [F].**
  - `FPU_CVT_W_S` was `nearbyintf` (round to nearest even). The EE truncates toward zero and saturates
    (PCSX2: exponent above 0x9D gives 0x7FFFFFFF or 0x80000000).
  - That moves table indices and sin/cos quadrant selection by one whenever the fraction is ≥ 0.5.
  - Fixed in `ps2_runtime_macros.h` (`ps2_cvt_w_s`); the harness was fully rebuilt.
- **Result (run s_38) [F]:** the in-match view changed. A slanted band of grass, with a dark textured area (probably
  stands) top left, black bottom right, HUD and radar, and two small blue markers.
  - The frames from about display copy 6,900 on are identical (the game may be waiting, e.g. on the kick-off
    input).
  - At one point drawing vertex kicks rose to 280k per 2M kicks (from about 90k), then fell back.
  - Players are still not visible; the camera still looks wrong.
- **Checked, look right [F]:**
  - VU0 macro ops VMULA/VMADDA/VMSUBA with broadcast (field select, dest-mask lane order);
  - FPU MADD/MSUB/ADDA/MULA use the ACC as on the EE;
  - RSQRT.S is fs/sqrt(ft);
  - DIV.S by zero gives ±max.
- **Not checked yet:** the EE camera code itself; whether the FPU add/mul honour the EE's round-toward-zero and
  clamping (`ps2_fadd/ps2_fmul`); C.LT/C.LE mapping (0x34/0x36 are decoded as C.OLT/C.OLE, which is equivalent
  without NaNs); QMFC2/QMTC2 interlock; CFC2/CTC2 of Q/R/I.
- **Next:**
  1. Find the camera-update function: search RAM for the eye/target vectors (eye ≈ −Rᵀ·t from the matrix above),
     then the code that writes them.
  2. Trace its float inputs (FPU registers) per instruction for one frame, looking for the first value that is
     zero or wrong (sin/cos/atan2/sqrt).
  3. Pad input past kick-off once the camera is sane.

### Session 15: camera traced to its struct; MMI exchange ops fixed

- **Pad past kick-off [F]:** `recomp/harness/pad/mc_kickoff_start.txt` (new) is the usual route, then CROSS until
  vblank 9,000, START at 9,500 and 10,000, CIRCLE every 300 vblanks.
  - The in-match view now moves (run s_39, `work/snap12/`): the grass band scrolls, and a brown strip with white
    lines comes into view (probably the running track or the stands' edge).
  - Still seen from almost straight above; still no players.
- **Camera struct [F]:** in the s_39 RAM dump the camera's world-to-view matrix is at 0x3fb3b0:
  - right (−0.707, 0, 0.707), up (0.707, 0.01745, 0.707), forward (−0.0123, 0.9998, −0.0123), translation
    (−1515, −1160, 3816);
  - next to it, a projection matrix at 0x3fb330 (focal 5.586/7.448, i.e. a narrow broadcast-like field of view)
    and the screen constants (2048, 2048, 32768).
  - Eye = (1515, −1160, −3816). The height of 1,160 is identical in every run.
  - Forward is exactly 1° from vertical (0.01745 = sin 1°, 0.9998 = cos 1°) and the yaw is exactly 45°. Two "round"
    angles suggest a degenerate input: a clamped pitch, or a look-at whose target is right below the eye [I].
- **Writer [F]:** `PES6_RANGE_TRACE=100000-371000 PES6_WATCH_MEM=3fb3e0` (the watch now reports each distinct writer
  once) shows the struct is written by 0x103cd0.
  - That function is the libvu0 inverse-matrix routine: it transposes the 3×3 with PEXTLW/PEXTUW/PCPYLD/PCPYUD and
    computes −Rᵀt with VMULAx/VMADDAy/VMADDz.
  - I checked each of those instructions against the EE manual; they are correct. So the bad values are already in
    its input, the camera's world matrix.
  - Before the match it is called from the projection/camera setup around 0x142bxx (return address 0x142d34), which
    also builds the projection from FPU math (div.s/mul.s/cvt.s.w, constants at 0x40b0xx).
  - In-match (run s_41) the inverse is reached on two paths, with the next dispatches showing return addresses
    0x1cf0fc and 0x1d32ac: the game's camera code that builds the world matrix.
  - The entrance camera-path player is off at that point: the enable byte 0x3E9A1C = 0, 0x592754 = 0, and enter.ovl's
    0x92F0D0 = 0. So this is the match camera itself.
- **Fixed in the recompiler/runtime [F]:** MMI exchange/rotate/interleave ops did not match the EE manual (checked
  against PCSX2's semantics):
  - `PEXEW` (w2,w1,w0,w3), `PEXEH`, `PEXCW` (w0,w2,w1,w3), `PEXCH`, `PROT3W` (w1,w2,w0,w3; it rotated all four);
  - `PINTH` (rt low halfwords with rs *upper* halfwords), `PINTEH` (even halfwords), `PREVH` (reverses within each
    doubleword, not across the register).
  - Of these the game uses only PROT3W, once (0x12b58c, unpacking a float vector before mtc1). The generated line was
    patched in place; the others are fixed in the macros and the translator.
  - `PMADDW` is also wrong (32-bit products summed instead of 64-bit HI/LO results) but unused; noted, not fixed.
  - Still to rebuild before the next regeneration: ps2xRecomp (`ninja -C work/ps2recomp-build`).
- **Next:**
  1. Find the camera world matrix's source: the caller at 0x142bxx gets it from the camera object. Watch the eye
     position fields (−1160 is a good key: search for `0xc4910000` near the struct) to find who computes the eye.
     That will lead to the trig (newlib `__kernel_sinf/cosf` at 0x11C1B0/0x11B7F8, which use CVT.W.S, fixed in
     session 14) or to the entrance camera-path player (`Pes6CameraPath_Update` 0x203180, keyframed paths, enable
     byte 0x3E9A1C).
  2. Check whether the game is still in the entrance camera-path mode (0x3E9A1C set, 0x592754 = finished?) instead
     of the match camera; Cross/Start skips the entrance (flag 0x1000 in 0x92F0D0) per the decomp notes.

### Session 16: the match camera's pitch is clamped at −89°

The chain, from the GS back to the game camera [F]:

1. **0x3FB3B0, view matrix used for rendering.** Written by libvu0's inverse (0x103cd0), called from the
   camera-module recompute `func_0012A110`. That function runs whenever the dirty byte 0x3FB402 is set; it also
   builds the projection from tanf (0x11D550) and the FOV fields at 0x3FB0F0…0x3FB120.
2. **0x3FB230, input matrix of the recompute.** Set only through `func_0012A0D0(QMat*)`, which copies the matrix and
   sets the dirty byte.
   - The in-match callers (watch on 0x3fb260, run s_42) are the main camera, reached through `func_001A4150` called
     from 0x120e90, and a per-object path in `func_00191xxx`.
   - The per-object path translates by positions from a table at 0x397680 with y − 80; probably goal nets, shadows
     or the like.
3. **The main camera's state block at 0x520540–0x520630 (s_39 RAM dump):**
   - flags (1, 1, 0.03528, 1) at 0x520560;
   - near/far-like values (50, 16000, 1430) at 0x520570;
   - camera position (7577, −5800, 19080) twice at 0x520590/0x5205a0. That is 5× the eye derived from the view
     matrix (1515, −1160, 3816 with the z sign flipped), i.e. world units;
   - forward (0.0123, 0.9998, −0.0123) at 0x5205c0;
   - **angles (−1.553, 2.356, 0) at 0x5205d0**: pitch −1.553 rad = −89° (the clamp limit; 0.01745 = sin 1°) and yaw
     2.356 rad = 135°;
   - the matrix itself at 0x5205e0–0x520610.

**Conclusion [I]:** the camera code computes a pitch at or beyond −90° and clamps it to −89°. So its look-at target
is (nearly) straight below the camera position. The 45°/135° yaw is what atan2 gives on equal or degenerate
horizontal components.

Which input is wrong is still open:
- **(a) The camera target** (ball/player position), possibly zero or (x, ·, z) equal to the eye's. The eye is not
  above the origin (x = 7577, z = 19080 in world units), so "everything at (0,0,0)" alone does not explain it.
- **(b) The camera distance/height parameters**, e.g. a per-camera-type table, giving zero horizontal distance.
- **(c) The trig** used to place the camera.

The value 0.03528 at 0x520568 (2.0° if it is a FOV in radians) is suspicious too.

`func_001A4150` → `func_001A4210` reads parameters at offsets 0x60/0x68/0x6C of its first argument (FOV through
tanf, clamped at 200 = 0x43480000; a distance/height pair clamped to ≥ 1.0 and min-gap 100). Next: dump that
argument's struct in-match, and check where those parameters come from: an AFS file, or the option-file defaults
created fresh in `mc0/`.

### Session 17: the camera bug was SQRT.S; the stadium renders

- **Camera state [F].** `PES6_PROBE_EVERY=<n>` (new: every n-th call it prints f12/f13 and 32 floats behind
  a0–a3/t0) shows the main camera passes its matrix from 0x520430 to the setter 0x12A0D0 about every frame.
- **Where the pitch comes from [F].** A watch on the pitch at 0x5205d0 shows it is computed as exactly −π/2
  (0xbfc90fdb) by `func_001A3C90`/`func_001A4xxx` through atan2f (0x11D610 → 0x1193C0), then clamped to −89° by
  0x1a4c80.
- **The camera code [F]:**
  - forward = target (0x5205a0) − eye (0x520590);
  - length² by VU0 (`vmul/vaddy/vaddz`), then `sqrt.s $f3, $f1` (0x460100c4);
  - then forward /= length, and yaw/pitch through atan2.
  - The recompiler translated that `sqrt.s` as `f3 = sqrt(f0)`; f0 had just been set to 0 for the compare. So the
    length was 0, the normalised vector ±max, and the pitch −π/2.
- **Fix [F].** The EE's `SQRT.S fd, ft` reads **ft** (PCSX2: `Fd = sqrt(|Ft|)`); MIPS reads fs.
  - All 78 `sqrt.s` sites in `work/gen` are patched (they appeared in the disassembly as `c1 0x…04`, i.e. the
    disassembler didn't know the EE form either).
  - `fpu_translator.cpp` is fixed for the next regeneration.
- **Result (run s_46) [F]:** after rebuilding, the entrance shows the full stadium: stands with crowd, roof, lights,
  goal net, the stadium caption, the Exhibition card, the PES6 logo. Vertex kicks that draw rose from about 90k to
  about 700k per 2M.
  - Within 330 s the run got only to the entrance (≈2,500 display copies), so players at kick-off are not yet
    checked.
- **The night's hypotheses, settled:**
  - why target and eye (0x5205a0/0x520590) were identical in the RAM dump was not determined [?]. It may be a
    consequence of the broken normalisation; re-check with the fix in place;
  - no AFS/option-file parameter problem was involved: the pitch was wrong from the first frame of the menus on;
  - the cause was a single mistranslated instruction.

### Session 18: toward kick-off; speed is now the wall

- **Long runs [F].**
  - s_47 (900 s, `mc_kickoff_long.txt`: CROSS every 150 vblanks), s_49 (900 s) and s_50 (1,500 s, both with
    `PES6_SKIP_ENTRANCE=1`) all show the full front end and the match entrance in detail.
  - The front end: KONAMI/JFA logos, title, main menu, team select, strip selection, general settings.
  - The match entrance: a night fly-over of the city lights to the stadium ("Haze Hills"), then stands with crowd,
    banners, flares and smoke, a KONAMI scoreboard, floodlights, the goal with net, Reebok/Canon ad boards, a
    corner flag, stewards next to the goal (small 3D people), and the stadium captions ("Nakhon Ratchasima",
    "Estadio Gran Chaco", random stadium per match).
  - Frames: `work/snap14/`, `work/snap15/`, `work/snap16/` (e.g. `snap16/snap_01951.png`, `snap15/snap_02301.png`).
- **Kick-off not reached [F].** No run got past the entrance.
  - Guest speed with full scenes is about 1.5–2.5 displayed frames per host second (2,150–2,400 display copies in
    900–1,500 s), and the entrance alone lasts several thousand guest frames.
  - The CROSS presses do not end the entrance early.
  - `PES6_SKIP_ENTRANCE=1` (new override in `recomp/runtime/pes6_images.cpp`: enter.ovl's skip check 0x9087F0
    reports Cross) is installed when enter.ovl activates, but the entrance still plays. Either the sequencer only
    honours the skip at shot boundaries, or calls reach the original body; not determined [?].
- **So players are not yet confirmed.** Small 3D people (stewards) do render, which suggests skinned/character
  models work in principle [I].
- **Next:**
  1. Make the entrance skip effective: set the skip flag 0x1000 in 0x92F0D0 directly, or turn "Entrance Scene"
     off in General Settings via the pad script (it is the first row on that screen).
  2. Then players at kick-off.
  3. Then speed: profile the GS CPU rasteriser and the VU1 interpreter, which now carry ~700k vertices per 2M kicks.

### Session 19: entrance skip attempts; first speed profile

- **"Entrance Scene: No" through the pad script: not reliable [F].**
  - `recomp/harness/pad/mc_to_match_noentrance.txt` (new) adds DOWN/RIGHT/UP on the General Settings screen.
  - In s_53 the screen appeared after the CROSS at vblank 4050, but inputs at 4110–4170 were ignored (the screen was
    still fading in), and the setting stayed "Yes".
  - With later times (s_54) the run was slower and the same inputs landed on the strip-selection screen instead
    (they swapped the strips).
  - Time-based pad scripts can't hit a screen whose arrival time varies by seconds between runs. A
    screen-triggered input (e.g. on a snapshot hash or a known RAM state) would be needed.
- **Skip flag set from the frame-start hook: breaks the match [F].**
  - `PES6_SKIP_ENTRANCE=1` now also wraps 0x1210E0 (frame start). While enter.ovl's header is at 0x8F6000 it sets
    0x1000 in 0x92F0D0.
  - In s_55 the flag was written *before* enter.ovl was activated, i.e. while its image was still being loaded.
    From then on FBP 0 shows only static vertical colour stripes (`work/snap19/snap_01751.png` onward), and the
    game keeps running without drawing the match.
  - Fix for next time: set the flag only after the "activated enter" event (pes6_images), or only once the
    entrance's shot sequencer (0x9089C0) has run. The 0x9087F0 replacement did not change anything either, so the
    entrance skip is still open.
- **Speed profile [F]** (`sample`, 15 s, s_55 during the entrance, 10,280 samples per thread).
  - The game thread (EE code, VU1, GS and IOP all run on it):

    | Part | Samples | Share of the game thread |
    |---|---|---|
    | GS CPU backend | ~7,640 | ~74% |
    | IOP emulation (interpreter, DMA, memory) | ~1,670 | ~16% |
    | Scheduler/timers | ~280 | ~3% |
    | Recompiled EE game code | ~70 | <1% |
    | Other | ~300 | ~3% |

  - The GS share splits into WritePixel 1,999, SampleTexture (+ texel lambda) 2,290, ReadTexture 1,138,
    LookupCLUT 980, Submit 753, plus Z/colour reads and writes (WriteZ16S, WriteCT16S/CT32, ReadCT32, ReadZ16S).
  - VU1 functions did not reach the sampler's 5-sample threshold. Recompiled EE code is negligible.
  - The main thread is idle (semaphore wait).
  - **Conclusion:** the GS rasteriser is the bottleneck by far. The obvious wins:
    1. run the GS on its own thread (it already has `Submit`/`Flush`; the main thread is idle);
    2. per-primitive texture setup: CLUT lookup and texture page cache per texel are the hot spots;
    3. tile-parallel rasterisation across 2–3 threads (the machine limit is ≤ 4).
  - IOP at 16% is second: batching the IOP interpreter further, or HLE for the sound driver.

### Session 20: entrance skip works, the next scene is broken; GS on its own thread

- **Entrance skip [F].** The frame-start hook now sets the skip flag only once enter.ovl has been *activated*
  (`g_enterActive`, set in pes6_images) and 30 frames have passed.
  - In s_56 the flag was set right after activation (log line "entrance skip flag set"). One stadium frame
    followed (`work/snap20/snap_01901.png`), then FBP 0 showed the static vertical colour stripes
    (`snap_01951.png` onward).
  - So the stripes in s_55 were **not caused by the early write**: they are what comes after the entrance.
  - Without the skip, no run ever got past the entrance, so the stripes never showed. This post-entrance scene
    (kick-off / line-up) is the next rendering bug [F]. Its cause is not determined [?].
- **GS on its own thread [F].** `PS2X_GS_THREAD=1` (new `gs_threaded_backend.{h,cpp}`) wraps the CPU backend.
  - Queued, in order (the caller continues): primitives, CLUT loads, transfers, uploads (copied), VRAM writes,
    texture flushes.
  - Drained first, then run on the caller's thread: Present, ReadVram, SnapshotVram, local-to-host reads,
    ClearFramebuffer, Flush/Sync (FINISH, presentation), Reset/Initialize.
  - GetTransferSnapshot does not drain: it only feeds the debug history and is called per GIF tag, so draining
    there would serialise the threads.
  - **Bit-identical [F]:** with deterministic pacing (`PS2X_REALTIME=`) and the same pad script, all 322 snapshots
    common to the single-thread and threaded runs are byte-identical (menus: logos, title, menus, team select).
  - **Speed in menus [F]:** in 150 s the threaded run got to vblank 3,758 against 3,308 (+14%). Both ran at the
    same time, so this is a rough figure.
  - **In-match A/B (gsC single-thread vs gsD threaded) [F]:** both ran at the same time, 900 s each.
    - gsD (threaded) ended with 25 snapshots (≈2,400 display copies, vblank 7,358).
    - gsC (single-thread) had 24 snapshots and vblank 9,459 when stopped, having run somewhat longer.
    - **Result: no measurable in-match gain in this setup.** The two runs and another agent's emulators shared the
      CPU, and Flush/Sync at every FINISH and frame present still makes the game thread wait for the GS.
    - Next: measure each on its own, and present from a double-buffered copy so the game thread doesn't wait.

### Session 21: the stripes after the entrance

- **They are real frame-buffer content, not a display-circuit problem [F].**
  - The source frame (FBP 0) and the display copy (FBP 0x80) both hold the stripes.
  - In the first striped frame all 448 rows are identical: one row of ~510 different colours repeated down the
    screen (`work/snap21/snap_02031.png` onward).
  - So the display registers (DISPFB/PMODE/SMODE2) are not the cause. Our snapshot reads FBP 0, which really
    contains this image.
- **Sequence at the transition [F]** (runs s_57, s_59; `PS2X_GS_PASSLOG` now also prints UV/STQ, texture size and
  frame format per large primitive, and transfers that touch the low VRAM area or read VRAM back).
  1. The frame after the skip is a full 3D scene: 1,383–1,534 primitives to FBP 0 and ~40 textures, including
     about a dozen small labels in pairs (TBP 0x2600–0x2780), probably player name tags [I].
  2. Then the game reads the display buffer back to EE memory, one row per call: 253× `sceGsExecStoreImage` →
     local→host transfer, SBP 0x1000 (= FBP 0x80), PSMCT16S, 512×1, source y = 0, 2, 4, … (every other line).
     These go through the HLE `sceGsExecStoreImage` in `Kernel/Stubs/GS.cpp`.
  3. From the next frame on, FBP 0 gets ~181 primitives per frame and ends up as the stripes. No host→local upload
     into FBP 0 was seen, so the stripes are *drawn*.
- **Reading [I]:** the game captures the last frame (a freeze frame for the transition to kick-off) and redraws it
  from the captured copy. Every row ending up the same means the captured image either comes back with every row
  the same (readback or the HLE row loop), or is drawn with a V coordinate that never changes.
  - The readback itself looks right: the transfer uses SSAY, and SBP matches the display buffer.
  - Next: dump the EE destination buffer of the 253 `sceGsExecStoreImage` calls and check its rows differ. Then
    find the upload of that buffer as a texture and the sprite that draws it (its T/V values).
  - `GsImageMem.vram_addr × 2048 / 256` in `sceGsExecLoadImage/StoreImage` gives SBP 0x1000 here, which is
    consistent with FBP 0x80, so the unit is probably right.
- **Pad timing [F].** A run with two jobs in parallel was slower and missed the title-screen press (s_58 stayed on
  the title). Use `mc_kickoff_long.txt` (presses keep coming) and one heavy run at a time.

### Session 22: the stripes were a missing VIF1 read-back DMA; fixed

- **Not the HLE StoreImage [F].** Logging in `sceGsExecStoreImage` showed no calls. The 253 row read-backs were
  plain GIF transfers (TRXDIR=1) followed by a **VIF1 DMA towards memory** (D1_CHCR.DIR=0, normal mode, 64 qwords =
  one 512-pixel 16-bit row).
- **Cause [F].** The runtime's DMA start code had no DIR check for VIF1. It treated the read as a normal send, so
  the EE never received the image. It sent the destination buffer's old contents to VIF1 as if they were VIF
  codes, and the game then drew from an uninitialised capture buffer.
- **Fix (patch, `ps2_memory.cpp`/`.h`, `ps2_runtime.cpp`) [F].** A VIF1 DMA start with DIR=0 in normal mode now:
  1. runs pending GIF/VIF transfers first;
  2. pulls `qwc×16` bytes from the GS local-to-host buffer through a new `setGsReadbackCallback`, wired to
     `GS::consumeLocalToHostBytes`;
  3. writes them to MADR;
  4. advances MADR, clears STR/QWC, raises D_STAT bit 1 and queues the DMA-end cause.

  `PS2X_GS_PASSLOG` logs the first reads (`[vif1:read] madr=0x151b6d0 qwc=64 got=1024 bytes`).
- **Result (run s_61) [F]:** no more stripes. After the entrance the screen shows the captured stadium frame,
  redrawn correctly (`work/snap24/snap_03621.png` onward: stands, crowd, banners, flag).
  - The frame then stays unchanged for the rest of the run (until ~3,670 display copies, vblank 12,900+) while CROSS
    is pressed every 150 vblanks.
  - So the game holds this freeze frame and waits for something: loading, or an input other than CROSS [?].
  - Next: look at the game state (overlays, loader channels with `tools/pes6_state.py`, pad reads) during the
    freeze. Then kick-off and the players.

### Session 23: the freeze after the entrance

- **Not a blocked load [F]** (run s_62: RAM dump plus thread table at the end, in the freeze).
  - `tools/pes6_state.py`: all four loader channels idle, sound-upload state 0, boot wait 0.
  - Scene stack (9, 8979 frames), (5), (0): scene 9 has been running for ~9,000 frames.
  - Overlays resident: modules 2, 7, 17 (game.ovl), 30.
  - EE threads: the main thread (prio 24) and the loader threads 16–18 are *ready* (not blocked).
  - Thread 2 (entry 0x145120, prio 20) waits on wait type 2, id 8; threads 13/14 (0x15f540/0x15f648) wait on
    semaphores (type 1); 12 and 15 are dormant. That looks like an idle pattern, not a stuck CD/RPC/sound wait.
    SIF RPC counters keep rising (sceSifCallRpc ~1,500).
- **The "freeze" is a static scene that keeps being drawn [F].**
  - Each frame still sends ~181 primitives (the stadium) and the display copy runs (11,000 copies by the end of
    s_62). Camera and content don't change.
  - In every such frame, ~41 textured primitives with six textures (TBP 0x2000, 0x20e0, 0x2120, 0x21a0, 0x2220,
    0x2d60) have zero area at exactly the screen centre (2048, 2048) (s_61 pass log, frame 10210).
  - Something is drawn but collapsed to one point: models with a zero/degenerate transform, or UI elements whose
    scale animation stays at 0 [I]. That is the best lead for the "nothing happens" state.
- **Button probe [F].** `recomp/harness/pad/mc_freeze_probe.txt` (new) cycles START, CIRCLE, TRIANGLE, SQUARE, R1,
  L1, SELECT and CROSS every 250 vblanks after vblank 11,200.
  - In that run (s_63) display copies stopped at ~2,200 (night stadium with floodlight,
    `work/snap26/snap_02201.png`) while vblanks continued to 25,961. The main thread ended in status 0 at the frame
    start (0x1210E0), so this run behaved differently and is inconclusive.
- **Next:**
  1. Find who draws the collapsed primitives. Log the GIF/VU program and its matrices for the TBP 0x2000-class
     batches in the freeze; check whether they are player models (skinning program 0x150, bone palette) or 2D
     elements.
  2. Check what scene 9 waits for (its update function from the scene table).

### Session 24: kick-off with players

- **Why the old skip got stuck [F]** (read from enter.ovl's code).
  - `0x9088C0` (skip update) calls the button check `0x9087F0`: 2 = Start, 1 = Cross.
  - On Start it sets 0x1000 in 0x92F0D0 and returns 1. On Cross it first asks `0x90F520` whether the shot may be
    skipped (if not, it returns 0); otherwise it does the same.
  - The ten callers in the entrance's shot code increment the step byte 0x92F0A4 only when this returns 1.
  - The old frame-start hook set 0x1000 from outside, so the function was never asked and the step never advanced:
    scene 9 stayed in a static shot forever. The 0x9087F0 override returned Cross (1), which 0x90F520 refused.
- **Fix [F].** With `PES6_SKIP_ENTRANCE=1` the 0x9087F0 override now reports **Start**. The external flag hook is
  kept only as `PES6_SKIP_ENTRANCE=flag`.
- **Result (run s_65) [F]: kick-off with players.** `work/snap27/snap_01901.png`:
  - the night stadium with roof lights, the corner flag, ad boards, the PES6 logo;
  - two Austria players in red (numbers 9 and 11) at the centre spot with the ball and shadows;
  - the controlled-player marker "1".
  - Visible artifact: a few thin spikes from the players' arms/shoulders, a handful of skinned vertices pulled far
    out (bone weights/matrices for some vertices) [?].
- **PAL dialog timing [F].** A run whose single first CROSS (vblank 400) came before the PAL dialog was ready sat
  on it for 45 min (s_64). `mc_to_match_plus.txt` now presses CROSS at 400/550/700/850/1000.
- **Diagnostics added:** `PS2X_VU1_DUMP_PROG=<pc>,<skip>,<every>` dumps 64 qwords of VU1 data from TOP at program
  starts (for the bone-palette check).

### Session 25: kick-off in the match camera; the player spikes

- **Reliable route [F].** `recomp/harness/pad/mc_cross_all.txt` (new) presses CROSS at 400–1000, START at 2050, then
  CROSS every 150 vblanks to 24,000. With `PES6_SKIP_ENTRANCE=1` it reaches kick-off in every run so far.
  - s_67 frames (`work/snap28/snap_01851.png`, `snap_01901.png`) show the kick-off in the normal match camera: the
    centre circle, both forwards with the ball, the referee, more players on both sides, the radar with all the
    players' dots, and a sunny stadium (random weather/stadium).
  - The time-based pad scripts with fewer presses drifted (s_64 sat on the PAL dialog, s_66 on team select).
- **The spikes [F/I].** Thin triangles stretch from the players' heads, shoulders and arms to points well away
  from the body, in skin colour (`work/snap29/snap_02301.png`).
  - The skinning program's input (VU1 dump of program 0x150 at its first start, `PS2X_VU1_DUMP_PROG`) has
    4-qword vertex records. The W lane of the position/normal qwords holds a mix of flag-like values
    (0x8004, 0x8018 with bit 15 = ADC-like) and stale floats (2236.07, 0.894…). The current upload doesn't write W
    (V3 unpacks leave it untouched in this runtime).
  - **Tried:** fill W of V3 unpacks with the next element of the stream (PCSX2 behaviour). The spikes stayed
    exactly the same, so that is not the cause. The change is kept as opt-in only (`PS2X_VIF_V3_FILLW=1`).
  - `PS2X_GS_SPIKES=<n>` (new) logs long thin triangles to FBP 0 (3D only, not axis-aligned). In-match it mostly
    caught stadium geometry, so it needs a screen-area filter to isolate the player spikes.
- **Next:**
  1. Isolate one spike triangle on a player: filter to the player texture (TBP of the kit) and the on-screen area.
  2. Then trace its vertices back through program 0x150: which bone index/weight the bad vertex has, and whether
     the strip's ADC (W bit 15 written by the program) marks it as a restart.
  3. Pad: after kick-off CROSS is pressed every 150 vblanks; whether play starts is not yet checked in a long
     enough run.

### Session 26: spike checks (USN, ITOF) and the spike logger

- **USN / ITOF checked, both correct [F].**
  - UNPACK takes `zeroExtend` from bit 14 of the VIFcode (USN) and applies it to 8/16-bit formats (`extend8/16`).
    The skinning input dump shows sign-extended 16-bit positions (e.g. `ffffffa6`).
  - ITOF0/4/12/15 convert with ×1, /16, /4096, /32768.
- **The skinning program (0x150, from the s_62 VU1 code dump) [F].**
  - It reads one 4×4 bone matrix per batch (`LQ vf24..27, 0..3(vi8)`, vi8 from the batch header), so it does rigid
    per-batch skinning: one bone per vertex batch.
  - It loops over the batch list (`IBNE vi2, vi3`) and dispatches through a jump table by vertex format
    (`JALR vi1`, vi1 = header + 0x9f).
- **Spike logger (`PS2X_GS_SPIKES`) [F].** Now limited to triangles fully on screen, 3D (STQ), not axis-aligned,
  with lit vertex colour, and tagged with the last VU1 program started (`g_ps2xLastVu1ProgramPc`).
  - In s_70/s_71 the thin triangles it found were the players' shadows (programs 0x130/0x150, black with alpha
    10–20) and stadium geometry (0x140/0xe0/0xd0). None of them is a skin-coloured player spike.
  - So the visible player spikes are either not "thin" by its measure (they are wedge-shaped) or drawn under
    another program tag. Not isolated yet [?].
- **Speed limits the pad test [F].** Kick-off is reached only at ~2,100 display copies, near the end of a 30-minute
  run (s_71: 1,800 s). There was no time left in a run to see play after kick-off.
- **Next:**
  1. Log by texture instead of shape: in the kick-off frame, list the textures the skinning programs draw with
     and log every triangle of the kit/skin texture with an edge > 60 px.
  2. Speed before longer pad tests: present without waiting for the GS, and the IOP (16%).

### Session 27: GS rasterisation across 3 threads (row bands)

- **`PS2X_GS_THREAD=1 PS2X_GS_BANDS=n` (new, patch) [F].** `GSThreadedBackend` runs n workers. Each owns a
  `GSCpuBackend` that draws only the rows y % n == k (`SetBand`, row-interleaved so the load is even), all
  sharing VRAM.
  - Every worker walks the same command list, so the order of primitives per pixel is unchanged.
  - The workers meet at a barrier before VRAM writes (transfers, uploads, WriteVram; done by worker 0 alone,
    then another barrier), before a CLUT load, and before the first primitive after a render-target (FBP) change.
    That keeps uploads and render-to-texture ordered across bands. Other bands drop their texture page cache on
    each transfer.
  - Debug instrumentation (snapshots, pass log, stats, spike/triangle traces) runs only in band 0.
- **Byte-identical [F]:** with deterministic pacing (`PS2X_REALTIME=`), all 269 snapshots common to the
  single-thread run and the 3-band run match byte for byte (memory-card dialog, logos, title, menus, team select).
- **Not draining on FINISH broke frames [F].** The text in the memory-card dialog disappeared even with one band,
  for a reason not found. It is kept only as opt-in `PS2X_GS_NODRAIN_FINISH=1`. The game thread still waits for
  the GS at every FINISH.
- **Speed (single runs, same pad script and entrance skip) [F]:**
  - 3 bands: **3,651 display copies in 1,200 s**, getting past kick-off into the match camera with the HUD
    (`work/snapS3/snap_03651.png`).
  - Single-thread, same 1,200 s (spd0): **2,101 display copies**, ending at the kick-off close-up.
  - So 3 bands give ~1.74× as many display copies in the same time. In the heavy match scenes the gain is larger,
    because both runs spend the same ~10 minutes in the light front end.
- **To check:** in the last 3-band frames the players in the match camera are black silhouettes (`snapS3/
  snap_03651.png`), while the kick-off close-up two frames earlier is correctly coloured. Whether this is a banding
  artefact (e.g. a texture or CLUT read across bands without a barrier) or the game's own lighting is not
  determined [?]. The single-thread run s_67 showed coloured players in the match camera.

### Session 28: render-to-texture barriers (opt-in) and the FINISH drain

- **Render-to-texture detection (opt-in `PS2X_GS_RTT=1`) [F].** In the band producer: before a textured
  primitive whose TEX0 TBP range (or CBP page) overlaps a frame/Z page drawn since the last barrier, all bands meet
  at a barrier and drop their texture page cache. The CPU backend does the same cache invalidation in
  single-thread mode.
  - With it, the 3-band and single-thread runs still differ in 19 of 278 deterministic menu snapshots: the title
    screen's fade-in level (`snap_01891` …). Without it they are identical (269/269).
  - So it stays opt-in until the title-fade difference is understood. It may be a feedback read of the target
    being drawn (rows written by other bands) [?].
- **Black players with bands:** not re-checked. The 3-band run with RTT on (spd3b, 1,300 s) wandered into a
  training mode (`training_free` overlay active: the CROSS mashing picked another menu path) and only reached the
  kick-off close-up, where the players are correctly coloured.
- **Drain on FINISH:** unchanged; still drains by default. The hint to raise FINISH (CSR bit / interrupt) only once
  the queue has drained, rather than draining up front, is not implemented yet.
- **Next:**
  1. Deterministic in-match comparison of single-thread vs bands, to settle the black players.
  2. Deferred FINISH: raise CSR.FINISH/IRQ from the worker when the queue reaches the FINISH marker.
  3. Spikes.

### Session 29: feedback primitives drawn by one worker (not yet verified)

- **Implemented (patch), not verified [F].** With `PS2X_GS_RTT=1`, a textured primitive whose TEX0 pages (or CBP)
  lie inside its own frame or Z buffer (feedback: fades, blur, downsampling) is drawn by worker 0 alone, over all
  rows, between two barriers. The other bands drop their texture caches. Other render-to-texture overlaps keep
  the barrier + cache flush from session 28.
- **Verification interrupted:** the deterministic menu comparison (single-thread vs 3 bands, both with
  `PS2X_GS_RTT=1`) was stopped before the single-thread reference finished, so the 278/278 check is still open.
  RTT therefore stays opt-in. Rerun: `PS2X_GS_RTT=1 PS2X_REALTIME=` with `to5700` pad timing, `PS2X_GS_SNAP` every
  10, then compare `snap_*` hashes.
- The black-players in-match comparison was not run.

### Session 30: playable window (`recomp/play.sh`)

- **`recomp/play.sh` (new):** builds incrementally, then starts the harness in **window mode** (`PES6_WINDOWED=1`).
  That is the runtime's raylib window, which presents the GS display buffer centred and scaled at **4:3**
  (`PS2X_ASPECT_43=1`, new). It runs until the window is closed. Settings:
  - `PS2X_VBLANK_HZ=50` (PAL), `PS2X_REALTIME=1`, memory card `mc0/`;
  - `PS2X_GS_THREAD=1 PS2X_GS_BANDS=3`, `PS2X_KEYMAP=pes`;
  - no entrance skip (press Start in the entrance to skip it);
  - movies still skipped.

  The log goes to `work/runs/play.log`.
- **Input [F]** (`ps2_pad.cpp`, the backend the game's libpad uses):
  - **Gamepad:** the first gamepad raylib/GLFW sees (not only #0), in the standard layout: south = Cross,
    east = Circle, west = Square, north = Triangle, shoulders = L1/R1, triggers = L2/R2, menu = Start, view = Select.
    The left stick is the PS2 left stick.
  - The gamepad found (or "no gamepad") is reported once in the log: `[pad] using gamepad N: "<name>"`.
  - Extra SDL_GameControllerDB mappings are loaded from `recomp/gamepad_mappings.txt` if that file exists
    (`PS2X_GAMEPAD_MAPPINGS`).
  - **Keyboard** (always active): arrows = D-pad, Z/X/A/S = Cross/Circle/Square/Triangle, Q/W = L1/R1,
    1/3 = L2/R2, Enter = Start, Right Shift = Select.
- **Audio [F]:** raylib opens the audio device (Core Audio, miniaudio). The runtime has no SPU2 output, so the game
  is silent.
- **Test [F]:** 140 s with a scripted CROSS/START (PAL dialog, title, menu). In that time the window run went from
  boot through the menus. Left idle on the title, it started the attract-mode demo match (Austria vs Italy,
  kick-off with players, `work/snapW/`), at a much higher frame rate than the headless runs.
- **Nimbus [F/?]:** the SteelSeries Nimbus (vendor 0x0111, product 0x1420) is paired but was *not connected*
  during the test, so the log said "no gamepad". Whether GLFW sees it once connected (it's an MFi controller) is
  untested. The `[pad]` line in `work/runs/play.log` will tell. If it's seen without a mapping, add the
  SDL_GameControllerDB line for it to `recomp/gamepad_mappings.txt`.

**Next steps (as of the main menu):** (1) an exhibition match: MATCH → teams → kick-off, loading `game.ovl`
(the biggest image, 4,577 functions); expect new walls there; (2) memory card: the game reports "not found" (libmc
goes to MCSERV/MCMAN, and there is no SIO2); a host-folder card via `mc0/` would allow saves; (3) movies: IPU/MPEG
decoding, or keep the skip; (4) speed (still a debug-heavy build); (5) small GS issue: thin seams between the two
triangles of full-screen quads (KONAMI logo).

Earlier analysis, kept for the record: `PS2X_GS_TEXDUMP=<dir>` (new) dumps every indexed
texture through its CLUT plus prims/transfer logs. The glyph cache (PSMT4 128×128 at TBP 0x2040, re-uploaded whole
every frame from EE RAM) is intact but every glyph sits 16 texels (8 bytes) right of where the game's UVs expect
it. Cause: the recompiler's LQ/SQ/LQC2/SQC2 did not clear the low 4 address bits (the R5900 ignores them), so code
relying on that wrote 8 bytes off. Fixed in `ps2xRecomp` `instruction_translator.cpp` (patch); needs all images
recompiled.

Also added (diagnostics, all env-gated, in the patch): formatted IOP `printf` (was printing the raw format
string), `PS2X_IOP_TRACE_HW` (SPU2/DMA register writes), `PS2X_IOP_TRACE_WAKE`, `PS2X_IOP_BREAK=addr,...`
(+`_MAX`, logs IOP registers at given PCs), timer-handler and DMA-completion lines under `PS2X_IOP_TRACE`.
`tools/pes6_state.py <ram.bin>` prints scene stack, loaded modules, boot/sound states and loader channels.

The patch also now contains the previous session's uncommitted IOP batching change (advance the IOP in
2,048-cycle batches); it is why guest time runs near 46 frames per host second on this machine now.

**PCSX2 [F]:** still unusable from the command line after the user opened it once. Even `PCSX2 -help` sits at
0% CPU with a 204 KB footprint; `sample` shows the main thread inside "Rosetta Runtime Routines" before any
PCSX2 code runs, inside and outside the tool sandbox. A freshly built x86_64 test binary runs fine under Rosetta,
so Rosetta itself works. While it hangs, `syspolicyd` logs `Unable to initialize qtn_proc: 3` and
`dispatch_mig_server returned 268435459` (exec policy check for the quarantined app). The quarantine flag is
still `0181` (the "user approved" bit 0x40 is not set), and still no `~/Library/Application Support/PCSX2`
exists, i.e. the app never got as far as writing settings when opened by hand either [I]. Route stopped as
instructed; quarantine not touched.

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
