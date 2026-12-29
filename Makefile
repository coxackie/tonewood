# SPDX-License-Identifier: GPL-3.0-only
DISPLAY_NAME := Tonewood
VERSION := 0.1.1
# Use 1 for the first stable release. Otherwise bump only for incompatible
# engine/controller, graph, private plugin or storage changes (see ARCHITECTURE.md).
ENGINE_PROTOCOL := 0.8
APP_ID := io.github.coxackie.Tonewood
ENGINE := tonewood
CTL := $(ENGINE)ctl
GUI := $(ENGINE)-gtk
PREFIX ?= /usr/local
LIBDIR := $(PREFIX)/lib/$(ENGINE)
EXTENSION := $(ENGINE)@local
EXTDIR := $(PREFIX)/share/gnome-shell/extensions/$(EXTENSION)
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2
CSTD := -std=c23
WARN := $(CSTD) -Wall -Wextra -Werror
PW_DEPS := 'libpipewire-0.3 >= 1.6.8' libspa-0.2
GTK_DEPS := 'gtk4 >= 4.18' 'libadwaita-1 >= 1.7' 'glib-2.0 >= 2.80' gio-2.0 gio-unix-2.0 gobject-2.0 cairo pango pangocairo
# Query only the requested target's dependencies. A failed $(shell ...) alone returns empty flags.
pkg = $(shell $(PKG_CONFIG) $(1))$(if $(filter 0,$(.SHELLSTATUS)),,$(error $(PKG_CONFIG) failed for $(1)))
VERSION_FLAG := -DAPP_VERSION='"$(VERSION)"'
PROTOCOL_FLAG := -DENGINE_PROTOCOL='"$(ENGINE_PROTOCOL)"'
BRANDING := $(VERSION_FLAG) -DDISPLAY_NAME='"$(DISPLAY_NAME)"' -DAPP_ID='"$(APP_ID)"'
CONTROLLER := src/control.c src/applications.c src/autostart.c src/outputs.c src/effects.c src/graphs.c src/autoeq.c src/presets.c src/transition.c
BUILD := build

.PHONY: engine gui print-version install install-gui install-gnome clean
engine: $(BUILD)/$(ENGINE) $(BUILD)/$(CTL) $(BUILD)/sample-limiter.so $(BUILD)/dynamic-bass.so
gui: engine $(BUILD)/$(GUI) $(BUILD)/$(APP_ID).desktop

print-version:
	@printf '%s\n' '$(VERSION)'

