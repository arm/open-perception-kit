# SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates
# SPDX-License-Identifier: Apache-2.0
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     https://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

import base64
import json
import math
import os
from pathlib import Path
import sys
import tempfile
import unittest
from file_pipeline_test_support import run_file_pipeline
from open_perception_kit.packet import decode
from open_perception_kit.fb.open_perception_kit.metadata.FrameContext import FrameContextT
from open_perception_kit.fb.open_perception_kit.metadata.Classifications import ClassificationsT
from open_perception_kit.fb.open_perception_kit.metadata.AudioWindows import AudioWindowsT


class AudioMetadataPipelineTest(unittest.TestCase):
    def test_keyword_windows_are_self_contained_and_independent_of_buffer_boundaries(self):
        plugins = str(Path(sys.argv[1]).resolve())
        environment = os.environ.copy()
        environment["GST_PLUGIN_PATH"] = plugins
        environment["LD_LIBRARY_PATH"] = os.pathsep.join(filter(None, [plugins, environment.get("LD_LIBRARY_PATH")]))
        runs = []
        for rate, buffer_samples, buffers in ((16000, 256, 6), (16000, 768, 2), (48000, 768, 6)):
            with self.subTest(rate=rate, buffer_samples=buffer_samples), tempfile.TemporaryDirectory() as temporary:
                directory = Path(temporary)
                descriptor = directory / "opchain.json"
                descriptor.write_text(json.dumps({"version": "3.0.0", "name": "keyword-window-test",
                                                  "description": "Real preprocessing and keyword parsing with deterministic model scores",
                                                  "ops": [
                                                      {"id": "opk-std-ops/audio-preprocess/GenericAudioPreprocess",
                                                          "attributes": {}},
                                                      {"id": "opk-test-audio-window/inference/Window", "attributes": {
                                                          "trace": str(directory / "trace.txt"), "window": 512, "preprocessed": True, "keyword": True}},
                                                      {"id": "opk-std-ops/postprocess/GenericPostprocess", "instanceId": "output", "attributes": {
                                                          "parser": "KeywordClassificationParser", "outputTensorIndex": 0, "activation": "none",
                                                          "confidenceThreshold": .6, "labels": ["open", None, "close", "hold"], "labelSet": "test:commands-v1"}},
                                                  ]}))
                output = directory / "results.ndjson"
                process = run_file_pipeline([
                    "audiotestsrc", f"num-buffers={buffers}", f"samplesperbuffer={buffer_samples}", "wave=sine", "!",
                    f"audio/x-raw,format=F32LE,rate={rate},channels=1,layout=interleaved", "!",
                    "opkinfer", "name=keywords", "audio-hop-samples=256", f"opchain-path={descriptor}", "!",
                    "opkcomm", "method=file", f"file-name={output}", "!",
                    "appsink", "wait-on-eos=true", "sync=false", "async=false",
                ], output, buffers, env=environment, cwd=Path(__file__).resolve().parents[2])
                self.assertEqual(process.returncode, 0, process.stdout + process.stderr)
                assessments = []
                sessions = set()
                for line in output.read_text().splitlines():
                    envelope = decode(base64.b64decode(json.loads(line)["frame_results_packet_b64"]))
                    source = list(envelope.for_each(FrameContextT))[0].audio
                    self.assertEqual(source.originalFrequency, rate)
                    self.assertEqual(source.originalSampleCount, buffer_samples)
                    windows = {window.object.id: window for payload in envelope.for_each(AudioWindowsT)
                               for window in payload.windows}
                    for payload in envelope.for_each(ClassificationsT):
                        self.assertEqual(payload.layer.producer.instanceId, b"keywords/output")
                        self.assertEqual(len(payload.classifications), 1)
                        item = payload.classifications[0]
                        self.assertIsNotNone(item.subjectId)
                        self.assertNotEqual(item.subjectId, source.object.id)
                        window = windows.get(item.subjectId)
                        self.assertIsNotNone(window)
                        self.assertEqual(window.sourceId, b"keywords/pipelineAudioData")
                        self.assertEqual(window.sampleRateHz, 16000)
                        self.assertEqual(window.segmentIndex, 1)
                        self.assertTrue(window.sessionId)
                        sessions.add(window.sessionId)
                        assessments.append((window.windowStartSample, window.windowEndSample,
                                            window.windowStartTsNs, window.windowEndTsNs, window.discontinuity,
                                            [candidate.classId for candidate in item.candidates or []]))
                self.assertEqual(len(sessions), 1)
                self.assertEqual(len(assessments), 5)
                processing_rate = 16000
                sample_period_ns = 1_000_000_000 // processing_rate
                # The causal sinc resampler uses cutoff=0.9*min(1, output/input)
                # and radius=ceil(16/cutoff). Output j reconstructs source position
                # (j+1)*input/output - 1 - radius. At 48 kHz the radius is 54:
                # round(55*1e9/48000) - 62500 = 1083333 ns. 16 kHz bypasses it.
                radius = math.ceil(16 / (0.9 * min(1, processing_rate / rate)))
                delay = 0 if rate == processing_rate else (
                    ((radius + 1) * 1_000_000_000 + rate // 2) // rate - sample_period_ns)
                for index, assessment in enumerate(assessments):
                    start = index * 256
                    start_pts = start * sample_period_ns - delay
                    expected_pts = (None, None) if start_pts < 0 else (
                        start_pts, (start + 512) * sample_period_ns - delay)
                    self.assertEqual(assessment, (start, start + 512, *expected_pts,
                                                  index == 0, [0] if index % 3 == 0 else []))
                if rate == 16000:
                    runs.append(assessments)
        self.assertEqual(*runs)

    def test_original_buffer_context_is_not_a_fabricated_inference_window(self):
        plugins = str(Path(sys.argv[1]).resolve())
        environment = os.environ.copy()
        environment["GST_PLUGIN_PATH"] = plugins
        environment["LD_LIBRARY_PATH"] = os.pathsep.join(filter(None, [plugins, environment.get("LD_LIBRARY_PATH")]))
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            trace = directory / "windows.txt"
            descriptor = directory / "opchain.json"
            descriptor.write_text(json.dumps({"version": "3.0.0", "name": "audio-source-test",
                                              "description": "Original buffers remain distinct from normalized windows",
                                              "ops": [{"id": "opk-test-audio-window/inference/Window", "attributes": {"trace": str(trace), "window": 512}}]}))
            output = directory / "results.ndjson"
            process = run_file_pipeline([
                "audiotestsrc", "num-buffers=2", "samplesperbuffer=256", "wave=sine", "!",
                "audio/x-raw,format=F32LE,rate=16000,channels=1,layout=interleaved", "!",
                "bin.(", "name=mic", "opkinfer", "name=audio", "infer-id=audio-stage", f"opchain-path={descriptor}", ")", "!",
                "opkcomm", "method=file", f"file-name={output}", "!",
                "appsink", "wait-on-eos=true", "sync=false", "async=false",
            ], output, 2, env=environment, cwd=Path(__file__).resolve().parents[2])
            self.assertEqual(process.returncode, 0, process.stdout + process.stderr)
            records = [json.loads(line) for line in output.read_text().splitlines() if line]
            self.assertEqual(len(records), 2)
            for index, record in enumerate(records):
                envelope = decode(base64.b64decode(record["frame_results_packet_b64"]))
                payloads = list(envelope.for_each(FrameContextT))
                self.assertEqual(len(payloads), 1)
                source = payloads[0].audio
                self.assertEqual(source.originalChannels, 1)
                self.assertEqual(source.originalFrequency, 16000)
                self.assertEqual(source.originalSampleCount, 256)
                self.assertEqual(source.presentationTsNs, index * 16000000)
                self.assertIsNotNone(payloads[0].layer.producer)
                self.assertEqual(payloads[0].layer.producer.instanceId, b"mic/audio/@source")
                self.assertEqual(payloads[0].layer.inferElementId, b"audio-stage")
            self.assertEqual(len(trace.read_text().splitlines()), 1)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
