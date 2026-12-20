# Changelog

## Unreleased

The GTK client’s desktop ID is now `io.github.coxackie.Tonewood`. You may
need to pin the launcher again. If the Shell menu no longer opens the client,
sign out and back in to reload the extension. Audio settings are unchanged.

## 0.1.0 — First public beta

Tonewood processes stereo playback across applications, with or without a GUI.
It [requires](GUIDE.md#requirements) PipeWire 1.6.8 or newer and WirePlumber
0.5.17 or newer.

### Packages

The [x86-64 packages](packaging/README.md) target Arch Linux, Fedora 45
and Ubuntu 26.10. Choose `tonewood` for headless use or add the matching
`tonewood-gtk` package for the desktop. So far, [desktop testing](docs/VALIDATION.md#distribution-coverage)
has been on Arch Linux. Fedora and Ubuntu were tested in isolated sessions.

### Playback

- Process stereo playback at 44.1 or 48 kHz with PipeWire and WirePlumber.
  Follow the desktop output or use a fixed route from the command line.
- Remember effects and bypass per recognised output, profile and connector.
  Share named presets between outputs and exclude individual applications.
- Combine Parametric and 10-Band EQ, import AutoEq profiles, or load mono,
  stereo and true-stereo impulse responses with adjustable mix.
- Adjust Dynamic Compression, Input Gain, Harmonic Warmth, Dynamic Bass,
  Crossfeed, Stereo Tools and the Output Limiter independently.

### Controls

- Use [`tonewoodctl`](CONTROL.md) for every audio control, preset and status
  query. The engine runs without a graphical session or resident controller.
- Adjust effects with the optional GTK client and close it without interrupting
  processing. GNOME Shell 51 users can also enable the top-bar menu.
- Opt in to [Start at Login](packaging/README.md#start-at-login) through a
  systemd user service. Standalone operation remains available.

### Known limitations

Starting or switching can interrupt playback. During interrupted switches,
isolated tests occasionally recorded a single block with one channel missing.
See [known limitations](ROADMAP.md#known-limitations). Bypassing or excluding
an app also removes attenuation and limiting; lower the volume first.
