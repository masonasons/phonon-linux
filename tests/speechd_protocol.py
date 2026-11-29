#!/usr/bin/env python3
"""Drive sd_phonon over Speech Dispatcher's module protocol, with no server.

Usage: speechd_protocol.py <sd_phonon> [model folder]
Without a model, only checks that INIT fails with a message saying what is missing.
"""

import os
import pathlib
import select
import subprocess
import sys
import tempfile

SAMPLE_RATE = 24000


class Module:
	def __init__(self, binary, config, env):
		self.process = subprocess.Popen(
			[binary, config], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
			bufsize=0, env=env,
		)

	def send(self, text):
		self.process.stdin.write(text.encode("utf-8"))
		self.process.stdin.flush()

	def line(self, timeout=60):
		ready, _, _ = select.select([self.process.stdout], [], [], timeout)
		if not ready:
			raise AssertionError("module timed out")
		line = self.process.stdout.readline()
		if not line:
			raise AssertionError("module exited: " + self.process.stderr.read().decode("utf-8", "replace"))
		return line

	def expect(self, wanted):
		got = self.line()
		assert got == wanted, (wanted, got)

	def data(self, command, lines, acknowledgement):
		self.send(command + "\n")
		self.expect(acknowledgement)
		self.send("".join(f"{line}\n" for line in lines) + ".\n")

	def set(self, **values):
		self.data("SET", [f"{key}={value}" for key, value in values.items()], b"203 OK RECEIVING SETTINGS\n")
		self.expect(b"203 OK SETTINGS RECEIVED\n")

	def voices(self):
		self.send("LIST VOICES\n")
		voices = []
		while (line := self.line()) != b"200 OK VOICE LIST SENT\n":
			voices.append(line.decode("utf-8").removeprefix("200-").rstrip("\n").split("\t"))
		return voices

	def speak(self, text, command="SPEAK", interrupt=None):
		self.data(command, [text], b"202 OK RECEIVING MESSAGE\n")
		self.expect(b"200 OK SPEAKING\n")
		self.expect(b"701 BEGIN\n")
		audio, marks, metadata, interrupted = bytearray(), [], {}, False
		while True:
			line = self.line()
			if line.startswith(b"705-AUDIO\0"):
				payload, at = line[len(b"705-AUDIO\0"):-1], 0
				while at < len(payload):
					if payload[at] == 0x7D:
						at += 1
						audio.append(payload[at] ^ 0x20)
					else:
						audio.append(payload[at])
					at += 1
				self.expect(b"705 AUDIO\n")
				if interrupt and not interrupted:
					self.send(interrupt + "\n")
					interrupted = True
			elif line.startswith(b"705-"):
				key, value = line[4:].decode("ascii").strip().split("=", 1)
				metadata[key] = int(value)
			elif line.startswith(b"700-"):
				marks.append(line[4:].decode("utf-8").strip())
				self.expect(b"700 INDEX MARK\n")
			elif line in (b"702 END\n", b"703 STOP\n", b"704 PAUSE\n"):
				return bytes(audio), marks, metadata, line.decode("ascii").strip()
			else:
				raise AssertionError(f"unexpected response {line!r}")

	def close(self):
		if self.process.poll() is None:
			self.send("QUIT\n")
			self.expect(b"210 OK QUIT\n")
		return self.process.wait(timeout=10)


def seconds(audio):
	return len(audio) / 2 / SAMPLE_RATE


def check(name, condition, detail=""):
	print(f"{'ok' if condition else 'FAIL'}: {name}{' (' + detail + ')' if detail else ''}", flush=True)
	if not condition:
		raise SystemExit(1)


