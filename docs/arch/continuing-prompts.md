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

The class views use blue for GStreamer elements, purple for prompt-specific
types, green for prompt Ops and grey for existing runtime types. Arrows with
a hollow triangle point to a base class or interface.

```plantuml
@startuml
hide empty members
class GstOpkPrompt #CFE8FF
class PromptMembers #E8DCFA
class PromptController #E8DCFA
class PromptCodec #E8DCFA
class BoxPromptCodec #E8DCFA
class QueryCodec #E8DCFA
class PromptSnapshot #E8DCFA
class PromptPayload #E8DCFA
class BoxPromptPayload #E8DCFA
class TextPromptPayload #E8DCFA
class VisualPromptPayload #E8DCFA
class PromptInputsMeta #E8DCFA
class GstOpkInfer #CFE8FF
class OpChainContext #EEEEEE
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
@enduml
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

```plantuml
@startuml
hide empty members
class Op #EEEEEE
interface OpInterfacePromptConsumer #E8DCFA
class PromptPrepareOp #D6EED8
class PromptInputOp #D6EED8
interface PreparedPromptProvider #E8DCFA
class PreparedPrompt #E8DCFA
class YoloePreparedPrompt #E8DCFA
class PromptAdapter #E8DCFA
class PromptPreparationAdapter #E8DCFA
class PromptInputAdapter #E8DCFA
class YoloePreparationAdapter #E8DCFA
class YoloePromptInputAdapter #E8DCFA
class MobileSamBoxAdapter #E8DCFA
class YoloePromptPrepareOp #D6EED8
class YoloePromptPackOp #D6EED8
class BoxPromptPreprocessOp #D6EED8
class YoloeInstancePostprocessOp #D6EED8
class TensorParser #EEEEEE
class MobileSamMaskParser #E8DCFA
Op <|-- PromptPrepareOp
Op <|-- PromptInputOp
Op <|-- YoloeInstancePostprocessOp
OpInterfacePromptConsumer <|.. PromptPrepareOp
OpInterfacePromptConsumer <|.. PromptInputOp
OpInterfacePromptConsumer <|-- PromptAdapter
PreparedPromptProvider <|.. PromptPrepareOp
PromptPrepareOp --> PreparedPrompt : caches one
PreparedPrompt <|-- YoloePreparedPrompt
PromptPrepareOp *-- PromptPreparationAdapter
PromptInputOp *-- PromptInputAdapter
PromptAdapter <|-- PromptPreparationAdapter
PromptAdapter <|-- PromptInputAdapter
PromptPreparationAdapter <|-- YoloePreparationAdapter
PromptInputAdapter <|-- YoloePromptInputAdapter
PromptInputAdapter <|-- MobileSamBoxAdapter
PromptPrepareOp <|-- YoloePromptPrepareOp
PromptInputOp <|-- YoloePromptPackOp
PromptInputOp <|-- BoxPromptPreprocessOp
YoloeInstancePostprocessOp ..> PreparedPromptProvider
YoloePromptInputAdapter ..> PreparedPromptProvider
TensorParser <|-- MobileSamMaskParser
@enduml
```

| Op or runtime type | Responsibility across frames |
| --- | --- |
| `OpInterfacePromptConsumer`, `PromptConsumerCapability` | Check whether a bound Op accepts the format, inference instance and source. Capabilities advertise model contract and limits independently of ingress decoding. |
| `PromptAdapter`, `PromptPreparationAdapter`, `PromptInputAdapter` | Common model configuration and binding, specialized respectively for producing bounded prepared data and writing declared backend inputs for one invocation. |
| `PreparationContract`, `PreparedPrompt`, `PreparedPromptProvider` | Identify the internal representation by stable ID and version, pair its immutable data with its source snapshot, and let consumers look it up by exact snapshot and contract. |
| `PromptPrepareOp` | **Owns the one-entry preparation cache.** A hit requires the same snapshot object and contract. A miss drops the entry before preparing. Weak references account for older owners still alive. Reconfiguration or processing an absent prompt clears the current entry. |
| `YoloePromptPrepareOp`, `YoloePreparationAdapter` | The concrete preparation Op inherits the cache. Its adapter tokenizes and encodes text, or encodes reference pixels and their boxes. `YoloePreparedPrompt` is the **cached value** containing ordered group IDs and 512 conditioning floats per group. |
| `Tokenizer` | Text-mode BPE tokenizer. Its separate 1,024-entry LRU caches token encodings across descriptions. The revision-level cache also avoids calling the tokenizer on a preparation hit. |
| `PromptInputOp` | Runs the model input adapter for each invocation, aborts the chain on absent input and records the snapshot only after the tensor write succeeds. |
| `YoloePromptPackOp`, `YoloePromptInputAdapter` | The concrete input Op delegates to an adapter that retrieves the cached conditioning, checks current image geometry and writes the ONNX query tensor. `OpInterfaceResizableInput` supports bounded resizing to the current group count. |
| `BoxPromptPreprocessOp`, `MobileSamBoxAdapter` | The concrete input Op delegates to a direct box writer. It validates current full-frame stretch geometry and scales normalized corners into the MobileSAM tensor each invocation. It has no prepared-data cache. |
| `BilinearImageTensor`, `LinearImageSample`, `IntegerSample` | Image preprocessing uses a sampled image tensor and its placement on the model canvas. The sample helpers describe interpolation indices and weights. These are image processing data, independent of request lifetime. |
| `MobileSamMaskParser` | Used by the existing generic postprocess Op. Selects the highest-scoring candidate mask, restores it to frame geometry and emits the prompted association. |
| `YoloeInstancePostprocessOp`, `Candidate` | The Op decodes per-frame detections and masks. Its local candidate holds a possible detection. The Op retrieves the prepared group mapping for the consumed snapshot and emits object matches. |

The existing `OpChainContext` distinguishes the paired snapshot (`prompt`),
the snapshot whose inputs were written (`preparedPrompt`) and the one whose
inference returned valid output views (`inferencePrompt`). Despite its name,
`preparedPrompt` is a per-invocation marker. The reusable encoding lives in
`PromptPrepareOp`. `OpChain` consumes the marker at the addressed inference Op
and sets `inferencePrompt` only after successful inference with valid outputs.
This keeps a failed or skipped invocation from claiming a previous result.

See the [preparation and input lifecycle](../../development/common/op/PromptAdapter.cpp),
[chain execution](../../development/common/op/OpChain.cpp),
[MobileSAM chain](../../config/models/mobile-sam-int8-executorch/opchain.json)
and YOLO-E [text](../../config/models/yoloe-v8s-onnx/opchain.json) and
[visual](../../config/models/yoloe-v8s-onnx/opchain-visual.json) chains.

## Submitting a new revision

Blue nodes are GStreamer elements. Green nodes are Ops executed inside
`opkinfer`. Purple nodes represent prompt state. The diagrams follow an
accepted submission and a frame selected for inference.

```plantuml
@startuml
actor Caller
rectangle "opkprompt" as ingress #CFE8FF
rectangle "PromptController" as ctrl #E8DCFA
rectangle "Video source" as video #CFE8FF
rectangle "opkinfer" as infer #CFE8FF
rectangle "OpChain inside opkinfer" {
  rectangle "YoloePromptPrepare" as prep #D6EED8
  rectangle "InferenceController +\nGenericImagePreprocess" as img #D6EED8
  rectangle "BoxPromptPreprocess\nor YoloePromptPack" as pack #D6EED8
  rectangle "ExecuTorch or ONNX\ninference" as backend #D6EED8
  rectangle "GenericPostprocess (MobileSAM)\nor YoloeInstancePostprocess" as post #D6EED8
}
rectangle "opkcomm" as comm #CFE8FF
Caller --> ingress : session + submit packet
ingress --> ctrl : validated snapshot
ctrl --> ingress : active snapshot
video --> ingress : target buffer
ingress --> infer : buffer + PromptInputsMeta
infer --> prep : YOLO-E
prep --> img : conditioning available
infer --> img : MobileSAM
img --> pack : current image geometry
pack --> backend : image + prompt tensors
backend --> post : valid outputs + consumed identity
post --> comm : FrameResults on buffer
@enduml
```

```plantuml
@startuml
hide footbox
actor Caller
participant opkprompt as P #CFE8FF
participant PromptController as C #E8DCFA
participant opkinfer as I #CFE8FF
participant "Preparation Op" as E #D6EED8
participant "Controller +\nimage Op" as G #D6EED8
participant "Prompt input Op" as W #D6EED8
participant "Inference Op" as B #D6EED8
participant "Postprocess Op" as R #D6EED8
Caller -> P : send submit event with session and bytes
P -> P : select enabled codec, decode and validate
P -> C : admit and own new snapshot S
P --> Caller : bus acknowledgement of admission
... target buffer arrives ...
P -> C : snapshot()
C --> P : S
P -> I : buffer with S, destination and dimensions
I -> I : validate target, geometry and consumer; remove input meta
opt YOLO-E
  I -> E : prepare S on cache miss
  E -> E : encode text or reference groups; cache state
