"""The Linux branches of linda/linux.patch, with phononNVDA's NVDA stand-ins and no native code."""

import sys
import tempfile
import types
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

import patched_addon  # noqa: F401  (must precede the phononNVDA fixtures)
import test_driver  # noqa: F401
import test_settings
from synthDrivers.phononLocal import _audio as audio, _runtime as runtime


@unittest.skipUnless(sys.platform.startswith("linux"), "Linux behaviour")
class LinuxRuntimeTests(unittest.TestCase):
	def test_linux_needs_shared_objects_and_no_windows_dlls(self):
		self.assertEqual(runtime.LIBRARIES, ("libptts_ffi.so", "libsonic.so"))

	def test_cpu_flags_come_from_proc_cpuinfo(self):
		with tempfile.NamedTemporaryFile("w", delete=False) as info:
			info.write("processor\t: 0\nflags\t\t: fpu sse2 avx avx2 fma\n\nprocessor\t: 1\nflags\t: other\n")
		self.addCleanup(Path(info.name).unlink)
		self.assertEqual(runtime._cpu_flags(info.name), frozenset(("fpu", "sse2", "avx", "avx2", "fma")))
		self.assertEqual(runtime._cpu_flags("/nonexistent/cpuinfo"), frozenset())

	def test_supported_requires_every_x86_64_v3_feature(self):
		with patch.object(runtime.os, "uname", return_value=types.SimpleNamespace(machine="x86_64")):
			with patch.object(runtime, "_cpu_flags", return_value=runtime._X86_64_V3):
				self.assertTrue(runtime.supported())
			for missing in sorted(runtime._X86_64_V3):
				with self.subTest(missing=missing), patch.object(
						runtime, "_cpu_flags", return_value=runtime._X86_64_V3 - {missing}):
					self.assertFalse(runtime.supported())
		with patch.object(runtime.os, "uname", return_value=types.SimpleNamespace(machine="aarch64")), \
				patch.object(runtime, "_cpu_flags", return_value=runtime._X86_64_V3):
			self.assertFalse(runtime.supported())

	def test_available_looks_for_the_shared_object(self):
		with tempfile.TemporaryDirectory() as folder:
			bin_dir, model = Path(folder, "bin"), Path(folder, "model")
			bin_dir.mkdir()
			model.mkdir()
			for name in ("config.json", "tokenizer.json", "model.safetensors"):
				(model / name).touch()
			with patch.object(runtime, "BIN", bin_dir), patch.object(runtime, "MODEL", model), \
					patch.object(runtime, "supported", return_value=True):
				self.assertFalse(runtime.available())
				(bin_dir / "libptts_ffi.so").touch()
				self.assertFalse(runtime.available())
				(bin_dir / "libsonic.so").touch()
				self.assertTrue(runtime.available())

	def test_vulkan_loader_is_the_system_soname(self):
		with patch.object(runtime, "_VULKAN", None), patch.object(runtime.C, "CDLL") as load:
			runtime._vulkan_loader()
		load.assert_called_once_with("libvulkan.so.1")


@unittest.skipUnless(sys.platform.startswith("linux"), "Linux behaviour")
class LinuxSonicTests(unittest.TestCase):
	def test_missing_sonic_dll_uses_the_bundled_library(self):
		sonic = types.SimpleNamespace(sonicLib=None, SONIC_DLL_PATH="/nonexistent/synthDrivers/sonic.dll")
		audio._use_bundled_sonic(sonic)
		self.assertEqual(sonic.SONIC_DLL_PATH, str(runtime.BIN / "libsonic.so"))

	def test_a_sonic_linda_provides_is_kept(self):
		with tempfile.NamedTemporaryFile() as provided:
			sonic = types.SimpleNamespace(sonicLib=None, SONIC_DLL_PATH=provided.name)
			audio._use_bundled_sonic(sonic)
			self.assertEqual(sonic.SONIC_DLL_PATH, provided.name)
		loaded = types.SimpleNamespace(sonicLib=object(), SONIC_DLL_PATH="/nonexistent/sonic.dll")
		audio._use_bundled_sonic(loaded)
		self.assertEqual(loaded.SONIC_DLL_PATH, "/nonexistent/sonic.dll")


@unittest.skipUnless(sys.platform.startswith("linux"), "Linux behaviour")
class LinuxSettingsTests(unittest.TestCase):
	setUp = test_settings.SettingsTests.setUp

	def test_update_controls_are_absent(self):
		labels = [control.label for control in self.panel.children]
		self.assertEqual(labels, ["Use &GPU acceleration when available", "Graphics &adapter:", "&Status:",
			"&Manage imported voices...", "&Help"])
		self.assertIsNone(self.panel.interval)
		self.assertFalse(hasattr(self.panel, "check"))

	def test_save_keeps_gpu_settings_without_an_updater(self):
		self.panel.gpu.SetValue(True)
		self.panel.onSave()
		self.assertTrue(self.module._settings.use_gpu())
		self.assertEqual(self.module._settings.update_interval(), "daily")

	def test_help_opens_the_manual_with_lindas_startfile(self):
		startfile = Mock()
		linux = types.ModuleType("linuxPlatform")
		windows_only = types.ModuleType("linuxPlatform.windowsOnly")
		windows_only.startfile = startfile
		linux.windowsOnly = windows_only
		self.addon.getCodeAddon = lambda: types.SimpleNamespace(getDocFilePath=lambda: "manual.html")
		with patch.dict(sys.modules, {"linuxPlatform": linux, "linuxPlatform.windowsOnly": windows_only}):
			self.panel.help.bindings["button"](None)
		startfile.assert_called_once_with("manual.html")

	def test_global_plugin_never_starts_the_windows_updater(self):
		updater = sys.modules["isolated_settings_panel._updater"].GitHubReleaseUpdater
		categories = []
		self.gui.settingsDialogs.NVDASettingsDialog = types.SimpleNamespace(categoryClasses=categories)
		plugin = self.module.GlobalPlugin()
		updater.assert_not_called()
		self.assertIsNone(plugin._updater)
		self.assertEqual(categories, [self.module.PhononSettingsPanel])


if __name__ == "__main__":
	unittest.main()
