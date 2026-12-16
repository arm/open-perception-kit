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

"""Transport through the actual SDK 1.5 baseline, not a mocked old decoder."""
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[3]
BASELINE = "7d4c03c80bc63c4d729029f7f9f486713e5f18bf"
sys.path.insert(0, str(ROOT / "generated/open_perception_kit/python/src"))
from open_perception_kit.packet import Envelope, ProducerIdentityStatus, decode  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.InferenceRegion import InferenceRegionT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.FrameContext import FrameContextT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.VideoFrameContext import VideoFrameContextT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.ObjectMeta import ObjectMetaT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.ImageSpace import ImageSpaceT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.PersonPresence import PersonPresenceT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.PersonPresenceResult import PersonPresenceResultT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.PersonPresences import PersonPresencesT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.Classifications import ClassificationsT  # noqa: E402


def baseline_archive():
    available = subprocess.run(["git", "cat-file", "-e", f"{BASELINE}:generated/open_perception_kit/python/src"],
                               cwd=ROOT, capture_output=True)
    if available.returncode:
        raise RuntimeError(
            f"SDK 1.5 compatibility fixture requires Git history at {BASELINE}. "
            "For a shallow checkout run `git fetch --unshallow origin`; otherwise run "
            f"`git fetch origin {BASELINE}`. This test does not fetch or skip missing history.")
    receipt = json.loads(subprocess.check_output([
        "git", "show", f"{BASELINE}:generated/open_perception_kit/open-perception-kit-manifest.json"], cwd=ROOT))
    if receipt["artifact"]["version"] != "1.5.0":
        raise RuntimeError("Compatibility fixture must use the actual SDK 1.5 receipt")
    return subprocess.check_output(["git", "archive", BASELINE, "generated/open_perception_kit/python/src"], cwd=ROOT)


