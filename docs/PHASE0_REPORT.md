# PES6 (PS2, SLES-54203) static recompilation: Phase 0 report

Date: 2026-11-22. Scope: map the game and the tooling. No porting work was done.
Everything stayed local; nothing was committed, pushed or uploaded.

Legend: **[F]** fact I verified on this machine (how is stated), **[I]** inference,
**[W]** from web research done by a sub-agent today (it read the page; I did not re-check
unless stated), **[?]** not determined.

## Verdict

**Go, with a narrower goal.** The binary is unusually friendly to static recompilation
(no compression, no encryption, fixed-address overlays with names, one clean loader),
and since mid-2026 there is working PS2 recomp tooling and an existing decompilation
project for this exact build. But it is a large program (about 2.8 million instructions,
about 33,000 functions) and the hard part is the runtime (GS, VU1, audio, overlays), not
the translation.

Recommended narrower goal: **offline game only (exhibition match first), network modes
stubbed, PAL only, built on a PS2Recomp fork with an existing GS implementation** rather
than a new runtime.

If the real goal is just "play and mod PES6 on the Mac", the PC version under Wine is the
saner route (section 6). The recomp is worth it only if the PS2 build itself, or the
project, is the point.

## 1. Disc layout

[F] Listed with `bsdtar -tvf`; AFS archives parsed in place with `tools/afs.py`.

| File | Size | Content |
|---|---|---|
| `SYSTEM.CNF` | 79 | BOOT2 = `SLES_542.03`, VER 1.02, PAL |
| `SLES_542.03` | 3,057,568 | resident EE executable (SHA-1 `ea3bad52…260c`) |
| `NTGUI2EU.ELF` | 5,257,280 | separate network-configuration program, same load address as the main ELF |
| `IOP/*.IRX` (30 files) + `DNAS300.IMG` | ~1.9 MB | IOP modules; `DNAS300.IMG` is the IOP replacement image used at reboot (`rom0:UDNL`) |
| `NTCNFBIN/` | ~6 MB | assets for the network GUI |
| `ROMLIST.DIR` | 65 | archive order: 0_SOUND, E_SOUND, 0_TEXT, E_TEXT, OVER (index 0–4) |
| `OVER.AFS` | 13.3 MB | **37 code/data overlays** (section 2) |
| `0_TEXT.AFS` | 429 MB | 9,806 entries: models, textures, data |
| `E_TEXT.AFS` | 24.7 MB | 421 entries: English text/graphics |
| `0_SOUND.AFS` | 570 MB | 536 entries, all CRI ADX |
| `E_SOUND.AFS` | 388 MB | 13,127 entries, all CRI ADX (commentary) |
| `PES6PAL.PSS` / `PES6NTSC.PSS` | 74.6 MB each | intro movie |

AFS format [F]: `"AFS\0"`, u32 count, then count × (u32 offset, u32 size). None of the five
archives has a usable name table.

Data wrapper in 0_TEXT/E_TEXT [F] (`tools/konami.py`, verified by inflating every entry):
32-byte header: byte 1 = type, byte 2 = 1 if zlib, u32 packed size at +4, u32 unpacked size
at +8, payload at +0x20 (standard zlib stream, `78 DA`).

0_TEXT content by wrapper type [F] (`tools/survey_text_afs.py`):

