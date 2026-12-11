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

# Development Examples

This directory contains proof-of-concept applications that are tightly coupled
to the checked-in Open Perception Kit runtime, configuration, pipeline, and SDK
surfaces.

The C++ runtime API examples are part of the main Meson build. Running
`./scripts/build.sh` builds them with the repository's normal dependencies and
stages their binaries into `tools/` beside `opk-menu`.

## Keyword spotting from a WAV file

The [model descriptor](keyword-spotting/model.json) pins the ONNX file used by
the example. The [OpChain](keyword-spotting/opchain.json) maps its output scores
to words. OPK runs inference on each complete one-second window of mono 16 kHz audio.

From the repository root in the built OPK development container, download the
model into a temporary directory and run it on a PCM WAV file.

```sh
run_dir=$(mktemp -d)
mkdir "$run_dir/profile"
cp development/examples/keyword-spotting/*.json "$run_dir/profile/"
python3 scripts/download-models.py --models-dir "$run_dir/profile" &&
  test -s "$run_dir/profile/model.onnx" &&
  gst-launch-1.0 -q filesrc location=/absolute/path/to/input.wav ! wavparse ! audioconvert ! \
    opkinfer name=keywords opchain-path="$run_dir/profile/opchain.json" ! \
    opkcomm method=file file-name="$run_dir/results.ndjson" ! fakesink sync=true
```

The output packets carry a `Classifications` candidate when a word has the
highest softmax score and reaches 0.5. A winning unknown or silence class
produces no candidate. Base64-decode the `frame_results_packet_b64` field in
each NDJSON record and pass the bytes to the
[perception SDK](../../docs/public/how-to/use-perception-sdk.md). The file
writer can drop queued packets at end of stream. To capture results for every
buffer, use [synchronous serialization](../../docs/arch/elements/opkcomm.md#pulling-a-frame-and-its-results).
When finished, delete the temporary run directory to remove the downloaded
model and results.

For another classifier, use a Float32 input of shape `[1,N]` for `N` samples of
mono 16 kHz PCM and a Float32 output of shape `[1,C]` for `C` classes.
Copy its ONNX file to `$run_dir/profile/model.onnx` instead of running the
downloader. In the copied `model.json`, remove
`hfDownload` and set the model's `name` and tensor shapes. In `opchain.json`,
set `labels` in output order and choose a `labelSet` for that vocabulary.
Use `softmax` for logits or `none` for probabilities.

## Available Examples

- `opchain-exec`: command-line image input proof of concept that loads an image
  through `opk::runtime::Tools`, wraps it as a `opk::runtime::VideoFrame`, runs
  an OpChain through `opk::runtime::OpChain`, and prints the serialized result.
- `pipeline-exec`: C++ application facade proof of concept for loading an OPK
  pipeline JSON through `opk::runtime::Pipeline` and receiving serialized
  FrameResults packet callbacks.
- `voice-pipeline`: browser-microphone demo with VAD and SmartTurn,
  live speech status, and one `TURN (reason)` per completed utterance. See its
  [run instructions](voice-pipeline/README.md).
- `byom-blazeface`: Python/config application sketch that brings a BlazeFace
  model through OPK model, OpChain, pipeline, Python postprocessing, and
  FrameResults packet consumption surfaces.
- [filter-demo](detection-filter/README.md) runs gaze estimation on the face with the
  highest detection confidence and shows how to change the filter during playback.
