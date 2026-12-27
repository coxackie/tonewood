# Tonewood architecture

Tonewood processes stereo playback independently of any music player or
window. **The desktop chooses where to listen. Tonewood remembers how each
output should sound.** WirePlumber decides which streams enter the route;
Tonewood never takes over the desktop default, device volume or player controls.

[Audio processing](docs/AUDIO-PROCESSING.md) · [Routing](docs/ROUTING.md) ·
[Performance](docs/PERFORMANCE.md) · [Validation](docs/VALIDATION.md) ·
[Roadmap](ROADMAP.md)

## Process ownership

```text
GTK, Shell, scripts or another client
                │ commands, snapshots, optional watch
                ▼
           tonewoodctl ── native PipeWire controls
                                │
playback streams ── policy ──► tonewood ──► tonewood.out ──► output
                              sink + graphs    passive stream
```

- [`tonewood`](src/host.c) owns one passive PipeWire loopback, its context,
  module, graph instances and, in Follow mode, the [output observer](src/follow.c).
  Only this process needs to stay resident for an active route. It remains
  available during bypass, can suspend when idle and exits on deactivation.
- [`tonewoodctl`](src/control.c) starts and verifies the host, discovers
  outputs, validates imports, prepares graphs and owns selections, presets and
  recovery decisions. It normally executes one command and exits. The optional
  `watch` belongs to its reader, not the host. A switch can launch one temporary
  controller child; there is no resident control service or polling loop.
- [`tonewood-gtk`](gui/main.c) and the [Shell extension](gnome/extension.js)
  are independent clients. Opening, closing or losing either does not start,
  stop or reconfigure processing. Only presentation and uncommitted drafts
  belong in clients. Closing GTK releases the entire process.

