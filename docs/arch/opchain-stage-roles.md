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

# OpChain stage roles

Read an OpChain v3 ID as `<library>/<role>/<operation>`. For example,
`opk-python-ops/input-preprocess/YoloePromptPack` asks the Python plugin
for its `YoloePromptPack` export and places that instance in the chain as a
cooperating input writer. The factory receives the final segment. Bindings
refer to the configured instance's `instanceId`. Implicit instance IDs and
occurrence counts use the library and export, so different roles for the same
export share the same numbering.

All implementations inherit the lifecycle of `opk::op::Op` (`configure`,
`bind`, `process`). Each declared role selects one use of the instance.
The offline validator checks descriptor structure and stage order. At setup,
`Op::supportsStageRole` checks the loaded object's C++ interfaces. An inference
implementation must declare `inference` even if it implements other interfaces.
Vendor libraries can supply implementations under the same role contracts.
[ID and role definitions](../../development/common/op/OpChainDescriptor.h) ·
[Runtime role check](../../development/common/op/Op.cpp) ·
[Op interfaces](../../development/common/op/Op.h)

## Role and implementation reference

The interface column gives the additional C++ contract checked for each role.
The implementation column maps the factory export to the concrete class.
Unqualified standard and Python class names below belong to `opk::stdop` and
`opk::python`, respectively.

| Role | Required interface beyond `Op` | Plugin export → concrete implementation | Responsibility |
| --- | --- | --- | --- |
| `controller` | `OpInterfaceController` | `opk-std-ops`: `InferenceController` → `InferenceControllerOp` | Selects work for a controller-led image stage. Also implements `OpInterfaceResultConsumer` for explicitly bound upstream results. |
| `image-preprocess` | `OpInterfaceImageInputPreprocessor` | `opk-std-ops`: `GenericImagePreprocess` → `GenericImagePreprocessOp`, `PaddleOcrPreprocess` → `PaddleOcrPreprocessOp`. With GPU preprocessing selected, `opk-gpu-ops` exports `GenericImagePreprocess` as `opk::vulkan::ImagePreprocessOp`. | Writes the primary image tensor and publishes the geometry used to build it. CPU and Vulkan implementations share the role. |
| `input-preprocess` | `OpInterfaceInferenceInputPreprocessor` | `opk-std-ops`: `BoxPromptPreprocess` → `BoxPromptPreprocessOp`. `opk-python-ops`: `YoloePromptPack` → `YoloePromptPackOp`. Both derive from `PromptInputOp`. | Writes additional declared tensors for the same inference instance and image source. Both prompt writers run for each prompted inference. |
| `audio-preprocess` | `OpInterfaceAudioPreprocessor` | `opk-std-ops`: `GenericAudioPreprocess` → `GenericAudioPreprocessOp`, `TurnDetector` → `TurnDetectorOp`. | Declares the PCM sample window required by the immediately following inference and prepares model input from audio. |
| `inference` | `OpInterfaceInference` | The `Inference` export maps to `opk::onnx::InferenceOp` in `opk-onnx-ops`, `opk::extrch::InferenceOp` in `opk-executorch-ops`, `opk::mlwl::InferenceOp` in `opk-mlwl-ops` and `opk::or_runtime::InferenceOp` in `opk-or-ops`. | Owns backend execution and exposes the model and tensor storage. ONNX also implements shared-input and dynamic-input resizing capabilities. |
| `intermediate-process` | Base `Op` contract | `opk-python-ops`: `YoloePromptPrepare` → `YoloePromptPrepareOp` (via `PromptPrepareOp`), `YoloePromptCollect` → `YoloePromptCollectOp`, or `PythonScript` → `PythonScriptOp`. | Performs work outside the required image, inference and terminal output positions. YOLO-E prepares reusable conditioning before the controller. A script can inspect inference outputs before postprocessing. |
| `postprocess` | `OpInterfacePostprocessor` | `opk-std-ops`: `GenericPostprocess` → `GenericPostprocessOp`. `opk-python-ops`: `YoloeInstancePostprocess` → `YoloeInstancePostprocessOp`, `PythonScript` → `PythonScriptOp`. | Interprets model outputs and declares result capabilities. The generic Op delegates to a configured tensor parser such as `MobileSamMaskParser`. |

