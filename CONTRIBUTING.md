# Contributing to Tonewood

Start with the [user guide](GUIDE.md), [architecture](ARCHITECTURE.md) and
[roadmap](ROADMAP.md). Discuss changes to routing, the public interface,
processing order or dependencies before implementing them. A useful change
should solve a listening problem without making everyone run more software.

## Build from a checkout

See [requirements](GUIDE.md#requirements) for build tools, playback policy and
optional clients, and [distribution coverage](docs/VALIDATION.md#distribution-coverage)
for the tested x86-64 environments.
A full checkout includes the tests. No installation, desktop or live audio
session is required to compile the engine.

```sh
make                         # engine, controller and private plugins
./build/tonewoodctl --version
make gui                     # also build the optional GTK client
```

`make compile_flags.txt` and `make gui/compile_flags.txt` generate local editor
flags. Keep build products out of Git. Never rebuild in place over running
executables or plugins. Use a separate checkout or deactivate the route first.

## Where to change things

| Concern | Start here |
| --- | --- |
| Lifetime, output observation and switching | [host](src/host.c), [outputs](src/outputs.c), [follower](src/follow.c), [routing decisions](docs/ROUTING.md) |
| Commands, edits and storage | [controller](src/control.c), [validation](src/effects.c), [presets](src/presets.c), [public contract](CONTROL.md) |
| Signal path and transitions | [graphs](src/graphs.c), [gain ramp](src/transition.c), [processing decisions](docs/AUDIO-PROCESSING.md) |
| Exclusions and login | [controller](src/applications.c), [WirePlumber hook](data/tonewood-exclusions.lua), [supervision](src/autostart.c) |
| Optional clients | [GTK client](gui/client.c), [Shell controller](gnome/controller.js) |

Keep code small, C11 and explicit about ownership. Prefer PipeWire built-ins,
then maintained system libraries. Explain any original DSP or new dependency.
Do not allocate, lock, log or perform I/O in real-time processing. Keep the
clients disposable and follow the [GNOME HIG](https://developer.gnome.org/hig/).

**Headless parity is required.** Expose all non-presentational actions and
state through `tonewoodctl`. Document interface changes in `CONTROL.md` and
cover them with a headless regression. Review [engine compatibility](ARCHITECTURE.md#running-engine-upgrades)
even if the public command line has not changed. Preserve explicit shutdown of
a verified older engine; never add package hooks that restart audio.

Use synthetic fixtures with clear provenance. Original contributions are
[GPL-3.0-only](LICENSE). Keep the [notices](THIRD_PARTY.md) and applicable
licence files with adapted material. Do not submit commercial audio, downloaded
headphone corrections, personal impulses or private configuration.

## Test and report

Run the affected [isolated suites](tests/README.md) one at a time. Use C11
for tests, fixtures and orchestration except for GNOME Shell's JS fixtures.
Shell and Make are for building, isolating and launching. If isolation fails,
stop. Never try the test binary on a live desktop. For audio changes include
sample evidence, not just successful command output. For resource claims give
the [baseline and measurement conditions](docs/PERFORMANCE.md).

When reporting a bug, include:

- Tonewood, PipeWire and WirePlumber versions, distribution and architecture;
  for a client issue, include GTK/libadwaita or Shell versions.
- How processing started, route mode, output type, effects and bypass state,
  steps to reproduce, expected result and what actually happened. Did the
  problem persist with GTK closed?
- For a failing test, the command and first failure. Keep timeouts and
  intermittent failures visible even if a later run passed.

Redact device names, addresses, hardware keys, paths, app lists and preset
names. Do not post raw `snapshot` output, PipeWire dumps or storage trees.
Never change live routing or restart audio services to gather a report.

## Release checklist

1. Update the release version in the [Makefile](Makefile), user-facing status
   and [changelog](CHANGELOG.md). Check package versions against the release.
   Review `ENGINE_PROTOCOL` independently. Verify URLs, licence notices and
   the files included in the public source.
2. Build headless and optional clients from a clean checkout with no private
   files. Run the [release checks](docs/VALIDATION.md#release-checks). Record
   exact results, exceptions and known limitations for that candidate.
3. Run `make dist` to create `build/tonewood-<version>.tar.gz` (override
   `DIST_DIR` to change the output directory). Rebuild from the extracted
   archive and compare SHA-256 checksums. Pin the verified checksum in the
   release recipe. Build both packages in isolation and inspect their contents.
4. List the [release targets](#release-packages) in the GitHub release notes.
   For each distribution, give the tested version, architecture, package format
   and exact asset names. Explain that headless users need only `tonewood` and
   desktop users need both matching packages. Check the list against the assets.
5. Verify the [release packages](#release-packages), matching source and notices.
   The production archive omits tests and development docs; keep the full source
   revision available. Tagging, publishing a release and publishing to the AUR
   are separate maintainer decisions.
6. Once published, verify both [AUR package pages](packaging/README.md)
   against the release source and checksum. Link `tonewood` and `tonewood-gtk`
   alongside the Arch binaries in the README, installation guide and release notes.

## Release packages

Starting with the [0.1.0 public beta](CHANGELOG.md), **every GitHub Release**
should use GitHub Actions to build and attach six native x86-64 packages from
the same tagged revision. This is the release plan, not an existing download
service.

| Build environment | Format | Packages |
| --- | --- | --- |
| Arch Linux | `.pkg.tar.zst` | `tonewood`, `tonewood-gtk` |
| Fedora 45 | `.rpm` | `tonewood`, `tonewood-gtk` |
| Ubuntu 26.10 | `.deb` | `tonewood`, `tonewood-gtk` |

Build from the verified source archive against each target’s stock
repositories. Verify a clean engine install without GTK, then the matching
`tonewood-gtk` package without GNOME Shell. The desktop package must require
that exact engine version. Run the [isolated checks](docs/VALIDATION.md#release-checks)
from the full checkout. Review the complete set of packages, source archive
and SHA-256 checksums before publication. Recheck target versions as each
distribution reaches end of support.