end
I -> G : select and preprocess target frame
I -> W : write box corners or prepared query rows
I -> B : run addressed inference for S
I -> R : valid output views and inferencePrompt = S
R --> I : objects and association in FrameResults
@enduml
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

```plantuml
@startuml
rectangle "Active snapshot S" as snapshot #E8DCFA
rectangle "Video source" as video #CFE8FF
rectangle "opkprompt" as ingress #CFE8FF
rectangle "opkinfer" as infer #CFE8FF
rectangle "OpChain inside opkinfer" {
  rectangle "YoloePromptPrepare" as prep #D6EED8
  rectangle "Cached conditioning\nand ordered group IDs" as cache #E8DCFA
  rectangle "InferenceController +\nGenericImagePreprocess" as image #D6EED8
  rectangle "YoloePromptPack" as pack #D6EED8
  rectangle "BoxPromptPreprocess" as box #D6EED8
  rectangle "Inference + postprocess Ops" as output #D6EED8
}
rectangle "opkcomm" as comm #CFE8FF
snapshot --> ingress : shared owner
video --> ingress : next target
ingress --> infer : new buffer, same S
infer --> prep : YOLO-E
prep --> cache : exact S and contract hit
prep --> image : continue
infer --> image : MobileSAM
image --> box : geometry
image --> pack : geometry
cache --> pack : query rows
pack --> output : ONNX inputs
box --> output : ExecuTorch inputs
cache --> output : group mapping for YOLO-E results
output --> comm : new parent ID, same request and revision
@enduml
```

