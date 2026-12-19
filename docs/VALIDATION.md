# What the tests establish

[Commands, prerequisites and isolation](../tests/README.md) ·
[Resource baselines](PERFORMANCE.md) · [Known limitations](../ROADMAP.md)

Use synthetic sources and disposable sinks. The automated suites do not use
the desktop's audio session. Stop if isolation is unavailable. Start with the
smallest affected suite, then cover its callers. A GUI test alone does not
establish [headless parity](../ARCHITECTURE.md#process-ownership).

## 0.1.0 beta candidate — 19 December 2026

At `7e7cb69` on Arch Linux x86-64 (GCC 16.2.1, PipeWire 1.6.12, WirePlumber
0.5.21, GTK 4.24.2, libadwaita 1.10.0, GNOME Shell 51.2), `make check`,
`make check-gui`, `make check-gnome`, `make check-stress` and `make check-supervision`
passed in isolation. The supervision test used a temporary delegated scope
for simulated login and logout, competing starts, upgrades and crash recovery.
The scope was collected after the test.

GitHub Actions built and clean-installed all six packages, checking the engine without GTK
and the matching desktop client without GNOME Shell. This did not test real
hardware, desktop login or sleep/wake.

- Sustained playback verified 2,880,000 stereo frames plus the convolver tail.
  Compatible engine replacement preserved 96,000 exact frames. Incompatible
  replacements required explicit deactivation.
- Across 24 strictly decoded interrupted switches there was no wrong output,
  overlap or backward step. Silence totalled 51,200 frames (longest 3,072);
  50,176 source frames were skipped. This does not close the [one-channel
  issue](ROUTING.md#switching-measurements-and-limits).
- The long run completed 400 switches, 400 edits, 200 bypass/restore pairs,
  12 suspensions and 50 shutdown cycles without leftover processes, links or
  runtime files. WirePlumber logged [teardown assertions](ROUTING.md#deactivation-and-wireplumber):
  20 in the regular Follow cases and 102 in stress. Broadway reported five
  GDK frame-timing warnings.

## Distribution coverage

These earlier results cover x86-64 development builds.

| Environment | PipeWire | WirePlumber | Coverage |
| --- | --- | --- | --- |
| Arch Linux | 1.6.12 | 0.5.21 | Native desktop and isolated tests |
| Fedora 45 | 1.6.12 | 0.5.19 | Isolated RPM installation and runtime tests |
| Ubuntu 26.10 | 1.6.8 | 0.5.17 | Isolated DEB installation and runtime tests |

On Fedora and Ubuntu the headless, GTK, Shell and stress suites passed with
stock distribution updates. Both trials also exercised packaged binaries with
synthetic audio. They did not test physical devices, desktop login, supervision
or the distributions’ kernels. Use current updates: later PipeWire releases
fixed graph replacement and size limits, and WirePlumber improved smart-filter
ordering and Bluetooth profile changes. Recheck those paths at the minimum
versions when changing graph descriptions or routing.

The trials used disposable copies of the distribution userspace inside an
outer Bubblewrap sandbox. The inner launcher needed `/lib64` pointing to
`usr/lib64`; the staged compiler or linker symlinks were resolved to their
selected distribution alternatives without exposing the host’s `/etc`.
Do not assume the Arch launcher works unchanged inside a container.

## Evidence to collect

| Question | Evidence | What it cannot prove |
| --- | --- | --- |
| Did the command address the right engine? | Peer identity, current route and binding, fresh snapshot after success or failure | That every app was routed through it |
| Did the adapter accept the graph? | `Props` acknowledgement, expected controls and markers, progress while running | Exact audio, peak safety or future frames |
| Did the right samples arrive? | Independent downstream stereo recordings compared with known inputs | Hardware latency or perceptual preference |
| Does recovery work? | Interrupt an edit or replace a device, then inspect both outputs, saved state, links and processes | Atomic switching or absence of every race |
| Is idle cost low? | CPU time, scheduled slices, private memory, PSS and open descriptors over repeated cycles | Zero wakeups, zero leaks or system sleep behaviour |

### Signal and timing

- Exercise both supported rates, 44.1 and 48 kHz, and multiple quanta. Check
  silence, left and right independently, opposite polarity, transients and
  sustained tones. Measure the original path, bypass, individual effects and
  combinations. Keep level comparisons on the same scale.
- Use unequal impulse paths and separate left/right excitation to catch swapped
  or missing true-stereo cross terms. Include the tail. Test wet/dry cancellation
  and rate conversion. Never infer latency from kernel length.
- For EQ, compare the observed response with an independent calculation. In
  the dual −24 dB preamp stress case a 44.1 kHz impulse sweep once missed the
  0.1 dB tolerance near 20 Hz (0.10288 dB). Check **each** miss below 31.25 Hz
  with sustained quadrature tones. Retain the limit at and above that centre
  and the full-grid limit for ordinary fixtures. Do not generalise this narrow
  exception. See [EQ tests](../tests/check-eq.c).
- The [continuity fixture](../tests/continuity.c) splits a continuous signal
  across files within one stream. Verify sample order and the convolver tail.
  Player teardown, forced clock changes and switching routes are different
  events. Gaps on a forced rate change occurred even on direct playback.

### Output changes and lifecycle

Record both synthetic sinks on the same clock. The [strict decoder](../tests/follow-frames.c)
identifies the source frame and intended chain. Reject a single wrong channel,
wrong profile, overlap or backward step. Record skipped source frames separately
from silent output frames; do not add them as latency. Preserve the first
failing frame and the interruption point. A later clean run does **not** close
the [known one-channel issue](ROUTING.md#switching-measurements-and-limits).

The nonlinear full-chain capture can check finite levels, ordering and
non-overlap, not exact frame identity. During the long uncaptured switch loop,
check all ten settings as well as the eight active graph markers. Confirm
incoming links survive, stale writes fail, checkpoints are intact, and shutdown
leaves no processes, nodes, links, metadata or runtime copies behind.

Keep a positive control for actual sink loss when checking MPRIS Pause on
deliberate deactivation. Record [WirePlumber teardown diagnostics](ROUTING.md#deactivation-and-wireplumber)
separately. Do not suppress a warning just because an earlier reproduction was
upstream. A graph suspension is not a laptop sleep/wake cycle.

## Release checks

Use a fresh full checkout, not `make dist`. Build the engine without a GUI
requirement and separately build the optional clients. Run these documented
[isolated targets](../tests/README.md) sequentially, never in parallel:

1. `make check` — headless commands, DSP, storage, policy, replacements and recovery.
2. `make check-gui` — GTK and application exclusions in private Broadway sessions.
3. `make check-gnome` — extension behaviour inside a private headless Shell.
4. `make check-supervision` — **only with explicit permission** for a
   [temporary delegated user scope](../tests/README.md#user-service-supervision).
5. `make check-stress` — extended switching, interruption, suspension and exit.

Record the source revision, versions, commands, failures, warnings, untested
cases and [measurements](PERFORMANCE.md) for that candidate. A skipped suite is
not a pass. Investigate a failure before rerunning; do not weaken assertions.
Check replacement of a running engine and its pinned helper/plugins, including
explicit shutdown across incompatible versions. Inspect the [release packages](../packaging/README.md)
without installing them. See the [release checklist](../CONTRIBUTING.md#release-checklist).

## Optional desktop checks

These are separate, opt-in listening checks for a person using their own
machine, **not** instructions for automated tests. Stop playback and lower
levels on all possible outputs first. Have the [deactivation and recovery
procedure](../GUIDE.md#follow-system-output-safely) ready. Never change policy,
restart services or kill a process by name to force a result.

- With GTK closed, compare speakers → headphones → speakers, Bluetooth loss
  and reconnect, a profile or connector change, and real sleep/wake. Confirm
  target, gain, bypass and preset before listening. Record player pauses and
  routing errors separately. Check idle edits, resume and track boundaries.
- Check the same switches with GTK open. Confirm labels and settings update,
  a stale draft cannot apply to a new output, and quitting leaves audio alone.
  Compare a saved exclusion with an ordinary player after a switch.
- At low volume, compare each effect using its own switch. Listen for dips
  during Bass +5 → +9 → +1 dB with Warmth on and off, Intensity +6 → +18 dB,
  compression on dialogue and music, and EQ edits on release.
- If using [Start at Login](../packaging/README.md#start-at-login), compare
  login and manual starts with GTK closed. Confirm exactly one engine and
  that changing the preference alone leaves playback untouched. Check actual
  top-bar gestures separately from the synthetic Shell tests.
- Stop playback, deactivate the verified route and check ordinary playback at
  low volume. Restore the user's original preferences after the trial.
