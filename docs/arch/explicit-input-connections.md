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

# Explicit result inputs

SDK payload types define data compatibility. Concrete producer IDs select outputs;
semantic labels, model names, parser names and categories do not activate dependencies
or select inputs. `contentType`, `content_type` and semantic capability roles are removed.

## Addresses and connections

An output reference contains `payloadType` and the exact `ProducerInfo.instance_id`.
Op producer IDs use the existing `<infer-id>/<instanceId>` identity. Assign explicit
operation instance IDs when another operation or pipeline configuration refers to them.

An Op exposes one address per payload type. Multiple batches of that type belong
to the same output; use separate Op instances when outputs need independent selection.

Each consumer declares locally named inputs with their SDK payload types. An `inputId`
is only an address of a socket on that consumer; producers do not advertise matching
input names. Compatibility never compares input names with producer labels.

`InferenceController` has one `input` socket for `BoxDetections`:

- No source attribute: process the full video frame.
- `sourceOp`: name one earlier operation in the same OpChain. Binding validates its
  payload type and rejects forward, missing or incompatible references.
- `sourceProducer`: select an exact external producer. An empty string explicitly
  declares an unconnected input; it never falls back to full-frame processing.

External connections can be overridden by `opkinfer`'s `input-bindings` JSON array:
`consumerId`, `inputId`, `payloadType`, and `producerId`. Changes are validated and
snapshotted for each frame. Invalid updates leave the previous connections intact.
Only the addressed, type-compatible upstream producer is automatically activated.
An unconnected or unavailable input does not borrow another publisher's results.

The model registry exposes concrete outputs, required inputs and outputs observed
upstream. The WebUI offers type-compatible upstream sources and changes connections
explicitly. Choosing a different model does not silently relabel its output.
The control message is `model_inputs` with `name` (the target element) and a
`bindings` array. Runtime changes survive browser reloads; save them in the
pipeline preset to retain them across pipeline restarts.

Python declarations use payload-only `providedOutputs` and named `requiredInputs`.
The read-only `context.input_producers` mapping supplies resolved input addresses
to callbacks; callbacks select data by those addresses, not by semantic strings.

Trackers select concrete input producers. Embedding-space identity remains a data
comparability requirement, alongside an explicit embedding producer. Rendering is
configured separately: circle/rectangle presentation can select producers without
changing the meaning or type of their data.
`opktracker input-producers` explicitly lists the box producers feeding one tracking
history. `use-embeddings=true` also requires `embedding-producer-id`. Native OSD
uses `circle-producers` and `box-producers`; browser overlays store the selected
renderer and source. Saved overlay v2 records migrate to v3 by retaining those
choices and removing retired selector fields. The previous record remains a backup.

## Image state invalidation

Video ROI, source-basis and adopted input-binding changes propagate through
serialized sticky `opk-results-invalidated.slot.N` downstream events. Their `outputs` list
contains deduplicated `payload-type` and `producer-id` addresses. Old queued
buffers precede the event; it is not an out-of-band, flush or restart command.
Downstream inference elements expand affected outputs through their stream-applied
external bindings, local `sourceOp` references and declared custom/Python inputs.
Independent stages do not become affected merely because they share an OpChain.
Controller input changes invalidate the model/crop stage and its derived outputs.
A postprocessor-only input change invalidates that Op's outputs and their declared
consumers, not earlier inference feedback. Native Ops may promise read-only
inference outputs through `OpInterfaceReadOnlyInferenceOutput` (the standard
postprocessor and PythonScript do). Other custom Ops are potential writers of
output tensors or their interpretation metadata: invalidating one also invalidates
following tensor consumers until an actual inference replaces the outputs.
A controller alone is not an output replacement. Known read-only siblings remain
independent when only another read-only Op's declared input changes.
Connection changes take effect at the next buffer boundary,
even when inference is inactive or skipped.

Bindings are immutable shared snapshots: property replacement allocates only when
values change, video adopts one snapshot at its buffer boundary, and callbacks
retain it for their invocation lifetime. Audio windows in one buffer share one
snapshot too; this does not add video-style input invalidation to audio.

Each video element also declares its own `InferenceRegion` output at
`<element-path>/@region`, not an Op ID or `infer-id` alias. Each path segment is
URI-escaped and the top pipeline name is excluded. A top-level `infer` therefore
publishes `infer/@region`; nested elements use e.g. `left/infer/@region`.
The reserved final segment cannot be an authored Op instance ID. Existing Op
addresses remain unchanged. Registration, invalidation and element-owned video
source observations use this identity; element-owned audio `FrameContext` uses
`<element-path>/@source`. Coordinate-space frame IDs still reference observations,
not the packet's separate `FrameIdentity`.
The path is cached for the active runtime. Names and ancestry must remain stable
while running; restart after reparenting or renaming. The region is available even when
inference is inactive, so requiring that output does not activate inference. ROI,
explicit/default configuration and source-basis changes invalidate this address
and its declared downstream consumers. Negotiated audio does not publish it.
Discovery events retain `element-name` for existing control clients and carry
`element-path` as the collision-free key for upstream output inventories.

A local ROI change seeds only image stages beginning at `InferenceController`,
not independent Ops before the first controller. Source-basis changes (negotiated
video interpretation, `STREAM_START`, or `FLUSH_STOP`) seed all Ops, including
pre-controller publishers. Source-basis scope takes precedence when both causes
are pending at a buffer boundary. Incoming invalidation events seed only their
typed dependencies; controller dependencies propagate forward through their stage.

