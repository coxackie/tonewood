# Changelog

## 0.1.1 — Public beta

This update improves output switching and recovery and adds an optional
pause requirement for complex bypass and restore operations.

### Output switching and recovery

- Follow now rechecks missing effect controls if playback starts while it
  applies an output’s settings. The output stays disconnected until the
  running chain is verified.
- If a Bluetooth output reports a sound card, Tonewood no longer recalls
  settings until it can identify the card and determine the connector state.
- Fixed-route edits and verification stop if Tonewood observes a connector
  change, even if the original connector returns. The GNOME Shell middle-click
  shortcut ignores a stale output or bypass state.
- You can now turn off **System Output** in GTK when a pending Follow route
  needs recovery. Tonewood validates runtime settings before using them to
  delete an impulse response during cleanup.

### Presets and preferences

- **Preferences → General → Playback** now offers **Pause for Complex Bypass
  Changes**. This optional [bypass guard](CONTROL.md#bypass-guard) is
  off by default. Enable it for all outputs with `tonewoodctl bypass-guard enable`
  or in GTK. Bypass still removes all processing.
- If the controller cannot read existing preferences, it warns and skips
  the update instead of overwriting them. GTK now ignores relative
  `XDG_CONFIG_HOME` paths, just like the controller.
- Selecting the default Warmth intensity while the effect is off no longer
  marks an otherwise unchanged preset as modified. `tonewoodctl presets`
  reports a failure if it cannot finish writing the list.

### Upgrading

- The GTK client’s desktop ID is now `io.github.coxackie.Tonewood`. You may
  need to pin the launcher again. If the Shell menu no longer opens the client,
  sign out and back in to reload the extension.
- Existing audio settings need no migration. Engine protocol `0.8` is
  unchanged. A running engine keeps its existing code and Follow helper
  until the [next activation](CONTROL.md#package-updates).
- Building from source now requires C23 with `<stdckdint.h>` and `<stdbit.h>`.

### Playback precaution

**Pause playback before bypassing or restoring multiple effects.** Tonewood
now removes Input Gain and Output Limiter last, even with the guard off.
Other effects can still change one at a time, briefly making the output
louder than either bypass or the complete chain. If interrupted, keep playback
paused and [check the route](CONTROL.md#failure-and-recovery) before continuing.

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
