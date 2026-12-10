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

A caller submits a box for MobileSAM or a set of categories for YOLO-E. The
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
- **Runtime generation.** Setting `opchain-path` installs a new destination, even
  for the same path. The ingress and inference element check the generation on
  each paired frame. Replacing a destination discards its prompt and requires
  a new session. Stopping and restarting the same configuration preserves the
  session and revision. Submission requires a bound runtime (PAUSED or PLAYING).
- **Lifetime.** `RequestApplication.UntilReplaced` keeps the revision active.
  Submitting an absent payload accepts a no-prompt revision. Cancel requires
  the exact active session, request and revision and retains session ownership.
  End-session retires that session and releases ownership. All three affect
  future pairings. Invalid submissions leave the active state intact.
- **Result identity.** A `PromptAssociation` (`PRAS`) carries the consumed
  envelope, `session_id`, producing layer and media `parent_id`. YOLO-E adds a
  `PromptObjectMatch` for each emitted box and mask object ID, mapping its
  revision-local model slot back to the caller's unique `group_id`. Several
  objects can match a group. Successful zero-detection output has no matches.
  MobileSAM associates the mask layer and frame with the box request.

See the [wire schemas](../../schemas/perception/metadata), [box protocol](../public/how-to/box-prompts.md)
and [query protocol](../public/how-to/query-prompts.md) for packet and command details.

## Components and ownership

Both prompt writers use the `input-preprocess` role. YOLO-E also runs a separate encoder inference Op inside a revision-cached group. See
[OpChain stage roles](opchain-stage-roles.md) for their place alongside image
preprocessing, inference and postprocessing.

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
    class PromptFormatSupport:::prompt
    <<interface>> PromptFormatSupport
    class OpInterfacePromptConsumer:::prompt
    <<interface>> OpInterfacePromptConsumer
    class PromptInputOp:::op
    class PromptPrepareOp:::op
    class PromptPreparationAdapter:::prompt
    class PromptCacheOwner:::prompt
    <<interface>> PromptCacheOwner
    class PreparedPromptProvider:::prompt
    <<interface>> PreparedPromptProvider
    class PreparedPrompt:::prompt
    Op ..> OpInterfacePromptConsumer : can expose via as()
    Op <|-- PromptInputOp
    Op <|-- PromptPrepareOp
    OpInterfacePromptConsumer <|.. PromptInputOp
    PromptFormatSupport <|-- OpInterfacePromptConsumer
    PromptFormatSupport <|.. PromptPrepareOp
    PromptFormatSupport <|-- PromptPreparationAdapter
    PromptPrepareOp *-- PromptPreparationAdapter
    PromptCacheOwner <|.. PromptPrepareOp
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
| `PromptCacheOwner` | Releases retained preparation state on an unprompted frame, including when execution skips the owning Op. |
| `PreparedPromptProvider` | Read-only lookup interface. A consumer calls `preparedFor` with the exact snapshot and preparation contract. It receives the matching prepared value or a null pointer. |
| `PromptFormatSupport` | Describes the supported formats and limits for a bound instance and source. Model-specific validation at admission uses the same tokenizer as inference to check YOLO-E text edits. |
| `OpInterfacePromptConsumer` | Identifies an Op that consumes a prompt for the target inference. OpChain discovery and admission consult these consumers, so a preparation stage contributes only when the consumer binds it. |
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

### YOLO-E and MobileSAM implementations

YOLO-E encodes text or visual groups and supplies the detector with cached
conditioning. MobileSAM writes box coordinates directly into its decoder inputs.
Both use the shared input writer shown above.

