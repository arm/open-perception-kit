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

"""Explicit-unit ROI -> crop controller -> preprocessing/inference -> packet."""

import base64
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest

from file_pipeline_test_support import run_file_pipeline
from opk_detection_filter import describe_filter_parameters, load_filter
from pipeline_test_utils import load_gstreamer_plugins, release_pipeline

from open_perception_kit.packet import decode
from open_perception_kit.fb.open_perception_kit.metadata.BoxDetections import BoxDetectionsT
from open_perception_kit.fb.open_perception_kit.metadata.FrameContext import FrameContextT
from open_perception_kit.fb.open_perception_kit.metadata.FilteredDetections import FilteredDetectionsT
from open_perception_kit.fb.open_perception_kit.metadata.InferenceRegion import InferenceRegionT
from open_perception_kit.fb.open_perception_kit.metadata.ObjectTracks import ObjectTracksT
from open_perception_kit.fb.open_perception_kit.metadata.TrackTraces import TrackTracesT
from open_perception_kit.fb.open_perception_kit.metadata.TrackObservationState import TrackObservationState


class ImageGeometryPipelineTest(unittest.TestCase):
    def test_validates_settings_for_a_decorated_filter(self):
        with tempfile.TemporaryDirectory() as directory:
            (Path(directory) / "decorators.py").write_text(
                "from functools import wraps\n"
                "def forward(fn):\n"
                "    @wraps(fn)\n"
                "    def wrapped(*args, **kwargs): return fn(*args, **kwargs)\n"
                "    return wrapped\n"
            )
            script = Path(directory) / "policy.py"
            script.write_text(
                "from decorators import forward\n"
                "Options = list[float]\n"
                "@forward\n"
                "def filter_candidates(candidates, context, *, options: 'Options'): return []\n"
            )
            self.assertEqual(json.loads(describe_filter_parameters(str(script))),
                             [{"name": "options", "kind": "json"}])
            self.assertTrue(callable(load_filter(str(script), '{"options":[0.95]}')))
            with self.assertRaisesRegex(TypeError, "options is incompatible"):
                load_filter(str(script), '{"options":["wrong type"]}')
            for number in ("NaN", "Infinity", "-Infinity", "1e999", "-1e999"):
                with self.subTest(number=number), self.assertRaisesRegex(ValueError, "finite"):
                    load_filter(str(script), '{"options":[' + number + ']}')

    def test_result_only_input_changes_preserve_native_sibling_tracking(self):
        repository = Path(__file__).resolve().parents[2]
        model = repository / "config/models/yolo26n-320/model.json"
        if not (model.parent / "yolo26n_raspberry_onnx_optimized.onnx").is_file():
            self.skipTest("YOLO26n-320 artifact unavailable; use the model downloader")
        plugins = Path(sys.argv[1]).resolve()
        gst = load_gstreamer_plugins([plugins / name for name in
                                     ("libopkinfer.so", "libopktracker.so", "libopkcomm.so")])
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            script = directory / "dependent.py"
            script.write_text('''from open_perception_kit.fb.open_perception_kit.metadata.BoxDetections import BoxDetectionsT
from open_perception_kit.fb.open_perception_kit.metadata.BoxDetection import BoxDetectionT
from open_perception_kit.fb.open_perception_kit.metadata.BoundingBox import BoundingBoxT
from open_perception_kit.fb.open_perception_kit.metadata.ImageSpace import ImageSpaceT
from open_perception_kit.fb.open_perception_kit.metadata.CoordinateUnits import CoordinateUnits
from open_perception_kit.fb.open_perception_kit.metadata.ObjectMeta import ObjectMetaT
from open_perception_kit.fb.open_perception_kit.metadata.LayerInfo import LayerInfoT
def process(env, tensors, context):
    assert tensors and all(not tensor.array.flags.writeable for tensor in tensors)
    source = context.input_producers["input"]
    inputs = [payload for payload in env.for_each(BoxDetectionsT)
              if payload.layer and payload.layer.producer and payload.layer.producer.instanceId == source]
    image = context.image
    space = ImageSpaceT(frameId=image["frame_id"], width=image["frame_width"], height=image["frame_height"],
                       extentWidth=image["width"], extentHeight=image["height"])
    boxes = [BoxDetectionT(object=ObjectMetaT(id=424242), confidence=.9,
             text=str(sum(len(payload.detections) for payload in inputs)),
             box=BoundingBoxT(x=10, y=10, width=20, height=20, space=space, units=CoordinateUnits.Pixels))] if inputs else []
    env.add(BoxDetectionsT(layer=LayerInfoT(producer=context.producer_info), detections=boxes))
''', encoding="utf-8")
            image_ops = [
                {"id": "opk-std-ops/controller/InferenceController", "instanceId": "controller", "attributes": {}},
                {"id": "opk-std-ops/image-preprocess/GenericImagePreprocess", "attributes": {}},
                {"id": "opk-onnx-ops/inference/Inference", "attributes": {"modelDescriptor": str(model)}},
            ]
            native = {"id": "opk-std-ops/postprocess/GenericPostprocess", "instanceId": "native", "attributes": {
                "parser": "YoloParser", "outputFormat": "cornerScoreClass",
                "confidenceThreshold": 0.0, "applyNms": False}}
            boxes_type = "open_perception_kit.metadata.BoxDetections"
            python = {"id": "opk-python-ops/intermediate-process/PythonScript", "instanceId": "python", "attributes": {
                "script": str(script), "providedOutputs": [{"payloadType": boxes_type}],
                "requiredInputs": [{"inputId": "input", "payloadType": boxes_type, "producerId": "A/boxes"}]}}
            for name, ops in (("A", image_ops + [{**native, "instanceId": "boxes"}]),
                              ("B", image_ops + [python, native])):
                (directory / f"opchain-{name}.json").write_text(json.dumps({
                    "version": "3.0.0", "name": name, "description": "Mixed-stage dependency isolation", "ops": ops}))
            pipeline = gst.parse_launch(
                'appsrc name=source is-live=true format=time caps=video/x-raw,format=BGRA,width=64,height=64,framerate=30/1 ! '
                f'opkinfer name=A opchain-path="{directory / "opchain-A.json"}" ! '
                f'opkinfer name=B opchain-path="{directory / "opchain-B.json"}" ! '
                'opktracker name=native min-hits-to-confirm=1 use-kalman=false input-producers=["B/native"] ! '
                'opktracker name=dependent min-hits-to-confirm=1 use-kalman=false input-producers=["B/python"] ! '
                'opkcomm name=comm method=none ! appsink name=frames sync=false async=false wait-on-eos=false')
            self.addCleanup(release_pipeline, pipeline, gst)
            self.assertNotEqual(pipeline.set_state(gst.State.PLAYING), gst.StateChangeReturn.FAILURE)

            def push(index):
                buffer = gst.Buffer.new_allocate(None, 64 * 64 * 4, None)
                buffer.memset(0, 32, buffer.get_size())
                buffer.pts = index * gst.SECOND // 30
                buffer.duration = gst.SECOND // 30
                self.assertEqual(pipeline.get_by_name("source").emit("push-buffer", buffer), gst.FlowReturn.OK)
                sample = pipeline.get_by_name("frames").emit("try-pull-sample", 10 * gst.SECOND)
                if sample is None:
                    message = pipeline.get_bus().pop_filtered(gst.MessageType.ERROR)
                    self.fail(str(message.parse_error()) if message else "buffer timed out")
                response = pipeline.get_by_name("comm").emit("serialize-results", sample.get_buffer())
                self.assertEqual(response.get_value("status"), "ok")
                packet = decode(response.get_value("packet").get_data())
                self.assertTrue(packet.valid())
                return {payload.layer.producer.instanceId: payload.tracks[0].identity.sessionId
                        for payload in packet.for_each(ObjectTracksT) if payload.tracks}

            initial = push(0)
            self.assertIn(b"native/native", initial)
            self.assertIn(b"dependent/dependent", initial)
            pipeline.get_by_name("A").set_property("roi", '{"x":0.25,"y":0.25,"width":0.5,"height":0.5}')
            after_roi = push(1)
            self.assertEqual(after_roi[b"native/native"], initial[b"native/native"])
            self.assertNotEqual(after_roi[b"dependent/dependent"], initial[b"dependent/dependent"])
            for index, producer in enumerate(("", "A/boxes"), 2):
                pipeline.get_by_name("B").set_property("input-bindings", json.dumps([
                    {"consumerId": "python", "inputId": "input", "payloadType": boxes_type, "producerId": producer}]))
                current = push(index)
                self.assertEqual(current[b"native/native"], initial[b"native/native"])
                if producer:
                    self.assertNotEqual(current[b"dependent/dependent"], after_roi[b"dependent/dependent"])
                else:
                    self.assertNotIn(b"dependent/dependent", current)
            release_pipeline(pipeline, gst)

    def test_normalized_roi_retains_source_space_through_real_preprocessing(self):
        self.check_geometry()

    def test_user_roi_intersects_local_cascade_without_changing_source_or_observation_ids(self):
        self.check_geometry('{"x":0.375,"y":0.25,"width":0.5,"height":0.5}', (24, 16, 24, 32), (24, 16, 32, 32))

    def test_pixel_roi_matches_normalized_root_and_cascade_preprocessing_geometry(self):
        self.check_geometry('{"x":24,"y":16,"width":32,"height":32,"units":"pixels"}',
                            (24, 16, 24, 32), (24, 16, 32, 32))

    def test_wide_user_roi_preserves_crop_projection_and_observation_ids(self):
        self.check_geometry('{"x":0.125,"y":0.375,"width":0.75,"height":0.25}', (16, 24, 32, 16), (8, 24, 48, 16))

    def test_tall_user_roi_preserves_crop_projection_and_observation_ids(self):
        self.check_geometry('{"x":0.375,"y":0.125,"width":0.25,"height":0.75}', (24, 16, 16, 32), (24, 8, 16, 48))

    def check_geometry(self, roi="null", expected=(16, 16, 32, 32), expected_region=(0, 0, 64, 64)):
        repository = Path(__file__).resolve().parents[2]
        model = repository / "config/models/yolo26n-320/model.json"
        if not (model.parent / "yolo26n_raspberry_onnx_optimized.onnx").is_file():
            self.skipTest("YOLO26n-320 artifact unavailable; use the model downloader")
        plugins = str(Path(sys.argv[1]).resolve())
        environment = os.environ.copy()
        environment["GST_PLUGIN_PATH"] = plugins
        environment["LD_LIBRARY_PATH"] = os.pathsep.join(filter(None, [plugins, environment.get("LD_LIBRARY_PATH")]))
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            script = directory / "seed.py"
            script.write_text(f'EXPECTED_REGION = {expected_region!r}\n' + '''from open_perception_kit.fb.open_perception_kit.metadata.FrameContext import FrameContextT
from open_perception_kit.fb.open_perception_kit.metadata.BoxDetections import BoxDetectionsT
from open_perception_kit.fb.open_perception_kit.metadata.BoxDetection import BoxDetectionT
from open_perception_kit.fb.open_perception_kit.metadata.BoundingBox import BoundingBoxT
from open_perception_kit.fb.open_perception_kit.metadata.ImageSpace import ImageSpaceT
from open_perception_kit.fb.open_perception_kit.metadata.CoordinateUnits import CoordinateUnits
from open_perception_kit.fb.open_perception_kit.metadata.ObjectMeta import ObjectMetaT
from open_perception_kit.fb.open_perception_kit.metadata.LayerInfo import LayerInfoT
def process(env, tensors, context):
    frame = next(item.video for item in env.for_each(FrameContextT) if item.video is not None)
    assert context.image["frame_id"] == frame.object.id
    assert context.image["frame_width"] == 64 and context.image["frame_height"] == 64
    assert tuple(context.image[key] for key in ("crop_x", "crop_y", "width", "height")) == EXPECTED_REGION
    assert context.image["model_width"] == 320 and context.image["model_height"] == 320
    space = ImageSpaceT(frameId=frame.object.id, width=64, height=64, extentWidth=64, extentHeight=64)
    env.add(BoxDetectionsT(layer=LayerInfoT(model="seed", producer=context.producer_info),
        detections=[BoxDetectionT(object=ObjectMetaT(id=424242, parentId=999999),
            box=BoundingBoxT(x=.25, y=.25, width=.5, height=.5, space=space, units=CoordinateUnits.Normalized))]))
''', encoding="utf-8")
            opchain = directory / "opchain.json"
            opchain.write_text(json.dumps({"version": "3.0.0", "name": "Geometry regression",
                                          "execution": {"preprocessing": os.environ.get("OPK_TEST_PREPROCESSING", "cpu")},
                                           "description": "Explicit-unit ROI through native inference", "ops": [
                                              {"id": "opk-std-ops/controller/InferenceController", "attributes": {}},
                                              {"id": "opk-std-ops/image-preprocess/GenericImagePreprocess", "attributes": {
                                                  "inputImageTensorIndex": 0, "inputImageSourceName": "pipelineVideoFrame"}},
                                              {"id": "opk-onnx-ops/inference/Inference",
                                                  "attributes": {"modelDescriptor": str(model)}},
                                              {"id": "opk-python-ops/postprocess/PythonScript", "instanceId": "seed-roi",
                                               "attributes": {"script": str(script), "providedOutputs": [{"payloadType": "open_perception_kit.metadata.BoxDetections"}]}},
                                              {"id": "opk-std-ops/controller/InferenceController", "loopId": 1,
                                               "attributes": {"sourceOp": "seed-roi"}},
                                              {"id": "opk-std-ops/image-preprocess/GenericImagePreprocess", "loopId": 1,
                                               "attributes": {"inputImageTensorIndex": 0, "inputImageSourceName": "pipelineVideoFrame"}},
                                              {"id": "opk-onnx-ops/inference/Inference", "loopId": 1,
                                                  "attributes": {"modelDescriptor": str(model)}},
                                              {"id": "opk-std-ops/postprocess/GenericPostprocess", "loopId": 1, "attributes": {
                                                  "parser": "YoloParser", "outputFormat": "cornerScoreClass", "normalizeOutputCoordinates": False,
                                                  "confidenceThreshold": 0.0, "applyNms": False}},
                                          ]}), encoding="utf-8")
            # Both trackers import the same helper name from different directories.
            keep_all = "def filter_candidates(candidates, context):\n    return [item.key for item in candidates]\n"
            select_faces = repository / "config/filters/select_faces.py"
            for tracker, helper in (("tracker_a", keep_all), ("tracker_b", select_faces.read_text())):
                tracker_dir = directory / tracker
                tracker_dir.mkdir()
                (tracker_dir / "policy.py").write_text("from filter_settings import filter_candidates\n")
                (tracker_dir / "filter_settings.py").write_text(helper)

            output = directory / "frames.ndjson"
            process = run_file_pipeline([
                "videotestsrc", "num-buffers=2", "pattern=ball", "!",
                "video/x-raw,format=BGRA,width=64,height=64", "!", "opkinfer", "name=infer", "active=true", f"roi={roi}",
                f"opchain-path={opchain}", "!", "opktracker", "name=tracker_a", "infer-id=shared",
                f"filter-script={directory / 'tracker_a/policy.py'}", 'input-producers=["infer/opk-std-ops-GenericPostprocess-0"]', "min-hits-to-confirm=1", "use-kalman=false", "!",
                "opktracker", "name=tracker_b", "infer-id=shared",
                f"filter-script={directory / 'tracker_b/policy.py'}",
                'filter-params={"limit":1}', 'input-producers=["infer/opk-std-ops-GenericPostprocess-0"]', "min-hits-to-confirm=1", "use-kalman=false", "!", "opkosd", "!",
                "opkcomm", "method=file", f"file-name={output}", "!",
                "appsink", "wait-on-eos=true", "sync=false", "async=false",
            ], output, 2, env=environment, cwd=repository)
            self.assertEqual(process.returncode, 0, process.stdout + process.stderr)
            records = [json.loads(line) for line in output.read_text().splitlines() if line]
            self.assertEqual(len(records), 2)
            sessions = None
            for index, record in enumerate(records, 1):
                envelope = decode(base64.b64decode(record["frame_results_packet_b64"], validate=True))
                self.assertTrue(envelope.valid())
                frames = list(envelope.for_each(FrameContextT))
                self.assertEqual(len(frames), 1)
                regions = list(envelope.for_each(InferenceRegionT))
                self.assertEqual(len(regions), 1)
                self.assertEqual(regions[0].space.frameId, frames[0].video.object.id)
                self.assertEqual(regions[0].explicitlyConfigured, roi != "null")
                self.assertEqual((regions[0].space.originX, regions[0].space.originY,
                                  regions[0].space.extentWidth, regions[0].space.extentHeight), expected_region)
                detections = [item for payload in envelope.for_each(BoxDetectionsT)
                              for item in payload.detections if item.object.id != 424242]
                self.assertTrue(detections)
                for item in detections:
                    self.assertEqual(item.object.parentId, 424242)
                    self.assertEqual(item.box.space.frameId, frames[0].video.object.id)
                    self.assertEqual((item.box.space.width, item.box.space.height), (64, 64))
                    self.assertEqual((item.box.space.originX, item.box.space.originY), expected[:2])
                    self.assertEqual((item.box.space.extentWidth, item.box.space.extentHeight), expected[2:])
                tracked = list(envelope.for_each(ObjectTracksT))
                self.assertEqual(len(tracked), 2)
                exclusions = list(envelope.for_each(FilteredDetectionsT))
                self.assertEqual(len(exclusions), 1)
                self.assertEqual(exclusions[0].layer.producer.instanceId, b"shared/tracker_b/input")
                excluded_ids = set(exclusions[0].filteredObjectIds)
                self.assertTrue(excluded_ids)
                filtered_tracks = next(payload for payload in tracked
                                       if payload.layer.producer.instanceId == b"shared/tracker_b")
                observed_ids = {track.sourceId for track in filtered_tracks.tracks
                                if track.sample.state == TrackObservationState.Observed}
                self.assertEqual(len(observed_ids), 1)
                self.assertTrue(excluded_ids.isdisjoint(observed_ids))
                current_sessions = {payload.tracks[0].identity.sessionId for payload in tracked}
                self.assertEqual(len(current_sessions), 2)
                if sessions is not None:
                    self.assertEqual(current_sessions, sessions)
                sessions = current_sessions
                source_ids = {item.object.id for payload in envelope.for_each(
                    BoxDetectionsT) for item in payload.detections}
                for payload in tracked:
                    self.assertFalse(payload.layer.tags)
                    for track in payload.tracks:
                        self.assertEqual(track.sample.frameIndex, index)
                        if track.sample.state == TrackObservationState.Observed:
                            self.assertIn(track.sourceId, source_ids)
                            self.assertEqual(track.sourceFrameIndex, index)
                        else:
                            self.assertEqual(track.sample.state, TrackObservationState.Predicted)
                            self.assertLess(track.sourceFrameIndex, index)
                            self.assertIsNone(track.association)
                if index == 2:
                    traces = list(envelope.for_each(TrackTracesT))
                    self.assertEqual(len(traces), 2)
                    for payload in traces:
                        for trace in payload.traces:
                            self.assertIn(trace.identity.sessionId, current_sessions)
                            self.assertEqual(trace.points[-1].sample.frameIndex, index)
                            self.assertLess(trace.points[0].sample.elapsedMs, trace.points[-1].sample.elapsedMs)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
