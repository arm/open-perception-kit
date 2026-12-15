---
sidebar_position: 4
sidebar_label: opksink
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


# opksink

`opksink` is a `GstBin` that packages media encoding, WebRTC delivery, HTTP
serving, and control channels into one GStreamer element. It is primarily used to
make containerized or headless pipelines visible and controllable from a browser.

The served webpage also has a microphone button that negotiates a separate
audio connection to [opksrc](opksrc.md). Microphone reception and its signaling
server belong to that source element; HTTP hosting remains in `opksink`.
The control WebSocket's `pipeline_state.microphone` flag reports whether an
`opksrc` exists in the pipeline, including nested bins. The microphone button
stays hidden until that flag is true. Losing the control connection or receiving
a false flag hides the button and stops any microphone capture.

## Element Contract

- Base class: `GstBin`
- Video sink pad: `videosink`, always present, accepting
  `video/x-raw, format={BGRA,RGB,I420,NV12,YUY2}`
- Audio sink pad: `audiosink`, request pad
- Output: WebRTC transport rather than a normal downstream pad
- Video encoding: VP8
- Audio encoding: Opus, with silence fallback when no real audio is connected

The element internally builds and owns the media sub-pipeline needed for browser
streaming.

## Media Paths

The video path converts raw video, queues it, encodes VP8, synchronizes timing,
and feeds a tee. One branch goes to WebRTC; another drain branch prevents stalls
when no browser client is connected.

Experimental QoS feedback is available through `qos-enabled=true` and is disabled
by default. When enabled, the drain `fakesink` uses its normal clocked QoS behavior
to provide feedback without a WebRTC client. Set `qos-enabled=true` on the active
`opkinfer` to enable its experimental inference-skipping policy.