```plantuml
@startuml
hide footbox
participant opkprompt as P #CFE8FF
participant opkinfer as I #CFE8FF
participant YoloePromptPrepare as E #D6EED8
participant "Controller +\nimage Op" as G #D6EED8
participant "Prompt input Op" as W #D6EED8
participant "Inference Op" as B #D6EED8
participant "Postprocess Op" as R #D6EED8
loop each subsequent frame selected for inference
  P -> I : new buffer paired with same S
  I -> I : validate pairing and consume meta
  opt YOLO-E
    I -> E : process(S)
    E --> I : cache hit, continue
  end
  I -> G : preprocess current image
  I -> W : write prompt input
  alt YOLO-E
    W -> E : preparedFor(S, contract)
    E --> W : conditioning for this revision
  else MobileSAM
    W -> W : scale same box to model coordinates
  end
  I -> B : execute on current image and prompt inputs
  I -> R : postprocess valid outputs for S
  opt YOLO-E
    R -> E : resolve group IDs for S and contract
  end
  R --> I : results linked to this frame and S
end
@enduml
```

Replacement or cancellation cannot change an already paired buffer. It may
still produce a late result with the old session, request and revision. If
that snapshot reaches a YOLO-E preparer whose single cache entry has since
changed, preparation runs again. With no active payload, the ingress forwards
video without prompt metadata and these chains skip prompted inference.
