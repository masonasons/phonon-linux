#!/usr/bin/env bash
# Edit linda/linux.patch as files rather than as a diff.
#
#   scripts/edit-patch.sh          make build/patch/b/addon: phononNVDA's add-on with the patch applied
#   (edit files under build/patch/b/addon)
#   scripts/edit-patch.sh --save   write the difference back to linda/linux.patch
#
# After updating the upstream/phononNVDA submodule, run it without --save to see whether the
# patch still applies, then --save to refresh its context.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
work=$root/build/patch
patch=$root/linda/linux.patch

if [ "${1:-}" = --save ]; then
	[ -d "$work/b/addon" ] || { echo "edit-patch.sh: run without --save first" >&2; exit 1; }
	find "$work" -name __pycache__ -prune -exec rm -rf {} +
	(cd "$work" && git diff --no-index --no-prefix a/addon b/addon > "$patch.new") || true
	# git diff --no-prefix keeps the a/ and b/ directory names as the path prefixes git apply -p1 strips.
	mv "$patch.new" "$patch"
	echo "wrote $patch"
	exit 0
fi

rm -rf "$work"
mkdir -p "$work/a" "$work/b"
cp -r "$root/upstream/phononNVDA/addon" "$work/a/addon"
cp -r "$root/upstream/phononNVDA/addon" "$work/b/addon"
(cd "$work/b" && git apply -p1 "$patch")
echo "edit $work/b/addon, then run: scripts/edit-patch.sh --save"
