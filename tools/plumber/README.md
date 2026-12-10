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

# OpkComm / Plumber

## Video baseline migration

Regenerate saved video baselines with the upgraded producer before comparing
ROI-aware runs. Video packets now include `InferenceRegion`, even for default
full-frame or inactive inference. Classification/presence results retain explicit
assessed coverage when supplied. Older snapshots lack these observations; strict
payload-key and coverage mismatches are intentional. Do not ignore the new payload
or treat missing coverage as full-frame to make an old baseline pass.
Comparing explicit assessed coverage requires the referenced source frame with a
producer identity and media PTS. Packet-local IDs do not establish cross-run
correspondence; missing source/timing information fails that comparison even
though the self-contained geometry can still be displayed.

## Overview

This system is used to record and compare pipeline metadata output from an Open Perception Kit pipeline.

Current status: `opkcomm` publishes serialized FrameResults packets in a JSON wrapper.
Plumber records that NDJSON unchanged in `save` mode and decodes
`frame_results_packet_b64` with the generated `open_perception_kit` Python SDK in `check` mode.
Plumber imports the installed package normally; the devcontainer installs the
descriptor-selected checked-in Python package in editable mode.

At a high level:

- **OpkComm** is a GStreamer element that publishes one **NDJSON** record per frame.
- **Plumber** is a Python-based test tool that:
  - can **save** the incoming NDJSON as Ground Truth
  - can **check** current FrameResults packet NDJSON against previously saved Ground Truth

OpkComm can publish the stream to a file/FIFO, a WebSocket endpoint, or a raw TCP socket. Plumber currently consumes the file/FIFO mode, while browser applications can consume the WebSocket mode directly.

OpkComm writes one JSON object per message. In file/FIFO and TCP modes each object is newline-delimited; in WebSocket mode each object is sent as one text message.

## Architecture

```text
Open Perception Kit pipeline
   |
   v
OpkComm (GStreamer element)
   |
   +--> file/FIFO mode
   |      |  NDJSON over FIFO
   |      v
   |   private per-run FIFO
   |      |
   |      v
   |   Plumber
   |      |
   |      +--> save mode  -> writes Ground Truth NDJSON
   |      |
   |      \--> check mode -> compares pipeline output to Ground Truth
   |
   +--> WebSocket mode
          |  JSON text messages
          v
       browser or another WebSocket client
   |
   \--> TCP mode
          |  NDJSON over TCP
          v
       TCP client
```

## Components

### OpkComm

OpkComm is responsible for publishing serialized FrameResults from the pipeline.

Relevant properties:

- `method`
  - publishing method
  - supported values: `file`, `websocket`, `tcp`
  - default: `file`
- `file-name`
  - output target path used when `method=file`
  - can be a normal file path, an existing FIFO path, or `-` for stdout
  - Plumber creates a private per-run FIFO unless `--fifo` selects another path
- `ws-port`
  - TCP port used when `method=websocket`
  - default: `8002`
- `endpoint`
  - WebSocket path used when `method=websocket`
  - must start with `/`
  - default: `/ws`
- `tcp-host`
  - bind host used when `method=tcp`
  - default: `127.0.0.1`
- `tcp-port`
  - listen port used when `method=tcp`
  - default: `7001`

Example GObject properties for Plumber/FIFO use:

- `method=file`
- `file-name=/tmp/opkcomm`

Example GObject properties for browser/WebSocket use:

- `method=websocket`
- `ws-port=8080`
- `endpoint=/ws`

Example GObject properties for raw TCP use:

- `method=tcp`
- `tcp-host=127.0.0.1`
- `tcp-port=7001`

### Plumber

Plumber is the regression / validation tool.

It starts a pipeline with `opk-menu`, reads the generated NDJSON stream from the FIFO, and either:

- stores it as Ground Truth
- or compares decoded FrameResults packets to an existing Ground Truth file

## Data Format

OpkComm writes serialized FrameResults packets inside JSON wrapper objects:

- file/FIFO mode writes **NDJSON**: one complete JSON object per line
- WebSocket mode sends one complete JSON object per text message
- TCP mode writes **NDJSON**: one complete JSON object per line
- the object shape is the same in all modes

Current FrameResults wrapper example:

```json
{"frame_counter":0,"frame_results_encoding":"perception-frame-results+base64","frame_results_packet_b64":"..."}
```

The `frame_results_packet_b64` value is a serialized FrameResults packet
encoded as base64. Plumber decodes it with the generated Python SDK and compares normalized
payload snapshots built from generated schema types such as:

Plumber uses the owning endpoint API from `open_perception_kit.packet`; the mutually
exclusive `open_perception_kit.guest` API is reserved for scripts attached to a live
C++ envelope. It requires a matching producer SDK name and a compatible SDK
major version. The schema digest is diagnostic, not an acceptance gate. Legacy
packets without compatible producer metadata are rejected before comparison.