def main():
	if len(sys.argv) not in (2, 3):
		raise SystemExit(__doc__)
	binary = os.path.abspath(sys.argv[1])
	model = pathlib.Path(sys.argv[2] if len(sys.argv) == 3 else
		pathlib.Path(__file__).resolve().parents[1] / "build/data/phonon").resolve()
	haveModel = (model / "model.safetensors").is_file()
	# PhononModel is always given, so the search path is not used; XDG_DATA_DIRS also locates Vulkan drivers.
	env = dict(os.environ)
	env.pop("PHONON_MODEL", None)
	with tempfile.TemporaryDirectory() as scratch:
		config = pathlib.Path(scratch, "phonon.conf")
		lines = [f'PhononModel "{model if haveModel else scratch}"']
		# GPU by default, as installed; PHONON_TEST_CPU=1 checks the CPU path.
		if os.environ.get("PHONON_TEST_CPU") == "1":
			lines.append("PhononUseGPU 0")
		config.write_text("\n".join(lines) + "\n")
		module = Module(binary, str(config), env)
		module.send("INIT\n")
		status = module.line()
		if not haveModel:
			check("INIT without a model is refused with a reason", status.startswith(b"399-") and b"model" in status,
				status.decode("utf-8", "replace").strip())
			module.expect(b"399 ERR CANT INIT MODULE\n")
			module.process.kill()
			print(f"skip: speaking tests need the model in {model}")
			return
		check("INIT", status.startswith(b"299-Phonon initialized"), status.decode().strip())
		module.expect(b"299 OK LOADED SUCCESSFULLY\n")

		voices = module.voices()
		names = {voice[0] for voice in voices}
		check("all 102 catalogue voices are offered", len(voices) == 102, str(len(voices)))
		check("Freya is British English", ["Freya", "en-GB", "female"] in voices)
		check("character voices are English", ["Grub the Ogre", "en", "character"] in voices)
		check("accented names survive", "Noémie" in names)

		module.data("AUDIO", ["audio_output_method=server"], b"207 OK RECEIVING AUDIO SETTINGS\n")
		module.expect(b"203 OK AUDIO INITIALIZED\n")
		module.set(rate="0", pitch="0", pitch_range="0", volume="0", punctuation_mode="none",
			spelling_mode="off", cap_let_recogn="none", voice="female1", language="en-GB",
			synthesis_voice="NULL")

		audio, marks, metadata, event = module.speak("<speak>Hello there, this is Phonon.</speak>")
		check("plain speech ends", event == "702 END")
		check("audio format", {key: metadata.get(key) for key in ("bits", "num_channels", "sample_rate", "big_endian")}
			== {"bits": 16, "num_channels": 1, "sample_rate": SAMPLE_RATE, "big_endian": 0}, str(metadata))
		check("speech has audio", 0.5 < seconds(audio) < 6, f"{seconds(audio):.2f}s")
		normal = seconds(audio)
		head = memoryview(audio[:SAMPLE_RATE // 100 * 2]).cast("h")
		check("leading silence is trimmed", max(map(abs, head)) > 16, f"first 10ms peak {max(map(abs, head))}")

		audio, marks, _, event = module.speak('<speak>Hello <mark name="one"/>wide <mark name="two"/>world</speak>')
		check("marks are reported in order", marks == ["one", "two"] and event == "702 END", str(marks))

		module.set(rate="100")
		audio, _, _, event = module.speak("<speak>Hello there, this is Phonon.</speak>")
		check("rate 100 is faster", event == "702 END" and seconds(audio) < normal * 0.6,
			f"{seconds(audio):.2f}s against {normal:.2f}s")
		module.set(rate="0")

		audio, _, _, _ = module.speak('<speak>One<break time="800ms"/>two</speak>')
		withBreak = seconds(audio)
		audio, _, _, _ = module.speak("<speak>One two</speak>")
		check("break inserts silence", withBreak - seconds(audio) > 0.6,
			f"{withBreak:.2f}s against {seconds(audio):.2f}s")

		audio, _, _, event = module.speak("<speak>Fish &amp; chips &lt;3 &#233;t&#xE9;</speak>")
		check("entities are decoded", event == "702 END" and audio)

		module.set(synthesis_voice="Alfie")
		alfie, _, _, event = module.speak("<speak>Hello there.</speak>")
		check("synthesis_voice selects a voice", event == "702 END" and alfie)
		module.set(synthesis_voice="NULL", language="fr-FR", voice="male1")
		audio, _, _, event = module.speak("<speak>Bonjour tout le monde.</speak>")
		check("French by language and voice type", event == "702 END" and audio)
		module.set(language="en-GB", voice="female1")

		audio, _, _, event = module.speak("a", command="CHAR")
		check("CHAR", event == "702 END" and audio)
		audio, _, _, event = module.speak("KP_Enter", command="KEY")
		check("KEY", event == "702 END" and audio)
		audio, _, _, event = module.speak("dialog-warning", command="SOUND_ICON")
		check("SOUND_ICON is silent", event == "702 END" and not audio)
		module.set(spelling_mode="on")
		audio, _, _, event = module.speak("<speak>cat</speak>")
		check("spelling mode", event == "702 END" and audio)
		module.set(spelling_mode="off")

		long = "<speak>" + " ".join(["This sentence keeps going so it can be interrupted."] * 20) + "</speak>"
		audio, _, _, event = module.speak(long, interrupt="STOP")
		check("STOP interrupts", event == "703 STOP" and seconds(audio) < 20, f"{seconds(audio):.2f}s")
		audio, _, _, event = module.speak(long, interrupt="PAUSE")
		check("PAUSE interrupts", event == "704 PAUSE")
		audio, _, _, event = module.speak("<speak>Still speaking after a stop.</speak>")
		check("speech resumes after STOP", event == "702 END" and audio)

		big = "<speak>" + "word " * 2000 + "</speak>"
		audio, _, _, event = module.speak(big, interrupt="STOP")
		check("input over 4096 bytes is split, not refused", event == "703 STOP" and audio)

		check("QUIT", module.close() == 0)


if __name__ == "__main__":
	main()
