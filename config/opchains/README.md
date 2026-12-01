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

# Reusable OpChains

These dependency chains combine models for camera contact, gaze estimation,
and text recognition.

MobileGaze and NITEC provide ONNX and ExecuTorch/XNNPACK variants. Both
variants use UltraFace ONNX for face detection before running the selected
face-level backend.

RetinaFace ResNet34 and Gaze ResNet34/50 provide FP32 ONNX face-and-gaze chains:

- [1080×1080 RetinaFace + Gaze ResNet34](retinaface-1080x1080-gaze-resnet34/opchain.json)
- [Detection filter demo](filter-demo/opchain.json)
- [1080×1080 RetinaFace + Gaze ResNet50](retinaface-1080x1080-gaze-resnet50/opchain.json)
- [1920×1080 RetinaFace + Gaze ResNet34](retinaface-1920x1080-gaze-resnet34/opchain.json)
- [1920×1080 RetinaFace + Gaze ResNet50](retinaface-1920x1080-gaze-resnet50/opchain.json)

[PP-OCRv6 tiny](pp-ocrv6-tiny/opchain.json) combines the local text detector and
recognizer artifacts, with one recognition pass per detected text region.
