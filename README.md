# Tonewood

Tonewood is a **lightweight PipeWire audio engine for Linux**. It applies
stereo effects across your music player, browser and other apps, with or
without a graphical interface.

Give your headphones a little more bass and leave your speakers flat.
Switch outputs in your usual sound settings and Tonewood automatically
recalls the settings for each device.

**[Install](#install)** · [Build from source](#build-from-source) · [User guide](GUIDE.md) · [Command line](CONTROL.md)

## The engine and command line

`tonewood` uses PipeWire’s native filters for most effects, including
[EQ](CONTROL.md#parametric-eq) and [convolution](CONTROL.md#impulse-responses).
WirePlumber routes playback to the output you choose. The engine runs
without GTK or a display. You can [start it at login](CONTROL.md#start-at-login)
with systemd, or run it only when you want it.

- Import a parametric EQ profile for your headphones, then fine-tune the
  sound with the 10-band equaliser without changing the original correction.
- Add harmonic warmth, bring out the bass or load a room impulse response.
- On headphones, use crossfeed to soften the separation between left and right.
- Save presets to share between devices. [Exclude your calling app](packaging/README.md#application-exclusions)
  to keep effects on for music but off for calls.

[`tonewoodctl`](CONTROL.md) gives you every audio control from the terminal.
Use it to start and stop processing, adjust effects, manage presets or check
what’s active. Scripts and other clients use the same interface. Once you’ve
made an adjustment, only `tonewood` needs to keep running.

## The GTK client

`tonewood-gtk` is an optional GTK4 and libadwaita interface to `tonewoodctl`.
Open it to adjust your sound, then close it. The GUI process exits completely
while the engine continues processing audio.

![Tonewood’s GTK client showing the Late Night headphone preset in light mode and the 10-band equaliser with its response curve in dark mode](screenshots/tone-and-equaliser.webp)

The [three tabs](GUIDE.md#gtk-controls) put EQ and bass under **Tone**,
headphone crossfeed and stereo width under **Spatial**, and compression,
input gain and the output limiter under **Levels**. On GNOME Shell 51, the
optional [top-bar menu](packaging/README.md#gnome-shell-top-bar) lets you
check the output or bypass effects without opening the window.

## Install

Check [GitHub Releases](https://github.com/coxackie/tonewood/releases) for the
**0.1.0 public beta**. Choose the [x86-64 packages](packaging/README.md)
for your distribution or [build from source](#build-from-source).

| Distribution | Installation options |
| --- | --- |
| Arch Linux | `.pkg.tar.zst` · AUR: [`tonewood`](https://aur.archlinux.org/packages/tonewood), [`tonewood-gtk`](https://aur.archlinux.org/packages/tonewood-gtk) |
| Fedora 45 | `.rpm` |
| Ubuntu 26.10 | `.deb` |

Install `tonewood` for the engine and command line. For the GTK client and
optional GNOME Shell extension, add the matching `tonewood-gtk` package.

**Only Arch Linux has been tested on a real desktop.** Fedora 45 and Ubuntu
26.10 passed [automated checks in isolation](docs/VALIDATION.md#distribution-coverage).
Stock Ubuntu 26.04 LTS is unsupported.

### Build from source

Tonewood supports stereo playback at **44.1 or 48 kHz** with PipeWire 1.6.8+
and WirePlumber 0.5.17+.

Install the [build dependencies](GUIDE.md#requirements), then run either command
in the source folder. Neither installs anything or starts processing.

**Headless:** build the engine and controller, then inspect your outputs.

```sh
make && ./build/tonewoodctl snapshot
```

**With GTK:** build the engine and open the graphical client.

```sh
make gui && ./build/tonewood-gtk
```

Before [starting processing](GUIDE.md#follow-system-output-safely), pause playback
and lower the volume. In GTK, turn on **System Output**, check the selected device
and resume at low volume. To stop processing, pause and turn off **System Output**.
Closing the window alone leaves your effects on.

App exclusions, Start at Login and the GNOME Shell extension require
[installed components](packaging/README.md). Switching outputs can briefly
interrupt playback. See [known limitations](ROADMAP.md#known-limitations).

[Release notes](CHANGELOG.md) · [Roadmap](ROADMAP.md) · [Architecture](ARCHITECTURE.md) · [Contributing](CONTRIBUTING.md)

## Acknowledgements

Thanks to the contributors behind [JamesDSP for Linux](https://github.com/Audio4Linux/JDSP4Linux)
and [EasyEffects](https://github.com/wwmm/easyeffects). JamesDSP inspired
Tonewood’s Dynamic Bass and simple on/off controls for each effect. We looked
to EasyEffects for ideas on remembering presets per output and letting
individual apps skip processing.

## Use of AI

Tonewood’s design, planning and implementation decisions are human-led.
AI tools are used extensively to write the code.

## Licence

Copyright © 2026 Tonewood contributors. You may redistribute and modify Tonewood
under the [GNU General Public License v3.0 (GPLv3)](LICENSE), version 3 only.
Tonewood comes without warranty.

This covers all original code, artwork and documentation. [Third-party material](THIRD_PARTY.md)
retains its original terms, including the [MIT notice](gui/Geezer-LICENSE)
for the controls adapted from Geezer.