# Package production sources only, never test fixtures or build outputs.
DIST_NAME := $(ENGINE)-$(VERSION)
DIST_DIR ?= $(BUILD)
DIST_ARCHIVE := $(DIST_DIR)/$(DIST_NAME).tar.gz
DIST_FILES = Makefile CONTROL.md LICENSE THIRD_PARTY.md $(wildcard src/*.[ch] gui/*.[ch] gui/*.ui) \
             gui/style.css gui/resources.xml gui/Geezer-LICENSE data/application.desktop.in data/icon.svg \
             data/wave-symbolic.svg data/session.service.in data/90-tonewood.conf data/tonewood-exclusions.lua \
             gnome/controller.js gnome/extension.js gnome/bypass-symbolic.svg gnome/metadata.json.in

.PHONY: distdir dist
distdir:
	mkdir -p "$(DESTDIR)"
	cp --parents $(DIST_FILES) "$(DESTDIR)/"

dist:
	mkdir -p $(dir $(DIST_ARCHIVE))
	tar --format=gnu --mtime=@0 --owner=0 --group=0 --numeric-owner --mode=0644 \
	    --transform='s,^,$(DIST_NAME)/,' -I 'gzip -n' -cf $(DIST_ARCHIVE).tmp $(sort $(DIST_FILES))
	mv $(DIST_ARCHIVE).tmp $(DIST_ARCHIVE)
	sha256sum $(DIST_ARCHIVE)

# Render the three native recipes against the same release asset, not a GitHub snapshot.
PKGREL := 1
.PHONY: package-inputs
package-inputs: dist
	@set -eu; export LC_ALL=C; \
	out="$(BUILD)/packaging"; \
	epoch=$${SOURCE_DATE_EPOCH:-$$(git --no-pager log -1 --format=%ct)}; \
	rpm_date=$$(date -u -d "@$$epoch" '+%a %b %d %Y'); \
	deb_date=$$(date -u -d "@$$epoch" -R); \
	hash=$$(sha256sum < "$(DIST_ARCHIVE)"); hash=$${hash%% *}; \
	mkdir -p "$$out/arch" "$$out/fedora" "$$out/debian"; \
	printf '%s  %s\n' "$$hash" '$(notdir $(DIST_ARCHIVE))' > "$$out/source.sha256"; \
	render() { sed -e 's/@VERSION@/$(VERSION)/g' -e 's/@PKGREL@/$(PKGREL)/g' \
	  -e "s/@SHA256@/$$hash/g" -e "s/@RPM_DATE@/$$rpm_date/g" -e "s/@DEB_DATE@/$$deb_date/g" "$$1" > "$$2"; }; \
	render packaging/arch/PKGBUILD.in "$$out/arch/PKGBUILD"; \
	render packaging/fedora/tonewood.spec.in "$$out/fedora/tonewood.spec"; \
	render packaging/debian/changelog.in "$$out/debian/changelog"; \
	install -m644 packaging/debian/control packaging/debian/copyright packaging/debian/tonewood-gtk.links "$$out/debian/"; \
	install -m755 packaging/debian/rules "$$out/debian/"

$(BUILD):
	mkdir -p $@

$(BUILD)/sample-limiter.so: src/limiter.c
$(BUILD)/dynamic-bass.so: src/bass.c
$(BUILD)/sample-limiter.so $(BUILD)/dynamic-bass.so: Makefile | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $(PROTOCOL_FLAG) -fPIC -shared $(filter %.c,$^) $(LDFLAGS) -o $@ -lm

$(BUILD)/$(ENGINE): src/host.c src/follow.c src/outputs.c src/graphs.c src/route.h src/effects.h src/bands.h src/stereo.h src/follow.h src/outputs.h Makefile | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $(BRANDING) $(PROTOCOL_FLAG) $(filter %.c,$^) $(LDFLAGS) -o $@ $(call pkg,--cflags --libs $(PW_DEPS)) -lm -ldl

$(BUILD)/$(CTL): $(CONTROLLER) src/applications.h src/autostart.h src/route.h src/outputs.h src/effects.h src/bands.h src/stereo.h src/transition.h Makefile | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $(VERSION_FLAG) $(PROTOCOL_FLAG) $(CONTROLLER) $(LDFLAGS) -o $@ $(call pkg,--cflags --libs $(PW_DEPS) sndfile) -lm

$(BUILD)/resources.c: gui/resources.xml gui/window.ui gui/preferences.ui gui/style.css | $(BUILD)
	glib-compile-resources --sourcedir=gui --generate-source --target=$@ $<

$(BUILD)/$(GUI): gui/main.c gui/client.c gui/equalizer.c gui/graphic.c gui/response.c gui/gain.c gui/preferences.c gui/applications.c $(BUILD)/resources.c gui/applications.h gui/equalizer.h gui/client.h gui/gain.h gui/preferences.h src/bands.h src/stereo.h Makefile
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $(BRANDING) $(filter %.c,$^) $(LDFLAGS) -o $@ $(call pkg,--cflags --libs $(GTK_DEPS)) -lm

compile_flags.txt: Makefile
	printf '%s\n' $(CSTD) $(call pkg,--cflags $(PW_DEPS) sndfile) $(BRANDING) $(PROTOCOL_FLAG) > $@

gui/compile_flags.txt: Makefile
	printf '%s\n' $(CSTD) $(BRANDING) $(call pkg,--cflags $(GTK_DEPS)) > $@

$(BUILD)/$(APP_ID).desktop: data/application.desktop.in Makefile | $(BUILD)
	sed -e 's/@DISPLAY_NAME@/$(DISPLAY_NAME)/g' -e 's/@APP_ID@/$(APP_ID)/g' -e 's/@GUI@/$(GUI)/g' $< > $@

install: engine data/session.service.in data/tonewood-exclusions.lua data/90-tonewood.conf
	install -Dm755 -t "$(DESTDIR)$(LIBDIR)" $(BUILD)/$(ENGINE) $(BUILD)/$(CTL) $(BUILD)/sample-limiter.so $(BUILD)/dynamic-bass.so
	install -d "$(DESTDIR)$(PREFIX)/bin"
	ln -sf ../lib/$(ENGINE)/$(CTL) "$(DESTDIR)$(PREFIX)/bin/$(CTL)"
	install -Dm644 CONTROL.md "$(DESTDIR)$(PREFIX)/share/doc/$(ENGINE)/CONTROL.md"
	install -Dm644 -t "$(DESTDIR)$(PREFIX)/share/licenses/$(ENGINE)" LICENSE THIRD_PARTY.md
	sed -e 's|@DISPLAY_NAME@|$(DISPLAY_NAME)|g' -e 's|@CONTROLLER@|$(PREFIX)/bin/$(CTL)|g' data/session.service.in > $(BUILD)/$(ENGINE).service
	install -Dm644 $(BUILD)/$(ENGINE).service "$(DESTDIR)$(PREFIX)/lib/systemd/user/$(ENGINE).service"
	install -Dm644 -t "$(DESTDIR)$(PREFIX)/share/wireplumber/scripts" data/tonewood-exclusions.lua
	install -Dm644 -t "$(DESTDIR)$(PREFIX)/share/wireplumber/wireplumber.conf.d" data/90-tonewood.conf

install-gui: $(BUILD)/$(GUI) $(BUILD)/$(APP_ID).desktop
	install -Dm755 $(BUILD)/$(GUI) "$(DESTDIR)$(LIBDIR)/$(GUI)"
	install -Dm644 -t "$(DESTDIR)$(PREFIX)/share/licenses/$(GUI)" LICENSE gui/Geezer-LICENSE
	install -d "$(DESTDIR)$(PREFIX)/bin"
	ln -sf ../lib/$(ENGINE)/$(GUI) "$(DESTDIR)$(PREFIX)/bin/$(GUI)"
	install -Dm644 -t "$(DESTDIR)$(PREFIX)/share/applications" $(BUILD)/$(APP_ID).desktop
	install -Dm644 data/icon.svg "$(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps/$(APP_ID).svg"
	install -Dm644 data/wave-symbolic.svg "$(DESTDIR)$(PREFIX)/share/icons/hicolor/symbolic/apps/$(APP_ID)-symbolic.svg"

install-gnome:
	install -Dm644 -t "$(DESTDIR)$(EXTDIR)" LICENSE gnome/*.js gnome/bypass-symbolic.svg data/wave-symbolic.svg
	sed -e 's/@UUID@/$(EXTENSION)/g' -e 's/@DISPLAY_NAME@/$(DISPLAY_NAME)/g' \
	    -e 's|@LIBDIR@|$(LIBDIR)|g' -e 's/@APP_ID@/$(APP_ID)/g' gnome/metadata.json.in > "$(DESTDIR)$(EXTDIR)/metadata.json"

# Use a fresh private graph for each suite. Keep optional desktops, delegated
# cgroups and the sustained switching stress test out of the headless gate.
.PHONY: check check-gui check-gnome check-supervision check-stress
check:
	@set -e; for suite in outputs bass autostart host controller storage profiles eq chain \
		transitions stereo crossfeed convolution peak dynamic warmth compression capacity \
		handoff applications upgrade; do \
		echo "== $$suite =="; sh tests/run-isolated "$$suite"; \
	done
	sh tests/run-isolated compression --edits
	sh tests/run-isolated follow engine matrix storage notifications gain recovery connectors faults restarts unavailable
	sh tests/run-isolated reliability --clocks --sustained

check-gui:
	sh tests/run-isolated gui
	sh tests/run-isolated applications --gui

check-gnome:
	sh tests/run-isolated gnome

check-supervision:
	sh tests/run-isolated supervision

check-stress:
	sh tests/run-isolated lifecycle --long

clean:
	rm -rf build
