<!--
SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates
SPDX-License-Identifier: Apache-2.0

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    https://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
-->

# Native log-mel audio preprocessing

Status: model-independent implementation validated in the development container on 2026-11-11.

## Goal and existing boundaries

Provide model-independent log-mel preprocessing, voice-activity decoding and
keyword classification through the existing OPK audio path. Preserve the supported
Silero PCM path; model-specific settings belong in model-local configuration.

Keep the existing ownership split:

- `opkinfer` owns PCM conversion, sample positions, scheduled windows and resets.
- `GenericAudioPreprocess` binds the next inference input and calls a local
  audio tensor builder under `ops-std/preproc`, like image preprocessing.
- The builder configures one PCM or log-mel conversion and binds its kernel.
  The selected implementation owns its processing state and numerical rules.
- Inference owns tensors and recurrent feedback; parsers emit existing
  `VoiceActivityDetections` and `Classifications` payloads.
- `TurnDetector` owns retained conversation audio and pause-based assessment.
- `opksrc` and the existing web frontend own browser microphone capture.

No new downloader, inference engine, media transport, persistent result schema,
general stage scheduler, or unused accelerator abstraction is needed.

### Preprocessing responsibilities

`GenericAudioPreprocess` selects the PCM source and target tensor, obtains its
writable storage, invokes the bound builder, and supplies inference identity.
It forwards scheduler timing without interpreting the frontend's normalization
or cadence. It owns no PCM context, FFT state or rolling-window position.

The audio tensor builder validates configuration and tensor compatibility, then
binds exactly one supported implementation. PCM copying owns its optional
retained context and contiguous-hop checks. Log-mel processing owns its FFT,
normalization statistics and rolling-cadence checks. Their state resets on
reconfiguration, rebind and stream discontinuity. Invalid configuration or a
failed bind must not leave a previous implementation executable. A failed
processing call must preserve the destination and retained state.

Keep the builder local to audio preprocessing; the existing image builder's
image-specific interface does not need generalization. Preserve the profiles'
numeric behavior. Configuration limits and the feature
shape calculation have one implementation owner, reused during validation and
binding rather than copied into the Op.

Processing is allocation-free after binding.

For an audio inference stage, `OpChain` first uses the immediately preceding
`OpInterfaceAudioPreprocessor`'s scheduled PCM window. Without that interface,
retain the supported fixed-shape raw-PCM fallback and reject log-mel input.
Tensor conversion rules belong to the bound preprocessor. Preserve the chain's
shape checks for every audio input, including inputs not selected by that
preprocessor. The chain still rejects inconsistent scheduled windows and inner
Op loops.

## Feature contract

Input is finite mono Float32 PCM at 16 kHz, obtained from `PcmRingBuffer::View`,
including wrapped views. Output is contiguous Float32, `[T,M]` or `[M,T]` as
selected by configuration, with optional singleton leading dimensions. Tensor shape supplies frame and mel
counts; incompatible kinds, types, dimensions, non-finite input and missing
storage fail explicitly before inference. Check FFT power, log features and
normalized output for finiteness as well; finite PCM can overflow Float32 power.

`CpuLogMelSpectrogram` and `LogMelSpectrogramConfig`, in files named after the
algorithm, implement this supported frontend family:

1. An unnormalized real FFT, with a configurable periodic Hann window centered
   inside it (floor of half the difference on the left). Generate its coefficients
   with Float32 phase and cosine arithmetic, consistent with the Float32 frontend.
2. No waveform padding by default. Optional centered reflection pads half an FFT
   on each side without repeating boundary samples. This native log-mel path has
   no dither or pre-emphasis; PCM pre-emphasis is a separate option described below.
3. Squared complex magnitude by default, or magnitude when configured, then
   HTK triangular mel filters over a configured frequency range,
   without filter-area normalization.
4. Natural logarithm of `mel_value + logOffset`.
5. The selected normalization below.

The 16 kHz input rate is the existing audio runtime contract. Periodic Hann,
HTK and natural logarithm define the supported algorithm; this is not a promise
to reproduce every possible frontend dialect.
Model-specific dimensions, frequency limits and normalization settings belong
in model-local opchains. Use GStreamer's existing
`gstreamer-fft-1.0` float FFT facility. Allocate the FFT plan, window and mel
coefficients once per bound Op, release them with that Op, and allocate rolling
statistics only for rolling normalization. Do not directly link FFTW or add a
new FFT implementation/dependency.

`GenericAudioPreprocess` gains a `logMel` object with required fields:

- `windowSampleCount`: scheduled PCM window length (`fftSize`–960000).
- `fftSize`: even FFT length, 4–4096, with prime factors only 2, 3 and 5.
  These sizes use the FFT library's allocation-free butterflies; length 2
  would enter its generic allocating radix-1 path.
- `windowLengthSamples`: periodic Hann length, 2–`fftSize`.
- `frameHopSamples`: distance between FFT frame starts, 1–`windowSampleCount`.
- `minFrequencyHz`, `maxFrequencyHz`: finite limits, `0 <= min < max <= 8000`.
  Mel-filter breakpoints must remain distinct and ordered in Float32 arithmetic.
- `logOffset`: finite, positive and representable as a positive Float32.
- `layout`: `time-major` (`[T,M]`) or `mel-major` (`[M,T]`).
- `normalization`: `{ "kind": "none" }`,
  `{ "kind": "window", "epsilon": E }`, or
  `{ "kind": "rolling", "epsilon": E, "historyFrames": K }`.
  E is finite and positive; K is an integer from 1 to 4096. Reject fields
  irrelevant to the selected normalization, as well as unknown fields.

