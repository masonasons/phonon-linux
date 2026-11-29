# Phonon for Linux

Gradium's offline multilingual Phonon speech on Linux, in two forms:

- **A Linda add-on**: [phononNVDA](https://github.com/OnjLouis/phononNVDA)'s add-on for
  [Linda](https://github.com/Mudb0y/linda), the Linux port of NVDA, with a small Linux patch.
- **A Speech Dispatcher module**, `sd_phonon`, for Orca, `spd-say`, and anything else that
  speaks through Speech Dispatcher.

Both use the same native engine as the Windows add-on: Gradium's
[xn-ptts](https://github.com/gradium-ai/xn-ptts) at the revision phononNVDA pins, with phononNVDA's
native patch series applied. That gives the same 102 voices in English, French, German, Spanish
and Portuguese, Vulkan GPU acceleration with CPU fallback, and NVDA's Sonic for rate and pitch.

phononNVDA is a git submodule in `upstream/phononNVDA`. Its add-on code, native patches and voice
catalogue are used directly, not copied, so upstream changes reach both forms by updating the
submodule.

## Requirements

- x86-64 with AVX2 (x86-64-v3), as on Windows.
- To build: Rust 1.85 or later, `glslc`, a C compiler, `git`, `curl`, and Speech Dispatcher's
  headers. On Fedora:
  `sudo dnf install rust cargo glslc speech-dispatcher-devel vulkan-loader-devel`.
- At run time: a Vulkan driver for GPU speech (optional) and Speech Dispatcher 0.12 for the module.

## Building

```sh
git clone --recurse-submodules <this repository>
make native   # libptts_ffi.so and libsonic.so in build/native
make data     # model and voices in build/data/phonon
make speechd  # build/speechd/sd_phonon
make addon    # dist/phonon-<version>-linux.<n>-x86_64.nvda-addon
make check    # unit, native and Speech Dispatcher protocol tests
```

`make data` downloads phononNVDA's release package and checks its update manifest against the RSA key
in phononNVDA's own updater, then checks the package against the manifest's SHA-256. Only then does it
extract `data/phonon/`. To take the files from Gradium instead, run
`scripts/fetch-data.sh --huggingface`. The model repository is gated, so you must accept its terms and
set `HF_TOKEN`. The tensors are identical either way.

## Speech Dispatcher

```sh
make install-user   # into ~/.local, where Speech Dispatcher 0.12 finds user modules
# or
sudo make install   # PREFIX=/usr/local by default
```

Speech Dispatcher detects `phonon` automatically the next time it starts. If your `speechd.conf`
lists modules with explicit `AddModule` lines, add this one:

```
AddModule "phonon" "sd_phonon" "phonon.conf"
```

Then run `spd-say -o phonon "Hello"`. In Orca, choose the phonon synthesizer.

Settings are in `phonon.conf` (`~/.config/speech-dispatcher/modules/` for a user install):

| Setting                | Default | Meaning |
|------------------------|---------|---------|
| `PhononModel`          | searched | Model folder; otherwise `$PHONON_MODEL`, `$XDG_DATA_HOME/phonon`, then `phonon/` in `$XDG_DATA_DIRS` |
| `PhononUseGPU`         | `1`     | Use a Vulkan GPU if one can speak; fall back to the CPU otherwise |
| `PhononGPUAdapter`     | `auto`  | A Vulkan device UUID (32 hex digits) |
| `PhononVoiceVariation` | `0.3`   | Sampling temperature, as the add-on's Voice variation: 0.1 Less, 0.3 Default, 0.7 More |

How the module maps Speech Dispatcher's settings:

- **Rate, pitch and volume** go through Sonic, with the add-on's rate curve (half to triple speed).
- **Voices:** every built-in voice is listed with its language, e.g. `Freya` `en-GB` `female`.
  `synthesis_voice` picks a voice by name. Otherwise the language and the voice type (`male1`,
  `female2`, and so on) pick one. The English character voices are offered by name only.
- **SSML:** `<mark>` index marks are reported in order with the audio, and `<break time>` becomes
  silence. Other tags are dropped.
- **Spelling and keys:** spelling mode and `CHAR`/`KEY` messages are spoken. Sound icons are left to
  the server.
- **Leading silence:** as with NVDA's leading-silence trim, each message starts at its first audible
  sample.

## Linda

Install the `.nvda-addon` from `dist/` the usual way: Tools > Add-on store > Install from external
source, or `linda path/to/phonon-....nvda-addon`. Then restart Linda and choose Phonon in the
Select Synthesizer dialog (NVDA+Control+S).

The Linux patch (`linda/linux.patch`) changes only what Windows does differently, behind
`sys.platform` checks:

- It loads `libptts_ffi.so` and `libvulkan.so.1` instead of the Windows DLLs, and checks for the
  CPU's x86-64-v3 features in `/proc/cpuinfo`.
- It bundles `libsonic.so`, built from the Sonic commit NVDA pins. Linda keeps NVDA's
  `synthDrivers/_sonic.py`, which looks for a `sonic.dll` that Linux does not have. The bundled copy
  is used only when that file is missing.
- It hides the updater. phononNVDA's signed releases are Windows builds, so the Linux add-on never
  checks for them.
- Help opens the manual with Linda's `startfile`.

`make test-linda` runs the add-on as Linda's synthesizer inside a Linda checkout's sandboxed rig.
The rig has its own PipeWire, and Linda's audio checks confirm that speech is heard within a second
and that the end is reported only after the last audio is heard. To change the patch, run
`scripts/edit-patch.sh`, edit the files under `build/patch/b/addon`, then run
`scripts/edit-patch.sh --save`.

## Layout

- `native/build.sh`: builds `xn-ptts` with phononNVDA's patches, plus Sonic.
- `scripts/fetch-data.sh`: downloads the model and voices.
- `scripts/gen-voices.py`: writes `speechd/voices.h` from phononNVDA's voice groups and Gradium's
  catalogue.
- `speechd/`: the module, its configuration, and the header shim Speech Dispatcher 0.12 needs.
- `linda/`: the Linux patch and the add-on packager.
- `tests/`: unit tests on phononNVDA's NVDA stand-ins, native tests, the module protocol test, and
  the Linda rig test.

## Licences

The add-on code and `sd_phonon` are GPL-2.0-or-later, as phononNVDA is. The native patches and
xn-ptts are MIT OR Apache-2.0, and Sonic is Apache-2.0. The model and voices are Gradium's, under the
licences in phononNVDA's `addon/doc/en/Licenses`. `speechd/voices.h` holds voice and locale facts
from Gradium's catalogue (see phononNVDA's `CATALOGUE-LICENSE.txt`). Phonon for NVDA is by Andre Louis.
