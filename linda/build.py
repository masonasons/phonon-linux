#!/usr/bin/env python3
"""Package phononNVDA's add-on for Linda: its own Python with linda/linux.patch applied,
libptts_ffi.so and libsonic.so in place of the Windows DLLs, and the model folder from build/data/phonon.

Output: dist/phonon-<version>-linux.<n>-x86_64.nvda-addon
"""

import configparser
import pathlib
import shutil
import subprocess
import sys
import zipfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
UPSTREAM = ROOT / "upstream/phononNVDA/addon"
PATCH = ROOT / "linda/linux.patch"
NATIVE = ROOT / "build/native"
LIBRARIES = ("libptts_ffi.so", "libsonic.so")
DATA = ROOT / "build/data/phonon"
STAGE = ROOT / "build/linda"
DIST = ROOT / "dist"
# Bumped when the Linux packaging changes for the same upstream version.
LINUX_REVISION = 1


def fail(message):
	sys.exit(f"linda/build.py: {message}")


def main():
	if not UPSTREAM.is_dir():
		fail("upstream/phononNVDA is missing; run: git submodule update --init")
	missing = [name for name in LIBRARIES if not (NATIVE / name).is_file()]
	if missing:
		fail(f"{', '.join(missing)} missing from {NATIVE}; run: make native")
	if not (DATA / "model.safetensors").is_file():
		fail(f"no model in {DATA}; run: make data")
	shutil.rmtree(STAGE, ignore_errors=True)
	STAGE.mkdir(parents=True)
	addon = STAGE / "addon"
	shutil.copytree(UPSTREAM, addon, ignore=shutil.ignore_patterns("__pycache__", "*.pyc", "bin", "data"))
	subprocess.run(["git", "apply", "--unsafe-paths", f"--directory={STAGE.relative_to(ROOT)}", "-p1", str(PATCH)],
		cwd=ROOT, check=True)

	bin_dir = addon / "synthDrivers/phononLocal/bin"
	bin_dir.mkdir()
	for name in LIBRARIES:
		shutil.copy2(NATIVE / name, bin_dir / name)
	shutil.copytree(DATA, addon / "data/phonon")

	manifest = addon / "manifest.ini"
	text = manifest.read_text(encoding="utf-8")
	parser = configparser.ConfigParser(interpolation=None)
	parser.read_string("[addon]\n" + text)
	upstream_version = parser["addon"]["version"].strip().strip('"')
	version = f"{upstream_version}-linux.{LINUX_REVISION}"
	lines = []
	for line in text.splitlines():
		if line.startswith("version"):
			line = f"version = {version}"
		elif line.startswith("description"):
			line = ('description = """Offline multilingual Phonon speech through Linda\'s audio output, '
				'with bundled voices and optional Vulkan GPU acceleration. Linux x86-64 build."""')
		lines.append(line)
	manifest.write_text("\n".join(lines) + "\n", encoding="utf-8")

	DIST.mkdir(exist_ok=True)
	package = DIST / f"phonon-{version}-x86_64.nvda-addon"
	with zipfile.ZipFile(package, "w", zipfile.ZIP_DEFLATED) as archive:
		for path in sorted(addon.rglob("*")):
			if path.is_file():
				# Model weights barely compress; storing them keeps installs fast.
				method = zipfile.ZIP_STORED if path.suffix == ".safetensors" else zipfile.ZIP_DEFLATED
				archive.write(path, path.relative_to(addon).as_posix(), compress_type=method)
	print(f"built {package} ({package.stat().st_size // (1024 * 1024)} MiB)")


if __name__ == "__main__":
	main()
