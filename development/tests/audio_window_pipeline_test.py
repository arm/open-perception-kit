#!/usr/bin/env python3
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

"""Exercise PCM window scheduling through a real opkinfer and a model-shaped test Op."""
import array
import ctypes
import json
from pathlib import Path
import queue
import sys
import tempfile
import unittest

from pipeline_test_utils import load_gstreamer_plugins, release_pipeline

OP_PATH = Path(sys.argv[1]).resolve()
PLUGIN_PATH = Path(sys.argv[2]).resolve()
STD_OP_PATH = Path(sys.argv[3]).resolve()


class AudioWindowTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.library = ctypes.CDLL(str(OP_PATH))
        cls.std_library = ctypes.CDLL(str(STD_OP_PATH))
        cls.Gst = load_gstreamer_plugins([PLUGIN_PATH])

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory(prefix="opk-audio-window-")
        self.addCleanup(self.directory.cleanup)
        self.trace = Path(self.directory.name) / "trace.txt"
        self.pipeline = None
        self.addCleanup(lambda: release_pipeline(self.pipeline, self.Gst))
        self.delivered = queue.Queue()
        self.offset = 0
        self.pts_base = 0

    def create(self, hop=0, window=512, rate=16000, extra=None, second_window=None, copy_input=False,
               loop_id=None, preprocess=None, start_playing=True):
        attributes = {"trace": str(self.trace), "window": window, **(extra or {})}
        ops = [{"id": "opk-test-audio-window/inference/Window", "attributes": attributes}]
        if preprocess is not None:
            attributes["preprocessed"] = True
            ops.insert(0, {"id": "opk-std-ops/audio-preprocess/GenericAudioPreprocess", "attributes": preprocess})
        if second_window is not None:
            ops.append({"id": "opk-test-audio-window/inference/Window", "attributes": {
                **attributes, "window": second_window}})
        if loop_id is not None:
            for op in ops:
                op["loopId"] = loop_id
        descriptor = Path(self.directory.name) / "opchain.json"
        descriptor.write_text(json.dumps({"version": "3.0.0", "name": "audio-window-test",
                                          "displayName": "Audio Window Test", "task": "Test", "runtime": "Test",
                                          "description": "Model-free audio scheduler test", "ops": ops}))
        self.rate = rate
        self.pipeline = self.Gst.parse_launch(
            f'appsrc name=source format=time caps="audio/x-raw,format=F32LE,rate={rate},channels=1,layout=interleaved" '
            f'! opkinfer name=infer opchain-path="{descriptor}" audio-hop-samples={hop} qos-enabled=true '
            f'copy-input={str(copy_input).lower()} '
            '! fakesink name=sink sync=false signal-handoffs=true')
        self.pipeline.get_by_name("sink").connect("handoff", lambda *args: self.delivered.put(True))
        self.source = self.pipeline.get_by_name("source")
        if start_playing:
            self.pipeline.set_state(self.Gst.State.PLAYING)

    def push(self, count, discontinuity=False, wait=True, missing_pts=False):
        data = array.array("f", range(self.offset, self.offset + count)).tobytes()
        buffer = self.Gst.Buffer.new_allocate(None, len(data), None)
        buffer.fill(0, data)
        buffer.pts = (self.Gst.CLOCK_TIME_NONE if missing_pts else
                      self.pts_base + self.offset * self.Gst.SECOND // self.rate)
        buffer.duration = count * self.Gst.SECOND // self.rate
        if discontinuity:
            buffer.set_flags(self.Gst.BufferFlags.DISCONT)
        self.offset += count
        self.assertEqual(self.source.emit("push-buffer", buffer), self.Gst.FlowReturn.OK)
        if wait:
            self.delivered.get(timeout=5)

    def rows(self):
        if not self.trace.exists():
            return []
        return [[float(value) for value in line.split()[:5]] for line in self.trace.read_text().splitlines()]

    def test_roi_action_rejects_negotiated_audio_without_changing_configuration(self):
        from gi.repository import GObject
        self.create()
        self.push(512)
        infer = self.pipeline.get_by_name("infer")
        for value in ('{"x":0,"y":0,"width":1,"height":1}',
                      '{"x":0,"y":0,"width":16,"height":16,"units":"pixels"}'):
            request = self.Gst.Structure.new_empty("opk-input-request")
            for name, text in (("operation", "set"), ("port", "roi"), ("value-json", value)):
                request.set_value(name, text)
            for name in ("expected-source-width", "expected-source-height"):
                request.set_value(name, GObject.Value(GObject.TYPE_UINT, 64))
            response = infer.emit("input-request", request)
            self.assertEqual(response.get_value("status"), "rejected")
            self.assertEqual(response.get_value("error-code"), "unsupported-media")
            self.assertEqual(infer.get_property("roi"), "null")
        self.push(512)
        self.assertEqual(len(self.rows()), 2, "rejected ROI actions must leave audio scheduling intact")

    def test_burst_and_carry(self):
        self.create()
        self.push(1500)
        self.assertEqual(self.rows(), [[0, 512, 0, 511, 1], [512, 512, 512, 1023, 0]])
        self.push(35)
        self.assertEqual(len(self.rows()), 2)
        self.push(1)
        self.assertEqual(self.rows()[-1], [1024, 512, 1024, 1535, 0])

    def test_manual_stride_leaves_negotiated_audio_at_one(self):
        self.create()
        self.push(512)
        infer = self.pipeline.get_by_name("infer")
        changes = []
        infer.connect("notify::current-inference-n",
                      lambda element, _: changes.append(element.get_property("current-inference-n")))

        infer.set_property("adaptive-enabled", True)
        infer.set_property("manual-inference-n", 3)
        self.assertEqual(infer.get_property("manual-inference-n"), 3)
        self.assertEqual(infer.get_property("current-inference-n"), 1)

        self.push(5 * 512)
        self.assertEqual(len(self.rows()), 6)
        self.assertEqual(changes, [])

    def test_negotiating_audio_notifies_effective_stride(self):
        self.create(start_playing=False)
        infer = self.pipeline.get_by_name("infer")
        infer.set_property("adaptive-enabled", True)
        infer.set_property("manual-inference-n", 3)
        self.assertEqual(infer.get_property("current-inference-n"), 3)
        changes = []
        infer.connect("notify::current-inference-n",
                      lambda element, _: changes.append(element.get_property("current-inference-n")))

        self.pipeline.set_state(self.Gst.State.PLAYING)
        self.push(512)
        self.assertEqual(infer.get_property("current-inference-n"), 1)
        self.assertEqual(changes, [1])

    def create_logmel(self, additional_shape=None):
        extra = {"logmel": True}
        if additional_shape is not None:
            extra["additionalAudioShape"] = additional_shape
        self.create(hop=128, extra=extra, preprocess={"inputAudioTensorIndex": 0, "logMel": {
            "windowSampleCount": 384, "fftSize": 384, "windowLengthSamples": 300,
            "frameHopSamples": 128, "minFrequencyHz": 50, "maxFrequencyHz": 7800,
            "logOffset": 1e-7, "layout": "time-major",
            "normalization": {"kind": "rolling", "epsilon": 1e-6, "historyFrames": 7}}})

    def test_logmel_burst_overlap_and_discontinuity(self):
        self.create_logmel()
        self.push(200)
        self.assertEqual(self.rows(), [])
        self.push(440)
        self.assertEqual(self.rows(), [[0, 384, 0, 383, 1], [128, 384, 128, 511, 0],
                                       [256, 384, 256, 639, 0]])
        self.push(384, discontinuity=True)
        self.assertEqual(self.rows()[-1], [0, 384, 640, 1023, 1])

    def test_preprocessed_pcm_schedules_fresh_samples_without_model_context(self):
        self.create(window=576, extra={"additionalAudioShape": [1, 576]},
                    preprocess={"contextSampleCount": 64, "inputAudioTensorIndex": 0})
        self.push(512)
        self.push(512)
        self.assertEqual(self.rows(), [[0, 512, 0, 511, 1], [512, 512, 512, 1023, 0]])

    def test_preprocessed_audio_validates_other_pcm_input_shapes(self):
        self.create(window=576, extra={"additionalAudioShape": [2, 576]},
                    preprocess={"contextSampleCount": 64, "inputAudioTensorIndex": 0})
        self.push(512, wait=False)
        message = self.pipeline.get_bus().timed_pop_filtered(
            5 * self.Gst.SECOND, self.Gst.MessageType.ERROR)
        self.assertIsNotNone(message)
        self.assertEqual(self.rows(), [])

    def test_preprocessed_logmel_accepts_valid_additional_audio_shape(self):
        self.create_logmel(additional_shape=[1, 1, 24])
        self.push(384)
        self.assertEqual(self.rows(), [[0, 384, 0, 383, 1]])

    def test_preprocessed_audio_validates_other_logmel_input_shapes(self):
        for shape in ([2, 1, 24], [24], [0, 24], [1, 0], []):
            with self.subTest(shape=shape):
                try:
                    self.create_logmel(additional_shape=shape)
                    self.push(384, wait=False)
                    message = self.pipeline.get_bus().timed_pop_filtered(
                        5 * self.Gst.SECOND, self.Gst.MessageType.ERROR)
                    self.assertIsNotNone(message)
                    self.assertEqual(self.rows(), [])
                finally:
                    release_pipeline(self.pipeline, self.Gst)
                    self.pipeline = None

    def test_copy_input_keeps_audio_scheduling(self):
        self.create(copy_input=True)
        self.push(1500)
        self.push(36)
        self.assertEqual(self.rows(), [[0, 512, 0, 511, 1], [512, 512, 512, 1023, 0],
                                       [1024, 512, 1024, 1535, 0]])

    def test_copy_input_changes_video_memory_caps_only(self):
        infer = self.Gst.ElementFactory.make("opkinfer")
        for copy_input in (False, True):
            infer.set_property("copy-input", copy_input)
            for pad_name in ("sink", "src"):
                with self.subTest(copy_input=copy_input, pad=pad_name):
                    caps = infer.get_static_pad(pad_name).query_caps(None)
                    audio_features = []
                    video_has_dmabuf = False
                    for index in range(caps.get_size()):
                        name = caps.get_structure(index).get_name()
                        features = caps.get_features(index)
                        if name == "audio/x-raw":
                            audio_features.append(features.to_string())
                        elif name == "video/x-raw":
                            video_has_dmabuf |= features.contains("memory:DMABuf")
                    self.assertTrue(audio_features)
                    self.assertEqual(set(audio_features), {"memory:SystemMemory"})
                    self.assertEqual(video_has_dmabuf, not copy_input or pad_name == "sink")

    def test_opchain_failure_details_reach_bus(self):
        self.trace = Path(self.directory.name) / "missing-directory" / "trace.txt"
        self.create()
        self.push(512, wait=False)
        msg = self.pipeline.get_bus().timed_pop_filtered(5 * self.Gst.SECOND, self.Gst.MessageType.ERROR)
        self.assertIsNotNone(msg)
        self.assertIn("Cannot write trace", msg.parse_error()[0].message)

    def test_startup_and_overlap(self):
        self.create(hop=256)
        self.push(511)
        self.assertEqual(self.rows(), [])
        self.push(1)
        self.push(512)
        self.assertEqual(self.rows(), [[0, 512, 0, 511, 1], [256, 512, 256, 767, 0], [512, 512, 512, 1023, 0]])

    def test_window_comes_from_model(self):
        self.create(window=320)
        self.push(1000)
        self.assertEqual([row[:2] for row in self.rows()], [[0, 320], [320, 320], [640, 320]])

    def test_counts_converted_samples(self):
        self.create(rate=48000)
        self.push(1500)
        self.assertEqual(self.rows(), [])
        self.push(36)
        self.assertEqual([row[:2] for row in self.rows()], [[0, 512]])

    def test_discontinuity_discards_partial_window(self):
        self.create()
        self.push(1500)
        self.push(36, discontinuity=True)
        self.assertEqual(len(self.rows()), 2)
        self.push(476)
        self.assertEqual(self.rows()[-1], [0, 512, 1500, 2011, 1])

    def test_inactive_period_discards_partial_window(self):
        self.create()
        self.push(511)
        infer = self.pipeline.get_by_name("infer")
        infer.set_property("active", False)
        self.push(512)
        infer.set_property("active", True)
        self.push(512)
        self.assertEqual(self.rows(), [[0, 512, 1023, 1534, 1]])

    def test_window_identity_survives_buffers_and_advances_once_after_resets(self):
        self.create(hop=256, extra={"keyword": True})
        self.push(256)
        self.assertEqual(self.rows(), [])
        self.push(512)
        first = [line.split()[8:] for line in self.trace.read_text().splitlines()]
        self.assertEqual(len(first), 2)
        self.assertEqual(first[0], first[1])
        source, session, segment, rate = first[0]
        self.assertEqual((source, segment, rate), ("infer/pipelineAudioData", "1", "16000"))
        self.assertTrue(session)
        # Repeated resets without a complete window do not invent observed segments.
        self.push(1, discontinuity=True)
        self.push(1, discontinuity=True)
        self.push(511)
        second = self.trace.read_text().splitlines()[-1].split()[8:]
        self.assertEqual(second, [source, session, "2", rate])
        infer = self.pipeline.get_by_name("infer")
        infer.set_property("active", False)
        self.push(512)
        self.push(512)
        infer.set_property("active", True)
        self.push(512, missing_pts=True)
        last = self.trace.read_text().splitlines()[-1].split()
        self.assertEqual(last[6:8], ["none", "none"])
        self.assertEqual(last[8:], [source, session, "3", rate])

    def test_invalid_audio_requirements_fail_negotiation(self):
        for options in [{"hop": 513}, {"window": 0}, {"window": -1},
                        {"extra": {"batch": 2}}, {"extra": {"logmel": True}},
                        {"second_window": 320}, {"window": 960001}]:
            with self.subTest(options=options):
                self.create(**options)
                self.push(512, wait=False)
                self.source.emit("end-of-stream")
                msg = self.pipeline.get_bus().timed_pop_filtered(
                    5 * self.Gst.SECOND, self.Gst.MessageType.ERROR | self.Gst.MessageType.EOS)
                self.assertIsNotNone(msg)
                self.assertEqual(msg.type, self.Gst.MessageType.ERROR)
                release_pipeline(self.pipeline, self.Gst)
                self.assertEqual(self.rows(), [])

    def test_looped_audio_chain_fails_negotiation_before_execution(self):
        # Two contiguous Ops form a valid generic loop group. Send less than one
        # window so a missing startup guard cannot enter an infinite execution loop.
        self.create(second_window=512, loop_id=1)
        self.push(1, wait=False)
        self.source.emit("end-of-stream")
        msg = self.pipeline.get_bus().timed_pop_filtered(
            5 * self.Gst.SECOND, self.Gst.MessageType.ERROR | self.Gst.MessageType.EOS)
        self.assertIsNotNone(msg)
        self.assertEqual(msg.type, self.Gst.MessageType.ERROR)
        self.assertEqual(self.rows(), [])

    def test_timestamps_follow_windows_not_incoming_buffer(self):
        self.create()
        self.pts_base = 1_000_000_000
        self.push(1500)
        timing = [line.split()[5:] for line in self.trace.read_text().splitlines()]
        self.assertEqual(timing, [["512", "1000000000", "1032000000"],
                                  ["512", "1032000000", "1064000000"]])

    def test_resampling_delay_is_compensated(self):
        self.create(rate=48000)
        self.pts_base = 1_000_000_000
        self.push(1536)
        self.assertEqual(self.trace.read_text().split()[5:],
                         ["512", "998916667", "1030916667"])

    def test_missing_pts_stays_absent(self):
        self.create()
        self.push(512, missing_pts=True)
        self.assertEqual(self.trace.read_text().split()[5:], ["512", "none", "none"])

    def test_unmarked_timestamp_gap_resets_history(self):
        self.create()
        self.push(1500)
        self.pts_base = 5_000_000_000
        self.push(36)
        self.assertEqual(len(self.rows()), 2)
        self.push(476)
        self.assertEqual(self.rows()[-1], [0, 512, 1500, 2011, 1])
        self.assertEqual(self.trace.read_text().splitlines()[-1].split()[6:],
                         ["5093750000", "5125750000"])

    def test_overrun_is_reported_instead_of_skipping_audio(self):
        self.create()
        self.push(960001, wait=False)
        msg = self.pipeline.get_bus().timed_pop_filtered(5 * self.Gst.SECOND, self.Gst.MessageType.ERROR)
        self.assertIsNotNone(msg)
        self.assertIn("overwrote", msg.parse_error()[0].message)
        self.assertEqual(self.rows(), [])


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
