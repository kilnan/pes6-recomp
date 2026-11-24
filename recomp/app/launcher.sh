#!/bin/sh
# PES 6.app launcher, copied into the app as Contents/MacOS/PES6 by recomp/app/build_app.py.
# The same settings as recomp/play.sh: window, gamepad or keyboard, PAL 50 Hz, real-time pacing, GS on the GPU (Metal),
# VU1 microcode compiled ahead of time when the app has it, sound.
#   memory card:  ~/Library/Application Support/PES6 Recomp/mc0/
#   settings:     ~/Library/Application Support/PES6 Recomp/settings.txt (NAME=value lines, PS2X_* and PES6_* only)
#   log:          ~/Library/Logs/PES6 Recomp/play.log (the run before: play.previous.log)
# Variables already set in the environment (when started from a terminal) win over settings.txt and the defaults.
APP="$(cd "$(dirname "$0")/../.." && pwd)"
RES="$APP/Contents/Resources"
SUP="$HOME/Library/Application Support/PES6 Recomp"
LOGS="$HOME/Library/Logs/PES6 Recomp"
mkdir -p "$SUP/mc0" "$LOGS" || exit 1

alert() {
    osascript -e 'on run argv' -e 'display alert "PES 6" message (item 1 of argv) as critical' -e 'end run' "$1" >/dev/null 2>&1
}

ISO="$RES/game/disc.iso"
[ -f "$ISO" ] || ISO="$(cat "$RES/game/iso-path.txt" 2>/dev/null)"
if [ ! -f "$ISO" ]; then
    alert "The disc image this app was built with is not there any more: ${ISO:-unknown}. Put it back, or build the app again with the 'Build PES6' tool."
    exit 1
fi

if [ ! -f "$SUP/settings.txt" ]; then
    cat > "$SUP/settings.txt" <<'EOF'
# PES 6 settings: one NAME=value per line, no quotes; remove the "# " in front of a line to use it.
# Volume, 0 to 1:
# PS2X_AUDIO_VOLUME=0.7
# No sound at all:
# PS2X_AUDIO=0
# Stick dead zone (default 0.12):
# PS2X_PAD_DEADZONE=0.15
# Read the pad through Apple's GameController framework instead of GLFW:
# PS2X_PAD_SOURCE=gc
# Software renderer instead of Metal (slower):
# PS2X_GS_BACKEND=soft
# Play the intro movies:
# PES6_PLAY_MOVIES=1
EOF
fi
# settings.txt: only PS2X_*/PES6_* names, never evaluated as shell code; the environment wins
while IFS= read -r line || [ -n "$line" ]; do
    case "$line" in
    PS2X_*=* | PES6_*=*)
        k="${line%%=*}"; v="${line#*=}"
        case "$k" in *[!A-Z0-9_]*) continue ;; esac
        eval "[ -n \"\${$k+set}\" ]" || export "$k=$v"
        ;;
    esac
done < "$SUP/settings.txt"

export PES6_WINDOWED=1
export PS2X_VBLANK_HZ="${PS2X_VBLANK_HZ:-50}"
export PS2X_REALTIME="${PS2X_REALTIME-1}"
export PS2X_MC_ROOT="${PS2X_MC_ROOT:-$SUP/mc0}"
export PS2X_GS_BACKEND="${PS2X_GS_BACKEND-metal}"
export PS2X_GS_THREAD="${PS2X_GS_THREAD-1}"
export PS2X_GS_BANDS="${PS2X_GS_BANDS:-3}"
[ -z "${PS2X_VU1_AOT+set}" ] && [ -f "$APP/Contents/Frameworks/vu1_aot.dylib" ] && export PS2X_VU1_AOT="$APP/Contents/Frameworks/vu1_aot.dylib"
export PS2X_KEYMAP="${PS2X_KEYMAP:-pes}"
export PS2X_ASPECT_43="${PS2X_ASPECT_43-1}"
if [ -z "${PS2X_GAMEPAD_MAPPINGS+set}" ]; then
    if [ -f "$SUP/gamepad_mappings.txt" ]; then export PS2X_GAMEPAD_MAPPINGS="$SUP/gamepad_mappings.txt"
    elif [ -f "$RES/gamepad_mappings.txt" ]; then export PS2X_GAMEPAD_MAPPINGS="$RES/gamepad_mappings.txt"; fi
fi

[ -f "$LOGS/play.log" ] && mv -f "$LOGS/play.log" "$LOGS/play.previous.log"
cd "$SUP" || exit 1
exec "$APP/Contents/MacOS/pes6-game" "$RES/game/SLES_542.03" "$ISO" 0 "$RES/game/disc" > "$LOGS/play.log" 2>&1
