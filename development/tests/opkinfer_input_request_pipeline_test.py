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

"""Native input-action identity and notification regressions using real video buffers."""
import json
import sys
import unittest

from inference_region_pipeline_test import InferenceRegionPipelineTest, PIXELS, ROI
from pipeline_test_utils import release_pipeline


class InputRequestPipelineTest(InferenceRegionPipelineTest):
    def test_nested_action_identity_matches_frame_metadata(self):
        pipeline = self.Gst.parse_launch(
            'appsrc name=source is-live=true format=time '
            'caps=video/x-raw,format=BGRA,width=65,height=47,framerate=30/1 ! '
            'bin.( name=outer bin.( name="inner/bin" '
            f'opkinfer name=infer infer-id=result-stage active=false opchain-path="{self.descriptor}" ) ) ! '
            'opkcomm name=comm method=none ! appsink name=frames sync=false async=false wait-on-eos=false')
        self.addCleanup(release_pipeline, pipeline, self.Gst)
        infer = pipeline.get_by_name("infer")
        snapshot = self.input_request(infer)
        self.assertEqual(snapshot.get_value("status"), "snapshot")
        self.assertNotEqual(pipeline.set_state(self.Gst.State.PLAYING), self.Gst.StateChangeReturn.FAILURE)
        self.assertEqual(pipeline.get_state(5 * self.Gst.SECOND)[1], self.Gst.State.PLAYING)
        producer = "outer/inner%2Fbin/infer"
        region = self.region(self.push(pipeline), producer)
        self.assertEqual(snapshot.get_value("producer-id").encode(), region.layer.producer.instanceId)
        self.assertEqual(snapshot.get_value("infer-id"), "result-stage")
        accepted = self.input_request(infer, ROI)
        self.assertEqual(accepted.get_value("status"), "accepted")
        region = self.region(self.push(pipeline), producer)
        self.assertTrue(region.explicitlyConfigured)
        self.assertEqual(accepted.get_value("producer-id").encode(), region.layer.producer.instanceId)

    def test_live_notification_reads_committed_canonical_value(self):
        pipeline = self.pipeline(active=False)
        self.push(pipeline)
        infer = pipeline.get_by_name("infer")
        values = []
        handler = infer.connect("notify::roi", lambda element, _: values.append(element.get_property("roi")))
        self.addCleanup(infer.disconnect, handler)
        for value, count in ((ROI, 1), (ROI, 1),
                             (json.dumps({**json.loads(ROI), "units": "normalized"}), 1),
                             (PIXELS, 2), ("null", 3), ("null", 3)):
            response = self.input_request(infer, value, (65, 47))
            self.assertEqual(response.get_value("status"), "accepted")
            self.assertEqual(len(values), count)
            self.assertEqual(values[-1], response.get_value("value-json"))
        self.input_request(infer)
        rejected = self.input_request(infer, ROI, (64, 47))
        self.assertEqual(rejected.get_value("status"), "rejected")
        self.assertEqual(len(values), 3)


if __name__ == "__main__":
    # Reuse the native pipeline fixture without rerunning its inherited regression suite.
    unittest.main(argv=[sys.argv[0]], defaultTest=[
        "InputRequestPipelineTest.test_nested_action_identity_matches_frame_metadata",
        "InputRequestPipelineTest.test_live_notification_reads_committed_canonical_value",
    ])