```mermaid
classDiagram
    direction TB
    class PromptInputOp:::op
    class PromptPrepareOp:::op
    class YoloePromptPrepareOp:::op
    class YoloePreparationAdapter:::prompt
    class YoloePreparedPrompt:::prompt
    class YoloePromptCollectOp:::op
    class InferenceOp:::runtime
    class YoloePromptPackOp:::op
    class YoloeInstancePostprocessOp:::op
    class PreparedPromptProvider:::prompt
    <<interface>> PreparedPromptProvider
    class MobileSamBoxInputOp:::op
    class MobileSamMaskParser:::prompt
    class TensorParser:::runtime
    PromptPrepareOp <|-- YoloePromptPrepareOp
    YoloePromptPrepareOp *-- YoloePreparationAdapter
    YoloePreparationAdapter ..> InferenceOp : writes encoder inputs
    YoloePromptCollectOp ..> YoloePromptPrepareOp : completes encoder batch
    YoloePromptPrepareOp --> YoloePreparedPrompt : caches
    PromptInputOp <|-- YoloePromptPackOp
    PreparedPromptProvider <.. YoloePromptPackOp : looks up conditioning
    PreparedPromptProvider <|.. YoloePromptPackOp
    PreparedPromptProvider <.. YoloeInstancePostprocessOp : reads group mapping
    PromptInputOp <|-- MobileSamBoxInputOp
    TensorParser <|-- MobileSamMaskParser
    classDef prompt fill:#E8DCFA,stroke:#455466,color:#182432
    classDef op fill:#D6EED8,stroke:#455466,color:#182432
    classDef runtime fill:#EEEEEE,stroke:#455466,color:#182432
```

| YOLO-E type | Responsibility across frames |
| --- | --- |
| `YoloePromptPrepareOp`, `YoloePreparationAdapter` | The concrete preparation Op inherits the cache. Its adapter writes tokens or reference pixels and region masks to the separately configured encoder. On a hit it skips the entire encoder group. `YoloePreparedPrompt` is the **cached value** containing ordered group IDs and 512 conditioning floats per group. |
| `InferenceOp` (promptEncoder), `YoloePromptCollectOp` | The backend runs one encoder batch. The collector copies its output rows into caller group order, asks for the next referenced image if needed, and publishes the prepared value only after the final batch succeeds. |
| `Tokenizer` | Text-mode BPE tokenizer. The preparation Op declares the script and vocabulary as descriptor-relative files. Chain setup resolves their paths before loading the tokenizer. Its separate 1,024-entry LRU caches token encodings across descriptions. The revision-level cache also avoids calling the tokenizer on a preparation hit. |
| `YoloePromptPackOp` | The packer implements `PreparedPromptProvider` so the combined chain can look up the exact group mapping used by the detector. It retrieves the cached conditioning, checks current image geometry and writes the ONNX query tensor. `OpInterfaceResizableInput` supports bounded resizing to the current group count. |
| `YoloeInstancePostprocessOp`, `Candidate` | The Op decodes per-frame detections and masks. Its local candidate holds a possible detection. The Op retrieves the prepared group mapping for the consumed snapshot and emits object matches. |

| MobileSAM type | Responsibility across frames |
| --- | --- |
| `MobileSamBoxInputOp` | The Op validates current full-frame stretch geometry and scales normalized X and Y corners by the bound image tensor’s width and height before writing the MobileSAM box tensor. It has no prepared-data cache. |
| `MobileSamMaskParser` | Used by the existing generic postprocess Op. Selects the highest-scoring candidate mask, restores it to frame geometry and emits the prompted association. |

Both model paths use the same image sampler. Generic image preprocessing writes
directly into the inference input and records the inner rectangle. Visual prompt
preparation uses an owning `BilinearImageTensor` for its reference image and rectangle. `LinearImageSample`
and `IntegerSample` describe interpolation indices and weights. These helpers
carry no prompt state between frames.

See the [preparation and input lifecycle](../../development/common/op/PromptAdapter.cpp),
[chain execution](../../development/common/op/OpChain.cpp),
[MobileSAM chain](../../config/models/mobile-sam-int8-executorch/opchain.json)
and YOLO-E [text](../../config/models/yoloe-v8s-onnx/opchain.json) and
[visual](../../config/models/yoloe-v8s-onnx/opchain-visual.json) chains.

### Switching between text and visual prompts

The [combined OpChain](../../config/models/yoloe-v8s-onnx/opchain-combined.json)
accepts successive text and visual revisions through one `opkprompt` configured
with `formats="TPRM,VPRM"`. Each frame carries one snapshot. Both encoders are
loaded at setup and each preparer owns one cache entry. With `skipIncompatibleFormats`
enabled, the shared `PromptPrepareOp` skips its loop when another preparation
group accepts the snapshot's format at the same inference instance and source.
Invalid snapshots and unhandled formats fail. A matching cache hit also skips
the workers. On a miss the visual loop may run several reference batches before
publishing.