The same sink setting enables throughput sampling for [adaptive inference](opkinfer.md#adaptive-video-inference).
While the sink is PLAYING with QoS enabled, a dedicated thread publishes completed
one-second windows on the monotonic clock. `opksink` counts raw video buffers and
buffer-list entries before conversion, queueing, or encoding. A buffer observed at
a window boundary belongs to the new window. The thread sends counts and window
timestamps upstream, including zero counts before the first buffer and during
inference stalls. Samples that reach two seconds of age after the window ends are
discarded.

Stream start, caps, and segment changes discard pending counts and start a fresh
window. Publication is suspended during a flush, while paused, and while QoS is
disabled. Video EOS also stops sampling and discards pending windows. Sampling
can resume on the next video stream-start or when a flush ends after a seek.
Resuming starts a fresh one-second window.

Setting `qos-enabled=false` on `opksink` stops new FPS windows and discards
pending samples. An `opk-video-input-fps` event already selected for upstream
dispatch can still reach `opkinfer` and change `current-inference-n` after the
sink setter returns. To stop automatic cadence adjustments immediately, set
`adaptive-enabled=false` on `opkinfer` before disabling sink QoS. Disabling
adaptation sets `current-inference-n` to 1.

The audio path always has a silence source available. If the `audiosink` request
pad is used, an input selector switches from silence to real audio. A drain branch
serves the same non-blocking role as the video path.

## WebRTC, HTTP, And Control

`opksink` embeds several non-GStreamer services:

- a WebRTC WebSocket server for signaling
- a control WebSocket for runtime commands and status reports
- a runtime log WebSocket for log replay and live delivery
- an HTTP server for static browser content
- a model registry exposed through the control channel

Malformed control JSON, duplicate keys, excessive nesting, and invalid or unknown
message types receive a bounded, sender-only `control_error` with `code` and
`error` text. The connection stays open and subsequent commands remain usable
within the transport and delivery limits below. Invalid legacy `model_toggle`
names remain ignored. Invalid WebRTC message fields remove only the affected session.
Browser diagnostics insert message text as DOM text, preserving HTML-like input literally.

The WebUI **Debug log** can show native logger records and WebRTC
diagnostics. Subscribers receive records from the entire OPK process that pass
the configured log level. The logger also dispatches records to its configured
output targets.

The browser uses timestamp, source, severity, message, and available stage
identity for each row. The Info, Warning, Error, Notice, and Debug buttons exclude
matching entries from both sources until pressed again. All severity and source
buttons start enabled. Each group keeps its last selected button on until another
option in that group is enabled. Selecting a stage shows only its attributed
rows. WebRTC-only mode suspends the stage filter. The Inference stages menu matches the
effective `infer-id`, which defaults to the element name. It uses the names shown
in the Model Selector and includes stage IDs found in retained rows. All stages
includes unattributed runtime records. Copy reads the visible rows.

The runtime log server listens on TCP port `8005` at `/ws`. Set
`runtime-log-port` in NULL to override it. The browser reads `runtimeLogPort`
from `/opk-config.js` and reconnects independently of the control socket.
It sends `{"type":"subscribe_runtime_logs"}` each time the log socket opens.
The server sends `runtime_logs` batches with a `reset` flag and a
`records` array containing `sequence` (a process-local integer encoded as a
decimal string), `timestampMs` (Unix milliseconds),
`severity`, `message`, and an optional `stageId`. The server exposes a record's
stage ID to clients of the stage's own pipeline. Only the first batch after each
subscription sets `reset: true` and starts replay from the oldest retained
record. The batch that reaches the boundary captured at the first read sets
`replayComplete: true`. An empty replay sets both flags on the same batch.
Later batches continue in order while the subscriber's cursor is retained.
The browser displays the first replay as it arrives. On reconnect, it keeps
the current rows until the replacement replay completes, then swaps the
runtime rows in one update and restores the reading position. WebRTC rows
stay in place.

If the cursor is overwritten in the 1,024-record ring, the next batch delivers
the newest 64 records in order with `reset: false` and a positive integer
`droppedRecords`. The count covers every record skipped between the subscriber's
cursor and the first record delivered, including retained records bypassed to
catch up. The field is omitted on batches without a gap. The catch-up batch
also completes replay if it passes the captured boundary. A batch rejected by
the send queue or a send error leaves the cursor at the last accepted position.

On an overrun, the browser inserts one warning row before the delivered records.
The warning counts toward the runtime row limit. Earlier runtime rows remain
until normal eviction. The browser applies the current filters to new records,
the overrun warning, and replayed rows.

Playback commands use `{"type":"change_pipeline_state","state":"PLAYING"}` with
`PLAYING`, `PAUSED`, or `READY`. Commands run on one FIFO worker outside the
WebSocket thread. Reports include the whole pipeline's actual `state`, `pending`
state, command `busy` status and `error`. The browser disables playback controls
while disconnected or changing state and does not replay disconnected writes.
READY releases inference state while retaining the servers; NULL closes them.

The Runtime queries `opk-pipeline-control-available` before treating a GStreamer
error as terminal. An available controller lets it stop to READY, notify the
sink with `opk-pipeline-control-error`, and keep watching the bus for a user retry.
These errors are shown in the browser; terminal errors retain the Runtime error
callback. Other GStreamer applications retain ownership of their bus error policy.

`opkinfer` emits `opk-model-register` events, and `opksink` records the model
state and declared required/provided content types for browser-side visibility.
These are out-of-band downstream events so model toggles and input selections
can report their new state while video is paused.

ModelManager owns ordered model groups and one record for each model. It discovers
the initial linked graph once, before the first server startup. Contiguous
opkinfer stages have fixed neighbouring pads in the same bin; other stages
remain visible with editing disabled. Empty groups retain their boundary pads.
Only one opksink is allowed per pipeline, including nested bins; startup rejects
additional instances before starting their servers.

Runtime registrations update each record's metadata and ModelInterface, including
required inputs, provided outputs and upstream input providers. Configured models
remain present while the pipeline is stopped. Registrations from other inference
elements use the same record structure in non-editable groups.

Read-only snapshots pin element references and retain the matching configuration
ID. Model getters read activation, OpChain paths and selected input bindings from
the elements. The control boundary serializes those snapshots; the manager does
not retain JSON reports or a separate registry.

`refresh_available_opchains` rebuilds the selectable model list from
`config/models/**/opchain.json` below `OPK_PROJECT_ROOT` (the working directory
when unset). Each refresh rereads every candidate; removed or invalid files
disappear. Reusable chains in `config/opchains` are not offered.
Candidates must pass the existing descriptor readers and have every referenced
inference model file present. Add and Replace revalidate the selected file.
Backend availability and execution are checked on start.
No upload, download or file write is performed.

The browser first sends `model_edit_session` with `active: true` in stable READY.
The server grants ownership to that control WebSocket or replies with an error
if another connection owns it. The browser enters edit mode only after the grant.
`active: false` releases ownership on Save or Discard; disconnect and server shutdown
also release it. The `model_editor.editing` report indicates an occupied editor.
Only the owner can submit model edits. Playback, model toggles and input changes
are rejected during editing, and rejected requests are reported only to their sender.

`model_edit` requests carry `action` (`add`, `replace`, `remove`, `move`), `modelGroup`
and the current `configurationId` from `model_editor`. Existing stages use their `name`
(the reported `element_name` identifier); Add/Replace use a `path` from `model_editor.availableOpChains`,
and Move uses a zero-based `position` within its model group. Add optionally accepts
a zero-based `position` from zero through the group size; omitting it appends the
model. The serialized worker holds pipeline state locks,
requires stable READY and rejects stale configuration IDs before mutation. Reports contain
the resulting model list and model group connectivity. Link errors leave the attempted
configuration available for correction; there is no rollback. These session edits
do not modify the pipeline preset. Reordering and replacement preserve element
identity and activation. Every Replace rereads the descriptor and clears that
stage's input bindings, including selection of the same path. The next start
builds a fresh runtime. Reordering and other stages' bindings are untouched.
Add creates a fresh stage.

Model identifiers are URI-escaped pipeline-relative element paths, for example
`left/infer` and `right/infer`. Ordinary top-level names are unchanged. Reports,
model edits, toggles and input-binding commands preserve these opaque identifiers;
they do not select by a shared display name or inference alias. Toggle/input lookup
also accepts a legacy bare element name only when it resolves uniquely, and fails
closed on an unstable topology. Resolved prompt reports use the same qualified model
identifier for the card join; existing prompt-route restrictions still apply.

The browser receives serialized FrameResults records on the metadata WebSocket.
Its committed `opk-web.js` bundle contains the generated TypeScript Open Perception Kit
SDK and FlatBuffers runtime. The client requires the
`perception-frame-results+base64` encoding marker, accepts exact or same-major
compatible producer identity, and maps typed payloads into the existing OSD, inference-output, and
performance views. Browser overlays use per-frame metadata from the signaling
WebSocket, matched to `requestVideoFrameCallback`'s RTP timestamp. During brief
metadata gaps, overlays may retain the last matched results; see
[overlay timing](../../../development/web/README.md#overlay-timing) for expiry,
clearing and alignment tradeoffs. Late metadata applies only while its matching
frame is still displayed.
Browsers without this callback or its RTP timestamp display video without overlays.

Authored modules live under `development/web/src`; deployable files live under
`development/web/content`. Regenerate, verify, and test the committed bundle
with `./scripts/opksink-web.sh generate`, `check`, and `test` respectively.

### Model prompt controls

Each control connection receives a `prompt_capabilities` message with a
server-assigned `session_id` and its target inventory. Subsequent model reports
carry refreshed `prompt_targets`. The UI joins a target's `destination_element`
to the model card's `element_name`. Its `infer_id` identifies the result
producer, including an explicitly configured inference ID. The inference Op
instance and image source identify the destination in the request envelope. The
`prompt-capabilities` action on a loaded `opkinfer` takes those two strings
and returns the bound consumers' supported formats, versions and semantic
limits as a JSON array. An unavailable runtime or unknown destination returns
an empty array. Native callers own the returned string and release it with
`g_free()`.

The server advertises the intersection with the ingress's enabled codecs and
limits. It verifies the display route so a box or snapshot refers to the image
shown on that card. Each version 1 `prompt_command` carries a client-generated
`command_id`, the current `session_id`, the ingress `target`, the opaque
`target_binding` from discovery, and the requested `command`. The server verifies the binding at dispatch so a
delayed submit cannot reach a replacement with the same name. Box and text
submits carry the generated FlatBuffers bytes in `payload_b64`. A visual submit
uses a binary frame containing a four-byte little-endian JSON header length,
the UTF-8 command header and the VPRM bytes. A cancel identifies the exact
active `request_id` and `revision` using decimal strings.

Disconnect ends the session on the ingress elements it used. When a previously
owned binding disappears or changes, the server ends the old prompt session
and sends fresh `prompt_capabilities` on the same control connection. This
preserves the browser's pipeline-edit session. A READY/PLAYING cycle with the
same bindings preserves the prompt session.

The server correlates an ingress bus acknowledgement by message source and the
sequence number of its GStreamer command event. The `prompt_ack` sent to the
browser echoes `command_id` and uses `basis=bus` for a matched acknowledgement
or `basis=event-return` when only the event return value is available.
An accepted command updates the submitting card.
A later FrameResults association identifies the revision observed during
inference. It may refer to an older buffer even after a replacement or clear.
For runnable examples see [MobileSAM box prompts](../../public/how-to/box-prompts.md)
and [YOLO-E text and visual prompts](../../public/how-to/query-prompts.md).
Enabling **Edit ROIs** suspends live-video prompt drawing so the gestures cannot
overlap. It does not cancel accepted prompts; numeric prompt controls and visual
reference editing retain their existing behavior. Turn off **Edit ROIs** to restore
live drawing; collapsing a stage's ROI coordinate panel does not restore it.

### Browser Metadata Configuration

The browser loads `metadataPort` and `metadataEndpoint` from `/opk-config.js` to
connect to the metadata WebSocket on the page's host. The `opksink`
`metadata-port` property selects how that configuration is resolved:

- `0` (the default) discovers `opkcomm` elements in WebSocket mode within the
  containing pipeline, including nested bins. Discovery reads their public
  `method`, `ws-port`, and `endpoint` properties.
- With exactly one WebSocket `opkcomm`, the browser uses that element's
  `ws-port` and `endpoint`.
- With no WebSocket `opkcomm`, the browser uses port `8002` and endpoint `/ws`.
- With multiple WebSocket `opkcomm` elements, startup fails until an explicit
  `metadata-port` selects the intended server. The selected publisher must serve
  `/ws`; setting `metadata-port` alone cannot select a custom endpoint.
- An explicit value from `1` to `65535` always takes precedence, including an
  explicit `8002`. It uses endpoint `/ws` and skips discovery.

Resolution happens on each `NULL` to `READY` transition before any `opksink`
server starts. Change ports while the pipeline is in `NULL`, restart it, and
reload the browser page to load the new configuration. Pausing and resuming
does not retarget the browser. `ws-port=0` is not supported by `opkcomm` or
`opksink`; only `metadata-port=0` requests automatic discovery.

## Pipeline input control

The standalone `pipeline_input` helpers define the executable request/result
contract in `schemas/control/v1/pipeline-input.schema.json`. The existing control
WebSocket admits these requests to the same FIFO worker as playback and model
edits. Legacy valid commands retain their semantics, subject to the shared
queue limits below. No additional ingress server or FrameResults publisher is used.
The schema is embedded at build time and compiled/validated once, without file
or remote-reference access at runtime. This is control protocol version `1.0.0`,
not a configuration descriptor version or a FrameResults SDK payload.

A request has `type: "pipeline_input"`, `version: "1.0.0"`, `requestId`,
`operation` (`get`/`set`), `configurationId`, and
`target: {elementPath: ["bin", "infer"], port: "roi"}`. The path consists of
name segments relative to the owning pipeline, excluding its root. The
configuration ID is the existing ModelManager unsigned 64-bit revision number.
Request IDs correlate operations; they do not provide exactly-once execution.
GET forbids `value` and `expectedSource`. SET requires `value` (ROI object or
JSON null); pixel SET requires positive uint32 `expectedSource.width`/`height`.
Normalized SET may supply the same guard. Null resets may carry a well-typed
guard but do not depend on it. Media validation belongs exclusively to
[opkinfer's native action](opkinfer.md#native-input-action).

Requests are limited to 8192 bytes and 32 container nesting levels. Raw duplicate
keys are rejected per object before reaching the DOM decoder; depth/syntax
errors stop parsing. This validation runs before type dispatch on the original
text message, including legacy messages; duplicate `type` keys cannot redirect a
request into a legacy handler. The legacy text transport limit remains 1 MiB.
Prompt text commands retain their smaller prompt-specific bound; binary visual
prompt packets bypass the ROI JSON parser and retain their larger bounded
transport limit and separate prompt worker.
Request IDs and path segments are nonempty strings of at
most 128 characters without control characters; paths contain at most 16 segments.
Unknown fields, ports, types, and versions are rejected. The compact ROI passed
to the native action is limited to 4096 bytes. Parsing failures return typed
code/message errors, not an unvalidated correlation target or raw input text.
Malformed pipeline-input envelopes therefore receive the existing uncorrelated
`{"type":"control_error","code":"...","error":"..."}` shape. They do not
receive invented request IDs or targets. Once the entire request is validated,
admission and execution failures use the correlated result shape below.

`pipeline_input_result` echoes version, request ID, operation, configuration ID
and target. A `snapshot` (GET) or `accepted` (SET) carries canonical `value`,
`source: {available: false}` or `{available: true, width, height}`, and
`outputIdentity: {producerId, inferId}`. `rejected` carries `error: {code, message}`
instead. Target identity is not IREG output identity. Acceptance is configuration
readback, not evidence that any frame applied or executed the selection.
`producerId` matches IREG's URI-escaped, slash-separated path below the pipeline,
including enclosing bins; for example, target `["right", "shared"]` has producer
`right/shared`. `inferId` is the effective inference ID, independent of that path.

Results are sent only to the requesting connection. The worker resolves the
current ModelManager snapshot at execution, rechecks `configurationId`, and
matches the complete, case-sensitive path against exactly one pinned configured
element. It does not search by the first local name or model group, and cannot
address a foreign pipeline, detached element, or registration-only record.
Target resolution and native action execution are serialized with graph edits
and use nonblocking state-lock acquisition against stop/restart. Errors include
`stale-configuration`, `target-unavailable`, `ambiguous-target`, `pipeline-busy`,
`editing`, and the native action errors. Both GET and SET are rejected during an
edit session, including requests from its owner, until Save/Discard releases it.

Every model row has an additive `inputPorts` array. The ROI entry reports:

- `port: "roi"`, `supported`, and a `reason` when unsupported;
- for a configured target, `target` and the snapshot's `configurationId`;
- when supported, `version`, current canonical `value`, `source`, and
  `outputIdentity`, read through the native GET action rather than a second cache.

The same snapshot revision appears in `model_editor.configurationId`.
Configured stages remain addressable even in non-editable groups. A missing
element reports `supported: false, reason: "element-unavailable"`, without a
fabricated target. Port support is distinct from `source.available`: an
unnegotiated or audio source has no usable video dimensions even though GET and
null reset are supported. Nested bins may have duplicate local names but distinct
control paths. Their IREG producer names are not rewritten; clients must not
mistake a unique control path for unambiguous frame metadata.

### Admission, backpressure and shutdown

The playback/model/ROI worker admits ordinary commands only while fewer than 64
commands are outstanding globally, including the executing command and queued
release barriers. Each connection may have at most 8
outstanding pipeline-input requests. Overflow is rejected with `busy` before
allocating a queue job. Completion, exceptions, disconnect-discard and shutdown
release admission counts and pinned owner references. Each server generation
owns its counters; retired jobs cannot execute against or decrement a new one.
GLib enqueue failure returns `enqueue-failed`, increments `enqueueFailures`,
discards queued work, and disables admission until a service restart rather than
retaining an unserviceable queue. The worker is created eagerly at startup.
Filter commands and model-edit acquisition retain their original command type in
admission and execution error replies, allowing their dialogs to recover. These
sender-only errors do not overwrite another client's shared pipeline error state.
Model-edit release is admitted as a FIFO barrier even when ordinary admission is
full. It runs after earlier admitted commands, including acquisition and graph
edits, but skips the pipeline state lock because it only clears session bookkeeping.
Repeated releases coalesce until another ordinary command is admitted on that
socket; rejected commands do not reset coalescing. A non-owner with no pending
work needs no release job, and every executing release rechecks ownership.
These rules bound total outstanding jobs to 129, including the executing job:
64 ordinary-budget jobs plus at most one extra release per pending session and
the current owner. `pendingCommands` includes these barriers. Missing or nonboolean
`active` values receive a typed `model_edit_session` error with `active: false`.

The additive `control` report contains `pipelineInputVersion`, `connectedClients`,
`pendingCommands`, `enqueueFailures`, and `backpressureCloses` for the current
server generation. `pipeline_state.busy` continues to reflect outstanding work.
Periodic authoritative snapshots expose successful input changes to all clients;
input rejections do not overwrite the pipeline's shared error status.

The outbound transport queue starts with a 1 MiB per-client byte budget. If an
authoritative inventory exceeds that size, the budget grows to 1 MiB plus the
largest serialized inventory sent during that connection. This
allows a complete initial inventory larger than 1 MiB without changing its wire
format or discarding models. Only server-owned inventory reports can enlarge the
budget; replies cannot. Reply messages waiting for the I/O thread retain their
separate 1 MiB budget. Connections with oversized inventories coalesce reports
into one latest pending snapshot, retried by the report timer when transport
space is available. Thus a burst of state changes cannot queue repeated large
catalogs. Ordinary small-inventory connections retain FIFO report delivery.
Buffered-amount checks run on the I/O thread, not on the command worker.
A client whose reply traffic exceeds either byte budget is
closed, with a one-second close-handshake deadline; shutdown does not wait for
that client to consume queued data. No I/O locks are held while joining threads.
Prompt notifications retain their own bounded admission and delivery policy.
The two queue budgets are separate, and the transport can also own an active
write. This bounds queued growth relative to the configured inventory, rather
than promising a fixed 1 MiB total process-memory ceiling.

A disconnect may discard a queued request or lose the reply to a completed SET.
The latter has an unknown outcome for the client: the server does not roll back
accepted configuration. Reconnect and query fresh state; do not automatically
replay writes. Request IDs provide neither durable delivery nor deduplication.

## Lifecycle

Initialization constructs the media chains. Each `NULL` to `READY` transition
starts WebRTC, HTTP, control, then runtime logs using the configured properties.
`READY` to `NULL` stops the listeners in reverse order, closing connections and releasing ports.
Both run before the parent state change. Set new ports while in `NULL`, then
restart the same element to apply them. The services
remain available while paused; restarting from `NULL` requires the application.

The server objects and pipeline state reporter are retained across restarts.
Pending play/pause commands from a stopped control server are discarded. If a
service or the `NULL` to `READY` transition fails, partially started services are
stopped so startup can be retried. Disposal also stops the services, releases
request pads, clears selector references, and frees private state.

Teardown order is important because request pads, selector active pads, and server
threads can otherwise retain references longer than expected.

## Properties

In the table, **Live** permits
writes in NULL, READY, PAUSED and PLAYING; **NULL/READY** and **NULL** restrict
writes to those states. Read-only entries cannot be set.

| Property | Purpose | Default | Accepted values / Example | Changeable in |
| --- | --- | --- | --- | --- |
| `host` | HTTP server bind address. | `0.0.0.0` | Address; e.g. `127.0.0.1` for local HTTP access. | NULL |
| `http-port` | HTTP server port. | `9999` | Integer, 1–65535; e.g. `9090`. | NULL |
| `ws-port` | WebRTC signaling WebSocket port. | `8000` | Integer, 1–65535; e.g. `9000`. | NULL |
| `ctrl-port` | Control WebSocket port. | `8001` | Integer, 1–65535; e.g. `9001`. | NULL |
| `runtime-log-port` | Runtime log WebSocket port. | `8005` | Integer, 1–65535; e.g. `9005`. | NULL |
| `metadata-port` | Browser metadata WebSocket port override. | `0` (discover) | Unsigned integer, 0–65535; e.g. `9002`. `0` enables [automatic discovery](#browser-metadata-configuration). | NULL |
| `static-files` | Static content directory served over HTTP. | Resolved path; see below | Directory path; e.g. `development/web/content`. | NULL |
| `webrtc-stun-server` | STUN URI passed to new WebRTC sessions. | Resolved URI; see below | URI; e.g. `stun://stun.example.com:3478`. | NULL |
| `webrtc-turn-server` | TURN URI advertised to browsers. | Resolved URI or empty; see below | URI; e.g. `turn://user:password@turn.example.com:3478`. | NULL |
| `qos-enabled` | Enable drain lateness feedback and raw video input throughput samples. | `false` | `true`, `false` | Live |

An unset `static-files` property resolves to
`<plugin-directory>/../../web/content` for development and archive layouts, or
`/usr/share/opk/web` for the Debian multiarch layout. An explicit property value
overrides the default. Element setup reports an error when the selected web root
cannot be served.

STUN defaults to nonempty `OPK_WEBRTC_STUN_SERVER`, otherwise
`stun://<WEBRTC_HOST_IP>:<port>` when that host is set, otherwise
`stun://stun.l.google.com:19302`. TURN defaults to nonempty
`OPK_WEBRTC_TURN_SERVER`, otherwise a URI built from `WEBRTC_HOST_IP`,
`OPK_WEBRTC_TURN_USERNAME` and `OPK_WEBRTC_TURN_CREDENTIAL` when all are nonempty,
otherwise an empty string. Both host-derived URIs use `OPK_WEBRTC_TURN_PORT`,
which defaults to 3478. Read back the instance to obtain its resolved defaults.

Set network, port, static-file and WebRTC server properties in NULL. Servers
and sessions capture those settings at initialization, so they require an
explicit stop to NULL before replacement. This disconnects clients.
`qos-enabled` remains a live control for the internal drain sink.

See [Configure GStreamer elements](../../public/how-to/configure-elements.md)
for discovery, readback, validation and the explicit restart procedure.

## Architectural Caveat

`opksink` currently combines media delivery, UI hosting, control, model registry,
and runtime status in one element. This is convenient for demos and development,
but it is not the desired long-term application boundary. See
[Known Limitations](../known-limitations.md).
