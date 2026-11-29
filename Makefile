# phonon-linux: Phonon speech for Linda and Speech Dispatcher.
#
#   make native      libptts_ffi.so from xn-ptts and phononNVDA's patches (needs cargo, glslc)
#   make data        the model and voices into build/data/phonon, from phononNVDA's signed release
#   make speechd     build/speechd/sd_phonon
#   make addon       dist/phonon-<version>-linux.<n>-x86_64.nvda-addon for Linda
#   make package     dist/phonon-speechd-x86_64.tar.gz: sd_phonon, libraries, model and install.sh
#   make check       unit, native and Speech Dispatcher protocol tests
#   make test-linda  the add-on as Linda's synth in Linda's sandboxed rig (LINDA=../linda)
#   make install     sd_phonon, its library, configuration and model under PREFIX (default /usr/local)
#   make install-user the same for the current user, where Speech Dispatcher 0.12 autodetects it

PREFIX     ?= /usr/local
LIBDIR     ?= $(PREFIX)/lib64
PHONON_LIBDIR ?= $(LIBDIR)/phonon
MODULEDIR  ?= $(PREFIX)/libexec/speech-dispatcher-modules
CONFDIR    ?= $(PREFIX)/etc/speech-dispatcher/modules
DATADIR    ?= $(PREFIX)/share/phonon
DESTDIR    ?=

BUILD      := build
NATIVE     := $(BUILD)/native/libptts_ffi.so
# NVDA's pinned Sonic, which native/build.sh builds beside it.
SONIC      := $(BUILD)/native/libsonic.so
MODULE     := $(BUILD)/speechd/sd_phonon
DATA       := $(BUILD)/data/phonon

CC         ?= cc
CFLAGS     ?= -O2 -g
WARNINGS   := -std=c11 -Wall -Wextra -Wno-unused-parameter -Wshadow -Wformat=2
SPEECHD_CFLAGS := $(shell pkg-config --cflags speech-dispatcher 2>/dev/null)
SPEECHD_LIBS   := $(shell pkg-config --libs-only-L speech-dispatcher 2>/dev/null) -lspeechd_module
# The module finds libptts_ffi.so in PHONON_LIBDIR, in lib64/phonon beside a
# PREFIX/libexec/speech-dispatcher-modules install, or in the build tree.
RPATH      ?= $(PHONON_LIBDIR)

.PHONY: all native data speechd addon check test-unit test-native test-speechd test-linda package install install-user uninstall uninstall-user clean

all: speechd addon

native: $(NATIVE)
$(NATIVE): native/build.sh
	native/build.sh

data:
	scripts/fetch-data.sh

speechd: $(MODULE)
$(MODULE): speechd/phonon.c speechd/voices.h speechd/spd_audio.h $(NATIVE)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(WARNINGS) -Ispeechd -I$(BUILD)/native $(SPEECHD_CFLAGS) speechd/phonon.c \
	    -L$(BUILD)/native -Wl,-rpath,$(RPATH) -Wl,-rpath,'$$ORIGIN/../../lib64/phonon' \
	    -Wl,-rpath,'$$ORIGIN/../native' \
	    -lptts_ffi $(SPEECHD_LIBS) -lsonic -lm -o $@

speechd/voices.h: scripts/gen-voices.py upstream/phononNVDA/addon/synthDrivers/phononLocal/_voice_languages.py
	python3 -I scripts/gen-voices.py

addon: $(NATIVE)
	python3 -I linda/build.py

package: $(MODULE)
	scripts/package-speechd.sh

check: test-unit test-native test-speechd

test-unit:
	python3 -I -m unittest discover -s tests -p 'test_linda*.py' -v

test-native: $(NATIVE)
	python3 -I -m unittest discover -s tests -p 'test_native*.py' -v

test-speechd: $(MODULE)
	python3 -I tests/speechd_protocol.py $(MODULE)

# Linda's sandboxed rig, from a Linda checkout beside this one (or LINDA=/path).
LINDA ?= ../linda
test-linda: addon
	tests/linda-rig.sh $(LINDA)

install: $(MODULE)
	install -d $(DESTDIR)$(PHONON_LIBDIR) $(DESTDIR)$(MODULEDIR) $(DESTDIR)$(CONFDIR)
	install -m 0755 $(NATIVE) $(DESTDIR)$(PHONON_LIBDIR)/libptts_ffi.so
	install -m 0755 $(SONIC) $(DESTDIR)$(PHONON_LIBDIR)/libsonic.so
	install -m 0755 $(MODULE) $(DESTDIR)$(MODULEDIR)/sd_phonon
	@# An existing phonon.conf holds the user's settings, so it is kept.
	[ -e $(DESTDIR)$(CONFDIR)/phonon.conf ] || install -m 0644 speechd/phonon.conf $(DESTDIR)$(CONFDIR)/phonon.conf
	@if [ -f $(DATA)/model.safetensors ]; then \
	    install -d $(DESTDIR)$(DATADIR)/voices && \
	    install -m 0644 $(DATA)/config.json $(DATA)/tokenizer.json $(DATA)/model.safetensors $(DESTDIR)$(DATADIR)/ && \
	    install -m 0644 $(DATA)/voices/*.safetensors $(DESTDIR)$(DATADIR)/voices/; \
	else echo "No model in $(DATA); run make data or set PhononModel in phonon.conf."; fi

uninstall:
	rm -f $(DESTDIR)$(MODULEDIR)/sd_phonon $(DESTDIR)$(CONFDIR)/phonon.conf \
	    $(DESTDIR)$(PHONON_LIBDIR)/libptts_ffi.so $(DESTDIR)$(PHONON_LIBDIR)/libsonic.so
	rm -rf $(DESTDIR)$(DATADIR)
	-rmdir $(DESTDIR)$(PHONON_LIBDIR)

USER_PREFIX := $(HOME)/.local
USER_VARS = PREFIX=$(USER_PREFIX) LIBDIR=$(USER_PREFIX)/lib64 \
	MODULEDIR=$(USER_PREFIX)/libexec/speech-dispatcher-modules \
	CONFDIR=$${XDG_CONFIG_HOME:-$(HOME)/.config}/speech-dispatcher/modules \
	DATADIR=$${XDG_DATA_HOME:-$(USER_PREFIX)/share}/phonon

install-user: $(MODULE)
	$(MAKE) install $(USER_VARS)
	@echo "Installed. Speech Dispatcher lists the phonon module after it next starts."

uninstall-user:
	$(MAKE) uninstall $(USER_VARS)

clean:
	rm -rf $(BUILD)/speechd $(BUILD)/linda dist
