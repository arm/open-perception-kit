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

## Classifications and decisions
<!-- SDK payloads: Classifications CameraContacts PersonPresences GazeMeasurements -->

| Payload | Interpretation |
| --- | --- |
| `Classifications` | Ordered candidates. `Categorical` uses `label_set` plus optional unsigned `class_id`; meaningful categorical identity requires both. `RecognizedText` uses literal text, an empty label set, and absent class IDs. |
| `CameraContacts` | Optional result containing an explicit `in_contact` decision. A false result is valid; absent result is unavailable. Optional model indices are diagnostic. |
| `PersonPresences` | Explicit `person_present` decision; optional `yes_score`/`no_score` are both finite or both absent. They are raw model outputs, not assumed probabilities. |
| `GazeMeasurements` | Optional finite yaw/pitch pair in degrees; absent angles differ from measured `(0,0)`. Optional confidence must be finite in `[0,1]`. |

Classification candidate confidence, when present, is finite in `[0,1]`. Labels
are display text, not category identity. Empty candidate lists remain meaningful
assessments. Subjectless classifications can be valid; a declared subject must
not silently become subjectless when resolution fails.

Contact and gaze subjects identify box or track observations. Classifications
also support video-frame and audio-window observations; presence supports
video-frame observations. Follow the subject's own validity rules.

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
<!-- SDK payloads: AudioWindows VoiceActivityDetections TurnDetections PitchEstimates SpeakerDiarizations -->

Audio results describe processing windows, not automatically utterances, keywords'
true boundaries, or wall-clock intervals. Sample ranges are half-open. Optional
media-PTS timestamp pairs must be both present and ordered, or both absent; zero
is valid. Iterate every payload because one input buffer can yield several windows.

| Payload | Consumer contract |
| --- | --- |
| `AudioWindows` | Explicit PCM observations referenced by classification and diarization assessments through `subject_id`. Retain each assessment and its referenced window together in the same packet. |
| `SpeakerDiarizations` | Speaker intervals within a referenced audio window. Speakers may overlap; empty intervals mean no detected speech. |
| `VoiceActivityDetections` | Optional finite `[0,1]` speech probability and optional speech-active decision after hysteresis. A window is not an utterance. |
| `TurnDetections` | Optional finite `[0,1]` completion probability and optional decision. The application owns confirmation, deduplication, timeout, and STT submission. |
| `PitchEstimates` | `voiced` must be present; voiced frequency is finite and positive, unvoiced frequency is absent. Optional periodicity is finite in `[0,1]`, not a calibrated correctness probability. |

`AudioWindow` identity uses logical `source_id`, opaque `session_id`, one-based
`segment_index`, sample rate, and sample bounds. Rate and segment must be positive;
end must exceed start. Its nonzero object ID resolves assessments locally.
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

Each `SpeakerDiarization.subject_id` must be present and resolve exactly one
`AudioWindow` in the same packet. Missing or ambiguous references are invalid.
Publish an assessment with empty `intervals` for successfully analyzed silence;
an absent assessment does not report silence.

Speaker intervals satisfy `window_start_sample <= start_sample < end_sample <= window_end_sample`.
Positions use the window's continuity-segment timeline and sample rate, not offsets
into the window. Model padding and lookahead are excluded. At 16 kHz,
`[16000, 24000)` describes 1.00–1.50 seconds within the segment. Another speaker's
`[20000, 32000)` interval overlaps it for 0.25 seconds. Consumers must not assume
intervals are mutually exclusive or rely on list order.

Speaker identity is the tuple `(producer.instance_id, source_id, session_id, segment_index, speaker_id)`.
The producer must supply its instance identity; source/session/segment come from
the referenced window. Speaker zero is valid. Slots remain consistent across
windows in that scope, but are not person identities and cannot be matched across
resets or producers. A reset of speaker state must start a new session or continuity
segment. Missing provenance cannot establish speaker continuity.

Intervals are clipped to each emitted window and do not claim complete utterance
boundaries. Consumers may merge touching intervals for the same scoped speaker
across adjacent windows. The payload carries no interval confidence; a model's
frame activity probability is not automatically a confidence for the whole interval.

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
