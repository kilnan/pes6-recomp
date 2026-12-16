# pes6-recomp

A static recompilation of **Pro Evolution Soccer 6 for PlayStation 2 (Europe, SLES-54203)** into a native Mac
program. The game's MIPS code is translated to C++ ahead of time and compiled for Apple silicon; the PS2 hardware
around it (graphics synthesizer, vector units, sound chip, I/O processor) is provided by the
[PS2Recomp](https://github.com/ran-j/PS2Recomp) runtime with our patches. It is not an emulator of the main CPU.

Status: **playable** on Apple silicon Macs: menus, exhibition matches and training at full PAL speed, with sound and a
gamepad or the keyboard. Offline only. See "What works" below and `docs/PHASE2_STATUS.md` for the details.

**This repository contains no game data and no generated code.** Everything derived from the disc is made on your
own Mac from your own disc image, and stays there.

Italiano: [docs/PLAY_IT.md](docs/PLAY_IT.md).

## Play it

You need:
- a Mac with Apple silicon (M1 or newer); tested on macOS 27;
- **your own copy of the European PAL disc of Pro Evolution Soccer 6 (SLES-54203)**, as an `.iso` image made from
  your disc. Other releases (USA *Winning Eleven: Pro Evolution Soccer 2007*, Japanese *Winning Eleven 10*, other
  PAL versions) do not work: the recompilation is made for this disc's exact code. Do not download the game;
- the Xcode Command Line Tools (`xcode-select --install`) and CMake and Ninja (with [Homebrew](https://brew.sh):
  `brew install cmake ninja`);
- internet access for the first build (it downloads PS2Recomp and its libraries from GitHub, never game data),
  about 2.5 GB of free disk space and about 40-60 minutes.

Then:
1. Download this repository (`git clone https://github.com/kilnan/pes6-recomp`, or "Code > Download ZIP").
2. Double-click **`Build PES6.command`** (if macOS refuses to open it: right-click > Open). It checks the tools and
   says how to install anything missing (it installs nothing itself), asks for your disc image, checks that it is
   the right disc (serial and SHA-1 of the game code), builds, and makes **`PES 6.app`** in the same folder.
   Stopped half-way? Run it again: it continues from the step it was on.
   From a terminal: `"./Build PES6.command" --iso <your.iso>` (`--help` for the options).
3. Double-click `PES 6.app` (you can move it to Applications). Close the window to quit.

The app contains the game recompiled from your disc and a copy of your disc image (an APFS clone: no extra space on
the same disk). It is for your own use: do not share it.

Where things are:
- saves (the memory card): `~/Library/Application Support/PES6 Recomp/mc0/`
- settings (volume, pad, renderer): `~/Library/Application Support/PES6 Recomp/settings.txt` (made on the first start,
  with explanations; the settings panel below updates it)
- log: `~/Library/Logs/PES6 Recomp/play.log` (the run before: `play.previous.log`)

Settings panel: before the game, `PES 6.app` shows a small window with the main settings and a short explanation of
each: internal resolution (`PS2X_GS_SCALE` 1/2/3; 2 is the most an M3 keeps up with in a match), picture filter
(`PS2X_PRESENT_FILTER`: automatic, nearest, sharp, bilinear, bicubic; F1 in game), anti-aliasing (`PS2X_AA` off/fxaa;
F2 in game), deinterlacing (`PS2X_DEINTERLACE`), match frame rate (`PES6_FRAME_INTERVAL_MAX=1` = 50/60, experimental),
`PS2X_VU1_THREAD`, sound (`PS2X_AUDIO`, `PS2X_AUDIO_VOLUME`), keyboard (`PS2X_PAD_KEYBOARD`) and `PS2X_MULTITAP`.
Italian or English, following the system (`PES6_LANG=it|en` fixes it). **Play** writes the choices to
`settings.txt` and starts the game. **Quit** leaves that file alone. With **Remember and don't ask again** the game
starts directly next time. Hold **Option** at startup or run `open "PES 6.app" --args --config` to reopen the panel.

Both apps share presets in `~/Library/Application Support/PES6 Recomp/presets/<name>.txt`. **Save as preset…**
saves the current options. Choosing a preset replaces all `PS2X_*` and `PES6_*` options, including paths and other
settings without controls. **Play** remembers the preset and any further edits. Use the reload arrow to undo
those edits or save under the same name to update the preset. **Profile** follows the current app's defaults
(50 Hz in standard, 60 Hz in Turbo). The **Turbo profile** section lets you override individual optimizations.

From the repository: `recomp/play.sh --config` opens the same panel and saves to `work/settings.txt` (compiled on first
use into `work/config-panel/`); `recomp/play.sh` applies `work/settings.txt` without asking, `--no-config` ignores it.
Variables set in the terminal always win over the file. The panel is `recomp/app/config_panel.swift` (SwiftUI, built
with `swiftc` from the Command Line Tools); its list of settings is the `catalogue` at the top of that file.
Full screen is not a setting: use the window's green button.

Controls:

| PS2 pad | Keyboard | Gamepad |
|---|---|---|
| D-pad | arrow keys | D-pad |
| Left stick | - | left stick |
| Cross / Circle / Square / Triangle | Z / X / A / S | south / east / west / north button |
| L1 / R1 | Q / W | left / right shoulder |
| L2 / R2 | 1 / 3 | left / right trigger |
| Start | Enter | menu button |
| Select | Right Shift | view/back button |

**Several players (up to 8):** every connected gamepad (also one plugged in while the game runs) becomes the next free controller in PES6's order: 1 = port 1, 2 = port 2, 3-5 and 6-8 = the (emulated) multitaps on ports 1 and 2; a pad that is reconnected gets its number back, and `play.log` says which pad is which (`[pad] controller N ...`). The keyboard drives controller 1 too; `PS2X_PAD_KEYBOARD=2` (in settings.txt) makes it controller 2 of its own. In the game each player moves their pad icon to a side on the Player Settings screen; in Master League all on the left = all on your team (tested with 8 controllers). Tested with scripted pads, not yet with several real ones.

The gamepad is the first one macOS sees (pad support was developed with an MFi pad, a SteelSeries Nimbus). If buttons are wrong, `recomp/pad_calibrate.sh`
writes a mapping for your pad; copy the file it writes to `~/Library/Application Support/PES6 Recomp/gamepad_mappings.txt`.

### What works and what does not

Works (tested): boot, menus, an exhibition match from team choice through the entrance to the match, training after
it, at full PAL speed (50 Hz, 25 game frames per second in a match, as on the console); saving and loading the option
file on the memory card; sound (music, effects, crowd; the commentary clips are decoded and mixed but were not
listened to one by one).

Known limits:
- **Offline only**: the network modes are left out.
- The intro movies are skipped (`PES6_PLAY_MOVIES=1` in settings.txt to try them).
- Native PS2 resolution, 4:3, interlaced output shown line-doubled; no upscaling yet.
- Faint one-pixel lines over the pitch in some camera shots.
- Spikes on players' faces and arms: fixed on 24 November (session 38); an app built from an older version shows
  them, so update and build again.
- Sound: very loud moments (goals) can clip; the SPU2 emulation uses a simpler interpolation than the console.
  If the Mac is too busy to keep the game at full speed, the sound gets short gaps.
- Master League and other long modes have not been played through in testing; they run the same code as the
  rest, but expect surprises.
- Only Apple silicon Macs. No Windows or Linux app yet.

Problems: look at the log first; bug reports are welcome as GitHub issues (never attach game files or your app).

## How it was made and how it is verified

This project was written with Claude (Anthropic's AI model, through Claude Code) under the direction of the
author, who chose the goals, ran and played the builds and decided what to keep. The AI wrote most of the code,
the analysis and the notes. That is why the verification below matters: it does not rely on anyone's word that a
change is right.

- **Bit-for-bit checks.** The fast paths are compared, in the same run, against slower reference implementations:
  - the GPU renderer (Metal) against the CPU renderer: `PS2X_GS_VERIFY` compares every snapshot of the PS2's video
    memory; 902 snapshots from boot through menus, entrance, match and training with 0 pixels and 0 bytes different;
  - the fast VU1 executor (and the VU1 code compiled ahead of time) against the reference interpreter:
    `PS2X_VU1_VERIFY=1` runs every vector-unit program on both and compares registers, flags, pipelines, cycle
    counts, VU memory and every packet sent to the GS; 0 mismatches over millions of programs (VU0 too, since
    session 38);
  - the sound: the music stream the game sends to the emulated sound chip matches an independent decode of the same
    track (correlation 0.99999).
- **Facts and guesses are kept apart.** The notes mark each claim as found [F] (seen in code, logs or measurements),
  inferred [I] or unknown [?].
- **The session diary**, with every change, measurement, dead end and open question, is in
  `docs/PHASE2_STATUS.md` (newest first); feasibility and design in `docs/PHASE0_REPORT.md`,
  `docs/PHASE1_REPORT.md`, `docs/DESIGN_OVERLAYS.md`, the GPU renderer in `docs/GS_METAL.md`, the plans in
  `docs/TODO.md`.
- Limits of this: the checks prove that the fast paths equal the reference ones, not that the reference emulation
  equals a real PS2. Where the two could differ, the notes say so; comparisons with PCSX2 were made for some
  questions, not for everything.

## Layout

| Path | Committed | Content |
|---|---|---|
| `docs/` | yes | `PHASE0_REPORT.md` (feasibility), `DESIGN_OVERLAYS.md`, `PHASE1_REPORT.md`, `PHASE2_STATUS.md`, `GS_METAL.md` (GS on the GPU) |
| `tools/` | yes | analysis scripts: AFS, overlays, code census, function maps |
| `recomp/tools/` | yes | per-image recompilation and post-processing |
| `recomp/runtime/` | yes | multi-image dispatch, loader hook, ISO file lookup, game overrides |
| `recomp/harness/` | yes | headless test program, SDK binding lists, subset seeds |
| `recomp/patches/` | yes | our changes to PS2Recomp, as patches (local, audio) |
| `recomp/app/` | yes | the app builder (`build_app.py`, run by `Build PES6.command`), the app's launcher, the settings panel (`config_panel.swift`), the icon drawing |
| `disc/` | no | your disc image (`*.iso`) |
| `bios/` | no | your console BIOS dump, only for PCSX2 reference runs |
| `elf/` | no | `SLES_542.03` copied from the disc |
| `work/` | no | extracted files, function maps, generated C++, builds, logs (`work/app-build/`: the app builder's state and logs) |
| `PES 6.app` | no | the app the builder makes |
| `ext/` | no | third-party checkouts: PS2Recomp, pes6decomp |

## Regenerate everything (developers)

Requirements: macOS or Linux, Python 3, CMake, Ninja, a C++20 compiler, `bsdtar`, git.
Put your own disc image in `disc/`, then:

```sh
recomp/setup.sh
work/harness-build/pes6_headless --selftest work/boot/SLES_542.03 work/overlays
recomp/run_headless.sh work/runs/boot.log 10
```

`setup.sh` extracts the small disc files, clones the two third-party projects at pinned revisions, builds
the stock recompiler and the patched runtime, writes function maps for the 27 code images, recompiles
them to C++ and builds the headless harness with all 22 offline images (about 9 minutes at 3 jobs). It can be
re-run.

Frames: `PS2X_HEADLESS_FRAME_DIR=<dir> recomp/run_headless.sh <log> <seconds>` writes a PNG every 50 vblanks.
Every `PS2X_*`/`PES6_*` switch, with its purpose, default and status, is in `docs/SWITCHES.md` (generated from
`tools/switches.tsv` by `tools/env_switches.py --write-doc`).

### Did a change alter the game? `tools/port_check.sh`

```
tools/port_check.sh ref      # once, with the build you trust: saves the reference in work/portcheck/ref/
tools/port_check.sh          # after a change (and a build): prints IDENTICO, or DIVERSO with the first difference
tools/port_check.sh check user replay   # only some profiles; `list` describes them
```

About 6 minutes, headless and silent. Deterministic runs (`PS2X_DETERMINISTIC=1`) of `work/harness-build/pes6_headless`
from boot to 20 s into a match with a fixed pad script, on a private copy of a memory card:
- `base`: no options; hashes of EE/scratchpad/IOP/VU state every 50 vblanks (`PS2X_STATE_HASH_EVERY`) and the scene
  changes;
- `user`: the options of the settings panel (native layer on the GPU, our renderer and its target, 16:9, in-between
  frames, x2); the same hashes plus 4 pictures of our target and 4 of the GS target. Not the load turbo: it reacts to
  wall time;
- `native`: native layer on the host with `PES6_NATIVE_OUTHASH` (one hash per model part) and a locked pad (`PES6_LOCK`);
- `replay`: the recorded GS trace `work/native/runs/heavy.trace.gz` through `gs_replay` (fast renderer), one hash per
  picture;
- `patch`: `recomp/patches/regen_local_patch.sh --check` and `tools/env_switches.py --check`.

Exit code 0 = identical, 1 = different, 2 = could not run (less than 4 GB free, the app is running, no reference).
A new reference is needed only when a change is meant to alter the game's behaviour.

## Third-party code and licences

- **PS2Recomp** (ran-j), GPL-3.0: recompiler and runtime. Cloned into `ext/`, patched by
  `recomp/patches/ps2recomp-local.patch`. A binary linked with it is GPL-3.0 if distributed.
- **pes6decomp** (Subarasheese), licence unclear: only its function-address inventories and symbol
  addresses are read, as local input when generating maps and bindings. None of it is copied here.
- The game, its code and its data belong to their owners. Use your own copy.

This repository's own code is released under GPL-3.0 (see `LICENSE`), the licence of the PS2Recomp
code it patches and links with.
