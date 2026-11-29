#!/usr/bin/env bash
# Run tests/linda_rig_test.py inside a Linda checkout's sandboxed rig, which brings up its own
# PipeWire and never touches the live session. Needs make addon first.
#   tests/linda-rig.sh [/path/to/linda]
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
linda=$(cd "${1:-$root/../linda}" && pwd)
addon=$root/build/linda/addon
[ -f "$addon/manifest.ini" ] || { echo "linda-rig.sh: no staged add-on; run make addon" >&2; exit 1; }
mkdir -p "$root/build/rig"
cp "$root/tests/linda_rig_test.py" "$root/build/rig/"
cd "$linda"
exec nix develop . -c tests/linux/rig --bind "$root/build" \
	env PYTHONPATH="$linda/tests/linux" PHONON_ADDON="$addon" \
	python3 -m pytest -p conftest -q "$root/build/rig/linda_rig_test.py"
