"""The patched add-on runtime against the real libptts_ffi.so and model, on this machine."""

import ctypes as C
import threading
import unittest

import patched_addon
import test_driver  # noqa: F401
from synthDrivers.phononLocal import _runtime as runtime

READY = patched_addon.NATIVE.is_file() and (patched_addon.MODEL / "model.safetensors").is_file()


def speak(engine, text, voice="Freya", locale="en_GB"):
	samples = []

	def sink(pcm, count):
		samples.extend(pcm[:count])
		return True

	result = engine.speak(text, voice, locale, threading.Event(), sink)
	return result, samples


@unittest.skipUnless(READY, "needs make native and make data")
class NativeTests(unittest.TestCase):
	def test_add_on_reports_itself_available(self):
		self.assertTrue(runtime.supported())
		self.assertTrue(runtime.available())

	def test_cpu_speech(self):
		engine = runtime.Engine(use_gpu=False)
		try:
			self.assertEqual(engine.backend, "CPU")
			engine.set_temperature(0.3)
			result, samples = speak(engine, "Hello from Linda.")
			self.assertEqual(result.samples, len(samples))
			self.assertGreater(len(samples) / runtime.SAMPLE_RATE, 0.5)
			self.assertTrue(any(abs(sample) > 0.05 for sample in samples))
		finally:
			engine.close()

	def test_every_language(self):
		engine = runtime.Engine(use_gpu=False)
		try:
			for voice, locale, text in (("Noémie", "fr_FR", "Bonjour."), ("Anton", "de_DE", "Guten Tag."),
					("Alba", "es_ES", "Hola."), ("Davi", "pt_BR", "Olá."), ("Zoey", "en_US", "Hi.")):
				with self.subTest(voice=voice):
					_, samples = speak(engine, text, voice, locale)
					self.assertTrue(samples)
		finally:
			engine.close()

	def test_gpu_or_reported_fallback(self):
		engine = runtime.Engine(use_gpu=True)
		try:
			self.assertIn(engine.backend, ("GPU (Vulkan)", "CPU"))
			if engine.backend.startswith("GPU"):
				self.assertTrue(engine.gpu_name)
			_, samples = speak(engine, "Graphics test.")
			self.assertTrue(samples)
		finally:
			engine.close()

	def test_adapters_are_listed_with_sixteen_byte_ids(self):
		try:
			C.CDLL("libvulkan.so.1")
		except OSError:
			self.skipTest("no Vulkan loader")
		try:
			adapters = runtime.gpu_adapters()
		except runtime.NativeError:
			self.skipTest("a Vulkan loader but no usable driver")
		for adapter_id, name in adapters:
			self.assertEqual(len(bytes.fromhex(adapter_id)), runtime.ADAPTER_ID_BYTES)
			self.assertTrue(name)

	def test_a_bundled_voice_validates_as_an_import(self):
		runtime.validate_import((patched_addon.MODEL / "voices/Freya.safetensors").read_bytes())
		with self.assertRaises(runtime.NativeError):
			runtime.validate_import(b"not a voice")


if __name__ == "__main__":
	unittest.main()