`AudioLogMel` requires this object. `AudioPcm` rejects it. Existing PCM
`contextSampleCount` remains available only for PCM. Bins come from the
configured layout's mel axis, and frames must equal
`1 + floor((windowSampleCount - fftSize) / frameHopSamples)`; all preceding
dimensions are singleton. With `centerPadding: "reflect"`, the available frame count is
`1 + floor(windowSampleCount / frameHopSamples)`. Optional `frameCount` selects
that many leading frames, must be positive, and cannot exceed the available
count. Omission emits all available frames. Reflection is local to each scheduled
PCM window; it does not retain context from previous windows.
Optional `spectrum` accepts `power` (default) or `magnitude`; the latter takes
the square root of FFT power before mel projection. `centerPadding` defaults
to `none`. These options do not change existing configurations. Support 1–512 mel bins and at most 1,048,576 output
values. These bounds limit resource use, not model identities. The opchain and model schemas validate these contracts, while bind
checks tensor agreement with the loaded model. `OpChain` obtains the scheduled
PCM window from the adjacent preprocessor for log-mel inference; bare log-mel
inference fails setup. Audio chains remain unlooped, and all stages must agree
on the scheduled PCM window length.

Window normalization computes one mean and sample standard deviation (N−1)
over all log-mel values and returns `(x - mean)/(std + epsilon)`; require at
least two values. Use float64 reductions for numerical stability. With `none`,
return the unnormalized log-mel values. Constant features normalize to zero.
Float64 reductions avoid cancellation artifacts on constant features.

Rolling normalization computes global mean and population variance over all
bins of the latest `historyFrames` frames, including the current frame. Accumulate moments in
float64, clamp roundoff below zero before sqrt, and add `epsilon` to the standard
deviation. Require `windowSampleCount == fftSize` and `centerPadding: "none"`. On a new stream use only
observed frames; reset statistics and ONNX recurrent feedback on discontinuity.
Require the scheduler hop to equal `frameHopSamples` and contiguous frame
positions; invalid cadence is an error. Allocate history only at configuration.
Evaluate candidate moments and normalized features before committing the one
history slot, counters and next position; processing must not copy or allocate
a history vector. Output layout must not change normalization semantics.

## Model-independent output parsers

