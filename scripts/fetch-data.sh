#!/usr/bin/env bash
# Fetch Phonon's model and voices into build/data/phonon (or the folder given), in the layout the
# add-on bundles: config.json tokenizer.json model.safetensors voices/<Name>.safetensors
#
# By default they come from phononNVDA's release package, which bundles them. The release's
# update manifest is checked against the RSA key in phononNVDA's own updater, and the package
# against the manifest's SHA-256, before anything is extracted. Only data/phonon/ is extracted.
#
#   scripts/fetch-data.sh [--release VERSION] [destination]
#   scripts/fetch-data.sh --huggingface [destination]
#
# --huggingface takes them from Gradium instead. gradium/phonon-40m-multilingual is gated:
# accept its terms on Hugging Face and set HF_TOKEN (or log in with `hf auth login`).
set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
source=release
version=1.0.10
while (($#)); do
	case $1 in
		--huggingface) source=huggingface ;;
		--release) shift; version=${1:?--release needs a version} ;;
		-h|--help) sed -n '2,15p' "$0"; exit 0 ;;
		-*) echo "fetch-data.sh: unknown option $1" >&2; exit 2 ;;
		*) break ;;
	esac
	shift
done
dest=${1:-$root/build/data/phonon}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

from_release() {
	local base=https://github.com/OnjLouis/phononNVDA/releases/download/v$version
	curl -sSfL --retry 3 -o "$work/phonon-update.json" "$base/phonon-update.json"
	curl -sSfL --retry 3 -o "$work/package.nvda-addon" "$base/phonon-$version.nvda-addon"
	python3 -I - "$work/phonon-update.json" "$work/package.nvda-addon" \
		"$root/upstream/phononNVDA/addon/globalPlugins/phononLocalSettings/_updater.py" "$work/out" <<'EOF'
import ast, base64, hashlib, hmac, json, pathlib, sys, zipfile
manifest, package, updater, out = sys.argv[1:]
keys = {}
for node in ast.parse(pathlib.Path(updater).read_text(encoding="utf-8")).body:
	if isinstance(node, ast.Assign) and getattr(node.targets[0], "id", "") in ("PUBLIC_MODULUS", "PUBLIC_EXPONENT"):
		keys[node.targets[0].id] = node.value
modulus = int.from_bytes(base64.b64decode(ast.literal_eval(keys["PUBLIC_MODULUS"])), "big")
exponent = ast.literal_eval(keys["PUBLIC_EXPONENT"])
info = json.loads(pathlib.Path(manifest).read_text(encoding="utf-8"))
signature = base64.b64decode(info["signature"], validate=True)
payload = json.dumps({k: v for k, v in info.items() if k != "signature"},
	sort_keys=True, separators=(",", ":"), ensure_ascii=True).encode("utf-8")
length = (modulus.bit_length() + 7) // 8
digest = bytes.fromhex("3031300d060960864801650304020105000420") + hashlib.sha256(payload).digest()
expected = b"\x00\x01" + b"\xff" * (length - len(digest) - 3) + b"\x00" + digest
value = int.from_bytes(signature, "big")
if len(signature) != length or value >= modulus or not hmac.compare_digest(
		pow(value, exponent, modulus).to_bytes(length, "big"), expected):
	sys.exit("fetch-data.sh: the release manifest's signature is not valid")
data = pathlib.Path(package).read_bytes()
if len(data) != info["size"] or hashlib.sha256(data).hexdigest() != info["sha256"]:
	sys.exit("fetch-data.sh: the release package does not match its signed hash")
prefix, count = "data/phonon/", 0
with zipfile.ZipFile(package) as archive:
	for name in archive.namelist():
		if not name.startswith(prefix) or name.endswith("/"):
			continue
		relative = pathlib.PurePosixPath(name[len(prefix):])
		if relative.is_absolute() or ".." in relative.parts:
			sys.exit(f"fetch-data.sh: unsafe path {name!r} in the package")
		target = pathlib.Path(out, *relative.parts)
		target.parent.mkdir(parents=True, exist_ok=True)
		target.write_bytes(archive.read(name))
		count += 1
print(f"verified phononNVDA {info['version']} and extracted {count} files")
EOF
}

from_huggingface() {
	local modelRepo=gradium/phonon-40m-multilingual modelRev=1537ce46c64f42903e0d608b132ccb073dac46d2
	# The catalogue revision phononNVDA's _voice_languages.py cites.
	local voicesRepo=gradium/phonon-voices voicesRev=0ee17205f254b5abc43b266c8a0f215565c352f7
	local token=${HF_TOKEN:-} tokenFile=${HF_HOME:-$HOME/.cache/huggingface}/token auth=()
	[ -z "$token" ] && [ -r "$tokenFile" ] && token=$(<"$tokenFile")
	[ -n "$token" ] && auth=(-H "Authorization: Bearer $token")
	mkdir -p "$work/out/voices"
	for file in config.json tokenizer.json model.safetensors; do
		curl -sSfL --retry 3 "${auth[@]}" -o "$work/out/$file" \
			"https://huggingface.co/$modelRepo/resolve/$modelRev/$file" || {
			echo "fetch-data.sh: could not download $file; accept the terms at" \
				"https://huggingface.co/$modelRepo and set HF_TOKEN" >&2
			exit 1
		}
	done
	curl -sSfL --retry 3 -o "$work/voices.jsonl" "https://huggingface.co/$voicesRepo/resolve/$voicesRev/voices.jsonl"
	python3 -I - "$work/voices.jsonl" "$work/out/voices" "$voicesRepo" "$voicesRev" <<'EOF'
import json, pathlib, sys, unicodedata, urllib.request
catalogue, voices, repo, rev = sys.argv[1:]
count = 0
for line in pathlib.Path(catalogue).read_text(encoding="utf-8").splitlines():
	if not line.strip():
		continue
	entry = json.loads(line)
	# The engine names each voice after its file, so the file takes the catalogue's display name.
	name = unicodedata.normalize("NFC", entry["name"])
	source = entry["filename"]
	if not name or "/" in name or "\0" in name or name in (".", "..") \
			or not source.startswith("voices/") or ".." in source.split("/"):
		sys.exit(f"fetch-data.sh: unusable catalogue entry {name!r} {source!r}")
	with urllib.request.urlopen(f"https://huggingface.co/{repo}/resolve/{rev}/{source}") as response:
		pathlib.Path(voices, f"{name}.safetensors").write_bytes(response.read())
	count += 1
print(f"fetched the model and {count} voices from Hugging Face")
EOF
}

"from_$source"
[ -f "$work/out/model.safetensors" ] || { echo "fetch-data.sh: no model was fetched" >&2; exit 1; }
rm -rf "$dest.new"
mkdir -p "$(dirname "$dest")"
mv "$work/out" "$dest.new"
rm -rf "$dest"
mv "$dest.new" "$dest"
echo "model and voices are in $dest"
