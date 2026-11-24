#!/bin/sh
# Regenerate everything under work/ from the user's own disc image. Nothing here is committed.
# usage: recomp/setup.sh [step ...]  (expects disc/<image>.iso and network access for the git clones)
# Steps, in order: extract ext tools recompile harness (default: all of them). recomp/app/build_app.py runs them one by one.
# PES6_ISO=<file> uses that disc image instead of the first one in disc/. Threads: PES6_JOBS (default 3) per build step.
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
ISO="${PES6_ISO:-$(ls disc/*.iso 2>/dev/null | head -1)}"
[ -n "$ISO" ] || { echo "no disc image: put yours in disc/ or set PES6_ISO=<file>"; exit 1; }
case "$ISO" in /*) ;; *) ISO="$ROOT/$ISO" ;; esac
J="${PES6_JOBS:-3}"
STEPS="${*:-extract ext tools recompile harness}"
want() { case " $STEPS " in *" $1 "*) return 0 ;; esac; return 1; }
PS2RECOMP_REV=e5636981a1c9de368f6b71e819c3dc188dfedbf4   # ran-j/PS2Recomp (GPL-3.0), the revision the patch applies to
PES6DECOMP_REV=f53cdc2ceecab0cc5187fbcda779cd24dc070420  # Subarasheese/pes6decomp: function inventories, input data only

if want extract; then
echo "== 1. extract the small disc files (the big archives are read in place from the ISO)"
mkdir -p elf work/disc work/boot work/runs work/funcmaps work/dis
# (extracted files are read-only; skip what is already there so the script can be re-run)
[ -f work/disc/OVER.AFS ] || ( cd work/disc && bsdtar -xf "$ISO" SYSTEM.CNF ROMLIST.DIR OVER.AFS IOP SLES_542.03 )
[ -f elf/SLES_542.03 ] || cp work/disc/SLES_542.03 elf/SLES_542.03
chmod u+w elf/SLES_542.03
dd if=elf/SLES_542.03 of=work/main_seg.bin bs=2048 skip=1 2>/dev/null
python3 -c "import os;os.truncate('work/main_seg.bin',0x2e9780)"
python3 tools/extract_overlays.py work/disc/OVER.AFS work/overlays
python3 recomp/tools/mk_boot_elf.py elf/SLES_542.03 work/boot/SLES_542.03
mips-linux-gnu-objdump -D -b binary -m mips:5900 -EL --adjust-vma=0x100000 --stop-address=0x372900 work/main_seg.bin > work/dis/main.dis 2>/dev/null || echo "(objdump for MIPS not found: work/dis/main.dis skipped; only the analysis helpers need it)"
fi

if want ext; then
echo "== 2. third-party checkouts (read them before building; neither is redistributed here)"
mkdir -p ext
[ -d ext/PS2Recomp ] || { git clone -q https://github.com/ran-j/PS2Recomp.git ext/PS2Recomp && git -C ext/PS2Recomp checkout -q $PS2RECOMP_REV; }
# (re)apply our patch whenever it changed since it was last applied to this checkout
PATCH_SHA="$(shasum recomp/patches/ps2recomp-local.patch | cut -d' ' -f1)"
if [ "$(cat ext/PS2Recomp/.pes6_patch_sha 2>/dev/null)" != "$PATCH_SHA" ]; then
  # back to the pinned revision: drop the index (new files of an earlier patch are marked intent-to-add there, and
  # `checkout -- .` keeps them), restore tracked files, delete the files this patch creates, then apply. New files are
  # marked intent-to-add again so that `git diff HEAD` (how the patch is regenerated) includes them.
  git -C ext/PS2Recomp reset -q && git -C ext/PS2Recomp checkout -q -- . &&
    git -C ext/PS2Recomp apply --summary "$ROOT/recomp/patches/ps2recomp-local.patch" | sed -n 's/^ create mode [0-7]* //p' |
      while read -r f; do rm -f "ext/PS2Recomp/$f"; done &&
    git -C ext/PS2Recomp apply --intent-to-add "$ROOT/recomp/patches/ps2recomp-local.patch"
  echo "$PATCH_SHA" > ext/PS2Recomp/.pes6_patch_sha
  echo "   patch applied ($PATCH_SHA)"
fi
# audio (SPU2 emulation) patch, on top of the local one; it only touches ps2xIOP. Re-applied after the local patch
# reset the tree (git apply -R --check tells whether it is already in). Its new files are removed first so a
# half-applied state cannot block it.
AUDIO_PATCH="$ROOT/recomp/patches/ps2recomp-audio.patch"
if [ -f "$AUDIO_PATCH" ] && ! git -C ext/PS2Recomp apply -R --check "$AUDIO_PATCH" 2>/dev/null; then
  rm -rf ext/PS2Recomp/ps2xIOP/src/emulator/spu2 ext/PS2Recomp/ps2xIOP/include/ps2x/iop/spu2_output.h
  git -C ext/PS2Recomp apply "$AUDIO_PATCH" && echo "   audio patch applied"
fi
[ -d ext/pes6decomp ] || { git clone -q https://github.com/Subarasheese/pes6decomp.git ext/pes6decomp && git -C ext/pes6decomp checkout -q $PES6DECOMP_REV; }
fi

if want tools; then
echo "== 3. build the stock recompiler and the (patched) runtime library"
cmake -S ext/PS2Recomp -B work/ps2recomp-build -G Ninja -DCMAKE_BUILD_TYPE=Release -DPS2X_BUILD_RUNTIME=OFF \
      -DPS2X_BUILD_ANALYZER=OFF -DPS2X_BUILD_TEST=OFF -DPS2X_BUILD_STUDIO=OFF > work/ps2recomp-build.log
nice -n 10 ninja -C work/ps2recomp-build -j"$J" >> work/ps2recomp-build.log
cmake -S ext/PS2Recomp -B work/ps2runtime-build -G Ninja -DCMAKE_BUILD_TYPE=Release -DPS2X_BUILD_RECOMP=OFF \
      -DPS2X_BUILD_ANALYZER=OFF -DPS2X_BUILD_TEST=OFF -DPS2X_BUILD_STUDIO=OFF -DPS2X_ENABLE_DEBUG_UI=OFF \
      -DPS2X_ENABLE_FFMPEG=OFF -DPS2X_ENABLE_SCCACHE=OFF -DPS2X_ENABLE_AGRESSIVE_LOGS=OFF > work/ps2runtime-build.log
nice -n 10 ninja -C work/ps2runtime-build -j"$J" ps2_runtime >> work/ps2runtime-build.log
fi

if want recompile; then
echo "== 4. function maps for the 27 code images, then recompile every image (C++ under work/gen/<image>/raw)"
python3 tools/funcmaps.py elf/SLES_542.03 work/overlays work/funcmaps --inventory ext/pes6decomp > work/funcmaps/table.md
python3 recomp/tools/recompile_images.py .
fi

if want harness; then
echo "== 5. harness: SDK bindings, sources for all 22 offline images, build (about 9 minutes at 3 jobs)"
echo "   (PES6_SUBSET=1 builds only the boot subset + two overlays in about 1 minute; it stops earlier in the boot)"
python3 recomp/tools/gen_sdk_bindings.py .
if [ -n "$PES6_SUBSET" ]; then
  recomp/regen_subset.sh
  cmake -S recomp -B work/harness-build -G Ninja -DCMAKE_BUILD_TYPE=None "-DPES6_IMAGES=main;bootset;mc_conv" > work/harness-build.log
else
  recomp/regen_full.sh
fi
nice -n 10 ninja -C work/harness-build -j"$J" >> work/harness-build.log
fi

want harness || exit 0
echo "== done. Try:"
echo "   work/harness-build/pes6_headless --selftest work/boot/SLES_542.03 work/overlays"
echo "   recomp/run_headless.sh work/runs/boot.log 10"