In the video path, each affected Op also receives an invocation notification, including consumers
with no declared outputs. The scheduler retains it until that Op's next successful
`process` call, independently of later failures or skipped work. Python exposes
this as read-only `context.inputs_invalidated`; scripts clear their own dependent
state before reuse. Backend feedback reset acknowledgement remains separate.
Audio callbacks snapshot bindings without this input-change notification guarantee;
stateful scripts must compare copied `context.input_producers` mappings between calls.

A tracker resets its entire history/session when an affected `BoxDetections`
address matches `input-producers`, or an `ObjectEmbeddings` address matches
`embedding-producer-id`. The latter applies even with `use-embeddings=false`,
because retained active/dormant history may contain embeddings. Reset clears
predictions, traces and diagnostics and adds the tracker's own `ObjectTracks`
and `TrackTraces` addresses to the event. An effective startup or runtime filter
also adds `FilteredDetections` at `<infer-id>/<element-name>/input`; an explicit
runtime disable overrides the startup filter.

Standard filters attach a `filter-inputs` list of typed source addresses to their
`FilteredDetections` invalidation event. This list describes the bindings and
effective policy snapshotted for the following buffer, including local Op edges.
An empty list explicitly declares a disabled or unbound filter scope; absence means unknown.
Receivers retire the previous association on each declaration and invalidate both
old and new affected input scopes. A live rebind from A to B must not leave a
permanent dependency on A. Cascade controllers consume these dependencies too,
without invalidating independent readers of the original, unfiltered boxes.

Element-wide discovery inventories are not authoritative per-filter dependencies.
Custom filters without declarations are resolved from identifiable records. Unknown
invalidations are deferred only when relevant processing/history predates the event;
a startup event must not reset tracks created later on their first ordinary exclusion.
Resolution and expanded output publication precede processing/forwarding the affected
buffer. `opkinfer` queues expansion until that boundary so filter declarations and
executed policy use the same snapshot, including inactive/cadence-skipped buffers.
Filter dependency state is bounded by the shared 4096-address budget; exceeding it
fails closed rather than evicting unresolved work.

Unrelated trackers only forward the original event.
GstPad owns sticky-event retention and retries before forwarding a buffer; a
successful event push means acceptance for retention, not downstream delivery.
The actual buffer push distinguishes deep `GST_FLOW_FLUSHING` from permanent
`GST_FLOW_ERROR`, even when a stock forwarding element separates the producer
from the flushing pad. No post-change buffer passes the undelivered barrier.
Each source pad assigns addresses to bounded sticky-multi names
`opk-results-invalidated.slot.0` through `.4095`. The `outputs` list contains exactly
one typed address; producer IDs are values and never interned structure names.
Publishers traverse sticky events once to recover and validate their pad-local
mapping. Receivers that expand an event reassign slots on their own source pad:
an upstream slot number is never a downstream address. Colliding/malformed slots
and budget exhaustion fail before publication, without eviction. Restart/deactivate
the pad to retire slots. Names are reused across pad and producer lifetimes.
Independent deltas cannot replace each other before a buffer. GstPad's per-entry
received state avoids replaying delivered addresses on unrelated changes; repeated
changes to one address may coalesce while no buffer has passed the earlier barrier.
No application retry counter or timeout converts rejection into success. With an
asynchronous queue, a permanent failed source push pauses the queue; its error
propagates on the next upstream push, rather than becoming an endless flush retry.

## Migration and compatibility

Removing `LayerInfo.content_type` is a schema-set-wide breaking change. It remains
within the coordinated SDK 1.0 migration; producers and consumers must be rebuilt
together. Root IDs remain stable.

Model and OpChain configuration readers advance to major version 2 because removed
fields and input declaration contracts are incompatible. Checked-in descriptors and
examples migrate together. Pipeline presets retain their format major and increment
their patch when their element configuration changes. No legacy routing aliases or
semantic-role fallback are retained.

## Verification — EXPKITS-1569, 2026-11-12

This layer is based on adoption-verification commit `924b7fcf`, above PR #271.
Its checks cover the field removal and explicit connections, independently of
the earlier stack's verification record:

- Container build and Meson regression suite: **102 targets passed**.
- SDK source-snapshot check and SDK tooling suite: **135 tests passed**.
- Plumber FrameResults regressions: **47 tests passed**.
- Real Chrome overlay regressions: **8 tests passed**, including saved settings,
  mask pixels and OCR selection.
- Real RetinaFace/gaze models: all four detector-resolution/backbone combinations,
  blank input, and live switching/reactivation passed. The shared-pipeline test
  changes concrete input bindings alongside model activation.
- New regressions cover same-type producer isolation, unconnected inputs, stale
  crop clearing, forward/incompatible local references, duplicate addresses,
  invalid live updates, immutable Python connection snapshots, WebSocket
  control, UI ambiguity and v2-to-v3 overlay migration.
- `scripts/gen-doc.sh` completed, including Doxygen and PlantUML generation.
- Pre-commit checks passed; changed-line clang-tidy reported zero findings.
- Schema assessment against `origin/main` identifies major impact, covered by
  the coordinated `0.1.2` to unreleased `1.0.0` transition. The intermediate
  parent snapshot is not a released compatibility baseline.

The SDK remains the coordinated **unreleased 1.0.0** snapshot. No stable package
publication is part of this change. Full model execution used the ONNX CPU backend;
ExecuTorch/MLWL and physical-camera execution were not exercised by these checks.
