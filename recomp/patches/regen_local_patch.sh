#!/bin/sh
# Regenerates recomp/patches/ps2recomp-local.patch from ext/PS2Recomp, without the audio patch on top.
# `git diff HEAD` in ext alone is wrong: it would also include ps2recomp-audio.patch (its new spu2 files are
# intent-to-add there) and .pes6_patch_sha.
# How: a scratch checkout of the pinned revision gets ext's changed files, the audio patch is reversed there,
# and `git diff HEAD` of that tree is the local patch. Then the script checks that local + audio applied to a clean
# checkout reproduce ext exactly, and records the new patch sha in ext/PS2Recomp/.pes6_patch_sha so that setup.sh
# does not reset and re-apply an identical tree.
# usage: recomp/patches/regen_local_patch.sh [--check]   (--check: compare only, write nothing)
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
E="$ROOT/ext/PS2Recomp"
P="$ROOT/recomp/patches"
REV="$(sed -n 's/^PS2RECOMP_REV=\([0-9a-f]*\).*/\1/p' "$ROOT/recomp/setup.sh")"
T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT

git clone -q --no-checkout "$E" "$T/regen" && git -C "$T/regen" checkout -q "$REV"
(cd "$E" && git diff HEAD --name-only; git ls-files -o --exclude-standard) | sort -u | grep -v '^\.pes6_patch_sha$' |
  while read -r f; do
    if [ -e "$E/$f" ]; then mkdir -p "$T/regen/$(dirname "$f")" && cp -p "$E/$f" "$T/regen/$f"; else rm -f "$T/regen/$f"; fi
  done
git -C "$T/regen" apply -R "$P/ps2recomp-audio.patch"
(cd "$T/regen" && git ls-files -o --exclude-standard -z | xargs -0 git add -N && git diff HEAD) > "$T/local.patch"

# proof: clean checkout + local (intent-to-add, as setup.sh) + audio == ext
git clone -q --no-checkout "$E" "$T/proof" && git -C "$T/proof" checkout -q "$REV"
git -C "$T/proof" apply --intent-to-add "$T/local.patch"
git -C "$T/proof" apply "$P/ps2recomp-audio.patch"
bad=0
for f in $( (cd "$E" && git diff HEAD --name-only; git ls-files -o --exclude-standard; cd "$T/proof" && git diff HEAD --name-only; git ls-files -o --exclude-standard) | sort -u | grep -v '^\.pes6_patch_sha$'); do
  cmp -s "$E/$f" "$T/proof/$f" || { echo "differs: $f"; bad=1; }
done
[ $bad = 0 ] || { echo "local + audio do not reproduce ext"; exit 1; }
echo "ok: local + audio on $REV reproduce ext ($(grep -c '^diff --git' "$T/local.patch") files in the local patch)"

if cmp -s "$T/local.patch" "$P/ps2recomp-local.patch"; then echo "ps2recomp-local.patch already up to date"
elif [ "$1" = "--check" ]; then echo "ps2recomp-local.patch differs from ext"; exit 1
else cp "$T/local.patch" "$P/ps2recomp-local.patch"; echo "ps2recomp-local.patch rewritten"; fi
[ "$1" = "--check" ] || shasum "$P/ps2recomp-local.patch" | cut -d' ' -f1 > "$E/.pes6_patch_sha"
