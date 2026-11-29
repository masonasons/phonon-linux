"""Make phononNVDA's add-on, with linda/linux.patch applied, importable through its own fixtures.

Import this before test_driver: it builds the patched copy under build/test-addon, points
PHONON_LOCAL_ADDON_ROOT at it and puts phononNVDA's tests directory on sys.path, so its NVDA
stand-ins are the ones the add-on imports.
"""

import os
import pathlib
import shutil
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
UPSTREAM = ROOT / "upstream/phononNVDA"
STAGE = ROOT / "build/test-addon"
ADDON = STAGE / "addon"
NATIVE = ROOT / "build/native/libptts_ffi.so"
MODEL = ROOT / "build/data/phonon"


def _build():
	shutil.rmtree(STAGE, ignore_errors=True)
	STAGE.mkdir(parents=True)
	shutil.copytree(UPSTREAM / "addon", ADDON, ignore=shutil.ignore_patterns("__pycache__", "bin", "data"))
	subprocess.run(["git", "apply", f"--directory={STAGE.relative_to(ROOT)}", "-p1", str(ROOT / "linda/linux.patch")],
		cwd=ROOT, check=True)
	if NATIVE.is_file():
		(ADDON / "synthDrivers/phononLocal/bin").mkdir()
		for name in ("libptts_ffi.so", "libsonic.so"):
			os.symlink(NATIVE.with_name(name), ADDON / "synthDrivers/phononLocal/bin" / name)
	if (MODEL / "model.safetensors").is_file():
		(ADDON / "data").mkdir()
		os.symlink(MODEL, ADDON / "data/phonon")


if os.environ.get("PHONON_LOCAL_ADDON_ROOT") != str(ADDON):
	_build()
	os.environ["PHONON_LOCAL_ADDON_ROOT"] = str(ADDON)
	sys.path.insert(0, str(UPSTREAM / "tests"))
