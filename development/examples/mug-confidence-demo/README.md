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

# Mug confidence demo

The [preset](../../../config/pipelines/mug-confidence-demo.json) uses the existing
YOLO-E text OpChain and
[`filter_by_confidence.py`](../../../config/filters/filter_by_confidence.py).
There are no runtime or custom filter changes.

In the official development container, prepare the opt-in models following the
[YOLO-E guide](../../../config/models/yoloe-v8s-onnx/README.md#materialize-and-verify),
then run:

```sh
./tools/opk-menu mug-confidence-demo
```

The bundled `GettyImages-2220092613.mov` runs at 30 FPS and is scaled to 960 × 540.
`videocrop` selects its left 480 × 540 pixels before prompt ingress and inference.
The displayed video is that selected half: the existing YOLO-E adapter requires
full-frame input, so this preset cannot use the native partial-ROI editor while
showing the complete original frame. This source crop keeps runtime code unchanged.

In the browser **Model Prompting** panel, select **Text categories**, enter `mug`,
and click **Apply**. The sample footage tests the pipeline and controls; it may
contain no mugs. A zero-detection result is valid.

The `confident_mugs` tracker injects the existing Python confidence filter between
inference and tracking. It keeps detections with confidence **at least 0.7**.
Use its **Detection input → Add filter** dialog to select
`filter_by_confidence.py` and change `min_confidence`, or select **No filter**
for comparison. Keep **Show excluded detections** off. In **Overlays**, disable
the raw YOLO-E segmentation masks and use detection boxes or tracker overlays:
the existing filter excludes box observations, not the separately emitted masks.

Keep this baseline for the next part:

| Setting | Value |
| --- | --- |
| Text prompt | `mug` |
| Source crop | Left half: `left=0 top=0 right=480 bottom=0` after 960 × 540 scaling |
| Filter | `filter_by_confidence.py`, `min_confidence=0.7` |
| Adaptive inference | Enabled, `target-fps=30`, `max-inference-n=8`, `manual-inference-n=0` |
| Sink QoS | Enabled |

The 30 FPS target controls video throughput by adapting inference cadence; it
does not require 30 new detections per second or guarantee 30 FPS on every machine.
The looped file resets cadence at each segment boundary. Keep the pipeline and
browser session open between parts so the prompt and live filter settings remain
active. A fresh launch restores the configured crop, threshold and adaptive
settings; reapply the text prompt after reconnecting.

For a camera later, replace the file/decode source with a supported camera mode,
retain the 960 × 540 BGRA conversion and downstream settings, and set `loop` to
`false`. See the [camera guide](../../../docs/public/how-to/camera-input.md).