class InferenceRegionTransportTest(unittest.TestCase):
    def test_15_known_classification_relay_retains_coverage_but_repacking_loses_it(self):
        from open_perception_kit.fb.open_perception_kit.metadata.Classification import ClassificationT
        from open_perception_kit.fb.open_perception_kit.metadata.ClassificationKind import ClassificationKind
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            with tarfile.open(fileobj=io.BytesIO(baseline_archive())) as archive:
                archive.extractall(root, filter="data")
            env = Envelope()
            env.add(FrameContextT(video=VideoFrameContextT(
                object=ObjectMetaT(id=7), originalWidth=640, originalHeight=480)))
            env.add(ClassificationsT(classifications=[ClassificationT(subjectId=7,
                                                                      kind=ClassificationKind.Categorical, labelSet="test", candidates=[],
                                                                      observedImage=ImageSpaceT(frameId=7, width=640, height=480,
                                                                                                originX=20, originY=40, extentWidth=200, extentHeight=120))]))
            incoming, relay, repacked = (root / name for name in ("new.bin", "relay.bin", "repacked.bin"))
            incoming.write_bytes(env.serialize())
            subprocess.run([sys.executable, "-c", '''
import sys
from pathlib import Path
from open_perception_kit.packet import Envelope, decode, ProducerIdentityStatus
from open_perception_kit.fb.open_perception_kit.metadata.Classifications import ClassificationsT
from open_perception_kit.fb.open_perception_kit.metadata.FrameContext import FrameContextT
env = decode(Path(sys.argv[1]).read_bytes())
assert env.valid() and env.producer_identity() == ProducerIdentityStatus.COMPATIBLE_MATCH
payload = next(env.for_each(ClassificationsT))
assert payload.classifications[0].subjectId == 7
assert not hasattr(payload.classifications[0], "observedImage")
Path(sys.argv[2]).write_bytes(env.serialize())
edited = Envelope()
edited.add(next(env.for_each(FrameContextT)))
edited.add(payload)
Path(sys.argv[3]).write_bytes(edited.serialize())
''', str(incoming), str(relay), str(repacked)], cwd=root,
                env={**os.environ, "PYTHONPATH": str(root / "generated/open_perception_kit/python/src")}, check=True)
            retained = next(decode(relay.read_bytes()).for_each(ClassificationsT)).classifications[0]
            self.assertEqual((retained.observedImage.originX, retained.observedImage.originY,
                              retained.observedImage.extentWidth, retained.observedImage.extentHeight), (20, 40, 200, 120))
            edited = next(decode(repacked.read_bytes()).for_each(ClassificationsT)).classifications[0]
            self.assertEqual(edited.subjectId, 7)
            self.assertIsNone(edited.observedImage)  # Documented loss: unknown, never full-frame.

    def test_scoped_negative_is_unknown_to_15_and_old_items_have_unknown_coverage(self):
        from open_perception_kit.fb.open_perception_kit.metadata.ScopedPersonPresences import ScopedPersonPresencesT
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            with tarfile.open(fileobj=io.BytesIO(baseline_archive())) as archive:
                archive.extractall(root, filter="data")
            env = Envelope()
            env.add(FrameContextT(video=VideoFrameContextT(
                object=ObjectMetaT(id=7), originalWidth=640, originalHeight=480)))
            env.add(ScopedPersonPresencesT(presences=[PersonPresenceT(
                subjectId=7, observedImage=ImageSpaceT(frameId=7, width=640, height=480,
                    originX=20, originY=40, extentWidth=200, extentHeight=120),
                result=PersonPresenceResultT(personPresent=False, yesScore=0, noScore=1))]))
            env.add(ScopedPersonPresencesT())  # Empty is valid; it is not a negative item.
            incoming, forwarded, legacy = (root / name for name in ("new.bin", "relay.bin", "old.bin"))
            incoming.write_bytes(env.serialize())
            subprocess.run([sys.executable, "-c", '''
import sys
from pathlib import Path
from open_perception_kit.packet import Envelope, decode, ProducerIdentityStatus
from open_perception_kit.fb.open_perception_kit.metadata.FrameContext import FrameContextT
from open_perception_kit.fb.open_perception_kit.metadata.PersonPresences import PersonPresencesT
from open_perception_kit.fb.open_perception_kit.metadata.PersonPresence import PersonPresenceT
from open_perception_kit.fb.open_perception_kit.metadata.PersonPresenceResult import PersonPresenceResultT
from open_perception_kit.fb.open_perception_kit.metadata.Classifications import ClassificationsT
from open_perception_kit.fb.open_perception_kit.metadata.Classification import ClassificationT
env = decode(Path(sys.argv[1]).read_bytes())
assert env.valid() and env.producer_identity() == ProducerIdentityStatus.COMPATIBLE_MATCH
assert env.size() == 3 and env.count(PersonPresencesT) == 0
assert list(env.for_each(PersonPresencesT)) == []
assert next(env.for_each(FrameContextT)).video.originalWidth == 640
Path(sys.argv[2]).write_bytes(env.serialize())
old = Envelope()
old.add(PersonPresencesT(presences=[PersonPresenceT(subjectId=7, result=PersonPresenceResultT(personPresent=False))]))
old.add(ClassificationsT(classifications=[ClassificationT(subjectId=7)]))
Path(sys.argv[3]).write_bytes(old.serialize())
''', str(incoming), str(forwarded), str(legacy)], cwd=root,
                env={**os.environ, "PYTHONPATH": str(root / "generated/open_perception_kit/python/src")}, check=True)
            relayed = decode(forwarded.read_bytes())
            self.assertEqual(relayed.count(PersonPresencesT), 0)
            self.assertEqual(relayed.count(FrameContextT), 1)
            scopes = list(relayed.for_each(ScopedPersonPresencesT))
            self.assertEqual(len(scopes), 2)
            self.assertFalse(scopes[1].presences)
            scoped = scopes[0].presences[0]
            self.assertFalse(scoped.result.personPresent)
            self.assertEqual((scoped.observedImage.frameId, scoped.observedImage.originX,
                              scoped.observedImage.extentWidth), (7, 20, 200))
            old = decode(legacy.read_bytes())
            self.assertEqual(old.producer_identity(), ProducerIdentityStatus.COMPATIBLE_MATCH)
            self.assertIsNone(next(old.for_each(PersonPresencesT)).presences[0].observedImage)
            self.assertIsNone(next(old.for_each(ClassificationsT)).classifications[0].observedImage)
            self.assertEqual(old.count(ScopedPersonPresencesT), 0)

    def test_missing_history_reports_explicit_prerequisite_without_fetching(self):
        with patch.object(subprocess, "run", return_value=subprocess.CompletedProcess([], 1)) as run:
            with self.assertRaisesRegex(RuntimeError, "git fetch --unshallow origin"):
                baseline_archive()
            self.assertEqual(run.call_count, 1)
            self.assertEqual(run.call_args.args[0][:3], ["git", "cat-file", "-e"])

    def test_old_same_major_reader_forwards_new_root_with_optional_boolean_intact(self):
        archived = baseline_archive()
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            with tarfile.open(fileobj=io.BytesIO(archived)) as archive:
                archive.extractall(root, filter="data")
            old_python = root / "generated/open_perception_kit/python/src"
            for explicit in (None, False, True):
                env = Envelope()
                env.add(FrameContextT(video=VideoFrameContextT(object=ObjectMetaT(id=7), originalWidth=65, originalHeight=47)))
                env.add(InferenceRegionT(space=ImageSpaceT(frameId=7, width=65, height=47,
                                                           extentWidth=65, extentHeight=47), explicitlyConfigured=explicit))
                incoming, outgoing = root / "incoming.bin", root / "forwarded.bin"
                incoming.write_bytes(env.serialize())
                subprocess.run([sys.executable, "-c", '''
import sys
from pathlib import Path
from open_perception_kit.packet import decode, ProducerIdentityStatus
from open_perception_kit.fb.open_perception_kit.metadata.FrameContext import FrameContextT
env = decode(Path(sys.argv[1]).read_bytes())
assert env.valid() and env.producer_identity() == ProducerIdentityStatus.COMPATIBLE_MATCH
assert env.size() == 2 and env.count(FrameContextT) == 1
Path(sys.argv[2]).write_bytes(env.serialize())
''', str(incoming), str(outgoing)], cwd=root,
                    env={**os.environ, "PYTHONPATH": str(old_python)}, check=True)
                forwarded = decode(outgoing.read_bytes())
                self.assertEqual(forwarded.producer_identity(), ProducerIdentityStatus.COMPATIBLE_MATCH)
                self.assertEqual(forwarded.size(), 2)
                region = next(forwarded.for_each(InferenceRegionT))
                self.assertIs(region.explicitlyConfigured, explicit)
                self.assertEqual(region.space.frameId, 7)


if __name__ == "__main__":
    unittest.main()