[Standard exports](../../development/ops-std/Plugin.cpp) ·
[Python exports](../../development/ops-python/Plugin.cpp) ·
[GPU selection](../../development/common/op/ExecutionSelection.cpp) ·
[Vulkan implementation](../../development/ops-vulkan/ImagePreprocessOp.cpp) ·
[ONNX](../../development/ops-onnx/InferenceOp.h) ·
[ExecuTorch](../../development/ops-executorch/InferenceOp.h) ·
[MLWL](../../development/ops-mlwl/InferenceOp.h) ·
[OR](../../development/ops-or/InferenceOp.h)

In the single-format YOLO-E chains, `promptEncoder` and `yoloe` are separate instances of
`opk-onnx-ops/inference/Inference`. Each has its own model descriptor and
performance scope. A three-Op loop precedes the image controller. Its head
checks the snapshot cache and writes the first encoder batch on a miss. The
collector repeats the encoder for any remaining visual references. Completing
the group or hitting the cache advances to the unlooped detector stage.

The [combined chain](../../config/models/yoloe-v8s-onnx/opchain-combined.json)
places the text and visual encoder loops ahead of one detector. Each loop head
uses the submitted format to decide whether to enter its workers. The packer
binds one provider per format and exposes the mapping it used to postprocessing.

## How roles compose

In a controller-led image stage, the controller is followed by one image
preprocessor, one inference Op and one terminal postprocessor. Two intervals
allow additional work. Cooperating input writers can occur between image
preprocessing and inference when the stage is unlooped and the image writer
explicitly targets that inference instance. Binding checks the common source,
destination and exclusive ownership of tensor indices. Intermediate Ops can
occur between inference and the terminal postprocessor. Audio chains use a
separate unlooped, adjacent audio-preprocessor/inference pair.
[Stage validation](../../development/config-validator/OpChainV3.cpp) ·
[Runtime binding](../../development/common/op/OpChain.cpp) ·
[Audio chain example](../../config/models/smart-turn/opchain-vad.json)

The prompt chains illustrate the difference between a superclass, a capability
interface and a selected role. Arrows point to base classes along solid lines
and implemented interfaces along dashed lines.

```mermaid
classDiagram
    Op <|-- PromptInputOp
    Op <|-- PromptPrepareOp
    Op <|-- YoloePromptCollectOp
    YoloePromptCollectOp ..> YoloePromptPrepareOp : collect batch
    Op <|-- PythonScriptOp
    OpInterfaceInferenceInputPreprocessor <|.. PromptInputOp
    OpInterfacePromptConsumer <|.. PromptInputOp
    OpInterfacePromptConsumer <|.. PromptPrepareOp
    PreparedPromptProvider <|.. PromptPrepareOp
    OpInterfacePostprocessor <|.. PythonScriptOp
    PromptInputOp <|-- BoxPromptPreprocessOp
    PromptInputOp <|-- YoloePromptPackOp
    PromptPrepareOp <|-- YoloePromptPrepareOp
    OpInterfaceDescriptorFiles <|.. YoloePromptPrepareOp
```

- **Two implementations, one role.** MobileSAM's box writer converts normalized
  corners into model coordinates. YOLO-E's query writer copies prepared features
  into the detector tensor. Their shared superclass, `PromptInputOp`, records
  which snapshot supplied the input after the write succeeds.
- **One capability, different roles.** Both `PromptInputOp` and `PromptPrepareOp`
  implement `OpInterfacePromptConsumer`. The latter also implements
  `PreparedPromptProvider` and owns the preparation cache. Accepting a prompt
  alone does not determine an Op's position.
- An Op can implement `OpInterfaceDescriptorFiles` to identify string attributes
  that refer to files. During setup, the chain resolves relative paths against
  the descriptor directory. YOLO-E uses this for its tokenizer script and vocabulary.
- **One implementation, two roles.** A terminal `PythonScriptOp` selects
  `postprocess`. The same factory and class can supply an
  `intermediate-process` observer before another Op produces the final result.

[Prompt superclass definitions](../../development/common/op/PromptAdapter.h) ·
[Continuing prompt pipeline](continuing-prompts.md) ·
[Terminal PythonScript example](../../development/examples/byom-blazeface/opchain.json) ·
[Intermediate PythonScript example](../../development/tests/mlwl_pipeline_test.py)
