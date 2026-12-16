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

# opktracker

`opktracker` adds tracked identities, optional predictions and traces to
FrameResults. It reads a synchronized property snapshot at each frame.

## Scheduling and lifecycle

Each arriving supported video buffer advances tracking exactly once, regardless of
whether it carries metadata. Valid detections from the selected producers update
tracks. Missing selected payloads and present-but-empty detections both mean no
observations: tracks predict, age and eventually expire. ROI snapshots, performance
measurements, unrelated outputs and other trackers do not control this scheduling.
The tracker never fabricates detector output.

With `max-missed-frames=5`, an active track survives five unmatched buffers and
expires on the sixth. If configured embedding reassociation retains a dormant
track, a later match can restore its identity during the dormant retention window.
Disabling an upstream detector does not freeze tracking while video
continues. Pausing the pipeline stops progress when buffers stop; preroll and
in-flight buffers still count. There is no independent timer. Missing or invalid
media timestamps use the existing per-buffer fallback time step. Prediction and
trace output flags control publication, not track aging.

`STREAM_START`, `FLUSH_STOP` and a change to the negotiated video interpretation
(including dimensions, pixel aspect ratio or colorimetry) clear local history,
session and timing diagnostics, even without upstream inference. Initial and
equivalent caps do not trigger an extra reset; invalid caps are not installed.
Ordinary `SEGMENT`, `GAP` and `DISCONT` do not reset history.