**Full headless parity is mandatory.** Every non-presentational action, setting,
measurement and recovery operation must work through the documented
[`tonewoodctl` interface](CONTROL.md) without GTK, Shell or a display installed.
`make` and `make install` stay headless. See [requirements](GUIDE.md#requirements).

## Why this host

PipeWire schedules native processing **in the process loading the module**.
The host calls `pw_context_load_module()`; it does not pump audio through an
application stream callback. Changing adapter graphs leaves the loopback in
place. A standalone filter-chain module would be suitable for a static graph,
but replacing the module for each edit would also replace the endpoints.

WirePlumber could own the loopback with no resident Tonewood process. In
[isolated comparisons](docs/PERFORMANCE.md), repeatedly unloading convolution
libraries retained memory in the owner. A dedicated host contains that cost,
keeps user-supplied impulses out of the session manager and releases everything
on deactivation. A GUI-owned context would require a resident GUI. A custom
`pw_filter` pipeline would take on buffering, timing and recovery that PipeWire
already handles. No persistent PipeWire startup fragment is necessary.

The [audio graph](docs/AUDIO-PROCESSING.md) uses PipeWire built-ins except for
two small private LADSPA effects. The [WirePlumber hook](data/tonewood-exclusions.lua)
only opts selected apps out of automatic insertion. The rest works without the
hook, **not** without WirePlumber's smart-filter policy.

## Observation and commands

Assume a trusted local user, PipeWire server and PID namespace, one server and
one route per private runtime directory. This is not isolation from malicious
same-user processes. Verify both endpoints, media classes, shared client,
serials, peer UID/PID and executable identity. A familiar node name alone never
authorises an edit or signal. Use a pidfd for the verified host, not a PID
from a file. Stop it via the current route and wait for exit and endpoint removal.

[Route and binding tokens](docs/ROUTING.md#route-and-binding-tokens) distinguish
the engine from the output currently being edited. In Follow, a change of
connector can invalidate an edit even when the sink node survives. Do not
substitute a newer binding, replay failed writes or infer inactivity from an
error. Bypass removes **all** stages, including attenuation and limiting, without
removing the route; deactivation removes the route. Either can raise volume.

- [GTK](gui/client.c) subscribes to `watch` before taking a snapshot. Coalesce
  notifications, refresh after writes including failures, and discard drafts
  when their binding is lost. A notification is not the new state. `watch`
  does not cover every external edit, so keep manual Refresh available.
- Shell uses desktop and filesystem events as hints, not private file contents.
  Confirm state on menu open and before acting. Do not keep a watcher between
  actions or use a stale menu toggle. The icon is not a signal meter.
- An exclusive runtime directory lock serialises cooperating commands, not
  other PipeWire clients. `snapshot` waits up to 500 ms for a busy lock before
  discovery. Public writes fail fast on initial contention. Clients do not
  implement their own retries. The lock is not an audio interlock.

## Selection, storage and recovery

The controller validates [bounded settings](src/effects.c), not executable
presets or arbitrary graph text. The [graph builder](src/graphs.c) is shared
by configured fixed activation and subsequent edits. A fixed `resume` supplies
numbered graphs at loopback creation rather than starting dry and loading later.
Follow prepares and verifies the destination's chain [while detached](docs/ROUTING.md#switching-outputs).

1. Validate even disabled settings and make a private, bounded copy of a new
   impulse. Never reopen a mutable import path on resume. Before an individual
   live edit, refresh the existing controls; missing attenuation is unsafe.
   The controller enforces the optional [bypass guard](CONTROL.md#bypass-guard)
   **before staging** a live master switch. Count active graphs, not UI switches.
   Keep this preference separate from `settings.conf` so older controllers
   updating the scope or preset cannot discard it.
2. Stage the edit, including bypass or restore, in `selection.next`. Wait for
   adapter acknowledgement and, when running, matching controls before renaming
   it over `selection`. A suspended selection is **pending**, not verified.
3. Only then publish the [per-output checkpoint](src/presets.c), including
   bypass, disabled stages and unnamed edits. Copy assets before publishing,
   retire replaced copies afterwards. A failed durable save does not undo live
   sound. Runtime and persistent writes are not one atomic transaction.
4. On an unconfirmed change, retain the previous selection and any potentially
   referenced impulses. The audible chain may already have changed. Block
   individual edits until explicit recovery. Only a validated, gain-only
   interruption on the same Follow binding can restore the committed gain on
   detached resume. Never automatically bypass, retry dry or silently drop a
   failed effect. See [failure states and recovery](CONTROL.md#failure-and-recovery).

Named presets share chains, not device identity, routing scope or master bypass.
A preset selecting a built-in curve does not replace the destination's hidden
Custom curve. Global suggestions do not pick a device. A checkpoint is saved
on commit, not on GUI exit or shutdown. Keep config, durable impulses and
runtime copies in their [respective XDG locations](CONTROL.md#storage).

## What verification means

PipeWire exposes graph controls via `SPA_PARAM_Props`, not the full live graph
or its sample output. The controller checks exposed values and disconnected
markers for settings such as the EQ description or a particular impulse copy.
Markers are neither authentication nor checksums of live convolution kernels.

A core round trip alone cannot acknowledge a graph change. Wait for a `Props`
serial transition. Cached controls can lag after suspension. Explicit `verify`
reasserts the already-false update lock and re-enumerates controls while
running; it is **not** a read-only operation. Never unlock a locked adapter.
Matching controls do not prove that the expected sound reached the device.
This is why [downstream audio captures](docs/VALIDATION.md) are essential.

## Optional supervision

[Start at Login](CONTROL.md#start-at-login) is the persistent enablement of
[one user unit](data/session.service.in), not a second application preference.
It affects future starts only. When enabled, graphical login and installed
manual `follow` use the same unit. Standalone foreground operation, checkout
builds, fixed routes and custom remotes do not depend on systemd.

The [controller](src/autostart.c) checks that the unit belongs to this install,
releases its command lock before waiting for systemd, then confirms the peer
against `MainPID` on the original PipeWire connection. A timed-out job may
still succeed: never fall back to a second launch. Stop the verified route,
not a unit name that may now identify another engine.

The `Type=notify` launcher waits for the temporary launching child to exit
**before** `systemd-notify` reports the verified engine PID. Otherwise the
manager can track a non-child and kill the host before graceful logout handoff.
Only the host remains. Readiness confirms ownership, not a working output.
There is no automatic restart. See the [delegated test](tests/README.md#user-service-supervision).

## Running engine upgrades

Keep three contracts separate: application `VERSION`, the public
[snapshot format](CONTROL.md#tonewoodctl-snapshot), and private
`ENGINE_PROTOCOL` in the [Makefile](Makefile). Review the protocol on **every
engine change**. Compare identifiers as strings (`0.10` differs from `0.1`).
Use `0.8` for the public beta and `1` for the first stable release. Never
reuse an identifier.

Otherwise, bump only when old and new launch arguments, helpers, graph
semantics, private plugins or shared formats cannot interoperate safely. For example, an older
bass plugin could report a reduced maximum yet continue exceeding it. A change
in behaviour can be incompatible without a change in the data format.

- On launch, record the verified route, output serial, PID, start ticks,
  executable device/inode and protocol atomically. Discover the peer from
  PipeWire, never from the record. On inode mismatch require the unlinked
  original at the same path, matching filesystem, file owner and launch proof.
  Never adopt a namesake or use a stale record as authority.
- Follow pins its matching controller with `O_PATH` and executes it via
  `fexecve` for a switch. The host retains matching private plugin libraries,
  not their graph instances. Compatible replacement leaves the running code
  in effect until reactivation. Replace files, never truncate mapped images.
- Check compatibility even with a matching inode. On mismatch report the
  verified route and `restart_required=1`, withhold edits, but preserve explicit
  deactivation. An unverified route is not inactive. Never restart audio in
  package hooks. Test replacement [in isolation](tests/README.md#focused-checks)
  and retain the [manual upgrade path](CONTROL.md#package-updates).
