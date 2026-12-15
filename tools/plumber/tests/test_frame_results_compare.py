# SPDX-FileCopyrightText: Copyright 2025-2026 Arm Limited and/or its affiliates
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

from __future__ import annotations

import io
import sys
import unittest
from contextlib import redirect_stdout
from pathlib import Path
from types import SimpleNamespace

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools" / "plumber"))

from plumber.frame_results_compare import compare_frame_results_frame  # noqa: E402
from plumber.frame_results_decode import FrameResultsFrame  # noqa: E402
from plumber.frame_results_sdk import FrameResults  # noqa: E402
from plumber.frame_results_normalize import normalize_frame_results  # noqa: E402
from plumber.distance_gaze import distance_gaze  # noqa: E402

from open_perception_kit.fb.open_perception_kit.metadata.BoundingBox import BoundingBoxT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.BoxDetection import BoxDetectionT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.BoxDetections import BoxDetectionsT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.FilteredDetections import FilteredDetectionsT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.FrameContext import FrameContextT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.FrameIdentity import FrameIdentityT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.LayerInfo import LayerInfoT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.ProducerInfo import ProducerInfoT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.ObjectMeta import ObjectMetaT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.VideoFrameContext import VideoFrameContextT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.AudioFrameContext import AudioFrameContextT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.AudioWindow import AudioWindowT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.AudioWindows import AudioWindowsT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.PerformanceMeasurements import PerformanceMeasurementsT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.FrameRate import FrameRateT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.ImageSpace import ImageSpaceT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.CoordinateUnits import CoordinateUnits  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.TrackTraces import TrackTracesT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.TrackTrace import TrackTraceT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.Classifications import ClassificationsT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.Classification import ClassificationT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.ClassificationCandidate import ClassificationCandidateT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.ClassificationKind import ClassificationKind  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.CameraContacts import CameraContactsT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.CameraContact import CameraContactT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.CameraContactResult import CameraContactResultT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.PersonPresences import PersonPresencesT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.PersonPresence import PersonPresenceT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.PersonPresenceResult import PersonPresenceResultT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.GazeAngles import GazeAnglesT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.GazeMeasurement import GazeMeasurementT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.GazeMeasurements import GazeMeasurementsT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.ObjectTrack import ObjectTrackT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.TrackIdentity import TrackIdentityT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.TrackingSample import TrackingSampleT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.TrackTracePoint import TrackTracePointT  # noqa: E402
from plumber.tracking import State, Clock  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.ObjectTracks import ObjectTracksT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.ObjectEmbedding import ObjectEmbeddingT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.ObjectEmbeddings import ObjectEmbeddingsT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.EmbeddingSpace import EmbeddingSpaceT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.EmbeddingMetric import EmbeddingMetric  # noqa: E402


def layer(infer_element_id: str) -> LayerInfoT:
    return LayerInfoT(
        model="model-a",
        inferElementId=infer_element_id,
        engine="test",
    )


def frame_payload() -> FrameContextT:
    return FrameContextT(
        layer=LayerInfoT(model="model-a", inferElementId="camera", engine="test",
                         producer=ProducerInfoT(component="camera", instanceId="camera")),
        video=VideoFrameContextT(
            object=ObjectMetaT(id=1),
            originalWidth=100,
            originalHeight=100,
            presentationTsNs=0,
        ),
    )


def box_payload(*boxes: tuple[int, float, float, float, float]) -> BoxDetectionsT:
    return BoxDetectionsT(
        layer=layer("infer0"),
        detections=[
            BoxDetectionT(
                object=ObjectMetaT(id=object_id, parentId=1),
                box=BoundingBoxT(x=x, y=y, width=w, height=h,
                                 space=ImageSpaceT(frameId=1, width=100, height=100, extentWidth=100, extentHeight=100)),
                confidence=0.9,
                classId=1,
                text="object",
            )
            for object_id, x, y, w, h in boxes
        ],
    )


def frame_results_with_boxes(*boxes: tuple[int, float, float, float, float]) -> FrameResults:
    frame_results = FrameResults()
    frame_results.add(frame_payload())
    if boxes:
        frame_results.add(box_payload(*boxes))
    return frame_results


def frame_results_frame(frame_results: FrameResults) -> FrameResultsFrame:
    return FrameResultsFrame(
        frame_counter=0,
        ndjson_record={},
        frame_results=frame_results,
    )


def gaze_measurement(yaw=0, pitch=0, subject=2):
    return GazeMeasurementT(object=ObjectMetaT(id=100 + (subject or 0), parentId=999),
                            subjectId=subject, angles=GazeAnglesT(yawDegrees=yaw, pitchDegrees=pitch), confidence=0)


def gaze_frame(measurements, subjects=None, tracks=False):
    result = FrameResults()
    result.add(frame_payload())
    boxes = subjects if subjects is not None else box_payload((2, 10, 10, 20, 20), (3, 60, 10, 20, 20))
    if tracks:
        result.add(ObjectTracksT(layer=boxes.layer, tracks=[ObjectTrackT(object=item.object, box=item.box,
                                                                         identity=TrackIdentityT(
                                                                             trackerId="tracker", sessionId="session", trackId=item.object.id),
                                                                         sample=TrackingSampleT(frameIndex=1, elapsedMs=10, timeSource=Clock.MediaDelta, state=State.Observed))
                                                            for item in boxes.detections]))
    else:
        result.add(boxes)
    result.add(GazeMeasurementsT(layer=layer("gaze"), measurements=measurements))
    return frame_results_frame(FrameResults(result.serialize()))