```text
FrameContextT
AudioWindowsT
BoxDetectionsT
ClassificationsT
CameraContactsT
PersonPresencesT
GazeMeasurementsT
SegmentationMasksT
SemanticSegmentationMasksT
InstanceSegmentationMasksT
ObjectEmbeddingsT
ObjectTracksT
TrackTracesT
```

`PerformanceMeasurementsT` is ignored by comparison because it is diagnostic runtime
measurements rather than stable model output.

`FrameIdentityT` is singleton transport metadata, not an observation layer. The
normalized snapshot exposes its exact uint64 `frame_id` as a Python integer, or
`None` when the root is absent in a legacy packet. Zero is valid. The packet ID
overrides the compatibility `frame_counter`; without a root, only that legacy
counter retains the wrapper value. Duplicate identity roots or a root without
an ID fail comparison. Frame IDs do not participate in semantic comparison
between runs.

Mask comparison is enabled for all mask families. It requires explicit encoding,
exact byte length, image space and family-specific semantics; malformed masks
fail even when both sides contain the same malformed data. Derivation parents
and visualization settings do not determine meaning or placement. Opacity uses
mean absolute error / 255, class maps use unequal-sample fraction, and instance
membership uses IoU distance, each with tolerance 0.1. Regions and optional
instance boxes must correspond at geometry tolerance 0.01; label sets, class IDs,
opacity meanings and optional void values must agree. Nearest sampling supports
different grid resolutions without interpolating category IDs. Multiple frame
bases in a single mask source group fail as ambiguous.

Categorical classifications compare top-1 `(labelSet, classId)` identity, not
display wording. A class ID without a label set cannot establish a match.
Class IDs are optional; zero is valid and absence is preserved as `None`.
The declared classification kind selects category identity or literal recognized
text; missing fields never select a different kind. Contact and presence compare
their explicit semantic decisions, not raw model indices or uncalibrated scores.
All three families resolve `subjectId` independently of derivation parents and
compare the corresponding subject source and geometry. Classifications can also
reference an `AudioWindows` observation in the same packet: compare its logical
source, segment, rate, sample bounds, optional PTS and discontinuity, not its
packet-local object ID or run-local session token. Multiple sessions per logical
source and duplicate window addresses within one producer group are ambiguous.
Missing, duplicate or
invalid references fail comparison; swapping outcomes between subjects fails.
Payload and subject grouping includes producer component and instance identity.
Whole-frame results require one addressable video frame per source group;
ambiguous multi-frame groups fail rather than guessing correspondence from local
IDs, ordering, or dimensions.
Unavailable results and invalid supplied confidence do not count as matches.

Gaze comparisons use optional finite degree-angle pairs and explicit `subjectId`
references to unique box/track observations with valid image space. They compare
the associated subject geometry and the shortest per-axis angular differences
modulo 360. The angular distance is `max(yaw_difference, pitch_difference) / 180`
with the existing `0.01` tolerance. Thus -180 and 179 degrees are one degree apart;
swapping angle results between subjects is not a match. Missing, ambiguous or
invalid subjects and unavailable angles fail comparison rather than being
replaced with derivation parents or zero measurements.

Box and trace comparisons use their explicit image space, independently of
`ObjectMeta.parent_id`. Normalized and pixel crop coordinates are projected into
source-frame pixels and normalized by each result's own source dimensions.
Missing or invalid spatial descriptions fail comparison rather than falling back
to a parent rectangle. This intentionally corrects the former normalized/crop
comparison behaviour in SDK 1.0.

Detection exclusions are compared per filtering member, source producer and payload type.
Plumber resolves the excluded IDs within each packet and compares which observations
were excluded, using the usual matching rules for those observations. Reordered or
overlapping ID lists have the same effect. A missing or ambiguous observation fails
comparison. An explicit empty exclusion list remains distinguishable from an absent
record. Policy revision numbers are local to the producing run and can differ.

Embeddings require a non-empty declared space ID, matching dimension and cosine
metric, finite nonzero vectors and corresponding explicit subjects. Producer/model
names and vector length alone cannot establish comparability. Parent links are
not subject fallbacks. The existing clipped cosine distance and 0.2 tolerance
remain; zero/non-finite vectors and unknown spaces fail comparison even when
present on both sides. All output observations are retained and compared, including
multiple spaces or producers; no per-object last-writer selection is performed.

