# Performance with the clients closed

Measure the process that owns the graph. In Tonewood that is `tonewood`, not
`tonewoodctl`, GTK or the PipeWire server. Also measure PipeWire and WirePlumber
against direct playback to catch work moved elsewhere. Separate playing,
suspended, bypassed and deactivated routes. Bypass leaves the host running;
deactivation releases it.

## A measured baseline

These isolated measurements used a development build with **engine protocol
`0.7`**, not the [0.1.0 beta](../CONTROL.md#package-updates). The test system
ran Arch Linux x86-64, glibc 2.44, PipeWire 1.6.12 and WirePlumber 0.5.21,
with synthetic stereo sinks at 48 kHz, a 512-frame quantum and no GUI.
The table covers the engine alone, excluding the
player, recorders, controller and services. CPU is steady playback time, not
the cost of switching; 10 ms/s is 1% of one core.

| Workload | CPU (ms/s) | Playing private / PSS (KiB) | Suspended private / PSS (KiB) |
| --- | ---: | ---: | ---: |
| Fixed device: gain, three EQ bands, stereo IR | 2.463 | 3,544 / 5,306 | 3,536 / 5,297 |
| Follow: same three stages | 3.758 | 3,584 / 5,341 | 3,560 / 5,246 |
| Follow: all ten effects after 400 switches | 10.790 | 7,220 / 8,177 | 7,220 / 8,125 |

The first two samples lasted six seconds, the last three seconds. They answer
different questions; do not subtract the rows to estimate one effect's cost.
Across the long run, active private memory ranged from 7,184 to 7,268 KiB.
Five six-second suspended samples recorded no engine CPU time or scheduled
slices. That is not a measurement of hardware wakeups or proof of zero cost on
a busy desktop. Registry events, a client subscription or an edit can wake work.

## Why memory is managed in the host

Two different mechanisms produced growth. Neither called for a change to
the desktop session's allocator or a periodic cleanup task.

**Library lifetime.** WirePlumber can host the loopback itself. With EQ and
convolution, the standalone C host cost about 1.1 MiB more combined suspended
PSS in an early comparison. But unloading the last convolution graph repeatedly
on the tested FFTW-backed build added about 9 MiB of private memory over 50
warmed cycles in either owner. PipeWire destroys [FFT plans][plans]; library
unloading can strand planner allocations. This was not a count of leaked nodes.

The host alone sets `PIPEWIRE_DLCLOSE=false`. Keeping libraries mapped cost
about 12 KiB of growth over 50 comparable cycles and avoids pinning a particular
FFTW soname. It retains other plugins too. After repeated route removal,
shared-service PSS rose by 160 KiB with disposable hosts versus 9,000 KiB with
WirePlumber ownership between cycles 1 and 50. These are different experiments,
not additive savings. Do not invoke [global FFTW cleanup][cleanup] in a shared
process: it invalidates other plans. Private LADSPA libraries have a separate
[upgrade lifetime](../ARCHITECTURE.md#running-engine-upgrades).

**Heap retention.** Replacing a full chain even without interruption increased
the dirty heap; verifying controls alone did not. The [host](../src/host.c)
requests a 128 KiB `M_MMAP_THRESHOLD` before loading plugins or starting
PipeWire threads on glibc, respecting existing allocator settings. This avoids
relying on the adaptive threshold for large temporary allocations. It is optional,
not a real-time operation or a system-wide tuning recommendation.

| Isolated playback, 48 kHz | Switches | Private KiB before | With host setting |
| --- | ---: | ---: | ---: |
| Ten-filter EQ, 512 frames | 40 | 3,164 | 3,176 |
| Full chain, 512 frames | 100 | 22,640 | 8,264 |
| Full chain, 128 frames | 40 | 22,880 | 8,216 |

Fresh stripped hosts used the same two synthetic outputs. The full chain
included a 4,800-frame stereo impulse. At 512 frames mean CPU over the last
90 switches fell from 8.62 to 5.51 ms per switch, **not** the duration of an
audio gap. Subsequent bypass/restore pairs incurred 37 additional minor faults
per pair on the main thread, none observed on the audio thread. The
[intermittent stereo failure](ROUTING.md#switching-measurements-and-limits)
was observed both before and after tuning. Memory stabilisation does not prove
leak freedom or switching correctness.

## Repeating comparisons

Use the [isolated resource modes](../tests/README.md#resource-comparisons),
one at a time, on a quiet system. `follow cost` compares equivalent fixed and
Follow routes; [lifecycle stress](../tests/README.md#lifecycle-stress) measures
retention under churn. These run today's code, not the retired alternatives.

- Report hardware class, build flags, versions, allocator, rate, quantum,
  active stages, impulse layout and length, warm-up, sample window and repeats.
- Use [scheduler time and `smaps_rollup`](../tests/cost.c). RSS charges shared
  pages in full; PSS apportions them. Record private memory and descriptor
  counts before, during and after churn. Distinguish host from combined figures.
- Use matched fresh sessions and interleave comparisons. Keep observers and
  recorders consistent; use separate runs without them to measure overhead.
  Report variation, underruns and failure cases, not just the fastest run.
- Measure added frames against simultaneous direct playback. IR length, graph
  quantum, command duration and physical output latency are different quantities.

[plans]: https://github.com/PipeWire/pipewire/blob/1.6.12/spa/plugins/filter-graph/audio-dsp-c.c
[cleanup]: https://www.fftw.org/fftw3_doc/Using-Plans.html
