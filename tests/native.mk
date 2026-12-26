# This makefile runs in /tmp in a disposable namespace. Reuse the production
# targets so the tests exercise the real build, including private plugins.
include Makefile

TEST_DEPS := 'glib-2.0 >= 2.80' gio-2.0 json-c sndfile
TEST_CC = $(CC) $(WARN) -O2 -D_GNU_SOURCE $(PROTOCOL_FLAG) $(VERSION_FLAG) $(call pkg,--cflags $(TEST_DEPS))
COMMON := $(addprefix build/,test.o graph.o audio.o eq.o policy.o cost.o)

build/%.o: /tests/%.c | build
	$(TEST_CC) -c $< -o $@

build/check-%: /tests/check-%.c $(COMMON) | engine build/frames build/continuity
	$(TEST_CC) $^ -o $@ $(call pkg,--libs $(TEST_DEPS)) -lm

build/check-outputs: /tests/outputs.c | build
	$(CC) $(WARN) -O2 $< -o $@ $(call pkg,--cflags --libs $(PW_DEPS))

build/check-bass: /tests/bass.c build/dynamic-bass.so
	$(CC) $(WARN) -O2 $< ./build/dynamic-bass.so -o $@ -lm

build/frames build/continuity build/systemctl build/stereo build/peak: build/%: /tests/%.c | build
	$(CC) $(WARN) -O2 $< -o $@ -lm
build/impulse: /tests/impulse.c | build
	$(CC) $(WARN) -O2 $< -o $@ $(call pkg,--cflags --libs sndfile) -lm
build/crossfeed: /tests/crossfeed.c | build
	$(CC) $(WARN) -O2 $< -o $@ $(call pkg,--cflags --libs libbs2b) -lm
build/decode: /tests/follow-frames.c | build
	$(CC) $(WARN) -O2 $< -o $@ -lm
build/probe: /tests/follow.c
build/card: /tests/card.c
build/reference: /tests/reference.c
build/probe build/card build/reference: | build
	$(CC) $(WARN) -O2 $< -o $@ $(call pkg,--cflags --libs $(PW_DEPS))

build/interrupt: $(CONTROLLER) /tests/interrupt.c | build
	$(CC) $(WARN) -O2 $(VERSION_FLAG) $(PROTOCOL_FLAG) $^ -o $@ -Wl,--wrap=rename,--wrap=submit,--wrap=reset_progress $(call pkg,--cflags --libs $(PW_DEPS) sndfile) -lm
build/capacity build/connector: build/%: /tests/%.c $(filter-out src/control.c,$(CONTROLLER)) | build
	$(CC) $(WARN) -O2 $(VERSION_FLAG) $(PROTOCOL_FLAG) $^ -o $@ $(call pkg,--cflags --libs $(PW_DEPS) sndfile) -lm

build/gui-test: /tests/gui.c gui/client.c gui/equalizer.c gui/graphic.c gui/response.c gui/preferences.c gui/applications.c build/resources.c
	$(CC) $(WARN) -O2 $^ -o $@ $(call pkg,--cflags --libs $(GTK_DEPS)) -lm
build/applications-test: /tests/applications-gtk.c gui/client.c gui/preferences.c gui/applications.c build/resources.c
	$(CC) $(WARN) -O2 $^ -o $@ $(call pkg,--cflags --libs $(GTK_DEPS)) -lm

build/check-chain build/check-host build/check-controller build/check-reliability: build/chain.o
build/check-autostart: | build/systemctl
build/check-gui: | gui build/gui-test build/systemctl
build/check-applications build/check-controller build/check-chain build/check-upgrade: | build/reference
build/check-follow build/check-lifecycle build/check-reliability: build/switch.o
build/check-follow: | build/card build/probe build/decode build/interrupt build/reference build/connector
build/check-lifecycle: | build/decode build/interrupt
build/check-transitions build/check-profiles build/check-storage: | build/interrupt
build/check-capacity: | build/capacity
build/check-stereo: | build/stereo
build/check-crossfeed: | build/crossfeed
build/check-convolution: | build/impulse
build/check-peak: | build/peak
