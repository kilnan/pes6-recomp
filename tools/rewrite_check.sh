#!/bin/sh
# Phase 4 (docs/REWRITE.md): tools/port_check.sh run on a private build against a private reference, so the rewritten
# functions are checked against the same binary with them off. tools/port_check.sh itself is not changed: it is copied
# on the fly with its folder moved to work/portcheck-rewrite.
#
#   tools/rewrite_check.sh ref   [profile...]   reference with the rewrites off (work/portcheck-rewrite/ref/<profile>)
#   tools/rewrite_check.sh check [profile...]   the same with REWRITE_ENV on, compared: IDENTICO / DIVERSO
# Profiles: those of port_check (default: base user wide). REWRITE_ENV (default "PES6_REWRITE=all"): the switches of
# the check run, e.g. REWRITE_ENV="PES6_REWRITE=camera" or "PES6_REWRITE_VERIFY=all".
# BIN: the build (default work/harness-build-rewrite/pes6_headless, see docs/REWRITE.md §6 to make it).
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
MODE="${1:-check}"; [ $# -gt 0 ] && shift
PROFILES="${*:-base user wide}"
export BIN="${BIN:-$ROOT/work/harness-build-rewrite/pes6_headless}"
[ -x "$BIN" ] || { echo "no build at $BIN"; exit 2; }
mkdir -p "$ROOT/work/portcheck-rewrite"
COPY="$ROOT/work/portcheck-rewrite/port_check.$$.sh" # (one copy per run: two agents may check at once)
sed -e "s#^ROOT=.*#ROOT=\"$ROOT\"#" -e 's#^PC="$ROOT/work/portcheck"#PC="$ROOT/work/portcheck-rewrite"#' "$ROOT/tools/port_check.sh" > "$COPY"
grep -q 'work/portcheck-rewrite"$' "$COPY" || { echo "tools/port_check.sh changed shape (PC line): update $0"; exit 2; }
unset PES6_REWRITE PES6_REWRITE_VERIFY
case "$MODE" in
ref) sh "$COPY" ref $PROFILES ;;
check) env ${REWRITE_ENV:-PES6_REWRITE=all} sh "$COPY" check $PROFILES ;;
*) echo "usage: $0 ref|check [profile...]"; rm -f "$COPY"; exit 2 ;;
esac
rc=$?
rm -f "$COPY"
exit $rc
