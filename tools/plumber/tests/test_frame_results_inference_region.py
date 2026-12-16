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
from open_perception_kit.fb.open_perception_kit.metadata.PersonPresence import PersonPresenceT
from open_perception_kit.fb.open_perception_kit.metadata.PersonPresenceResult import PersonPresenceResultT
from open_perception_kit.fb.open_perception_kit.metadata.PersonPresences import PersonPresencesT
from open_perception_kit.fb.open_perception_kit.metadata.ScopedPersonPresences import ScopedPersonPresencesT
from open_perception_kit.fb.open_perception_kit.metadata.Classification import ClassificationT
from open_perception_kit.fb.open_perception_kit.metadata.Classifications import ClassificationsT
from open_perception_kit.fb.open_perception_kit.metadata.ClassificationKind import ClassificationKind
from open_perception_kit.fb.open_perception_kit.metadata.ClassificationCandidate import ClassificationCandidateT
from open_perception_kit.fb.open_perception_kit.metadata.AudioFrameContext import AudioFrameContextT
from open_perception_kit.fb.open_perception_kit.metadata.BoxDetection import BoxDetectionT
from open_perception_kit.fb.open_perception_kit.metadata.BoxDetections import BoxDetectionsT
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

    def test_regions_need_known_cross_recording_source_and_time_even_when_geometry_is_valid(self):
        for missing in ("source", "time"):
            source, region = fixture()
            if missing == "source":
                source.layer = None
            else:
                source.video.presentationTsNs = None
            current = packet(source, region)
            snapshot = normalize_frame_results(current)
            data = next(item["data"] for payload in snapshot.payloads.values() for item in payload.items
                        if item["item_type"] == "InferenceRegion")
            self.assertTrue(data["spatialValid"])
            self.assertFalse(self.compare(current, current))

    def test_frame_references_ignore_nonvideo_ids_but_declared_subjects_do_not(self):
        for Root in (PersonPresencesT, ScopedPersonPresencesT):
            for collision in (FrameContextT(audio=AudioFrameContextT(object=ObjectMetaT(id=7))),
                              BoxDetectionsT(detections=[BoxDetectionT(object=ObjectMetaT(id=7))])):
                source, region = fixture(7)
                presence = Root(presences=[PersonPresenceT(subjectId=7, observedImage=region.space,
                                                           result=PersonPresenceResultT(personPresent=False))])
                snapshot = normalize_frame_results(packet(source, collision, region, presence))
                items = [item for payload in snapshot.payloads.values() for item in payload.items]
                self.assertTrue(next(item for item in items if item["item_type"] == "InferenceRegion")[
                                "data"]["spatialValid"])
                item = next(item for item in items if item["item_type"] == "PersonPresence")
                self.assertTrue(item["data"]["observedImage"]["spatialValid"])
                self.assertIsNone(item["subject"])

    def test_intentionally_subjectless_image_assessments_compare_observed_source_not_local_ids(self):
        for presence in (False, True):
            def observation(frame_id, x=10, subject=None):
                source, region = fixture(frame_id, x=x)
                item = (PersonPresenceT(subjectId=subject, observedImage=region.space,
                                        result=PersonPresenceResultT(personPresent=False)) if presence else
                        ClassificationT(subjectId=subject, observedImage=region.space,
                                        kind=ClassificationKind.RecognizedText, candidates=[ClassificationCandidateT(text="read")]))
                root = ScopedPersonPresencesT(
                    presences=[item]) if presence else ClassificationsT(classifications=[item])
                return source, root
            original = packet(*observation(71))
            self.assertTrue(self.compare(original, packet(*observation(171))))
            self.assertFalse(self.compare(original, packet(*observation(171, x=11))))
            self.assertFalse(self.compare(original, packet(*observation(171, subject=999))))
            for missing in ("source", "time", "duplicate"):
                source, root = observation(71)
                if missing == "source":
                    source.layer = None
                elif missing == "time":
                    source.video.presentationTsNs = None
                unknown = packet(source, source, root) if missing == "duplicate" else packet(source, root)
                self.assertFalse(self.compare(unknown, unknown))

    def test_declared_video_subjects_match_distinct_pts_and_reject_missing_correspondence(self):
        def observation(first_id, second_id, selected=0):
            first, region = fixture(first_id)
            second, _ = fixture(second_id)
            second.video.presentationTsNs = 1
            root = PersonPresencesT(presences=[PersonPresenceT(subjectId=(first_id, second_id)[selected],
                                                               result=PersonPresenceResultT(personPresent=False))])
            return first, second, root
        original = packet(*observation(71, 72))
        self.assertTrue(self.compare(original, packet(*observation(171, 172))))
        self.assertFalse(self.compare(original, packet(*observation(171, 172, 1))))
        for missing in ("source", "time", "duplicate"):
            first, second, root = observation(71, 72)
            if missing == "source":
                first.layer = None
            elif missing == "time":
                first.video.presentationTsNs = None
            else:
                second.video.presentationTsNs = first.video.presentationTsNs
            unknown = packet(first, second, root)
            self.assertFalse(self.compare(unknown, unknown))

    def test_observed_coverage_compares_source_time_and_geometry_not_packet_ids(self):
        for presence in (True, False):
            def observation(frame_id, x=10, missing=False, pts=0):
                source, region = fixture(frame_id, x=x)
                source.video.presentationTsNs = pts
                image = None if missing else region.space
                item = (PersonPresenceT(subjectId=frame_id, observedImage=image,
                                        result=PersonPresenceResultT(personPresent=False)) if presence else
                        ClassificationT(subjectId=frame_id, observedImage=image,
                                        kind=ClassificationKind.Categorical, labelSet="test:labels", candidates=[]))
                payload = ScopedPersonPresencesT(
                    presences=[item]) if presence else ClassificationsT(classifications=[item])
                return source, payload
            valid = packet(*observation(71))
            self.assertTrue(self.compare(valid, packet(*observation(92))))
            for args in ({"x": 11}, {"missing": True}, {"pts": 1}):
                self.assertFalse(self.compare(valid, packet(*observation(71, **args))))
            if presence:
                missing = packet(*observation(71, missing=True))
                self.assertFalse(self.compare(missing, missing))
            source, payload = observation(71)
            item = payload.presences[0] if presence else payload.classifications[0]
            item.observedImage.extentWidth = 0
            invalid = packet(source, payload)
            self.assertFalse(self.compare(invalid, invalid))
            for unknown in ("source", "timestamp"):
                source, payload = observation(71)
                if unknown == "source":
                    source.layer = None
                else:
                    source.video.presentationTsNs = None
                uncertain = packet(source, payload)
                self.assertFalse(self.compare(uncertain, uncertain))

    def test_old_presence_table_decodes_unknown_coverage(self):
        # The pre-1.6 item table had exactly three slots. Serialize that layout,
        # not a new object with observedImage=None, to exercise old wire bytes.
        class OldPresence:
            def Pack(self, builder):
                result = PersonPresenceResultT(personPresent=False).Pack(builder)
                builder.StartObject(3)
                builder.PrependUOffsetTRelativeSlot(1, result, 0)
                builder.PrependUint64Slot(2, 71, None)
                return builder.EndObject()
        source, _ = fixture(71)
        decoded = packet(source, PersonPresencesT(presences=[OldPresence()]))
        item = next(decoded.for_each(PersonPresencesT)).presences[0]
        self.assertIsNone(item.observedImage)
        self.assertFalse(item.result.personPresent)

        class OldClassification:
            def Pack(self, builder):
                label = builder.CreateString("test:labels")
                builder.StartObject(5)
                builder.PrependUOffsetTRelativeSlot(2, label, 0)
                builder.PrependUint8Slot(3, ClassificationKind.Categorical, 0)
                builder.PrependUint64Slot(4, 71, None)
                return builder.EndObject()
        decoded = packet(source, ClassificationsT(classifications=[OldClassification()]))
        item = next(decoded.for_each(ClassificationsT)).classifications[0]
        self.assertIsNone(item.observedImage)
        self.assertEqual(item.subjectId, 71)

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

    def test_duplicate_frame_correspondence_cannot_be_disambiguated_by_local_ids(self):
        for assessment in (False, True):
            def observations(first_id, second_id, times, selected):
                first, region = fixture(first_id)
                second, _ = fixture(second_id)
                first.video.presentationTsNs, second.video.presentationTsNs = times
                region.space.frameId = (first_id, second_id)[selected]
                payload = (ClassificationsT(classifications=[ClassificationT(
                    kind=ClassificationKind.Categorical, labelSet="test:labels",
                    candidates=[], observedImage=region.space)]) if assessment else region)
                return packet(first, second, payload)

            for timestamp in (None, 123):
                original = observations(71, 72, (timestamp, timestamp), 0)
                swapped = observations(71, 72, (timestamp, timestamp), 1)
                self.assertFalse(self.compare(original, swapped))
                self.assertFalse(self.compare(original, original))
            original = observations(71, 72, (123, 456), 0)
            self.assertTrue(self.compare(original, observations(171, 172, (123, 456), 0)))
            self.assertFalse(self.compare(original, observations(71, 72, (123, 456), 1)))


if __name__ == "__main__":
    unittest.main()
