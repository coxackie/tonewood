# Playback routing

WirePlumber routes players. The [host](../src/host.c) owns one PipeWire loopback:
`tonewood` (effects sink) → `tonewood.out` (passive stereo stream) → output.
It never moves players, sets defaults or device volume, or sends MPRIS commands.
[Control clients](../CONTROL.md) can exit without changing the route.

## Follow and fixed routes

- **Follow** (`follow`) leaves the [smart filter][smart] untargeted for policy
  insertion at the effective `default.audio.sink`. Tonewood disables automatic
  linking and target restoration on the outgoing leg and owns its two links.
- **Device** (`--device`) matches `filter.smart.target` to the chosen sink’s serial.
- **Explicit** (`--explicit`) adds an impossible `object.id = -1` match. Only
  deliberately targeted playback entered the filter under the tested policy.

Fixed modes pin `target.object` by serial, forbid moves and fallback, and check
FL → FL and FR → FR. Port, link or sink loss ends the host. A connector change
on the same sink can invalidate edits **without** switching the active chain.
`activate` starts dry; `resume` prepares that output’s settings before launch.

Follow waits if no output exists. Bluetooth loss can redirect sound to speakers;
the desktop and player decide whether to pause. A concurrent [metadata bind][relay]
can hide a switch. Hotplug while waiting or a `default.configured.audio.sink`
event triggers one reread after 100 ms unless an effective update arrives first.
The preference never selects a sink. Losing both events can leave the old output audible.

## Why Follow controls the outgoing links

On PipeWire 1.6.12 and WirePlumber 0.5.21, neither low priority nor disabling
reconnection kept the virtual sink out of default selection on output loss.
Tying [sm-objects][objects] metadata to the output destroyed an unrelated object on disconnect.

Automatic linking sent FL alone to mono and only FL/FR to 5.1 despite
`stream.dont-remix`. In isolated comparisons (12 switches per run, 48 kHz,
512-frame quantum), [numbered stereo frames](../tests/follow-frames.c) distinguished
two outputs’ processing by gain and impulse response (IR):

- Submitting prepared graphs on the default event sent 512 frames meant for B
  to A and 1,024 for A to B (8× the intended left amplitude on B). Reacting to
  the first link showed no mismatch in one run, but the path was already open.
- Waiting 50 ms before relinking cost 57 ms of silence per switch on average.
  Removing B’s IR after preparation left all 49,664 B frames with gain alone.

## Device identity and private state

[Discovery](../src/outputs.c) matches `device.id` and `card.profile.device` to
the card and its active output `Route`, not `EnumRoute` or a label. Replace the
map on device sync, even if empty. Reject stale, conflicting or duplicate identities.

- ALSA: PCI bus path or screened USB serial, vendor/product, profile and `Route.name`.
- Bluetooth: canonical address, playback role or profile, and route if present.
  If the sink names a card, require a matching BlueZ card and a known route map.
  A first empty map or an absent `Route` parameter confirms no connector; a
  pending first map or a failed enumeration does not. During later refreshes
  keep the last complete map until the device barrier.
- Explicitly virtual sinks without a card or device API: node name and optional profile.

A jack identifies a connector, not headphones. Without a unique key, fixed
`activate` allows manual edits but cannot remember them per output. All modes share
[checkpoints](../src/presets.c) in `$XDG_CONFIG_HOME/tonewood/outputs/KEY/last.conf`
and IRs in `$XDG_DATA_HOME/tonewood/outputs/KEY/`. Keep paths and runtime selections
private: keys can reveal hardware identity. Named presets are global. The controller
saves unnamed edits, disabled stages and bypass after runtime commit, not on shutdown
or switching. A failed save does not undo a live edit.

## Route and binding tokens

- `output` (`COOKIE:DESTINATION_SERIAL`) selects a sink from `snapshot`.
  Never persist session tokens as device identities.
- `route` (`COOKIE:EFFECT_SERIAL`) identifies the verified host for fixed-route
  commands and all deactivations. It does not confirm a successful switch.
- `binding` (`COOKIE:EFFECT_SERIAL:GENERATION`) scopes Follow selection commands.
  Discard edits on change or loss, even A → B → A. Never retry with a new token.

## Switching outputs

