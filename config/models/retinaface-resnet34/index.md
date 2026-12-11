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

# RetinaFace ResNet34 ONNX

Runs the original [upstream ONNX export](https://github.com/yakhyo/retinaface-pytorch/releases/tag/v0.0.1)
on the ONNX Runtime CPU backend. The two model descriptors share one weight file:
1080×1080 and 1920×1080 (width × height). The input is FP32 NCHW BGR with
`[104,117,123]` subtracted from the pixel values.

`RetinaFaceParser` decodes the three-scale anchors and applies confidence
filtering and NMS. It publishes face boxes in frame pixels for overlays and
secondary inference. The landmark output is checked but is not published.

The pinned ONNX file records PyTorch 2.4.0 as its producer, IR version 6
and the standard ONNX opset 11. Validated with ONNX Runtime 1.31.1
on Linux x86_64 CPU at OPK revision
[`afb6c6b7`](https://github.com/arm/open-perception-kit/commit/afb6c6b72a936417a24483400cff56840cbbb1ab).

The [model asset manifest](../../model-assets.json) pins the upstream URL and
SHA-256; `scripts/download-models.py` downloads it once. The MIT licence is
included by [model-notices.json](../../model-notices.json).

After the quick start and OPK build, switch between all four combinations
in the WebUI with:

```sh
./scripts/run.sh retinaface-gaze-onnx
```

Use the Model selector to choose one face detector and one gaze model. When
changing the detector, also set the selected gaze model's **Input source** selector
to that detector's `BoxDetections` output. Both gaze models initially connect to
the 1080×1080 detector (`opkinfer0/opk-std-ops-GenericPostprocess-0`); the 1920×1080
detector publishes `opkinfer1/opk-std-ops-GenericPostprocess-0`. Check the input
connection again when changing gaze backbones, since each gaze model has its own
binding.

Disable the previous detector or gaze model after changing the selection. The
shared preset loads each detector resolution and gaze backbone once; gaze
activation leaves the detector selection unchanged. Add Bounding boxes and Gaze
in Overlays and select the active outputs. Overlay selection does not change the
gaze model's input connection. To retain a connection across pipeline restarts,
save its producer ID in the preset's `input-bindings`; see
[explicit result inputs](../../../docs/arch/explicit-input-connections.md).

To run a single combination:

```sh
./scripts/run.sh retinaface-1080x1080-gaze-resnet34
./scripts/run.sh retinaface-1080x1080-gaze-resnet50
./scripts/run.sh retinaface-1920x1080-gaze-resnet34
./scripts/run.sh retinaface-1920x1080-gaze-resnet50
```

Each uses the bundled gaze demo video. Change the source in the matching
`config/pipelines/` preset for your own video or camera. Face crops are resized
through OPK's existing nearest-neighbour image preprocessing.

For a headless integration check with the downloaded models and a local image
containing faces, run inside the development container. Include the distro
GStreamer bindings in the devtools Python's import path:

```sh
PYTHONPATH=/usr/lib/python3/dist-packages:generated/open_perception_kit/python/src \
  python3 development/tests/face_gaze_pipeline_test.py \
  development/build-active/meson-out /path/to/faces.jpg
```

This checks face-to-gaze links in the original presets, selection of the
highest-confidence face in `filter-demo`, and the no-face path. It does
not measure labeled gaze accuracy or compare resize behavior with upstream demos.