class FrameResultsCompareTests(unittest.TestCase):
    def setUp(self) -> None:
        self.args = SimpleNamespace(verbose=False)

    def test_verbose_output_uses_packet_identity_without_wrapper_counter(self):
        results = FrameResults()
        results.add(FrameIdentityT(frameId=17))
        frame = FrameResultsFrame(frame_counter=None, ndjson_record={}, frame_results=results)
        self.args.verbose = True
        output = io.StringIO()
        with redirect_stdout(output):
            ok, message = compare_frame_results_frame(self.args, frame, frame)
        self.assertTrue(ok, message)
        self.assertIn("comparing frame: 17 ", output.getvalue())
        self.assertNotIn("None", output.getvalue())

    def test_frame_identity_does_not_change_semantic_comparison(self):
        reference = frame_results_frame(frame_results_with_boxes((2, 10, 10, 20, 20)))
        for ids in ((), (0,), (2**64 - 1,), (None,), (0, 0), (0, 1)):
            with self.subTest(ids=ids):
                result = frame_results_with_boxes((2, 10, 10, 20, 20))
                for frame_id in ids:
                    result.add(FrameIdentityT(frameId=frame_id))
                frame = frame_results_frame(FrameResults(result.serialize()))
                valid = len(ids) < 2 and None not in ids
                for other in (reference, frame):
                    ok, message = compare_frame_results_frame(self.args, other, frame)
                    self.assertEqual(ok, valid, message)
                if valid:
                    reference = frame

    def test_audio_classifications_compare_windows_without_original_buffers_or_spatial_subjects(self):
        def window(**changes):
            return AudioWindowT(**{"sourceId": "audio/pcm", "sessionId": "run-a", "segmentIndex": 1,
                                   "sampleRateHz": 16000, "windowStartSample": 0, "windowEndSample": 512,
                                   "windowStartTsNs": 0, "windowEndTsNs": 32000000, "discontinuity": True, **changes})

        def frame(*windows, id_offset=0, classes=None, **changes):
            result = FrameResults()
            for index, audio in enumerate(windows):
                producer = LayerInfoT(inferElementId="audio", model="keywords",
                                      producer=ProducerInfoT(component="test", instanceId="audio/output"))
                subject_id = id_offset + 100 + index
                if audio is not None:
                    audio.object = ObjectMetaT(id=subject_id)
                    result.add(AudioWindowsT(layer=producer, windows=[audio]))
                result.add(ClassificationsT(layer=producer, classifications=[ClassificationT(**{
                    "object": ObjectMetaT(id=id_offset + index + 3, parentId=999), "kind": ClassificationKind.Categorical,
                    "labelSet": "test:commands-v1", "subjectId": subject_id if audio is not None else None,
                    "candidates": [ClassificationCandidateT(classId=classes[index] if classes else 0, confidence=0, text="open")], **changes})]))
            return frame_results_frame(FrameResults(result.serialize()))

        first, second = window(), window(windowStartSample=256, windowEndSample=768, discontinuity=False,
                                         windowStartTsNs=16000000, windowEndTsNs=48000000)
        reference = frame(first, second)
        renamed_session = frame(window(sessionId="run-b", windowStartSample=256, windowEndSample=768,
                                       windowStartTsNs=16000000, windowEndTsNs=48000000, discontinuity=False),
                                window(sessionId="run-b"), id_offset=1000)
        self.assertTrue(compare_frame_results_frame(self.args, reference, renamed_session)[0])
        self.assertFalse(compare_frame_results_frame(
            self.args, frame(first, second, classes=[0, 1]), frame(first, second, classes=[1, 0]))[0])
        empty = frame(first, candidates=[])
        self.assertTrue(compare_frame_results_frame(self.args, empty, empty)[0])
        unknown_pts = frame(window(windowStartTsNs=None, windowEndTsNs=None))
        self.assertTrue(compare_frame_results_frame(self.args, unknown_pts, unknown_pts)[0])

        for changes in ({"sourceId": "other/pcm"}, {"segmentIndex": 2}, {"sampleRateHz": 8000},
                        {"windowStartSample": 1}, {"windowEndSample": 513}, {"discontinuity": False},
                        {"windowStartTsNs": None, "windowEndTsNs": None},
                        {"windowStartTsNs": 1}, {"windowEndTsNs": 32000001}):
            with self.subTest(changes=changes):
                for candidates in ([], [ClassificationCandidateT(classId=0, confidence=0, text="open")]):
                    self.assertFalse(compare_frame_results_frame(
                        self.args, frame(first, candidates=candidates), frame(window(**changes), candidates=candidates))[0])
        for other in (frame(None), empty,
                      frame(first, candidates=[ClassificationCandidateT(classId=1, text="open")])):
            self.assertFalse(compare_frame_results_frame(self.args, frame(first), other)[0])
            self.assertFalse(compare_frame_results_frame(self.args, other, frame(first))[0])

        for invalid in (frame(AudioWindowT()), frame(window(sourceId="")), frame(window(sessionId="")),
                        frame(window(segmentIndex=0)), frame(window(sampleRateHz=0)),
                        frame(window(windowEndSample=0)), frame(window(windowEndTsNs=None)),
                        frame(window(windowStartTsNs=None)), frame(window(windowEndTsNs=0)),
                        frame(first, subjectId=0), frame(first, subjectId=1),
                        frame(first, first), frame(first, window(sessionId="other", windowStartSample=256)),
                        frame(first, candidates=[ClassificationCandidateT(classId=0, confidence=float("nan"))])):
            self.assertFalse(compare_frame_results_frame(self.args, invalid, invalid)[0])

    def test_audio_classification_subjects_reject_missing_and_duplicate_observations(self):
        def packet(mode):
            result = FrameResults()
            producer = LayerInfoT(producer=ProducerInfoT(instanceId="audio/output", component="test"))
            result.add(ClassificationsT(layer=producer, classifications=[ClassificationT(
                object=ObjectMetaT(id=10), subjectId=5, kind=ClassificationKind.Categorical,
                labelSet="commands", candidates=[])]))
            windows = []
            if mode != "missing":
                windows.append(AudioWindowT(object=ObjectMetaT(id=5), sourceId="audio/pcm", sessionId="run",
                                            segmentIndex=1, sampleRateHz=16000, windowEndSample=512))
            if mode == "duplicate":
                windows.append(AudioWindowT(object=ObjectMetaT(id=5), sourceId="audio/pcm", sessionId="run",
                                            segmentIndex=1, sampleRateHz=16000, windowStartSample=256, windowEndSample=768))
            result.add(AudioWindowsT(layer=producer, windows=windows))
            if mode == "spatial-collision":
                result.add(FrameContextT(video=VideoFrameContextT(
                    object=ObjectMetaT(id=5), originalWidth=100, originalHeight=100)))
            return frame_results_frame(FrameResults(result.serialize()))
        good = packet("valid")
        self.assertTrue(compare_frame_results_frame(self.args, good, good)[0])
        for mode in ("missing", "duplicate", "spatial-collision"):
            invalid = packet(mode)
            self.assertFalse(compare_frame_results_frame(self.args, invalid, invalid)[0], mode)

    def test_standalone_audio_windows_reject_packet_local_id_collisions(self):
        def packet(ids, separate=False, spatial_collision=False):
            result = FrameResults()
            windows = [AudioWindowT(object=ObjectMetaT(id=identity), sourceId="audio/pcm", sessionId="run",
                                    segmentIndex=1, sampleRateHz=16000, windowStartSample=index * 256,
                                    windowEndSample=index * 256 + 512) for index, identity in enumerate(ids)]
            for index, group in enumerate(([window] for window in windows) if separate else [windows]):
                result.add(AudioWindowsT(layer=LayerInfoT(producer=ProducerInfoT(
                    instanceId=f"audio/{index}", component="test")), windows=group))
            if spatial_collision:
                result.add(FrameContextT(video=VideoFrameContextT(
                    object=ObjectMetaT(id=ids[0]), originalWidth=100, originalHeight=100)))
            return frame_results_frame(FrameResults(result.serialize()))

        for separate in (False, True):
            with self.subTest(separate=separate):
                valid = packet([5, 6], separate)
                self.assertTrue(compare_frame_results_frame(self.args, valid, packet([15, 16], separate))[0])
                duplicate = packet([5, 5], separate)
                self.assertFalse(compare_frame_results_frame(self.args, valid, duplicate)[0])
                self.assertFalse(compare_frame_results_frame(self.args, duplicate, duplicate)[0])
        collision = packet([5, 6], spatial_collision=True)
        self.assertFalse(compare_frame_results_frame(self.args, collision, collision)[0])

    def test_subjectless_keyword_classifications_preserve_identity_and_subject_checks(self):
        def frame(subject=None, producer="keywords/output", parent=0, **changes):
            result = FrameResults()
            # Both modalities may share a packet; neither supplies an implicit subject.
            context = frame_payload()
            context.audio = AudioFrameContextT(object=ObjectMetaT(id=2), originalChannels=1,
                                               originalFrequency=16000, originalSampleCount=512)
            result.add(context)
            result.add(ClassificationsT(
                layer=LayerInfoT(model="commands", inferElementId="keywords",
                                 producer=ProducerInfoT(instanceId=producer, component="test")),
                classifications=[ClassificationT(**{
                    "object": ObjectMetaT(id=3, parentId=parent), "subjectId": subject,
                    "kind": ClassificationKind.Categorical, "labelSet": "test:commands-v1",
                    "candidates": [ClassificationCandidateT(classId=0, text="open", confidence=.9)],
                    **changes})]))
            return frame_results_frame(FrameResults(result.serialize()))

        reference = frame()
        for equivalent in (
            frame(), frame(parent=999),
            frame(candidates=[ClassificationCandidateT(classId=0, text="renamed", confidence=0)]),
            frame(candidates=[ClassificationCandidateT(classId=0, text="open", confidence=None)]),
        ):
            ok, message = compare_frame_results_frame(self.args, reference, equivalent)
            self.assertTrue(ok, message)

        for different in (
            frame(producer="other/output"), frame(labelSet="other:v1"),
            frame(candidates=[ClassificationCandidateT(classId=1, text="open", confidence=.9)]),
            frame(subject=1),
        ):
            self.assertFalse(compare_frame_results_frame(self.args, reference, different)[0])
            self.assertFalse(compare_frame_results_frame(self.args, different, reference)[0])

        for invalid in (
            frame(labelSet=""), frame(kind=ClassificationKind.Unspecified),
            frame(candidates=[ClassificationCandidateT(text="open", confidence=.9)]),
            frame(candidates=[ClassificationCandidateT(classId=0, confidence=float("nan"))]),
            frame(candidates=[ClassificationCandidateT(classId=0, confidence=1.1)]),
            frame(kind=ClassificationKind.RecognizedText, labelSet="",
                  candidates=[ClassificationCandidateT(text="open")]),
            frame(subject=0), frame(subject=999), frame(subject=2),
        ):
            self.assertFalse(compare_frame_results_frame(self.args, invalid, invalid)[0])

        bound = frame(subject=1)
        self.assertTrue(compare_frame_results_frame(self.args, bound, bound)[0])
        bound.frame_results.add(frame_payload())
        ambiguous = frame_results_frame(FrameResults(bound.frame_results.serialize()))
        self.assertFalse(compare_frame_results_frame(self.args, ambiguous, ambiguous)[0])

    def test_empty_candidates_respect_subject_kind_and_label_set(self):
        def make(kind=ClassificationKind.Categorical, label_set="test:labels", subject=1, candidates=()):
            result = frame_results_with_boxes()
            result.add(ClassificationsT(layer=LayerInfoT(model="empty-classifier"), classifications=[
                ClassificationT(subjectId=subject, kind=kind, labelSet=label_set, candidates=list(candidates))]))
            return frame_results_frame(FrameResults(result.serialize()))

        categorical = make()
        text = make(kind=ClassificationKind.RecognizedText, label_set="")
        for value in (categorical, text):
            self.assertTrue(compare_frame_results_frame(self.args, value, value)[0])
        for other in (make(label_set="other"), text,
                      make(candidates=[ClassificationCandidateT(classId=0, confidence=.9)])):
            self.assertFalse(compare_frame_results_frame(self.args, categorical, other)[0])
            self.assertFalse(compare_frame_results_frame(self.args, other, categorical)[0])
        for invalid in (make(label_set=""), make(kind=99), make(subject=999),
                        make(kind=ClassificationKind.RecognizedText)):
            self.assertFalse(compare_frame_results_frame(self.args, invalid, invalid)[0])

    def test_track_subject_identity_survives_coincident_geometry_and_run_local_ids(self):
        cases = (
            ("gaze", lambda subject, value: GazeMeasurementT(subjectId=subject, angles=GazeAnglesT(yawDegrees=10 + 70 * value, pitchDegrees=0)),
             lambda values: GazeMeasurementsT(layer=layer("reader"), measurements=values)),
            ("classification", lambda subject, value: ClassificationT(subjectId=subject, kind=ClassificationKind.Categorical, labelSet="test:labels",
                                                                      candidates=[ClassificationCandidateT(classId=value)]),
             lambda values: ClassificationsT(layer=layer("reader"), classifications=values)),
            ("contact", lambda subject, value: CameraContactT(subjectId=subject, result=CameraContactResultT(inContact=bool(value))),
             lambda values: CameraContactsT(layer=layer("reader"), contacts=values)),
            ("presence", lambda subject, value: PersonPresenceT(subjectId=subject, result=PersonPresenceResultT(personPresent=bool(value))),
             lambda values: PersonPresencesT(layer=layer("reader"), presences=values)),
            ("embedding", lambda subject, value: ObjectEmbeddingT(subjectId=subject, values=[1 - value, value],
                                                                  space=EmbeddingSpaceT(id="test:space", dimensions=2, metric=EmbeddingMetric.Cosine)),
             lambda values: ObjectEmbeddingsT(layer=layer("reader"), embeddings=values)),
        )
        for name, item, root in cases:
            def frame(swapped=False, offset=0, reverse=False):
                identifiers = [10 + offset, 20 + offset]
                tracks = [ObjectTrackT(object=ObjectMetaT(id=identifier),
                                       identity=TrackIdentityT(trackerId="tracker",
                                                               sessionId=f"run-{offset}", trackId=index + 1),
                                       sample=TrackingSampleT(frameIndex=1, elapsedMs=10,
                                                              timeSource=Clock.MediaDelta, state=State.Observed),
                                       box=box_payload((identifier, 10, 10, 20, 20)).detections[0].box)
                          for index, identifier in enumerate(identifiers)]
                values = [item(identifiers[1 - index if swapped else index], index) for index in range(2)]
                if reverse:
                    tracks.reverse()
                    values.reverse()
                result = FrameResults()
                result.add(ObjectTracksT(layer=layer("tracker"), tracks=tracks))
                result.add(root(values))
                return frame_results_frame(FrameResults(result.serialize()))

            with self.subTest(kind=name):
                reference = frame()
                self.assertTrue(compare_frame_results_frame(self.args, reference, frame(offset=1000, reverse=True))[0])
                self.assertFalse(compare_frame_results_frame(self.args, reference, frame(swapped=True, offset=1000))[0])

    def test_audio_windows_do_not_require_resident_derivation_parents(self):
        from open_perception_kit.fb.open_perception_kit.metadata.VoiceActivityDetection import VoiceActivityDetectionT
        from open_perception_kit.fb.open_perception_kit.metadata.VoiceActivityDetections import VoiceActivityDetectionsT
        from open_perception_kit.fb.open_perception_kit.metadata.TurnDetection import TurnDetectionT
        from open_perception_kit.fb.open_perception_kit.metadata.TurnDetections import TurnDetectionsT
        for item_type, root_type, score, decision in (
            (VoiceActivityDetectionT, VoiceActivityDetectionsT, "speechProbability", "speechActive"),
            (TurnDetectionT, TurnDetectionsT, "turnProbability", "turnComplete"),
        ):
            def frame(parent, producer="audio/parser", **changes):
                data = {score: 0, decision: False, "windowStartSample": 0, "windowEndSample": 512,
                        "windowStartTsNs": 0, "windowEndTsNs": 32000000, **changes}
                value = item_type(object=ObjectMetaT(id=1, parentId=parent), **data)
                info = layer("audio0")
                info.producer = ProducerInfoT(instanceId=producer, component="test", implementation="test")
                envelope = FrameResults()
                envelope.add(root_type(layer=info, detections=[value]))
                return frame_results_frame(FrameResults(envelope.serialize()))

            with self.subTest(root=root_type.__name__):
                reference = frame(0)
                self.assertTrue(compare_frame_results_frame(self.args, reference, frame(999))[0])
                self.assertTrue(compare_frame_results_frame(self.args, frame(999), frame(123))[0])
                unknown_time = frame(999, windowStartTsNs=None, windowEndTsNs=None)
                self.assertTrue(compare_frame_results_frame(self.args, unknown_time, unknown_time)[0])
                self.assertFalse(compare_frame_results_frame(
                    self.args, reference, frame(999, producer="other/parser"))[0])
                for changes in ({"windowEndSample": 1024}, {decision: True}, {score: .5},
                                {"windowStartTsNs": None, "windowEndTsNs": None}):
                    self.assertFalse(compare_frame_results_frame(self.args, reference, frame(999, **changes))[0])
                for changes in ({score: None}, {score: float("nan")}, {decision: None},
                                {"windowEndSample": 0}, {"windowStartTsNs": None}):
                    invalid = frame(999, **changes)
                    self.assertFalse(compare_frame_results_frame(self.args, invalid, invalid)[0])

    def test_pitch_roundtrip_comparison_and_invalid_measurements(self):
        from open_perception_kit.fb.open_perception_kit.metadata.PitchEstimate import PitchEstimateT
        from open_perception_kit.fb.open_perception_kit.metadata.PitchEstimates import PitchEstimatesT

        def frame(**changes):
            values = {"frequencyHz": 440.0, "periodicity": 0.8, "voiced": True,
                      "windowStartSample": 0, "windowEndSample": 1024,
                      "windowStartTsNs": 0, "windowEndTsNs": 64000000,
                      "discontinuity": True, **changes}
            result = FrameResults()
            result.add(PitchEstimatesT(layer=layer("pitch0"), estimates=[PitchEstimateT(**values)]))
            return frame_results_frame(FrameResults(result.serialize()))

        reference = frame()
        self.assertTrue(compare_frame_results_frame(self.args, reference, frame())[0])
        self.assertTrue(compare_frame_results_frame(self.args, reference, frame(frequencyHz=440.1))[0])
        for changes in ({"frequencyHz": 880.0}, {"periodicity": 0.5},
                        {"windowEndSample": 1184}, {"discontinuity": False},
                        {"windowStartTsNs": None, "windowEndTsNs": None}):
            self.assertFalse(compare_frame_results_frame(self.args, reference, frame(**changes))[0])
        for changes in ({"frequencyHz": None}, {"frequencyHz": 0}, {"frequencyHz": float("nan")},
                        {"frequencyHz": float("inf")}, {"periodicity": -1}, {"periodicity": 1.1},
                        {"voiced": None}, {"voiced": False}, {"windowEndSample": 0},
                        {"windowStartTsNs": None}):
            invalid = frame(**changes)
            self.assertFalse(compare_frame_results_frame(self.args, invalid, invalid)[0])
        for score in (None, 0, 1):
            unvoiced = frame(voiced=False, frequencyHz=None, periodicity=score,
                             windowStartTsNs=None, windowEndTsNs=None)
            self.assertTrue(compare_frame_results_frame(self.args, unvoiced, unvoiced)[0])
        unknown_score = frame(periodicity=None)
        self.assertTrue(compare_frame_results_frame(self.args, unknown_score, unknown_score)[0])
        self.assertFalse(compare_frame_results_frame(self.args, reference, unknown_score)[0])

    def test_unsupported_payloads_do_not_disappear_into_a_successful_comparison(self):
        from open_perception_kit.packet import external_key
        opaque = FrameResults()
        opaque.add(external_key("test:unsupported"), b"caller-owned protocol")
        ok, message = compare_frame_results_frame(self.args, frame_results_frame(opaque), frame_results_frame(opaque))
        self.assertFalse(ok)
        self.assertIn("unsupported", message)
        invalid = frame_results_frame(FrameResults(b"not a packet"))
        self.assertFalse(compare_frame_results_frame(self.args, invalid, invalid)[0])
        import flatbuffers
        from open_perception_kit.internalfb.WireEnvelope import WireEnvelope, WireEnvelopeT
        from open_perception_kit.sdk import ENVELOPE_FILE_IDENTIFIER
        valid = frame_results_with_boxes()
        wire = WireEnvelopeT.InitFromObj(WireEnvelope.GetRootAs(valid.serialize(), 0))
        wire.payloads[0].blob = [0, 0, 0, 0]
        builder = flatbuffers.Builder(256)
        builder.Finish(wire.Pack(builder), file_identifier=ENVELOPE_FILE_IDENTIFIER)
        malformed = FrameResults(bytes(builder.Output()))
        self.assertTrue(malformed.valid())
        self.assertFalse(compare_frame_results_frame(
            self.args, frame_results_frame(malformed), frame_results_frame(malformed))[0])

    def test_declared_empty_classification_is_distinct_from_missing_or_unavailable(self):
        result = frame_results_with_boxes()
        result.add(ClassificationsT(layer=layer("classifier"), classifications=[
            ClassificationT(subjectId=1, kind=ClassificationKind.Categorical, labelSet="test:labels", candidates=[])]))
        empty = frame_results_frame(FrameResults(result.serialize()))
        self.assertTrue(compare_frame_results_frame(self.args, empty, empty)[0])
        self.assertFalse(compare_frame_results_frame(self.args, empty,
                         frame_results_frame(frame_results_with_boxes()))[0])

    def test_embeddings_require_declared_compatible_spaces_and_usable_values(self):
        def make(values, space_id="test:a", dimensions=None, metric=EmbeddingMetric.Cosine):
            result = frame_results_with_boxes((2, 10, 10, 20, 20))
            space = EmbeddingSpaceT(id=space_id, dimensions=len(
                values) if dimensions is None else dimensions, metric=metric)
            result.add(ObjectEmbeddingsT(layer=layer("embedding"), embeddings=[
                ObjectEmbeddingT(object=ObjectMetaT(id=10, parentId=999), subjectId=2, space=space, values=values)]))
            return frame_results_frame(FrameResults(result.serialize()))
        expected = make([1, 0])
        for actual, matches in [(make([3, 0]), True), (make([1, 0], "test:b"), False),
                                (make([1, 0], ""), False), (make([1, 0], dimensions=3), False),
                                (make([1, 0], metric=EmbeddingMetric.Unspecified), False)]:
            ok, message = compare_frame_results_frame(self.args, expected, actual)
            self.assertEqual(ok, matches, message)
        for values in ([], [0, 0], [float("nan"), 1], [float("inf"), 1]):
            invalid = make(values)
            self.assertFalse(compare_frame_results_frame(self.args, invalid, invalid)[0])
        for values in ([3e38, 3e38], [1e-44, 1e-44]):
            value = make(values)
            ok, message = compare_frame_results_frame(self.args, value, value)
            self.assertTrue(ok, message)

    def test_embedding_subjects_and_multiple_spaces_are_not_collapsed(self):
        def make(assignments):
            result = frame_results_with_boxes((2, 10, 10, 20, 20), (3, 60, 10, 20, 20))
            result.add(ObjectEmbeddingsT(layer=layer("embedding"), embeddings=[
                ObjectEmbeddingT(object=ObjectMetaT(id=10+index, parentId=2), subjectId=subject,
                                 space=EmbeddingSpaceT(id=space, dimensions=2, metric=EmbeddingMetric.Cosine), values=values)
                for index, (subject, space, values) in enumerate(assignments)]))
            return frame_results_frame(FrameResults(result.serialize()))
        entries = [(2, "test:a", [1, 0]), (3, "test:a", [0, 1]), (2, "test:b", [0, 1])]
        expected = make(entries)
        for actual, matches in [(make(list(reversed(entries))), True),
                                (make([(3, "test:a", [1, 0]), (2, "test:a", [0, 1]), entries[2]]), False),
                                (make([(None, "test:a", [1, 0]), *entries[1:]]), False),
                                (make(entries[:2]), False)]:
            ok, message = compare_frame_results_frame(self.args, expected, actual)
            self.assertEqual(ok, matches, message)

    def test_gaze_subjects_retain_detector_producer_identity(self):
        def make(identity_field, swapped=False, offset=0, reverse=False):
            result = frame_results_with_boxes()
            measurements = []
            for index in ((1, 0) if reverse else (0, 1)):
                subject = 2 + index + offset
                boxes = box_payload((subject, 10, 10, 20, 20))
                boxes.layer.producer = ProducerInfoT(component="detector", instanceId="same")
                setattr(boxes.layer.producer, identity_field, str(index))
                result.add(boxes)
                yaw = (-20 if index == 0 else 20) * (-1 if swapped else 1)
                measurements.append(gaze_measurement(yaw=yaw, subject=subject))
            result.add(GazeMeasurementsT(layer=layer("secondary"), measurements=measurements))
            return frame_results_frame(FrameResults(result.serialize()))
        for identity_field in ("component", "instanceId"):
            for swapped in (False, True):
                ok, message = compare_frame_results_frame(self.args, make(identity_field),
                                                          make(identity_field, swapped=swapped, offset=10, reverse=True))
                self.assertEqual(ok, not swapped, message)

    def test_gaze_uses_wrapped_degrees_and_keeps_the_existing_tolerance(self):
        for left, right, matches in [((-180, 0), (179, 0), True), ((0, -180), (0, 179), True),
                                     ((10, 15), (370, -345), True), ((-180, 0), (176, 0), False),
                                     ((0, 0), (0, 0), True)]:
            ok, message = compare_frame_results_frame(self.args, gaze_frame([gaze_measurement(*left)]),
                                                      gaze_frame([gaze_measurement(*right)]))
            self.assertEqual(ok, matches, message)
        items = []
        for yaw in (-180, 176):
            snapshot = normalize_frame_results(gaze_frame([gaze_measurement(yaw)]).frame_results)
            items.append(next(item for payload in snapshot.payloads.values() for item in payload.items
                              if item["item_type"] == "GazeMeasurement"))
        self.assertAlmostEqual(distance_gaze(items[0], items[1], items[0]["subject"], items[1]["subject"]), 4 / 180)

    def test_gaze_rejects_unavailable_nonfinite_and_unresolved_subjects(self):
        unavailable = gaze_measurement()
        unavailable.angles = None
        unavailable.confidence = None
        for item in [unavailable, gaze_measurement(float("nan")), gaze_measurement(pitch=float("inf")),
                     gaze_measurement(subject=None), gaze_measurement(subject=0), gaze_measurement(subject=77)]:
            ok, message = compare_frame_results_frame(self.args, gaze_frame([gaze_measurement()]), gaze_frame([item]))
            self.assertFalse(ok, message)
        duplicate = box_payload((2, 10, 10, 20, 20), (2, 60, 10, 20, 20))
        frame = gaze_frame([gaze_measurement()], duplicate)
        ok, message = compare_frame_results_frame(self.args, frame, frame)
        self.assertFalse(ok)
        self.assertIn("ambiguous", message)
        duplicate.detections[1].box = None
        snapshot = normalize_frame_results(gaze_frame([gaze_measurement()], duplicate).frame_results)
        item = next(item for payload in snapshot.payloads.values()
                    for item in payload.items if item["item_type"] == "GazeMeasurement")
        self.assertIsNone(item["subject"])

    def test_gaze_matches_box_or_track_observations_without_swapping_subjects(self):
        for tracks in (False, True):
            expected = gaze_frame([gaze_measurement(30, subject=2), gaze_measurement(-30, subject=3)], tracks=tracks)
            reordered = gaze_frame([gaze_measurement(-30, subject=3), gaze_measurement(30, subject=2)], tracks=tracks)
            ok, message = compare_frame_results_frame(self.args, expected, reordered)
            self.assertTrue(ok, message)
            swapped = gaze_frame([gaze_measurement(-30, subject=2), gaze_measurement(30, subject=3)], tracks=tracks)
            ok, message = compare_frame_results_frame(self.args, expected, swapped)
            self.assertFalse(ok, message)

    def test_classification_uses_label_set_and_class_id(self):
        def make(label_set, class_id, text, kind=ClassificationKind.Categorical, confidence=.9):
            result = frame_results_with_boxes()
            result.add(ClassificationsT(layer=layer("infer0"), classifications=[
                ClassificationT(object=ObjectMetaT(id=10, parentId=999), subjectId=1, labelSet=label_set, kind=kind,
                                candidates=[ClassificationCandidateT(classId=class_id, text=text, confidence=confidence)])]))
            return frame_results_frame(FrameResults(result.serialize()))

        expected = make("set-a", 7, "label")
        for actual, matches in [(make("set-a", 8, "label"), False),
                                (make("set-b", 7, "label"), False),
                                (make("set-a", 7, "renamed"), True),
                                (make("", 7, "label"), False)]:
            ok, message = compare_frame_results_frame(self.args, expected, actual)
            self.assertEqual(ok, matches, message)
        for text, matches in [("Hello\n世界", True), ("different", False)]:
            ok, message = compare_frame_results_frame(self.args, make("", None, "Hello\n世界", ClassificationKind.RecognizedText),
                                                      make("", None, text, ClassificationKind.RecognizedText))
            self.assertEqual(ok, matches, message)
        for actual, matches in [(make("set-a", 0, "renamed"), True),
                                (make("set-a", None, "zero"), False),
                                (make("", None, "zero"), False)]:
            ok, message = compare_frame_results_frame(self.args, make("set-a", 0, "zero"), actual)
            self.assertEqual(ok, matches, message)
        ok, message = compare_frame_results_frame(self.args, make("", 7, "label"), make("", 7, "label"))
        self.assertFalse(ok, message)
        for kind in (ClassificationKind.Categorical, ClassificationKind.Unspecified):
            unknown = make("", None, "same text", kind)
            self.assertFalse(compare_frame_results_frame(self.args, unknown, unknown)[0])
        bad = make("set-a", 7, "label", confidence=float("nan"))
        self.assertFalse(compare_frame_results_frame(self.args, expected, bad)[0])

    def test_contact_outcomes_do_not_depend_on_diagnostic_model_indices(self):
        def make(outcome, index=None, selected=True, confidence=.5):
            result = frame_results_with_boxes((2, 10, 10, 20, 20))
            result.add(CameraContactsT(layer=layer("infer0"), contacts=[
                CameraContactT(object=ObjectMetaT(id=10), subjectId=2, result=CameraContactResultT(
                    inContact=outcome, modelClassIndex=index, confidence=confidence) if selected else None)]))
            return frame_results_frame(FrameResults(result.serialize()))

        for actual, matches in [(make(True, 0), True), (make(True, 99), True),
                                (make(False, 1), False), (make(True, selected=False), False),
                                (make(True, confidence=float("nan")), False)]:
            ok, message = compare_frame_results_frame(self.args, make(True, 1), actual)
            self.assertEqual(ok, matches, message)

    def test_presence_compares_decisions_without_guessing_probability_units(self):
        def make(outcome, yes=None, no=None):
            result = frame_results_with_boxes()
            result.add(PersonPresencesT(layer=layer("infer0"), presences=[
                PersonPresenceT(object=ObjectMetaT(id=10), subjectId=1,
                                result=PersonPresenceResultT(personPresent=outcome, yesScore=yes, noScore=no))]))
            return frame_results_frame(FrameResults(result.serialize()))

        for actual, matches in [(make(True, 2, -1), True), (make(False, .2, .8), False),
                                (make(True), True), (make(True, .8, float("nan")), False),
                                (make(True, .8, None), False)]:
            ok, message = compare_frame_results_frame(self.args, make(True, .8, .2), actual)
            self.assertEqual(ok, matches, message)

    def test_domain_results_cannot_swap_subject_associations(self):
        def make(kind, assignments, boxes=((2, 10, 10, 20, 20), (3, 60, 10, 20, 20))):
            result = frame_results_with_boxes(*boxes)
            objects = [ObjectMetaT(id=100+i, parentId=2) for i in range(len(assignments))]
            if kind == "classification":
                result.add(ClassificationsT(layer=layer("secondary"), classifications=[
                    ClassificationT(object=obj, subjectId=subject, kind=ClassificationKind.Categorical, labelSet="test:labels",
                                    candidates=[ClassificationCandidateT(classId=value)])
                    for obj, (subject, value) in zip(objects, assignments)]))
            elif kind == "contact":
                result.add(CameraContactsT(layer=layer("secondary"), contacts=[
                    CameraContactT(object=obj, subjectId=subject, result=CameraContactResultT(inContact=bool(value)))
                    for obj, (subject, value) in zip(objects, assignments)]))
            else:
                result.add(PersonPresencesT(layer=layer("secondary"), presences=[
                    PersonPresenceT(object=obj, subjectId=subject,
                                    result=PersonPresenceResultT(personPresent=bool(value)))
                    for obj, (subject, value) in zip(objects, assignments)]))
            return frame_results_frame(FrameResults(result.serialize()))
        for kind in ("classification", "contact", "presence"):
            expected = make(kind, [(2, 1), (3, 0)])
            for actual, matches in [(make(kind, [(3, 0), (2, 1)]), True),
                                    (make(kind, [(2, 0), (3, 1)]), False),
                                    (make(kind, [(None, 1), (3, 0)]), False),
                                    (make(kind, [(20, 1), (30, 0)], ((20, 10, 10, 20, 20), (30, 60, 10, 20, 20))), True)]:
                ok, message = compare_frame_results_frame(self.args, expected, actual)
                self.assertEqual(ok, matches, f"{kind}: {message}")
            duplicate = make(kind, [(2, 1)], ((2, 10, 10, 20, 20), (2, 60, 10, 20, 20)))
            ok, message = compare_frame_results_frame(self.args, duplicate, duplicate)
            self.assertFalse(ok)
            self.assertIn("ambiguous", message)

    def test_compares_detection_exclusions_on_their_source_observations(self):
        box_type = "open_perception_kit.metadata.BoxDetections"

        def packet(records, ids=(10, 20), source="faces", family=box_type, member="gaze/input", revision=1,
                   coincident_classes=()):
            result = frame_results_with_boxes()
            for producer in ("faces", "people"):
                # Nearby boxes also pass the distance threshold when paired incorrectly.
                boxes = box_payload(*[(obj, 0.25 * i, 5, 90, 10) for i, obj in enumerate(ids)])
                for index, box in enumerate(boxes.detections):
                    if coincident_classes:
                        box.box.x = 0
                        box.classId, box.text = coincident_classes[index]
                    else:
                        box.classId = index
                boxes.layer.producer = ProducerInfoT(instanceId=producer)
                result.add(boxes)
            for excluded in records:
                result.add(FilteredDetectionsT(layer=LayerInfoT(producer=ProducerInfoT(instanceId=member)),
                                               sourceProducer=source, sourcePayloadType=family,
                                               filteredObjectIds=excluded, policyRevision=revision))
            return frame_results_frame(FrameResults(result.serialize()))

        def compare(expected, actual, matches):
            ok, reason = compare_frame_results_frame(self.args, expected, actual)
            self.assertEqual(ok, matches, reason)

        filtered = packet([[10]])
        compare(filtered, filtered, True)
        same_class = ((1, "face"), (1, "face"))
        compare(packet([[10]], coincident_classes=same_class),
                packet([[10]], ids=(20, 10), coincident_classes=same_class), True)
        for driver, seat in (((0, None), (1, None)), ((None, "driver"), (None, "seat"))):
            expected = packet([[10]], coincident_classes=(driver, seat))
            reordered = {"ids": (30, 40), "coincident_classes": (seat, driver)}
            compare(expected, packet([[40]], **reordered), True)
            compare(expected, packet([[30]], **reordered), False)
        compare(filtered, packet([[100]], ids=(100, 200), revision=2), True)
        compare(packet([[10, 20]]), packet([[20], [10, 20]]), True)
        compare(filtered, packet([[20]]), False)
        compare(filtered, packet([[10]], source="people"), False)
        compare(filtered, packet([[10]], member="tracker/input"), False)
        compare(packet([[]]), packet([]), False)
        compare(packet([[]]), packet([[]], source="people"), False)
        for malformed in (packet([[99]]), packet([[0]]), packet([[10]], ids=(10, 10)),
                          packet([[10]], family="open_perception_kit.metadata.ObjectTracks")):
            compare(malformed, malformed, False)

    def test_matches_equivalent_frame_results_frames(self) -> None:
        gt_frame = frame_results_frame(frame_results_with_boxes((2, 10.0, 10.0, 20.0, 20.0)))
        out_frame = frame_results_frame(frame_results_with_boxes((2, 10.0, 10.0, 20.0, 20.0)))

        ok, msg = compare_frame_results_frame(self.args, gt_frame, out_frame)

        self.assertTrue(ok, msg)

    def test_classifications_cannot_swap_producers(self):
        def make(swapped=False):
            result = frame_results_with_boxes()
            for index, instance in enumerate(("a", "b")):
                source = layer("infer0")
                source.producer = ProducerInfoT(component="classifier", instanceId=instance)
                result.add(ClassificationsT(layer=source, classifications=[ClassificationT(
                    object=ObjectMetaT(id=10 + index), subjectId=1,
                    kind=ClassificationKind.Categorical, labelSet="test:labels",
                    candidates=[ClassificationCandidateT(classId=1-index if swapped else index)])]))
            return frame_results_frame(FrameResults(result.serialize()))
        self.assertTrue(compare_frame_results_frame(self.args, make(), make())[0])
        self.assertFalse(compare_frame_results_frame(self.args, make(), make(True))[0])

    def test_frame_subjects_require_unambiguous_source_correspondence(self):
        def make(distinct_sources, swapped=False, offset=0):
            result = FrameResults()
            for index in range(2):
                frame = frame_payload()
                frame.video.object.id = 1 + index + offset
                frame.video.originalWidth = 100 * (index + 1)
                if distinct_sources:
                    frame.layer.producer = ProducerInfoT(component="camera", instanceId=str(index))
                result.add(frame)
            result.add(ClassificationsT(layer=layer("infer0"), classifications=[
                ClassificationT(object=ObjectMetaT(id=100 + index), subjectId=1 + index + offset,
                                kind=ClassificationKind.Categorical, labelSet="test:labels",
                                candidates=[ClassificationCandidateT(classId=1-index if swapped else index)])
                for index in range(2)]))
            return frame_results_frame(FrameResults(result.serialize()))
        for distinct_sources in (False, True):
            for swapped in (False, True):
                ok, message = compare_frame_results_frame(self.args, make(distinct_sources),
                                                          make(distinct_sources, swapped=swapped, offset=10))
                self.assertEqual(ok, distinct_sources and not swapped, message)

    def test_reports_missing_payload(self) -> None:
        gt_frame = frame_results_frame(frame_results_with_boxes((2, 10.0, 10.0, 20.0, 20.0)))
        out_frame = frame_results_frame(frame_results_with_boxes())

        ok, msg = compare_frame_results_frame(self.args, gt_frame, out_frame)

        self.assertFalse(ok)
        self.assertIn("payload mismatch", msg)

    def test_normalized_crop_matches_full_frame_without_derivation_parent(self):
        expected = frame_results_with_boxes((2, 30.0, 30.0, 20.0, 10.0))
        actual = FrameResults()
        actual.add(frame_payload())
        payload = box_payload((7, 0.25, 0.5, 0.5, 0.5))
        box = payload.detections[0].box
        box.space = ImageSpaceT(frameId=99, width=100, height=100, originX=20, originY=20,
                                extentWidth=40, extentHeight=20)
        box.units = CoordinateUnits.Normalized
        payload.detections[0].object.parentId = 999  # Derivation does not determine geometry.
        actual.add(payload)
        ok, message = compare_frame_results_frame(self.args, frame_results_frame(expected), frame_results_frame(actual))
        self.assertTrue(ok, message)

    def test_missing_spatial_reference_is_an_error_not_a_parent_fallback(self):
        expected = frame_results_with_boxes((2, 10.0, 10.0, 20.0, 20.0))
        actual = FrameResults()
        actual.add(frame_payload())
        payload = box_payload((2, 10.0, 10.0, 20.0, 20.0))
        payload.detections[0].box.space = None
        actual.add(payload)
        ok, message = compare_frame_results_frame(self.args, frame_results_frame(expected), frame_results_frame(actual))
        self.assertFalse(ok)
        self.assertIn("spatial reference", message)

    def test_resized_trace_uses_each_sources_dimensions(self):
        frames = []
        for scale in (1, 2):
            frame = FrameResults()
            frame.add(TrackTracesT(layer=layer("tracker"), traces=[TrackTraceT(
                object=ObjectMetaT(id=7, parentId=999), identity=TrackIdentityT(trackerId="tracker", sessionId=str(scale), trackId=1),
                points=[TrackTracePointT(x=10 * scale, y=20 * scale,
                                         sample=TrackingSampleT(frameIndex=1, elapsedMs=10, timeSource=Clock.MediaDelta, state=State.Observed)),
                        TrackTracePointT(x=20 * scale, y=30 * scale,
                                         sample=TrackingSampleT(frameIndex=2, elapsedMs=20, timeSource=Clock.MediaDelta, state=State.Observed))],
                space=ImageSpaceT(frameId=scale, width=100 * scale, height=100 * scale,
                                  extentWidth=100 * scale, extentHeight=100 * scale))]))
            frames.append(frame_results_frame(frame))
        ok, message = compare_frame_results_frame(self.args, *frames)
        self.assertTrue(ok, message)

    def test_performance_measurements_remain_outside_comparison(self) -> None:
        expected = frame_results_with_boxes((2, 10.0, 10.0, 20.0, 20.0))
        actual = frame_results_with_boxes((2, 10.0, 10.0, 20.0, 20.0))
        measurements = PerformanceMeasurementsT()
        measurements.frameRate = FrameRateT()
        measurements.frameRate.fps = 23.5
        actual.add(measurements)
        ok, message = compare_frame_results_frame(self.args, frame_results_frame(expected), frame_results_frame(actual))
        self.assertTrue(ok, message)

    def test_reports_item_count_mismatch(self) -> None:
        gt_frame = frame_results_frame(frame_results_with_boxes((2, 10.0, 10.0, 20.0, 20.0)))
        out_frame = frame_results_frame(
            frame_results_with_boxes(
                (2, 10.0, 10.0, 20.0, 20.0),
                (3, 40.0, 40.0, 20.0, 20.0),
            )
        )

        ok, msg = compare_frame_results_frame(self.args, gt_frame, out_frame)

        self.assertFalse(ok)
        self.assertIn("count mismatch", msg)

    def test_reports_distance_failure(self) -> None:
        gt_frame = frame_results_frame(frame_results_with_boxes((2, 10.0, 10.0, 20.0, 20.0)))
        out_frame = frame_results_frame(frame_results_with_boxes((2, 70.0, 70.0, 20.0, 20.0)))

        ok, msg = compare_frame_results_frame(self.args, gt_frame, out_frame)

        self.assertFalse(ok)
        self.assertIn("distance too large", msg)


if __name__ == "__main__":
    unittest.main()