```mermaid
flowchart LR
    ingress[opkprompt] --> infer[opkinfer]
    infer --> text[Text prepare / encoder / collect]
    text --> visual[Visual prepare / encoder / collect]
    visual --> image[Controller / image preprocess]
    image --> pack[YoloePromptPack] --> detector[YOLO-E detector] --> results[YoloeInstancePostprocess]
    text -. cached text .-> pack
    visual -. cached visual .-> pack
    pack -. group mapping used by detector .-> results
    classDef gst fill:#D9EAF7,stroke:#455466,color:#182432
    classDef op fill:#D6EED8,stroke:#455466,color:#182432
    class ingress,infer gst
    class text,visual,image,pack,detector,results op
```

The packer's `preparationInstances` list names the two providers. Binding rejects
overlapping formats. After writing the detector input the packer holds that exact prepared result
until its next write, reconfiguration, rebind, or destruction. This shares the
embedding allocation with its provider. Postprocessing binds to `pack` and
checks the consumed snapshot and preparation contract before assigning group IDs.
Cancellation suppresses detector execution on subsequent unprompted frames.

## Submitting a new revision

Blue nodes are GStreamer elements. Green nodes are Ops executed inside
`opkinfer`. Purple nodes represent prompt state. The diagrams follow an
accepted submission and a frame selected for inference.

```mermaid
flowchart TD
    Caller(["Caller"])
    ingress["opkprompt"]:::gst
    ctrl["PromptController"]:::prompt
    video["Video source"]:::gst
    infer["opkinfer"]:::gst
    subgraph chain["OpChain inside opkinfer"]
        prep["YoloePromptPrepare"]:::op
        enc["Inference (promptEncoder)"]:::op
        collect["YoloePromptCollect"]:::op
        img["InferenceController +<br/>GenericImagePreprocess"]:::op
        pack["MobileSamBoxInput<br/>or YoloePromptPack"]:::op
        backend["ExecuTorch or ONNX<br/>inference"]:::op
        post["GenericPostprocess (MobileSAM)<br/>or YoloeInstancePostprocess"]:::op
    end
    comm["opkcomm"]:::gst
    Caller -->|"session + submit packet"| ingress
    ingress -.->|"validate edit for current destination"| infer
    ingress -->|"accepted snapshot and generation"| ctrl
    ctrl -->|"active snapshot"| ingress
    video -->|"target buffer"| ingress
    ingress -->|"buffer + PromptInputsMeta"| infer
    infer -->|"YOLO-E"| prep
    prep -->|"tokens or reference + regions"| enc
    enc -->|"conditioning rows"| collect
    collect -->|"next reference batch"| enc
    collect -->|"complete revision cached"| img
    infer -->|"MobileSAM"| img
    img -->|"current image geometry"| pack
    pack -->|"image + prompt tensors"| backend
    backend -->|"valid outputs + consumed identity"| post
    post -->|"FrameResults on buffer"| comm
    classDef gst fill:#CFE8FF,stroke:#455466,color:#182432
    classDef prompt fill:#E8DCFA,stroke:#455466,color:#182432
    classDef op fill:#D6EED8,stroke:#455466,color:#182432
```

```mermaid
sequenceDiagram
    actor Caller
    box rgb(207, 232, 255) GStreamer elements
        participant P as opkprompt
        participant I as opkinfer
    end
    box rgb(232, 220, 250) Prompt state
        participant C as PromptController
    end
    box rgb(214, 238, 216) OpChain Ops
        participant E as YoloePromptPrepare
        participant F as Encoder inference Op
        participant K as YoloePromptCollect
        participant G as Controller +<br/>image Op
        participant W as Prompt input Op
        participant B as Inference Op
        participant R as Postprocess Op
    end
    Caller->>P: send submit event with session and bytes
    P->>P: select enabled codec, decode and validate
    P->>I: validate edit for destination generation
    I->>W: check bound format and model limits
    W-->>I: accept edit
    I-->>P: validated
    P->>C: admit and own new snapshot S
    P-->>Caller: bus acknowledgement of admission
    Note over P: Target buffer arrives
    P->>C: snapshot()
    C-->>P: S
    P->>I: buffer with S, destination and dimensions
    I->>I: consume input meta and check generation, target and geometry
    opt YOLO-E
      I->>E: prepare S on cache miss
      loop one text batch or each referenced image
        I->>F: run configured prompt encoder
        I->>K: collect output rows in group order
      end
      K->>E: publish complete conditioning for S
    end
    I->>G: select and preprocess target frame
    I->>W: write box corners or prepared query rows
    I->>B: run addressed inference for S
    I->>R: valid output views and inferencePrompt = S
    R-->>I: objects and association in FrameResults
```

