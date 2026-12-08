#!/bin/bash
# usage: det.sh <name> <secs> <PES6_RENDERER value> [extra env]
cd /c/pes6/work/win
n=$1; secs=$2; r=$3; shift 3
rm -rf runs/${n}f; mkdir -p runs/${n}f
./run.sh run $n $secs PES6_GS_RENDERER=fast PS2X_VU1_THREAD=1 PS2X_VU1_MODE=fast 'PS2X_VU1_AOT=C:\pes6\work\win\vu1aot\vu1_aot.dll' PES6_IOP_AUDIO_AOT=1 PES6_IOP_MODULES=min PES6_NATIVE=all PES6_NATIVE_SKIN=all PES6_NATIVE_GPU=all 'PS2X_PAD_SCRIPT=C:\pes6\recomp\harness\pad\mc_cross_all.txt' PS2X_REALTIME= PS2X_GS_OPSTATS=fps PS2X_HEADLESS_FRAME_EVERY=400 PES6_RENDERER=$r PS2X_HEADLESS_FRAME_DIR=C:/pes6/work/win/runs/${n}f "$@" >/dev/null 2>&1
taskkill //F //IM pes6_headless.exe >/dev/null 2>&1
ls runs/${n}f | python - 2>/dev/null
for f in runs/${n}f/*.png; do echo "$(basename $f .png | sed 's/frame_0*//') $(stat -c %Y $f)"; done > runs/${n}f/times.txt
echo "$n: $(wc -l < runs/${n}f/times.txt) frames, last $(tail -1 runs/${n}f/times.txt)"
