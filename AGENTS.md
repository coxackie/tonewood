# Development instructions

Read [Contributing](CONTRIBUTING.md) and [Architecture](ARCHITECTURE.md)
before changing behaviour. Check [the roadmap](ROADMAP.md) for open
issues and deferred ideas, not instructions to implement them. The
[controller reference](CONTROL.md) defines the public interface. For audio
or routing work, read [processing](docs/AUDIO-PROCESSING.md) or
[routing](docs/ROUTING.md) and the [validation rules](docs/VALIDATION.md).

## Engineering principles

- Keep the C23 native PipeWire engine (host and disposable controller)
  buildable, installable and usable without GTK, libadwaita, a display
  or a GUI process.
- Use GTK4 and libadwaita only for a separate, optional C23 reference client.
  GUI exit or failure must leave processing unchanged.
- Full headless feature parity is a permanent acceptance criterion for
  every enhancement. All non-presentational GUI actions, engine state and
  measurements must be available to scripts and third-party clients through
  the same stable, documented `tonewoodctl` interface without a GUI installed.
- Keep processing, validation, preset management, routing and recovery
  decisions in the engine, not in frontends.
- Review `ENGINE_PROTOCOL` in `Makefile` for every engine change. Keep `0.8`
  for the public beta and set `1` for the first stable release. Otherwise bump
  only when old and new controllers, graphs, private plugins or shared formats
  cannot safely work together. Never reuse an identifier.
  Preserve verified upgrade detection and explicit deactivation across bumps;
  test replacements in isolation. Never restart audio from package hooks.
- Preserve standalone foreground operation. Keep `systemd --user`
  supervision opt-in and never require autostart.
- No Qt or GStreamer dependency.
- Prefer native PipeWire processing capabilities over custom DSP.
- Prefer small, maintained system libraries over bundled implementations.
- Keep the dependency list short and justify additions.
- Keep the application independent of music players.
- Prefer small, coherent modules with explicit ownership.
- Avoid speculative abstractions and unnecessary compatibility code.
- Aim for a stripped executable below 1 MB without compromising quality.
- Minimise CPU, memory and wakeups, particularly when idle.
- Follow the GNOME Human Interface Guidelines.
- Keep configuration readable and use appropriate XDG locations.

## Branding

The product name is Tonewood. Define the display name centrally in build
metadata and supply it to application code and desktop metadata from there.
Use `tonewood` for the engine, `tonewoodctl` for the controller and
`tonewood-gtk` for the optional GTK reference client.

Use neutral source filenames, function names and types.
Do not prefix every internal identifier with the product name.

Use the `tonewood` XDG namespace, `tonewood` and `tonewood.out` PipeWire
nodes and `io.github.coxackie.Tonewood` desktop ID. The Shell extension UUID
is `tonewood@local`. Keep these technical identifiers independent of display text.

## Audio engineering

- Keep blocking work, allocations, filesystem access, logging
  and GUI operations out of real-time processing callbacks.
- Document ownership and lifetime of processing state.
- Preserve audio continuity across ordinary track transitions.
- Do not introduce silent format conversions.
- Account for headroom, sample rate, latency and channel mapping.
- Bypass and recovery are fundamental requirements.
- Follow the desktop’s effective output, not the configured preference.
  Never move players, send playback commands or set the default or volume.
  Reject stale bindings even after a switch back to the same sink. Never
  infer inactivity from a failed snapshot or automatically retry a write.
- Keep settings per recognised output, profile and connector. Never persist
  transient IDs. Keep named presets portable and master bypass per output.
- Eight active graph slots are assigned. Preserve the spare for replacement.
  Check downstream audio independently of graph and control observations.

## Working with the maintainer

- Discuss architectural decisions before implementation.
- Make minimal, maintainable changes.
- Do not implement features during research-only discussions.
- Do not commit, push or create branches without a request.
- Do not install packages or modify host configuration without approval.
- Never change live audio routing, default devices, WirePlumber policy,
  persistent PipeWire configuration or running audio services without
  explicit authorisation and a recovery plan.

## Validation

- Write regression tests, fixtures and test orchestration in C23. Only the
  GNOME Shell extension uses JS tests. Keep shell and Make limited to build,
  isolation and launching. Use synthetic audio fixtures; run only through
  the [isolated launchers](tests/README.md). Stop if isolation fails.
  Get explicit permission for the delegated `check-supervision` scope.
- Rebuild and test the behaviour affected by each change.
- For new or changed engine behaviour, require focused headless regression
  coverage and update `CONTROL.md` for any interface changes. GUI tests
  alone are not evidence of parity.
- Reserve comprehensive validation for releases or broad changes.
- Preserve strict compiler warnings and meaningful assertions.
- Report actual measurements, failures and untested behaviour honestly.

Every code-change summary must report net production lines:
added minus removed nonblank physical lines containing code.
Exclude tests, test-only helpers, blank lines, comment-only lines,
documentation and generated files. Report hand-written UI markup
and CSS separately from C.
