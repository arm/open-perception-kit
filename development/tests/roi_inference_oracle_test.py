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

"""Compare native ROI inference with independently cropped pixels, not ROI metadata."""
import json
from pathlib import Path
import sys
import tempfile
import unittest

from pipeline_test_utils import load_gstreamer_plugins, release_pipeline
from open_perception_kit.packet import decode
from open_perception_kit.fb.open_perception_kit.metadata.BoxDetections import BoxDetectionsT
from open_perception_kit.fb.open_perception_kit.metadata.CoordinateUnits import CoordinateUnits


class RoiInferenceOracleTest(unittest.TestCase):
    def test_roi_detections_match_independent_pixel_crop_and_source_projection(self):
        repository = Path(__file__).resolve().parents[2]
        model = repository / "config/models/yolo26n-320/model.json"
        artifact = model.parent / json.loads(model.read_text())["modelFile"]
        if not artifact.is_file():
            self.skipTest("YOLO26n-320 artifact unavailable; provision with opk-models (existing model owner)")
        gst = load_gstreamer_plugins([Path(path).resolve() for path in sys.argv[1:]])
        width, height = 64, 48
        image = bytes(channel for y in range(height) for x in range(width)
                      for channel in ((x * 11 + y * 3) % 256, (x * 7 + y * 13) % 256, (x + y * 17) % 256, 255))
        with tempfile.TemporaryDirectory() as temporary:
            chain = Path(temporary) / "opchain.json"
            chain.write_text(json.dumps({"version": "3.0.0", "name": "Independent crop oracle",
                                         "description": "Compare native inference against independently cropped input bytes", "ops": [
                                             {"id": "opk-std-ops/controller/InferenceController", "attributes": {}},
                                             {"id": "opk-std-ops/image-preprocess/GenericImagePreprocess", "attributes": {}},
                                             {"id": "opk-onnx-ops/inference/Inference",
                                                 "attributes": {"modelDescriptor": str(model)}},
                                             {"id": "opk-std-ops/postprocess/GenericPostprocess", "instanceId": "post", "attributes": {
                                                 "parser": "YoloParser", "outputFormat": "cornerScoreClass", "confidenceThreshold": 0.0,
                                                 "normalizeOutputCoordinates": False, "applyNms": False}},
                                         ]}))

            def infer(pixels, frame_width, frame_height, roi="null"):
                pipeline = gst.parse_launch(
                    'appsrc name=source is-live=false format=time '
                    f'caps=video/x-raw,format=BGRA,width={frame_width},height={frame_height},framerate=30/1 ! '
                    f'opkinfer name=infer adaptive-enabled=false qos-enabled=false opchain-path="{chain}" ! '
                    'opkcomm name=comm method=none ! appsink name=frames sync=false async=false wait-on-eos=false')
                # Set JSON via GObject rather than relying on launch-string quote parsing.
                pipeline.get_by_name("infer").set_property("roi", roi)
                try:
                    self.assertNotEqual(pipeline.set_state(gst.State.PLAYING), gst.StateChangeReturn.FAILURE)
                    buffer = gst.Buffer.new_allocate(None, len(pixels), None)
                    buffer.fill(0, pixels)
                    buffer.pts = 0
                    buffer.duration = gst.SECOND // 30
                    self.assertEqual(pipeline.get_by_name("source").emit("push-buffer", buffer), gst.FlowReturn.OK)
                    sample = pipeline.get_by_name("frames").emit("try-pull-sample", 30 * gst.SECOND)
                    if sample is None:
                        message = pipeline.get_bus().pop_filtered(gst.MessageType.ERROR)
                        self.fail(str(message.parse_error()) if message else "inference timed out")
                    response = pipeline.get_by_name("comm").emit("serialize-results", sample.get_buffer())
                    self.assertEqual(response.get_value("status"), "ok")
                    packet = decode(response.get_value("packet").get_data())
                    self.assertTrue(packet.valid())
                    outputs = [p for p in packet.for_each(BoxDetectionsT)
                               if p.layer.producer.instanceId == b"infer/post"]
                    self.assertEqual(len(outputs), 1)
                    self.assertTrue(outputs[0].detections, "oracle requires actual native model/parser output")
                    return outputs[0].detections
                finally:
                    release_pipeline(pipeline, gst)

            for x, y, crop_width, crop_height in ((16, 12, 32, 24), (8, 16, 48, 12), (24, 4, 16, 40)):
                with self.subTest(crop=(x, y, crop_width, crop_height)):
                    # Independent byte slicing, with a compact row stride and no OPK crop helper.
                    cropped = b"".join(image[((y + row) * width + x) * 4:((y + row) * width + x + crop_width) * 4]
                                       for row in range(crop_height))
                    reference = infer(cropped, crop_width, crop_height)
                    actual = infer(image, width, height, json.dumps({
                        "x": x, "y": y, "width": crop_width, "height": crop_height, "units": "pixels"}))
                    self.assertEqual(len(actual), len(reference))
                    for result, expected in zip(actual, reference):
                        self.assertEqual(result.classId, expected.classId)
                        self.assertAlmostEqual(result.confidence, expected.confidence, places=5)
                        self.assertEqual(result.box.units, CoordinateUnits.Pixels)
                        self.assertEqual((result.box.space.width, result.box.space.height), (width, height))
                        self.assertEqual((result.box.space.extentWidth, result.box.space.extentHeight),
                                         (crop_width, crop_height))
                        # Reference coordinates are already pixels of the independently cropped input.
                        for found, wanted in zip((result.box.space.originX + result.box.x,
                                                  result.box.space.originY + result.box.y,
                                                  result.box.width, result.box.height),
                                                 (x + expected.box.x, y + expected.box.y, expected.box.width, expected.box.height)):
                            self.assertAlmostEqual(found, wanted, places=3)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