Ingress acceptance is synchronous with command handling. It does not guarantee
that any frame has used the prompt. The route permits up to 16 intervening
`identity` or `queue` elements. Geometry changes belong upstream of
`opkprompt`. A destination mismatch or invocation failure takes the error
path. A fresh request never falls back to another revision's conditioning.

## Holding the same revision

Holding a prompt takes no further command. For each eligible frame the ingress
attaches the same snapshot. On an uninterrupted YOLO-E cache hit the learned
encoder is idle, while target image preprocessing, query packing, inference
and result association all run again. MobileSAM directly converts the same
box using the new frame's geometry. Neither model reuses the previous mask.

```mermaid
flowchart TD
    snapshot["Active snapshot S"]:::prompt
    video["Video source"]:::gst
    ingress["opkprompt"]:::gst
    infer["opkinfer"]:::gst
    subgraph chain["OpChain inside opkinfer"]
        prep["YoloePromptPrepare"]:::op
        cache["Cached conditioning<br/>and ordered group IDs"]:::prompt
        image["InferenceController +<br/>GenericImagePreprocess"]:::op
        pack["YoloePromptPack"]:::op
        box["MobileSamBoxInput"]:::op
        output["Inference + postprocess Ops"]:::op
    end
    comm["opkcomm"]:::gst
    snapshot -->|"shared owner"| ingress
    video -->|"next target"| ingress
    ingress -->|"new buffer, same S"| infer
    infer -->|"YOLO-E"| prep
    prep -->|"exact S and contract hit"| cache
    prep -->|"skip encoder and collector"| image
    infer -->|"MobileSAM"| image
    image -->|"geometry"| box
    image -->|"geometry"| pack
    cache -->|"query rows"| pack
    pack -->|"ONNX inputs"| output
    box -->|"ExecuTorch inputs"| output
    cache -->|"group mapping for YOLO-E results"| output
    output -->|"new parent ID, same request and revision"| comm
    classDef gst fill:#CFE8FF,stroke:#455466,color:#182432
    classDef prompt fill:#E8DCFA,stroke:#455466,color:#182432
    classDef op fill:#D6EED8,stroke:#455466,color:#182432
```

```mermaid
sequenceDiagram
    box rgb(207, 232, 255) GStreamer elements
        participant P as opkprompt
        participant I as opkinfer
    end
    box rgb(214, 238, 216) OpChain Ops
        participant E as YoloePromptPrepare
        participant G as Controller +<br/>image Op
        participant W as Prompt input Op
        participant B as Inference Op
        participant R as Postprocess Op
    end
    loop each subsequent frame selected for inference
      P->>I: new buffer paired with same S
      I->>I: validate pairing and consume meta
      opt YOLO-E
        I->>E: process(S)
        E-->>I: skip encoder loop on cache hit
      end
      I->>G: preprocess current image
      I->>W: write prompt input
      alt YOLO-E
        W->>E: preparedFor(S, contract)
        E-->>W: conditioning for this revision
      else MobileSAM
        W->>W: scale same box to model coordinates
      end
      I->>B: execute on current image and prompt inputs
      I->>R: postprocess valid outputs for S
      opt YOLO-E
        R->>E: resolve group IDs for S and contract
      end
      R-->>I: results linked to this frame and S
    end
```

Replacement or cancellation cannot change an already paired buffer. It may
still produce a late result with the old session, request and revision. If
that snapshot reaches a YOLO-E preparer whose single cache entry has since
changed, preparation runs again. With no active payload, the ingress forwards
video without prompt metadata and these chains skip prompted inference.
