#!/bin/sh
# Re-select the harness subset of the resident image (entry-point closure + recomp/harness/seeds_main.txt)
# and regenerate the unity sources for the images the harness links (main subset; bootset and mc_conv complete: two overlays that share the slot at 0x8F6000).
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
python3 "$ROOT/recomp/tools/select_subset.py" "$ROOT" main "$ROOT/work/gen/main/subset.txt" --seeds "$ROOT/recomp/harness/seeds_main.txt"
python3 "$ROOT/recomp/tools/postprocess.py" "$ROOT" main --subset "$ROOT/work/gen/main/subset.txt"
python3 "$ROOT/recomp/tools/postprocess.py" "$ROOT" bootset
python3 "$ROOT/recomp/tools/postprocess.py" "$ROOT" mc_conv
