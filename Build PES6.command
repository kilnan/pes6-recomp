#!/bin/bash
# Build PES6.command: double-click this file in Finder to build "PES 6.app" from your own disc image.
# It runs recomp/app/build_app.py, which checks the tools it needs (and says how to install what is missing; it
# installs nothing itself), asks for your disc image, checks it, builds and makes the app.
# From a terminal, arguments pass through, for example:
#   "./Build PES6.command" --iso ~/Games/pes6.iso --yes        ("--help" lists them all)
cd "$(dirname "$0")" || exit 1

finish() {
    # keep the Terminal window open when the file was double-clicked
    if [ "$#" -eq 0 ] && [ -t 0 ]; then
        echo
        read -r -p "Press Return to close this window. " _ || true
    fi
}

if ! xcode-select -p >/dev/null 2>&1; then
    echo "The Xcode Command Line Tools are needed (compiler, git, python3)."
    echo "Install them with:   xcode-select --install"
    echo "then double-click this file again."
    finish "$@"
    exit 1
fi

PY=/usr/bin/python3
command -v python3 >/dev/null 2>&1 && PY="$(command -v python3)"
"$PY" recomp/app/build_app.py "$@"
rc=$?
finish "$@"
exit $rc
