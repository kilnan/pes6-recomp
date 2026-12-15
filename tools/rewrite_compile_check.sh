#!/bin/sh
# Syntax/type check of one rewrite file with the project's real flags, without building or linking.
# usage: tools/rewrite_compile_check.sh <path to recomp/game/game_xxx.cpp> [build dir, default work/harness-build-aistudy]
# Takes the compile command of game_logic4.cpp from the ninja build and swaps the source file.
set -e
root=$(cd "$(dirname "$0")/.." && pwd)
src=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
build=${2:-$root/work/harness-build-aistudy}
cmd=$(cd "$build" && ninja -t commands pes6_headless | grep -m1 'recomp/game/game_logic4.cpp')
[ -n "$cmd" ] || { echo "no compile command found in $build" >&2; exit 2; }
cmd=$(printf '%s\n' "$cmd" | sed -e 's/ -o [^ ]*//' -e 's/ -MD -MT [^ ]* -MF [^ ]*//' -e 's/ -c [^ ]*game_logic4\.cpp//')
cd "$build" && eval "$cmd -fsyntax-only -w -c \"$src\""
