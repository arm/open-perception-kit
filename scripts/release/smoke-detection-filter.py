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

"""Exercise the packaged tracker and Python callback without downloading a model."""

import base64
import json
from pathlib import Path
import subprocess
import tempfile

from open_perception_kit.fb.open_perception_kit.metadata.BoundingBox import BoundingBoxT
from open_perception_kit.fb.open_perception_kit.metadata.BoxDetection import BoxDetectionT
from open_perception_kit.fb.open_perception_kit.metadata.BoxDetections import BoxDetectionsT
from open_perception_kit.fb.open_perception_kit.metadata.FilteredDetections import FilteredDetectionsT
from open_perception_kit.fb.open_perception_kit.metadata.ImageSpace import ImageSpaceT
from open_perception_kit.fb.open_perception_kit.metadata.LayerInfo import LayerInfoT
from open_perception_kit.fb.open_perception_kit.metadata.ObjectMeta import ObjectMetaT
from open_perception_kit.packet import decode

OBJECT_ID = 7
FRAME_SIZE = 64
BOX_PRODUCER = "infer/seed"


def process(env, tensors, context):
    """Publish one box through the packaged PythonScript Op."""
    space = ImageSpaceT(frameId=1, width=FRAME_SIZE, height=FRAME_SIZE,
                        extentWidth=FRAME_SIZE, extentHeight=FRAME_SIZE)
    detection = BoxDetectionT(object=ObjectMetaT(id=OBJECT_ID), confidence=0.9,
                              box=BoundingBoxT(width=10, height=10, space=space))
    env.add(BoxDetectionsT(layer=LayerInfoT(producer=context.producer_info), detections=[detection]))


def main():
    with tempfile.TemporaryDirectory() as temporary:
        directory = Path(temporary)
        chain = directory / "opchain.json"
        chain.write_text(json.dumps({
            "version": "3.0.0", "name": "Filter smoke", "description": "Emit one known detection",
            "ops": [{"id": "opk-python-ops/postprocess/PythonScript", "instanceId": "seed",
                     "attributes": {"script": str(Path(__file__).resolve())}}],
        }))
        output = directory / "frames.ndjson"
        subprocess.run([
            "gst-launch-1.0", "-q", "videotestsrc", "num-buffers=1", "!",
            f"video/x-raw,format=BGRA,width={FRAME_SIZE},height={FRAME_SIZE}", "!",
            "opkinfer", "name=infer", "active=true", f"opchain-path={chain}", "!",
            "opktracker", f'input-producers=["{BOX_PRODUCER}"]',
            "filter-script=/work/config/filters/select_faces.py", 'filter-params={"limit":0}', "!",
            "opkcomm", "method=file", f"file-name={output}", "!", "fakesink",
        ], check=True, timeout=60)
        packet = decode(base64.b64decode(json.loads(output.read_text())["frame_results_packet_b64"]))
        exclusions = [(entry.sourceProducer, list(entry.filteredObjectIds))
                      for entry in packet.for_each(FilteredDetectionsT)]
        if exclusions != [(BOX_PRODUCER.encode(), [OBJECT_ID])]:
            raise RuntimeError(f"Expected the tracker to exclude the seeded box, got {exclusions}")


if __name__ == "__main__":
    main()
