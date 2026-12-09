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

import unittest
from types import SimpleNamespace
from open_perception_kit.packet import Envelope, decode
from open_perception_kit.fb.open_perception_kit.metadata.FrameContext import FrameContextT
from open_perception_kit.fb.open_perception_kit.metadata.VideoFrameContext import VideoFrameContextT
from open_perception_kit.fb.open_perception_kit.metadata.ObjectMeta import ObjectMetaT
from open_perception_kit.fb.open_perception_kit.metadata.LayerInfo import LayerInfoT
from open_perception_kit.fb.open_perception_kit.metadata.ProducerInfo import ProducerInfoT
from open_perception_kit.fb.open_perception_kit.metadata.ImageSpace import ImageSpaceT
from open_perception_kit.fb.open_perception_kit.metadata.InferenceRegion import InferenceRegionT
from plumber.frame_results_decode import FrameResultsFrame
from plumber.frame_results_compare import compare_frame_results_frame
from plumber.frame_results_normalize import normalize_frame_results


def fixture(frame_id=1, explicit=True, x=10, source_width=100, producer="infer"):
    source = FrameContextT(layer=LayerInfoT(producer=ProducerInfoT(instanceId="camera", component="source")),
                           video=VideoFrameContextT(object=ObjectMetaT(id=frame_id), originalWidth=source_width,
                                                    originalHeight=80, presentationTsNs=0))
    region = InferenceRegionT(layer=LayerInfoT(producer=ProducerInfoT(instanceId=producer, component="gstreamer/opkinfer")),
                              space=ImageSpaceT(frameId=frame_id, width=100, height=80, originX=x, originY=10,
                                                extentWidth=50, extentHeight=40), explicitlyConfigured=explicit)
    return source, region


def packet(*payloads):
    env = Envelope()
    for payload in payloads:
        env.add(payload)
    return decode(env.serialize())


class InferenceRegionComparisonTest(unittest.TestCase):
    def compare(self, first, second):
        return compare_frame_results_frame(SimpleNamespace(verbose=False),
                                           FrameResultsFrame(frame_counter=0, ndjson_record={}, frame_results=first),
                                           FrameResultsFrame(frame_counter=0, ndjson_record={}, frame_results=second))[0]

    def test_packet_local_ids_do_not_define_correspondence(self):
        self.assertTrue(self.compare(packet(*fixture(1)), packet(*fixture(876))))
        for changed in (fixture(x=11), fixture(source_width=101), fixture(producer="other"), fixture(explicit=None)):
            self.assertFalse(self.compare(packet(*fixture()), packet(*changed)))

    def test_unknown_false_missing_duplicate_and_invalid_geometry_are_distinct(self):
        for explicit in (False, True):
            source, region = fixture(explicit=explicit)
            region.space.originX = region.space.originY = 0
            region.space.extentWidth, region.space.extentHeight = 100, 80
            valid = packet(source, region)
            self.assertTrue(self.compare(valid, valid))
            region.explicitlyConfigured = not explicit
            self.assertFalse(self.compare(valid, packet(source, region)))
        for mutation in (lambda r: setattr(r, "explicitlyConfigured", None),
                         lambda r: setattr(r.space, "originX", float("nan")),
                         lambda r: setattr(r.space, "originX", 10.5),
                         lambda r: setattr(r.space, "extentWidth", 101),
                         lambda r: setattr(r.space, "frameId", 0)):
            source, region = fixture()
            mutation(region)
            invalid = packet(source, region)
            self.assertFalse(self.compare(invalid, invalid))
        source, region = fixture()
        for invalid in (packet(region), packet(source, source, region), packet(source, region, region)):
            self.assertFalse(self.compare(invalid, invalid))

    def test_multiple_frames_from_one_source_match_by_id_then_source_and_timestamp(self):
        def frames(first_id, second_id):
            first, region = fixture(first_id)
            second, _ = fixture(second_id)
            first.video.presentationTsNs = 1_000_000_000
            second.video.presentationTsNs = 2_000_000_000
            return first, second, region

        first, second, region = frames(71, 72)
        original = packet(first, second, region)
        self.assertTrue(self.compare(original, original))
        self.assertTrue(self.compare(original, packet(*frames(171, 172))))
        duplicate = packet(first, first, second, region)
        self.assertFalse(self.compare(duplicate, duplicate))
        region.space.frameId = 72
        self.assertFalse(self.compare(original, packet(first, second, region)))

    def test_duplicate_producer_is_invalid_across_descriptive_layer_groups(self):
        source, first = fixture()
        _, second = fixture()
        second.layer.model = "different-model"
        second.layer.inferElementId = "different-label"
        invalid = packet(source, first, second)
        regions = [item["data"] for payload in normalize_frame_results(invalid).payloads.values()
                   for item in payload.items if item["item_type"] == "InferenceRegion"]
        self.assertEqual(len(regions), 2)
        self.assertTrue(all(not region["spatialValid"] for region in regions))
        self.assertFalse(self.compare(invalid, invalid))
        second.layer.producer.instanceId = "independent"
        valid = packet(source, first, second)
        self.assertTrue(self.compare(valid, valid))


if __name__ == "__main__":
    unittest.main()
