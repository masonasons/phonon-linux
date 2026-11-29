"""Phonon as Linda's synthesizer, inside Linda's sandboxed rig (no live session is touched).

Run from a Linda checkout, with this repository's build directory bound into the rig:

	tests/linda-rig.sh /path/to/linda

The add-on's synthDrivers directory is put on synthDrivers.__path__, as an installed add-on's is,
then speech comes up as core.main brings it up and Phonon is chosen through synthDriverHandler.
"""

import os
import textwrap
from pathlib import Path

import harness
import pipewireFixture

ADDON = os.environ["PHONON_ADDON"]
ADD_DRIVER = f"\nimport synthDrivers\nsynthDrivers.__path__.append({ADDON + '/synthDrivers'!r})\n"

SPEECH = """
import core
import NVDAHelper
import characterProcessing
import config
import languageHandler
import nvwave
import queueHandler
import speech
import speechDictHandler
import synthDriverHandler
import synthDrivers
from speech.commands import IndexCommand, BreakCommand

fed = []
_feed = nvwave.WavePlayer.feed
def feed(self, data, size=None, onDone=None):
	if data:
		fed.append(len(bytes(data)) if size is None else size)
	return _feed(self, data, size, onDone)
nvwave.WavePlayer.feed = feed

synthDrivers.__path__.append(ADDON + "/synthDrivers")
languageHandler.setLanguage("en")
nvwave.initialize()
speechDictHandler.initialize()
characterProcessing.initialize()
config.conf["speech"]["synth"] = "phononLocal"
speech.initialize()
synth = synthDriverHandler.getSynth()

def pump():
	while not queueHandler.eventQueue.empty():
		queueHandler.pumpAll()

def waitUntilSilent(timeout=60):
	import time
	deadline = time.monotonic() + timeout
	while speech.isSpeaking() and time.monotonic() < deadline:
		pump()
		time.sleep(0.01)
	pump()
	return not speech.isSpeaking()
"""


def run(tmpPath: Path, code: str, pipewire) -> harness.ChildResult:
	return harness.runChild(tmpPath, f"ADDON = {ADDON!r}\n" + SPEECH + textwrap.dedent(code)
		+ "\nsynthDriverHandler.setSynth(None)\n", env=pipewire.childEnv(), timeout=180)


def test_phonon_is_heard_promptly_through_pipewire(pipewire, tmp_path: Path, monkeypatch):
	# Linda's own check: first sound within a second of asking, over a second of speech, and the
	# end reported only once the last of it was heard.
	monkeypatch.setattr(pipewireFixture, "SPEAK_MESSAGE",
		pipewireFixture.SPEAK_MESSAGE.replace("synthDriverPaths.install()\n", "synthDriverPaths.install()\n" + ADD_DRIVER, 1))
	pipewireFixture.assertSpeechHeard(pipewire, tmp_path, "phononLocal",
		"Phonon speaks through Linda, and this sentence is long enough to be heard.")


def test_phonon_is_chosen_and_speaks(pipewire, tmp_path: Path):
	done = run(tmp_path, """
		print("synth", synth.name)
		print("voice", synth.voice)
		print("voices", len(synth.availableVoices))
		speech.speak(["Hello from Phonon on Linda."])
		print("silent", waitUntilSilent())
		print("status", synth.backendStatus)
		print("bytes", sum(fed))
	""", pipewire)
	lines = dict(line.split(" ", 1) for line in done.stdout.splitlines() if " " in line)
	assert lines.get("synth") == "phononLocal", done.stdout + done.stderr
	assert int(lines["voices"]) >= 102
	assert lines["silent"] == "True"
	assert lines["status"] in ("gpu", "cpu", "cpu-fallback"), lines
	# Over half a second of 24 kHz 16-bit speech reached nvwave.
	assert int(lines["bytes"]) > 24000, lines


def test_indexes_and_language_switch(pipewire, tmp_path: Path):
	done = run(tmp_path, """
		reached = []
		class Heard:
			def onIndex(self, synth, index):
				reached.append(index)
		heard = Heard()
		synthDriverHandler.synthIndexReached.register(heard.onIndex)
		synth.voice = "Noémie"
		speech.speak(["Bonjour", IndexCommand(1), "tout le monde", BreakCommand(200), IndexCommand(2)])
		print("silent", waitUntilSilent())
		print("indexes", ",".join(map(str, reached)))
		print("bytes", sum(fed))
	""", pipewire)
	lines = dict(line.split(" ", 1) for line in done.stdout.splitlines() if " " in line)
	assert lines.get("silent") == "True", done.stdout + done.stderr
	assert lines["indexes"] == "1,2", lines
	assert int(lines["bytes"]) > 24000, lines