After forwarding a stream-start or flush-stop event, the tracker queues its own
`ObjectTracks` and `TrackTraces` invalidation addresses. Caps changes queue the same
addresses. Pending invalidation must reach downstream before the next buffer;
flushing preserves all undelivered addresses, including upstream sources.
[Typed input invalidation](../explicit-input-connections.md#image-state-invalidation)
still resets only trackers connected to the affected addresses. Attachment,
mutation and processing failures stop flow rather than silently skipping a tick.

## Properties

In the table, **Live** permits
writes in NULL, READY, PAUSED and PLAYING; **NULL/READY** and **NULL** restrict
writes to those states. Read-only entries cannot be set.

| Property | Purpose | Default | Accepted values / Example | Changeable in |
| --- | --- | --- | --- | --- |
| `input-producers` | Concrete `BoxDetections` producers to track. | `[]` | JSON array, e.g. `["detector/boxes"]`; empty is unconnected. | NULL/READY |
| `members-supporting-detection-filter` | Member IDs accepted by `set-detection-filter`. | `["input"]` | String array | Read-only |
| `filter-script` | Python detection filter loaded before tracking starts. | Unset | Path to a script defining `filter_candidates`. | NULL/READY |
| `filter-params` | Keyword arguments for the startup detection filter. | `{}` | JSON object, e.g. `{"limit": 1}`. | NULL/READY |
| `use-embeddings` | Enable ReID embedding-based association. | `false` | `true`, `false`; also requires an embedding producer. | Live |
| `embedding-space-id` | Select an explicitly declared embedding space. | `""` | Exact space ID; empty requires one unambiguous candidate per subject. | NULL/READY |
| `embedding-producer-id` | Select one embedding producer instance. | `""` | Exact `ProducerInfo.instance_id`; empty is unconnected. | NULL/READY |
| `embedding-weight` | Embedding contribution to hybrid matching cost. | `0.5` | Float, 0–1; e.g. `0.7`. `0` uses IoU cost only; `1` uses embedding cost when available. | Live |
| `min-cosine-similarity` | Minimum similarity for an embedding contribution. | `0.0` | Float, −1–1; e.g. `0.4`. | Live |
| `reid-reassociate-threshold` | Minimum similarity for restoring a dormant track; values ≤ 0 disable dormant reassociation. | `0.65` | Float, −1–1; e.g. `0.75`. | Live |
| `dormant-track-history-seconds` | Retention of expired track embeddings for reassociation. | `8.0` | Float seconds, 0–G_MAXFLOAT; e.g. `10.0`. | Live |
| `iou-threshold` | Minimum intersection-over-union for matching detections to tracks. | `0.3` | Float, 0–1; e.g. `0.4`. | Live |
| `max-missed-frames` | Number of unmatched buffers to keep a track alive; the next expires it. | `5` | Integer, 0–2147483647; e.g. `10`. | Live |
| `min-hits-to-confirm` | Hits required before showing a track. | `5` | Integer, 1–2147483647; e.g. `3`. | Live |
| `append-track-id-to-text` | Request ID/association suffixes on rendered track labels; stored labels remain original. | `true` | `true`, `false` | Live |
| `trace-history-seconds` | Elapsed-time window retained for track traces, independent of forced Kalman timing. | `5.0` | Float seconds, 0–G_MAXFLOAT; e.g. `2.0`. | Live |
| `kalman-dt-fallback` | Time step when timestamps are unavailable or fallback is forced. | `1/30` (about `0.0333333`) | Float seconds, 0.0001–G_MAXFLOAT; e.g. `0.04` for 25 fps. | Live |
| `kalman-dt-force-fallback` | Use the fallback time step instead of buffer timestamps. | `false` | `true`, `false` | Live |
| `kalman-initial-covariance-pos` | Initial position covariance for new tracks. | `100.0` | Float, 0–G_MAXFLOAT; e.g. `80.0`. | Live |
| `kalman-initial-covariance-vel` | Initial velocity covariance for new tracks. | `25.0` | Float, 0–G_MAXFLOAT; e.g. `30.0`. | Live |
| `kalman-process-noise-pos` | Position process noise. | `0.1` | Float, 0–G_MAXFLOAT; e.g. `0.2`. | Live |
| `kalman-process-noise-vel` | Velocity process noise. | `0.05` | Float, 0–G_MAXFLOAT; e.g. `0.1`. | Live |
| `kalman-measurement-noise-pos` | Position measurement noise. | `20.0` | Float, 0–G_MAXFLOAT; e.g. `15.0`. | Live |
| `use-kalman` | Enable Kalman prediction and measurement smoothing. | `true` | `true`, `false` | Live |
| `emit-predicted-detections` | Append predicted-only tracks while detections are missing. | `true` | `true`, `false` | Live |
| `emit-trace` | Append `trackTrace` output for active tracks. | `true` | `true`, `false` | Live |
| `association-mode` | Select the matching strategy. | `hybrid` | `hybrid` (IoU and embeddings), `iou` (IoU only), `embedding` (embeddings only). | Live |
| `infer-id` | Producer identifier attached to tracker result layers. | `""` → element name | String; e.g. `tracker`. Empty uses the element name. | NULL/READY |

`G_MAXFLOAT` is the largest finite 32-bit float (approximately 3.4028235 × 10³⁸).
Float defaults above use their intended decimal values; introspection may display
the nearest representable float.

`input-producers`, `embedding-space-id`, `embedding-producer-id`, and `infer-id` require NULL or READY.
Their identity/source meaning must stay stable for a tracking history. Returning
to READY clears that history before the next start. The startup filter properties
also require NULL or READY. The tracker loads the script at start. A successful
`set-detection-filter` action on member `input` takes precedence for subsequent
frames, including when an empty script disables filtering. The runtime choice
survives a restart until the user sets `filter-script` or `filter-params` in
NULL or READY. The next start then uses the startup script and parameters. Other writable properties
can change while playing: association thresholds and weights, confirmation/miss
limits, history durations, Kalman tuning and output flags. `association-mode`
accepts `iou`, `embedding`, or `hybrid`; an invalid string is rejected with a bus
warning and leaves the previous value unchanged.

Initial Kalman covariance affects new tracks only. Changing thresholds or noise
settings does not retroactively recompute existing tracks. Optional features
still depend on suitable input: embedding association needs embedding results,
and predictions/traces need tracking history. Inspect each property's range,
default and description with `gst-inspect-1.0 opktracker`.

See [Configure GStreamer elements](../../public/how-to/configure-elements.md)
for discovery, readback, validation and the explicit restart procedure.

Embedding selection uses `ObjectEmbeddings`, an explicit producer, subject IDs and declared
spaces. Multiple eligible outputs
for a subject are unavailable, even if only one vector is valid. Space ID,
dimension and cosine metric must agree with the stored active/dormant embedding;
invalid, zero or missing vectors cannot create a similarity score. Hybrid mode
falls back to IoU when no usable comparison exists; embedding-only mode does not.
See [embedding spaces and selection](../perception.md#embedding-spaces-and-selection).

Each arriving buffer publishes `ObjectTracks`, including a fresh or unconnected
tracker, when no tracks are confirmed, or when all tracks have expired.
With `emit-trace=true`, `TrackTraces` is also present
with an empty collection when no history is ready. Disabling trace output omits
that root; an empty result is not the same as disabled or unavailable output.
