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
import unittest

from pipeline_test_utils import load_gstreamer_plugins, release_pipeline, write_test_opchain
from qos_pipeline_test import DelayOpController
from open_perception_kit.packet import decode, external_key
from open_perception_kit.fb.open_perception_kit.metadata.InferenceRegion import InferenceRegionT
from open_perception_kit.fb.open_perception_kit.metadata.FrameContext import FrameContextT
from open_perception_kit.fb.open_perception_kit.metadata.ObjectTracks import ObjectTracksT
from open_perception_kit.fb.open_perception_kit.metadata.TrackObservationState import TrackObservationState

BOXES = "open_perception_kit.metadata.BoxDetections"
ROI = '{"x":0.25,"y":0.25,"width":0.5,"height":0.5}'
FULL = '{"x":0,"y":0,"width":1,"height":1}'
PIXELS = '{"x":16,"y":12,"width":33,"height":23,"units":"pixels"}'


class InferenceRegionPipelineTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.Gst = load_gstreamer_plugins([Path(path).resolve() for path in sys.argv[2:]])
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

    def pipeline(self, independent=False, active=True, extra="", embedding=False, tracked="infer", caps=None, roi=None, tracked_op="opk-test-qos-delay-Delay-0"):
        prefix = f'opkinfer name=other opchain-path="{self.other_descriptor}" ! ' if independent else ""
        caps = caps or 'video/x-raw,format=BGRA,width=65,height=47,pixel-aspect-ratio=4/3,framerate=30/1'
        pipeline = self.Gst.parse_launch(
            'appsrc name=source is-live=true format=time '
            f'caps={caps} ! '
            f'{prefix}opkinfer name=infer active={str(active).lower()} opchain-path="{self.descriptor}" ! '
            f'{extra}opktracker name=tracker min-hits-to-confirm=1 use-kalman=false '
            f'input-producers=["{"other" if embedding else tracked}/{tracked_op}"] '
            f'embedding-producer-id="{"infer/opk-test-qos-delay-Delay-0" if embedding else ""}" ! '
            'opktracker name=unrelated min-hits-to-confirm=1 use-kalman=false '
            'input-producers=["other/opk-test-qos-delay-Delay-0"] ! '
            'opkcomm name=comm method=none ! appsink name=frames sync=false async=false wait-on-eos=false')
        self.addCleanup(release_pipeline, pipeline, self.Gst)
        if roi is not None:
            pipeline.get_by_name("infer").set_property("roi", roi)
        self.assertNotEqual(pipeline.set_state(self.Gst.State.PLAYING), self.Gst.StateChangeReturn.FAILURE)
        self.assertEqual(pipeline.get_state(5 * self.Gst.SECOND)[1], self.Gst.State.PLAYING)
        self.delay.set_delay(0)
        return pipeline

    def push(self, pipeline, pull=True):
        info = self.GstVideo.VideoInfo.new_from_caps(pipeline.get_by_name("source").get_property("caps"))
        buffer = self.Gst.Buffer.new_allocate(None, info.size, None)
        buffer.memset(0, 19, buffer.get_size())
        buffer.pts = self.index * self.Gst.SECOND // 30
        buffer.duration = self.Gst.SECOND // 30
        self.index += 1
        self.assertEqual(pipeline.get_by_name("source").emit("push-buffer", buffer), self.Gst.FlowReturn.OK)
        return self.pull(pipeline) if pull else None

    def pull(self, pipeline):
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
        frames = [p.video for p in packet.for_each(FrameContextT) if p.video]
        regions = list(packet.for_each(InferenceRegionT))
        self.assertEqual(len(regions), 1 + bool(pipeline.get_by_name("other")) + bool(pipeline.get_by_name("shadow")))
        self.assertEqual(len({p.layer.producer.instanceId for p in regions}), len(regions))
        for region in regions:
            matches = [f for f in frames if f.object.id == region.space.frameId]
            self.assertEqual(len(matches), 1)
            self.assertEqual((matches[0].originalWidth, matches[0].originalHeight), (info.width, info.height))
            self.assertEqual(matches[0].presentationTsNs, buffer.pts)
            self.assertIsNotNone(region.explicitlyConfigured)
        return packet

    def region(self, packet, producer="infer"):
        return next(p for p in packet.for_each(InferenceRegionT) if p.layer.producer.instanceId == producer.encode())

    def tracks(self, packet, producer="tracker"):
        return [t for p in packet.for_each(ObjectTracksT) if p.layer.producer.instanceId == f"{producer}/{producer}".encode() for t in (p.tracks or [])]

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
            if event.type == self.Gst.EventType.CUSTOM_DOWNSTREAM and event.get_structure().get_name() == "opk-results-invalidated":
                invalidations.append(event.get_structure().to_string())
            return self.Gst.PadProbeReturn.OK

        infer.get_static_pad("src").add_probe(self.Gst.PadProbeType.EVENT_DOWNSTREAM, observe)
        infer.set_property("roi", ROI)
        self.assertEqual(self.tracks(self.push(pipeline))[0].identity.sessionId, session)
        self.assertEqual(len(invalidations), 1)
        self.assertNotIn("infer/independent", invalidations[-1])
        self.assertIn("infer/opk-test-qos-delay-Delay-0", invalidations[-1])
        # Both causes are pending: source-basis scope must dominate the local ROI.
        infer.set_property("roi", "null")
        pipeline.get_by_name("source").set_property("caps", self.Gst.Caps.from_string(
            "video/x-raw,format=BGRA,width=65,height=47,pixel-aspect-ratio=1/1,framerate=30/1"))
        self.assertNotEqual(self.tracks(self.push(pipeline))[0].identity.sessionId, session)
        self.assertEqual(len(invalidations), 2)
        self.assertIn("infer/independent", invalidations[-1])

    def test_python_cache_invalidation_survives_inactive_and_qos_without_geometry_change(self):
        if not (Path(sys.argv[1]).resolve().parent / "opk-python-ops.so").exists():
            self.skipTest("Python Ops are unavailable")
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
        original = 'video/x-raw,format=NV12,width=65,height=47,pixel-aspect-ratio=4/3,colorimetry=bt601,framerate=30/1'
        for changed in (original.replace('4/3', '1/1'), original.replace('bt601', 'bt709')):
            for gap in ('inactive', 'qos'):
                with self.subTest(caps=changed, gap=gap):
                    pipeline = self.pipeline(caps=original)
                    infer = pipeline.get_by_name("infer")
                    session = self.tracks(self.push(pipeline))[0].identity.sessionId
                    invalidations = []

                    def observe(_pad, probe):
                        event = probe.get_event()
                        if event.type == self.Gst.EventType.CUSTOM_DOWNSTREAM and event.get_structure().get_name() == "opk-results-invalidated":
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
                    self.assertEqual(len(invalidations), 1)
                    infer.set_property("active", True)
                    infer.set_property("qos-enabled", False)
                    next_session = self.tracks(self.push(pipeline))[0].identity.sessionId
                    self.assertNotEqual(next_session, session)
                    # Repeating equivalent negotiated caps must not reset the new history.
                    self.assertTrue(pipeline.get_by_name("source").get_static_pad("src").push_event(
                        self.Gst.Event.new_caps(self.Gst.Caps.from_string(changed))))
                    self.assertEqual(self.tracks(self.push(pipeline))[0].identity.sessionId, next_session)
                    self.assertEqual(len(invalidations), 1)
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

    def test_queued_invalidation_delivery_failure_stops_at_tracker(self):
        self.check_invalidation_delivery_failure('queue ! ')

    def check_invalidation_delivery_failure(self, extra=''):
        pipeline = self.pipeline(extra=extra)
        self.push(pipeline)
        sink = pipeline.get_by_name("frames").get_static_pad("sink")

        def reject_invalidation(pad, parent, event):
            if event.type == self.Gst.EventType.CUSTOM_DOWNSTREAM and event.get_structure().get_name() == "opk-results-invalidated":
                return False
            return pad.event_default(parent, event)

        sink.set_event_function_full(reject_invalidation)
        pipeline.get_by_name("infer").set_property("roi", ROI)
        self.push(pipeline, pull=False)
        message = pipeline.get_bus().timed_pop_filtered(5 * self.Gst.SECOND, self.Gst.MessageType.ERROR)
        self.assertIsNotNone(message)
        self.assertIn("Failed to deliver result invalidation", message.parse_error()[0].message)
        if extra:
            self.assertIn(message.src.get_name(), ('tracker', 'unrelated'))
        self.assertIsNone(pipeline.get_by_name("frames").emit("try-pull-sample", 0))

    def test_tracker_retries_expanded_queued_invalidation_after_local_flush(self):
        pipeline = self.pipeline(extra='queue name=boundary ! ')
        session = self.tracks(self.push(pipeline))[0].identity.sessionId
        tracker_src = pipeline.get_by_name("tracker").get_static_pad("src")
        sink = pipeline.get_by_name("unrelated").get_static_pad("sink")
        rejected = threading.Event()
        attempts = []
        originated = []

        def observe_origin(_pad, probe):
            event = probe.get_event()
            if event.type == self.Gst.EventType.CUSTOM_DOWNSTREAM and event.get_structure().get_name() == "opk-results-invalidated":
                originated.append(True)
            return self.Gst.PadProbeReturn.OK

        def flush_during_delivery(pad, parent, event):
            if event.type == self.Gst.EventType.CUSTOM_DOWNSTREAM and event.get_structure().get_name() == "opk-results-invalidated":
                attempts.append(event.get_structure().to_string())
                if len(attempts) == 1:
                    tracker_src.push_event(self.Gst.Event.new_flush_start())
                    rejected.set()
                    return False
            return pad.event_default(parent, event)

        pipeline.get_by_name("infer").get_static_pad("src").add_probe(
            self.Gst.PadProbeType.EVENT_DOWNSTREAM, observe_origin)
        sink.set_event_function_full(flush_during_delivery)
        pipeline.get_by_name("infer").set_property("roi", ROI)
        self.push(pipeline, pull=False)
        self.assertTrue(rejected.wait(5))
        # Flush only the queued downstream branch, not opkinfer: it must not
        # generate another invalidation that could conceal a lost tracker event.
        queue_sink = pipeline.get_by_name("boundary").get_static_pad("sink")
        # The downstream pad is already flushing, so this duplicate FLUSH_START
        # can return false even though it also puts the queue into flushing.
        queue_sink.send_event(self.Gst.Event.new_flush_start())
        self.assertTrue(queue_sink.send_event(self.Gst.Event.new_flush_stop(False)))
        segment = self.Gst.Segment.new()
        segment.init(self.Gst.Format.TIME)
        self.assertTrue(queue_sink.send_event(self.Gst.Event.new_segment(segment)))
        packet = self.push(pipeline)
        self.assertNotEqual(self.tracks(packet)[0].identity.sessionId, session)
        self.assertEqual(len(originated), 1)
        self.assertGreaterEqual(len(attempts), 2)
        self.assertEqual(attempts[-1], attempts[0])
        self.assertIn('open_perception_kit.metadata.ObjectTracks', attempts[-1])
        self.assertIn('open_perception_kit.metadata.TrackTraces', attempts[-1])
        self.assertIn('tracker/tracker', attempts[-1])
        self.assertIn(BOXES, attempts[-1])
        self.assertIn('infer/opk-test-qos-delay-Delay-0', attempts[-1])
        self.assertIsNone(pipeline.get_bus().pop_filtered(self.Gst.MessageType.ERROR))


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
