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

# Pipelines

Top-level pipeline presets used by `opk-menu`.

`opk-menu` reads this directory from
`${OPK_PROJECT_ROOT}/config/pipelines`. When `OPK_PROJECT_ROOT` is unset or
empty, it defaults to `/work`. Pipeline strings use the equivalent
`${OPK_PROJECT_ROOT:-/work}` expansion for repository-relative model, media,
and output paths.

Each preset contains a string `description` for launcher UIs and a `pipeline`
that is either one GStreamer launch-syntax string or an array of string
fragments joined with spaces. The optional string `sourceInfo` is shown in
`opk-menu` as a short source requirement. The optional boolean `loop` defaults
to `false`. The shared pipeline-preset loader used by both `opk-menu` and the
C++ Runtime validates this format and expands `${VAR}`, `${VAR:-default}`, and
`${VAR?error message}` placeholders. Quote properties containing paths or other
values that may contain spaces, for example `location="${MEDIA_FILE}"`.

## Run a preset

Start the interactive menu, run a preset by ID, print its expanded pipeline
without running it, or repeat the last selection:

```bash
./tools/opk-menu
./tools/opk-menu yolo26n-320
./tools/opk-menu -p full-onnx
./tools/opk-menu -l
```

`opk-menu` runs the selected pipeline in-process through the C++ Runtime. It
still prints an equivalent `gst-launch-1.0` command as a copyable diagnostic;
that text is not a child-process invocation.

When `loop` is `true`, the Runtime uses GStreamer time-segment seeks to return
seekable, finite media to its beginning without reconstructing the pipeline. A
looped preset needs at least one finite, seekable terminal media branch. Purely
live or otherwise non-seekable pipelines must leave `loop` disabled. Element
and Op state therefore remain alive across media iterations and are released
when the pipeline is stopped.

## Logging

Runtime logging defaults to the `error` level and the `stderr` target. Use
`--log-level 0..5` (or `off`, `error`, `warn`, `notice`, `info`, or `debug`) and
`--log-targets stdout,stderr,file` to change the settings for the selected
pipeline. The exact target value `none` disables all asynchronous log output.
`OPK_LOG_FILE` selects the file path when the `file` target is enabled.

## Model activation

Focused presets enable their model or complete detector cascade. The
`full-onnx` presets register the YOLO26, UltraFace, NITEC and MobileGaze models in dependency-safe order
with YOLO26n-320 active by default. The remaining models can be enabled from the
Open Perception Kit web UI's **Model Selector** panel.
For RetinaFace and Gaze ResNet34/50, use [retinaface-gaze-onnx](retinaface-gaze-onnx.json).

Setting `active=false` skips per-frame inference only. Each `opkinfer` still
loads its OpChain and model during startup, so every artifact referenced by the
selected pipeline must be present.

The browser creates editable overlays as supported outputs first appear in a
fresh browser setup. Open **Overlays** beside the video to change their styles,
hide them, or remove them. Saved customizations and removals survive reloads;
existing saved overlay lists are preserved. These presets send undecorated video,
so browser controls own the visible overlays.

## Available presets

ONNX selection presets:

- `full-onnx` — model selection on bundled video.
- `full-onnx-raspicam` — model selection on a Raspberry Pi camera.
- `full-onnx-usb-cam` — model selection on a USB camera at `/dev/video0`.
- `full-onnx-yuv` — model selection on bundled video while preserving the
  decoded pixel format, with editable browser overlays.

Focused detector and cascade presets:

- [mug-confidence-demo](mug-confidence-demo.json) — prompted mugs on a left-half
  video crop, an injected confidence filter, and adaptive inference targeting
  30 FPS. Requires locally exported YOLO-E models. See the
  [demo guide](../../development/examples/mug-confidence-demo/README.md).
- [retinaface-gaze-onnx](retinaface-gaze-onnx.json) — switch between RetinaFace/Gaze combinations in the web UI; enable one detector and one gaze model at a time.
- [retinaface-1080x1080-gaze-resnet34](retinaface-1080x1080-gaze-resnet34.json) — 1080×1080 RetinaFace with Gaze ResNet34 on every face.
- [filter-demo](filter-demo.json) — 1080×1080 RetinaFace with Gaze ResNet34 on the highest-confidence face. See the [filter example](../../development/examples/detection-filter/README.md).
- [retinaface-1080x1080-gaze-resnet50](retinaface-1080x1080-gaze-resnet50.json) — 1080×1080 RetinaFace with Gaze ResNet50.
- [retinaface-1920x1080-gaze-resnet34](retinaface-1920x1080-gaze-resnet34.json) — 1920×1080 RetinaFace with Gaze ResNet34.
- [retinaface-1920x1080-gaze-resnet50](retinaface-1920x1080-gaze-resnet50.json) — 1920×1080 RetinaFace with Gaze ResNet50.
- `mlwl-vgf-demo` — YOLO26n-320 and UltraFace RFB-320 FP32 detection through
  MLWL on bundled video. Both start enabled; toggle each in the web UI.