Track comparisons validate persistent tracker/session/local identity, explicit
observed/predicted state and sample timing. Current source observations must resolve;
historical prediction sources may be absent. Independent runs have different UUID
sessions: a single session per tracker in each packet supplies an unambiguous
cross-run scope, while local track numbers and tracker IDs must match. Derived
results with track subjects use that same identity rule as well as geometry:
coincident boxes cannot make outcomes belonging to different tracks equivalent.
Observation IDs and session UUIDs may change between runs without changing the
tracked subject. Trace
comparison requires equal lengths and matching ordered samples, not just a shared
prefix. Missing/invalid timing, duplicate identities and contradictory track/trail
associations fail comparison. Display text and diagnostic score formatting are not
used as identity. See [tracking semantics](../../docs/arch/perception.md#tracking-observations-and-timed-history).

Successful empty collections remain present payloads and differ from absent
outputs. Explicit empty classification candidates can match for the same declared
kind, namespace and subject; unavailable or invalid values cannot. Audio comparisons
preserve absent probabilities/decisions and timestamps, including valid zero/false,
and validate window bounds before applying the existing score tolerances.
Audio windows are self-contained within their producer scope. Derivation parents
may refer to earlier buffers; comparison does not require those parent objects
to be present. Producer identity, window bounds, timestamps, decisions and valid
probabilities still participate in matching.

Plumber accounts for every payload entry. Unsupported external protocols and
malformed known entries fail comparison rather than disappearing into a successful
empty result. The generated SDK still preserves opaque bytes for caller-owned
handling; Plumber needs an explicit comparator before claiming a match.

## Plumber Usage

### Command line

```bash
plumber <pipeline> <mode> <file> [options]
```

Plumber uses `OPK_PROJECT_ROOT` as the working directory for `opk-menu` and as
the base of its default executable path. It defaults to `/work`, preserving the
container workflow. For a native checkout, set it to the absolute project path:

```bash
export OPK_PROJECT_ROOT="$(pwd)"
```

### Positional arguments

- `pipeline`
  - pipeline name passed to `opk-menu`
  - example: `onnx`

- `mode`
  - `save`
  - `check`

- `file`
  - in `save` mode: output Ground Truth file
  - in `check` mode: input Ground Truth file

### Options

- `--fifo`
  - path to FIFO used by OpkComm
  - default: a private per-run temporary FIFO

- `--opk-menu`
  - path to the `opk-menu` executable
  - default: `${OPK_PROJECT_ROOT:-/work}/tools/opk-menu`

- `--opk-menu-args`
  - extra arguments passed to `opk-menu`

- `--limit`
  - stop after N messages
  - `0` means unlimited

- `--verbose`
  - print extra debug information

- `--fail-fast`
  - stop at the first mismatch in `check` mode

## Examples

### Save Ground Truth

```bash
plumber onnx save gt.ndjson --fifo /tmp/opkcomm --limit 100
```

This will:

- start `opk-menu onnx`
- read NDJSON from `/tmp/opkcomm`
- save 100 messages into `gt.ndjson`

### Check Against Ground Truth

```bash
plumber onnx check gt.ndjson --fifo /tmp/opkcomm --fail-fast
```

This will:

- start `opk-menu onnx`
- read NDJSON from `/tmp/opkcomm`
- decode the incoming FrameResults packets with `open_perception_kit`
- compare the decoded payloads with `gt.ndjson`

## OpkComm Configuration Examples

For Plumber/FIFO workflows, configure OpkComm with a FIFO path:

```text
opkcomm method=file file-name=/tmp/opkcomm
```

For browser or other live WebSocket clients, configure OpkComm with a port and endpoint:

```text
opkcomm method=websocket ws-port=8080 endpoint=/ws
```

The resulting WebSocket URL is `ws://<host>:<ws-port><endpoint>`, for example `ws://127.0.0.1:8080/ws`.

For raw TCP clients, configure OpkComm with a bind host and port:

```text
opkcomm method=tcp tcp-host=127.0.0.1 tcp-port=7001
```

TCP clients receive newline-delimited JSON from the configured host and port.

## Typical Workflow

### 1. Record Ground Truth

Run Plumber in `save` mode on a known-good pipeline output.

### 2. Run Validation

Run Plumber in `check` mode and compare a new pipeline run against the saved Ground Truth.

This allows regression testing of pipeline output across code changes.

## Comparison Model

Plumber does not compare raw FlatBuffers bytes directly. It:

1. validates the NDJSON wrapper
2. base64-decodes `frame_results_packet_b64`
3. constructs a `FrameResults` object through the generated `open_perception_kit` SDK
4. requires the expected producer SDK name and a matching major version;
   schema-set SHA-256 is retained for diagnostics rather than used as a gate
5. normalizes generated payload objects into payload snapshots
6. matches payload snapshots by generated payload type and stable `LayerInfo`
   fields
7. compares payload items with type-specific distance functions

External opaque payloads are outside the current comparison model because their byte
protocol is owned by the producer and not interpreted by the Open Perception Kit schema set.
Their presence therefore produces an unsupported-payload comparison failure.

The internal comparison vocabulary follows FrameResults terms:

- frame results
- payload
- payload type
- payload key
- payload snapshot
- item
- object index

Schema-specific names are kept when they are real generated concepts, such as
`BoxDetectionT`, `ClassificationT`, `GazeMeasurementT`, `ObjectTrackT`, and
`TrackTraceT`.

## Notes

- FIFO output is used for communication between OpkComm and Plumber.
- WebSocket output is useful for browser frontends and live monitoring tools.
- TCP output is useful for clients that consume raw newline-delimited metadata without WebSocket framing.
- Ground Truth is stored as NDJSON.
- NDJSON is used by Plumber because it is simple, stream-friendly, and easy to process line by line.
