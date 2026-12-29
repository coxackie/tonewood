# Isolated regression tests and measurements

Run **one command at a time** as a regular user from the root of a full
checkout. Use only the [Make targets](../Makefile) or [isolated launcher](run-isolated)
below. **If isolation fails, stop. Never run the test binaries on the desktop.**

| Command | What it runs |
| --- | --- |
| `make check` | Regular [headless checks](#focused-checks), including all ten regular [Follow cases](#system-output-investigation). No desktop clients, real service manager, stress or resource-only runs. |
| `make check-gui` | [GTK](#gtk-and-gnome-shell): `gui` and `applications --gui` on private Broadway displays. |
| `make check-gnome` | [Shell extension](#gtk-and-gnome-shell): `gnome` in a headless GNOME Shell. |
| `make check-stress` | Extended [lifecycle stress](#lifecycle-stress): `lifecycle --long`. |
| `make check-supervision` | **Separate permission required:** [temporary delegated user scope](#user-service-supervision) for `supervision`. |

Start with the affected suite. Cover engine changes headlessly through the
[control interface](../CONTROL.md), not just in GTK. Write tests, synthetic
fixtures and orchestration in C23; only the Shell extension uses JS tests.
Keep shell and Make for building, isolation and launching. See
[Contributing](../CONTRIBUTING.md) and [Validation](../docs/VALIDATION.md).

## Isolation and prerequisites

Bubblewrap gives each invocation private PID, mount and network namespaces,
a clean environment, disposable home and runtime directories, and read-only
access to `/usr` and the required checkout files. The [inner launcher](inside)
builds in `/tmp` using [native.mk](native.mk), not your `build/` directory.
No prior build or installation is needed. The [release source archive](../CONTRIBUTING.md#release-checklist)
omits the tests.

Audio checks start private PipeWire and WirePlumber processes with synthetic
sinks. Tests that need D-Bus start a private bus. No desktop sockets, home
directory or sound devices are shared. The only host service request is the
opt-in scope described under [supervision](#user-service-supervision).

**Headless prerequisites** (see [distribution coverage](../docs/VALIDATION.md#distribution-coverage)
for the isolated Fedora and Ubuntu test environments):

- Linux with unprivileged user namespaces, `/proc`, pidfds, `close_range()`
  and `renameat2()`; Bubblewrap (`bwrap`), `sed`, `grep` and GNU coreutils
  including `timeout`.
- [Engine build requirements](../GUIDE.md#requirements): C23 compiler, GNU
  Make ≥ 4.2, `pkg-config`, PipeWire ≥ 1.6.8 and SPA headers, libsndfile
  (`sndfile`) and `ladspa.h` (Arch `ladspa`). Fault injection needs a linker
  supporting `--wrap`.
- GLib ≥ 2.80 with GIO, `json-c` for `pw-dump` and `libbs2b` for the
  Crossfeed reference. These are test dependencies, not engine requirements.
- WirePlumber ≥ 0.5.17 with smart-filter policy, client context and `wpctl`;
  `pw-cat`, `pw-cli`, `pw-dump`, `pw-link`, `pw-metadata` and `pw-top`;
  `dbus-daemon` and `dbus-uuidgen`.
- PipeWire profiler, loopback, replaceable filter graphs, native EQ,
  convolution with resampling and the LADSPA host (Arch `pipewire-audio`).
  The `host` retention check expects an FFTW-backed convolver (`libfftw3f.so`).

The launcher timeout covers **both build and execution**. Keep the command,
exit status and terminal output on failure: the sandbox and its `session.log`
disappear on exit. Report the first failing assertion or timeout, not just a
later successful run.

## Focused checks

Use `sh tests/run-isolated SUITE [arguments]`. Pick one suite per invocation;
arguments belong to that suite. For example:

```sh
sh tests/run-isolated controller
sh tests/run-isolated eq --graphic-presets
sh tests/run-isolated crossfeed --audio
sh tests/run-isolated compression --edits
sh tests/run-isolated follow matrix
```

`make check` runs each suite in the next two tables **without arguments**,
then adds these three invocations:

```sh
sh tests/run-isolated compression --edits
sh tests/run-isolated follow engine matrix storage notifications gain recovery connectors faults restarts unavailable
sh tests/run-isolated reliability --clocks --sustained
```

| Suite | What to check |
| --- | --- |
| [outputs](outputs.c) | Synthetic device identities, connector maps, recycled IDs and default-change events. |
| [autostart](check-autostart.c) | Start at Login arguments, confirmation and failures with a [fake systemctl](systemctl.c), independent of activation. |
| [host](check-host.c) | Explicit and fixed-device routes, unrelated streams, bypass, target loss, signals and service restarts. |
| [controller](check-controller.c) | Ownership, snapshots, contention, rejected commands, graph verification, measured output and recovery. |
| [profiles](check-profiles.c) | AutoEq import, frequency response, malformed inputs and private preset files. |
| [storage](check-storage.c) | Offline bypass guard, preset edits, impulse copies, checkpoint persistence, resume, unsafe paths and failed saves. |
| [transitions](check-transitions.c) | Live gain ramps, interrupted edits, missing profiler and explicit recovery. Check guarded and unrestricted bypass and restore on fixed and Follow routes at both rates, including downstream audio and unchanged files on refusal. |
| [capacity](check-capacity.c) | Eight simultaneous graphs, serialized clear order, partial failures, restore and detached handoffs with the guard enabled. Start playback during an idle control read and check downstream gain or detachment if gain is missing. |
| [handoff](check-handoff.c) | Clean SIGTERM and direct routing without MPRIS Pause on deactivation; sink loss must pause. Not a continuity test. |
| [applications](check-applications.c) | Missing and staged WirePlumber policy, app identity, exclusions, explicit targets, persistence and offline removal. Compare `streams` with independent links, including duplicate apps, bypass, pinned outputs, incomplete and split channels. |
| [upgrade](check-upgrade.c) | Replace running binaries and plugins. Check continuity, ownership, protocol mismatch, blocked edits, explicit deactivation and relaunch. |

| Signal or effect suite | Coverage and narrower selections |
| --- | --- |
| [chain](check-chain.c) | Reference loopback, not the production controller. `--chains` checks switching, tails and headroom; `--clocks` varies rate and quantum. Default: both. |
| [eq](check-eq.c) | `--dual-eq` checks independent layers, preamps, imports and response; `--graphic-presets` checks built-ins and Custom. Choose one or omit the flag for both. |
| [convolution](check-convolution.c) | Generated mono, stereo and true-stereo impulses, channel mapping, tails, resampling, Mix and invalid files. |
| [stereo](check-stereo.c) | Width, balance, swap, polarity, delay, live edits and recovery. |
| [crossfeed](check-crossfeed.c) | `--audio` compares three profiles with `libbs2b` at 44.1 and 48 kHz. The default adds presets and live changes. |
| [bass](bass.c) | Dynamic Bass LADSPA descriptor, model comparison and extreme inputs. |
| [dynamic](check-dynamic.c) | Dynamic Bass through the engine: gain, timing, live edits with and without Warmth, bypass and recovery. |
| [warmth](check-warmth.c) | Harmonics, channel separation, Drive edits, interaction with Bass and preset recall. |
| [compression](check-compression.c) | Default `--engine`: stereo reference, timing, bypass and presets. **Separate** `--edits`: live threshold changes and resume. |
| [peak](check-peak.c) | Stereo sample limiting, release, ceiling edits, presets and missing-plugin recovery. |

For **continuity**, `reliability --sustained` checks one minute of [synthetic
stereo noise](continuity.c) split across three files in a single stream, plus
the convolution tail. `reliability --clocks` changes the private graph rate
during direct, processed and bypassed playback. Select either or both.
**Bare [reliability](check-reliability.c) runs all five checks**, including
the three [resource probes](#resource-comparisons).

For a fixed EQ + room mismatch, the continuity check reports the first bad
stereo sample, payload zeros and, when enough audio remains, per-channel matches
after filter history settles. An offset of +128 compares captured samples with
the reference 128 frames ahead. A match alone cannot identify which node missed
a cycle.

For a **local impulse investigation**, pass one or more absolute sandbox paths
instead of running the generated cases or `--cost`. For example, if you have a
synthetic `tests/probe.wav`:

```sh
sh tests/run-isolated convolution /tests/probe.wav
```

Use a [supported impulse](../CONTROL.md#impulse-responses) at 48 kHz with
fewer than 20,480 frames and a distinct left direct peak. The [comparison](impulse.c)
uses the file at 100% wet, with four channels in LL, LR, RL, RR order.
No external impulses are needed for the regular suite.

## System Output investigation

`sh tests/run-isolated follow` runs **only `engine` and `storage`**. One or
more case names replace those defaults. For example, compare both switching
captures with `sh tests/run-isolated follow engine matrix`.

| [Follow case](check-follow.c) | What it exercises |
| --- | --- |
| `engine` | Per-output gain and stereo impulse, stale bindings, switching, suspend/resume and lost runtime impulse. |
| `matrix` | Same switching test with an 80% wet true-stereo impulse on the second output. |
| `storage` | Separate checkpoints, replacement devices, damaged files and synthetic Bluetooth profiles. |
| `notifications` | Overlapping metadata binds, default changes and unavailable preferences. |
| `gain` | Controller killed mid-ramp, saved state and first audio on resume. |
| `recovery` | No output, fallback, incompatible layouts, explicit streams, disconnection and MPRIS Pause. |
| `connectors` | [Synthetic card](card.c) changing connectors on the same sink during Follow and [fixed-route restore and verification](connector.c), including a switch back. |
| `faults` | Interrupted or superseded edits, missing links, exclusive streams and competing filters. |
| `restarts` | Private policy and server restarts, stale tokens and rate changes. |
| `unavailable` | Refusal to release audio at 32 kHz or without a profiler. |

`engine` and `matrix` capture both stereo destinations together across 12
switches. The [strict decoder](follow-frames.c) rejects wrong, mixed, unknown
or overlapping output and repeated or backward source frames. Keep the first
bad frame in failure reports, including one-channel failures. Silent gaps and
skipped source frames are counted, not forbidden. **A pass does not mean gapless switching.**

## Lifecycle stress

```sh
sh tests/run-isolated lifecycle          # 100 full-chain switches, 3 suspensions
sh tests/run-isolated lifecycle --long   # 400 switches, 12 suspensions (make check-stress)
```

Both [runs](check-lifecycle.c) interrupt edits across 24 strictly decoded
switches. With all ten effects, the capture checks output order, levels and
non-overlap rather than exact frame codes. The switching loop checks live
edits, bypass/restore, checkpoints, memory and descriptor counts. Both runs
finish with 25 idle and 25 playing activation/deactivation cycles and check
for leftover processes, links and runtime files. Report WirePlumber teardown
assertions separately, even when the suite passes.

## Resource comparisons

Run separately without competing workloads. These modes are **not** in
`make check`. Use the exact arguments: `follow` takes `cost`, not `--cost`;
`stereo` falls back to regular checks on a typo, and `convolution` treats
anything other than a lone `--cost` argument as input paths.

```sh
sh tests/run-isolated reliability --memory --captures --mixed
sh tests/run-isolated follow cost          # fixed device vs Follow, same gain + EQ + impulse
sh tests/run-isolated convolution --cost   # stereo vs true stereo, 100% and 50% wet
sh tests/run-isolated stereo --cost        # matrix with and without delays
sh tests/run-isolated crossfeed --cost     # off vs default, including timing
sh tests/run-isolated peak --cost          # dry vs Output Limiter
sh tests/run-isolated dynamic --cost       # dry vs Dynamic Bass
sh tests/run-isolated compression --cost   # alone and with seven other graphs
```

Select any combination of the three `reliability` probes. `--memory` separates
route churn, read-only clients, verification, bypass and observation overhead.
`--captures` compares repeated player/recorder pairs with and without processing.
`--mixed` compares repeated dry routes and impulse captures with two glibc
allocator settings **only on the disposable PipeWire server**.

The [sampler](cost.c) reads `/proc` `schedstat` and `smaps_rollup`. Distinguish
engine-only from combined figures and playing from suspended samples. Scheduled
slices are not wakeup counts. See [Performance](../docs/PERFORMANCE.md).

## GTK and GNOME Shell

Add the following to the headless prerequisites. Neither client suite needs
a desktop session or an installed copy of Tonewood.

- **GTK:** GTK ≥ 4.18, libadwaita ≥ 1.7, GObject, Cairo, Pango and PangoCairo
  development files, `glib-compile-resources`, `gtk4-broadwayd`, system fonts,
  `/etc/fonts` and the hicolor icon theme.
- **Shell:** GNOME Shell 51 with headless virtual-monitor support, software
  rendering, GSettings (`gsettings` and Shell schemas), D-Bus and system fonts
  with `/etc/fonts`. It does not build the GTK client.

```sh
sh tests/run-isolated gui --appearance    # staged icons, accent, contrast and failed saves
sh tests/run-isolated gui --preferences   # also bypass guard and login (fake systemctl)
sh tests/run-isolated gui --eq            # also controls, EQ preview, Follow and preset recall
sh tests/run-isolated gui                 # full GTK suite
sh tests/run-isolated applications --gui  # separate Preferences → Applications fixture
sh tests/run-isolated gnome               # Shell extension only
```

Choose at most one `gui` flag. `--preferences` tests first and repeated desktop
launches on a private bus. The [full GTK run](check-gui.c) also checks
reconnection, per-output settings and server loss. Closing the window must
leave processing intact; killing the client must release its `watch` process.
[Applications](applications-gtk.c) adds GTK checks to the policy suite,
including playback routes independent of exclusions and reopening Preferences during a write.
The [Shell driver](check-gnome.c) stages the extension and uses [Clutter
signals](gnome.js) and [injected snapshots](gnome-controller.js) to check
icons, gestures and stale controls. A real guard refusal during synthetic
playback tests notification activation against the staged Preferences action,
not physical input.

## User service supervision

**Get explicit permission before running** `make check-supervision` or its
equivalent `sh tests/run-isolated supervision`. This alone asks the host
systemd user manager for one temporary, automatically collected scope with
`Delegate=yes`. It needs cgroup v2, user-scope delegation, `systemd-run`,
`systemctl`, `systemd-id128` and `systemd-notify`.

The launcher verifies scope ownership and that it is the sole member before
exposing **only that subtree** to Bubblewrap. If delegation is unavailable,
stop; do not bypass the checks. The nested user manager, bus, staged install,
synthetic desktop target and audio all stay inside. No desktop service is
started, stopped, enabled or reloaded.

The [suite](check-supervision.c) checks standalone fallback, simulated login
and logout, `MainPID` ownership, competing starts, failed units, upgrades and
no automatic restart after a crash or server loss. It does not reproduce real
GNOME session ordering. See [Architecture](../ARCHITECTURE.md) for ownership.
