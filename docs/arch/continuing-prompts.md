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

# Continuing prompt pipeline

A caller submits a box, text categories or visual references. The
request and the target video travel independently until `opkprompt` pairs a
buffer with the active request. That pairing determines which prompt the frame
uses, even if a replacement arrives while the buffer is queued. A result can
therefore identify both the frame it describes and the request that produced it.

## Wire data and identity

| Format | Input root and payload | Coordinate space or ordering |
| --- | --- | --- |
| `BPRM` | `BoxPromptInputs` wraps a `RequestEnvelope` and optional `BoxPromptPayload` containing one `PromptBox`. | Left, top, right and bottom are continuous normalized edges in the upright, unmirrored target frame. The same region applies to successive frames. |
| `TPRM` | `TextPromptInputs` wraps the envelope and optional `TextPromptPayload`. Each `TextPromptGroup` has a caller-supplied `group_id`, description and optional display name. | The encoder uses the description. Group order assigns model slots within this revision. |
| `VPRM` | `VisualPromptInputs` wraps the envelope and optional `VisualPromptPayload`. Each `VisualPromptGroup` carries a group ID, optional display name, `reference_index` and `VisualPromptBox`. | The index selects a `PromptReferenceImage` in the same packet. The box is normalized within that reference. The packet owns its width, height and upright RGB8 pixels (`PromptReferenceEncoding`). |

- **Request identity.** The event carries the controller's `session-id`. Within
  that session a fresh, nonzero 64-bit `request_id` starts at revision 1. Only
  the active request can be revised. Each revision is a complete replacement,
  must strictly increase and must retain its destination. A retired request ID
  cannot be reused in the session. A new session can reuse the number.
- **Destination.** `RequestEnvelope.destination` is a `RequestDestination`.
  Its `inference_instance` selects the backend Op's configured `instanceId`
  and `source_name` selects its image source. Separately, the ingress property
  `destination-element` names the receiving GStreamer element. The stage type
  ID (for example `opk-onnx-ops/inference/Inference`) selects an implementation.
- **Lifetime.** `RequestApplication.UntilReplaced` keeps the revision active.
  Submitting an absent payload accepts a no-prompt revision. Cancel requires
  the exact active session, request and revision and retains session ownership.
  End-session retires that session and releases ownership. All three affect
  future pairings. Invalid submissions leave the active state intact.
- **Result identity.** A `PromptAssociation` (`PRAS`) carries the consumed
  envelope, `session_id`, producing layer and media `parent_id`. Object matches can map result IDs to caller group IDs.

See the [wire schemas](../../schemas/perception/metadata) and [box protocol](../public/how-to/box-prompts.md).

## Components and ownership

The class views use blue for GStreamer elements, purple for prompt-specific
types, green for prompt Ops and grey for existing runtime types. Arrows with
a hollow triangle point upward to the base class or interface.

```mermaid
classDiagram
    direction TB
    class GstOpkPrompt:::gst
    class PromptMembers:::prompt
    class PromptController:::prompt
    class PromptCodec:::prompt
    class BoxPromptCodec:::prompt
    class QueryCodec:::prompt
    class PromptSnapshot:::prompt
    class PromptPayload:::prompt
    class BoxPromptPayload:::prompt
    class TextPromptPayload:::prompt
    class VisualPromptPayload:::prompt
    class PromptInputsMeta:::prompt
    class GstOpkInfer:::gst
    class OpChainContext:::runtime
    GstOpkPrompt *-- PromptMembers
    PromptMembers *-- PromptController
    GstOpkPrompt ..> PromptCodec : decode
    PromptCodec <|-- BoxPromptCodec
    PromptCodec <|-- QueryCodec
    PromptController --> PromptSnapshot : active
    PromptInputsMeta --> PromptSnapshot : pins
    PromptSnapshot --> PromptPayload : owns
    PromptPayload <|-- BoxPromptPayload
    PromptPayload <|-- TextPromptPayload
    PromptPayload <|-- VisualPromptPayload
    GstOpkInfer ..> PromptInputsMeta : consumes
    GstOpkInfer ..> OpChainContext : invokes
    OpChainContext --> PromptSnapshot : per frame
    classDef gst fill:#CFE8FF,stroke:#455466,color:#182432
    classDef prompt fill:#E8DCFA,stroke:#455466,color:#182432
    classDef runtime fill:#EEEEEE,stroke:#455466,color:#182432
```

