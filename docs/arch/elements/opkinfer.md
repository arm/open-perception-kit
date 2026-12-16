---
sidebar_position: 1
sidebar_label: opkinfer
---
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


# opkinfer

`opkinfer` is a `GstBaseTransform` element that executes an OpChain inside a
GStreamer pipeline. GStreamer provides media transport and scheduling;
`opkinfer` adapts scheduled video frames into the OPK runtime model and invokes the
configured micropipeline. Inactive and skipped video buffers still publish their
configuration snapshot; they are not evidence that inference executed.

## Element Contract

- Base class: `GstBaseTransform`
- Processing mode: in-place `transform_ip`
- Supported video caps: `video/x-raw, format={BGRA,RGB,I420,NV12,YUY2}`
- Supported audio caps: interleaved raw U8, native-endian S16/S32/F32, or S24LE,
  1–384000 Hz and 1–64 channels
- Metadata output: `FrameResultsMeta`

The element retains input DMA-BUFs without mapping their pixels. CPU consumers
map them on demand through `gst_video_frame_map`, respecting plane offsets and
strides; the mapping is reused within that frame's OpChain execution. System
memory is mapped when the frame enters the element. The input buffer stays
referenced until execution ends.

OPK accepts ordinary `video/x-raw` and explicit `video/x-raw(memory:DMABuf)`
caps for these formats (`BGRA,RGB,I420,NV12,YUY2`). Explicit DMA-BUF caps require
DMA-BUF-backed memory. `copy-input=true` negotiates ordinary system-memory output,
including before `opksink` for WebRTC.
`DMA_DRM` and tiled inputs remain unsupported; they require upstream conversion.
CPU processing requires readable input memory; a failed CPU mapping stops the
pipeline. GPU processing can import supported DMA-BUFs without a CPU mapping.

## Execution Preferences

