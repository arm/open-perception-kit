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

"""Live buffer-boundary configuration, targeted resets and tracker scheduling."""
import json
from pathlib import Path
import sys
import tempfile
import threading
import time
import unittest

from pipeline_test_utils import load_gstreamer_plugins, release_pipeline, write_test_opchain
from qos_pipeline_test import DelayOpController
from open_perception_kit.packet import decode, external_key
from open_perception_kit.fb.open_perception_kit.metadata.InferenceRegion import InferenceRegionT
from open_perception_kit.fb.open_perception_kit.metadata.FrameContext import FrameContextT
from open_perception_kit.fb.open_perception_kit.metadata.FrameIdentity import FrameIdentityT
from open_perception_kit.fb.open_perception_kit.metadata.FilteredDetections import FilteredDetectionsT
from open_perception_kit.fb.open_perception_kit.metadata.BoxDetections import BoxDetectionsT
from open_perception_kit.fb.open_perception_kit.metadata.ObjectTracks import ObjectTracksT
from open_perception_kit.fb.open_perception_kit.metadata.TrackObservationState import TrackObservationState

BOXES = "open_perception_kit.metadata.BoxDetections"
ROI = '{"x":0.25,"y":0.25,"width":0.5,"height":0.5}'
FULL = '{"x":0,"y":0,"width":1,"height":1}'
PIXELS = '{"x":16,"y":12,"width":33,"height":23,"units":"pixels"}'
if sys.argv[2] not in ("enabled", "disabled"):
    raise RuntimeError("Pass Meson's configured Python Ops availability: enabled or disabled")
PYTHON_OPS_ENABLED = sys.argv[2] == "enabled"
PYTHON_OPS_REASON = "Python Ops disabled in this Meson build; case executes Python scripts/filters"


class InferenceRegionPipelineTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.Gst = load_gstreamer_plugins([Path(path).resolve() for path in sys.argv[3:]])
        import gi
        gi.require_version("GstVideo", "1.0")
        from gi.repository import GObject, GstVideo
        cls.GObject = GObject
        cls.GstVideo = GstVideo

    def setUp(self):
        self.delay = DelayOpController(Path(sys.argv[1]).resolve())
        self.addCleanup(self.delay.close)
        self.directory = tempfile.TemporaryDirectory(prefix="opk-roi-")
        self.addCleanup(self.directory.cleanup)
        self.descriptor = write_test_opchain(self.directory.name, "roi", {
            "control-handle": self.delay.handle, "provided-payload-type": BOXES, "emit-box": True})
        model = Path(self.directory.name) / "model.json"
        model.write_text(json.dumps({"version": "2.0.0", "name": "test-image",
                                     "modelFile": "unused", "dynamicOutput": True,
                                     "inputTensors": [{"shape": [1, 8, 8, 3], "dataKind": "ImageRgbHwc"}]}))
        descriptor = json.loads(self.descriptor.read_text())
        descriptor["ops"] = [
            {"id": "opk-std-ops/controller/InferenceController", "attributes": {}},
            {"id": "opk-std-ops/image-preprocess/GenericImagePreprocess", "attributes": {}},
            {"id": "opk-test-qos-delay/inference/Inference", "attributes": {"modelDescriptor": str(model)}},
            *descriptor["ops"],
            {"id": "opk-std-ops/postprocess/GenericPostprocess", "attributes": {"parser": "DummyParser"}}]
        self.descriptor.write_text(json.dumps(descriptor))
        self.other_descriptor = write_test_opchain(self.directory.name, "other", {
            "provided-payload-type": BOXES, "emit-box": True})
        self.index = 0

    def pipeline(self, independent=False, active=True, extra="", embedding=False, tracked="infer", caps=None, roi=None, tracked_op="opk-test-qos-delay-Delay-0", after_tracker="", tracker_filter=None):
        prefix = f'opkinfer name=other opchain-path="{self.other_descriptor}" ! ' if independent else ""
        caps = caps or 'video/x-raw,format=BGRA,width=65,height=47,pixel-aspect-ratio=4/3,framerate=30/1'
        pipeline = self.Gst.parse_launch(
            'appsrc name=source is-live=true format=time '
            f'caps={caps} ! '
            f'{prefix}opkinfer name=infer active={str(active).lower()} opchain-path="{self.descriptor}" ! '
            f'{extra}opktracker name=tracker min-hits-to-confirm=1 use-kalman=false '
            f'input-producers=["{"other" if embedding else tracked}/{tracked_op}"] '
            f'embedding-producer-id="{"infer/opk-test-qos-delay-Delay-0" if embedding else ""}" ! '
            f'{after_tracker}opktracker name=unrelated min-hits-to-confirm=1 use-kalman=false '
            'input-producers=["other/opk-test-qos-delay-Delay-0"] ! '
            'opkcomm name=comm method=none ! appsink name=frames sync=false async=false wait-on-eos=false')
        self.addCleanup(release_pipeline, pipeline, self.Gst)
        if roi is not None:
            pipeline.get_by_name("infer").set_property("roi", roi)
        if tracker_filter is not None:
            pipeline.get_by_name("tracker").set_property("filter-script", str(tracker_filter))
        self.assertNotEqual(pipeline.set_state(self.Gst.State.PLAYING), self.Gst.StateChangeReturn.FAILURE)
        self.assertEqual(pipeline.get_state(5 * self.Gst.SECOND)[1], self.Gst.State.PLAYING)
        self.delay.set_delay(0)
        return pipeline

    def push(self, pipeline, pull=True, direct=False, expected_flow=None):
        info = self.GstVideo.VideoInfo.new_from_caps(pipeline.get_by_name("source").get_property("caps"))
        buffer = self.Gst.Buffer.new_allocate(None, info.size, None)
        buffer.memset(0, 19, buffer.get_size())
        buffer.pts = self.index * self.Gst.SECOND // 30
        buffer.duration = self.Gst.SECOND // 30
        self.index += 1
        source = pipeline.get_by_name("source")
        flow = source.get_static_pad("src").push(buffer) if direct else source.emit("push-buffer", buffer)
        self.assertEqual(flow, self.Gst.FlowReturn.OK if expected_flow is None else expected_flow)
        return self.pull(pipeline) if pull else None

    def pull(self, pipeline, expected_regions=None):
        sample = pipeline.get_by_name("frames").emit("try-pull-sample", 5 * self.Gst.SECOND)
        if sample is None:
            message = pipeline.get_bus().pop_filtered(self.Gst.MessageType.ERROR)
            self.fail(str(message.parse_error()) if message else "buffer timed out")
        buffer = sample.get_buffer()
        self.assertEqual(buffer.get_n_meta(self.GObject.type_from_name(
            "com_arm_opk_meta_FrameResultsAPI_v2")), 1)
        info = self.GstVideo.VideoInfo.new_from_caps(sample.get_caps())
        self.assertEqual(buffer.get_size(), info.size)
        self.assertEqual(buffer.extract_dup(0, buffer.get_size()), bytes([19]) * info.size)
        self.assertEqual(sample.get_caps(), pipeline.get_by_name("source").get_property("caps"))
        response = pipeline.get_by_name("comm").emit("serialize-results", buffer)
        self.assertEqual(response.get_value("status"), "ok")
        packet = decode(response.get_value("packet").get_data())
        self.assertTrue(packet.valid())
        identities = list(packet.for_each(FrameIdentityT))
        self.assertEqual(len(identities), 1)
        self.assertIsNotNone(identities[0].frameId)
        frames = [p.video for p in packet.for_each(FrameContextT) if p.video]
        regions = list(packet.for_each(InferenceRegionT))
        self.assertEqual(len(regions), expected_regions if expected_regions is not None else
                         1 + bool(pipeline.get_by_name("other")) + bool(pipeline.get_by_name("shadow")))
        self.assertEqual(len({p.layer.producer.instanceId for p in regions}), len(regions))
        for region in regions:
            matches = [f for f in frames if f.object.id == region.space.frameId]
            self.assertEqual(len(matches), 1)
            self.assertEqual((matches[0].originalWidth, matches[0].originalHeight), (info.width, info.height))
            self.assertEqual(matches[0].presentationTsNs, buffer.pts)
            self.assertIsNotNone(region.explicitlyConfigured)
        return packet

    def region(self, packet, producer="infer"):
        return next(p for p in packet.for_each(InferenceRegionT) if p.layer.producer.instanceId == (producer + "/@region").encode())

    def tracks(self, packet, producer="tracker"):
        return [t for p in packet.for_each(ObjectTracksT) if p.layer.producer.instanceId == f"{producer}/{producer}".encode() for t in (p.tracks or [])]

    def input_request(self, infer, value=None, source=None):
        request = self.Gst.Structure.new_empty("opk-input-request")
        request.set_value("port", "roi")
        request.set_value("operation", "get" if value is None else "set")
        if value is not None:
            request.set_value("value-json", value)
        if source is not None:
            for key, dimension in zip(("expected-source-width", "expected-source-height"), source):
                request.set_value(key, self.GObject.Value(self.GObject.TYPE_UINT, dimension))
        response = infer.emit("input-request", request)
        self.assertIsNotNone(response)
        return response

    def test_input_action_pending_reset_equivalent_units_and_atomic_source_guard(self):
        pipeline = self.pipeline()
        infer = pipeline.get_by_name("infer")
        session = self.tracks(self.push(pipeline))[0].identity.sessionId
        snapshot = self.input_request(infer)
        self.assertEqual(snapshot.get_value("status"), "snapshot")
        self.assertTrue(snapshot.get_value("source-known"))
        self.assertEqual((snapshot.get_value("source-width"), snapshot.get_value("source-height")), (65, 47))
        self.assertEqual(snapshot.get_value("producer-id"), "infer/@region")
        # Commit then reject before a buffer: rejection must not consume the pending reset.
        response = self.input_request(infer, ROI, (65, 47))
        self.assertEqual(response.get_value("status"), "accepted")
        self.assertEqual(json.loads(response.get_value("value-json")), json.loads(ROI))
        for value, source, code in ((PIXELS, None, "invalid-source"),
                                    (PIXELS, (66, 47), "source-mismatch"),
                                    (ROI, (65, 48), "source-mismatch"),
                                    ('{"x":0,"y":0,"width":1e-20,"height":1e-20}', None, "invalid-value"),
                                    ('{"x":64,"y":0,"width":2,"height":1,"units":"pixels"}', (65, 47), "invalid-value")):
            rejected = self.input_request(infer, value, source)
            self.assertEqual(rejected.get_value("error-code"), code)
            self.assertEqual(json.loads(infer.get_property("roi")), json.loads(ROI))
        packet = self.push(pipeline)
        changed = self.tracks(packet)[0].identity.sessionId
        self.assertNotEqual(changed, session)
        self.assertEqual(self.region(packet).space.extentWidth, 33)
        # Equivalent pixels are accepted canonically but must not reset the same image basis.
        accepted = self.input_request(infer, PIXELS, (65, 47))
        self.assertEqual(accepted.get_value("status"), "accepted")
        self.assertEqual(json.loads(accepted.get_value("value-json")), json.loads(PIXELS))
        self.assertEqual(self.tracks(self.push(pipeline))[0].identity.sessionId, changed)
        # Rejection with no pending change must not create one either.
        self.assertEqual(self.input_request(infer, ROI, (64, 47)).get_value("status"), "rejected")
        self.assertEqual(self.tracks(self.push(pipeline))[0].identity.sessionId, changed)
        self.delay.block_next_process()
        self.push(pipeline, pull=False)
        self.assertTrue(self.delay.wait_until_blocked())
        try:
            # Acceptance doesn't claim that the already in-flight frame used the new ROI.
            self.assertEqual(self.input_request(infer, "null").get_value("status"), "accepted")
        finally:
            self.delay.release_process()
        self.assertTrue(self.region(self.pull(pipeline)).explicitlyConfigured)
        self.assertFalse(self.region(self.push(pipeline)).explicitlyConfigured)
        pipeline.get_by_name("source").set_property("caps", self.Gst.Caps.from_string(
            "video/x-raw,format=BGRA,width=80,height=60,framerate=30/1"))
        self.push(pipeline)
        self.assertEqual(self.input_request(infer, PIXELS, (65, 47)).get_value("error-code"), "source-mismatch")
        self.assertEqual(infer.get_property("roi"), "null")
        self.assertEqual(self.input_request(infer, PIXELS, (80, 60)).get_value("status"), "accepted")
        self.assertIsNone(pipeline.get_bus().pop_filtered(self.Gst.MessageType.ERROR))

    def test_input_action_ready_rejection_preserves_startup_configuration_and_errors(self):
        pipeline = self.pipeline(roi=ROI)
        infer = pipeline.get_by_name("infer")
        self.push(pipeline)
        pipeline.set_state(self.Gst.State.READY)
        self.assertEqual(pipeline.get_state(5 * self.Gst.SECOND)[1], self.Gst.State.READY)
        snapshot = self.input_request(infer)
        self.assertFalse(snapshot.get_value("source-known"))
        self.assertEqual(json.loads(snapshot.get_value("value-json")), json.loads(ROI))
        self.assertEqual(self.input_request(infer, PIXELS, (65, 47)).get_value("error-code"), "source-unavailable")
        self.assertEqual(self.input_request(infer, "bad").get_value("error-code"), "invalid-value")
        self.assertNotEqual(pipeline.set_state(self.Gst.State.PLAYING), self.Gst.StateChangeReturn.FAILURE)
        self.delay.set_delay(0)
        self.assertTrue(self.region(self.push(pipeline)).explicitlyConfigured)
        pipeline.set_state(self.Gst.State.READY)
        self.assertEqual(pipeline.get_state(5 * self.Gst.SECOND)[1], self.Gst.State.READY)
        # Property startup errors remain fatal; neither GET nor a rejected action clears one.
        infer.set_property("roi", "bad")
        self.input_request(infer)
        self.assertEqual(self.input_request(infer, ROI).get_value("status"), "rejected")
        self.assertEqual(pipeline.set_state(self.Gst.State.PLAYING), self.Gst.StateChangeReturn.FAILURE)
        error = pipeline.get_bus().timed_pop_filtered(self.Gst.SECOND, self.Gst.MessageType.ERROR)
        self.assertIsNotNone(error)
        self.assertIn("Invalid startup ROI", error.parse_error()[0].message)
        pipeline.set_state(self.Gst.State.READY)
        pipeline.get_state(5 * self.Gst.SECOND)
        # A successful reset is configuration, so it clears the startup error without caps.
        self.assertEqual(self.input_request(infer, "null", (1, 1)).get_value("status"), "accepted")
        self.assertEqual(infer.get_property("roi"), "null")
        self.assertNotEqual(pipeline.set_state(self.Gst.State.PLAYING), self.Gst.StateChangeReturn.FAILURE)
        self.delay.set_delay(0)
        self.assertFalse(self.region(self.push(pipeline)).explicitlyConfigured)

    def test_atomic_snapshot_inflight_aba_and_unrelated_history(self):
        pipeline = self.pipeline(independent=True)
        infer = pipeline.get_by_name("infer")
        initial = self.push(pipeline)
        session = self.tracks(initial)[0].identity.sessionId
        unrelated = self.tracks(initial, "unrelated")[0].identity.sessionId
        self.delay.block_next_process()
        self.push(pipeline, pull=False)
        self.assertTrue(self.delay.wait_until_blocked())
        try:
            infer.set_property("roi", ROI)
            infer.set_property("roi", "null")
        finally:
            self.delay.release_process()
        old = self.pull(pipeline)
        self.assertFalse(self.region(old).explicitlyConfigured)
        self.assertEqual(self.tracks(old)[0].identity.sessionId, session)
        changed = self.push(pipeline)
        self.assertNotEqual(self.tracks(changed)[0].identity.sessionId, session)
        self.assertEqual(self.tracks(changed, "unrelated")[0].identity.sessionId, unrelated)
        session = self.tracks(changed)[0].identity.sessionId
        infer.set_property("roi", FULL)
        explicit = self.push(pipeline)
        self.assertTrue(self.region(explicit).explicitlyConfigured)
        self.assertEqual(self.tracks(explicit)[0].identity.sessionId, session)
        infer.set_property("roi", ROI)
        crop = self.region(self.push(pipeline)).space
        self.assertEqual((crop.originX, crop.originY, crop.extentWidth, crop.extentHeight), (16, 12, 33, 23))
        accepted = infer.get_property("roi")
        for invalid in ('{"x":0,"x":0,"y":0,"width":1,"height":1}', '[]', '{"x":0,"y":0,"width":1e-20,"height":1e-20}'):
            infer.set_property("roi", invalid)
            self.assertEqual(infer.get_property("roi"), accepted)
        self.assertTrue(self.region(self.push(pipeline)).explicitlyConfigured)
        pipeline.set_state(self.Gst.State.READY)
        self.assertEqual(pipeline.get_state(5 * self.Gst.SECOND)[1], self.Gst.State.READY)
        self.assertEqual(infer.get_property("roi"), accepted)
        pipeline.set_state(self.Gst.State.PLAYING)
        self.delay.set_delay(0)
        self.assertTrue(self.region(self.push(pipeline)).explicitlyConfigured)

    def test_manual_and_learned_cadence_publish_changed_roi_before_tracker_progress(self):
        for mode, stride in (("manual", 3), ("automatic", 2)):
            with self.subTest(mode=mode):
                pipeline = self.pipeline(independent=True)
                infer = pipeline.get_by_name("infer")
                self.push(pipeline)  # Negotiate caps before selecting the cadence.
                infer.set_property("adaptive-enabled", True)
                if mode == "manual":
                    infer.set_property("manual-inference-n", stride)
                else:
                    # Two real occupied windows teach N=2 while inference is in flight.
                    self.delay.block_next_process()
                    self.push(pipeline, pull=False)
                    try:
                        self.assertTrue(self.delay.wait_until_blocked())
                        start = self.Gst.util_get_timestamp()
                        for window in range(2):
                            end = start + (window + 1) * self.Gst.SECOND
                            time.sleep(max(0, (end - self.Gst.util_get_timestamp()) / self.Gst.SECOND) + .02)
                            sample = self.Gst.Structure.new_from_string(
                                f'opk-video-input-fps, buffer-count=(guint64)0, '
                                f'window-start=(guint64){start + window * self.Gst.SECOND}, '
                                f'window-end=(guint64){end}')
                            self.assertTrue(infer.get_static_pad("src").send_event(
                                self.Gst.Event.new_custom(self.Gst.EventType.CUSTOM_UPSTREAM, sample)))
                        self.assertEqual(infer.get_property("current-inference-n"), stride)
                    finally:
                        self.delay.release_process()
                    self.pull(pipeline)

                selected = self.push(pipeline)  # Each new stride starts with inference.
                completed = self.delay.completed_executions()
                session = self.tracks(selected)[0].identity.sessionId
                unrelated = self.tracks(selected, "unrelated")[0].identity.sessionId
                frame_id = next(selected.for_each(FrameIdentityT)).frameId
                infer.set_property("roi", ROI)
                for skipped in range(1, stride):
                    packet = self.push(pipeline)
                    self.assertEqual(self.delay.completed_executions(), completed)
                    self.assertEqual(next(packet.for_each(FrameIdentityT)).frameId, frame_id + skipped)
                    region = self.region(packet)
                    self.assertTrue(region.explicitlyConfigured)
                    self.assertEqual((region.space.originX, region.space.originY,
                                      region.space.extentWidth, region.space.extentHeight), (16, 12, 33, 23))
                    self.assertEqual(self.tracks(packet), [])  # Reset arrived before this skipped frame.
                    self.assertEqual(self.tracks(packet, "unrelated")[0].identity.sessionId, unrelated)
                resumed = self.push(pipeline)
                self.assertEqual(self.delay.completed_executions(), completed + 1)
                self.assertEqual(next(resumed.for_each(FrameIdentityT)).frameId, frame_id + stride)
                self.assertNotEqual(self.tracks(resumed)[0].identity.sessionId, session)
                self.assertEqual(self.tracks(resumed, "unrelated")[0].identity.sessionId, unrelated)
                release_pipeline(pipeline, self.Gst)

    @unittest.skipUnless(PYTHON_OPS_ENABLED, PYTHON_OPS_REASON)
    def test_filter_roi_and_tracker_preserve_one_packet_identity_and_filter_errors(self):
        script = Path(self.directory.name) / "filter.py"
        script.write_text('''from open_perception_kit.fb.open_perception_kit.metadata.FrameContext import FrameContextT
def filter_candidates(candidates, context, *, keep: bool = True):
    frames = context.payloads(FrameContextT, producer="other/opk-test-qos-delay-Delay-0")
    assert len(frames) == 1 and frames[0].video.object.id > 0
    assert all(item.value.box.space.frameId == frames[0].video.object.id for item in candidates)
    return [item.key for item in candidates] if keep else []
''')
        descriptor = json.loads(self.descriptor.read_text())
        for operation in descriptor["ops"]:
            operation["loopId"] = 1
        descriptor["ops"][0]["instanceId"] = "crop"
        descriptor["ops"][0]["attributes"] = {
            "sourceProducer": "other/opk-test-qos-delay-Delay-0", "filter": {"script": str(script)}}
        self.descriptor.write_text(json.dumps(descriptor))
        pipeline = self.pipeline(independent=True, tracked="other")
        infer = pipeline.get_by_name("infer")
        packet = self.push(pipeline)
        self.assertEqual(next(packet.for_each(FrameIdentityT)).frameId, 0)
        session = self.tracks(packet)[0].identity.sessionId
        infer.set_property("roi", ROI)
        packet = self.push(pipeline)
        self.assertEqual(next(packet.for_each(FrameIdentityT)).frameId, 1)
        # The detector is unchanged, but this active filter's input basis changed.
        self.assertNotEqual(self.tracks(packet)[0].identity.sessionId, session)
        self.assertTrue(self.region(packet).explicitlyConfigured)
        inferred = next(p for p in packet.for_each(BoxDetectionsT)
                        if p.layer.producer.instanceId == b"infer/opk-test-qos-delay-Delay-0")
        space = inferred.detections[0].box.space
        # The controller truncates the fractional detection crop, then intersects the ROI.
        self.assertEqual((space.originX, space.originY, space.extentWidth, space.extentHeight), (16, 12, 32, 22))
        self.assertFalse(infer.emit("set-detection-filter", "crop", str(script), '{"keep":false}'))
        packet = self.push(pipeline)
        self.assertEqual(next(packet.for_each(FrameIdentityT)).frameId, 2)
        self.assertTrue(any(p.sourceProducer == b"other/opk-test-qos-delay-Delay-0" and len(p.filteredObjectIds)
                            for p in packet.for_each(FilteredDetectionsT)))
        self.assertFalse(any(t.sample.state == TrackObservationState.Observed for t in self.tracks(packet)))
        self.assertFalse(infer.emit("set-detection-filter", "crop", str(script), '{"keep":true}'))
        packet = self.push(pipeline)
        self.assertEqual(next(packet.for_each(FrameIdentityT)).frameId, 3)
        self.assertTrue(any(t.sample.state == TrackObservationState.Observed for t in self.tracks(packet)))
        infer.set_property("adaptive-enabled", True)
        infer.set_property("manual-inference-n", 2)
        self.push(pipeline)
        self.assertFalse(infer.emit("set-detection-filter", "crop", str(script), '{"keep":false}'))
        skipped = self.push(pipeline)
        self.assertEqual(next(skipped.for_each(FrameIdentityT)).frameId, 5)
        self.assertEqual(list(skipped.for_each(FilteredDetectionsT)), [])
        # A skipped filter has no decision for this frame; the original upstream boxes remain usable.
        self.assertTrue(any(t.sample.state == TrackObservationState.Observed for t in self.tracks(skipped)))
        selected = self.push(pipeline)
        self.assertEqual(next(selected.for_each(FrameIdentityT)).frameId, 6)
        self.assertTrue(any(len(p.filteredObjectIds) for p in selected.for_each(FilteredDetectionsT)))
        self.assertFalse(any(t.sample.state == TrackObservationState.Observed for t in self.tracks(selected)))
        self.assertFalse(infer.emit("set-detection-filter", "crop", str(script), '{"keep":true}'))
        failing = Path(self.directory.name) / "failing_filter.py"
        failing.write_text(
            'def filter_candidates(candidates, context):\n    raise RuntimeError("combined filter failure")\n')
        self.assertFalse(pipeline.get_by_name("tracker").emit("set-detection-filter", "input", str(failing), '{}'))
        self.push(pipeline, pull=False)
        error = pipeline.get_bus().timed_pop_filtered(5 * self.Gst.SECOND, self.Gst.MessageType.ERROR)
        self.assertIsNotNone(error)
        self.assertIn("combined filter failure", error.parse_error()[0].message)

    @unittest.skipUnless(PYTHON_OPS_ENABLED, PYTHON_OPS_REASON)
    def test_middle_filter_roi_clears_predictions_on_first_exclusion_and_later_keep_all(self):
        script = Path(self.directory.name) / "middle_filter.py"
        script.write_text('def filter_candidates(candidates, context, *, keep: bool = False):\n'
                          '    return [item.key for item in candidates] if keep else []\n')
        descriptor = json.loads(self.descriptor.read_text())
        for operation in descriptor["ops"]:
            operation["loopId"] = 1
        descriptor["ops"][0]["instanceId"] = "crop"
        descriptor["ops"][0]["attributes"] = {
            "sourceProducer": "other/opk-test-qos-delay-Delay-0", "filter": {"script": str(script)}}
        self.descriptor.write_text(json.dumps(descriptor))
        # No eligible crop means no callback and no historical FilteredDetections record.
        pipeline = self.pipeline(independent=True, tracked="other",
                                 roi='{"x":0,"y":0,"width":0.1,"height":0.1}')
        initial = self.push(pipeline)
        self.assertEqual(list(initial.for_each(FilteredDetectionsT)), [])
        original_session = self.tracks(initial)[0].identity.sessionId
        infer = pipeline.get_by_name("infer")
        infer.set_property("roi", ROI)
        changed = self.push(pipeline)
        self.assertTrue(any(len(item.filteredObjectIds) for item in changed.for_each(FilteredDetectionsT)))
        self.assertEqual(self.tracks(changed), [])
        self.assertTrue(any(item.layer.producer.instanceId == b"other/opk-test-qos-delay-Delay-0"
                            for item in changed.for_each(BoxDetectionsT)))

        self.assertFalse(infer.emit("set-detection-filter", "crop", str(script), '{"keep":true}'))
        kept = self.push(pipeline)
        self.assertEqual(list(kept.for_each(FilteredDetectionsT)), [])
        kept_session = self.tracks(kept)[0].identity.sessionId
        self.assertNotEqual(kept_session, original_session)
        infer.set_property("roi", '{"x":0.25,"y":0.25,"width":0.25,"height":0.5}')
        kept_after_change = self.push(pipeline)
        self.assertEqual(list(kept_after_change.for_each(FilteredDetectionsT)), [])
        self.assertNotEqual(self.tracks(kept_after_change)[0].identity.sessionId, kept_session)

    @unittest.skipUnless(PYTHON_OPS_ENABLED, PYTHON_OPS_REASON)
    def test_upstream_filter_scope_invalidates_cascade_without_touching_raw_source(self):
        script = Path(self.directory.name) / "keep_filter.py"
        script.write_text('def filter_candidates(candidates, context):\n    return [item.key for item in candidates]\n')
        descriptor = json.loads(self.descriptor.read_text())
        for operation in descriptor["ops"]:
            operation["loopId"] = 1
        descriptor["ops"][0]["instanceId"] = "crop"
        descriptor["ops"][0]["attributes"] = {"sourceProducer": "other/opk-test-qos-delay-Delay-0"}
        consumer = Path(self.directory.name) / "cascade_state.py"
        consumer.write_text('''import json
from open_perception_kit.guest import external_key
count = 0
def process(env, tensors, context):
    global count
    count = 1 if context.inputs_invalidated else count + 1
    env.add(external_key("com.arm.test.cascade-filter.v1"), json.dumps([count, context.inputs_invalidated]).encode())
''')
        shadow = json.loads(json.dumps(descriptor))
        shadow["ops"][-2]["attributes"].pop("control-handle")
        shadow["ops"][-1] = {"id": "opk-python-ops/postprocess/PythonScript", "loopId": 1,
                             "attributes": {"script": str(consumer)}}
        shadow_path = Path(self.directory.name) / "opchain-cascade.json"
        shadow_path.write_text(json.dumps(shadow))
        descriptor["ops"][0]["attributes"]["filter"] = {"script": str(script)}
        self.descriptor.write_text(json.dumps(descriptor))
        pipeline = self.pipeline(independent=True, extra=f'opkinfer name=shadow opchain-path="{shadow_path}" ! ')

        def state():
            return [json.loads(bytes(value)) for value in self.push(pipeline).for_each(external_key("com.arm.test.cascade-filter.v1"))]
        self.assertEqual(state(), [[1, True]])
        self.assertEqual(state(), [[2, False]])
        infer = pipeline.get_by_name("infer")
        infer.set_property("roi", ROI)
        self.assertEqual(state(), [[1, True]])
        self.assertEqual(state(), [[2, False]])
        infer.set_property(
            "input-bindings", json.dumps([{"consumerId": "crop", "inputId": "input", "payloadType": BOXES, "producerId": ""}]))
        self.assertEqual(state(), [[1, True]])
        infer.set_property("roi", FULL)
        self.assertEqual(state(), [[2, False]])

    @unittest.skipUnless(PYTHON_OPS_ENABLED, PYTHON_OPS_REASON)
    def test_tracker_filter_output_invalidation_uses_effective_policy_and_reaches_consumer(self):
        script = Path(self.directory.name) / "tracker_filter.py"
        script.write_text('def filter_candidates(candidates, context):\n    return [item.key for item in candidates]\n')
        consumer = Path(self.directory.name) / "filter_consumer.py"
        consumer.write_text('''import json
from open_perception_kit.guest import external_key
count = 0
def process(env, tensors, context):
    global count
    count = 1 if context.inputs_invalidated else count + 1
    env.add(external_key("com.arm.test.filter-invalidation.v1"),
            json.dumps([count, context.inputs_invalidated]).encode())
''')
        shadow = Path(self.directory.name) / "opchain-filter-consumer.json"
        shadow.write_text(json.dumps({"version": "3.2.0", "name": "filter-consumer",
                                      "description": "Observe tracker filter invalidation", "ops": [{
                                          "id": "opk-python-ops/intermediate-process/PythonScript", "instanceId": "consumer",
                                          "attributes": {"script": str(consumer), "requiredInputs": [{"inputId": "input",
                                                                                                      "payloadType": "open_perception_kit.metadata.FilteredDetections",
                                                                                                      "producerId": "tracker/tracker/input"}]}}]}))
        for mode in ("none", "startup", "runtime", "disabled"):
            with self.subTest(mode=mode):
                pipeline = self.pipeline(
                    tracker_filter=script if mode in ("startup", "disabled") else None,
                    after_tracker=f'opkinfer name=shadow auto-activate-model-dependencies=false opchain-path="{shadow}" ! ')
                tracker = pipeline.get_by_name("tracker")
                if mode in ("runtime", "disabled"):
                    self.assertFalse(tracker.emit("set-detection-filter", "input",
                                                  str(script) if mode == "runtime" else "", '{}'))

                def state(packet):
                    return [json.loads(bytes(value)) for value in packet.for_each(
                        external_key("com.arm.test.filter-invalidation.v1"))]

                self.assertEqual(state(self.push(pipeline)), [[1, True]])
                self.assertEqual(state(self.push(pipeline)), [[2, False]])
                delivered = []

                def observe(_pad, probe):
                    event = probe.get_event()
                    if event.type == self.Gst.EventType.CUSTOM_DOWNSTREAM_STICKY:
                        delivered.append(event.get_structure().to_string())
                    return self.Gst.PadProbeReturn.OK

                tracker.get_static_pad("src").add_probe(self.Gst.PadProbeType.EVENT_DOWNSTREAM, observe)
                pipeline.get_by_name("infer").set_property("roi", ROI)
                active_filter = mode in ("startup", "runtime")
                self.assertEqual(state(self.push(pipeline)), [[1, True]] if active_filter else [[3, False]])
                self.assertEqual(any("tracker/tracker/input" in event and "FilteredDetections" in event
                                     for event in delivered), active_filter)
                # Source-basis resets must use the same output identity and policy selection.
                delivered.clear()
                pipeline.get_by_name("source").set_property("caps", self.Gst.Caps.from_string(
                    'video/x-raw,format=BGRA,width=65,height=47,pixel-aspect-ratio=1/1,framerate=30/1'))
                self.push(pipeline)
                self.assertEqual(any("tracker/tracker/input" in event and "FilteredDetections" in event
                                     for event in delivered), active_filter)
                release_pipeline(pipeline, self.Gst)

    def test_valve_forwards_region_reset_while_dropping_buffers(self):
        for queued in (False, True):
            with self.subTest(queued=queued):
                pipeline = self.pipeline(extra=('queue ! ' if queued else '') +
                                         'valve name=gate drop-mode=forward-sticky-events ! ')
                session = self.tracks(self.push(pipeline))[0].identity.sessionId
                gate = pipeline.get_by_name("gate")
                gate.set_property("drop", True)
                arrived, idle = threading.Event(), threading.Event()
                pad = gate.get_static_pad("sink")

                def observe(_pad, _info):
                    arrived.set()
                    return self.Gst.PadProbeReturn.REMOVE

                def drained(_pad, _info):
                    idle.set()
                    return self.Gst.PadProbeReturn.REMOVE

                pad.add_probe(self.Gst.PadProbeType.BUFFER, observe)
                pipeline.get_by_name("infer").set_property("roi", ROI)
                self.push(pipeline, pull=False)
                self.assertTrue(arrived.wait(5))
                pad.add_probe(self.Gst.PadProbeType.IDLE, drained)
                self.assertTrue(idle.wait(5))
                self.assertIsNone(pipeline.get_by_name("frames").emit("try-pull-sample", 0))
                gate.set_property("drop", False)
                self.assertNotEqual(self.tracks(self.push(pipeline))[0].identity.sessionId, session)
                release_pipeline(pipeline, self.Gst)

    def test_nested_bins_use_concrete_region_identity_for_dependencies(self):
        collision = json.loads(self.other_descriptor.read_text())
        collision["ops"][0]["instanceId"] = "infer"
        collision_path = Path(self.directory.name) / "opchain-collision.json"
        collision_path.write_text(json.dumps(collision))
        descriptor = json.loads(self.descriptor.read_text())
        descriptor["ops"][-2]["attributes"].update({
            "required-payload-type": "open_perception_kit.metadata.InferenceRegion",
            "required-producer": "left/infer/@region"})
        self.descriptor.write_text(json.dumps(descriptor))
        pipeline = self.Gst.parse_launch(
            'appsrc name=source is-live=true format=time '
            'caps=video/x-raw,format=BGRA,width=65,height=47,framerate=30/1 ! '
            f'opkinfer name=opowner infer-id=left opchain-path="{collision_path}" ! '
            f'bin.( name=left opkinfer name=infer infer-id=left-model opchain-path="{self.other_descriptor}" ) ! '
            f'bin.( name=right opkinfer name=infer infer-id=right-model opchain-path="{self.descriptor}" ) ! '
            f'opkinfer name=collector opchain-path="{self.other_descriptor}" ! '
            'opkcomm name=comm method=none ! appsink name=frames sync=false async=false wait-on-eos=false')
        self.addCleanup(release_pipeline, pipeline, self.Gst)
        registrations = []

        def registration(_pad, probe):
            event = probe.get_event()
            structure = event.get_structure()
            if structure and structure.get_name() == "opk-model-register" and structure.get_string("element-name") == "collector":
                registrations.append(structure.to_string())
            return self.Gst.PadProbeReturn.OK

        pipeline.get_by_name("collector").get_static_pad("src").add_probe(
            self.Gst.PadProbeType.EVENT_DOWNSTREAM, registration)
        self.assertNotEqual(pipeline.set_state(self.Gst.State.PLAYING), self.Gst.StateChangeReturn.FAILURE)
        self.delay.set_delay(0)
        self.push(pipeline, pull=False)
        packet = self.pull(pipeline, expected_regions=4)
        self.assertTrue(any(p.layer.producer.instanceId == b"left/infer" for p in packet.for_each(BoxDetectionsT)))
        self.assertFalse(self.region(packet, "left/infer").explicitlyConfigured)
        self.assertFalse(self.region(packet, "right/infer").explicitlyConfigured)
        self.assertIn("left/infer", registrations[-1])
        self.assertIn("right/infer", registrations[-1])
        delivered = []

        def observe(_pad, probe):
            event = probe.get_event()
            if event.type == self.Gst.EventType.CUSTOM_DOWNSTREAM_STICKY:
                delivered.append(event.get_structure().to_string())
            return self.Gst.PadProbeReturn.OK

        pipeline.get_by_name("right").get_by_name("infer").get_static_pad("src").add_probe(
            self.Gst.PadProbeType.EVENT_DOWNSTREAM, observe)
        pipeline.get_by_name("left").get_by_name("infer").set_property("roi", ROI)
        self.push(pipeline, pull=False)
        packet = self.pull(pipeline, expected_regions=4)
        self.assertTrue(self.region(packet, "left/infer").explicitlyConfigured)
        self.assertFalse(self.region(packet, "right/infer").explicitlyConfigured)
        self.assertIn('left/infer', ' '.join(delivered))
        self.assertIn('right-model/opk-test-qos-delay-Delay-0', ' '.join(delivered))
        self.assertNotIn('right/infer', ' '.join(delivered))

    def test_width_only_and_height_only_changes_reset_only_affected_tracker(self):
        pipeline = self.pipeline(independent=True)
        infer = pipeline.get_by_name("infer")
        initial = self.push(pipeline)
        session = self.tracks(initial)[0].identity.sessionId
        unrelated = self.tracks(initial, "unrelated")[0].identity.sessionId
        for width, height, extents in ((.5, .5, (33, 23)), (.25, .5, (17, 23)), (.25, .125, (17, 6))):
            with self.subTest(width=width, height=height):
                requested = {"x": .25, "y": .25, "width": width, "height": height}
                infer.set_property("roi", json.dumps(requested))
                self.assertEqual(json.loads(infer.get_property("roi")), requested)
                packet = self.push(pipeline)
                region = self.region(packet)
                self.assertTrue(region.explicitlyConfigured)
                self.assertEqual((region.space.originX, region.space.originY), (16, 12))
                self.assertEqual((region.space.extentWidth, region.space.extentHeight), extents)
                next_session = self.tracks(packet)[0].identity.sessionId
                self.assertNotEqual(next_session, session)
                self.assertEqual(self.tracks(packet, "unrelated")[0].identity.sessionId, unrelated)
                session = next_session
                infer.set_property("roi", json.dumps(requested))
                self.assertEqual(self.tracks(self.push(pipeline))[0].identity.sessionId, session)
        self.assertEqual((self.region(initial).space.extentWidth, self.region(initial).space.extentHeight), (65, 47))

    def test_precontroller_publisher_survives_local_roi_but_not_source_basis(self):
        descriptor = json.loads(self.descriptor.read_text())
        descriptor["ops"].insert(0, {"id": "opk-test-qos-delay/intermediate-process/Delay", "instanceId": "independent",
                                     "attributes": {"provided-payload-type": BOXES, "emit-box": True}})
        # Preserve the image publisher's address despite the additional same-class Op.
        descriptor["ops"][-2]["instanceId"] = "opk-test-qos-delay-Delay-0"
        self.descriptor.write_text(json.dumps(descriptor))
        pipeline = self.pipeline(tracked_op="independent")
        infer = pipeline.get_by_name("infer")
        session = self.tracks(self.push(pipeline))[0].identity.sessionId
        invalidations = []

        def observe(_pad, probe):
            event = probe.get_event()
            if event.type == self.Gst.EventType.CUSTOM_DOWNSTREAM_STICKY and event.get_structure().get_name().startswith("opk-results-invalidated."):
                invalidations.append(event.get_structure().to_string())
            return self.Gst.PadProbeReturn.OK

        infer.get_static_pad("src").add_probe(self.Gst.PadProbeType.EVENT_DOWNSTREAM, observe)
        infer.set_property("roi", ROI)
        self.assertEqual(self.tracks(self.push(pipeline))[0].identity.sessionId, session)
        self.assertEqual(len(invalidations), 2)  # Region and box addresses have distinct slots.
        self.assertNotIn("infer/independent", " ".join(invalidations))
        self.assertIn("infer/opk-test-qos-delay-Delay-0", " ".join(invalidations))
        # Both causes are pending: source-basis scope must dominate the local ROI.
        infer.set_property("roi", "null")
        pipeline.get_by_name("source").set_property("caps", self.Gst.Caps.from_string(
            "video/x-raw,format=BGRA,width=65,height=47,pixel-aspect-ratio=1/1,framerate=30/1"))
        self.assertNotEqual(self.tracks(self.push(pipeline))[0].identity.sessionId, session)
        self.assertEqual(len(invalidations), 5)
        self.assertIn("infer/independent", " ".join(invalidations[2:]))

    @unittest.skipUnless(PYTHON_OPS_ENABLED, PYTHON_OPS_REASON)
    def test_python_cache_invalidation_survives_inactive_and_qos_without_geometry_change(self):
        upstream = json.loads(self.descriptor.read_text())
        upstream["ops"][-2]["attributes"].pop("control-handle")
        self.other_descriptor.write_text(json.dumps(upstream))
        script = Path(self.directory.name) / "cache.py"
        script.write_text('''from open_perception_kit.guest import external_key
import json
observations = []
def process(env, tensors, context):
    if context.inputs_invalidated:
        observations.clear()
    observations.append(1)
    assert context.image["width"] == context.image["frame_width"] == 65
    assert context.image["height"] == context.image["frame_height"] == 47
    assert context.input_producers["input"] == "other/opk-test-qos-delay-Delay-0"
    env.add(external_key("com.arm.test.invalidation.v1"),
            json.dumps([len(observations), context.inputs_invalidated]).encode())
''')
        descriptor = json.loads(self.descriptor.read_text())
        descriptor["ops"][-1] = {"id": "opk-python-ops/postprocess/PythonScript", "instanceId": "cache",
                                 "attributes": {"script": str(script), "requiredInputs": [{"inputId": "input",
                                                                                           "payloadType": BOXES, "producerId": "other/opk-test-qos-delay-Delay-0"}]}}
        self.descriptor.write_text(json.dumps(descriptor))
        pipeline = self.pipeline(independent=True)
        infer = pipeline.get_by_name("infer")
        other = pipeline.get_by_name("other")

        def observations():
            return [json.loads(bytes(value)) for value in self.push(pipeline).for_each(
                external_key("com.arm.test.invalidation.v1"))]

        self.assertEqual(observations(), [[1, True]])
        self.assertEqual(observations(), [[2, False]])

        infer.set_property("active", False)
        other.set_property("roi", ROI)
        self.assertEqual(observations(), [])
        infer.set_property("active", True)
        infer.set_property("qos-enabled", True)
        self.assertTrue(infer.get_static_pad("src").send_event(self.Gst.Event.new_qos(
            self.Gst.QOSType.UNDERFLOW, 1.0, 3600 * self.Gst.SECOND, 0)))
        other.set_property("roi", "null")
        self.assertEqual(observations(), [])
        infer.set_property("qos-enabled", False)
        self.assertEqual(observations(), [[1, True]])
        self.assertEqual(observations(), [[2, False]])

        infer.set_property("adaptive-enabled", True)
        infer.set_property("manual-inference-n", 3)
        self.assertEqual(observations(), [[3, False]])
        other.set_property("roi", ROI)
        self.assertEqual(observations(), [])
        self.assertEqual(observations(), [])
        self.assertEqual(observations(), [[1, True]])

    def test_units_switch_preserves_equivalent_geometry_and_pixel_readback_across_ready(self):
        pipeline = self.pipeline(independent=True, roi=ROI)
        infer = pipeline.get_by_name("infer")
        initial = self.push(pipeline)
        session = self.tracks(initial)[0].identity.sessionId
        unrelated = self.tracks(initial, "unrelated")[0].identity.sessionId
        for requested in (PIXELS, ROI, json.dumps({**json.loads(ROI), "units": "normalized"}), PIXELS):
            infer.set_property("roi", requested)
            expected = json.loads(requested)
            if expected.get("units") == "normalized":
                del expected["units"]
            self.assertEqual(json.loads(infer.get_property("roi")), expected)
            packet = self.push(pipeline)
            self.assertEqual(self.tracks(packet)[0].identity.sessionId, session)
            self.assertEqual(self.tracks(packet, "unrelated")[0].identity.sessionId, unrelated)
            space = self.region(packet).space
            self.assertEqual((space.originX, space.originY, space.extentWidth, space.extentHeight), (16, 12, 33, 23))
        accepted = infer.get_property("roi")
        self.assertTrue(all(type(value) is int for key, value in json.loads(accepted).items() if key != "units"))
        for changes in ({"units": "auto"}, {"units": None}, {"units": 1}, {"width": 50}, {"height": 36}, {"x": .5}):
            infer.set_property("roi", json.dumps({**json.loads(PIXELS), **changes}))
            self.assertEqual(infer.get_property("roi"), accepted)
            self.assertEqual(self.tracks(self.push(pipeline))[0].identity.sessionId, session)
        infer.set_property("roi", json.dumps({**json.loads(PIXELS), "width": 32}))
        changed = self.push(pipeline)
        self.assertNotEqual(self.tracks(changed)[0].identity.sessionId, session)
        self.assertEqual(self.tracks(changed, "unrelated")[0].identity.sessionId, unrelated)
        accepted = infer.get_property("roi")
        pipeline.set_state(self.Gst.State.READY)
        self.assertEqual(pipeline.get_state(5 * self.Gst.SECOND)[1], self.Gst.State.READY)
        self.assertEqual(infer.get_property("roi"), accepted)
        pipeline.set_state(self.Gst.State.PLAYING)
        self.delay.set_delay(0)
        space = self.region(self.push(pipeline)).space
        self.assertEqual((space.originX, space.originY, space.extentWidth, space.extentHeight), (16, 12, 32, 23))

        for reset in ("null", None):
            infer.set_property("roi", PIXELS)
            infer.set_property("roi", reset)
            self.assertEqual(infer.get_property("roi"), "null")
            region = self.region(self.push(pipeline))
            self.assertFalse(region.explicitlyConfigured)
            self.assertEqual((region.space.extentWidth, region.space.extentHeight), (65, 47))

    @unittest.skipUnless(PYTHON_OPS_ENABLED, PYTHON_OPS_REASON)
    def test_inactive_element_region_is_discoverable_and_invalidates_declared_python_consumer(self):
        region_type = "open_perception_kit.metadata.InferenceRegion"
        script = Path(self.directory.name) / "region_consumer.py"
        script.write_text('''from open_perception_kit.guest import external_key
def process(env, tensors, context):
    assert context.input_producers["region"] == "other/@region"
    env.add(external_key("com.arm.test.region-input.v1"), bytes([context.inputs_invalidated]))
''')
        descriptor = json.loads(self.descriptor.read_text())
        descriptor["ops"][-1] = {"id": "opk-python-ops/postprocess/PythonScript", "instanceId": "region-consumer",
                                 "attributes": {"script": str(script), "requiredInputs": [
                                     {"inputId": "region", "payloadType": region_type, "producerId": "other/@region"}]}}
        self.descriptor.write_text(json.dumps(descriptor))
        pipeline = self.pipeline(independent=True)
        other = pipeline.get_by_name("other")
        registrations = []

        def observe(_pad, probe):
            event = probe.get_event()
            structure = event.get_structure()
            if structure and structure.get_name() == "opk-model-register":
                registrations.append(structure.to_string())
            return self.Gst.PadProbeReturn.OK
        other.get_static_pad("src").add_probe(self.Gst.PadProbeType.EVENT_DOWNSTREAM, observe)
        other.set_property("active", False)
        self.assertTrue(any(region_type in entry for entry in registrations))

        def invalidated():
            packet = self.push(pipeline)
            self.assertIsNotNone(self.region(packet, "other"))
            self.assertFalse(other.get_property("active"))
            return [bytes(value) for value in packet.for_each(external_key("com.arm.test.region-input.v1"))]
        self.assertEqual(invalidated(), [b"\x01"])
        self.assertEqual(invalidated(), [b"\x00"])
        other.set_property("roi", ROI)
        self.assertEqual(invalidated(), [b"\x01"])
        self.assertEqual(invalidated(), [b"\x00"])
        other.set_property("roi", "null")
        self.assertEqual(invalidated(), [b"\x01"])
        other.set_property("roi", FULL)  # Same pixels, different published configuration.
        self.assertEqual(invalidated(), [b"\x01"])
        # The native action shares property invalidation, including explicitness-only changes.
        for value in ("null", FULL, ROI):
            self.assertEqual(self.input_request(other, value).get_value("status"), "accepted")
            self.assertEqual(invalidated(), [b"\x01"])
            self.assertEqual(invalidated(), [b"\x00"])

    def test_custom_tensor_writer_input_changes_reach_parser_and_tracker(self):
        upstream = json.loads(self.descriptor.read_text())
        upstream["ops"][-2]["attributes"].pop("control-handle")
        self.other_descriptor.write_text(json.dumps(upstream))
        descriptor = json.loads(self.descriptor.read_text())
        writer = descriptor["ops"][-2]
        writer["instanceId"] = "writer"
        writer["attributes"].pop("provided-payload-type")
        writer["attributes"].pop("emit-box")
        writer["attributes"].update({"replace-tensors-from-input": True, "box-output-tensor": True,
                                     "required-payload-type": BOXES, "required-producer": "other/opk-test-qos-delay-Delay-0"})
        descriptor["ops"][-1] = {"id": "opk-std-ops/postprocess/GenericPostprocess", "instanceId": "parsed",
                                 "attributes": {"parser": "YoloParser", "outputFormat": "cornerScoreClass", "applyNms": False}}
        self.descriptor.write_text(json.dumps(descriptor))
        pipeline = self.pipeline(independent=True, tracked_op="parsed")
        infer = pipeline.get_by_name("infer")
        first = self.push(pipeline)
        initial = self.tracks(first)[0].identity.sessionId
        unrelated = self.tracks(first, "unrelated")[0].identity.sessionId
        binding = {"consumerId": "writer", "inputId": "input", "payloadType": BOXES, "producerId": ""}
        infer.set_property("input-bindings", json.dumps([binding]))
        binding["producerId"] = "other/opk-test-qos-delay-Delay-0"
        infer.set_property("input-bindings", json.dumps([binding]))
        rebound = self.push(pipeline)
        current = self.tracks(rebound)[0].identity.sessionId
        self.assertNotEqual(current, initial)
        self.assertEqual(self.tracks(rebound, "unrelated")[0].identity.sessionId, unrelated)
        pipeline.get_by_name("other").set_property("roi", ROI)
        self.assertNotEqual(self.tracks(self.push(pipeline))[0].identity.sessionId, current)

    def test_caps_growth_rescales_normalized_but_preserves_pixel_request(self):
        for requested, expected in ((ROI, (33, 24, 65, 47)), (PIXELS, (16, 12, 33, 23))):
            with self.subTest(roi=requested):
                pipeline = self.pipeline(roi=requested)
                infer = pipeline.get_by_name("infer")
                session = self.tracks(self.push(pipeline))[0].identity.sessionId
                accepted = infer.get_property("roi")
                pipeline.get_by_name("source").set_property("caps", self.Gst.Caps.from_string(
                    "video/x-raw,format=BGRA,width=130,height=94,framerate=30/1"))
                packet = self.push(pipeline)
                space = self.region(packet).space
                self.assertEqual((space.originX, space.originY, space.extentWidth, space.extentHeight), expected)
                self.assertEqual(infer.get_property("roi"), accepted)
                self.assertNotEqual(self.tracks(packet)[0].identity.sessionId, session)
                release_pipeline(pipeline, self.Gst)

    def test_pixel_roi_accepted_before_caps_fails_negotiation_if_out_of_bounds(self):
        pipeline = self.pipeline(active=False, roi='{"x":0,"y":0,"width":66,"height":47,"units":"pixels"}')
        infer = pipeline.get_by_name("infer")
        accepted = infer.get_property("roi")
        self.assertEqual(json.loads(accepted)["width"], 66)
        self.push(pipeline, pull=False)
        message = pipeline.get_bus().timed_pop_filtered(5 * self.Gst.SECOND, self.Gst.MessageType.ERROR)
        self.assertIsNotNone(message)
        self.assertIn("roi", message.parse_error()[0].message)
        self.assertEqual(infer.get_property("roi"), accepted)
        self.assertIsNone(pipeline.get_by_name("frames").emit("try-pull-sample", 0))

    def test_inactive_and_active_qos_buffers_advance_tracker(self):
        pipeline = self.pipeline(
            active=False, extra=f'opkinfer name=shadow active=false opchain-path="{self.other_descriptor}" ! ')
        infer = pipeline.get_by_name("infer")
        packet = self.push(pipeline)
        self.assertEqual(len(list(packet.for_each(ObjectTracksT))), 2)
        self.assertEqual(self.tracks(packet), [])
        self.assertFalse(self.region(packet).explicitlyConfigured)
        infer.set_property("active", True)
        observed = self.push(pipeline)
        session = self.tracks(observed)[0].identity.sessionId
        self.assertEqual(self.tracks(observed)[0].sample.frameIndex, 2)
        infer.set_property("active", False)
        inactive = self.tracks(self.push(pipeline))[0]
        self.assertEqual(inactive.identity.sessionId, session)
        self.assertEqual(inactive.sample.state, TrackObservationState.Predicted)
        self.assertEqual(inactive.sample.frameIndex, 3)
        infer.set_property("active", True)
        infer.set_property("qos-enabled", True)
        self.assertTrue(infer.get_static_pad("src").send_event(self.Gst.Event.new_qos(
            self.Gst.QOSType.UNDERFLOW, 1.0, self.Gst.SECOND, 0)))
        predicted = self.tracks(self.push(pipeline))[0]
        self.assertEqual(predicted.identity.sessionId, session)
        self.assertEqual(predicted.sample.state, TrackObservationState.Predicted)
        self.assertEqual(predicted.sample.frameIndex, 4)
        infer.set_property("roi", ROI)
        self.assertEqual(self.tracks(self.push(pipeline)), [])  # Reset before the skipped buffer.

    def test_independent_upstream_producer_survives_inactive_inference(self):
        pipeline = self.pipeline(independent=True, active=False)
        first = self.tracks(self.push(pipeline), "unrelated")[0]
        second = self.tracks(self.push(pipeline), "unrelated")[0]
        self.assertEqual(second.sample.frameIndex, first.sample.frameIndex + 1)

    def test_invalid_startup_is_explicit_failure_even_when_inactive(self):
        infer = self.Gst.ElementFactory.make("opkinfer")
        self.addCleanup(release_pipeline, infer, self.Gst)
        infer.set_property("opchain-path", str(self.descriptor))
        infer.set_property("active", False)
        infer.set_property("roi", "malformed")
        self.assertEqual(infer.set_state(self.Gst.State.PAUSED), self.Gst.StateChangeReturn.FAILURE)

    def test_embedding_address_resets_history_even_with_embedding_matching_disabled(self):
        descriptor = json.loads(self.descriptor.read_text())
        descriptor["ops"][-2]["attributes"].update(
            {"provided-payload-type": "open_perception_kit.metadata.ObjectEmbeddings", "emit-box": False})
        self.descriptor.write_text(json.dumps(descriptor))
        pipeline = self.pipeline(independent=True, embedding=True)
        tracker = pipeline.get_by_name("tracker")
        self.assertFalse(tracker.get_property("use-embeddings"))
        first = self.push(pipeline)
        session = self.tracks(first)[0].identity.sessionId
        independent_session = self.tracks(first, "unrelated")[0].identity.sessionId
        pipeline.get_by_name("other").set_property("active", False)
        self.assertEqual(self.tracks(self.push(pipeline))[0].sample.state, TrackObservationState.Predicted)
        pipeline.get_by_name("infer").set_property("roi", ROI)
        reset = self.push(pipeline)
        self.assertEqual(self.tracks(reset), [])
        self.assertEqual(self.tracks(reset, "unrelated")[0].identity.sessionId, independent_session)
        pipeline.get_by_name("other").set_property("active", True)
        self.assertNotEqual(self.tracks(self.push(pipeline))[0].identity.sessionId, session)

    def test_caps_change_that_makes_roi_empty_fails_without_full_frame_fallback(self):
        for requested in ('{"x":0,"y":0,"width":0.1,"height":0.1}', PIXELS):
            with self.subTest(roi=requested):
                pipeline = self.pipeline(active=False, roi=requested)
                self.push(pipeline)
                infer = pipeline.get_by_name("infer")
                accepted = infer.get_property("roi")
                pipeline.get_by_name("source").set_property("caps", self.Gst.Caps.from_string(
                    "video/x-raw,format=BGRA,width=1,height=1,framerate=30/1"))
                self.push(pipeline, pull=False)
                message = pipeline.get_bus().timed_pop_filtered(5 * self.Gst.SECOND, self.Gst.MessageType.ERROR)
                self.assertIsNotNone(message)
                self.assertIn("roi", message.parse_error()[0].message)
                self.assertEqual(infer.get_property("roi"), accepted)
                self.assertIsNone(pipeline.get_by_name("frames").emit("try-pull-sample", 0))
                release_pipeline(pipeline, self.Gst)

    def test_same_size_caps_changes_invalidate_at_inactive_and_qos_boundaries(self):
        original = ('video/x-raw,format=NV12,width=65,height=47,pixel-aspect-ratio=4/3,colorimetry=bt601,framerate=30/1'
                    ',interlace-mode=interleaved,field-order=top-field-first')
        for changed in (original.replace('4/3', '1/1'), original.replace('bt601', 'bt709'),
                        original.replace('top-field-first', 'bottom-field-first')):
            for gap in ('inactive', 'qos'):
                with self.subTest(caps=changed, gap=gap):
                    pipeline = self.pipeline(caps=original)
                    infer = pipeline.get_by_name("infer")
                    session = self.tracks(self.push(pipeline))[0].identity.sessionId
                    invalidations = []

                    def observe(_pad, probe):
                        event = probe.get_event()
                        if event.type == self.Gst.EventType.CUSTOM_DOWNSTREAM_STICKY and event.get_structure().get_name().startswith("opk-results-invalidated."):
                            invalidations.append(True)
                        return self.Gst.PadProbeReturn.OK

                    infer.get_static_pad("src").add_probe(self.Gst.PadProbeType.EVENT_DOWNSTREAM, observe)
                    if gap == 'inactive':
                        infer.set_property("active", False)
                    else:
                        infer.set_property("qos-enabled", True)
                        self.assertTrue(infer.get_static_pad("src").send_event(self.Gst.Event.new_qos(
                            self.Gst.QOSType.UNDERFLOW, 1.0, 3600 * self.Gst.SECOND, 0)))
                    pipeline.get_by_name("source").set_property("caps", self.Gst.Caps.from_string(changed))
                    self.assertEqual(self.tracks(self.push(pipeline)), [])
                    self.assertEqual(len(invalidations), 2)
                    infer.set_property("active", True)
                    infer.set_property("qos-enabled", False)
                    next_session = self.tracks(self.push(pipeline))[0].identity.sessionId
                    self.assertNotEqual(next_session, session)
                    # Repeating equivalent negotiated caps must not reset the new history.
                    self.assertTrue(pipeline.get_by_name("source").get_static_pad("src").push_event(
                        self.Gst.Event.new_caps(self.Gst.Caps.from_string(changed))))
                    self.assertEqual(self.tracks(self.push(pipeline))[0].identity.sessionId, next_session)
                    self.assertEqual(len(invalidations), 2)
                    release_pipeline(pipeline, self.Gst)

    def test_audio_rejects_explicit_roi_at_negotiation(self):
        for requested in (FULL, PIXELS):
            with self.subTest(roi=requested):
                pipeline = self.Gst.parse_launch(
                    f'audiotestsrc num-buffers=1 ! opkinfer name=infer active=false opchain-path="{self.descriptor}" ! fakesink')
                self.addCleanup(release_pipeline, pipeline, self.Gst)
                pipeline.get_by_name("infer").set_property("roi", requested)
                pipeline.set_state(self.Gst.State.PLAYING)
                message = pipeline.get_bus().timed_pop_filtered(5 * self.Gst.SECOND, self.Gst.MessageType.ERROR)
                self.assertIsNotNone(message)
                self.assertIn("roi is not supported for audio", message.parse_error()[0].message)
                infer = pipeline.get_by_name("infer")
                snapshot = self.input_request(infer)
                self.assertFalse(snapshot.get_value("source-known"))
                self.assertEqual((snapshot.get_value("source-width"), snapshot.get_value("source-height")), (0, 0))
                # Rejected caps commit no media state; there is no negotiated source yet.
                self.assertEqual(self.input_request(infer, FULL).get_value("error-code"), "source-unavailable")
                self.assertEqual(json.loads(infer.get_property("roi")), json.loads(requested))
                self.assertEqual(self.input_request(infer, "null").get_value("status"), "accepted")
                release_pipeline(pipeline, self.Gst)

    def test_declared_dependency_and_binding_changes_reset_an_inactive_consumer(self):
        descriptor = json.loads(self.other_descriptor.read_text())
        descriptor["ops"][0]["attributes"].update({"required-payload-type": BOXES,
                                                   "required-producer": "infer/opk-test-qos-delay-Delay-0"})
        self.other_descriptor.write_text(json.dumps(descriptor))
        pipeline = self.pipeline(
            extra=f'opkinfer name=shadow opchain-path="{self.other_descriptor}" ! ', tracked="shadow")
        initial = self.tracks(self.push(pipeline))[0].identity.sessionId
        shadow = pipeline.get_by_name("shadow")
        shadow.set_property("active", False)
        pipeline.get_by_name("infer").set_property("roi", ROI)
        self.assertEqual(self.tracks(self.push(pipeline)), [])
        shadow.set_property("active", True)
        restarted = self.tracks(self.push(pipeline))[0].identity.sessionId
        self.assertNotEqual(restarted, initial)
        shadow.set_property("active", False)
        binding = [{"consumerId": "opk-test-qos-delay-Delay-0", "inputId": "input",
                    "payloadType": BOXES, "producerId": "unavailable"}]
        shadow.set_property("input-bindings", json.dumps(binding))
        self.assertEqual(self.tracks(self.push(pipeline)), [])
        shadow.set_property("active", True)
        independent = self.tracks(self.push(pipeline))[0].identity.sessionId
        shadow.set_property("active", False)
        pipeline.get_by_name("infer").set_property("roi", "null")
        self.assertEqual(self.tracks(self.push(pipeline))[0].identity.sessionId, independent)

    def test_flush_during_inflight_change_keeps_reset_pending(self):
        pipeline = self.pipeline()
        session = self.tracks(self.push(pipeline))[0].identity.sessionId
        self.delay.block_next_process()
        self.push(pipeline, pull=False)
        self.assertTrue(self.delay.wait_until_blocked())
        try:
            self.assertTrue(pipeline.send_event(self.Gst.Event.new_flush_start()))
            pipeline.get_by_name("infer").set_property("roi", ROI)
            stopped = []
            worker = threading.Thread(target=lambda: stopped.append(
                pipeline.send_event(self.Gst.Event.new_flush_stop(False))))
            worker.start()
        finally:
            self.delay.release_process()
        worker.join(5)
        self.assertFalse(worker.is_alive())
        self.assertEqual(stopped, [True])
        segment = self.Gst.Segment.new()
        segment.init(self.Gst.Format.TIME)
        self.assertTrue(pipeline.get_by_name("source").get_static_pad(
            "src").push_event(self.Gst.Event.new_segment(segment)))
        packet = self.push(pipeline)
        self.assertTrue(self.region(packet).explicitlyConfigured)
        self.assertNotEqual(self.tracks(packet)[0].identity.sessionId, session)

    def test_persistent_invalidation_delivery_failure_stops_flow(self):
        self.check_invalidation_delivery_failure()

    def test_queued_invalidation_rejection_propagates_error_on_next_push(self):
        self.check_invalidation_delivery_failure('queue name=boundary ! ')

    def check_invalidation_delivery_failure(self, extra=''):
        pipeline = self.pipeline(extra=extra)
        self.push(pipeline)
        sink = pipeline.get_by_name("frames").get_static_pad("sink")

        def reject_invalidation(pad, parent, event):
            if event.type == self.Gst.EventType.CUSTOM_DOWNSTREAM_STICKY and event.get_structure().get_name().startswith("opk-results-invalidated."):
                return False
            return pad.event_default(parent, event)

        sink.set_event_function_full(reject_invalidation)
        pipeline.get_by_name("infer").set_property("roi", ROI)
        self.push(pipeline, pull=False)
        if extra:
            # A queue accepts asynchronously. Its failed source push pauses the
            # task; the next upstream push receives that native flow error.
            source = pipeline.get_by_name("boundary").get_static_pad("src")
            deadline = time.monotonic() + 5
            while source.get_task_state() != self.Gst.TaskState.PAUSED and time.monotonic() < deadline:
                time.sleep(.001)
            self.assertEqual(source.get_task_state(), self.Gst.TaskState.PAUSED)
            self.assertEqual(source.get_last_flow_return(), self.Gst.FlowReturn.ERROR)
            self.push(pipeline, pull=False)
        message = pipeline.get_bus().timed_pop_filtered(5 * self.Gst.SECOND, self.Gst.MessageType.ERROR)
        self.assertIsNotNone(message)
        # Sticky delivery failure becomes a native failed buffer push; it must
        # not be misreported as recoverable flushing or permit the changed frame.
        self.assertIn("stream error", message.parse_error()[0].message.lower())
        self.assertIsNone(pipeline.get_by_name("frames").emit("try-pull-sample", 0))

    def test_tracker_replays_expanded_invalidation_after_deep_flush(self):
        for queued in (False, True):
            for producer in ("infer", "tracker"):
                with self.subTest(queued=queued, producer=producer):
                    self.check_deep_flush(queued, producer)

    def test_upstream_delta_then_local_change_before_buffer_preserves_both_without_replaying_old_delta(self):
        for queued in (False, True):
            with self.subTest(queued=queued):
                self.check_upstream_delta_then_local_change(queued)

    def check_upstream_delta_then_local_change(self, queued):
        extra = ('queue name=barrier ! ' if queued else '') + 'identity name=gate ! '
        pipeline = self.pipeline(independent=True, extra=extra)
        producer = "other/opk-test-qos-delay-Delay-0"
        upstream = pipeline.get_by_name("other").get_static_pad("src")
        emitted = []

        def capture(_pad, probe):
            event = probe.get_event()
            structure = event.get_structure()
            if structure and structure.get_name().startswith("opk-results-invalidated.slot."):
                if any(item.get_string("payload-type") == BOXES and item.get_string("producer-id") == producer
                       for item in structure.get_value("outputs")):
                    emitted.append(event.copy())
            return self.Gst.PadProbeReturn.OK

        probe_id = upstream.add_probe(self.Gst.PadProbeType.EVENT_DOWNSTREAM, capture)
        self.push(pipeline)
        upstream.remove_probe(probe_id)
        self.assertEqual(len(emitted), 1)
        addresses = []

        def observe(_pad, probe):
            event = probe.get_event()
            if event.type == self.Gst.EventType.CUSTOM_DOWNSTREAM_STICKY and event.get_structure().get_name().startswith("opk-results-invalidated."):
                addresses.append(event.get_structure().to_string())
            return self.Gst.PadProbeReturn.OK

        pipeline.get_by_name("frames").get_static_pad("sink").add_probe(self.Gst.PadProbeType.EVENT_DOWNSTREAM, observe)
        blocked = pipeline.get_by_name("tracker").get_static_pad("sink")
        self.assertTrue(blocked.send_event(self.Gst.Event.new_flush_start()))
        event = self.Gst.Event.new_custom(self.Gst.EventType.CUSTOM_DOWNSTREAM_STICKY,
                                          emitted[0].get_structure().copy())
        self.assertTrue(upstream.push_event(event))
        infer = pipeline.get_by_name("infer")
        self.assertEqual(infer.get_static_pad("src").get_last_flow_return(), self.Gst.FlowReturn.OK)
        infer.set_property("roi", ROI)
        self.push(pipeline, pull=False, direct=True,
                  expected_flow=self.Gst.FlowReturn.OK if queued else self.Gst.FlowReturn.FLUSHING)
        if queued:
            queue_src = pipeline.get_by_name("barrier").get_static_pad("src")
            deadline = time.monotonic() + 5
            while queue_src.get_task_state() != self.Gst.TaskState.PAUSED and time.monotonic() < deadline:
                time.sleep(.001)
            self.assertEqual(queue_src.get_task_state(), self.Gst.TaskState.PAUSED)
        self.assertEqual(addresses, [])
        self.assertIsNone(pipeline.get_by_name("frames").emit("try-pull-sample", 0))
        gate = pipeline.get_by_name("barrier" if queued else "gate").get_static_pad("sink")
        gate.send_event(self.Gst.Event.new_flush_start())
        self.assertTrue(gate.send_event(self.Gst.Event.new_flush_stop(False)))
        segment = self.Gst.Segment.new()
        segment.init(self.Gst.Format.TIME)
        self.assertTrue(gate.send_event(self.Gst.Event.new_segment(segment)))
        recovered = self.push(pipeline, direct=True)
        self.assertIn(producer, " ".join(addresses))
        self.assertIn("infer/opk-test-qos-delay-Delay-0", " ".join(addresses))
        unrelated = self.tracks(recovered, "unrelated")[0].identity.sessionId
        addresses.clear()
        infer.set_property("roi", "null")
        next_frame = self.push(pipeline, direct=True)
        self.assertEqual(self.tracks(next_frame, "unrelated")[0].identity.sessionId, unrelated)
        self.assertNotIn(producer, " ".join(addresses))

    def check_deep_flush(self, queued, producer):
        pipeline = self.pipeline(extra=('queue name=boundary ! ' if queued else '') + 'identity name=before-tracker ! identity name=flush-infer ! ',
                                 after_tracker='identity name=forward ! identity name=flush-tracker ! ')
        session = self.tracks(self.push(pipeline))[0].identity.sessionId
        producer_src = pipeline.get_by_name(producer).get_static_pad("src")
        sink = pipeline.get_by_name("flush-infer" if producer == "infer" else "flush-tracker").get_static_pad("sink")
        rejected = threading.Event()
        attempts = []
        originated = []

        def observe_origin(_pad, probe):
            event = probe.get_event()
            if event.type == self.Gst.EventType.CUSTOM_DOWNSTREAM_STICKY and event.get_structure().get_name().startswith("opk-results-invalidated."):
                originated.append((event.get_structure().get_name(), event.get_seqnum()))
            return self.Gst.PadProbeReturn.OK

        def flush_during_delivery(pad, parent, event):
            if event.type == self.Gst.EventType.CUSTOM_DOWNSTREAM_STICKY and event.get_structure().get_name().startswith("opk-results-invalidated."):
                attempts.append(event.get_structure().to_string())
                if len(attempts) == 1:
                    # Flush begins after a stock forwarder: producer and its
                    # immediate peer remain unflushed, so their flags prove nothing.
                    pad.send_event(self.Gst.Event.new_flush_start())
                    self.assertFalse(producer_src.flags & self.Gst.PadFlags.FLUSHING)
                    self.assertFalse(producer_src.get_peer().flags & self.Gst.PadFlags.FLUSHING)
                    rejected.set()
                    return False
            return pad.event_default(parent, event)

        pipeline.get_by_name("infer").get_static_pad("src").add_probe(
            self.Gst.PadProbeType.EVENT_DOWNSTREAM, observe_origin)
        sink.set_event_function_full(flush_during_delivery)
        pipeline.get_by_name("infer").set_property("roi", ROI)
        self.push(pipeline, pull=False, direct=True,
                  expected_flow=self.Gst.FlowReturn.OK if queued else self.Gst.FlowReturn.FLUSHING)
        self.assertTrue(rejected.wait(5))
        self.assertIsNone(pipeline.get_by_name("frames").emit("try-pull-sample", 0))
        # Flush only the queued downstream branch, not opkinfer: it must not
        # generate another invalidation that could conceal a lost tracker event.
        recovery = "boundary" if queued else "before-tracker" if producer == "infer" else "forward"
        queue_sink = pipeline.get_by_name(recovery).get_static_pad("sink")
        # The downstream pad is already flushing, so this duplicate FLUSH_START
        # can return false even though it also puts the queue into flushing.
        send = queue_sink.send_event
        send(self.Gst.Event.new_flush_start())
        self.assertTrue(send(self.Gst.Event.new_flush_stop(False)))
        segment = self.Gst.Segment.new()
        segment.init(self.Gst.Format.TIME)
        self.assertTrue(send(self.Gst.Event.new_segment(segment)))
        packet = self.push(pipeline, direct=True)
        self.assertTrue(self.region(packet).explicitlyConfigured)
        self.assertNotEqual(self.tracks(packet)[0].identity.sessionId, session)
        # Infer may itself replay the stored event; replay is the same event,
        # not a newly generated invalidation from another ROI/source-basis change.
        self.assertGreaterEqual(len(originated), 1)
        names = {name for name, _ in originated}
        for name in names:
            self.assertEqual(len({seq for key, seq in originated if key == name}), 1)
        self.assertGreaterEqual(len(attempts), 2)
        self.assertIn(attempts[0], attempts[1:])
        delivered = " ".join(attempts[1:])
        if producer == "tracker":
            self.assertEqual(len(originated), len(names))
            self.assertIn('open_perception_kit.metadata.ObjectTracks', delivered)
            self.assertIn('open_perception_kit.metadata.TrackTraces', delivered)
            self.assertIn('tracker/tracker', delivered)
        self.assertIn(BOXES, delivered)
        self.assertIn('infer/opk-test-qos-delay-Delay-0', delivered)
        self.assertIsNone(pipeline.get_bus().pop_filtered(self.Gst.MessageType.ERROR))


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]], verbosity=2)
