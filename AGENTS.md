# Rules for coding agents (Codex, Claude sub-agents)

PES6 PS2 static recompilation to a native macOS port. The project lead is the user; Claude coordinates the
work and hands tasks to agents with a brief. Read the brief first, then this file, then the docs it points to.

## Where things are

- `docs/PORT_STATUS.md` (state, where the time goes, next jobs) and `docs/NATIVE_ROADMAP.md`: start here.
- `docs/SWITCHES.md` + `tools/switches.tsv`: every environment switch. A new switch goes in both.
- `docs/REWRITE.md`, `docs/GAME_*.md`: the game's own code as we understand it (phase 4 rewrites).
- `docs/GS_OFF.md`, `docs/IOP_AUDIO.md`, `docs/GAME_MOVIES.md`: renderer, audio, movies.
- `recomp/runtime/pes6_*.cpp`: our overrides of the game. `recomp/game/`: rewritten game functions.
- `ext/`: upstream PS2Recomp (local changes are carried by `recomp/patches/ps2recomp-local.patch`).

## Hard rules

1. **Git**: commit only if the brief says so, on branch `wip`, only the files you changed. **Never push.**
   Another agent may have uncommitted work in the tree: never `git add -A`, `git stash`, `git checkout -- .`,
   `git reset --hard` or `git clean`.
2. **Never commit or publish game data**: `disc/`, `elf/`, `work/`, `ext/` contents, `bios/`, `mc0/`, `mc1/`,
   dumps, screenshots of the game.
3. **Do not touch** `~/Library/Application Support/PES6 Recomp/settings.txt`, the user's memory card
   `work/boot/mc0` (copy it if a run needs a card), the installed app `PES 6.app`, or macOS settings.
4. **Runs are headless**: no windows, no audio to the speakers. Max 3 emulator processes at once. Every run has a
   timeout and kills its whole process group; leave no orphans.
5. **Never run anything while the user plays**: if `ps aux | grep '[M]acOS/pes6-game'` shows the app, stop and report.
6. **Waiting on a process**: use `while kill -0 $PID 2>/dev/null; do sleep 2; done`. Never `pgrep -f X` / `until !
   pgrep -f X`: the pattern matches the waiting shell itself and loops forever.
7. **Disk**: check `df -h ~` before any build or run; below 4 GB free, stop and report. Delete only the files you
   created, never anything else.
8. **The app binary**: never rebuild `PES 6.app` unless the brief says so. If it does: copy the old
   `Contents/MacOS/pes6-game` to `work/app-backups/` (keep the last 3) and run a control match first.

## Verifying a change

- `tools/port_check.sh <profile>` runs a deterministic match and compares with the reference: it must say
  **IDENTICO** for every profile your change can touch (profiles: base, user, wide, hud, menus, menushd, native,
  replay, patch, audio, noraster, gsoff). It waits on `work/portcheck-rewrite/.lock`; do not remove that lock.
- Rewrites of game functions: `tools/rewrite_check.sh` (differential verify against the recompiled code).
- New behaviour goes behind an opt-in switch unless the brief says otherwise; the default path must stay IDENTICO.

## Reporting

End with a short report: what you changed (files), what you ran and the exact results (IDENTICO/DIVERSO, numbers),
what is open or unsure. Facts measured vs. inferred must be marked as such. Write docs in English, compact.
