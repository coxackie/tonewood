# Tonewood control interface

This reference assumes the latest matching `tonewoodctl` and `tonewood` are
installed. After an upgrade, see [package updates](#package-updates).

Run one command per `tonewoodctl` process. The controller starts its sibling
`tonewood` engine on activation. Neither requires the GUI. Pass each argument
as a separate string, including paths, band lists and names containing spaces.
No monitor, additional service or control socket is required. Exiting a
client does not stop the engine or undo an edit.

**Exit 0** means the command succeeded, not that audio was verified. **Exit 1**
means rejection or failure, including bad arguments, a busy or unsafe runtime
directory, server failure, a stale token or unconfirmed ownership. Treat any
abnormal termination as failure too. Diagnostics and warnings go to stderr;
never parse them as state. Check the exit status before using stdout. After
an edit or failure, get a new snapshot rather than inferring state from the
command's report. Do not automatically retry a write.

## `tonewoodctl snapshot`

No arguments. Read-only: enumerate the local PipeWire graph, confirm any
route and read the selected settings and preset names. This does not start a
host, change routing, refresh DSP controls or write settings. Comparing a
named selection can read up to 2 MiB each from its private runtime and preset
impulses. Format reporting reads the private runtime header. A snapshot does
not decode samples or open the original import path.
A snapshot is a point-in-time observation, not a subscription or a guarantee
against concurrent changes.

If the private command lock is busy, `snapshot` waits up to 500 ms to acquire
it **before** enumerating PipeWire. This bounds the lock wait, not the whole
command. A timeout exits 1 with no snapshot. Other errors are not retried.
Public writes fail immediately if the initial lock is busy. A [supervised
start](#start-at-login) releases it while waiting for systemd; the private
launcher and the final ownership check can each wait up to 500 ms for it.

Stdout is UTF-8, one LF-terminated `key<TAB>value` record per field, no
header or quoting. Split on the **first** literal tab and preserve empty
values. Only `output` has a second tab. Tabs, line breaks, other controls and
invalid UTF-8 in free text are replaced with spaces. Treat labels as plain display
text, not markup. Each key occurs once when applicable, except `output` and
`preset`, which occur zero or more times. Ignore unfamiliar keys and do not
depend on their order. Check `version` before using the snapshot.

| Key | Value |
| --- | --- |
| `version` | Snapshot format identifier. Expect `1`, not the release number or engine protocol. |
| `output` | `COOKIE:DESTINATION_SERIAL<TAB>description` for each eligible FL/FR stereo sink, excluding the effects nodes. May include the selected connector or transport. Labels are for display only and need not be unique. |
| `default_output` | Optional `output` token. The effective `default.audio.sink` matches exactly one eligible destination. Not the saved `default.configured.audio.sink` preference, which may be unavailable. |
| `preset` | One parseable preset name, without the `.conf` suffix. Best effort: unreadable storage does not fail the snapshot. Listing does not validate the stored impulse. |
| `preferred_mode` | Last successfully activated fixed scope: `explicit` (default) or `device`. A suggestion, never an activation request. |
| `last_preset` | Last successfully saved or loaded preset name, or empty. Updated on rename or deletion of the current preset. Not necessarily present or identical to the current settings. |
| `last_settings` | `1` if the target output’s checkpoint parses, otherwise `0`. Without a target, refers to the unique `default_output` only, not a client’s manual selection. Does not check the IR or guarantee recall. |
| `route` | `inactive` if no effects endpoints exist, otherwise `COOKIE:EFFECT_SERIAL` for the confirmed host. |

The following keys appear **only with an active route**, including when
playback is idle:

| Key | Value |
| --- | --- |
| `engine_protocol` | Private compatibility identifier of the verified running engine. Opaque string, e.g. `0.8`. |
| `controller_protocol` | Compatibility identifier of this controller, independent of `version` and `--version`. |
| `engine_updated` | Optional `1` when a replaced executable was verified against its launch record. Not a request to restart. |
| `restart_required` | Optional `1` when the running engine cannot accept this controller’s edits. See [package updates](#package-updates). |
| `target` | `COOKIE:DESTINATION_SERIAL` matching an `output` token. In follow mode this is the resolved stereo destination, not proof of a link; empty when unresolved or incompatible. |
| `binding` | Follow only: `COOKIE:EFFECT_SERIAL:GENERATION` for commands scoped to the current selection. Never use for deactivation. |
| `follow` | Follow only: [current switching state](#following-system-output). |
| `mode` | `explicit`, `device` or `follow` as requested at activation; `unknown` if the host does not supply a recognized mode. Not a claim about which streams policy routed. |
| `rate` | Observed destination rate in decimal Hz, or `0` if idle or unknown. |
| `check` | `pending` while the effects sink is not running, `cached` while running. Neither verifies live processing. `unavailable` if there is no readable matching selection. |
| `other_output` | Optional `output` token when the effects sink is not running and exactly one **other** eligible destination reports running. Not a measurement of signal, volume or application identity. |
| `route_error` | Optional `1` when PipeWire reports an error state on the effects sink, its playback leg or the target. An absent field is not proof of successful processing. |
| `recovery` | `1` for an unfinished change or unavailable selection, otherwise `0`. |

These additional keys describe the **committed selection**, not necessarily
what is audible. They are absent when inactive or `check` is `unavailable`.

| Key | Value |
| --- | --- |
| `bypass` | `1` for master bypass, `0` otherwise. |
| `compression`, `trim`, `warmth`, `bass`, `eq`, `graphic`, `ir`, `crossfeed`, `stereo`, `limiter` | Separate selected-enable flags, each `0` or `1`, retained across master bypass. |
| `compression_set` | `1` if a threshold is retained, even if disabled, otherwise `0`. |
| `compression_db` | [Dynamic Compression](#dynamic-compression) threshold in whole dBFS, `-36` to `-12`, `-24` when unset. |
| `warmth_set` | `1` if an intensity is retained, including 0 dB or a disabled selection, otherwise `0`. |
| `warmth_db` | [Harmonic Warmth](#harmonic-warmth) intensity in whole dB, `-3` to `18`, `6` when unset. |
| `bass_set` | `1` if a maximum boost is retained, even if disabled, otherwise `0`. |
| `bass_db` | [Dynamic Bass](#dynamic-bass) maximum boost in whole dB, `1` to `15`, `5` when unset. |
| `crossfeed_set` | `1` if a profile is retained, even if disabled, otherwise `0`. |
| `crossfeed_profile` | [Crossfeed](#crossfeed) profile: `default` (also when unset), `cmoy` or `jmeier`. |
| `stereo_set` | `1` if Stereo Tools settings have been selected, even if now disabled, otherwise `0`. |
| `stereo_settings` | [Stereo Tools](#stereo-tools) settings, `100:0:0:0:0:0:0` when unset. |
| `limiter_set` | `1` if a ceiling is retained, even if disabled, otherwise `0`. |
| `limiter_db` | [Output Limiter](#output-limiter) ceiling in dBFS, `-12.0` to `0.0`, `-1.0` when unset. |
| `trim_scale` | Linear gain, `0` if unset. |
| `preamp_db`, `bands` | Parametric preamp in dB and raw filter specification. `0` and empty if unset. |
| `graphic_preamp_db`, `graphic_bands` | Selected [10-Band](#ten-band-graphic-eq) preamp in dB and complete fixed-grid specification, including for a built-in. `0` and empty if unset. |
| `graphic_preset` | [Built-in ID](#built-in-graphic-presets), `custom` for a manual or imported curve, or empty if unset. Retained while off. |
| `graphic_custom_preamp_db`, `graphic_custom_bands` | Present together only when a built-in is selected and the output also has a Custom curve to restore. |
| `impulse` | Opaque runtime snapshot basename or empty. Not an import path, persistent ID or proof that the file still exists. |
| `impulse_name` | Display-only import basename, or empty. Treat as plain text, never as a path. |
| `ir_mix` | Convolver Mix: processed percentage (`0`–`100`), present with a selected impulse even if switched off. |
| `impulse_channels` | Optional source layout: `1` mono, `2` independent stereo, `4` true stereo. This and the three fields below are omitted together if no readable, supported IR header is available. |
| `impulse_rate` | Original sample rate in Hz, not the playback rate. |
| `impulse_frames` | Frames per channel. Duration in seconds is `impulse_frames / impulse_rate`, not processing latency. |
| `impulse_encoding` | Original encoding: `PCM16`, `PCM24`, `PCM32` or `Float32`. |
| `current_preset` | Base name of the selected chain, or empty. A checkpoint can restore this independently of `last_preset`. |
| `preset_modified` | `1` when a named selection differs from its saved settings or the match cannot be established, `0` otherwise. Compares retained values, enable flags and private IR bytes, not bypass, route or display filename. |

Numbers use decimal notation with `.` as the decimal point and may use a
base-ten exponent for gain values. Disabled stages retain their settings.
Cookies and serials are unsigned decimal integers. Keep the exact token
strings; destination and route tokens are **not interchangeable**. Never
persist them as device identities or reconstruct them from names or graph
IDs. Re-enumerate after loss, reconnection or server restart.

## `tonewoodctl watch`

Optional read-only subscription, not a daemon. Start it with stdout piped to
the subscriber **before** the first snapshot. Read flushed LF-terminated
ASCII lines. `ready` means initial registry enumeration is complete: take a
`snapshot` in a separate process. Each subsequent `changed` means the output
list or effects route may have changed. Refresh with another `snapshot`.
Changes during a read require another read; coalesce bursts rather than
counting events. There is no device identity or routing instruction in a line.

This watches registry additions/removals of sinks, their input ports and
the effects endpoints, output links and follow state. It also follows the effective default,
connector changes and, while a route exists, output transitions into or out of
running or error states. An idle-to-suspended transition alone does not require
a refresh. It is not a stream of levels, preset edits, parameter changes or
arbitrary label updates. It never acquires the command lock or reads/writes the selection. A failed
snapshot remains unknown, not inactive. Keep using exact current tokens.

Close the reading end of the pipe to unsubscribe, even on a quiet graph.
An unexpected EOF (including server loss) ends monitoring: discard stale
assumptions and reconnect with a fresh `watch` and `snapshot`. Do not
reactivate automatically. Standalone terminal users can interrupt `watch`.

For a fixed-route suggestion, match `default_output` to an `output` token.
Keep an existing selection by exact token when the default or label changes.
After deactivation, use the previous `target` if still listed. If it is gone,
require the user to confirm a new destination before activation. Never treat
the default as a routing command.
Offer **Verify Controls** only for `check=cached`, `recovery=0` and no
`route_error`. Playback can stop between the snapshot and the command.

## `tonewoodctl streams`

No arguments. Take a read-only snapshot of playback links, without changing
routing or refreshing DSP controls. No exclusion policy, GTK or running engine
is required. Like `snapshot`, this waits up to 500 ms for the command lock
before discovery. A failed enumeration or unverified host is an error, **not**
an empty list. Check exit status before using stdout.

One LF-terminated UTF-8 `KIND<TAB>OUTPUT<TAB>APPLICATION` record per observed
`Stream/Output/Audio` node, excluding grouped filter streams and Tonewood's
outgoing leg. No header; zero records is valid. Preserve the empty middle field
and duplicate rows. Order is unspecified. Labels are sanitised plain text as in
`snapshot`, not stable IDs, exclusion keys or markup. `APPLICATION` uses the
application name, ID or process binary, falling back to `Unknown application`.
The controller does not request track titles. Keep app and output names private.

| `KIND` | Observed path | `OUTPUT` |
| --- | --- | --- |
| `through` | All channels enter the verified engine with an active onward stereo path. Master bypass is off; individual effects may all be off. | Destination label |
| `bypassed` | Same path, with master bypass selected. | Destination label |
| `direct` | All channels go directly to one other audio sink. This need not be a physical device. | Sink label |
| `mixed` | Complete active paths to different sinks, including split channels or fan-out. | Empty |
| `unknown` | Incomplete, idle, unlinked, unsupported or ambiguous path. | Empty |

Treat unfamiliar kinds as unknown. A stream reaching an engine that is detached,
switching or awaiting recovery is not a confirmed path. Bypass comes from the
matching committed selection. This reports **links, not audibility, DSP verification
or exclusion intent**. A player may explicitly target the engine despite an
exclusion, and two streams from one app can differ. Refresh on demand; `watch`
does not track ordinary player changes.

## Application exclusions

The engine installation includes a WirePlumber hook. These commands require
that hook to be loaded in the local session, but not GTK or an active route.
They are separate from `snapshot` and `watch`. Running a checkout alone does
not install the hook.

```sh
tonewoodctl applications
tonewoodctl applications exclude 'id:org.example.Player'
tonewoodctl applications restore 'id:org.example.Player'
```

Use the exact **second field** from the listing, not the example ID. Each
successful command returns the current list of identifiable playback apps and
saved exclusions, one UTF-8 `EXCLUDED<TAB>KEY<TAB>LABEL` record per key,
terminated by LF. No header; an empty list is valid. `1` means excluded, `0`
means normal routing. This is a preference, not a measurement of a stream’s
actual route. Labels are untrusted plain text, not unique identifiers.

The first available stream property wins: `application.id` (`id:`),
`application.process.binary` (`binary:`), then `application.name` (`name:`).
Matching is exact and case-sensitive. Invalid or missing identities and grouped
filter streams are skipped. Streams sharing a key share the rule, including
browser tabs. A change in the advertised identity can require a new exclusion.
Only listed keys can be changed. `restore` removes the exclusion, including
when the player is closed. Re-list to discover new players.

The default is normal processing. Exclusions are global across outputs and
presets. They skip automatic Tonewood insertion in System Output and fixed
Device mode, not a player's explicit choice of `tonewood`. **The excluded
path also skips gain and limiting and may be louder.** Changing a playing
stream can briefly interrupt it. No player target or desktop default is saved.

The controller checks WirePlumber’s in-memory reply, not link completion or
disk durability. WirePlumber saves its dedicated `tonewood-exclusions` state
asynchronously under `$XDG_STATE_HOME/wireplumber/` (normally
`~/.local/state/wireplumber/`). On failure, including missing policy or
unconfirmed change, exit 1; read again before deciding whether to retry.

## Start at Login

`tonewoodctl autostart status` reads the current user’s persistent enablement
of `tonewood.service`. `tonewoodctl autostart enable` and `tonewoodctl autostart disable`
request that state, skipping an already satisfied change. All three print
exactly `enabled` or `disabled` followed by LF on success (exit 0). No
PipeWire connection, route token or GUI is required. No audio state is read
or changed. A successful write is checked against the user manager.

These commands require the installed unit, `systemctl` on `PATH` and a
reachable systemd user manager. Missing, masked, runtime-only or otherwise
unsupported unit states and unconfirmed changes fail (exit 1). Do not assume
that failure means disabled or that a write had no effect. Re-read `status`;
do not automatically retry a write. The service is not enabled by installation.
`systemctl --user` manages the enablement link (normally in
`~/.config/systemd/user/graphical-session.target.wants/`); there is no
second setting in Tonewood’s configuration.

**Start at Login controls future starts, not the current route.** Enabling
it does not start or adopt an engine. Disabling it does not stop an engine or
remove existing supervision. At graphical login the desktop must start
`graphical-session.target`. The service starts System Output without GTK and
stops with that target. There is no automatic restart on failure, server loss
or explicit deactivation. Use the current two-part `ROUTE deactivate` to stop
processing, not `autostart disable` or a command addressed to a service name.

While enabled, the installed `tonewoodctl follow` also starts the user service
on manual activation. The service requires `systemd-notify`. The same `route`
format and ownership checks apply; `follow` additionally checks the engine
against the manager’s `MainPID`. Neither starting nor stopping changes the
login preference. Disabled units, sessions without a user manager, checkout
builds, custom PipeWire remotes and fixed routes use standalone activation.

`follow` rejects a masked unit or an enabled unit that is stale or belongs to
a different installation. An unconfirmed start, including a timeout, also
exits 1. **Do not retry automatically.** There is no standalone fallback after
delegation. A queued start may still complete. Read `snapshot` for the actual
route and output, then check `systemctl --user status tonewood.service`
before deciding whether to activate again.

## Bypass guard

`tonewoodctl bypass-guard status` reads a single user preference for all
outputs. `tonewoodctl bypass-guard enable` and `tonewoodctl bypass-guard disable`
save it without changing the current route or sound. All three work without
PipeWire, systemd or a GUI. Success prints exactly `enabled` or `disabled`
followed by LF (exit 0). On failure (exit 1), do not infer the setting or
retry a write automatically. Read `status` again.

**Disabled by default.** A missing file means disabled. If the setting is
unreadable, unsafe or malformed, `status` fails and the controller refuses
`bypass` and `restore` on a running route. Idle switches remain available.

When enabled, the controller checks both the current and requested processing
before staging a live `bypass` or `restore`, including reapplying a selection:

- At most one processing graph may be involved, **in addition to** Input Gain
  and Output Limiter. The two EQ layers share one graph, as do Harmonic Warmth
  and Dynamic Bass. A convolver at 0% Mix uses no graph.
- An unfinished edit or unconfirmed current controls also require a pause.
  For an otherwise eligible switch, the controller refreshes the controls
  as for `verify`. This writes the already-false update lock. A guard refusal
  exits 1 without replacing graphs or writing a selection or checkpoint.

Pause **all** sources feeding the route until the command finishes. The guard
cannot stop a source starting mid-command. It does not change what bypass
removes, control players or restrict detached Follow preparation. Older
controllers do not enforce it. See [failure and recovery](#failure-and-recovery).

## Following System Output

Run `tonewoodctl follow` **once while inactive**. This starts an
untargeted smart filter. It does not set the default or move individual
players. WirePlumber decides which streams enter it. The returned `route`
identifies the verified host, **not** a successful switch. Read `snapshot`;
for event-driven clients keep `watch` open. The engine follows even with no
clients. Starting without a current destination is allowed.

Use the two-part `route` only for `deactivate`. For **all** selection commands
(including `verify`, `save`, `load`, `bypass` and targeted `status`), substitute
`binding` for `ROUTE` in the table below. Fixed modes still use `route` for
everything. Keep the binding from the snapshot the user actually edited.
Discard outstanding edits on any binding change, even A → B → A, or if a
selection becomes unavailable. Do not retry writes with a newer token.
A successful snapshot can still report a switch in progress. If the lock wait
expires or the graph changes during discovery, wait for another notification
or request a fresh read. Never infer inactivity from a failed snapshot.

| `follow` | Meaning and action |
| --- | --- |
| `waiting` | No unique effective output. Leave the host running to wait. |
| `unsupported` | Unidentified, ambiguous, errored or non-FL/FR output. Select a compatible output on the desktop. |
| `conflict` | Another visible smart sink or exclusive playback stream/sink. The conservative hold applies even if it may concern a different output. Remove the conflict or deactivate. |
| `switching` | Old pair detached; selecting and applying this output’s own checkpoint, including bypass, or dry for a new recognised output. |
| `pending` | Accepted idle selection; editable, not linked. Playback triggers fresh verification of this selection, including idle edits. |
| `verifying` | Checking live controls and completed processing on the detached sink. |
| `linking` | Checking the current destination and establishing the two passive links. |
| `ready` | The engine confirmed processing progress, stereo links and destination rate. Not a continuous verification of DSP, levels or audible output. |
| `failed` | Selection, graph, asset, clock, profiler, link or confirmation failure. Stop playback and investigate. Switch to a known good output or deactivate. No automatic dry retry. |

Only `pending` and `ready` normally have selection fields. Otherwise expect
`check=unavailable`, `recovery=1` and no edits. These values during a transition
are not a request for manual recovery. `deactivate` remains available with a
verified owner. Missing or corrupt saved settings on a known configured output
must not silently drop attenuation. To start deliberately dry, stop playback,
deactivate and use a fixed `activate`. A missing checkpoint is indistinguishable
from an output that has never been configured.

A change of configured preference is only a hint to recheck the effective
output once if its notification is missed. It never selects a destination
itself. If both notifications are lost, the previous output may remain
audible. If `target` and `default_output` persistently disagree, stop
playback, deactivate and start `follow` again.

Follow requires the server profiler for a running check and supports 44.1 and
48 kHz. Switching or starting playback can lose initial audio; there is no
buffered replay. A physical connector can change before the engine hears about
it. On device loss, including Bluetooth, the engine follows the effective
output and restores its settings. The desktop and player decide whether
playback pauses. If paused, press Play in the player when ready; no restart
is needed. Otherwise audio can continue on the speakers. The engine never
sends Pause or Play.

## Commands

The table gives arguments after `tonewoodctl`. Use `DESTINATION` from
an `output` record and `ROUTE` from `route` or successful activation.
**In follow mode use `binding` instead of `ROUTE` except for `deactivate`.**

| Arguments | Behaviour on success |
| --- | --- |
| `--version` | Print the release version (e.g. `tonewoodctl 0.1.1` for the public beta) without `XDG_RUNTIME_DIR` or a PipeWire server. |
| `list` | One `DESTINATION<TAB>node.name` line per output. Use `snapshot` for display labels. |
| `presets` | One name per line, offline without PipeWire. Missing directory means empty; inaccessible storage can fail. |
| `graphic-presets` | List the eight [built-in graphic presets](#built-in-graphic-presets) offline. One `ID<TAB>BANDS` record per line. |
| `check-autoeq PATH` | Validate an [AutoEq profile](#parametric-eq) offline. Print `eq` or `graphic` on success, without applying or saving anything. |
| `autostart status`, `autostart enable`, `autostart disable` | Read or change [Start at Login](#start-at-login). Print `enabled` or `disabled` without touching the current route. |
| `bypass-guard status`, `bypass-guard enable`, `bypass-guard disable` | Read or change the global [bypass guard](#bypass-guard) offline. Print `enabled` or `disabled`. |
| `applications`, `applications exclude KEY`, `applications restore KEY` | List playback apps and [saved exclusions](#application-exclusions), optionally changing one first. |
| `status` or `ROUTE status` | Read-only route report. Untargeted `status` prints `inactive` when absent. |
| `follow` | Start [following System Output](#following-system-output). Print the stable `route`; read the selection from `snapshot`. |
| `activate --explicit DESTINATION` | Start a dry route for explicitly targeted playback. Print its `ROUTE` on one line. |
| `activate --device DESTINATION` | Start dry, requesting policy insertion at the chosen output. Print `ROUTE`. Not a default-device change or a guarantee of interception. |
| `resume --explicit DESTINATION` or `resume --device DESTINATION` | Restore this output, playback profile and connector’s last committed settings, including bypass. A recognised output with no checkpoint starts dry. Print `ROUTE`. Same targeting rules as `activate`. |
| `ROUTE compression DB` | Set the [Dynamic Compression](#dynamic-compression) threshold and enable it in one edit. |
| `ROUTE trim SCALE` | Set and enable linear trim, `0 < SCALE <= 1`. Live gain changes require confirmed audio progress. |
| `ROUTE warmth DB` | Set [Harmonic Warmth](#harmonic-warmth) intensity and enable it in one edit. |
| `ROUTE bass DB` | Set the [Dynamic Bass](#dynamic-bass) maximum boost and enable it in one edit. |
| `ROUTE eq BANDS` or `ROUTE eq DB@BANDS` | Set and enable [Parametric](#parametric-eq), even for ten fixed peaks. Omitting the preamp sets it to 0 dB. Example: `-6@pk:800:3:1`. |
| `ROUTE graphic BANDS` or `ROUTE graphic DB@BANDS` | Set and enable the [10-Band](#ten-band-graphic-eq) Custom curve. Requires a complete fixed grid. Omitting the preamp sets it to 0 dB. |
| `ROUTE graphic ID` or `ROUTE graphic custom` | Select and enable a built-in or restore this output’s Custom curve. `custom` fails if none exists. |
| `ROUTE autoeq PATH` | Import and enable one layer including its preamp. Matching fixed grids go to `graphic`, all other supported profiles to `eq`. The file name is irrelevant. |
| `ROUTE ir PATH` | Validate, copy and enable a [mono, stereo or true-stereo impulse](#impulse-responses) at 100% processed. |
| `ROUTE ir-mix PERCENT` | Set [Convolver Mix](#convolver-mix) and enable the selected impulse. Requires an impulse. Does not change master bypass. |
| `ROUTE crossfeed PROFILE` | Set and enable [Crossfeed](#crossfeed) in one edit. |
| `ROUTE stereo SETTINGS` | Set and enable [Stereo Tools](#stereo-tools) in one edit. |
| `ROUTE limiter DB` | Set the [Output Limiter](#output-limiter) ceiling and enable it in one edit. |
| `ROUTE STAGE on` or `ROUTE STAGE off` | For `compression`, `trim`, `warmth`, `bass`, `eq`, `graphic`, `ir`, `crossfeed`, `stereo` or `limiter`, enable a retained setting or disable without forgetting it. First `compression on` uses −24 dBFS; first `warmth on` uses +6 dB; first `bass on` uses +5 dB; first `crossfeed on` uses `default`; first `stereo on` selects neutral settings; first `limiter on` uses −1.0 dBFS. |
| `ROUTE save NAME` | Save a new preset, never overwrite. Does not save the route, device or master bypass. |
| `ROUTE replace NAME` | Explicitly replace an existing valid preset with the committed selection. Both `save` and `replace` make the name current. |
| `ROUTE rename OLD NEW` | Rename an existing valid preset without overwriting. Update the current name if it was `OLD`. |
| `ROUTE delete NAME` | Delete a valid preset. Clear its name if current; keep the selected settings and runtime impulse. |
| `ROUTE current-save EXPECTED NEW` | Like `save NEW`, only if `current_preset` equals `EXPECTED`. Pass an empty argument (`''` in a shell) for an unnamed selection. |
| `ROUTE current-replace NAME` | Like `replace NAME`, only if `NAME` is current. |
| `ROUTE current-rename OLD NEW` | Like `rename OLD NEW`, only if `OLD` is current. |
| `ROUTE current-delete NAME` | Like `delete NAME`, only if `NAME` is current. |
| `ROUTE load NAME` | Recall the chain and copy its validated impulse. Pause playback or bypass first. Keeps master bypass unchanged. |
| `ROUTE recall` | Restore this output’s last settings on an unconfigured route. Pause playback or bypass first. Keeps bypass on if either the route or checkpoint was bypassed. |
| `ROUTE bypass` | Keep the route but remove all stages, **including trim and the limiter**. Edits while bypassed do not restore processing. [Pause first for multiple effects](#bypass-guard). |
| `ROUTE restore` | Revalidate and reapply the whole selection, even if not bypassed. [Pause first for multiple effects](#bypass-guard). |
| `ROUTE verify` | While running, **writes** the already-false update lock to refresh controls. Fails if idle, unmatched or recovery is required. A match is not an audio or headroom measurement. |
| `ROUTE deactivate` | Stop the verified host and remove its route, even without a selection. In device and follow modes the host first allows 150 ms for WirePlumber to move automatically routed streams off the virtual sink when filter metadata is available. Playback continuity is not guaranteed. No checkpoint write at teardown. |

For actions on a displayed preset, keep the original route or binding and
`current_preset` from the same snapshot. Use the `current-` commands: the
controller checks that name under the command lock before changing any files.
A different name fails without writing. Read a fresh snapshot rather than
retrying against the new selection. This is a name check, not a revision check
for edits under the same name. The unguarded commands still allow explicit
operations on other presets. `watch` does not report every preset change.

Use absolute paths to regular files, not symlinks. `NAME` is 1–64 ASCII letters,
digits, hyphens, underscores or interior spaces. Presets use private XDG config
and data storage.

### Parametric EQ

`BANDS` is 1–32 comma-separated `kind:Hz:dB:Q` entries, under 2048 bytes.
If a client encounters an unfamiliar filter kind, it must decline to edit the
curve rather than skipping that band or treating it as a peak.

| Kind | Frequency (Hz) | Gain (dB) | Q |
| --- | --- | --- | --- |
| `pk` peak, `ls` low shelf, `hs` high shelf | `0 < Hz < 22050` | −24…24 | 0.1…20 |
| `hp` high-pass, `lp` low-pass | 20…20000 | must be 0 | 0.1…2 |
| `no` notch | 20…20000 | must be 0 | 0.1…20 |

For example, `ROUTE eq -3@hp:25:0:0.70710678,no:50:0:10,lp:16000:0:0.70710678`
sets a −3 dB preamp, rolls off rumble below 25 Hz, cuts a 50 Hz tone and rolls
off treble above 16 kHz. **Zero is a placeholder, not bypass.** The GTK editor
starts pass filters at Q ≈ 0.707 (−3 dB at cutoff). Higher Q can boost near
the cutoff, up to about +6.3 dB at Q 2. Notch starts at Q 10; higher Q narrows
the cut. The preview shows the ideal curve. Actual notch depth varies with
frequency and sample rate; do not assume total cancellation.

Use `tonewoodctl check-autoeq /absolute/path/to/profile.txt` to check a file
without a route, `XDG_RUNTIME_DIR` or a PipeWire server. Exit 0 prints one line:
`eq` (Parametric) or `graphic` ([10-Band](#ten-band-graphic-eq)). On rejection,
exit 1 leaves stdout empty. Both checking and importing report the first profile
error on stderr, with a one-based physical line number when applicable. Blank
and comment lines count. A check validates the file only, not a live route;
`ROUTE autoeq PATH` reads and validates the file again when applying it.

Both commands accept AutoEq text and a limited set of Equalizer APO-style
lines, not arbitrary APO configurations. Use `Preamp:` (−24…0 dB), then
consecutively numbered active filters with the same limits as above:

```text
Preamp: -3 dB
Filter 1: ON HP Fc 25 Hz
Filter 2: ON NO Fc 50 Hz Q 10
Filter 3: ON LPQ Fc 16000 Hz Q 0.70710678
Filter 4: ON PK Fc 100 Hz Gain 2 dB Q 1
```

`PK`, `LSC` and `HSC` require `Gain` and `Q`. Omit `Gain` for all other types.
`HP`/`LP` default to Q 0.70710678 when omitted. `HPQ`, `LPQ` and `NO` require
explicit `Q`; the [APO default](https://sourceforge.net/p/equalizerapo/code/ci/main/tree/filters/BiQuadFilterFactory.cpp)
for a bare notch is 30, outside the supported range. Unsupported filters reject
the whole import. Files must be nonempty and under 16 KiB, without NUL bytes.
LF and CRLF are accepted, with one optional UTF-8 BOM at the very start. Blank
lines and whole `#` comment lines may start with spaces or tabs. Inline comments
are errors. Match the case shown and use single spaces between fields, without
leading or trailing whitespace. Numbers use decimal digits, an optional leading
minus and an optional fractional part with digits on both sides of the point.

### Dynamic Compression

Off by default. `compression on` restores the last threshold or starts at
−24 dBFS. `compression -30` enables stronger compression; `compression -18`
is lighter. Use a minus sign and two decimal digits, `-36` through `-12`,
without spaces or units. `compression off` keeps the value. Edits do not
cancel master bypass. Presets and output checkpoints store `compression_enabled`
and `compression_db` together. If absent, the effect is off and unset.

Before Input Gain, both channels share one gain based on the louder channel's
smoothed power. Above threshold, every 2 dB of sustained increase becomes
1 dB. Quiet passages normally pass unchanged; after a loud passage the gain
needs time to recover. Player level affects the detector; Input Gain does not.
There is no makeup gain, volume adjustment or peak guarantee. Keep Output
Limiter independent. **Switching off or bypassing may make loud passages
substantially louder.**

Changing an active threshold during playback updates both detector controls
without restarting the graph. Large changes can still cause a level step.
`verify` checks both controls, not the momentary gain or audible output.

### Harmonic Warmth

Off by default. `warmth on` recalls the last intensity or starts at **+6 dB**.
Try `warmth 12` for a stronger effect. Use a whole decimal number from `-3`
to `18`, without a plus sign, leading zeros, `-0`, spaces or units.
`warmth off` retains the setting. These edits leave
master bypass unchanged. Presets and output checkpoints store `warmth_enabled`
and `warmth_db` together; absence means off and unset.

Intensity changes the level of the added harmonics, not the volume of the
original signal. Each 6 dB increase roughly doubles their amplitude. Louder
input produces proportionally more colour.
Input Gain comes first: reducing it leaves headroom and softens the effect.
Peaks can exceed full scale even at 0 dB intensity. There is no automatic trim
or limiting.

Warmth and Dynamic Bass have independent switches and share slot 5
(`observed` bit value 64 for either or both). Warmth alone needs no bass
plugin. Live adjustments to intensity or maximum boost preserve both effects’
histories. Toggling either effect rebuilds the shared graph and resets them.
`verify` checks both wet gains when Warmth is active and the boost when Bass
is active, not the resulting audio.

### Dynamic Bass

Off by default. `bass on` restores the retained maximum boost or starts at
+5 dB. `bass 3` selects +3 dB and enables the stage. Use a whole decimal
number from `1` to `15`, without sign, leading zeros, spaces or unit.
`bass off` retains the value. None of these commands clears master bypass.
Named presets and output checkpoints store `bass_enabled` and `bass_db`
together. If absent, the stage starts off and unset. Switching on and back
off at +5 dB alone does not mark such a preset modified.

After Harmonic Warmth and before EQ, a moving stereo bell follows prominent low
frequencies. This reinforces existing bass, not a deficit relative to the rest
of a track. The setting is a maximum filter boost, not a volume target or
peak ceiling. Leave input headroom: the effect does not change trim or enable
the limiter. There is no added audio delay. Applying the effect requires the
matching `dynamic-bass.so` beside the engine and controller.

During playback, changing only the maximum of an already active Dynamic Bass
updates `bass:Boost` in place after verification. Increases follow the normal
detector smoothing. If the current boost exceeds a lower maximum, it fades down
over about 2 ms starting at the next detector update (within about 4 ms total
once the plugin receives the change). `verify` checks the setting, not the
momentary gain. Enabling, disabling, idle edits and whole-chain restores still
use graph replacement; edits during bypass stay bypassed.

### Crossfeed

On headphones, each ear normally hears just one channel. Crossfeed sends a
filtered part of each channel to the opposite ear, mostly at low frequencies.
This can make instruments panned hard left or right sound less isolated.
It is not a mono mix. Choose one of three fixed BS2B profiles:

| `PROFILE` | Cutoff | Feed setting | Relative blend |
| --- | ---: | ---: | --- |
| `default` | 700 Hz | 4.5 dB | Strongest |
| `cmoy` | 700 Hz | 6 dB | Intermediate |
| `jmeier` | 650 Hz | 9.5 dB | Subtlest |

For example, `crossfeed cmoy` selects Cmoy and switches the stage on;
`crossfeed off` disables it and `crossfeed on` restores Cmoy. Changes leave
master bypass alone. Presets and output checkpoints keep the switch and
profile together (`crossfeed_enabled` and `crossfeed_profile`). Without these
fields the stage starts off with Default. Switching Default on and back off
does not mark such a preset modified.

Crossfeed runs after Convolver Mix and before Stereo Tools, at supported
rates of 44.1 and 48 kHz. Leave input headroom: transients can exceed full
scale, even with no other effects. Changing profile
replaces this stage and resets its filter history.

### Stereo Tools

`SETTINGS` is one colon-separated argument in the order
`width:balance:swap:left_us:right_us:invert_left:invert_right`. Use decimal
integers without whitespace, leading zeros, plus signs or negative zero.

- Width: `0` (mono average) to `200` percent; `100` keeps the original image.
  Above `100` the difference signal is boosted. Opposite-polarity material can
  peak at twice the input level at `200` (about +6.02 dB). Leave headroom with
  input gain, allowing for EQ and IR too. There is no automatic attenuation.
- Balance: `-100` (left only) to `100` (right only); `0` is centre. Attenuate
  the opposite output linearly, without boosting the preferred one.
- Swap and polarity inversion: `0` off, `1` on. Swap acts before the output
  balance, polarity and delays. Left and right refer to the final outputs.
- Delay: `0` to `20000` microseconds **per output**, shown as 0–20 ms in the
  GUI. PipeWire 1.6.12 converts to whole frames by truncating at the graph
  rate. A sub-frame setting can be inaudible. Editing replaces this stage,
  including its delay buffers, and can cause a brief discontinuity.

Examples after `tonewoodctl ROUTE` (use `binding` in follow mode):

```text
stereo 100:0:0:0:0:0:0    # neutral / Reset All
stereo 0:0:0:0:0:0:0      # mono on both outputs
stereo 125:-10:0:1000:0:0:0  # widen, favour left, delay left by 1 ms
stereo 100:0:1:0:0:0:0    # swap channels
stereo off                 # retain settings for stereo on
```

Stereo Tools follows convolution and Crossfeed, even for true-stereo impulses. Settings and
switch state are saved in presets and per-output checkpoints. If absent,
the stage starts off, not with the previous selection’s width.

### Output Limiter

Off by default. `limiter on` uses the last ceiling or −1.0 dBFS. For example,
`limiter -2.4` sets a new ceiling and enables the stage. Use a decimal number
from `-12` to `0` with at most one fractional digit, no leading zeros, plus
sign, unit, exponent or spaces. `limiter off` retains the ceiling. None of
these commands clears master bypass.

This is the last stage, after Stereo Tools. When either sample exceeds the
ceiling, both channels are reduced together, preserving their relative levels.
Attack is immediate; recovery is exponential with a fixed 100 ms time constant,
not a guarantee of full recovery in 100 ms. No lookahead, oversampling or makeup
gain. Changing the ceiling replaces this stage and resets its envelope.

Use it for occasional **sample** peaks. It does **not** limit peaks between
samples, later resampling, mixing or device volume. Leave input headroom;
sustained limiting can audibly change the sound. Switching off, bypassing or
deactivating can raise the volume. `verify` checks the actual ceiling control,
not audio levels. The matching `sample-limiter.so` must be installed beside
the engine and controller to apply the stage. No preset contains a plugin path.

Named presets and output checkpoints retain `limiter_enabled` and `limiter_db`
together, even when switched off. Without the pair the stage starts off and
unset. Switching on and back off at the default ceiling does not by itself
mark such a preset modified.

### Impulse responses

Use RIFF/WAVE or WAV Extensible, including WAV-formatted `.irs`, with PCM16,
PCM24, PCM32 or IEEE Float32 samples, 44100 or 48000 Hz, at most 2 seconds
and 2 MiB. The controller validates finite samples and requires a non-silent
response for each output. It preserves the original bytes. PipeWire resamples
**the impulse** when the graph rate differs. No automatic level adjustment.

- **Mono:** the same response processes each side independently.
- **Stereo:** channels 0 and 1 process left and right independently.
- **True stereo:** all four-channel files are interpreted as **LL, LR, RL, RR**
  in file order (JDSP convention, input first). Left output sums LL and RL;
  right sums LR and RR. Individual cross paths may be silent. This is not a
  quad speaker layout. Check the author's ordering before using a four-channel
  file; the WAV header cannot establish its intended routing.

Two paths can add at each output. Allow input headroom before enabling an
impulse, especially with EQ. The reported maximum absolute tap sum combines
all paths to each output at the original rate, not the whole effects chain.

### Convolver Mix

`ir-mix 35` blends 65% of the input to the convolver with 35% of its output.
Use a decimal integer from `0` to `100`, without a sign, spaces, leading zeros
or a percent sign. The original signal here **includes** any enabled Dynamic
Compression, Input Gain, Harmonic Warmth, Dynamic Bass and EQ.
In true stereo, the wet share applies to the sum of both paths for each ear.
Crossfeed, Stereo Tools and Output Limiter follow the blend, in that order.

- `0` leaves the Convolver switch on but removes its processing graph. Other
  stages keep working. `ir off` disables the stage without forgetting the mix.
- `100` uses only the impulse response. This is the default on import or when
  no mix is specified. Presets and output checkpoints retain the mix.
- Intermediate values use linear weights, not loudness matching. The original
  signal is not delayed to match the impulse. Delays and inverted polarity can
  cause cancellation, even silence. Leave headroom: changing the mix can raise
  the level. An edit replaces this stage and can cut off a reverb tail.

### Ten-band graphic EQ

`eq` (Parametric) and `graphic` (10-Band) are independent. Each edit sets
only that layer's filters and preamp (−24…0 dB); `off` retains both values and
`on` requires a configured layer. Reset one by sending its bands with all
gains zero and no preamp, **replacing pass and notch filters with flat peaks**
(`pk` at the same frequency and Q). Both layers are stored per output and in named presets.
For example, use `ROUTE autoeq /absolute/path/to/correction.txt` for a
parametric correction, then pass this single argument to `ROUTE graphic`
to add +3 dB at 1 and 2 kHz with a −4.5 dB graphic preamp:

```text
-4.5@pk:31.25:0:1.41421356,pk:62.5:0:1.41421356,pk:125:0:1.41421356,pk:250:0:1.41421356,pk:500:0:1.41421356,pk:1000:3:1.41421356,pk:2000:3:1.41421356,pk:4000:0:1.41421356,pk:8000:0:1.41421356,pk:16000:0:1.41421356
```

The controller requires ten `pk` filters at `31.25 × 2ⁱ` Hz (i = 0…9) in
order, Q √2 and gains of −12…12 dB in 0.1 dB steps. It also recognises the
rounded AutoEq layout with 31 and 62 Hz instead of 31.25 and 62.5, and
Q 1.41 throughout. Editing those gains retains the exported centres and Q.
Other valid filters remain parametric. `GraphicEQ:` response-point lists are **not** this file format.

The engine applies the sum of the enabled preamps **once**, then the enabled
parametric and graphic filters in that order. Input Gain is separate. The two
layers share slot 4 (`observed` bit value 2 if either is processing). Updating
either rebuilds this EQ graph and resets its filter histories. Boosts overlap:
+3 dB at the same frequency in both gives +6 dB before preamps. Do not enable
two representations of the same correction unless you intend to stack them.
The per-band limits do not bound the combined boost. Extreme overlapping
boosts can overflow the EQ’s floating-point output before the limiter.

### Built-in graphic presets

Use `tonewoodctl graphic-presets` to inspect the exact band values. For example,
`tonewoodctl ROUTE graphic warm` applies Warm in one edit during playback;
`tonewoodctl ROUTE graphic custom` brings back the last manual or imported
10-Band settings, including the preamp and any rounded centres and Q. Substitute
the current `binding` for `ROUTE` when following System Output. Neither command
changes Parametric, other effects, routing or master bypass.

| ID | Sound |
| --- | --- |
| `flat` | All ten bands at 0 dB. The layer stays enabled. |
| `warm` | Gently soften upper mids and treble. |
| `deep-warm` | Stronger, broader treble reduction. |
| `bright` | Reduce bass and lower mids relative to treble. |
| `vocal-clarity` | Favour the vocal range by reducing bass and upper treble. |
| `bass` | Keep low bass and reduce the rest. Static, unlike Dynamic Bass. |
| `soft-treble` | Soften the upper range, mostly around 8 kHz. |
| `v-shaped` | Recess the midrange relative to bass and treble. |

Built-ins use the standard grid, cuts only and **0 dB graphic preamp**.
Switching from a negative preamp can raise the level. These curves do not
prevent clipping elsewhere or compensate for perceived loudness.

Selecting built-ins leaves Custom untouched. Editing a slider or the preamp,
sending a band list (even one identical to a built-in), or importing a matching
fixed grid replaces Custom. Parametric imports do not. In GTK, Reset on a
built-in selects Flat without erasing Custom. Reset on Custom clears its gains
and preamp but keeps its centres and Q. `graphic off` / `on` retain the choice.

Output checkpoints remember both the selected built-in and Custom. A named
whole-chain preset stores only the chosen curve. Loading one with a built-in
keeps the destination output’s own Custom available. Selecting Custom instead
counts as a change to the chain.

## Storage

| Location | Contents |
| --- | --- |
| `$XDG_RUNTIME_DIR/tonewood/` | Current `selection`, possible unconfirmed `selection.next` and temporary `ir-*` copies. Not durable preferences. |
| `$XDG_CONFIG_HOME/tonewood/settings.conf` | Preferred scope and last named preset. Default config base `~/.config`. |
| `$XDG_CONFIG_HOME/tonewood/bypass-guard` | Global [bypass guard](#bypass-guard), independent of presets and the per-output bypass state. |
| `$XDG_CONFIG_HOME/tonewood/outputs/KEY/last.conf` | Last configured chain for this output, including master bypass and named base. |
| `$XDG_CONFIG_HOME/tonewood/presets/NAME.conf` | Named effect parameters, both EQ preamps, enable flags and optional IR basename. No master bypass. |
| `$XDG_DATA_HOME/tonewood/ir-*` | Private impulse copies belonging to named presets. Default data base `~/.local/share`. |
| `$XDG_DATA_HOME/tonewood/outputs/KEY/ir-*` | Independent private impulse for this output, if any. |

The controller records scope on successful fixed activation and preset name on
successful `save`, `replace` or `load`. A missing, unsafe or malformed
`settings.conf` gives `explicit` and an empty name. If the controller cannot
read an existing preferences file, it warns and skips the update rather than
overwriting the other field with a default. These global preferences do not
select a device or enable startup.

Named preset operations require an owned route and committed selection
without an unfinished edit. They never change routing. `save` and
`rename` refuse name collisions; `replace` publishes the new config atomically
after copying a changed impulse or reusing its own byte-identical copy.
Removing or replacing a preset does not remove
another preset's shared impulse or the independent checkpoint copy.

`KEY` is a private directory component, **not** a control token. It can
contain hardware identifiers: do not share directory listings or runtime
selections. The controller matches PCI bus path or USB serial with vendor,
product, output profile and selected ALSA route. Bluetooth uses the address,
playback profile and selected route if supplied. Explicitly virtual, cardless
sinks use their technical node name and optional profile. Names shown to the
user, registry IDs and session serials are not hardware identities. All three
routing modes share the same settings for a given output. A jack identifies
the connector, not the passive headphones attached to it. Hardware that
reports identical identifiers cannot reliably be distinguished. Conflicting
active connector names for one profile device prevent identification until a
clean enumeration. After card removal a surviving sink needs fresh node
properties; reuse of the numerical card ID alone is not enough.

A Bluetooth sink advertising a card must resolve to a Bluetooth card before
settings can be recalled. Until the first route enumeration completes, Follow
holds the output as `unsupported` and fixed `resume` fails. A missing card is
not a cardless sink. Genuinely cardless sinks and cards reporting no connector
still use the address and playback profile alone.

For a fixed route, `resume` validates the checkpoint and makes a
fresh private runtime copy of any impulse before starting the host, even for a
disabled stage. Enabled, unbypassed stages start in the native loopback; no
second `load` or `recall` command is required. An unreadable, malformed or
incomplete checkpoint fails activation rather than silently dropping attenuation.
For an intentional dry start on a fixed route use `activate`.
If the key is missing, ambiguous or unusable, `resume` and `recall` fail;
`activate` allows manual processing without per-output memory and warns on
stderr. Named presets remain available. The reference GUI’s **System Output**
switch starts `follow`, not a fixed route. It displays an existing fixed
route without changing it. No activation command runs on GUI open, close
or output discovery.

After committing a configured selection, the controller saves the chain,
including unnamed edits, retained disabled stages, bypass and changes to the
current preset name. A successful idle edit records desired settings; live
verification is still pending. Rejected or unfinished edits, opening or
closing the GUI, and deactivating an unedited dry session do not replace the
checkpoint. Unexpected device, host or server loss needs no final save.

Writes are best effort: a storage warning on stderr does not turn a
successful live edit into failure. After a failed save the previous checkpoint
still applies on the next `resume`. The controller reuses byte-identical IRs;
for a replacement it copies the new IR, publishes the config by rename, then
retires the previous private copy. Runtime and durable saves are separate;
there is no guarantee against a crash between them or power loss.

To recall a checkpoint **after** starting dry, use `ROUTE recall` only when `recovery=0`,
`compression_set=0`, `trim_scale=0`, `warmth_set=0`, `bass_set=0`, `crossfeed_set=0`,
`stereo_set=0`, `limiter_set=0` and `bands`, `graphic_bands`
and `impulse` are empty. Even disabled retained
settings prevent replacement. Recall validates the checkpoint and copies its
IR into runtime storage before applying the chain. It does not change the
last preset name. In contrast, `ROUTE restore` reapplies the **current**
selection and turns off bypass. Use `snapshot` and `presets` for inspection,
not direct file edits. See the [text import example](#parametric-eq).

## Package updates

The 0.1.0 and 0.1.1 betas use private engine protocol `0.8`. The first
stable release will use `1`. Use `snapshot`, not `--version`, to check
whether the running engine needs a restart.

For routes launched with `tonewoodctl` (including GTK and the optional user
service), compatible package replacements at the same location need no restart.
The running process keeps its existing code, private plugins and Follow helper.
New code in those components takes effect at the next activation. A replaced
file is not itself a PipeWire event: refresh `snapshot` after installation.
During a partial installation a command may fail; finish the update and read
again. Do not mix checkout and installed executables.

Check **`restart_required=1` before interpreting recovery**. This is a verified,
active route, not an indication that playback stopped. The controller reports the
actual Follow state, `check=unavailable`, `recovery=1` and no selection. Even
`ready` and `pending` are read-only. `status` reports the mismatch. Do not edit,
verify, bypass, restore or change presets; only explicit `ROUTE deactivate` can
change this route. A controller-first update can require restart without
`engine_updated`. A matching protocol never substitutes for owner verification.

To apply an incompatible update **stop playback and lower the volume first**.
For standalone **and** supervised routes, run `ROUTE deactivate` with the
current two-part `route`. Confirm `inactive`, then explicitly run `follow`
or, for a fixed route, `resume` with the original mode and a freshly confirmed
destination. `follow` honours [Start at Login](#start-at-login). There is no
automatic restart. Check the new snapshot, destination, gain, bypass and
recalled effects before resuming at low volume: `last_settings=1` does not
guarantee the most recent edit was saved, and a successful launch does not
establish successful recall.

A controller cannot adopt an engine without a verified launch record. Stop
any directly launched foreground host before replacing its executable.

## Failure and recovery

Graph commands assume one local server and one route per private XDG runtime
directory. Concurrent commands may fail immediately on the controller lock.
An incomplete, ambiguous or foreign route, unverifiable owner or server error
is **not** `inactive`: snapshot fails. Discard any partial stdout. Do not
adopt a namesake, start another route or infer that ordinary playback resumed.

`list`, `status` and edit commands do not use the snapshot format. Idle edits can
succeed pending playback. Failed changes may already have affected live sound;
there is no automatic rollback during playback. Stop or safely mute the source
before manual recovery: loss of attenuation, bypass and deactivation can all
raise the level.

**Bypassing or restoring multiple effects:** PipeWire can process audio
between graph changes. For example, a convolver can amplify the signal
before the EQ preamp is in place. The intermediate level can exceed both
bypass and the final level, even if the command succeeds. If interrupted,
the partial chain can remain audible. With `recovery=1`, `bypass` describes
the last committed selection, not necessarily the live signal.

**Interrupted Input Gain in follow mode:** if playback stops and resumes on
the same binding, the engine can restore the last committed gain (including
Off) before reconnecting. This may be louder than the interrupted edit. Only
a validated `trim`-only change qualifies. The engine checks the complete chain
and audio progress before clearing the unfinished edit. It never adopts the
requested value or rewrites the checkpoint during recovery. Read a fresh
`snapshot` after resume; do not retry the edit automatically. Fixed routes
and other interrupted edits still require explicit recovery on that output.

- `recovery=1` with a selection: show the last committed settings, block
  normal edits and preset operations on the route, and offer explicit
  `bypass`, `restore` or `deactivate`. A confirmed full replacement retires
  even a malformed unfinished-operation marker. A rejected record cannot
  authorize deleting an impulse. If the marker cannot be removed, the command
  fails; check a fresh snapshot before taking further action.
- In follow mode consult the [state table](#following-system-output) first.
  Loss of a destination does not by itself mean loss of the route. A foreign
  outgoing link causes the engine to withdraw its loopback rather than remove
  another client's link itself. Check ordinary playback at a safe level.
- Fixed `check=unavailable`: ownership was confirmed but the matching selection
  cannot be read or the output binding changed, including a connector change
  on the same sink. Offer only `deactivate`, not edits, bypass or restore.
  The old chain may still be audible; stop playback and reactivate explicitly.
- If the host, server or a fixed target disappears, rediscover and require explicit
  activation with a current destination. Never guess a replacement.
