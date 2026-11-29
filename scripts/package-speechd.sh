#!/usr/bin/env bash
# Package sd_phonon with its libraries, configuration and model as a tarball with an installer:
#   dist/phonon-speechd-x86_64.tar.gz
# Needs make speechd and make data first.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
name=phonon-speechd-x86_64
stage=$root/build/package/$name
data=$root/build/data/phonon

for file in build/speechd/sd_phonon build/native/libptts_ffi.so build/native/libsonic.so; do
	[ -f "$root/$file" ] || { echo "package-speechd.sh: $file is missing; run make speechd" >&2; exit 1; }
done
[ -f "$data/model.safetensors" ] || { echo "package-speechd.sh: no model; run make data" >&2; exit 1; }

rm -rf "$stage"
mkdir -p "$stage/lib" "$stage/share/phonon"
install -m 0755 "$root/build/speechd/sd_phonon" "$stage/sd_phonon"
install -m 0755 "$root/build/native/libptts_ffi.so" "$root/build/native/libsonic.so" "$stage/lib/"
install -m 0644 "$root/speechd/phonon.conf" "$root/LICENSE.txt" "$stage/"
cp -r "$data/." "$stage/share/phonon/"
cp -r "$root/upstream/phononNVDA/addon/doc/en/Licenses" "$stage/Licenses"
install -m 0644 "$root/upstream/phononNVDA/addon/CATALOGUE-LICENSE.txt" "$stage/Licenses/"

cat > "$stage/install.sh" <<'EOF'
#!/usr/bin/env bash
# Install sd_phonon for the current user, where Speech Dispatcher 0.12 detects it on its next start:
#   ./install.sh            install
#   ./install.sh --remove   uninstall (phonon.conf is kept)
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
prefix=${PREFIX:-$HOME/.local}
modules=$prefix/libexec/speech-dispatcher-modules
libs=$prefix/lib64/phonon
config=${XDG_CONFIG_HOME:-$HOME/.config}/speech-dispatcher/modules
data=${XDG_DATA_HOME:-$prefix/share}/phonon

if [ "${1:-}" = --remove ]; then
	rm -f "$modules/sd_phonon" "$libs/libptts_ffi.so" "$libs/libsonic.so"
	rmdir "$libs" 2>/dev/null || true
	rm -rf "$data"
	echo "Removed Phonon. $config/phonon.conf was kept."
	exit 0
fi
# sd_phonon finds its libraries in ../../lib64/phonon, so the two directories share a prefix.
install -d "$modules" "$libs" "$config" "$data"
install -m 0755 "$here/lib/libptts_ffi.so" "$here/lib/libsonic.so" "$libs/"
install -m 0755 "$here/sd_phonon" "$modules/sd_phonon"
[ -e "$config/phonon.conf" ] || install -m 0644 "$here/phonon.conf" "$config/phonon.conf"
rm -rf "$data.new"
cp -r "$here/share/phonon" "$data.new"
rm -rf "$data"
mv "$data.new" "$data"
if ! ldd "$modules/sd_phonon" | grep -q "not found"; then
	echo "Installed. Speech Dispatcher lists the phonon module after it next starts."
else
	echo "Installed, but sd_phonon is missing libraries:" >&2
	ldd "$modules/sd_phonon" | grep "not found" >&2
	exit 1
fi
EOF
chmod 0755 "$stage/install.sh"

mkdir -p "$root/dist"
tar -C "$root/build/package" -czf "$root/dist/$name.tar.gz" "$name"
echo "built $root/dist/$name.tar.gz ($(du -m "$root/dist/$name.tar.gz" | cut -f1) MiB)"
