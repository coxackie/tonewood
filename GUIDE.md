# Tonewood user guide

[Overview](README.md) · [Install](README.md#install) · [Build](#build-and-run-from-the-checkout) ·
[First run](#follow-system-output-safely) · [GTK controls](#gtk-controls) ·
[Preferences](#preferences) · [Troubleshooting](#troubleshooting) · [Requirements](#requirements)

## Choose how to use it

- **Headless:** `tonewood` owns the audio route. Use [`tonewoodctl`](CONTROL.md)
  to start it, change effects, manage presets and inspect state. The controller
  exits after each command unless you request `watch`.
- **GTK:** `tonewood-gtk` uses the same controller. Opening the window never
  starts processing. Closing it releases the GUI and leaves playback unchanged.
- **GNOME Shell 51:** the [optional top-bar extension](packaging/README.md#gnome-shell-top-bar)
  shows the current output and controls activation and bypass. Middle-click
  the waveform to bypass or restore. **Open Tonewood** is available with GTK.
  The `tonewood-gtk` package bundles both clients without requiring GNOME
  Shell. They run independently.

## Build and run from the checkout

Check the [build requirements](#requirements) first.
These commands do not install anything or start processing:

```sh
make                                 # headless engine, controller and private plugins
./build/tonewoodctl --version        # release version, not the snapshot format
./build/tonewoodctl presets          # saved presets, offline
./build/tonewoodctl graphic-presets  # built-in 10-Band curves, offline
./build/tonewoodctl snapshot         # read-only; requires a local PipeWire session
```

For the optional GTK client, run `make gui` and `./build/tonewood-gtk`.
Keep the binaries and plugins together in `build/`. For an installed package,
use `tonewoodctl` instead of `./build/tonewoodctl`. Do not mix installations.

## Follow System Output safely

1. **Stop playback and lower the volume**, including on speakers that may take
   over if headphones disconnect. Choose the output in desktop sound settings.
2. Check `./build/tonewoodctl snapshot`. Only if `route` is `inactive`, turn on
   **System Output** in GTK or run `./build/tonewoodctl follow` once. Tonewood
   follows the effective desktop output without changing the default. WirePlumber
   decides which streams enter the route.
3. Check the output, gain, bypass and recalled effects in GTK or a fresh
   `snapshot` before playing at low volume. A new recognised output starts
   without effects. Follow supports FL/FR stereo at 44.1 or 48 kHz and can
   wait for a device. Starting or switching may briefly interrupt audio.
   If headphones disconnect, sound can continue through the speakers. The
   desktop and player decide whether playback pauses. Connecting headphones
   alone does not necessarily select them: check your desktop sound settings.

**Bypass** (`Ctrl+B`) keeps the route but skips **all** processing, including
Input Gain and the limiter. Volume can rise abruptly. Press again to restore
the selected effects, including changes made while bypassed. **Pause all audio
through Tonewood before bypassing or restoring multiple effects.** For example,
the convolver can boost the signal before the EQ preamp turns it down. Wait
for the change to finish. If it fails, keep playback paused and
[check the route](CONTROL.md#failure-and-recovery).

**Deactivate** to remove the route. Stop or mute playback first. Turn off
**System Output** or run `./build/tonewoodctl ROUTE deactivate`. Confirm
`inactive` and check ordinary playback at low volume. Deactivate before
rebuilding in place or uninstalling.

For [CLI commands](CONTROL.md#commands), replace these placeholders with
values from a successful, current `snapshot`:

| In System Output mode | Use |
| --- | --- |
| Stop the engine | The two-part `route` for `ROUTE deactivate` |
| Edit, bypass or restore | The three-part `binding`, e.g. `./build/tonewoodctl BINDING bypass` |

For example, in Follow mode `./build/tonewoodctl BINDING graphic warm` selects
Warm. Replace `BINDING` with the value you actually inspected, including both
colons. Read a fresh `snapshot` afterwards. An output change invalidates the
binding even if you switch back. Never replay an edit on a new binding.

Fixed CLI routes use `route` for all commands. Opening GTK shows an existing
fixed route without converting it. Switching off and on again starts Follow.
A failed snapshot is **not** proof of inactivity. [Check the state before retrying](CONTROL.md#failure-and-recovery).

## GTK controls

Start with one effect at low volume. Use its own switch to compare it with
and without processing while keeping the other effects and Input Gain in place.
The numbers on the tabs count enabled effects, not measured sound levels.

### Tone


- **[Dynamic Bass](CONTROL.md#dynamic-bass)** follows the bass line. Start at
  +5 dB. This is the maximum boost, not a constant increase in volume.
- **Equaliser:** use [Parametric](CONTROL.md#parametric-eq) for a headphone
  correction and [10-Band](CONTROL.md#ten-band-graphic-eq) for your own taste,
  or use either alone. The folder button imports supported AutoEq text files.
  A matching ten-band layout goes to 10-Band; other supported filters go to
  Parametric. The filename does not decide. Avoid applying the same correction
  twice through EQ and convolution. Boosts at the same frequency add up across
  both EQ layers. Check **Combined preview** before applying a large boost.
- **[Convolver](CONTROL.md#impulse-responses):** use the folder button for a
  mono, stereo or true-stereo WAV, including WAV-formatted `.irs` files.
  Check the author's channel order for four-channel files: LL, LR, RL, RR,
  input first. Expand the row to adjust **Mix**. At 0% you hear the signal
  entering the convolver, including any EQ. At 100% you hear the full response.
  Blending a delayed or inverted impulse can cancel some sounds.
- **[Harmonic Warmth](CONTROL.md#harmonic-warmth)** adds harmonics, especially
  on louder notes. **Intensity** starts at +6 dB. Higher settings can sound
  rough on chords. Use the switch to turn it off; 0 dB still adds harmonics.

In **10-Band**, choose one of [eight curves](CONTROL.md#built-in-graphic-presets)
or **Custom** to recall your own. Sliders apply on release. Editing a curve
replaces Custom; selecting a built-in alone does not. **Parametric** changes
wait for **Apply** or **Discard**, even if you switch tabs. Discarding a draft
will not undo applied 10-Band changes.

The solid curve includes the EQ preamp. A dashed line shows the filters alone
when the preamp is nonzero. **Combined preview** adds the other enabled layer's
applied settings. This is a prediction, even during bypass, not a live meter.
Neither curve includes Input Gain or other effects.

### Spatial

**[Crossfeed](CONTROL.md#crossfeed)** sends a little of each channel to the
opposite ear. Try it on headphones with an instrument far to one side. Compare
Subtle, Medium and Strong. Hover over the selector for the underlying profiles.

In **[Stereo Tools](CONTROL.md#stereo-tools)** set Width to 0% for mono, 100%
for normal stereo or higher to widen the image. At 200% peaks can rise by
about 6 dB. Balance reduces one side. Open **Advanced** to swap left and right,
delay a side or invert its polarity (flip the waveform upside down). Inverting
one side can make centred sounds disappear in mono.

### Levels

- **[Dynamic Compression](CONTROL.md#dynamic-compression)** softens louder
  passages. Start at −24 dBFS. Move right for stronger compression, left for
  less. It affects the whole mix, not just dialogue.
- **Input Gain** turns down the signal after compression, before Warmth,
  Bass and EQ. Lower it to leave room for boosts. An **EQ preamp** instead
  belongs to one EQ layer and turns off with it. Both preamps can be active.
- **[Output Limiter](CONTROL.md#output-limiter)** comes last. Its initial
  ceiling is −1 dBFS. It catches sample peaks, not true peaks. The number is a
  setting, not a meter. Turning it off or bypassing can raise the volume.

The [processing order](docs/AUDIO-PROCESSING.md#signal-path-and-capacity) is
fixed, regardless of the order in which you turn on the effects.

### Settings and presets

Each recognised output, playback profile and connector remembers [its own
settings](CONTROL.md#storage), including bypass and disabled effects. There is
no need to save a preset just to remember your headphones. A wired jack cannot
tell which passive headphones are plugged into it.

A **named preset** shares the whole chain between outputs without changing the
device, routing or master bypass. Pause playback before loading one. **Modified**
means the current settings differ from the saved preset. Reloading discards
those changes. Use **Save** (`Ctrl+S`) to update it or **Save As**
(`Ctrl+Shift+S`) to create another. The menu beside Save also offers Rename
and Delete. A 10-Band curve changes only the graphic EQ, not the whole preset.

Use `Ctrl+R` to refresh after external edits and `Ctrl+?` for all shortcuts.

## Preferences

Open **Preferences** with `Ctrl+,`.

- **General → Appearance:** Color style and Accent color follow the desktop
  by default. High Contrast overrides custom accents. These GTK-only choices
  work offline and are saved in `$XDG_CONFIG_HOME/tonewood/gtk.conf`. Like the
  engine, the GTK client uses `$HOME/.config` when `XDG_CONFIG_HOME` is unset,
  empty or relative.
- **General → Playback → Pause for Complex Bypass Changes:** off by default.
  Turn it on to block live bypass and restore across multiple
  processing graphs or when current effects cannot be confirmed. You can
  still switch a single graph, such as both EQ layers together, plus Input
  Gain and Output Limiter. Tonewood never pauses players for you. This applies
  to all outputs, including changes from the Shell menu and
  [`tonewoodctl`](CONTROL.md#bypass-guard). If a change is blocked, choose
  **Preferences** in the dialog or click the Shell notification to open this
  page. Opening it does not change the setting or retry the switch.
- **General → Startup → Start at Login:** off by default. Enable it to start
  System Output at the next graphical login without GTK. Changing it does not
  start or stop the current engine. While enabled, installed clients also use
  `tonewood.service` for manual System Output starts. Checkout builds, custom
  remotes and fixed routes stay standalone. See [`tonewoodctl autostart`](CONTROL.md#start-at-login).
- **Applications → Playback Routes:** see where each stream is linked, even
  without the exclusions hook. One app can have several streams. **Refresh**
  checks both lists again; this is not a live meter. A bypassed stream still
  passes through the engine. If the route is unavailable, start playback and
  refresh. If an app reports a desktop ID as its name, hover over the shortened
  name to see the original label. [`tonewoodctl streams`](CONTROL.md#tonewoodctl-streams)
  reports the original labels.
- **Applications → Exclusions:** switch an app on to exclude it across outputs
  and presets. A player can still explicitly choose the engine. No apps are excluded by
  default. **Excluded apps skip gain and limiting and may sound louder.**
  Exclusions in GTK and [`tonewoodctl applications`](CONTROL.md#application-exclusions)
  require the [WirePlumber hook](packaging/README.md#application-exclusions)
  supplied with the engine package. Building a checkout alone does not load it.
  Other processing works without the hook.

## Troubleshooting

| What you see | What to do |
| --- | --- |
| Waiting for an output | Choose a physical stereo output in your desktop settings, not **Tonewood (Audio Processing)**. The engine can stay on while it waits. |
| Idle or Running, but no audible change | Check **Applications → Playback Routes**, bypass and exclusions. Running describes the engine, not a particular app. **Verify Controls** checks effect settings during playback, not sound levels. |
| Settings did not refresh | Finish any open edit, then use `Ctrl+R`. A new output can have different effects and bypass settings. |
| Unavailable, failed or conflicting route | Stop or mute playback. Check a fresh `snapshot` and the [state table](CONTROL.md#following-system-output). Never guess a token, kill by name or assume the engine stopped. |
| Restart required after updating | The previous engine may still be processing. Follow the [verified deactivation and restart procedure](CONTROL.md#package-updates). |

See [known limitations](ROADMAP.md#known-limitations) and [how to report a problem](CONTRIBUTING.md#test-and-report).

## Requirements

### Minimum tested distribution versions (x86-64)

| Distribution | Oldest tested release | [Test coverage](docs/VALIDATION.md#distribution-coverage) |
| --- | --- | --- |
| Arch Linux | Rolling release; keep the system up to date | Desktop and isolated tests |
| Fedora | 45 | Isolated tests |
| Ubuntu | 26.10 | Isolated tests |

**Stock Ubuntu 26.04 LTS is unsupported.** Its PipeWire 1.6.2 and WirePlumber
0.5.13 are both below the [0.1.1 beta](CHANGELOG.md) minimums. For other
distributions and derivatives, check the versions and modules below. They can
differ from those shipped by the parent distribution.

Use your distribution’s current updates. In particular,
[WirePlumber recommends avoiding 0.5.20](https://github.com/PipeWire/wireplumber/blob/0.5.21/NEWS.rst)
because it changed device names.

### Headless engine and controller

- **Build:** C23 compiler and headers (`<stdckdint.h>` and `<stdbit.h>`),
  GNU Make ≥ 4.2, `pkg-config`, PipeWire ≥ 1.6.8
  with SPA headers (`libpipewire-0.3`, `libspa-0.2`), libsndfile development
  files (`sndfile`) and `ladspa.h`. The LADSPA header is build-only; Tonewood
  supplies its own Dynamic Bass and Output Limiter plugins.
- **Playback:** libsndfile, a local PipeWire ≥ 1.6.8 session and **WirePlumber
  ≥ 0.5.17** running with its smart-filter policy. WirePlumber routes streams
  and handles output changes; it is not needed to compile Tonewood.
- **PipeWire modules:** loopback, SPA audio conversion with dynamically
  replaceable filter graphs, built-in filters (including `param_eq` and
  convolution) and the LADSPA host. System Output following and live Input Gain
  changes need the server profiler. The `libpipewire-0.3` package name alone
  does not guarantee these runtime features.
- **Linux:** `/proc`, a private `XDG_RUNTIME_DIR`, pidfds, `close_range()` with
  `CLOSE_RANGE_CLOEXEC` and `renameat2()`. These APIs point to Linux ≥ 5.11
  and glibc ≥ 2.36 for source builds, not tested minimums for prebuilt binaries.

### Optional components

- **GTK client:** GTK ≥ 4.18, libadwaita ≥ 1.7, GLib ≥ 2.80 (including GIO,
  its Unix headers and GObject), Cairo, Pango and PangoCairo. Building also needs their
  development files and `glib-compile-resources`. The full-colour and symbolic
  icons use the hicolor theme. Tested with GTK 4.24.2, libadwaita 1.10.0 and GLib 2.90.2.
- **Top bar:** GNOME Shell 51 and the engine. The GTK client is optional.
- **Start at Login and supervision:** the installed user unit, a systemd user
  manager, `systemctl`, `systemd-notify` and a desktop that starts
  `graphical-session.target`. Standalone operation needs none of these.

For development, see [Contributing](CONTRIBUTING.md) and the [isolated tests](tests/README.md).