- `pp-ocrv6-tiny` — text detection and recognition.
- `ultraface-rfb-320` — UltraFace face detection on bundled video.
- `nitec-resnet-18` — UltraFace followed by NITEC camera-contact inference on
  detected face crops.
- `nitec-resnet-18-executorch` — UltraFace ONNX followed by NITEC
  ExecuTorch/XNNPACK inference.
- `mobilegaze-mobilenet-v2` — UltraFace followed by MobileGaze inference on
  detected face crops.
- `mobilegaze-mobilenet-v2-executorch` — UltraFace ONNX followed by MobileGaze
  ExecuTorch/XNNPACK inference.
- `yolo26n-320`, `yolo26n-480`, and `yolo26n-640` — YOLO26n at the selected
  input resolution on bundled video.
- `yolo26n-320-usb-cam-dmabuf` and `yolo26n-320-raspicam-dmabuf` — YOLO26n-320
  on live camera DMA-BUF input, with WebRTC output. See the
  [camera guide](../../docs/public/how-to/camera-input.md#dma-buf-input) for
  device requirements and mode selection.
- `yolo26s-320`, `yolo26s-480`, and `yolo26s-640` — YOLO26s at the selected
  input resolution on bundled video.

For `mlwl-vgf-demo`, enable the [MLWL backend](../../development/ops-mlwl/README.md)
and select a compatible Vulkan runtime. The quickstart downloads the
[UltraFace](../models/ultraface-rfb-320-mlwl/index.md) and
[YOLO26n](../models/yolo26n-320-mlwl/index.md) VGF files automatically.
Run `./scripts/run.sh mlwl-vgf-demo`. The models run
sequentially, so enabling both increases per-frame latency.

Use `full-onnx-raspicam` or `full-onnx-usb-cam` for live camera input with the
web UI. Presets such as [full-onnx](full-onnx.json) include `alternative-source-*`
and `alternative-sink-*` examples for adapting image, video, camera, recording,
and audio paths.

### WebRTC microphone test

Run `./tools/opk-menu opksrc-test`, then open the OPK browser URL printed by quick-start and
click **Unmute Mic** to request microphone access and negotiate with `opksrc`.
The preset connects `opksrc.video` (internal live black frames) and `opksrc.src`
(audio) to `opksink`. It requires no model or media downloads.

Inside the container, the default ports are 9999 for HTTP, 8000 for outgoing WebRTC signaling,
8001 for controls, 8003 for microphone signaling, and 8005 for runtime logs.
Stop other pipelines using these ports in the same container before launching the test.

`opksrc` selects microphone audio when decoded PCM arrives and returns to silence
when the client disconnects. The audio output defaults to mono 16 kHz F32LE PCM
before conversion and encoding by `opksink`. Set `opksrc rate=48000` for 48 kHz
output, or select another output rate with the `rate` property while in `NULL`.

### CREPE tiny pitch detection

Run `./tools/opk-menu crepe-tiny`, open the OPK browser URL printed by quick-start, and click
**Mic**. The [preset](crepe-tiny.json) uses the same WebRTC source, playback
and ports as the microphone test above. It requires the `crepe-tiny` model
artifact from the existing model downloader.

Audio passes through the model-local PCM normalization, ONNX inference and
pitch postprocessor. The model consumes 1024 samples at 16 kHz (64 ms), with a
160-sample hop (10 ms). Placeholder silence before microphone capture is skipped.
`opkcomm` publishes serialized `PitchEstimates` through the `/ws` WebSocket,
including frequency in Hz, periodicity, voiced state and window timing. Unvoiced
results omit frequency. The browser supports microphone capture and playback;
a dedicated pitch display is not implemented yet.

The periodicity and original-PCM RMS thresholds are configured in
[`config/models/crepe-tiny/opchain.json`](../models/crepe-tiny/opchain.json).
See [pitch postprocessing](../../docs/arch/audio-log-mel.md#pitch-postprocessing)
for the decoder and gating contract. The CREPE opchain currently enables debug
logging: each voiced estimate prints frequency and periodicity to the terminal.
Set its postprocessor attribute `"log": false` to disable this output.

## Interactive selection

`.last_selected_pipeline_id` stores the last chosen top-level pipeline ID.
`opk-menu -l` uses it to rerun the previous selection.

When stdin and stdout are attached to a compatible terminal, the interactive
menu supports the Up/Down arrow keys or `j`/`k`, Enter to run the highlighted
pipeline, and `q` or Escape to quit. Typing a pipeline number and pressing
Enter remains supported, and `0` selects the last used pipeline. Set
`NO_COLOR=1` to disable menu colors. When terminal interaction is unavailable,
`opk-menu` automatically uses its line-oriented numeric menu.