1. **Detach.** On output, connector or port change, the [follower](../src/follow.c)
   drops both links on the main loop, increments the generation and publishes
   `generation:destination-serial:state` in `tonewood.follow`. Sync before starting
   work. Require a unique, identified FL/FR sink. Even unrelated smart sinks or
   exclusive playback nodes can block linking.
2. **Prepare.** One [controller](../src/control.c) child at a time rechecks parent,
   binding and output on a separate connection under the `$XDG_RUNTIME_DIR/tonewood/`
   lock. No checkpoint means dry; unreadable settings or a broken IR fail the switch.
   Copy the IR privately, stage `selection.next` and apply all slots. Wait for
   adapter `Props` changes; a core sync alone does not confirm installation.
   If playback starts during a batch and expected controls are missing, refresh
   the controls once while detached. Never replay the installation or continue
   with an unconfirmed running batch.
3. **Verify while detached.** During playback require matching refreshed controls
   and a [completed sink cycle](../src/transition.c) at 44.1 or 48 kHz via the
   profiler. Pause invalidates progress. Publish an accepted selection by rename
   before retiring its predecessor’s IR. Idle selections stay editable and
   `pending`. On playback verify that runtime selection, not a fresh disk recall.
   Only an interrupted gain-only edit can recover here, using the committed gain.
4. **Reconnect.** Ignore superseded results. After another core sync, request two
   passive links. Require both active on the expected ports and a supported
   destination rate within three seconds for `ready`. Detach on suspension or
   failure; never retry dry. A foreign outgoing link or server loss ends the host.

## Application exclusions

The [hook](../data/tonewood-exclusions.lua) remembers policy’s original target for
one `select-target` event. For excluded streams it restores that target only if
compatible and replaced by `tonewood` marked `tonewood.exclusions=true`. Explicit
targets stand. Skipping automatic insertion also skips gain and limiting and may be louder.

[Match](../src/applications.c) the first available property exactly: `application.id`,
`application.process.binary`, then `application.name`. WirePlumber saves rules across
outputs asynchronously. The [installed hook](../data/90-tonewood.conf) depends on Lua
helpers and policy order. Without it, exclusion commands fail but processing works.

## Deactivation and WirePlumber

Bypass keeps the route. `deactivate` signals the verified host via pidfd. With
`filters` metadata available, Follow and Device set an impossible `filter.smart.target`
and allow 150 ms for policy to move players. Keep the key until sink removal:
clearing it early allowed relinking and triggered MPRIS Pause, as did omitting
the handoff. The [fixture](../tests/check-handoff.c) checks routing and Pause,
not continuity. Bluetooth loss can defer [rescans][rescan] for two seconds.

WirePlumber 0.5.21 logged two `wp_properties_get` assertions on removing a
loopback with filter metadata, even without Tonewood. The [filter hook][filters]
rescanned after [metadata cleanup][cleanup] but before node removal completed.

## Switching measurements and limits

One [engine capture](../tests/check-follow.c) recorded both downstream pairs on one
clock at 48 kHz / 512 frames. All 12 switches preserved the player and incoming
links. No wrong-chain or overlapping frames were detected. Silence averaged
16.9 ms per switch (longest 21.3 ms; 32 ms in other runs). Do not add skipped
frames to silence. This excludes startup, resume and hardware latency. A physical
connector can switch before notification.

**Open failure:** during [interrupted edits](../tests/check-lifecycle.c), A sometimes
went from stereo to right-only for 512 frames (10.7 ms), then silent. This affected
5 of 10 baseline and 1 of 10 allocator-tuned captures of 24 switches each, too few
to infer an allocator effect. Separate link removal is only a hypothesis. Keep the
[isolated checks](../tests/README.md) strict. Switching is neither atomic nor gapless.

[smart]: https://pipewire.pages.freedesktop.org/wireplumber/policies/smart_filters.html
[relay]: https://github.com/PipeWire/pipewire/blob/1.6.12/src/modules/module-metadata/metadata.c
[objects]: https://gitlab.freedesktop.org/pipewire/wireplumber/-/blob/0.5.21/src/scripts/sm-objects.lua
[rescan]: https://github.com/PipeWire/wireplumber/blob/0.5.21/src/scripts/linking/rescan.lua
[filters]: https://github.com/PipeWire/wireplumber/blob/0.5.21/src/scripts/lib/filter-utils.lua
[cleanup]: https://github.com/PipeWire/pipewire/blob/1.6.12/src/pipewire/impl-metadata.c
