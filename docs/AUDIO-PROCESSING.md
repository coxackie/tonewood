# Audio processing

The [host](../ARCHITECTURE.md) loads one passive stereo loopback. PipeWire
runs the processing in its sink adapter. No client needs sample access.
[Control values and file formats](../CONTROL.md#commands) belong to the
controller, not to the GTK widgets. The supported processing rates are 44.1
and 48 kHz. Do not force the desktop clock to match an imported file.

## Signal path and capacity

[Graph generation](../src/graphs.c) maps logical effects to adapter slots.
Processing runs from the highest slot down. Slot numbers are implementation
details, not preset identifiers. All ten effects can operate together.

| Slot | Signal order | Implementation |
| ---: | --- | --- |
| 7 | Dynamic Compression | Linked power detector and gain |
| 6 | Input Gain | Independent stereo attenuation |
| 5 | Harmonic Warmth → Dynamic Bass | Two-band excitation → private moving-bell plugin |
| 4 | Parametric EQ → 10-Band | One `param_eq` and the sum of enabled preamps |
| 3 | Convolver | Two or four convolution paths, optional dry/wet mix |
| 2 | Crossfeed | Rate-specific biquads and mixers |
| 1 | Stereo Tools | Signed matrix and optional delays |
| 0 | Output Limiter | Private linked sample limiter |

The [tested PipeWire adapter][adapter] has eight active slots and a ninth
**replacement handle**, not a ninth effect. A graph install occupies the spare
until its `Props` update completes. Even a subsequent clear can silently fail
in the same update. At full capacity, apply selected attenuation and limiting
first, clear obsolete effects, install remaining graphs, then retire obsolete
protection. Batch clears only; give each install its own acknowledgement and
check the partial and final results. This is [not atomic rollback](../ARCHITECTURE.md#selection-storage-and-recovery).
`filter-graph.disable` prevents updates, not processing; it is not bypass.

Declare stereo ports explicitly. An implicit eight-port EQ caused [four
instances][instances] of the downstream stereo convolver despite apparently
correct output. Separate slots preserve unaffected histories and contain failed
replacements. Sharing a slot couples the two histories when it is rebuilt.

Most processing uses [native built-ins][builtin]. Only [Dynamic Bass](../src/bass.c)
and [Output Limiter](../src/limiter.c) need private C LADSPA plugins. PipeWire
owns their buffers and instances. Allocate at creation, reset on activation,
retain state across blocks and release on cleanup. No locks, allocation, I/O
or logging in `run`. The host restricts `LADSPA_PATH` to its own directory;
presets cannot supply executable code or plugin paths.

## Compression and input headroom

Compression follows the source mix **before** headroom adjustments. Take the
larger instantaneous channel power (opposite polarities cannot cancel), then
smooth it through three 12 ms one-pole stages. For smoothed power `P` and
threshold power `T`, both channels get `(T / clamp(P, T, 100))^(1/4)`.
This gives 2:1 compression, no makeup gain and no peak guarantee. It reduces
loud passages, not just speech or noise. [JamesDSP's compander][compander]
instead responds to changes relative to local spectral averages.

With the −24 dBFS threshold, a sustained −8 dBFS test step settled 8 dB lower;
after a quiet cut the gain returned within 0.1 dB of unity in 88.4 ms. Updating
both active threshold controls together preserves the detector. Replacing the
graph briefly returned to unity in a −24 to −30 dBFS trial. Neither approach
guarantees a click-free edit. See the [compression regression](../tests/check-compression.c).

[Input Gain](../src/transition.c) is attenuation independent of the EQ layers.
For a live change, verify processing progress, install a temporary 20 ms stereo
ramp, verify its controls and count completed sink frames beyond the ramp
before installing static gain or clearing the slot. A timeout is not proof
of completion. The profiler subscription is temporary. Masking bypass with
another ramp on the playback leg caused a deep dip and risked leaving an
unverified envelope outside the controlled adapter.

## Warmth and bass

**Harmonic Warmth** adds second-order content to the original signal. Limit
excitation to roughly 560 Hz–6 kHz, split at 2 kHz, square each band separately
per channel, sum and high-pass at 300 Hz to reduce DC and low difference tones.
No oversampling. A half-scale 1 kHz sine produced a second harmonic at −35.02 dBc
at 0 dB intensity. The default +6 dB and maximum +18 dB scale only the added
signal, leaving stored intensities unchanged. Halving Input Gain reduces the
relative harmonic by 6.02 dB. Calibration at 1 kHz does not reproduce [JamesDSP's six-band tube
model][tube]: at 48 kHz the 8 kHz trial gave −80.40 vs −38.14 dBc.

**Dynamic Bass** filters and decimates the stereo average to about 500 Hz.
A 16-sample spectrum supplies the strongest frequency and spectral contrast
sets boost up to the chosen maximum. Interpolate interior peaks in log
magnitude. Smooth tuning at detector sample times, not PipeWire block
boundaries. Each full-rate channel has its own filter history; opposite-phase
bass can cancel in the detector. This is not listening-level compensation.

In a synthetic 25-note E1–E3 comparison at 48 kHz and +5 dB, the isolated
[JamesDSP bass stage][bass] and a non-interpolating model gave +2.45 to +5 dB.
Interpolation narrowed that range to +4 to +5 dB. Removing the reference delay
avoided inserting and skipping 192 frames on toggle in the 48 kHz prototype.
These are not whole-application comparisons or evidence of perceptual identity.
See the [independent model](../tests/bass-model.c) and [engine checks](../tests/check-dynamic.c).

Live Intensity and Boost changes preserve both effects' histories. A falling Boost
limit takes effect at the next detector tick with interpolation over one period
(88 or 96 frames). Toggling either effect rebuilds the shared graph. Warmth
alone does not require the bass plugin.

## Equalisation and convolution

The native [filename reader][reader] can silently skip unsupported filters or
lose a malformed preamp. [Validate the entire import](../src/autoeq.c) and emit
inline filters. Only a matching [fixed grid][grid] or its supported rounded
export goes to 10-Band. Arbitrary response points are not parametric bands.
Apply the sum of enabled preamps **once**, before up to 32 parametric and ten
graphic filters. Pass and notch filters with a zero gain field are not flat.

Replacing either EQ layer resets both histories. Two `param_eq` nodes in one
graph did not prevent this. Individual [biquads][biquad] also reset history on
coefficient changes. Submit graphic edits on release, not continuously. The
[preview](../gui/response.c) evaluates the filter magnitudes, not an audio tap;
it cannot account for other stages or predict transient clipping.

Validate the [impulse](../CONTROL.md#impulse-responses) with libsndfile, not
its suffix. PipeWire resamples the kernel if needed, not the playback clock.
Mono uses the same kernel twice; stereo uses independent kernels. Four-channel
responses follow [JamesDSP][matrix] and [EasyEffects][zita]: **LL, LR, RL, RR**,
input first. With `*` denoting convolution:

```text
left  = L * LL + R * RL
right = L * LR + R * RR
```

This convention cannot be inferred from a WAV header. Sum absolute taps of
both incoming paths per output to bound the original-rate IR alone, not a
resampled kernel or the whole chain. Mix is linear, without delay alignment;
phase cancellation is possible. At 0% omit the graph but keep the selection.
At 100% omit the dry branch. An edit can cut off a tail. IR length is not
processing latency. Avoid stacking two versions of the same correction.

## Spatial processing

Crossfeed sends a high-boost branch to the same ear and a low-pass branch to
the opposite ear. Fixed coefficients reproduce the linear response of
libbs2b 3.1.0 at both rates. Include compensation once and negate the feedback
coefficient for `bq_raw`. Do not rely on its nearest-rate selection at other
rates. Only the [reference test](../tests/check-crossfeed.c) needs libbs2b.
There is no final clamp.

For width `w`, use `M=(L+R)/2`, `S=(L−R)/2` and outputs `M±wS`. Negate `w`
to swap. Fold balance and polarity into the output rows and delay only when
requested. Report the smaller channel delay as common latency. This is not
adaptive multiband widening. At 200% width an opposite-polarity signal gains
6.02 dB. Combining both spatial graphs reproduced steady sound but a Crossfeed
change emptied channel delays; live coefficient edits were unreliable after
suspension. Keep them separate.

## Peaks and bypass

The optional limiter tracks the larger absolute channel sample or ceiling,
whichever is greatest. Rise immediately and decay toward that target with a
100 ms time constant. Multiply both channels by ceiling divided by envelope.
This preserves stereo relationships better than independent clipping. No
lookahead, oversampling or makeup gain. **Sample peaks are not true peaks**:
a quarter-rate sine with ±0.84 samples can reconstruct above +1 dBFS.

In isolated trials [SWH][swh] and [LSP][lsp] lookahead modes delayed samples
without matching graph latency reporting. LSP True Peak shifted the pulse by
364 frames at 48 kHz and inserted/skipped that many frames on enable/disable.
These were LADSPA trials, not EasyEffects' LV2 path. The selected limiter
favours timing and occasional overs, not sustained overload protection.

`headroom=review` is guidance, not clipping detection. **Bypass removes every
stage**, including gain and limiting. Route loss or a failed attenuating graph
can also raise levels abruptly. Test downstream samples separately from control
readback; see [validation](VALIDATION.md).

PipeWire can process a block between graph changes, even between clears in
one request. Remove other graphs first, then Input Gain, then Output Limiter.
Install selected gain and limiting before other effects on restore. This
order cannot cover opposing gains in separate graphs. For example, a +6 dB
convolver with a −12 dB EQ preamp gives −6 dB together. The convolver alone
can briefly give +6 dB, louder than either endpoint, or stay audible if the
controller exits mid-change.

The optional [bypass guard](../CONTROL.md#bypass-guard) refuses live switches
involving multiple graphs besides gain and limiting. It cannot prevent a
source starting halfway through an idle switch on a fixed route. Keep all
sources paused until the command completes.

## Provenance

Comparisons informed the design; no JamesDSP or EasyEffects code, profiles or
assets ship with Tonewood. Do not infer permission to copy individual DSP files
from the [desktop licence][desktop]: the [bundled engine][core] includes a
different licence text. Review each proposed dependency and retain applicable
[notices](../THIRD_PARTY.md), including for adapted GUI code.

[adapter]: https://github.com/PipeWire/pipewire/blob/1.6.12/spa/plugins/audioconvert/audioconvert.c
[instances]: https://github.com/PipeWire/pipewire/blob/1.6.12/spa/plugins/filter-graph/filter-graph.c#L1821-L1900
[builtin]: https://docs.pipewire.org/page_module_filter_chain.html
[reader]: https://github.com/PipeWire/pipewire/blob/1.6.12/spa/plugins/filter-graph/plugin_builtin.c#L1930-L1949
[grid]: https://github.com/jaakkopasanen/AutoEq/blob/7ae0f56d53074872b028649617a22bbb4232feb7/autoeq/constants.py#L74-L78
[biquad]: https://github.com/PipeWire/pipewire/blob/1.6.12/spa/plugins/audioconvert/biquad.c#L335-L342
[compander]: https://github.com/Audio4Linux/JDSP4Linux/blob/3b92457078f4b3943393b392d9f321dfda2424f8/libjamesdsp/subtree/Main/libjamesdsp/jni/jamesdsp/jdsp/Effects/dynamic.c#L1616-L1816
[tube]: https://github.com/Audio4Linux/JDSP4Linux/blob/3b92457078f4b3943393b392d9f321dfda2424f8/libjamesdsp/subtree/Main/libjamesdsp/jni/jamesdsp/jdsp/Effects/vacuumTube.c#L7-L127
[bass]: https://github.com/Audio4Linux/JDSP4Linux/blob/3b92457078f4b3943393b392d9f321dfda2424f8/libjamesdsp/subtree/Main/libjamesdsp/jni/jamesdsp/jdsp/Effects/dbb.c#L298-L446
[matrix]: https://github.com/Audio4Linux/JDSP4Linux/blob/3b92457078f4b3943393b392d9f321dfda2424f8/libjamesdsp/subtree/Main/libjamesdsp/jni/jamesdsp/jdsp/Effects/eel2/numericSys/FFTConvolver.c#L1253-L1278
[zita]: https://github.com/wwmm/easyeffects/blob/3d1ce79f45d490491b5eae869cda9b6868d4d00d/src/convolver_zita.cpp#L110-L148
[swh]: https://github.com/swh/ladspa/blob/v0.4.17/fast_lookahead_limiter_1913.xml
[lsp]: https://github.com/lsp-plugins/lsp-plugins-limiter/blob/1.0.38/src/main/plug/limiter.cpp
[desktop]: https://github.com/Audio4Linux/JDSP4Linux/blob/3b92457078f4b3943393b392d9f321dfda2424f8/meta/flatpak/me.timschneeberger.jdsp4linux.metainfo.xml#L22-L23
[core]: https://github.com/Audio4Linux/JDSP4Linux/blob/3b92457078f4b3943393b392d9f321dfda2424f8/libjamesdsp/subtree/Main/LICENSE#L1-L2
