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

"""Benchmark diagnostics must be consumed even when video samples arrive."""
import ctypes
from contextlib import redirect_stderr, redirect_stdout
import io
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

import benchmark_inference_region as benchmark
from pipeline_test_utils import load_gstreamer_plugins, write_test_opchain

DELAY = Path(sys.argv[1]).resolve()
INFER = Path(sys.argv[2]).resolve()


class BenchmarkInferenceRegionTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.library = ctypes.CDLL(str(DELAY))
        cls.Gst = load_gstreamer_plugins([INFER])
        from gi.repository import GLib
        cls.GLib = GLib

    def test_warning_is_reported_and_qos_messages_are_drained(self):
        gst = self.Gst
        bus = gst.Bus.new()
        source = gst.ElementFactory.make("identity", "fixture")
        for _ in range(100):
            self.assertTrue(bus.post(gst.Message.new_qos(source, False, 0, 0, 0, 0)))
        warning = self.GLib.Error.new_literal(gst.StreamError.quark(), "fixture warning", gst.StreamError.FAILED)
        self.assertTrue(bus.post(gst.Message.new_warning(source, warning, "warning detail")))
        stdout, stderr = io.StringIO(), io.StringIO()
        with redirect_stdout(stdout), redirect_stderr(stderr):
            benchmark.check_bus(bus, gst)
        self.assertFalse(bus.have_pending())
        self.assertEqual(stdout.getvalue(), "")
        self.assertIn("fixture: fixture warning; warning detail", stderr.getvalue())

    def test_error_with_available_sample_prevents_success_report(self):
        gst = self.Gst
        parse_launch = gst.parse_launch
        pipelines, forwarded = [], []

        def pipeline_with_error(description):
            pipeline = parse_launch(description)
            pipelines.append(pipeline)

            def inject_error(_pad, _info):
                forwarded.append(True)
                error = self.GLib.Error.new_literal(gst.StreamError.quark(), "injected failure", gst.StreamError.FAILED)
                pipeline.post_message(gst.Message.new_error(pipeline, error, "injected detail"))
                return gst.PadProbeReturn.OK  # The sample still reaches appsink.

            pipeline.get_by_name("frames").get_static_pad("sink").add_probe(gst.PadProbeType.BUFFER, inject_error)
            return pipeline

        with tempfile.TemporaryDirectory() as directory:
            opchain = write_test_opchain(directory, "benchmark", {})
            stdout = io.StringIO()
            with patch.object(gst, "parse_launch", side_effect=pipeline_with_error), patch.object(
                    sys, "argv", ["benchmark", str(INFER.parent), str(opchain), "--frames", "1", "--repeats", "1"]), redirect_stdout(stdout):
                with self.assertRaisesRegex(RuntimeError, "injected failure; injected detail"):
                    benchmark.main()
            self.assertEqual(forwarded, [True])
            self.assertEqual(stdout.getvalue(), "")
            self.assertEqual(pipelines[0].get_state(gst.SECOND)[1], gst.State.NULL)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
