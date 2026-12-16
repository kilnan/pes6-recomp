#!/bin/sh
# PES 6.app launcher, copied into the app as Contents/MacOS/PES6 by recomp/app/build_app.py.
# The same settings as recomp/play.sh: window, gamepad or keyboard, game-selected video rate, real-time pacing, GS on the GPU (Metal),
# VU1 microcode compiled ahead of time when the app has it, sound.
#   memory card:  ~/Library/Application Support/PES6 Recomp/mc0/
#   settings:     ~/Library/Application Support/PES6 Recomp/settings.txt (NAME=value lines, PS2X_* and PES6_* only)
#   log:          ~/Library/Logs/PES6 Recomp/play.log (the run before: play.previous.log)
# Terminal variables win over settings.txt, then the optional bundle profile, then the defaults below.
# Settings panel (Contents/MacOS/pes6-config, from recomp/app/config_panel.swift): shown before the game, writes its
# choices into settings.txt. Not shown when settings.txt says PES6_CONFIG_PANEL=0 ("don't ask again"); hold Option
# while the app starts, or run  open "PES 6.app" --args --config,  to show it again. --no-config skips it.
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
# Initial video mode (50, 60 or auto). The game's own dialog can change it:
# PES6_HZ=auto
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
PANEL="$APP/Contents/MacOS/pes6-config"
PROFILE="$RES/profile.txt"
if [ -x "$PANEL" ] && [ "$1" != --no-config ]; then
    if [ "$1" = --config ]; then set -- --force; else set --; fi
    if [ -f "$PROFILE" ]; then set -- "$@" --profile "$PROFILE"; fi
    "$PANEL" --settings "$SUP/settings.txt" "$@"
    case $? in
    0) ;;
    1) exit 0 ;;                                   # Quit in the panel: no game
    *) echo "settings panel failed; starting with settings.txt as it is" >&2 ;;
    esac
fi
# Only expand a validated variable name. Values are always literal.
load_defaults() {
    while IFS= read -r line || [ -n "$line" ]; do
        case "$line" in
        PS2X_?*=* | PES6_?*=*)
            k="${line%%=*}"; v="${line#*=}"
            case "$k" in PS2X_|PES6_|*[!A-Z0-9_]*) continue ;; esac
            eval "[ -n \"\${$k+set}\" ]" || export "$k=$v"
            ;;
        esac
    done < "$1"
}
load_defaults "$SUP/settings.txt"
if [ -f "$PROFILE" ]; then load_defaults "$PROFILE"; fi

export PES6_WINDOWED=1
# A bundle can supply a fallback without overriding the shared settings file.
export PES6_HZ="${PES6_HZ:-${PES6_HZ_DEFAULT:-50}}"
export PS2X_VBLANK_HZ="${PS2X_VBLANK_HZ:-auto}"
export PS2X_REALTIME="${PS2X_REALTIME-1}"
export PS2X_MC_ROOT="${PS2X_MC_ROOT:-$SUP/mc0}"
export PS2X_GS_BACKEND="${PS2X_GS_BACKEND-metal}"
export PS2X_GS_THREAD="${PS2X_GS_THREAD-1}"
export PS2X_GS_BANDS="${PS2X_GS_BANDS:-3}"
[ -z "${PS2X_VU1_AOT+set}" ] && [ -f "$APP/Contents/Frameworks/vu1_aot.dylib" ] && export PS2X_VU1_AOT="$APP/Contents/Frameworks/vu1_aot.dylib"
# the IOP's sound modules compiled ahead of time (docs/IOP_AUDIO.md §11); PES6_IOP_AUDIO_AOT=0 in settings.txt = interpreted
[ -z "${PES6_IOP_AUDIO_AOT+set}" ] && [ -f "$APP/Contents/Frameworks/iop_aot.dylib" ] && export PES6_IOP_AUDIO_AOT="$APP/Contents/Frameworks/iop_aot.dylib"
# defaults since session 47, as recomp/play.sh: VU1 thread, VU1 fast mode, fast renderer (settings turn each one off)
export PS2X_VU1_THREAD="${PS2X_VU1_THREAD-1}" PS2X_VU1_MODE="${PS2X_VU1_MODE-fast}" PES6_GS_RENDERER="${PES6_GS_RENDERER-fast}"
# native rendering (docs/NATIVE_PORT.md), as recomp/play.sh: on by default, PES6_NATIVE=off turns it off
export PES6_NATIVE="${PES6_NATIVE-all}"
# in-between frames (docs/NATIVE_PORT.md 2.19): need the GPU transform of every model and direct GPU drawing
if [ "${PES6_INTERP:-}" = 1 ]; then export PES6_NATIVE_SKIN="${PES6_NATIVE_SKIN:-all}" PES6_NATIVE_GPU=all; fi
# our renderer (docs/NATIVE_PORT.md 3.1): the players' parts transformed on the GPU, drawn directly
case "${PES6_RENDERER:-}" in own*) export PES6_NATIVE_SKIN="${PES6_NATIVE_SKIN:-all}" PES6_NATIVE_GPU=all ;; esac
export PS2X_KEYMAP="${PS2X_KEYMAP:-pes}"
export PS2X_ASPECT_43="${PS2X_ASPECT_43-1}"
# neural upscaler (PS2X_PRESENT_FILTER=neural): models copied into the app by build_app.py when work/neural/coreml_r3b
# had them; PES6_NEURAL_SIZE=small|medium|large picks the x2 model (as recomp/play.sh); missing = bilinear
case "${PES6_NEURAL_SIZE:-medium}" in
small) NN_X2=x2_s16x4 ;;
large) NN_X2=x2_xl64x10 ;;
*) NN_X2=x2_m32x6 ;;
esac
[ -z "${PS2X_NEURAL_MODEL+set}" ] && [ -d "$RES/neural/${NN_X2}_512x512.mlmodelc" ] && export PS2X_NEURAL_MODEL="$RES/neural/${NN_X2}_512x512.mlmodelc"
[ -z "${PS2X_NEURAL4_MODEL+set}" ] && [ -d "$RES/neural/x4_m32x6_512x512.mlmodelc" ] && export PS2X_NEURAL4_MODEL="$RES/neural/x4_m32x6_512x512.mlmodelc"
if [ -z "${PS2X_GAMEPAD_MAPPINGS+set}" ]; then
    if [ -f "$SUP/gamepad_mappings.txt" ]; then export PS2X_GAMEPAD_MAPPINGS="$SUP/gamepad_mappings.txt"
    elif [ -f "$RES/gamepad_mappings.txt" ]; then export PS2X_GAMEPAD_MAPPINGS="$RES/gamepad_mappings.txt"; fi
fi

[ -f "$LOGS/play.log" ] && mv -f "$LOGS/play.log" "$LOGS/play.previous.log"
cd "$SUP" || exit 1
exec "$APP/Contents/MacOS/pes6-game" "$RES/game/SLES_542.03" "$ISO" 0 "$RES/game/disc" > "$LOGS/play.log" 2>&1