| Kind | Entries | Packed | Unpacked |
|---|---|---|---|
| type 06, zlib | 6,827 | 152 MB | 454 MB |
| type 06, raw | 886 | 169 MB | 169 MB |
| type 06 flagged zlib but **not plain zlib** (entries from #1193) | 1,145 | 53 MB | header claims 174,352 bytes each |
| type 00, zlib | 354 | 22 MB | 73 MB |
| `aPDT` containers | 24 | 10.8 MB | |
| type 0E, zlib | 423 | 3.7 MB | 16 MB |
| ADX (unwrapped) | 34 | 3.1 MB | |
| RIFF/WAV, `WE9`/`WE8`/`PES3`/`PES4`… blobs, misc | ~70 | small | |

[?] The 1,145 odd entries have non-zero bytes at header +0x10..0x1F and do not inflate;
probably obfuscated or keyed. I did not decode them. I did not identify which inner types
are models vs textures; the modding tools (AFSExplorer, GGS, DkZ Studio) know these formats.

No ELF, MWo3 or MIPS-code-like entry exists in 0_TEXT/E_TEXT [F, my scan; W, the decomp
project reports the same for all 23,927 entries].

## 2. Where the rest of the code is

[F] `OVER.AFS` holds 37 **uncompressed Metrowerks CodeWarrior overlays** (magic `MWo3`),
each with its name in the header. Extracted to `work/overlays/` with
`tools/extract_overlays.py`; they disassemble as normal R5900 code at the header address.

MWo3 header [F]: +0 magic, +4 id, +8 load address, +0xC text size, +0x10 data size,
+0x14 BSS size, +0x18/+0x1C static-initialiser table start/end, +0x20 name. The whole file
(header included) is copied to the load address; code starts at +0x80.

Loader in the resident ELF [F, disassembly in `work/dis/main.dis`]:

- Slot table at `0x3E7300`: 14 base addresses (`0x100000, 0x61F800, 0x61F800, 0x802800,
  0x8B2800, 0x8F6000, 0x930000, 0x930000, 0xAE1800, 0xB8F800, 0xCCE000, 0xD07000,
  0xE07000, 0x3000000`). Set up by `0x1FC960`.
- Overlay table at `0x3A88A0`: 38 × {file id, slot}. File id `0x0004nnnn` = archive 4
  (OVER.AFS), entry nnnn. Registered by `0x1FCD30` from `0x1FC730`.
- `0x1FC840` → `0x1FCBE0`: request an overlay (async read through the generic file loader
  `0x17F9A0`, callback `0x1FCDE0`). `0x1FC830` → `0x1FCB10`: install from memory.
- `0x1FCEE0`: after the copy it clears BSS, calls FlushCache, then calls each static
  initialiser. **This is the single hook point a recomp needs** to switch the active image
  of a slot.
- A debug path loads `host0:ovl/release/filelist.ovl`; not used on disc.

Overlays call each other and the resident ELF with plain `jal` to fixed addresses [F], so
there is no relocation. Several overlays share a slot and therefore the same addresses.

Module table [F] (`tools/module_table.py` → `work/overlays/module_table.md`, which also
lists the call-site addresses). "Requested from" is static analysis only: call sites in the
resident ELF with a constant index. The actual run-time order was not observed.

| Idx | Module | OVER.AFS # | Load addr | File size | Text | BSS | Kind | Requested from (resident ELF) |
|---|---|---|---|---|---|---|---|---|
| 5 | memorycard.ovl | 19 | 0x0061F800 | 0x3C600 | 0x375C0 | 0x3200 | code | 1 site |
| 6 | gameanime2_dummy.ovl | 10 (never read) | 0x0061F800 | – | – | 0x1E2800 | BSS only | – |
| 1 | netlib.ovl | 20 | 0x00802800 | 0x88100 | 0x83FC0 | 0x27C80 | code (network) | 1 site |
| 2 | leagueWork.ovl | 13 | 0x00802800 | 0x100 | – | 0xAC800 | BSS only | 2 sites |
| 11 | training_situation.ovl | 36 | 0x00802800 | 0x13C80 | 0x103C0 | 0x480 | code | none constant |
| 13 | training_challenge.ovl | 32 | 0x00802800 | 0x27000 | 0x254C0 | 0x180 | code | none constant |
| 14 | training_explanation.ovl | 34 | 0x00802800 | 0x5800 | 0xBC0 | 0x300 | code | none constant |
| 3 | select1.ovl | 30 | 0x008B2800 | 0x28380 | 0x1C3C0 | 0xCD80 | code | 12 sites |
| 4 | formation.ovl | 8 | 0x008B2800 | 0x3B980 | 0x39340 | 0x7780 | code | 3 sites |
| 9 | bootset.ovl | 0 | 0x008F6000 | 0x4080 | 0x3A40 | 0x1100 | code | 2 sites |
| 8 | title.ovl | 31 | 0x008F6000 | 0xC300 | 0xB6C0 | 0x380 | code (incl. movie player) | 4 sites |
| 7 | enter.ovl | 6 | 0x008F6000 | 0x38F00 | 0x32CC0 | 0xA80 | code | 3 sites |
| 10 | result.ovl | 28 | 0x008F6000 | 0x2B300 | 0x28D40 | 0x3100 | code | 1 site |
| 12 | training_free.ovl | 35 | 0x008F6000 | 0x38D00 | 0x36C40 | 0x80 | code | 3 sites |
| 15 | ending.ovl | 5 | 0x008F6000 | 0x12380 | 0xB940 | 0xA80 | code | 2 sites |
| 16 | mc_conv.ovl | 18 | 0x008F6000 | 0x8A80 | 0x3C40 | 0x80 | code | 1 site |
| 17 | **game.ovl** | 9 | 0x00930000 | 0x385280 | 0x36A2C0 | 0x18700 | code (the match) | 7 sites |
| 18 | league_common.ovl | 14 | 0x00930000 | 0x99100 | 0x8F340 | 0x117F80 | code | 1 + install |
| 19 | select.ovl | 29 | 0x00930000 | 0x36C00 | 0x2D4C0 | 0x9400 | code | 1 site |
| 20 | defaultdataset.ovl | 2 | 0x00930000 | 0x9A880 | 0x19C0 | 0x45980 | mostly data | 3 sites |
| 21 | lobby.ovl | 16 | 0x00930000 | 0xD3A00 | 0xCE240 | 0x86280 | code (network) | none constant |
| 22 | leaguecup.ovl | 15 | 0x00AE1800 | 0x52B80 | 0x500C0 | 0xF880 | code | 1 + install |
| 23 | masterleague.ovl | 17 | 0x00AE1800 | 0xA7500 | 0x97640 | 0x6A00 | code | 1 + install |
| 24 | connect.ovl | 1 | 0x00AE1800 | 0x1EF80 | 0xD8C0 | 0x2480 | code (network/DNAS) | none constant |
| 25 | edit.ovl | 4 | 0x00B8F800 | 0x133100 | 0x8BD40 | 0x2FF80 | code | 1 site |
| 26 | https.ovl | 11 | 0x00B8F800 | 0xC9080 | 0x9BCC0 | 0x95A00 | code (libhttps + DNAS) | none constant |
| 27 | training_common.ovl | 33 | 0x00CCE000 | 0x30D00 | 0x2B440 | 0x1400 | code | none constant |
| 28–34 | realcondition[,E,F,G,I,P,S].ovl | 21–27 | 0x00CCE000 | ~0x38800 | – | – | data per language | none constant |
| 35, 36 | ime.ovl | 12 | 0x00D07000 | 0x19980 | 0x17C40 | 0x19200 | code (text input) | 2 sites |
| 37 | dlheaparea.ovl | 3 | 0x00E07000 | 0x100 | – | 0xF83000 | 15.5 MB heap reservation | none constant |
| – | filelist.ovl | 7 | 0x03000000 | 0x200 | – | 0x80 | dev-only path table | debug path only |

Nothing is compressed or encrypted. The game's top-level mode names are in the ELF
(`GAME, DEMO, ENTER, ENDING, ML, CUP, TRAINING, SELECT, EDIT, NETWORK, MEMORYCARD, MOVIE,
BOOT, BOOTSET, USER`) with the mode switch at about `0x17AD00`.

## 3. Code volume and character

[F] `tools/mips_stats.py` (own opcode census; function count = in-range `jal` targets plus
starts after `jr ra`; a heuristic). Full per-module table in `work/code_census.json`.

| Image | Text | Instructions | Functions (est.) | FPU ops | VU0 macro ops | 128-bit MMI | `jr reg` (switch/tail) |
|---|---|---|---|---|---|---|---|
| Resident ELF | 2.5 MB | 581,537 | 9,965 | 50,891 | 1,824 | 189 | 276 |
| game.ovl | 3.5 MB | 797,767 | 4,535 | 97,090 | 56 | 35 | 522 |
| lobby + netlib + https + connect + ime (network) | 2.1 MB | 493,016 | 8,994 | 8,622 | 43 | 58 | 482 |
| All other overlays | 3.9 MB | 900,990 | 9,912 | 52,777 | 222 | 360 | 940 |
| **Total** | **12.0 MB** | **2,773,310** | **33,406** | 209,380 | 2,145 | 642 | 2,220 |

- The decomp project counts 34,901 functions over 12.95 MB including NTGUI2EU.ELF [W];
  consistent with the above.
- Compilers [F]: `.comment` says `MW MIPS C Compiler (2.4.1.01)`; library strings say
  `GCC2096 SCE3020`. By prologue style (MW saves registers with `sq`, ee-gcc with `sd`),
  about 275–340 KB of the resident text is GCC-built library code, in three blocks:
  `0x100000–0x120000` (Sony libs), `0x150000–0x180000` (CRI), `0x1C0000` (C runtime).
  So roughly **13% of the resident ELF is library code; about 97% of all code is game code**.
- Libraries linked [F, version strings]: Sony libkernl, libgraph, libdma, libvu0, libipu,
  libpad, libmtap, libmc, libsdr, libcdvd, libscf, netcnfif, usbpspcm (all 3000–3030);
  CRI ADXT 9.44, ADXF 7.30, ADXPS2 2.60, CVFS, DTX, SJ, SVM and others (Feb 2005). zlib
  inflate is in the resident ELF. `https.ovl` has libhttps 3031 and DNAS (`dnas2no`).
- R5900 specifics [F]: 128-bit `lq/sq` everywhere (111,694; mostly register saves), 64-bit
  arithmetic is common (MW uses `daddu`-style moves), few real MMI ops (642, of which 318
  are in title.ovl, the MPEG colour conversion). Entry code clears registers with `padduw`.
- VU0 [F]: macro mode only: 2,145 COP2 operations plus 2,376 `lqc2/sqc2`. One `vcallmsr`
  in the whole game, so VU0 micro mode is practically unused.
- VU1 [F]: microcode sits in the resident ELF data at `0x3BD600–0x3C3500` (about 25 KB).
  I found 5 VIF `MPG` uploads (41, 33, 125, 197 and 1,968 instruction pairs, all to VU
  address 0) and one raw blob at `0x3BD600` with no VIF header. **About 5–8 programs,
  roughly 2,400–2,900 instruction pairs in total** [I: exact count needs a run]. None in
  overlays or in 0_TEXT.
- Self-modifying code [F/I]: none seen in game code. The only code writes are overlay
  loads (followed by FlushCache) and library use of `SetSyscall`. `https.ovl` has 175
  `cache` instructions and 66 syscalls of its own and jump targets outside any image; DNAS
  is known for self-decrypting code [I]. It is network-only and can be left out.
- Indirect jumps [F]: 2,220 `jr reg` and 1,609 `jalr` in total; low density. PS2Recomp did
  not resolve the jump tables of 740 resident functions statically and fell back to
  run-time dispatch (section 5).
- Threads/interrupts [F]: 16 `CreateThread` call sites, about 50 semaphores created, INTC
  and DMAC handlers installed. Mostly inside the Sony and CRI libraries.

## 4. Platform dependencies

- **IOP modules loaded** [F, strings next to `cdrom0:\IOP\`]: SIO2MAN, MTAPMAN, PADMAN,
  MCMAN, MCSERV, LIBSD, SDRDRV, CRI_ADXI (`thpri=39 sdinit=0 spucore=1`), USBD,
  USBKEYBD, CDVDSTM, AUDIO, and for network DEV9, AVETCP, DEVGLUE, AVEPPP, AVEDHCP, plus
  NETCNF, NETCNFIF, SMAP, BSDSOCKI, IOPINT, USBPSPCM (PSP link). The IOP is rebooted with
  `DNAS300.IMG`.
- **What the game needs from them** [I from the library set]: pads and multitap (libpad,
  libmtap), memory card (libmc), disc reads through CRI's file layer (ADXF/CVFS over
  libcdvd), streamed audio through CRI_ADXI on SPU2, sound effects through SDRDRV/libsd and
  Konami's own `AUDIO.IRX` (imports only libsd and kernel services [F]; its protocol is [?]).
- **Network** [I]: all network code is in separate overlays (netlib, lobby, connect, https,
  ime) and separate IRX files, about 18% of the code. It can be stubbed by never loading
  them; the menu entry would have to be disabled. Not verified by running.
- **GS** [F]: video mode table at `0x376350`, used by the display setup at `0x140590`
  (calls `sceGsResetGraph` at `0x100270`): entry 0 = NTSC, interlaced, **512×448**, field
  mode; entry 1 = PAL, interlaced, **512×512**, field mode. So the PAL build renders
  512×512 interlaced at 50 Hz. PCSX2's database lists no game fixes for any PES6 serial [W],
  which suggests no exotic GS or timing behaviour.
- **Movie** [F]: `PES6PAL.PSS` is an MPEG-2 program stream, 640×384, 25 fps, 5 Mbit/s, with
  a Sony `SShd` audio stream (48 kHz stereo; format field 1, which I read as PCM [I]). The
  NTSC file is 640×320 at 30 fps. Playback code is in `title.ovl` (string `[MPEG ERROR]%s`,
  MMI colour conversion) on top of libipu [F]; it is Sony's MPEG decoder on the IPU, not CRI
  Sofdec [I]. A port can skip the IPU and decode the file with FFmpeg.

## 5. Tooling landscape

### PS2Recomp (ran-j), tried locally

- [W] GPL-3.0, last push 2026-10-23, C++20/CMake. Recompiler plus runtime plus an IOP
  emulator that runs the original IRX modules. README calls it experimental and says VU and
  GS performance is "very bad". Stripped ELFs are fed through a function-map CSV (normally
  exported from Ghidra). **Overlays that share addresses are not supported upstream**
  (issue #438, an open RFC with a downstream prototype).
- [F] Cloned to `ext/PS2Recomp`, read the build files, built **only the recompiler** on
  this Mac (arm64, Ninja, 3 jobs; it fetches ELFIO, toml11, fmt, libdwarf, rabbitizer at
  pinned tags). Build was clean.
- [F] Ran it on the resident ELF with a heuristic function map (`tools/make_funcmap.py`,
  9,966 functions): finished in 2.5 s, **all 9,966 functions translated**, 156 MB of C++ in
  `work/ps2recomp-out/main_cpp/`. 32 "unhandled instruction" errors, all at `0x371180+`,
  where my heuristic mistook library data for code. 740 warnings for indirect jumps it could
  not resolve statically (handled by run-time fallback entries).
- **Not done:** the generated C++ was not compiled, the runtime was not built, nothing was
  executed. So "translates" is confirmed; "runs" is not.

### Other projects [W, authors' own claims, not tested]

| Project | Game | Claimed state | Notes |
|---|---|---|---|
| Korvonordico/shadow-of-rome-recompiled | Shadow of Rome | played to the credits (2026-11-16) | PS2Recomp fork + PCSX2 GS and microVU; Windows |
| Destinity13/TimeSplitters-2-… | TimeSplitters 2 | all story levels load | PS2Recomp fork + PCSX2 GS/SPU2; Windows/Linux |
| HenryKun55/celosia | Shadow of the Colossus | gameplay at 60 fps **on macOS Apple Silicon** | PS2Recomp + native Metal renderer; handles run-time loaded modules by dumping and relinking |
| z3xox/BT3-Recomp | DBZ Budokai Tenkaichi 3 | menus and fights | experimental paraLLEl-GS; macOS experimental |
| snuri00/ps2-web-recomp | GT4, God of War II | boots to races / combat | own toolchain, **MIT**, runs on macOS arm64 |

Many of these repos are weeks old and visibly AI-assisted; treat the status claims with
caution. No PS2 PES/Winning Eleven recomp was found.

### Building blocks and licences [W unless marked]

| Piece | Licence | Use |
|---|---|---|
| PCSX2 GS renderers, microVU, SPU2, IPU | GPL-3.0+ | proven as an embedded library in two ports above; PCSX2 has a Metal backend [I, from memory] |
| paraLLEl-GS | LGPL-3.0+ | standalone, Vulkan compute; MoltenVK/macOS support undocumented |
| Play! | BSD-style | HLE BIOS, IOP module HLE, GS handlers; builds on macOS |
| FFmpeg | LGPL-2.1+ | ADX, MPEG-2, PSS demux |
| vgmstream | ISC-style | ADX/AFS |
| CRI ADX sources recovered in 3s-decomp, recvx-decomp | project licences | for identifying ADX functions to hook |

For a private build the GPL is not a constraint. It only matters if the port is ever
published.

## 6. Existing knowledge, and the PC alternative

- **A decompilation of this exact build exists** [W + F]: `Subarasheese/pes6decomp`
  (created 2026-10-20, last commit 2026-11-19). Cloned to `ext/pes6decomp`. Its target
  hashes match our files [F: ELF SHA-1 `ea3bad52…`, OVER.AFS SHA-1 `14c351d2…`]. It claims
  11,235 of 34,901 functions matched but only 6% of code bytes; names are behavioural, not
  original. Its value for a recomp is the **per-image function inventories**
  (`config/overlays/*/functions.csv`), the overlay catalogue (agrees with mine) and
  identified SDK/CRI functions. Licence is unclear (GPL-2.0 and MIT texts, no single
  statement).
- **Symbol donors** [W]: Winning Eleven 6 (SLPM-62217, SLPM-62268) shipped with symbols and
  the same Metrowerks overlay scheme with the same overlay names. Useful for naming engine
  functions; four years older, so only partly applicable.
- **PCSX2 patches** [W]: widescreen patch for SLES-54203 (CRC 7D2AF924) touches `0x397920`
  and `0x12A53C`.
- **PC PES6** [W]: generally described as a conversion of the PS2 code base; the decomp
  project reports matching PS2/PC functions with identical struct offsets. Modding scene is
  alive (Kitserver, yearly patches, `juce/fiveserver` for online play, widescreen patchers).
  No Apple Silicon compatibility report was found; a Mac launcher project (`cancha`) exists
  but was not examined.

**Honest comparison.**

| | PC version under Wine/CrossOver | PS2 recomp |
|---|---|---|
| Time to playing | hours to days (if it runs; unverified on Apple Silicon) | months |
| Mods | the whole PES6 scene, HD kits, current-season patches | only what you build; PS2 asset formats |
| Online | community servers exist | none (stubbed) |
| Native, hackable code | no (x86 binary under translation) | yes: C++ per function, any platform |
| Risk | low | high |

The recomp gains a native, modifiable PS2 build and the experience of doing it. For
playing and modding alone it loses on every other line.

## 7. Staged plan

| Stage | Goal | Main work | Rough effort |
|---|---|---|---|
| 0 | Inputs ready | Function maps for all 27 images from pes6decomp inventories or Ghidra; fix data-in-text ranges; bind Sony/CRI library entry points | days |
| 1 | Multi-image recompile | Recompile resident ELF + 21 offline overlays into one binary with function tables keyed by (image, address); hook `0x1FCEE0` to switch a slot's active image; resolve cross-overlay `jal`s through the slot table | 1–2 weeks |
| 2 | Boot to logos and title | Kernel HLE (threads, semaphores, INTC/DMAC, vsync), file layer (serve AFS reads from the ISO), GS backend showing 2D, pad input; movie via FFmpeg or skipped | 2–4 weeks |
| 3 | Menus | select/enter/formation overlays, fonts and textures correct, memory card as host files, ADX music | 2–4 weeks |
| 4 | Exhibition match | game.ovl, VU1 programs (interpreter first), 3D correctness, SFX and commentary, timing at 50 Hz | 1–3 months |
| 5 | Other modes and polish | Master League, cups, edit, training, replays, performance, widescreen/hi-res | open-ended |

Orders of magnitude, assuming the same agent-assisted way of working as the previous
recomps: **weeks to menus, a few months to a playable match, and more to something
finished**. This is clearly bigger than an N64 title: about 12 MB of code against 1–2 MB,
and a much harder graphics chip.

## 8. Risks, ranked

1. **Overlays sharing addresses.** 26 code images in 10 slots. Upstream tooling assumes one
   image. The game side is clean (one loader, no relocation), so this is engineering, not
   research, but everything else depends on it.
2. **GS on macOS.** Correct and fast rendering of an interlaced 512×512 field-mode game.
   Choices: embed PCSX2's GS (proven by others, GPL), paraLLEl-GS over MoltenVK (unproven on
   Mac), or a native renderer (most work).
3. **Runtime maturity.** PS2Recomp's own README says partial and slow; the success stories
   are other people's claims on forks. Expect to debug the runtime, not just configure it.
4. **VU1.** A handful of programs, about 2,400–2,900 instruction pairs. An interpreter is
   enough to start; speed may need a translator later.
5. **Audio.** CRI ADX on the EE with its IOP half, plus Konami's AUDIO.IRX. Either run the
   original IRX modules in an IOP emulator (what ps2xIOP does) or hook the ADX API by
   address.
6. **Scale.** 2.8 M instructions gives roughly 700 MB of generated C++ [I, extrapolated from
   156 MB for the resident ELF]. Long builds, especially on this machine while it is busy.
7. **Float behaviour.** Ball physics and AI use about 210,000 FPU operations; PS2 float
   rules differ from IEEE. Wrong handling changes gameplay subtly.
8. **Unknown data formats** (the 1,145 non-zlib entries). Irrelevant for a recomp that runs
   the original code on the original data; relevant only for modding.

## 9. What an emulator + debugger session would add

Not done (no BIOS; per instructions). With PCSX2 and its debugger one could get: the real
overlay load order per screen; GS dumps of title, menu and match for testing a renderer
offline; the exact VU1 programs and their upload addresses; save states to diff the recomp's
memory against a reference; traces of SIF RPC calls to see what each IRX is asked to do; and
confirmation that the image boots at all.

## 10. Not determined

- Run-time overlay order and co-residency (static call sites only).
- Exact number of VU1 programs; whether any are built at run time.
- AUDIO.IRX protocol; PSS audio format beyond the header.
- Content and encoding of the 1,145 non-zlib 0_TEXT entries; mapping of 0_TEXT indices to
  asset types.
- Whether PS2Recomp's generated code compiles and its runtime builds on macOS arm64.
- Whether PC PES6 runs on Apple Silicon.
- Whether this ISO matches the Redump image (MD5 `e29479572deaf9e96c63da6db1a7d66e`, not
  compared). The folder's `readme.html` shows the image came from a download site, not a
  local dump; the ELF and OVER.AFS do match the decomp project's reference hashes.

## Files

- `tools/afs.py`: AFS lister/extractor, works on a member inside the ISO.
- `tools/konami.py`, `tools/survey_text_afs.py`: data wrapper and content survey.
- `tools/extract_overlays.py`, `tools/module_table.py`: overlays and the joined table.
- `tools/mips_stats.py`, `tools/scan_vu.py`: code census and VU microcode finder.
- `tools/make_funcmap.py`: heuristic function map in PS2Recomp's CSV format.
- `tools/dis.sh`: print a slice of the disassembly.
- `work/overlays/`: 37 extracted overlays, `modules.tsv`, `module_table.md`.
- `work/dis/main.dis`, `work/code_census.json`, `work/lists/*.csv`, `work/main_strings.txt`.
- `work/ps2recomp-build/` (recompiler binary), `work/ps2recomp-out/` (config, log, C++).
- `ext/PS2Recomp`, `ext/pes6decomp`: shallow clones, read-only use.
