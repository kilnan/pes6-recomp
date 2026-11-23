#!/bin/sh
# Generate unity sources for ALL offline images (complete, no subset) and configure the harness to link them.
# The network images (netlib, lobby, connect, https) are left out on purpose. ime (on-screen keyboard) is offline:
# the user-name entry for a new Option File uses it.
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
IMAGES="main $(python3 -c "
import json
c=json.load(open('$ROOT/work/funcmaps/images.json'))
print(' '.join(i['name'] for i in c['images'] if i['code'] and (not i['network'] or i['name']=='ime') and i['name']!='main'))")"
LIST=""
for im in $IMAGES; do
  python3 "$ROOT/recomp/tools/postprocess.py" "$ROOT" "$im"
  LIST="$LIST;$im"
done
cmake -S "$ROOT/recomp" -B "$ROOT/work/harness-build" -G Ninja -DCMAKE_BUILD_TYPE=None "-DPES6_IMAGES=${LIST#;}" > /dev/null
echo "configured: ${LIST#;}"
