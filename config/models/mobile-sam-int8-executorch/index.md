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

# MobileSAM INT8 box prompts

This dedicated CPU OpChain consumes a full image and one continuing normalized
box. It skips inference when no box is attached, forwarding video normally.
The box conditions segmentation; it does not crop the image or track an object.

## Artifact and numerical contract

The [Arm repository](https://huggingface.co/Arm/mobile-sam-int8-xnnpack-executorch/tree/cced0b5344c7f01c731df32955290adf1fe7eae1)
is pinned at `cced0b5344c7f01c731df32955290adf1fe7eae1`.
`model.json` pins the optimized `.pte` SHA-256
`5a54ac69f73e542f15cfd4f6e1c117a2c546ae6134c19507f2ce07127a42df25`
(22,800,144 bytes). The existing `scripts/download-models.py` owns artifact
staging; `config/model-assets.json` declares the author sample and expected
summary (stored locally as `segmentation.reference` to distinguish it from OPK
descriptors). Do not download model files from the running application.

The pinned [config.yaml](https://huggingface.co/Arm/mobile-sam-int8-xnnpack-executorch/blob/cced0b5344c7f01c731df32955290adf1fe7eae1/config.yaml)
and [example.py](https://huggingface.co/Arm/mobile-sam-int8-xnnpack-executorch/blob/cced0b5344c7f01c731df32955290adf1fe7eae1/example.py)
define this contract:

- Image: Float32 RGB `[1,3,1024,1024]`. Convert pixels to Float32 and divide by
  255 before stretching with bilinear half-pixel interpolation, without
  antialiasing. ImageNet normalization is inside the graph.
- Box: Float32 `[1,1,2,2]`, top-left and bottom-right corners in the model's
  continuous pixel coordinates. `MobileSamBoxInput` reads the bound image tensor
  dimensions and multiplies normalized X by its width and Y by its height. Both
  are 1024 for this checkpoint.
- Outputs: Float32 logits `[1,3,256,256]` and IoU scores `[1,3]`. Select the first
  maximum-quality candidate, bilinear-upsample to 1024, threshold strictly above
  zero, then restore the binary mask to native dimensions with nearest sampling.

The author sample is 960 by 1280 pixels. Its native `(x,y,width,height)` box is
`(512,895,188,180)`, or normalized corners
`(512/960,895/1280,700/960,1075/1280)`. The pinned summary reports candidate 1,
IoU scores rounded to four decimals `(0.9725,0.9773,0.9667)` and 18,859 foreground
pixels. Rounded scores alone do not establish tensor or mask parity.

## Pipeline and destination

The [native example](../../../development/examples/mobilesam-prompts/README.md)
creates the pipeline and submits box commands to the element named `prompts`.
The model chain sets `requirePrompt` on its inference controller. Idle frames skip both image preprocessing and inference. A submitted box must retain positive width and height after conversion to Float32 model coordinates.

The selected GStreamer consumer is `destination-element=mobileSam`; the
request's `inference_instance=mobileSam` selects the internal inference Op's
explicit `instanceId`. `source_name=pipelineVideoFrame` names its input media.
These are distinct identities even though the example uses the same spelling
for the element and the Op. Keep `opkprompt` after geometry changes in the
selected inference branch.

## Provenance and qualification

The model card declares Apache-2.0 for the original and optimized model and
identifies Arm's quantization/export of Chaoning Zhang et al.'s MobileSAM.
Pinned model-card and original-model license notices are declared in
`config/model-notices.json`. The sample image is declared CC0 by the model card,
derived from JuxtaposedJacob's Wikimedia Commons *Richmond Skyline*.
Publication and licensing declarations do not establish training-data clearance
or product approval; no separate approval record has been identified here.

Parity with the published author result remains open.
