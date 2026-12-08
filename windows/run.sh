#!/bin/bash
# Windows: prepare the disc files and run the harness (Git Bash).
# usage: run.sh prep <disc.iso>          extract SYSTEM.CNF ROMLIST.DIR OVER.AFS IOP SLES_542.03, make work/boot ELF
#        run.sh run <name> <secs> [VAR=value ...]   headless run, log in work/win/runs/<name>/log.txt
#        run.sh window [VAR=value ...]   PES6_WINDOWED=1, software renderer
set -e
ROOT=/c/pes6
W=$ROOT/work/win
EXE=$W/harness-build/pes6_headless.exe
iso() { ls "$ROOT"/disc/*.iso | head -1; }

prep() {
    mkdir -p "$ROOT/disc" "$ROOT/work/disc" "$ROOT/work/boot" "$ROOT/mc0"
    [ -n "$1" ] && [ ! -f "$ROOT/disc/$(basename "$1")" ] && cp "$1" "$ROOT/disc/"
    local I; I="$(iso)"
    [ -f "$ROOT/work/disc/OVER.AFS" ] || ( cd "$ROOT/work/disc" && /c/Windows/System32/tar.exe -xf "$(cygpath -w "$I")" SYSTEM.CNF ROMLIST.DIR OVER.AFS IOP SLES_542.03 )
    python -I "$ROOT/recomp/tools/mk_boot_elf.py" "$ROOT/work/disc/SLES_542.03" "$ROOT/work/boot/SLES_542.03"
    ls -la "$ROOT/work/disc" "$ROOT/work/boot"
}

run() {
    local NAME="$1" SECS="$2"; shift 2
    local OUT="$W/runs/$NAME"
    rm -rf "$OUT"; mkdir -p "$OUT/mc0" "$OUT/frames"; cp -R "$ROOT/mc0/." "$OUT/mc0/" 2>/dev/null || true
    cd "$OUT"
    env PS2X_VBLANK_HZ=50 PS2X_MC_ROOT="$(cygpath -w "$OUT/mc0")" PS2X_REALTIME=1 PS2X_GS_BACKEND=soft PS2X_AUDIO=0 "$@" \
        timeout $((SECS + 60)) "$EXE" "$(cygpath -w "$ROOT/work/boot/SLES_542.03")" "$(cygpath -w "$(iso)")" "$SECS" \
        "$(cygpath -w "$ROOT/work/disc")" > "$OUT/log.txt" 2>&1 || echo "exit code $?"
    echo "$NAME: $(wc -l < "$OUT/log.txt") lines, last vblank: $(grep -a -o 'vblank [0-9]*' "$OUT/log.txt" | tail -1)"
}

window() {
    mkdir -p "$ROOT/mc0"
    cd "$W"
    env PES6_WINDOWED=1 PS2X_VBLANK_HZ=50 PS2X_MC_ROOT="$(cygpath -w "$ROOT/mc0")" PS2X_REALTIME=1 PS2X_GS_BACKEND=soft "$@" \
        "$EXE" "$(cygpath -w "$ROOT/work/boot/SLES_542.03")" "$(cygpath -w "$(iso)")" 0 "$(cygpath -w "$ROOT/work/disc")"
}

case "$1" in
prep) shift; prep "$@" ;; run) shift; run "$@" ;; window) shift; window "$@" ;;
*) echo "usage: $0 prep <iso> | run <name> <secs> [env] | window [env]"; exit 1 ;;
esac
