#!/usr/bin/env bash
# Build libptts_ffi.so from Gradium's xn-ptts with phononNVDA's native patch series.
#
# The source revision, the xn crate and the patch order are those native/README.md in
# phononNVDA documents for the Windows DLL, so both platforms run the same engine.
# It also builds libsonic.so from the Sonic commit NVDA pins: Linda's synthDrivers._sonic looks for
# NVDA's sonic.dll, which Linux does not have, and sd_phonon uses the same Sonic for rate and pitch.
# Output: build/native/libptts_ffi.so, ptts.h, libsonic.so and sonic.h
set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
patches=$root/upstream/phononNVDA/native
src=$root/build/xn-ptts
out=$root/build/native

XN_PTTS_URL=https://github.com/gradium-ai/xn-ptts.git
XN_PTTS_REV=e851445158f07061f063e3edff0080f9426c0da2
XN_CRATE_URL=https://static.crates.io/crates/xn/xn-0.2.11.crate
XN_CRATE_SHA256=0f0498e2301d24e347fd391df00eda2d33b2529e9b32e1ba9ce215cfc5f1fd36
# NVDA's include/sonic submodule, as Linda's nix/espeak-ng.nix pins it.
SONIC_URL=https://github.com/waywardgeek/sonic.git
SONIC_REV=b93885dcb70aae50c6f76b0fe4e0868f029a077e

for tool in git cargo glslc curl tar sha256sum "${CC:-cc}"; do
	command -v "$tool" >/dev/null || { echo "build.sh: $tool is required" >&2; exit 1; }
done
[ -f "$patches/ptts-windows.patch" ] || {
	echo "build.sh: upstream/phononNVDA is missing; run: git submodule update --init" >&2; exit 1; }

if [ ! -d "$src/.git" ]; then
	git clone --quiet "$XN_PTTS_URL" "$src"
fi
cd "$src"
git fetch --quiet origin "$XN_PTTS_REV" 2>/dev/null || true
# Start from the pinned revision every time so patches never stack.
git checkout --quiet --force "$XN_PTTS_REV"
git clean --quiet -fdx -e target

apply() { git apply --whitespace=nowarn "$patches/$1.patch"; echo "applied $1"; }
apply ptts-windows
apply ptts-performance
apply ptts-voice-import
apply ptts-english-sterling

crate=$(mktemp)
trap 'rm -f "$crate"' EXIT
curl -sSfL "$XN_CRATE_URL" -o "$crate"
actual=$(sha256sum "$crate" | cut -d' ' -f1)
if [ "$actual" != "$XN_CRATE_SHA256" ]; then
	echo "build.sh: xn crate hash $actual does not match $XN_CRATE_SHA256" >&2; exit 1
fi
mkdir xn
tar xzf "$crate" -C xn --strip-components=1
(cd xn && git apply --whitespace=nowarn "$patches/xn-vulkan.patch")
echo "applied xn-vulkan"

apply ptts-vulkan-adapters
apply ptts-temperature

# Portable x86-64-v3, not the upstream native-CPU default; build paths are remapped.
export RUSTFLAGS="-C target-cpu=x86-64-v3 -C strip=symbols --remap-path-prefix=$src=/build/xn-ptts --remap-path-prefix=${CARGO_HOME:-$HOME/.cargo}=/cargo"
cargo build --release -p ptts-ffi --features vulkan-adapters

mkdir -p "$out"
install -m 0755 target/release/libptts_ffi.so "$out/libptts_ffi.so"
install -m 0644 ptts-ffi/include/ptts.h "$out/ptts.h"
echo "built $out/libptts_ffi.so (xn crate sha256 $actual)"

sonic=$root/build/sonic
if [ ! -d "$sonic/.git" ]; then
	git clone --quiet "$SONIC_URL" "$sonic"
fi
git -C "$sonic" fetch --quiet origin "$SONIC_REV" 2>/dev/null || true
git -C "$sonic" checkout --quiet --force "$SONIC_REV"
"${CC:-cc}" -O2 -fPIC -shared -march=x86-64-v3 -Wl,-soname,libsonic.so -Wl,-s \
	"$sonic/sonic.c" -lm -o "$out/libsonic.so"
install -m 0644 "$sonic/sonic.h" "$out/sonic.h"
echo "built $out/libsonic.so (sonic $SONIC_REV)"
