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

# Nemotron diarization probabilities

`opchain.json` runs the complete native ONNX path from mono 16 kHz PCM to
per-frame probabilities for eight speaker slots. It uses `diar_frontend.onnx`
and `diar_step.int8.onnx`, with the exported offline chunk/cache configuration.
`opchain-offline.json` provides an explicitly named offline variant with the same
operations: 2720 current feature frames (27.2 seconds), 320 lookahead frames
(3.2 seconds), a 40-row FIFO and a 300-row cache update period.
`opchain-frontend.json` remains available for frontend-only diagnostics.

`opchain-streaming.json` uses the export's `low_latency` mode: 72 current feature
frames (720 ms), 32 lookahead frames (320 ms), a 264-row FIFO and a 222-row cache
update period. Feature counts use 10 ms frames; cache counts use 80 ms encoder
frames. It reuses the same models, silence embedding and speaker-cache selection
settings as the offline chain.

To use it, set `opkinfer`'s `opchain-path` to
`config/models/nemotron-3-diarization/opchain-streaming.json`. The frontend still
delivers one-second feature blocks, so speaker results arrive in batches rather
than exactly every 720 ms. The first step needs 1.04 seconds of features, which
requires two frontend blocks; audio scheduling and inference add further delay.
Speaker IDs may settle differently with less context, and continuous speech is
logged in shorter intervals clipped to each chunk. Compare speaker assignments
as well as latency when choosing between the two chains.

For the `opksrc` browser microphone, run from the repository root inside the OPK
development container, with the model assets downloaded through
`scripts/download-models.py`:

```bash
./tools/opk-menu --log-level info --log-targets stdout nemotron-diarization-microphone
```

This uses the same browser video/microphone and WebRTC playback arrangement as
the CREPE preset. Connect the browser and enable its microphone. Speaker messages
appear in the terminal; speaker metadata is not yet published to the browser.
The preset uses `opchain-streaming.json`, with 720 ms chunks and 320 ms lookahead.
Results remain batched by the one-second frontend. Placeholder silence before
microphone capture does not count toward the required context.

For offline file processing, run directly with GStreamer:

```bash
gst-launch-1.0 -e filesrc location=data/test.wav \
  ! wavparse ! audioconvert \
  ! audio/x-raw,format=F32LE,rate=16000,channels=1,layout=interleaved \
  ! opkinfer opchain-path=config/models/nemotron-3-diarization/opchain-offline.json \
  ! fakesink sync=false
```

Supply your own WAV; `data/test.wav` is a local development input and is not
tracked. The command executes inference and drains the final chunk on EOS.
Offline mode waits for about 30.4 seconds of feature context before its first
full step, or finishes a shorter recording at EOS.

The combined OpChain enables `"log": true` on `NemotronProbabilityTrim`, using the
same info-level logger as YAMNet and pitch detection. With the command above,
active speaker intervals appear in the terminal, for example:

```text
Speaker [nemotron-3-diarization-step]: 3.110 6.070 speaker_0
```

Times are seconds from the current normalized audio stream's start. Each speaker
is active when its probability is strictly above 0.5; overlapping speakers are
logged independently. Intervals are clipped to each inference chunk, so speech
crossing a chunk boundary appears on consecutive lines. Set `"log": false` to
disable these messages. These diagnostics do not publish structured speaker
segments or save tensor data.

A downstream Op can consume output **1**, named `probs`, as Float32
`[1, valid_frames, 8]`. Each frame spans 10 ms. Cached history, lookahead, and
padding have already been excluded. Outputs 0 and 2 keep their original model
views. Consume all views before the next inference; they are borrowed memory.
The pipeline does not yet publish speaker segments in FrameResults, and
`fakesink` does not save tensor data. A diagnostic PythonScript callback can
save `tensors[1].array` synchronously when capturing probabilities for comparison.

The cache's silence embedding and numerical parameters in the descriptor are a
snapshot of the downloaded `diar_config.json`. Keep them consistent with the
pinned model artifacts and their downloaded license. Feature chunk and lookahead
lengths use 10 ms frames; FIFO and update periods use 80 ms encoder frames.

See [audio architecture](../../../docs/arch/audio-log-mel.md#probability-selection-and-combined-chain)
for the stage contracts and validation results.
