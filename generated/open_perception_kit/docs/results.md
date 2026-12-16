---
title: Result contracts
sidebar_position: 6
description: Interpret producer identity, geometry, observations, tracking, and audio results correctly.
---
<!-- Generated from docs/public/sdk/results.md; edit the source and run ./scripts/perception-sdk.sh generate. -->
<!--
SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates
SPDX-License-Identifier: Apache-2.0

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at https://www.apache.org/licenses/LICENSE-2.0
Unless required by applicable law or agreed to in writing, software distributed
under the License is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR
CONDITIONS OF ANY KIND, either express or implied. See the License for the
specific language governing permissions and limitations under the License.
-->

# Result contracts

These rules apply across languages. Field names below use schema spelling;
Python and TypeScript accessors generally use camelCase. The generated SDK handles
structure and serialization; applications remain responsible for semantic checks.
See the [inventory](reference.md#payload-inventory) for all generated roots.

## Select an output

Address an output by **payload type + `LayerInfo.producer.instance_id`**. The
instance ID identifies a concrete producer within the pipeline. `component` and
`implementation` describe provenance. Model names, labels, content types, and
entry order do not establish an output address.

Iterate all matching payloads. Repeated types and repeated producer IDs can be
legitimate, notably when an input buffer produces several audio windows. If an
operation requires a unique observation, reject ambiguous duplicates rather than
choosing the first or last.

| Representation | Meaning |
| --- | --- |
| Present payload with an empty collection | Producer completed successfully with no observations. |
| Absent payload | Unavailable: it may be disabled, unscheduled, gated, or unsupported. |
| Absent optional measurement | Unknown/unavailable, not zero or false. |
| Present `0`, `0.0`, or `false` | A real value, subject to that field's validity rules. |
| Malformed structure or invalid semantic values | Invalid, not a synthetic empty success. |

## Match metadata to a video frame
<!-- SDK payloads: FrameIdentity -->

`FrameIdentity.frame_id` identifies the video frame carrying this packet. Read it
from that frame's attached FrameResults and use the same value when sending its
image separately. It is an unsigned 64-bit sequence, starting at zero for each
run of the first `opkinfer` in the stream. IDs are local to that stream run, not
globally unique across sources or restarts. Use exact integers (or decimal strings
in JavaScript), not floating-point conversions, when matching IDs.

Every video frame reaching `opkinfer` receives an ID before inference, including
inactive or skipped inference and empty detections. Later inference elements,
buffer copies and repeated serialization preserve it; downstream drops leave
gaps. Pause, seek and looping do not reset it; restarting the numbering element
does. Put the first inference element before a split when both branches need
the same identity. Numbering fails rather than wrapping at exhaustion.

An identified packet has exactly one `FrameIdentity` with a present `frame_id`;
zero is valid. A missing root means unavailable (including older packets and
pipelines without video inference). A missing field or duplicate roots are invalid.
This ID is separate from `ObjectMeta.id` and `ImageSpace.frame_id`, which identify
observations and coordinate bases.

## Identities and references
<!-- SDK payloads: FrameContext -->

`ObjectMeta.id` identifies an observation in the producer's result model.
`parent_id` records derivation; it never supplies an implicit coordinate transform.
An explicit `subject_id` identifies the observation being assessed, independently
of derivation. Resolve declared subjects uniquely in the current packet where
the payload contract requires it; zero, missing, or duplicate targets are invalid.

`creation_ts_ns` is producer creation time in Unix-epoch nanoseconds.
`FrameContext.video.presentation_ts_ns` is optional media PTS, not wall-clock time.
Frame-context object IDs identify observations, not persistent tracks or globally
unique sources.

## Image geometry
<!-- SDK payloads: BoxDetections -->

`BoundingBox` is top-left plus width/height in its self-contained `ImageSpace`.
The space records full source dimensions, frame ID, and crop origin/extent in
source-frame pixels. `Pixels` are crop-local; `Normalized` values are fractions
of the crop extent. For normalized boxes:

```text
frame_x      = origin_x + x * extent_width
frame_y      = origin_y + y * extent_height
frame_width  = width  * extent_width
frame_height = height * extent_height
```

For pixel boxes, add the origin without multiplying by extent. Then scale source
pixels to the display surface. Mirroring and presentation fit/crop are application
policies, applied after interpreting the source geometry.

Require a valid space, positive source dimensions and extents, an in-frame region,
known units, and finite usable rectangle values. Do not guess placement from a
parent, payload order, or another frame. A cached result may retain its image basis
without retaining the original frame observation. Category ID absence differs
from valid category zero.

## Detection exclusions
<!-- SDK payloads: FilteredDetections -->

For each frame, match both `source_producer` and `source_payload_type` to the
input being consumed. Skip object IDs in the union of matching
`filtered_object_ids` lists. The original detections remain in the packet.
`layer.producer.instance_id` identifies the member that made the decision, and
`policy_revision` identifies the filter installation within the producer process.
The same revision can identify different filters in recordings from different runs.

## Inference region snapshots
<!-- SDK payloads: InferenceRegion -->

`InferenceRegion` records a video inference element's effective configuration at
the buffer boundary, **not evidence that inference executed**. Each video
`opkinfer` publishes one snapshot per forwarded valid buffer, including inactive,
skipped, empty-result and full-frame buffers. Audio and direct-runtime callers do
not publish this record; absence means unknown, not full-frame selection.

`layer.producer` identifies the actual element with component `gstreamer/opkinfer`.
`space` contains the actual integer source-pixel selection: finite, positive,
bounded extents and integral origins. Its nonzero `frame_id` must resolve to exactly
one same-packet `FrameContext.video` observation with matching full dimensions.
Retain that observation when forwarding the snapshot.
This is a typed video-frame reference: unrelated box, track or audio object IDs
do not enter its candidate set. Duplicate video observations with that ID do.

`explicitly_configured=false` means default/reset full-frame selection; `true`
means explicit selection, including explicit full-frame. An absent value is
unknown and invalid for a produced snapshot, not false. Per-subject cascade crops
remain in the individual result spaces and may be smaller than this selection.
Compare configuration, producer and effective geometry in corresponding source
bases, not nondeterministic packet-local frame IDs.

## Classifications and decisions
<!-- SDK payloads: Classifications CameraContacts PersonPresences ScopedPersonPresences GazeMeasurements -->

| Payload | Interpretation |
| --- | --- |
| `Classifications` | Ordered candidates. `Categorical` uses `label_set` plus optional unsigned `class_id`; meaningful categorical identity requires both. `RecognizedText` uses literal text, an empty label set, and absent class IDs. |
| `CameraContacts` | Optional result containing an explicit `in_contact` decision. A false result is valid; absent result is unavailable. Optional model indices are diagnostic. |
| `PersonPresences` | Explicit `person_present` decision; optional `yes_score`/`no_score` are both finite or both absent. They are raw model outputs, not assumed probabilities. |
| `ScopedPersonPresences` | The same decision items, each with a semantically required valid `observed_image`. A negative applies only to that area; never also publish a crop decision in `PersonPresences`. |
| `GazeMeasurements` | Optional finite yaw/pitch pair in degrees; absent angles differ from measured `(0,0)`. Optional confidence must be finite in `[0,1]`. |

Classification candidate confidence, when present, is finite in `[0,1]`. Labels
are display text, not category identity. Empty candidate lists remain meaningful
assessments. Subjectless classifications can be valid; a declared subject must
not silently become subjectless when resolution fails.

Contact and gaze subjects identify box or track observations. Classifications
also support video-frame and audio-window observations; presence supports
video-frame observations. Follow the subject's own validity rules.

`Classification.observed_image` and `PersonPresence.observed_image` record the
actual source image region assessed, including a cascade's clipped crop. They are
independent of `subject_id`, derivation, producer names, inference aliases and
configured `InferenceRegion` snapshots. A negative person decision applies only
to this observed area, never to the surrounding scene. Absence means unknown or
not applicable, not the whole frame or subject box; audio leaves it absent.

Validate it as an `ImageSpace`. Coverage is self-contained even when its source
frame observation is no longer retained. If a matching frame observation is
present, require a unique match and identical source dimensions. Declared subjects
still require their normal unique, valid resolution; their frame IDs may differ
from the observed receiving frame's ID. Preserve original coverage when forwarding
cached results. Do not substitute the current crop or infer coverage from an
element's configured ROI. Render unknown coverage as unknown or omit spatial
verdicts rather than asserting a whole-scene result.
The coverage frame reference, like an inference region's reference, selects only
`FrameContext.video`. In contrast, resolve `subject_id` among all referenceable
observations before checking the allowed subject type: a video/audio or video/box
ID collision is ambiguous, not a reason to discard candidates until one fits.
For cross-recording comparison, self-contained coverage is not correspondence:
require a known logical source and a unique media PTS in that source, with matching
full dimensions. Missing source/PTS is indeterminate, not equal because local IDs
or dimensions happen to match. Intentionally subjectless image assessments may
use that observed-source correspondence; invalid declared subjects cannot.

From SDK 1.7, spatial publishers use `ScopedPersonPresences` for cropped decisions
so older readers skip them instead of displaying scene-wide absence. The native
person parser retains `PersonPresences` for verified full-frame inputs and declares
both output types. Select the concrete producer and each required payload type;
do not alias the roots or infer one from the other. Empty scoped collections are
valid; a present item without valid coverage is malformed, not a scene decision.
Legacy items without coverage remain readable but have unknown spatial scope.
See [mixed-version limitations](compatibility.md#versions-and-upgrades).

Gaze uses unmirrored image axes: x right, y down. Its image-plane projection is
`dx = -sin(yaw) * cos(pitch)`, `dy = -sin(pitch)`, with degree angles converted to
radians for trigonometry. Positive yaw projects left; positive pitch projects up
near forward gaze. Anchor an arrow at the subject rectangle's center. This is a
2D projection, not a calibrated 3D pose; length and styling are application policy.

## Masks
<!-- SDK payloads: SegmentationMasks SemanticSegmentationMasks InstanceSegmentationMasks -->

All bitmaps are tightly packed row-major samples without stride or compression.
Dimensions are positive, and byte length equals width × height × bytes per sample.
Multi-byte samples are little-endian. The grid spans its own `ImageSpace`, regardless
of grid resolution or derivation parent. Do not stretch an ROI over the full frame.

| Payload | Encoding and meaning |
| --- | --- |
| `SegmentationMasks` | `Uint8` opacity: 0 is no coverage, 255 full coverage. Require explicit `BackgroundOpacity` or `RegionOpacity`. |
| `SemanticSegmentationMasks` | `Uint8` or `Uint32LE` category IDs in a non-empty `label_set`. Zero is valid; only a present `void_value` reserves an unclassified sample. |
| `InstanceSegmentationMasks` | `Uint8` membership: only 0 and 1 are valid. Instances may overlap. Optional category ID requires a label set; optional confidence is finite in `[0,1]`. |

Sample `(x,y)` covers `[x/width,(x+1)/width)` × `[y/height,(y+1)/height)` of the
declared region. An instance's optional box must use the same source basis as its
bitmap. Empty results use an empty collection, not a zero-size bitmap. An all-zero
bitmap is valid and retains its family's meaning. Category maps must not be
interpolated as continuous scores.

## Tracking and embeddings
<!-- SDK payloads: ObjectTracks TrackTraces ObjectEmbeddings -->

Persistent track identity is the complete `(tracker_id, session_id, track_id)`
tuple. A track's `ObjectMeta.id` identifies an observation, not that persistent
identity. Session tokens change on reset/restart; local numeric track IDs alone
are insufficient.

Each track/trace sample declares `Observed` or `Predicted`, a one-based tracker
`frame_index`, monotonic tracker-local `elapsed_ms`, and a time source. Elapsed
time uses positive media running-time deltas where available and fallback deltas
otherwise; it is not UTC. Optional `source_id` and `source_frame_index` occur
together. Predicted sources refer to an earlier frame and need not remain in the
current packet. Retained source confidence is not prediction confidence.

Trace points are box centers, ordered oldest to newest with strictly increasing
frame indices and elapsed times. A trace is a complete current segment, not a
delta. Join it to tracks by the full identity. Reacquisition can begin a new segment
without changing track identity. A current observation and its trace's final sample
must agree when both are present.

`ObjectEmbeddings` declare a space ID, dimension, and metric. Equal vector length
or model name does not imply comparability. Require equal declared spaces,
dimensions and supported metrics (`Cosine`), finite vectors of the declared length,
and nonzero norm. `subject_id` names the described observation. Unusable vectors
are unavailable, not zero similarity. Cosine comparison does not assume unit length.

## Audio observations
<!-- SDK payloads: AudioWindows VoiceActivityDetections TurnDetections PitchEstimates -->

Audio results describe processing windows, not automatically utterances, keywords'
true boundaries, or wall-clock intervals. Sample ranges are half-open. Optional
media-PTS timestamp pairs must be both present and ordered, or both absent; zero
is valid. Iterate every payload because one input buffer can yield several windows.

| Payload | Consumer contract |
| --- | --- |
| `AudioWindows` | Explicit PCM observations referenced by `Classification.subject_id`. Retain each assessment and its referenced window together in the same packet. |
| `VoiceActivityDetections` | Optional finite `[0,1]` speech probability and optional speech-active decision after hysteresis. A window is not an utterance. |
| `TurnDetections` | Optional finite `[0,1]` completion probability and optional decision. The application owns confirmation, deduplication, timeout, and STT submission. |
| `PitchEstimates` | `voiced` must be present; voiced frequency is finite and positive, unvoiced frequency is absent. Optional periodicity is finite in `[0,1]`, not a calibrated correctness probability. |

`AudioWindow` identity uses logical `source_id`, opaque `session_id`, one-based
`segment_index`, sample rate, and sample bounds. Rate and segment must be positive;
end must exceed start. Its nonzero object ID resolves classifications locally.
The window is scheduled real PCM: model-only history and padding are excluded.
An original `AudioFrameContext` describes an input buffer, not necessarily the
analyzed window. The current OPK processing rate is 16 kHz.

`discontinuity` marks the first assessment after a reset, including an empty
assessment. Invalidate retained windowed results when source session/segment
changes, even if the first discontinuity assessment was missed. Empty assessments
replace previous decisions; absent payloads do not imply a new negative result.

VAD, turn, and pitch roots carry their own window bounds. Their sample positions
use the mono 16 kHz processing timeline. A turn-context history gap can mark a
discontinuity without restarting the source sample counter. Do not infer a shared
reset group from missing producer provenance.

## Continuing prompts
<!-- SDK payloads: BoxPromptInputs TextPromptInputs VisualPromptInputs PromptAssociation -->

`BoxPromptInputs`, `TextPromptInputs`, and `VisualPromptInputs` carry input
metadata addressed to an inference instance and source. A box uses normalized
coordinates in the target image. Text groups identify categories by description.
Visual groups refer to boxes in their supplied reference images.

In output packets, `PromptAssociation` identifies the controlling session,
request and revision that produced a layer's results on the parent frame. Use
its explicit object-to-group matches to associate boxes and masks with prompt
groups. A successful prompted inference can return an empty match list.

## Performance and validation boundaries
<!-- SDK payloads: PerformanceMeasurements -->

`PerformanceMeasurements` carries numeric scope timings and pipeline frame rate.
Treat these as diagnostics, not inference observations or semantic scores; see
[performance measurement](https://developer.arm.com/dev-docs/open-perception-kit/how-to/performance-measurement).

Unknown types, unknown enum values, malformed references, non-finite values, and
unsupported meanings must remain unavailable/invalid to application logic.
The SDK is not a semantic validator or a security sandbox. Apply transport limits
and application-specific validation at your input boundary. For preservation
behavior and version checks, see [compatibility](compatibility.md).