The [OpChain execution settings](../../public/concepts/configuration-compatibility.md#migrating-existing-configurations)
select `cpu` or `gpu` for all preprocessing Ops in the chain; omission defaults
to `cpu`. There are no per-Op overrides. A `gpu` request fails if any preprocessing
Op cannot run on the GPU, so mixed CPU/GPU preprocessing requires separate chains.
Inference remains with the backend selected by its Op ID and model descriptor;
MLWL manages its own Vulkan device. Postprocessing runs on CPU.

GPU image preprocessing supports fixed-shape, single-image RGB float32 tensors
in CHW or HWC layout. It performs crop, resize, channel conversion, packing and
normalization. Select `cpu` when the model, device or input buffer is unsupported.
Execution settings remain fixed while the pipeline runs.

The Vulkan preprocessor uses push constants when the device can hold its 160-byte
parameter block, otherwise it uses a uniform buffer. Push constants avoid a mapped
parameter buffer and repeated shader reads from it. Independently, it selects
16×16 compute workgroups when the device's workgroup limits permit them, otherwise
8×8. Both shader variants use specialization constants to set the selected
workgroup dimensions when creating the pipeline. Both paths wait for GPU
completion before exposing the output tensor to the inference backend.

Workgroup size affects scheduling, memory locality and how many groups can run
concurrently within register/shared-memory limits. Larger groups can reduce
scheduling overhead, but can also reduce concurrency or waste work at image
edges. Fewer groups alone do not establish a speedup.

For tuning this image shader, use the following starting points:

1. Start with **8×8 (64 invocations)**. Try **16×8 or 8×16 (128)**, then
   **16×16 (256)**; compare shapes because neighboring pixels' memory access
   matters. With substantial shared memory or barriers, try smaller groups first.
2. Check `maxComputeWorkGroupInvocations` and each `maxComputeWorkGroupSize`
   dimension before testing a candidate. Prefer multiples of the device's compute
   subgroup width where known; the largest legal group is not necessarily fastest.
3. Keep shader `local_size`, host dispatch counts and capability checks consistent.
   Round dispatch counts up and retain bounds checks for partial edge groups.
4. Change only workgroup size/shape while comparing repeated GPU timestamp
   measurements on representative frames and output sizes. Keep parameter delivery,
   clocks and other shader code fixed; verify output correctness and total
   preprocessing throughput separately. Retune after substantial shader changes.

The current 16×16 choice improved the tested Mali-G720 workload; it is not a
universal optimum. See [Arm's compute guidance](https://support.arm.com/documentation/101897/0304/Compute-shading)
and [Vulkan workgroup limits](https://docs.vulkan.org/guide/latest/compute_shaders.html).

Video storage and model input storage are separate. GPU preprocessing may import
the original DMA-BUF or upload CPU-readable pixels. Its output tensor may be
shared with CPU inference or copied back, depending on the driver and backend.
The selection log distinguishes these transfers. Selecting `gpu` therefore does
not guarantee zero-copy operation; forwarding the original video buffer does not
imply that the inference tensor shares it.

GPU support on Linux, Raspberry Pi Linux and Windows with WSL depends on exposed
devices and driver import/mapping support. Native macOS currently uses CPU
preprocessing; running a Linux container does not establish native macOS GPU
support. To build without the optional GPU module, use
`./scripts/build.sh release false --extra-setup-args=-Dgpu_preprocessing=disabled`.

## Lifecycle

On `start()`, the element allocates internal state and loads the OpChain from
JSON regardless of `active`. OpChain loading failure prevents the element from starting.
After successful setup and whenever `active` changes, it emits a downstream
`opk-model-register` event with model identity, active state, and the OpChain's
declared outputs and external inputs. `provided-outputs` structures carry
`payload-type` and concrete `producer-id`; `required-inputs` also carry
`consumer-id` and `input-id`. `available-inputs` advertises outputs observed
upstream. The registry exposes `providedOutputs`, `requiredInputs`, and
`availableInputs`, with camel-case field names. The `input-bindings` property is
a JSON array of `{consumerId, inputId, payloadType, producerId}`; it is mutable
while playing and snapshotted per frame. Invalid updates preserve the previous
bindings. Dependencies activate only the addressed type-compatible producer.

GPU device setup runs asynchronously. On the first inference frame of each stream,
an upstream latency query identifies live input. Live inputs keep forwarding frames
without inference until setup finishes. Offline inputs (and inputs that cannot answer
the query) wait for setup before executing inference, preserving the first frame.
GPU setup errors are reported when inference next runs and stop the affected flow.

On `set_caps()`, it validates raw video or audio caps and caches the media format.
Audio caps also validate the PCM inference window and configured hop.

On `stop()`, it releases OpChain state and resources.

## Inference region

The live `roi` string property accepts JSON such as
`{"x":0.25,"y":0.25,"width":0.5,"height":0.25}`. The optional `units` string
selects `"normalized"` (the default) or `"pixels"` for the entire rectangle;
units are never inferred from values or mixed between axes. Normalized coordinates
are fractions of the full source with endpoints bounded by 1. Pixel coordinates,
for example `{"x":80,"y":60,"width":160,"height":120,"units":"pixels"}`,
are source-frame pixels, not model-input pixels. Pixel values must be finite,
nonnegative integers with positive extents; integral JSON numbers such as `480.0`
are accepted. Coordinates and endpoints must fit uint32, then fit the actual
source dimensions when caps are known. Unknown, non-string or null units,
unknown or duplicate fields, nonnumeric coordinates and malformed JSON are rejected.
The JSON limit is 4096 bytes. Width and height are independent extents; the rectangle
need not match the source aspect ratio. The crop is resized or letterboxed using
the model's existing preprocessing configuration. Its `keepAspectRatio` setting
and model input tensor dimensions are unchanged.

Normalized endpoints resolve independently as `round(x * W)` and `round((x + width) * W)`
(and likewise for height). Integer rounding can change an extent by up to one
pixel. An empty or out-of-bounds pixel selection is an error, including after
caps changes. Pixel coordinates remain fixed across caps changes, while normalized
coordinates rescale. Neither mode clamps an invalid selection or falls back to the
full frame. A pixel rectangle `(0,0,1,1)` selects one pixel, not the full frame.
A pixel request accepted before caps is validated at negotiation.
JSON `null` or an unset property resets to the full frame. Explicit
full-frame JSON remains distinguishable from the default. Audio rejects an
explicit ROI. Invalid startup configuration fails startup; an invalid live write
reports a warning and retains the previously accepted configuration. Readback is
canonical accepted JSON, also while inactive, paused or stopped. Normalized
readback retains the four-field shape without `units`, even when `"normalized"`
was explicit. Pixel readback retains `"units":"pixels"` and integer coordinates;
the default reads back as `null`. A READY
stop/start preserves the property but recreates execution state.

The element snapshots ROI and input bindings once at each video-buffer boundary,
before inactive, cadence, QoS and device-startup skips. Changes during inference apply only
to a later buffer. `InferenceController` selects that region for root inference;
cascade box crops retain their existing projection/truncation and are then
intersected with the integer ROI. Disjoint crops are skipped and retained crops
keep their source observation IDs. Preprocessing uses the existing CPU, Vulkan
and PaddleOCR crop paths; the source pixels, caps, PTS and buffer dimensions are
unchanged. Result spaces describe actual crops, not model padding.

Effective ROI geometry changes invalidate image-stage feedback state and explicitly
dependent downstream state. Changes A→B→A before another buffer still invalidate;
default-full↔explicit-full alone preserves model feedback, but invalidates the
`InferenceRegion` address and consumers that declared that dependency. Switching
units without changing the resolved pixel rectangle under known caps preserves
model feedback too. A later caps
change still invalidates the image basis. ONNX feedback reset stays pending per
inference Op until that Op actually runs and resets successfully. Inactive,
cadence/QoS/device skips and empty cascade crops do not consume it. Source stream changes
and changes to the negotiated video interpretation (including dimensions, pixel
aspect ratio and colorimetry) also invalidate the image basis. Repeating equivalent
video caps does not invalidate it. ROI and source-basis changes are latched separately;
source-basis changes also invalidate pre-controller Ops and dominate simultaneous
ROI changes. Concurrent `FLUSH_START` does not reset image feedback or apply ROI
invalidation; those changes wait for the serialized video boundary after
`FLUSH_STOP`. QoS scheduling state is reset immediately under the object lock. See
[typed invalidation](../explicit-input-connections.md#image-state-invalidation).

Every forwarded valid video buffer receives one
[`InferenceRegion`](../../public/sdk/results.md#inference-region-snapshots)
snapshot from this element, including skipped and inactive buffers. It records
configuration, not execution. It references a matching same-packet video source
observation; skipped buffers do not need their pixels mapped for publication.
That source observation ID is separate from the carrying packet's `FrameIdentity`;
resolve `space.frame_id` to `FrameContext.video`, not to the packet frame number.
Its `ImageSpace` always describes actual source pixels; property units add no wire field.
Metadata attachment/publication failure stops the flow.

Prompt consumers declare full-frame-only geometry through their native capability,
not their model name. MobileSAM and YOLO-E currently require it: unsupported startup
ROIs fail before processing, and unsupported live writes retain the accepted ROI.
Full-frame adapter checks use the resolved integer pixel rectangle. At startup
they wait for negotiated source dimensions, so a normalized request that rounds
to full frame behaves identically when set live and restored after a restart.
Caps admission rejects a genuinely partial rectangle before any model execution;
JSON shape and bounds validation is not deferred.
Default and explicit full-frame selections remain supported. Pixel selections are
checked against negotiated dimensions. Rejected audio negotiation leaves the video
ROI, format and audio scheduling state unchanged; admission rechecks ROI under the
configuration lock before committing audio state.

### Native input action

`input-request` is a GObject ACTION with one borrowed `GstStructure` argument
and a caller-owned `GstStructure` result (free it with `gst_structure_free`).
It does not publish results or dispatch arbitrary property/signal names.

The request structure is named `opk-input-request`. Its only fields are:

| Field | GType | Contract |
| --- | --- | --- |
| `operation` | string | Required `get` or `set`. |
| `port` | string | Required `roi`. |
| `value-json` | string | Required on SET, forbidden on GET. The existing ROI JSON contract above, including the 4096-byte limit; use the string `null` to reset. |
| `expected-source-width`, `expected-source-height` | guint | Both positive, SET only. Required for pixel ROI; optional for normalized ROI. |

GET works in NULL/READY without caps and never changes configuration. Non-null
SET requires known negotiated video dimensions, rejects audio, and atomically
compares any supplied source guard with the current dimensions. A well-typed
guard is ignored for a `null` reset, which is available without caps. The guard
detects dimension mismatch, not stream epochs or replacement at the same size.

The result is named `opk-input-result`. Successful results contain string
`status` (`snapshot` for GET, `accepted` for SET), canonical string `value-json`,
boolean `source-known`, guint `source-width`/`source-height` (both zero when
unknown), and string `producer-id`/`infer-id`. The value, source and inference ID
are captured under the same object lock as the commit. `producer-id` matches
IREG's concrete producer identity: the slash-separated, URI-escaped element names
below the pipeline, including enclosing bins and the reserved `/@region` suffix
(for example, `right/shared/@region`). This
identity is computed before taking the object lock; `infer-id` is the effective
inference ID. The producer string is distinct from the control target's raw-name array.
No runtime Op is invoked, and no state-transition lock is acquired.

Rejected results contain `status=rejected`, string `error-code`, and a diagnostic
`message`, without a success snapshot. Codes are `invalid-request`,
`unsupported-port`, `invalid-operation`, `missing-value`, `invalid-source`,
`invalid-value`, `unsupported-media`, `source-unavailable`, `source-mismatch`,
and `internal-error`. Rejection emits no bus error and leaves the accepted ROI,
pending geometry reset and startup error untouched. A successful SET shares the
property's validation/commit logic, including clearing a startup error.
When the canonical property value changes, it emits `notify::roi` after releasing
the object lock so observers can read the committed property. GET, rejected SET
and canonical-equivalent SET do not emit this notification.
`accepted` does not mean applied or executed: only a subsequent frame's IREG
describes that frame's effective region.

## PCM Audio Scheduling

`audio-hop-samples` controls the distance between consecutive inference windows in
converted mono 16 kHz samples. Its default, `0`, uses the window size. Set the
property in NULL or READY; it cannot change while streaming.

The window is derived from the bound inference Ops' `AudioPcm` input shape,
excluding any context supplied by the preceding audio preprocessor. For
`AudioLogMel`, the adjacent preprocessor supplies `logMel.windowSampleCount`.
PCM shapes have a fixed positive final sample dimension and singleton
preceding dimensions, such as `[512]` or `[1, 512]`. Log-mel shapes end in
`[frames, melBins]` or `[melBins, frames]` according to the frontend layout, with
singleton leading dimensions. All audio inputs in the chain
must agree on the scheduled PCM window size. Audio caps fail negotiation for a
missing audio input/preprocessor, unsupported shapes, a window larger than the
ring, or a hop larger than the window.
PCM scheduling also rejects any nonzero Op `loopId` in the chain before executing
a window. The scheduler repeats the entire chain for each window; generic Op loops
remain available for video and custom execution paths. Repeating an input audio
file does not create an Op loop and is unaffected by this restriction.

The element converts and buffers audio before scheduling. It waits for a full
window, executes the entire OpChain, advances the read position by the hop, and
repeats while another complete window is available. With a 512-sample window
and default hop, 1500 converted samples produce two executions and leave 476
samples for the next input buffer. A smaller hop creates overlapping windows;
choose it only when the model's streaming semantics support overlap. Audio
execution bypasses the video QoS frame-dropping policy.

Each execution receives a borrowed `PcmRingBuffer::View` named
`pipelineAudioData` in `OpChainContext::pcmViews`. Its absolute sample positions
identify the window within the current stream. `inferenceInfo.audio` carries
these positions, the effective `hopSampleCount`, and optional window presentation
timestamps. Timestamps are anchored to source PTS, compensated for resampler
delay, and never replaced with wall-clock time. Missing initial timestamps can
be recovered from later PTS; a timestamp gap larger than one source sample resets
history. Windows containing negative resampler preroll have absent timestamps. Ops must not retain the view
beyond the execution. This control path does not fill model tensors: audio
preprocessing remains responsible for consuming the supplied window. Results
from executions share the incoming buffer's `FrameResultsMeta`; postprocessors
must preserve earlier window results when appending their output.

Stream starts, segment/flush resets, caps changes, discontinuous or GAP buffers,
and inactive periods clear the audio history and scheduling position. The first
subsequent window sets `inferenceInfo.audio.discontinuity`; stateful audio Ops
must use this flag to reset their own state. Model state is not reset by the
scheduler itself. Stop/start recreates the entire OpChain.

The ring retains up to 60 seconds of converted PCM. An input buffer that
would overwrite unprocessed audio fails explicitly instead of silently skipping
windows. EOS does not infer from a partial window or drain the converter's
filter tail. These are streaming control semantics, independent of any VAD model.

## Automatic Upstream Activation

By default, when an active `opkinfer` starts or changes from inactive to active, it sends an
`opk-result-required` upstream event for each externally required typed output.
The addressed upstream `opkinfer` becomes active when its declared model output matches.
A requirement for its element-owned `InferenceRegion` alone does not activate it:
that snapshot is available while inactive. A newly
activated provider sends its own requirements, so activation can propagate
transitively through multiple dependent elements. Set
`auto-activate-model-dependencies=false` on a consumer to select its providers manually;
that consumer then emits no upstream requirements.

This propagation only enables elements. Setting a `opkinfer` to inactive affects
that element alone and does not disable its upstream providers, because those
providers may still be required by other active elements.
Empty or unavailable input addresses select nothing. Malformed events and retired
`opk-content-required` messages are not interpreted. `InferenceController` uses
`sourceOp` or `sourceProducer` under the `BoxDetections` root. Duplicate observation
IDs from the selected producer are ambiguous before geometry validation and do
not create crops. Changing an input connection clears the previous frame's crops.

Active audio processing publishes `FrameContext.audio` for each mapped original
input buffer, including buffers too short to run a complete window. Its channel,
rate, sample-count and optional PTS fields describe that buffer, not a normalized
16 kHz model window. Audio results retain their separate half-open window bounds.

## Per-Frame Execution

For each video buffer:

1. Atomically snapshot active/cadence policy, ROI and connections at the buffer boundary.
2. Ensure `FrameResultsMeta` and frame identity, then deliver pending serialized
   invalidation before forwarding even an inactive or cadence/QoS-skipped frame.
3. Retain an executable frame as a `VideoFrame`, deferring DMA-BUF CPU mapping.
4. Construct an `OpChainContext`.
5. Add the frame as `videoFrames["pipelineVideoFrame"]`.
6. Expose the frame's `FrameResults` envelope to Ops.
7. Execute the OpChain when scheduled, then append its region snapshot using the
   same source observation. Skipped buffers publish the snapshot directly.

Persistent outputs must be appended to `FrameResults`; `OpChainContext` is
transient and discarded after the execution step.

## Error Handling And Observability

OpChain loading failures are logged and reported as a GStreamer element error;
they prevent startup. GPU device setup and execution failures are reported during
processing and stop the affected flow. Other runtime paths still contain abort behavior that should be
replaced with graceful error reporting.

Ops and backends record hierarchical scopes in the process-wide
`PerformanceMetrics` recorder. Runtime clients can read aggregate snapshots or
opt-in span-history CSV, while `opkperformance` derives interval averages from
the aggregates and publishes them without resetting the recorder.

## QoS Feedback

QoS-aware inference skipping is experimental and disabled by default. Set
`qos-enabled=true` on the active `opkinfer`, enable QoS feedback on the sink,
and disable native `qos` dropping on intervening transforms to try it.

An active `opkinfer` consumes upstream `GST_EVENT_QOS` events with
`qos-enabled=true`. Active video instances with `adaptive-enabled=true` also
consume these events even with their own `qos-enabled=false`. Other `opkinfer`
instances forward them upstream. Lateness feedback stops at the first instance
that consumes it, preventing earlier decoders from dropping buffers in response.

When an `UNDERFLOW` event reports positive lateness under legacy QoS, frames skip
OpChain execution only while their running-time is earlier than the recovery point
`event timestamp + lateness`. This ignores small spikes that the next frame has
already recovered from and can skip multiple inference executions after a larger
delay. The original video buffers are still forwarded with `FrameResultsMeta`
and the same-frame region snapshot, preserving upstream results. Independently,
[`opktracker`](opktracker.md#scheduling-and-lifecycle) advances on each arriving
video buffer, including inactive and skipped inference frames. `opkinfer`
posts a standard `GST_MESSAGE_QOS`
for each skip. The policy is source-independent because both live sources and
file playback map PTS onto pipeline running-time. It cannot interrupt inference
already in progress. After each successful execution, it also measures its own
synchronous processing latency. When processing exceeds one frame duration, the
ratio against the negotiated framerate determines how many following buffers
skip inference. Counting buffers keeps dropped-frame timestamps and durations
from resuming inference prematurely.

Pipelines with multiple active inference elements need further scheduling work
before this feature can be enabled by default.

### Adaptive video inference

Set `adaptive-enabled=true` on one active video `opkinfer` and `qos-enabled=true`
on the downstream `opksink`. Configure the source capture rate through GStreamer
caps. Set `target-fps` to the desired FPS at the raw `opksink` input, within any
intervening frame rate cap. The default is 24 FPS. Adaptation skips only OpChain
work and forwards every buffer with its `FrameResultsMeta`.
Every forwarded frame still receives its ROI/source snapshot after pending
invalidation. Skipped OpChains publish no new detection or filter decisions;
downstream trackers continue advancing. Automatic timing includes snapshot
publication on skipped frames, without acknowledging pending image-state resets.

Automatic stride starts at `N=1`. Two consecutive one-second windows below
`target-fps` increase N by one when inference occupied at least 80% of each
window. Stride stays within 1 and `max-inference-n`.

Reducing N is a trial. It starts after three consecutive valid windows at or
above target in which the projected cost at `N-1` fits within 80% of
`1 / target-fps`, about 33.3 ms at 24 FPS. The estimate adds mean per-frame
overhead to mean incremental inference cost divided by `N-1`.

At the trial stride, three consecutive windows at or above target accept the
reduction. Two consecutive windows below target restore the previous stride
regardless of inference occupancy. Six consecutive valid windows without either
outcome also restore the previous stride. Gaps break all consecutive counts.

On rollback, the controller records the mean projected cost from the three
windows that started the trial. A retry from the same stride requires at least
10% lower projected cost in each of three qualifying windows. A first trial
from a different stride uses the standard entry gate. Success clears the
baseline for that transition. The rollback count is shared across strides and
includes both below-target and inconclusive trials. On the second rollback,
the controller restores the previous stride, logs the freeze, and holds that
stride until a lifecycle or mode reset.

With adaptation enabled, a positive `manual-inference-n` selects an exact stride
even after automatic cadence freezes.
Set it to zero to restart automatic mode at N=1. Each stride starts with an
inference, followed by N−1 skips. `adaptive-enabled` and `manual-inference-n` can
change during playback. Pause, downstream flush and segment events, stream and
caps changes, activation, and mode changes reset cadence and timing state and
clear both trial history and the rollback count. Windows overlapping a reset or a
stride change are discarded along with stale, duplicate, and out-of-order
samples. Each automatic adjustment logs the previous and new stride, measured
sink FPS, and reason.

Adaptive mode suppresses both short-term QoS skip mechanisms in `opkinfer`.
Standard QoS lateness remains visible in debug logging. With adaptation disabled,
`opkinfer` uses its existing inference behavior, including short-term skips when
its own `qos-enabled` property is enabled. Keep native QoS dropping disabled on
intervening transforms when measuring throughput.

The controlled comparison reports sink-input FPS, completed inferences per second,
and stride for overload, recovery, and a workload that stays below the FPS goal.
It also verifies a failed trial with an inline delay before `opksink`, a sustained
hold at the restored stride, and a successful retry after inference gets cheaper.
The rollback scenario uses clock-paced 30 FPS capture with one pending input buffer.
Run it in a development container with tests enabled.

```sh
meson test -C development/build-active --benchmark adaptive_inference_comparison --print-errorlogs -v
```

### PCM tensor preprocessing

Place `opk-std-ops/audio-preprocess/GenericAudioPreprocess` immediately before the audio inference
Op in an unlooped chain. It copies the scheduled mono Float32 16 kHz window into
an `AudioPcm` Float32 input with shape `[N]`, `[1, N]`, or further singleton
leading dimensions. By default the window contains exactly `N` samples. With `contextSampleCount=C`,
the scheduler requests `N-C` fresh samples and the Op prepends the last `C` samples
from the preceding execution. Context starts at zero and resets on discontinuity.
This mode requires contiguous windows and a hop of `N-C`; the default hop uses
that fresh sample count. Timestamps and sample positions describe only the fresh
window. The Op does not resample. Its audio tensor builder binds the PCM or
log-mel implementation, which owns its context and reset handling. `AudioLogMel`
uses explicit `logMel` configuration; PCM context prepending and log-mel are
mutually exclusive. See the [log-mel contract](../audio-log-mel.md)
for numerical semantics, cold-start behavior and mic usage.

`inputAudioSourceName` defaults to `pipelineAudioData`. `inputAudioTensorIndex`
selects an input explicitly; omitted or `-1` requires a unique `AudioPcm` or `AudioLogMel` input.
Other model inputs, including recurrent state, are untouched. Scheduler timing
and discontinuity metadata are preserved.

The Silero INT8 model at `config/models/silero-vad/` uses 512-sample fresh windows
(32 ms) plus 64 retained context samples and an unlooped preprocess → inference → postprocess chain. Its model
artifact is downloaded from the pinned Hugging Face revision in `model.json`.
The ONNX graph receives Float32 PCM `[1,576]`, Float32 state `[2,1,128]`,
and an Int64 scalar sample rate of 16000 through a `Value` input. For a PCM WAV recording:

```sh
gst-launch-1.0 filesrc location=/path/to/audio.wav ! wavparse ! \
  opkinfer opchain-path=/work/config/models/silero-vad/opchain.json audio-hop-samples=512 ! \
  opkcomm file-name=/work/var/silero-vad-results.jsonl ! fakesink sync=false
```

`opkinfer` converts supported input PCM rates to 16 kHz itself. ONNX resets the
inputs targeted by tensor feedback to zero on `inferenceInfo.audio.discontinuity`, before
running inference; the audio tensor is preserved. Silero's parser resets its
hysteresis state at the same boundary. Feedback is copied after each successful
inference. A final incomplete window is not padded or inferred at EOS.

### Audio media boundary

`mediaio::AudioFrame` exposes original-format, CPU-readable interleaved PCM through
one `DataView`, with sample type, channel count, sample rate, samples per channel,
and presentation timestamp. Missing timestamps use `InvalidTimestampNs`.
`mediaio::gst::GstAudioFrame` owns the GStreamer buffer reference and read mapping;
it rejects unsupported formats, planar layouts, and partial sample frames.
The view borrows that mapping and remains valid only for the frame lifetime.
Mapping introduces no explicit PCM copy, although GStreamer may consolidate
non-contiguous memory internally.

`opkinfer` feeds the frame to `PcmRingBuffer`, then releases the mapping before
updating downstream result metadata. The ring still owns conversion, downmixing,
resampling, and accumulation as mono Float32 at 16 kHz. Frame construction performs
no conversion. Non-GStreamer callers can implement `AudioFrame` or use the raw-byte
`feed()` overload. The element retains caps/event handling, timestamp continuity,
active-state checks, and inference scheduling.

## Properties

In the table, **Live** permits
writes in NULL, READY, PAUSED and PLAYING; **NULL/READY** and **NULL** restrict
writes to those states. Read-only entries cannot be set.

| Property | Purpose | Default | Accepted values / Example | Changeable in |
| --- | --- | --- | --- | --- |
| `opchain-path` | OpChain JSON descriptor to load. | Unset (`null`) | Path; e.g. `config/models/yolo26n-320/opchain.json`. Required for startup. | NULL/READY |
| `active` | Allow scheduled OpChain execution. | `true` | `true`, `false` | Live |
| `roi` | Atomic rectangular inference selection. | `"null"` | JSON `null` or `{x,y,width,height}` with optional `units`: `"normalized"` (default) or `"pixels"`; e.g. `{"x":80,"y":60,"width":160,"height":120,"units":"pixels"}`. See [Inference region](#inference-region) for bounds and readback. | Live |
| `auto-activate-model-dependencies` | Activate upstream content providers when this model is enabled. Set `false` when the caller selects providers explicitly. | `true` | `true`, `false` | NULL/READY |
| `infer-id` | Producer identifier attached to result layers. | `""` → element name | String; e.g. `detector`. Empty uses the element name. | NULL/READY |
| `members-supporting-detection-filter` | Member IDs accepted by `set-detection-filter` in the loaded OpChain. | Empty before startup | String array | Read-only |
| `qos-enabled` | Enable experimental inference skipping from QoS feedback. | `false` | `true`, `false` | Live |
| `qos-accepted-events-debug` | Count of QoS events committed by the element. | `0` | Unsigned 64-bit counter, 0–18446744073709551615; e.g. observed `12`. | Read-only |
| `adaptive-enabled` | Enable adaptive video inference cadence. | `false` | `true`, `false` | Live |
| `target-fps` | Desired video throughput at the raw `opksink` input. | `24` | Finite positive FPS | NULL/READY |
| `max-inference-n` | Maximum automatic stride. | `8` | Positive integer | NULL/READY |
| `manual-inference-n` | Override the stride while adaptive mode is enabled. Zero restarts automatic cadence. | `0` | Nonnegative integer | Live |
| `current-inference-n` | Effective video inference stride. Reads as 1 on negotiated audio or when adaptation is disabled. | `1` | Positive integer | Read-only |
| `copy-input` | Copy video into CPU memory instead of retaining the input DMA-BUF. | `false` | `true`, `false` | NULL/READY |
| `audio-hop-samples` | New mono 16 kHz samples between audio windows. | `0` | Unsigned integer, 0–4294967295; `0` uses the model PCM window size. A nonzero value must not exceed that window; e.g. `160` for a window of at least 160 samples. | NULL/READY |

`opchain-path`, `infer-id`, `audio-hop-samples`, `copy-input`,
`auto-activate-model-dependencies`, `target-fps`, and `max-inference-n` require NULL
or READY. Stop to READY before changing them; the next start recreates the
OpChain and renegotiates its inputs. A missing/invalid OpChain fails startup even
with `active=false`.

See [Configure GStreamer elements](../../public/how-to/configure-elements.md)
for discovery, readback, validation and the explicit restart procedure.
