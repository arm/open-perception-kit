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

"""Transport through the actual SDK 1.2 baseline, not a mocked old decoder."""
import io
import os
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "generated/open_perception_kit/python/src"))
from open_perception_kit.packet import Envelope, ProducerIdentityStatus, decode  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.InferenceRegion import InferenceRegionT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.FrameContext import FrameContextT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.VideoFrameContext import VideoFrameContextT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.ObjectMeta import ObjectMetaT  # noqa: E402
from open_perception_kit.fb.open_perception_kit.metadata.ImageSpace import ImageSpaceT  # noqa: E402


class InferenceRegionTransportTest(unittest.TestCase):
    def test_old_same_major_reader_forwards_new_root_with_optional_boolean_intact(self):
        archived = subprocess.check_output(
            ["git", "archive", "e7495781", "generated/open_perception_kit/python/src"], cwd=ROOT)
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