Voice-activity decoding, hysteresis and Silero configuration use the existing
[voice-activity parser contract](perception.md#voice-activity-results).

`KeywordClassificationParser.{h,cpp}` consumes a Float32 class vector with
optional singleton leading dimensions. Required configuration is
`outputTensorIndex` (0–15), `activation` (`softmax` or `none`),
`confidenceThreshold` (finite, [0,1]), a nonempty `labelSet` identifying the
ordered vocabulary, and `labels` (nonempty array of nonempty strings or nulls,
at least one string). Its length must match the tensor's
class axis. Null suppresses that class at any position; there is no fixed
class count, keyword list or unknown/noise index. Softmax and argmax include
all classes. If the winning label is null, retain an empty assessment; do not select a
runner-up. `none` accepts finite scores in [0,1]. Accept one winner when its
score is >= the configured threshold, compared in the Float32 score domain;
ties select the first index. Publish `Classifications` with `kind=Categorical`,
the configured label-set identity and producer/model identity. Its `subject_id`
references a scheduler-derived observation in the `AudioWindows` payload in the
same packet; it does not invent a spatial subject or reuse an input buffer. A valid
window with no accepted keyword still publishes one classification with empty
candidates. Invalid timing or tensors fail without an empty-success substitute.
See [audio classification windows](perception.md#audio-classification-windows)
for source/session/segment identity, sample-rate/PTS semantics and comparison.

Parser IDs name the operation rather than a model. Model names belong in
model-local descriptors, runnable profiles and artifact integration tests.
Shared algorithms and their unit tests use algorithm or payload-based filenames.

### Audio event classifications

`AudioEventClassificationParser` publishes typed `Classifications` payloads with
categorical kind. It requires `outputTensorIndex`, `activation` (`sigmoid` for
logits or `none` for probabilities), `confidenceThreshold`, positive `topK`, a
nonempty `labelSet` identifying the class vocabulary, and a `labels` array
matching the Float32 class vector. The configured `labelSet` is published as the
classification's `label_set`; YAMNet uses `audioset:yamnet-521`.

Leading tensor dimensions must be singleton. Labels are nonempty strings or
null, with at least one string. Null suppresses that class independently.

All scores must be finite; `none` additionally requires [0,1]. Sigmoid is computed
stably per class, without normalizing across classes. Candidates at or above the
Float32 threshold are sorted by descending probability, ties by ascending class
index, and limited to `topK`. Every successful assessment publishes one typed
`Classifications` payload. If no classes qualify (including when qualifying classes
have null labels), its classification retains its kind, label set and subject
identity with an empty candidate list. This distinguishes an empty assessment from
disabled, skipped or unavailable output. Each payload preserves model, inference
element, producer and parent-object identity. Invalid input still returns an error
without appending a payload.
Classification results do not carry audio-window bounds. See the
[YAMNet model](../../config/models/yamnet-esc/index.md) for its frontend and artifacts.

## Conversation audio and metadata

The voice-pipeline demo accepts `--pipeline PATH` through the existing JSON
loader. Its default uses Silero VAD and SmartTurn; custom pipelines keep their
VAD/turn inference element named `voice`. See the
[voice demo](../../development/examples/voice-pipeline/README.md).

Custom pipelines can add independently scheduled keyword inference in an
`opkinfer name=keywords` branch, with the postprocessor's `instanceId` set to
`opk-std-ops-GenericPostprocess-0`. Keep it separate from the conversation's
terminal turn-detection branch: `AbortChain` skips the remaining Op stages.
The demo receives its classifications through the runtime callback and prints
only accepted candidates; empty window assessments do not create keyword events.
Keyword assessments do not control conversation completion.

Before microphone audio arrives, `opksrc` emits placeholder silence marked
`GAP`. The audio scheduler resets and skips those buffers, so they do not advance
normalization state or conversation timers. Inference waits for a complete
window of real audio.

The web frontend displays VAD/turn probabilities and state, and keyword candidates
with their audio-window bounds. Its view model preserves 64-bit sample/segment/
timestamp values and absent timestamps. Audio assessments stay visible between inference
windows and clear when the source resets or stops. Video results describe the
current frame. Turn-model assessments remain distinct from the conversation
controller's final turn decisions.

`TurnDetector` accepts `inputWindowSampleCount`; omission uses `hopSampleCount`
for existing callers. It requires window >= hop, a matching scheduler
window/hop, ordered bounds and exactly one matching VAD assessment. On the
first/reset call it retains the whole window; on successive overlapping calls
it retains only the newest hop. Expected starts and ends advance by one hop.
A gap resets history and speech gating. Duplicate/backward windows, malformed
bounds and wrong hops are errors. An explicit discontinuity may establish a new
sample origin. Matching uses the complete VAD-window bounds before metadata is
replaced with turn-history bounds.

Turn timing follows new sample progress. VAD hysteresis advances by the effective
scheduler hop. The first turn assessment after a reset retains its discontinuity
marker even if intermediate assessments were skipped. Initial silence does not
trigger turn inference.

## Compatibility and validation

Current Model and OpChain readers use format 2.0.0; see
[configuration compatibility](../public/concepts/configuration-compatibility.md).
SDK 1.2 adds the `AudioWindows` payload. `Classification.subject_id` references
an observation in that payload in the same packet; the published classification
table has no embedded audio-window field. Consumers must retain the referenced
windows with their assessments. Existing VAD/turn payload fields and algorithms
are unchanged; rebuild native plugins and generated SDK consumers from matching inputs.

- [Kernel tests](../../development/tests/cpu_log_mel_spectrogram_test.cpp) compare
  independent Torch references, both layouts, rolling eviction/reset, silence,
  impulses and reconfiguration using synthetic signals.
- [Preprocessor tests](../../development/tests/generic_audio_preprocess_test.cpp)
  cover tensor binding, wrapped PCM, invalid data and lifecycle;
  [descriptor tests](../../development/tests/opchain_descriptor_test.cpp) cover
  configuration validation before startup.
- [Parser tests](../../development/tests/audio_parser_test.cpp),
  [turn detector tests](../../development/tests/turn_detector_test.cpp) and
  [scheduler tests](../../development/tests/audio_window_pipeline_test.py) cover
  score decoding, debounce, timing and discontinuities.
- [Published metadata tests](../../development/tests/audio_metadata_pipeline_test.py)
  run real preprocessing, keyword parsing and file publication with a deterministic
  model-shaped Op. They compare identical audio partitioned into different input
  buffers, including explicit empty assessments. This is runtime integration
  coverage, not a live microphone or real keyword-model accuracy claim.

### Reproduce the model-independent reference tests

The checked-in `development/tests/log_mel_reference.h` contains complete Torch
reference tensors with varied FFT/window sizes, mel counts, frequency limits
and normalization settings. The `cpu_log_mel_spectrogram_tests` target consumes
every value in both layouts and after reset; it needs neither Torch nor models.
Regenerate the header in an environment with NumPy, Torch and torchaudio, then
apply the repository C++ formatter:

```sh
python3 development/tests/generate_log_mel_reference.py
clang-format -i development/tests/log_mel_reference.h
meson test -C development/build-active cpu_log_mel_spectrogram_tests --print-errorlogs
```

The generator records its library versions in the header. Repeating generation
and formatting with Torch/torchaudio 2.9.1 produced identical contents.

## PCM pre-emphasis

`GenericAudioPreprocess` accepts an optional numeric `preEmphasis` coefficient
for Float32 `AudioPcm` model inputs. The coefficient must be finite and in the
inclusive range `[0, 1]`; omission disables pre-emphasis. For example, use the
following Op attributes for a coefficient of 0.97:

```json
{
  "inputAudioTensorIndex": 0,
  "preEmphasis": 0.97
}
```

For original samples `x` and coefficient `a`, the prepared tensor contains
`y[n] = x[n] - a * x[n-1]`. At the beginning of a stream, the first sample is
unchanged. For subsequent contiguous windows, the first output sample uses the
previous window's last **original**, not filtered, sample. Explicitly configuring
zero produces unchanged sample values but still enables the pre-emphasis cadence
and storage requirements.

Pre-emphasis currently requires:

- Complete, contiguous, non-overlapping windows: `audio-hop-samples` must equal
  the scheduled PCM window length, or remain at its default of zero, which the
  scheduler resolves to that length.
- `contextSampleCount` omitted or zero.
- `pcmNormalization` omitted or `{ "kind": "none" }`.
- No `logMel` attribute. This option prepares waveform input for inference; it
  does not add pre-emphasis to the native HTK log-mel frontend.

Overlapping hops and unexpected sample-position gaps are rejected. A scheduler
discontinuity starts fresh: the first sample is unchanged, and the successful
window establishes new history. Rebinding or recreating the conversion also
clears history. Rejected cadence or destination alignment does not advance
history or modify the destination.

The original PCM remains unchanged, and RMS continues to describe the original
scheduled window. Pre-emphasis adds no samples, padding or timestamp offset.
Use `pcmPadding` to add zeros after pre-emphasis, as described below. These
options do not implement Nemotron's frontend framing or lookahead.

### Implementation and verification

`GenericAudioTensorBuilder` owns the preceding sample and expected next sample
position. It calls the stateless `CpuPcmPreEmphasis` helper, which accepts a
read-only, possibly wrapped `PcmRingBuffer::View`, a caller-owned
`std::span<float>` destination and an optional original predecessor sample.
Input and output storage must not overlap. The helper allocates no output
storage and processes both view segments in chronological order.

Unlike the existing byte-copy PCM paths, pre-emphasis writes Float32 values
directly. Its destination must support Float32 access and be aligned to
`alignof(float)`; the builder checks alignment before constructing the typed
output span. The helper requires one output element per input sample.

The helper tests cover known values, split-window equivalence and ring-buffer
wraparound. Integration tests cover retained history, discontinuity resets,
unaligned output rejection, overlapping windows and position gaps. Run them in
the OPK build environment with tests enabled:

```bash
meson test -C development/build-active \
  cpu_pcm_pre_emphasis_tests generic_audio_preprocess_tests \
  config_validator_tests --print-errorlogs
```

## PCM zero padding

`GenericAudioPreprocess` accepts optional `pcmPadding` for Float32 `AudioPcm`
model inputs. Both `leftSamples` and `rightSamples` are required integers in
`[0, 2147483647]`. The counts may differ or be zero; omission disables padding.
Only zero padding is supported.

For example, these Op attributes combine pre-emphasis with 256 zeros on each side:

```json
{
  "inputAudioTensorIndex": 0,
  "preEmphasis": 0.97,
  "pcmPadding": {
    "leftSamples": 256,
    "rightSamples": 256
  }
}
```

The bound model input tensor includes the padding. With a tensor shape of
`[1, 16512]`, this configuration requests 16000 real PCM samples:

```text
[256 zeros | 16000 pre-emphasized samples | 256 zeros]
```

The builder subtracts both padding counts from the tensor's sample count when
reporting required audio samples. Binding fails if padding leaves no room for
real audio. Padding does not change the original PCM, its RMS, or scheduler
positions and timestamps. With pre-emphasis enabled, its hop and continuity
checks apply to the real samples, and its saved predecessor is the last original
sample, never a padding zero.

Padding requires `contextSampleCount` omitted or zero, `pcmNormalization`
omitted or `{ "kind": "none" }`, and no `logMel` attribute. It works with or
without `preEmphasis`. Padding alone retains no history and introduces no
additional cadence restriction; pre-emphasis retains its contiguous-window
requirement when the two options are combined.

`PcmCopy` writes copied or pre-emphasized PCM directly into the middle of the
output tensor, then calls `CpuPcmPadding` to fill its edges. The helper accepts a
`std::span<float>` covering the complete destination, preserves the middle,
and performs no allocations or intermediate copies. It rejects insufficient
space before writing. The helper allows an empty middle, while model binding
requires at least one real sample. The destination must support Float32 access
and be aligned to `alignof(float)`; the builder rejects misalignment before writing.

Padding is applied to every prepared window. It does not supply real neighboring
samples, trim frontend output frames, or implement streaming lookahead. Framing
must determine which boundaries need zeros and which need neighboring audio.

The tests cover the helper's edge filling and size checks, wrapped PCM input,
required sample counts, unchanged RMS, alignment rejection, pre-emphasis history
and resets, and configuration validation:

```bash
meson test -C development/build-active \
  cpu_pcm_padding_tests generic_audio_preprocess_tests \
  config_validator_tests --print-errorlogs
```

## Nemotron streaming audio helper

`NemotronAudioStep`, in `ops-std/preproc`, prepares streaming input for
`diar_frontend.onnx` independently of `GenericAudioTensorBuilder`. It owns a
private ring of real, pre-emphasized mono Float32 16 kHz samples. It does not
execute inference. `NemotronAudioPreprocess` below connects it to OpChain scheduling.

Configure an emitted chunk size that is a positive multiple of 160 samples and
ring capacity of at least `chunkSamples + 512`. The default configuration uses
16000-sample chunks and a 32000-sample ring. The frontend tensor contains
`chunkSamples + 512` floats: 256 samples of left context, the emitted chunk, and
256 samples of right context.

The caller drives this lifecycle:

1. `configure(config)` allocates storage and clears stream state.
2. `append(newPcm)` accepts new, contiguous input. It applies pre-emphasis once,
   with coefficient 0.97, directly into the ring's writable append spans.
3. While `hasReadyWindow()` is true, `prepare(destination)` copies one filtered
   region into the caller's tensor and fills any missing boundary context with
   zeros. Run frontend inference before preparing the next window into that tensor.
4. At EOS, call `finish()` and drain ready windows again. The final window may
   contain fewer valid frames; a remainder shorter than 160 samples adds no frame.
5. Call `reset()` on a discontinuity before appending the new stream's samples.
   This discards pending audio and predecessor state but keeps the allocation.

`PreparedWindow` reports the original source start position, valid sample count,
and valid frame count. Retain only that many frontend output frames. The first
input after configuration/reset establishes the source position origin; input
views after it must be contiguous and non-overlapping. The caller must supply
finite PCM; this helper does not scan incoming samples for finiteness. Callers
using raw `PcmRingBuffer::append()` are responsible for validating their input.

Normal processing waits for real right context. The ring contains no padding;
zeros are written only into the output tensor at startup and EOS. Overlapping
samples remain in the ring and are not filtered again. The data movement is one
filter/write into the private ring and one copy into each frontend input tensor.
Neither append nor prepare allocates after configuration.

The ring never silently overwrites samples required by a pending window.
`availableInputSamples()` tells the caller how much input can be accepted. If a
buffer is larger, split it and drain ready windows between appends. Appending
after `finish()` fails until reset; repeated `finish()` calls are harmless.

`PcmRingBuffer::prepareAppend()` provides the two possible writable spans;
`commitAppend()` publishes the filled samples. A reservation invalidates borrowed
views immediately. No reads or other writes are permitted before commit, and
`clear()` abandons a reservation by discarding all retained audio. The shared
`CpuPcmPreEmphasis` helper supports split destinations so the step needs no
intermediate filtered buffer. The generic builder's pre-emphasis and fixed
padding options remain independent of this streaming helper.

Run the helper and its shared-component regression tests with:

```bash
meson test -C development/build-active \
  nemotron_audio_step_tests pcm_ring_buffer_tests \
  cpu_pcm_pre_emphasis_tests generic_audio_preprocess_tests --print-errorlogs
```

## Nemotron preprocessing Op

Place `opk-std-ops/NemotronAudioPreprocess` first in the OpChain, immediately
before the frontend inference Op. It prepares the input itself; do not also use
`GenericAudioPreprocess` for that input.

```json
{
  "id": "opk-std-ops/NemotronAudioPreprocess",
  "attributes": { "inputAudioTensorIndex": 0 }
}
```

The index is optional: omission or `-1` selects a unique `AudioPcm` input.
The selected input must be fixed Float32 with singleton leading dimensions.
Its final dimension includes 256 context samples on each side. For a
`[1, 16512]` tensor, the Op requests non-overlapping deliveries of 16000 new PCM
samples, retaining filtered history privately. Chunk size must be a positive
multiple of 160 and at most 960000. Leave `audio-hop-samples` at zero or set it
to the derived chunk size; overlapping input delivery is rejected.

The private ring capacity is `2 * chunkSamples + 512`, allowing a new input
chunk while the preceding output is waiting for right context. The Op uses
`NemotronAudioStep`, writes directly into the inference backend's owned,
Float32-aligned input tensor, and returns `AbortChain` while more audio is needed.
It does not scan input samples for finiteness; finite normalized PCM remains a
caller precondition. The normal pipeline supplies it through `PcmRingBuffer::feed()`.

`OpInterfaceStreamingAudioPreprocessor` provides reset, finish and readiness
notifications. `opkinfer` feeds new chunks, drains ready windows with empty PCM
views, and delivers any final partial input before signaling finish at EOS.
Each drain executes the inference and following Ops once. Final results are
forwarded before EOS on a zero-byte, zero-duration metadata buffer, only when
at least one frontend window was emitted. Gaps, flushes and discontinuities
reset buffered state instead of emitting the interrupted segment. Ordinary
non-streaming preprocessing keeps its existing complete-window behavior.

The streaming preprocessor must own the chain's audio inputs; a second independent
audio preprocessor in that chain is unsupported. Later inference stages may
consume tensors rather than another scheduled PCM source.

After preparation, `context.audioFrontendFrameCount` gives the valid frontend
output length. Place `AudioFrameTrim` after frontend inference to keep only that
many log-mel frames; preprocessing itself does not change inference outputs. Audio sample positions and
timestamps describe the emitted interval, which can precede the latest input
chunk. The first emitted window after reset carries the discontinuity flag even
if earlier input deliveries produced no output. Timestamps can be recovered
from a later timestamped input; unrepresentable timestamps remain absent.
`pcmRms` is left unset because the current input delivery is not necessarily the
emitted interval. The `pipelineAudioData` view continues to describe incoming
samples, or is empty during draining; downstream code must not treat it as the
emitted window's raw PCM.

### Frontend frame trimming

The model-local `config/models/nemotron-3-diarization/opchain-frontend.json`
connects `NemotronAudioPreprocess`, ONNX inference, and `AudioFrameTrim`.
For a full 16000-sample chunk, inference receives `[1, 16512]` PCM and produces
`[1, 101, 128]` LogMel features. Trimming exposes the first 100 frames as
`[1, 100, 128]`. A partial final chunk exposes only its valid frame count.

`opk-std-ops/AudioFrameTrim` accepts `outputTensorIndex` (default 0). The selected
output must be Float32 with layout `[1, frames, features]`, and
`context.audioFrontendFrameCount` must be positive and no larger than the
available frame count. Missing metadata or an incompatible tensor is an error.
Other output tensors are unchanged.

Trimming replaces only the selected `TensorView`, reducing its frame dimension,
element count, and byte count. It allocates no tensor storage and copies no data.
The inference backend still owns the original buffer; downstream consumers must
use the view before the next inference overwrites that storage. The model's
output descriptor remains `[1, 101, 128]` so the next inference still has room
for the complete output. This frontend-only chain does not include diarization
inference; the combined chain below does.

### Diarization step bootstrap

`config/models/nemotron-3-diarization/model-step.json` describes the INT8
`diar_step.int8.onnx` graph for a first call with an empty cache:

| Input | Float32 shape | Meaning |
| --- | --- | --- |
| `features` | `[1, 104, 128]` | A 100-frame frontend window followed by four zero feature frames, forming groups of eight. |
| `cache_embeds` | `[1, 0, 512]` | No previous embeddings. A zero-filled cache row is not equivalent to an empty cache. |

The graph returns `chunk_embeds` `[1, 13, 512]`, `probs` `[1, 104, 8]`, and
`frame_probs` `[1, 13, 8]` for these initial inputs. Dynamic outputs let ONNX
report their actual shapes. The first 100 probability frames correspond to the
valid frontend features; the remaining four arise from feature padding.

This descriptor requires Model format 2.1, which permits zero dimensions for
`RawTensorData` inputs. The initial shape is resized for each assembled window.
The combined `opchain.json` invokes this descriptor using feature buffering,
lookahead, and recurrent speaker/FIFO cache updates, followed by probability
selection. The frontend-only descriptor remains available for feature diagnostics.
Running every frontend window with an empty cache would discard speaker identity
between windows.

`preproc::CpuAudioFeaturePadding(128, 8)` prepares contiguous time-major features
for a step call. Its `process(source, destination)` copies the valid Float32
values once, zero-fills complete padding frames, and returns the padded frame
count. It uses caller-owned storage with no allocations. Source and destination
must not overlap; storage beyond the padded prefix is left unchanged.

For example, 100 valid frames become 104, while 37 become 40. The returned count
must determine the inference input shape: having room for 104 frames does not
make a 40-frame input into a 104-frame input. The original valid frame count
remains separate for trimming probabilities. Apply this helper to an assembled
diarization chunk including its lookahead, rather than inserting padding between
frontend windows. The feature preparation Op below assembles those windows.

### Diarization feature buffering

`preproc::NemotronFeatureBuffer` collects the trimmed frontend output into
diarization chunks. Its configuration uses 10 ms LogMel frames: `chunkFrames`,
`rightContextFrames`, and `capacityFrames`. Chunk size must be positive; chunk
and right-context counts must be multiples of eight. Capacity must hold their
sum. Mode values in `diar_config.json` use 80 ms subsampled frames, so multiply
`chunk_len` and `right_context` by eight when configuring this helper.

The caller appends only new, contiguous, unpadded Float32 features, with 128
values per frame. `availableInputFrames()` reports free capacity; split input
or drain ready windows before appending more than fits. The buffer never
overwrites features that are still needed.

`nextWindow()` waits for a full chunk plus lookahead and reports the relative
start frame, valid chunk length, available lookahead, and padded input length.
The caller can use that metadata to resize the inference input, then call
`prepare(destination)`. Preparation copies the chunk and lookahead into the
destination, zero-fills padding to a multiple of eight, and advances only past
the valid chunk. The lookahead remains in the buffer for the following window.

`finish()` enables draining with less lookahead and a final partial chunk, down
to one frame. It prevents further appends until `reset()`. Reset discards all
pending features and restarts relative frame positions at zero while retaining
the allocation; call it on stream discontinuities. Both operations are idempotent.

Each arriving feature value is copied once into the private ring. Preparation
copies the selected frames directly into caller storage, including across ring
wraparound, using the split-source `CpuAudioFeaturePadding` overload. There is
no intermediate packed array and no allocation during append or preparation.
Lookahead values are deliberately copied again when used by the next window.
The helper does not execute inference or manage the speaker cache.

### Feature preparation Op

`opk-std-ops/NemotronFeaturePreprocess` connects the feature buffer to the
[buffered-stage lifecycle](op-system.md#buffered-stages). Place it after
`AudioFrameTrim`, immediately before the step inference. It consumes output
index 0 and fills feature input index 0, both Float32 `[1, frames, 128]`.
It requires a backend implementing `OpInterfaceResizableInput`.

All three attributes are required, in 10 ms feature frames:

```json
{
  "id": "opk-std-ops/NemotronFeaturePreprocess",
  "attributes": {
    "chunkFrames": 24,
    "rightContextFrames": 8,
    "maxInputFrames": 100
  }
}
```

These example chunk/lookahead counts correspond to the ultra-low-latency mode.
`maxInputFrames` bounds a single trimmed frontend delivery; it is 100 for the
checked-in one-second frontend descriptor. The private ring reserves
`chunkFrames + rightContextFrames + maxInputFrames` frames so it can retain
lookahead and accept the next delivery. Larger deliveries are rejected.
Chunk and right-context sizes must be multiples of eight, with a positive chunk.

`process()` copies arriving features into the ring once. Each `drainOutput()`
resizes the backend feature input to the prepared padded length, ensures owned
storage when the backend supports shared input, reacquires the pointer, and
copies the window directly there. There is no intermediate packing array.
The input backend may allocate when its shape changes. Lookahead stays in the
ring and is included again in the next window.

Each drain restores the source/session identity and the current chunk's sample
interval and timestamps, excluding lookahead and padding. It sets
`audioFrontendFrameCount` to the valid chunk length. `preparedWindow()` exposes
valid, lookahead, and padded counts for subsequent cache/probability handling.
Only the first emitted chunk after reset carries discontinuity. A timestamp
anchor can be recovered from a later frontend delivery. Missing or
unrepresentable timestamps remain absent. Unannounced gaps or overlaps in the
frontend intervals are rejected.

At EOS, `opkinfer` first delivers the remaining PCM and drains the frontend;
then it finishes buffered stages in order, allowing partial feature windows.
Final results use the existing zero-byte, zero-duration metadata carrier.
Audio discontinuities, gaps, seeks/flushes, and deactivation discard buffered
features through the audio reset lifecycle. Direct OpChain callers must invoke
`resetBufferedStages()` themselves before starting another stream.

When the step model has a cache input, `NemotronCacheUpdate` must immediately
follow inference. Feature preparation asks that Op to fill cache input 1 before
each inference and resets its state with the feature stream. A missing cache
update is rejected at bind, preventing consecutive calls with an empty cache.
A single-input feature consumer can still run without a cache-update Op.
Neither Op trims probabilities or publishes speaker results; the combined chain
uses `NemotronProbabilityTrim` below for the former. The frontend-only chain
remains available independently.
Model-specific preparation is needed because the generic tensor builder does
not retain cross-delivery feature lookahead or emit multiple inference windows.
Tests use a resizable model-shaped consumer to verify exact input values and
lifecycle behavior without requiring downloaded models.

### Speaker cache helper

`preproc::NemotronSpeakerCache` implements batch-one arrival-order speaker
caching (AOSC), independently of inference. This model needs both recent
embeddings and probability-ranked older embeddings; generic tensor feedback
cannot express its FIFO eviction and speaker-cache compression.

All cache lengths use **80 ms encoder frames**, unlike the feature buffer's
10 ms frames. Configure `fifoLength`, `updatePeriod`, and `maxChunkFrames`
explicitly. `maxChunkFrames` is the maximum number of current-chunk embeddings,
excluding lookahead, typically `chunkFrames / 8`. For a partial final chunk,
round the valid feature count up to a group of eight.

Other configuration fields map to the exported `aosc` parameters:
`speakerCacheLength` (264), `predictionThreshold` (0.25),
`latestFramesBoost` (0.05), `strongBoostRate` (0.75), `weakBoostRate` (1.5),
and `minPositiveRate` (0.5). This helper supports eight speakers, 512-value
embeddings, and one silence frame per speaker. Supply the model's actual
512-value `silence_embed` array during configuration; silence embeddings must
not be replaced by zero rows.

The intended call sequence around each step inference is:

1. Query `cachedFrames()` and resize cache input to `[1, cachedFrames(), 512]`.
2. Use `copyTo(destination)` to write speaker-cache rows followed by FIFO rows.
3. Run inference, retaining the input cache length for later probability slicing.
4. Call `update(chunkEmbeddings, pooledProbabilities)` with only the current
   chunk's embedding rows and the complete `frame_probs` output. Extra pooled
   lookahead rows are accepted but do not enter the cache.

New embeddings enter the FIFO. When its capacity is exceeded, the helper moves
`min(max(updatePeriod, excess), FIFO size)` oldest rows into the speaker cache.
Before the first compression, stored probabilities are refreshed from the
current inference. After compression, selected probability history is preserved.
If the speaker cache exceeds its budget, compression scores frames per speaker,
applies the configured boosts, and selects rows with silence fallbacks.
Ties follow the spike's NumPy reference: lower speaker/frame indices first.
This deterministic ordering does not promise PyTorch's implementation-dependent
`topk` tie order.

`configure()` reserves bounded state and scratch storage. Updates do not
allocate within the configured limits. `copyTo()` copies the two retained
blocks directly to caller storage without assembling another combined vector.
Compression writes selected rows into scratch storage and swaps it into place.
`reset()` clears both caches and compression history while retaining allocations;
the next cache input is truly empty, `[1, 0, 512]`.

Shape/capacity errors leave state unchanged. Finite embeddings and probabilities
in `[0,1]` are caller preconditions; the helper does not scan all input values.

`nemotron_speaker_cache_tests` checks FIFO boundaries, silence fallback, reset,
invalid inputs, and repeated compression against checked-in expectations
produced by the spike's NumPy `AoscState`. The fixture records the reference file
hash. Regenerate it with NumPy installed using:

```bash
python development/tests/generate_nemotron_cache_fixture.py /path/to/diar_common.py
```

### Cache-update Op

Use the following adjacent sequence in an unlooped chain:

```text
AudioFrameTrim -> NemotronFeaturePreprocess -> diar_step inference -> NemotronCacheUpdate
```

`opk-std-ops/NemotronCacheUpdate` owns the cache helper. Its required attributes
are `fifoLength`, `updatePeriod`, and `silenceEmbedding` (the complete 512-value
array from `diar_config.json`, not a zero-filled replacement). The optional
attributes `speakerCacheLength`, `predictionThreshold`, `latestFramesBoost`,
`strongBoostRate`, `weakBoostRate`, and `minPositiveRate` use the helper's defaults
above. They correspond to the export's `aosc` values. The maximum current chunk
size comes from the adjacent feature preparation Op.

Choose matching feature and FIFO settings from the same export mode. For example,
offline uses 2720 feature frames, 320 lookahead feature frames, `fifoLength: 40`,
and `updatePeriod: 300`. Ultra-low-latency uses 24 feature frames, eight lookahead
frames, `fifoLength: 264`, and `updatePeriod: 222`. Attribute arrays follow the
existing OpChain configuration mechanism; this Op does not load a second config
file or select a mode implicitly.

Before each inference, feature preparation calls `prepareInput(window)` on the
cache-update Op. It resizes cache input 1 to `[1, cachedFrames, 512]`, restores
backend-owned storage when necessary, and copies `[speaker cache, FIFO]` there.
On the first call, or after reset, the input has zero rows. Empty tensors do not
require a non-null data pointer. Cache input must be raw Float32 and cannot also
use tensor feedback or automatic output-shape matching.

After inference, `process()` validates output 0 (`chunk_embeds`) and output 2
(`frame_probs`). It retains exactly `ceil(validFeatureFrames / 8)` current
embeddings; lookahead embeddings are excluded. The final partial encoder group
is retained, matching the reference runner. The complete pooled probabilities
include the previous cache before the new input. All three model output views
remain untouched for downstream consumers.

`preparedStep()` retains the **input** cache length, valid feature length, and
input embedding length after the update. Future probability selection must use
that input cache length, rather than the newly updated cache size. Preparing a
second inference before updating the first result, or updating one result twice,
is an error. A malformed result leaves the cache and pending update unchanged;
a corrected result can be retried. Inference failures should be followed by a
stream reset before starting a new stream.

The feature Op's reset hook immediately clears both feature and cache state,
including a pending update. The next preparation resizes the backend cache input
to zero rows. This covers direct resets and the existing GStreamer EOS,
discontinuity, gap, flush, and stream-restart lifecycle: EOS drains and updates
each remaining chunk before reset, while interruptions discard old state.

Native tests cover cache contents between calls, lookahead exclusion, partial
final groups, reset, failed resizing, malformed outputs, and invalid wiring.
GStreamer tests exercise cache updates between EOS-drained chunks and an empty
cache after a discontinuity. Full speaker segmentation is not implemented by
these Ops.

### Probability selection and combined chain

`opk-std-ops/NemotronProbabilityTrim` immediately follows `NemotronCacheUpdate`
and accepts an optional boolean `log` attribute (default false). It checks that
the preceding step was updated, then
replaces output index 1 (`probs`) with a zero-copy Float32 view of shape
`[1, validFeatureFrames, 8]`. It skips `cachedFrames * 8` leading probability
frames using the **input** cache length saved before inference. The view excludes
lookahead and zero padding. Output indices 0 and 2 remain unchanged, preserving
model output indices and names for downstream consumers. The selected view is
borrowed and must be consumed before the next inference overwrites its storage.
Sample bounds and timestamps describe the selected chunk and remain unchanged.

With `log: true`, the Op emits info-level `Speaker [model]: start end speaker_N`
messages for each contiguous interval with probability strictly above 0.5.
Times use seconds on the normalized audio stream. Speakers are evaluated
independently, including overlap; intervals end at chunk boundaries and are not
merged across calls. Only the trimmed probabilities are logged, so cache history,
lookahead, and padding cannot create duplicate diagnostics. The combined Nemotron
OpChain enables this flag. Use `opk-menu --log-level info --log-targets stdout`
to display messages in the terminal, as with audio-event and pitch logging.

`config/models/nemotron-3-diarization/opchain.json` combines the complete native
path: streaming PCM preparation, frontend inference, feature trimming/buffering,
step inference, cache updates, and probability selection. It uses the export's
offline configuration: 2720 valid feature frames per full step, 320 lookahead
frames, a 40-frame FIFO, and a 300-frame update period. These cache lengths are
encoder frames; feature lengths are 10 ms frames. The descriptor stores the
silence embedding and cache parameters from the downloaded `diar_config.json`.
The frontend still receives one-second PCM deliveries. Offline chunking needs
roughly 30.4 seconds of features before its first full step; EOS drains shorter
recordings and final chunks.

Run from the repository root inside the development container after downloading
the model assets:

```bash
gst-launch-1.0 -e filesrc location=data/test.wav \
  ! wavparse ! audioconvert \
  ! audio/x-raw,format=F32LE,rate=16000,channels=1,layout=interleaved \
  ! opkinfer opchain-path=config/models/nemotron-3-diarization/opchain.json \
  ! fakesink sync=false
```

This executes inference through EOS. Raw tensor views are available to subsequent
Ops, but `fakesink` does not save them and no structured speaker segments are
published yet. To inspect results, append a tensor consumer after probability
trimming and read output index 1. A diagnostic `PythonScript` callback can save
`tensors[1].array` synchronously before its borrowed lifetime ends.

An end-to-end check on the development `test.wav` produced `[1, 6000, 8]`
probabilities from 960000 samples, in chunks of 2720, 2720, and 560 frames.
A shortened 949993-sample case produced `[1, 5937, 8]`, ending in 497 frames.
Both matched the independent whole-waveform Python frontend and ONNX/AOSC runner
with zero maximum absolute probability error. These measurements describe those
inputs and the tested INT8 artifacts, not a guarantee for all audio or runtimes.
Native tests also cover zero-copy selection, old versus updated cache lengths,
invalid outputs, and uninterrupted EOS frame coverage through GStreamer.

### Runtime input resizing

The ONNX inference Op implements the optional `OpInterfaceResizableInput`
interface. A step-preparation Op can call
`resizeInputTensor(index, shape)` before obtaining the input data pointer and
filling it. `getModel().inputs[index].shape` then reports the current shape.
For example, features can change from `[1, 104, 128]` to `[1, 40, 128]`, and the
cache can grow from `[1, 0, 512]` to `[1, 13, 512]` or return to empty on reset.

Only dimensions declared dynamic in the original ONNX graph may change. The
rank, fixed dimensions, and element type remain unchanged. Shapes must be
concrete; zero dimensions are supported for empty raw inputs. This capability
requires `RawTensorData` inputs and `dynamicOutput: true`, so ONNX determines
the output sizes for each call. Inputs controlled by tensor feedback or a pending
`matchShapeOutputIndex` cannot also be resized manually.

A changed shape replaces the input with zero-initialized, backend-owned storage
and discards the old contents. The caller must reacquire the data pointer and
fill the new input, including any cache it maintains. Shared storage ownership is
released when replaced. An identical shape is a no-op and preserves both data
and shared ownership; a rejected resize leaves the input unchanged. Calls must
be serialized with inference. Resizing does not perform cache updates itself.

The `onnx_input_resize_tests` suite exercises inference after growing, shrinking,
and clearing inputs, as well as fixed-axis rejection and storage ownership,
using a small embedded ONNX fixture with no model download requirement.

Tests exercise binding, tensor selection and storage ownership, buffering,
multiple-window draining, short tails, delayed timestamps, reset behavior and
real GStreamer scheduling:

```bash
meson test -C development/build-active \
  nemotron_speaker_cache_tests \
  nemotron_feature_preprocess_tests nemotron_feature_buffer_tests \
  cpu_audio_feature_padding_tests \
  audio_frame_trim_tests nemotron_audio_preprocess_tests nemotron_audio_step_tests \
  audio_window_pipeline_tests audio_metadata_pipeline_tests \
  config_validator_tests --print-errorlogs
```

## PCM window normalization

OpChain 2.2 adds optional `pcmNormalization` to `GenericAudioPreprocess`.
Omission or `{ "kind": "none" }` disables normalization; PCM is copied unchanged
unless `preEmphasis` is enabled; `pcmPadding` may additionally surround it with zeros.
`{ "kind": "window", "epsilon": 1e-10 }` subtracts the mean of the scheduled
window and divides by `max(sample_stddev, epsilon)`, using N−1 variance and
double-precision reductions. This is the waveform normalization required by
CREPE; it differs from log-mel normalization's additive epsilon.

Window normalization requires at least two samples, a finite positive epsilon,
and zero PCM context. It cannot be combined with `logMel`, `preEmphasis`, or
`pcmPadding`. Constant windows
produce zero; nonfinite input is rejected before writing the tensor. Normalization
has no history and preserves scheduler timing. The original PCM view remains
unchanged for downstream signal-level measurements.

For CREPE tiny, use a `[1,1024]` Float32 `AudioPcm` tensor, the window mode above,
and `audio-hop-samples=160`. The scheduler supplies complete, unpadded 64 ms
windows every 10 ms, matching the reference's `pad=False` framing. This step
prepares model inputs only; pitch decoding is a separate integration step.

## Pitch postprocessing

`opk-std-ops/GenericPostprocess` supports `PitchEstimationParser` for monophonic
pitch scores. This parser consumes raw PCM model outputs; it does not require
log-mel preprocessing. See `config/models/crepe-tiny/opchain.json` for a complete
PCM normalization → ONNX inference → pitch result chain.

The decoding and gating attributes below are required:

| Attribute | Meaning |
| --- | --- |
| `outputTensorIndex`, `binCount` | Float32 output vector selection and size; leading dimensions must be singleton. |
| `activation` | `none` for probabilities in [0,1], or stable independent `sigmoid` for logits. |
| `centsOffset`, `centsPerBin`, `referenceFrequencyHz` | Bin `i` maps to `referenceFrequencyHz * 2^((centsOffset + centsPerBin*i)/1200)`. |
| `minFrequencyHz`, `maxFrequencyHz` | Inclusive candidate-bin frequency limits. |
| `decoder` | `argmax`, or `weightedArgmax` for a score-weighted mean in cents around the strongest bin. |
| `weightedRadius` | Neighbor radius for weighted decoding, clipped to the vector and frequency limits; ignored by argmax. |
| `periodicityThreshold` | Minimum strongest eligible score for a voiced result. All-zero scores remain unvoiced. |
| `minimumRms` | Minimum original PCM RMS for a voiced result; zero disables this gate. |

Optional `log: true` logs each voiced estimate at OPK `info` level with the model name,
frequency and periodicity, respecting the global log level and output targets. It defaults to
false; the CREPE opchain enables it for debugging.

Equal maxima select the lowest eligible bin. There is no temporal smoothing,
Viterbi decoding or random dithering. Periodicity is the maximum eligible score,
not a calibrated probability that the frequency is correct. Malformed tensors,
nonfinite values and invalid scheduling metadata fail without appending results.

`GenericAudioPreprocess` records RMS over the scheduled PCM window before any
model normalization in the inference context. It resets this value on each
attempt, so failed preprocessing cannot leave a stale level. A positive RMS gate
requires this value; it rejects missing metadata instead of assuming silence.
The parser emits one `PitchEstimate` with window bounds, optional timestamps,
discontinuity and producer identity. Unvoiced results retain periodicity and
omit frequency. Voiced includes periodic instrumental sounds as well as speech.

The CREPE tiny configuration uses 360 bins, 20 cents per bin, a 10 Hz reference,
1997.3794084376191 cents offset and a weighted radius of four bins. Its exported
ONNX output already contains sigmoid scores, so activation is `none`. Initial
voicing settings are periodicity ≥ 0.21 and RMS ≥ 0.001 (−60 dBFS for full-scale
PCM); tune these for the source. They are configuration choices, not model
accuracy guarantees. Use mono 16 kHz audio, 1024-sample full windows and a
160-sample hop for 10 ms updates. Windows are unpadded; timestamps describe the
actual input window rather than an inferred point event.

After downloading `crepe-tiny` and building the native runtime, run the opt-in
`development/tests/crepe_integration_test.py` in the development container. It
checks the actual model and serialized results for silence, a 440 Hz tone and a
quiet tone below the RMS gate. This smoke test does not measure general pitch
accuracy or realtime throughput.
