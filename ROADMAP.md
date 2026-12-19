# Tonewood roadmap

The priority is reliable everyday playback, not more effects. See the
[user guide](GUIDE.md) for what works now and the [architecture](ARCHITECTURE.md)
for decisions that future changes must preserve.

## Known limitations

- **Interrupted stereo switches.** In isolated tests the outgoing sink sometimes
  lost its left channel for one 512-frame block (about 10.7 ms at 48 kHz)
  before going silent. This happened with and without allocator tuning.
  Separate link removal is a hypothesis, not a diagnosis. A later passing run
  does not resolve it. [Evidence and scope](docs/ROUTING.md#switching-measurements-and-limits).
- **Starting and switching can briefly interrupt playback**, even without
  effects. This is distinct from the one-channel failure. The desktop and
  player decide whether playback pauses on device loss. Speakers may take over.
- **Output support:** FL/FR stereo at 44.1 or 48 kHz. A jack identifies the
  connector, not passive headphones plugged into it. The virtual processing
  sink may appear in desktop output lists; choose the real output. Hiding it
  globally without breaking routing or PulseAudio compatibility has not been
  demonstrated.
- **Coverage:** [Fedora 45 and Ubuntu 26.10 tests](docs/VALIDATION.md#distribution-coverage)
  used isolated sessions. Real desktop testing so far is on Arch Linux x86-64.
  Related distributions may ship different audio modules or policy.

## Priorities

Automate [native package builds](CONTRIBUTING.md#release-packages) for Arch
Linux, Fedora 45 and Ubuntu 26.10 starting with the [0.1.0 public beta](CHANGELOG.md).
The workflow should run for every GitHub Release. It is not yet in place.

1. Reproduce the interrupted switch with the [strict two-output capture](tests/README.md#lifecycle-stress).
   Keep both channels under test. Prefer a small native fix. Reject any change
   that risks staying muted after failure or carrying the previous output's
   correction to a new device.
2. Extend [real desktop coverage](docs/VALIDATION.md#optional-desktop-checks):
   Bluetooth profiles, connector changes, sleep/wake, login and manual starts
   with the GUI closed. Compare live edits and ordinary track transitions.
   Report [reproducible issues](CONTRIBUTING.md#test-and-report) without sharing
   private device identifiers.
3. Before the first stable release, review the public control and stored settings
   formats and [headless costs](docs/PERFORMANCE.md). Move the [private engine
   protocol](ARCHITECTURE.md#running-engine-upgrades) from `0.8` to `1` for that
   release. Test upgrade detection and explicit deactivation in isolation.

## Ideas on hold

These are not commitments. All [eight processing graphs](docs/AUDIO-PROCESSING.md#signal-path-and-capacity)
are assigned. The spare handle is needed for replacement. A new effect needs a
common listening use, a headless interface, safe bypass and recovery, preset
and output recall, tests at both rates, and measured latency and idle cost.

- **Headroom guidance.** Prefer a short explanation beside Input Gain and
  Output Limiter before adding meters. `headroom=review` is not a clipping
  detector. PipeWire 1.6.12 did not expose usable `ebur128` peaks through
  adapter `Props`. If revisited, distinguish sample peaks, true peaks and
  loudness. Compare both sides of the limiter, validate stereo loudness against
  libebur128, and leave no monitoring or polling after the last observer exits.
- **Low-volume compensation and automatic gain.** Try a shelf preset first.
  Desktop volume cannot establish sound pressure at the ear. Bass tracking
  and compression solve different problems. Prefer track or album normalisation
  in the player: a mixed stream lacks track boundaries and album context.
- **Per-channel EQ and additional filters.** Stereo responses can already
  correct each side separately. Revisit editable curves if that isn't enough.
  Balance is not frequency correction. Band-pass lacks a clear everyday use;
  all-pass phase changes would be invisible on the magnitude preview.
- **ViPER-DDC.** A [`.vdc` profile][ddc] gives rate-specific coefficients, not
  editable AutoEq bands. Before considering native `bq_raw`, check stable poles,
  signs, finite values, both rates and graph capacity. Converting to an impulse
  costs precision and occupies the user's convolver.
- **Spatial effects.** Crossfeed and fixed true-stereo impulses cover many
  listening setups. For adjustable speaker positions, compare native SOFA
  processing with a fixed impulse, including dataset rights, timing and cost.
  Fixed room responses also reduce the need for algorithmic reverb.
- **Shell menu.** Keep quick access to the output, activation, bypass and GTK.
  Add controls only for a demonstrated need, not a second settings editor.

[ddc]: https://github.com/Audio4Linux/JDSP4Linux/blob/3b92457078f4b3943393b392d9f321dfda2424f8/libjamesdsp/subtree/Main/libjamesdsp/jni/jamesdsp/jdsp/Effects/vdc.c#L44-L115
