#!/bin/bash
# winrun.sh <name> <secs> [env...]
n=$1; s=$2; shift 2
cd /c/pes6/work/win; mkdir -p runs/$n
( ./run.sh window PS2X_GS_BACKEND=hw PS2X_AUDIO=0 PES6_GS_RENDERER=fast PS2X_VU1_THREAD=1 PS2X_VU1_MODE=fast 'PS2X_VU1_AOT=C:\pes6\work\win\vu1aot\vu1_aot.dll' PES6_IOP_AUDIO_AOT=1 PES6_IOP_MODULES=min PES6_NATIVE=all PES6_NATIVE_SKIN=all PES6_NATIVE_GPU=all 'PS2X_PAD_SCRIPT=C:\pes6\recomp\harness\pad\mc_to_match.txt' PS2X_GS_OPSTATS=fps PS2X_GS_FASTSTATS=1 "$@" > runs/$n/log.txt 2>&1 & )
sleep $s
taskkill //F //IM pes6_headless.exe >/dev/null 2>&1
grep "gs:fps" runs/$n/log.txt | tail -12 | awk '{print $4}' | tr '\n' ' '; echo
grep -E "own:target|scene:" runs/$n/log.txt | tail -2
