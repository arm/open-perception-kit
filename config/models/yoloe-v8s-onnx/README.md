<!-- SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# YOLO-E v8s promptable segmentation: local prototype

One detector accepts text categories or RGB reference images with normalized boxes.
This opt-in prototype is omitted from the standard demo package. Redistribution
review remains open. The YOLO-E source and checkpoint identify AGPL-3.0,
MobileCLIP source is MIT, and the tokenizer includes the OpenCLIP and OpenAI MIT notices in [LICENSE.open_clip](scripts/LICENSE.open_clip).

## Materialize and verify

Start in the [OPK development container](../../../docs/public/getting-started/linux-quick-start.md)
with Python 3.13 on Linux x86-64. From the repository root, build the runtime
and install the export dependencies in a separate environment.

```sh
./scripts/setup-python-ops-runtime.sh --venv .cache/yoloe-runtime --perception-sdk generated/open_perception_kit/python
export OPK_PYTHON_RUNTIME_VENV="$PWD/.cache/yoloe-runtime"
./scripts/build.sh debug true
export GST_PLUGIN_PATH="$PWD/development/build-active/meson-out"
export LD_LIBRARY_PATH="$GST_PLUGIN_PATH${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
python scripts/download-models.py --models-dir config/models --model yoloe-v8s-onnx
python -m venv .cache/yoloe-export
.cache/yoloe-export/bin/pip install -r tools/yoloe/requirements.txt
.cache/yoloe-export/bin/python tools/yoloe/export.py
.cache/yoloe-export/bin/python tools/yoloe/qualify_native.py --output .cache/yoloe-native
OPK_QUERY_TEST_ASSETS="$PWD/.cache/yoloe-native" meson test -C development/build-active bilinear_model_tests onnx_dynamic_input_tests query_model_tests prompt_inference_tests --print-errorlogs
python tools/yoloe/package.py --output .cache/yoloe-model
```

The x86-64 nightly development build generates the reference fixtures and verifies
that the release test run executes the fixture-dependent cases, including the dynamic ONNX encoder tests.

The [asset manifest](../../model-assets.json) records the source revisions and SHA-256 digests.

| MobileCLIP artifact | SHA-256 |
| --- | --- |
| [mobileclip_blt.pt](https://huggingface.co/apple/MobileCLIP-B-LT/resolve/782103d99b5752ee20a4d9016f60d8ccd4a1c004/mobileclip_blt.pt) | `670844f7a886dd6eff7a9285adfc53f3d3c889c03bfc8354010cb5c6bf27441a` |
| [LICENSE.mobileclip](https://huggingface.co/apple/MobileCLIP-B-LT/raw/782103d99b5752ee20a4d9016f60d8ccd4a1c004/LICENSE) | `18e4e6b95d7272051fabdad125ba0467549c181ef20b7fa0eafbac3825471483` |

## Run the native example

In the same shell, use a target image and, for visual prompts, a reference image with normalized box
corners. The combined chain accepts either format in successive revisions.

```sh
"$GST_PLUGIN_PATH/query-prompts" .cache/yoloe-model target.jpg text person bus
"$GST_PLUGIN_PATH/query-prompts" .cache/yoloe-model target.jpg visual reference.jpg 0.05 0.35 0.30 0.85
"$GST_PLUGIN_PATH/query-prompts" .cache/yoloe-model target.jpg combined person reference.jpg 0.05 0.35 0.30 0.85
```

See the [query prompt guide](../../../docs/public/how-to/query-prompts.md) for request and result semantics.

## Model contracts

- `text-encoder.onnx`: Int64 `[Q,77]` tokens to final Float32 `[1,Q,512]` conditioning.
  MobileCLIP normalization, learned RepRTA projection and final normalization are
  inside this graph. The detector must not apply RepRTA a second time.
- `visual-encoder.onnx`: RGB Float32 `[1,3,640,640]` full reference and Float32
  `[1,Q,80,80]` region masks to `[1,Q,512]` SAVPE conditioning. Shared-reference
  groups are encoded together, then restored to request order across references.
- `detector.onnx`: RGB Float32 `[1,3,640,640]` target and `[1,Q,512]` conditioning;
  output `[1,36+Q,8400]` predictions and `[1,32,160,160]` prototypes.

`GenericImagePreprocess (bilinear)` preserves full-image context using OPK uint8 bilinear resizing,
RGB CHW /255 and padding 114. Visual boxes follow the author's Float32 coordinate
conversion into the 80x80 grid. A box selecting no coarse cell fails explicitly.
The parser applies class-aware NMS (confidence 0.25, IoU 0.7, up to 100 detections),
thresholds masks at detector resolution, removes padding and restores source
resolution with nearest-neighbor sampling.

Text prompts accept up to 75 content tokens per category. Longer descriptions
are rejected. The [runtime manifest](../../../development/ops-python/runtime.json)
pins the tokenizer dependencies.

The [continuing prompt architecture](../../../docs/arch/continuing-prompts.md)
describes the encoder stages, revision cache and detector input mapping.