| Ingress type | Responsibility |
| --- | --- |
| `GstOpkPrompt`, `PromptMembers` | GStreamer transform and its private synchronized state. The element receives commands, acknowledges them on the bus and attaches a snapshot to eligible buffers. Its members own the controller, format selection, destination and negotiated dimensions. |
| `PromptFormat`, `PromptLimits` | Identify a payload by file identifier and schema major/minor, and describe bounds on groups, reference images and descriptions. |
| `PromptCodecCapability`, `PromptCodec` | A registry entry advertises a decoder and its admission limits. The codec decodes bytes and validates the typed snapshot against its destination. `BoxPromptCodec` handles BPRM. The internal `QueryCodec` template binds the TPRM and VPRM handlers. |
| `PromptPayload` and its three implementations | Immutable semantic input with a format and owned-byte count. Native `BoxPromptPayload` owns the decoded box. Native `TextPromptPayload` and `VisualPromptPayload` own byte storage backing their generated read-only views. |
| `PromptSnapshot` | Owns the session, envelope and optional shared payload for one accepted revision. A shared reference pins precisely this revision. |
| `PromptController` | **Holds the active semantic snapshot** for successive buffers. Tracks request/session history and weak references to live snapshots and payload owners for admission. Queued buffers count towards the eight-revision and 64 MiB retention limits. |
| `PromptInputsMeta` | Private buffer metadata that pins the paired snapshot, target element and dimensions. Whole-buffer copies can retain the pairing. The destination consumes the metadata before running its chain. |

See the [ingress](../../development/elements/opkprompt/opkprompt.cpp), [controller](../../development/common/opk/PromptInputs.cpp)
and [buffer metadata](../../development/common/gst/PromptInputsMeta.cpp).

### Shared prompt Ops and adapters

A prompt setup that writes detector inputs derives from `PromptInputOp` and
implements `writeInputs` for the model. Add `PromptPrepareOp` and a `PromptPreparationAdapter`
when computing a value once per revision lets later frames reuse it.

```mermaid
---
config:
  layout: dagre
---
classDiagram
    direction TB
    class Op:::runtime
    class OpInterfacePromptConsumer:::prompt
    <<interface>> OpInterfacePromptConsumer
    class PromptInputOp:::op
    class PromptPrepareOp:::op
    class PromptPreparationAdapter:::prompt
    class PreparedPromptProvider:::prompt
    <<interface>> PreparedPromptProvider
    class PreparedPrompt:::prompt
    Op ..> OpInterfacePromptConsumer : can expose via as()
    Op <|-- PromptInputOp
    Op <|-- PromptPrepareOp
    OpInterfacePromptConsumer <|.. PromptInputOp
    OpInterfacePromptConsumer <|.. PromptPrepareOp
    OpInterfacePromptConsumer <|-- PromptPreparationAdapter
    PromptPrepareOp *-- PromptPreparationAdapter
    PreparedPromptProvider <|.. PromptPrepareOp
    PreparedPromptProvider --> PreparedPrompt : returns
    PreparedPrompt <-- PromptPrepareOp : caches one revision
    classDef prompt fill:#E8DCFA,stroke:#455466,color:#182432
    classDef op fill:#D6EED8,stroke:#455466,color:#182432
    classDef runtime fill:#EEEEEE,stroke:#455466,color:#182432
```

| Shared type | Responsibility |
| --- | --- |
| `Op` | Base class for a stage in an OpChain. The runtime configures the stage, binds it to other Ops, then calls `process` during chain execution. |
| `PreparedPromptProvider` | Read-only lookup interface. A consumer calls `preparedFor` with the exact snapshot and preparation contract. It receives the matching prepared value or a null pointer. |
| `OpInterfacePromptConsumer` | Interface for deciding whether a bound Op accepts a prompt format for a particular inference instance and source. It can also advertise its supported formats and limits. |
| `PreparedPrompt` | Base class for the **cached value**. Each value pins its source snapshot, identifies its preparation contract and reports how many additional bytes its model-specific data owns. |
| `PromptInputOp` | Calls the model-specific `writeInputs` for each prompted inference, including frames that reuse a revision. It stops the chain if the prompt is absent and marks the snapshot as ready for inference only after the write succeeds. |
| `PromptPrepareOp` | **Owns the one-entry preparation cache.** It reuses a value only for the same snapshot object and contract, and clears the entry on a miss, reconfiguration or absent prompt. Weak references track older values still held by consumers. |
| `PromptPreparationAdapter` | Binds to the configured Ops and prepares a reusable value from an accepted snapshot. It declares the representation and maximum size of that value. Its owning `PromptPrepareOp` manages reuse across frames. |
| `PromptConsumerCapability` | Describes one advertised prompt format, its model contract and its limits, such as maximum group or token counts. |
| `PreparationContract` | Identifies a prepared representation by ID and version. Providers use it alongside snapshot identity to check that a cached value has the representation the consumer expects. |

The existing `OpChainContext` distinguishes the paired snapshot (`prompt`),
the snapshot whose inputs were written (`inputsReadyForPrompt`) and the one whose
inference returned valid output views (`inferencePrompt`). The input marker belongs to one
invocation. The reusable encoding lives in
`PromptPrepareOp`. `OpChain` consumes the marker at the addressed inference Op
and sets `inferencePrompt` only after successful inference with valid outputs.
This keeps a failed or skipped invocation from claiming a previous result.
