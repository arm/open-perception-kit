#!/usr/bin/env python3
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

"""Verify activation and live switching of explicit upstream input connections."""

from __future__ import annotations

from collections.abc import Collection
from concurrent.futures import ThreadPoolExecutor
import ctypes
import gc
import json
from pathlib import Path
import sys
import tempfile
import unittest

from pipeline_test_utils import (
    load_gstreamer_plugins,
    release_pipeline,
    write_test_opchain,
)


TEST_OP_PATH = Path(sys.argv[1]).resolve()
GST_PLUGIN_PATHS = [Path(argument).resolve() for argument in sys.argv[3:]]
PROPERTY_UPDATE_TIMEOUT_SECONDS = 3


class ContentDependencyPipelineTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        # The descriptor references this test-only Op through the OpChain plugin ABI.
        # Loading it explicitly makes the test independent of the process library path.
        cls.test_op_library = ctypes.CDLL(str(TEST_OP_PATH))
        cls.standard_ops_library = ctypes.CDLL(sys.argv[2])
        cls.Gst = load_gstreamer_plugins(GST_PLUGIN_PATHS)

    def setUp(self) -> None:
        self.directory = tempfile.TemporaryDirectory(prefix="opk-content-dependency-")
        self.addCleanup(self.directory.cleanup)

        self.descriptors = self.create_dependency_opchains()
        self.pipeline = None
        self.addCleanup(self.stop_pipeline)
        self.elements = {}

    def create_dependency_opchains(self) -> dict[str, Path]:
        # Pipeline order is upstream to downstream. Both face models can provide the
        # contact model's input, while the unrelated model provides the wrong type.
        capabilities = {
            "unrelated": {"provided-payload-type": "open_perception_kit.metadata.Classifications"},
            "face-a": {"provided-payload-type": "open_perception_kit.metadata.BoxDetections"},
            "face-b": {"provided-payload-type": "open_perception_kit.metadata.BoxDetections"},
            "contact": {
                "required-payload-type": "open_perception_kit.metadata.BoxDetections",
                "required-producer": "face-a/opk-test-qos-delay-Delay-0",
                "provided-payload-type": "open_perception_kit.metadata.CameraContacts",
            },
            "gaze": {"required-payload-type": "open_perception_kit.metadata.CameraContacts",
                     "required-producer": "contact/opk-test-qos-delay-Delay-0"},
        }
        return {
            name: write_test_opchain(self.directory.name, name, attributes)
            for name, attributes in capabilities.items()
        }

    def create_pipeline(
        self,
        initially_active: Collection[str] = (),
        *,
        is_live: bool = True,
        source_name: str | None = None,
    ) -> None:
        inference_chain = " ! ".join(
            f'opkinfer name={name} opchain-path="{descriptor}"'
            f'{"" if name in initially_active else " active=false"}'
            for name, descriptor in self.descriptors.items()
        )
        source_name_property = f" name={source_name}" if source_name else ""
        self.pipeline = self.Gst.parse_launch(
            f"appsrc{source_name_property} "
            f"is-live={'true' if is_live else 'false'} format=time "
            "caps=video/x-raw,format=BGRA,width=16,height=16 ! "
            f"{inference_chain} ! "
            f"fakesink async={'false' if is_live else 'true'} sync=false"
        )
        self.elements = {
            name: self.pipeline.get_by_name(name) for name in self.descriptors
        }

    def start_pipeline(self) -> None:
        self.assertNotEqual(
            self.pipeline.set_state(self.Gst.State.PLAYING),
            self.Gst.StateChangeReturn.FAILURE,
        )
        self.pipeline.get_state(self.Gst.SECOND)

    def stop_pipeline(self) -> None:
        release_pipeline(self.pipeline, self.Gst)
        self.pipeline = None
        gc.collect()

    def test_enabling_model_activates_only_the_connected_upstream_dependencies(self) -> None:
        self.create_pipeline()
        self.start_pipeline()

        # Gaze addresses contact; contact addresses face-a, not every box publisher.
        self.elements["gaze"].set_property("active", True)

        for name in ("gaze", "contact", "face-a"):
            self.assertTrue(self.elements[name].get_property("active"), name)
        self.assertFalse(self.elements["face-b"].get_property("active"))
        self.assertFalse(self.elements["unrelated"].get_property("active"))

    def test_manual_provider_selection_survives_startup_and_reactivation(self) -> None:
        self.create_pipeline(initially_active={"contact", "face-a"},
                             is_live=False, source_name="source")
        contact = self.elements["contact"]
        self.assertTrue(contact.get_property("auto-activate-model-dependencies"))
        contact.set_property("auto-activate-model-dependencies", False)
        self.assertFalse(contact.get_property("auto-activate-model-dependencies"))
        self.start_pipeline()
        self.assertEqual(self.pipeline.get_by_name("source").emit(
            "push-buffer", self.Gst.Buffer.new_allocate(None, 16 * 16 * 4, None)),
            self.Gst.FlowReturn.OK)
        state_change, current_state, _ = self.pipeline.get_state(self.Gst.SECOND)
        self.assertEqual(state_change, self.Gst.StateChangeReturn.SUCCESS)
        self.assertEqual(current_state, self.Gst.State.PLAYING)
        for _ in range(2):
            self.assertTrue(contact.get_property("active"))
            self.assertTrue(self.elements["face-a"].get_property("active"))
            self.assertFalse(self.elements["face-b"].get_property("active"))
            contact.set_property("active", False)
            contact.set_property("active", True)

    def test_model_can_be_activated_before_pipeline_start(self) -> None:
        self.create_pipeline()

        self.elements["contact"].set_property("active", True)

        self.assertTrue(self.elements["contact"].get_property("active"))

    def test_malformed_content_requirement_events_are_ignored(self) -> None:
        self.create_pipeline()
        self.start_pipeline()

        for structure_name in ("not-a-result-requirement", "opk-result-required", "opk-content-required"):
            structure = self.Gst.Structure.new_empty(structure_name)
            event = self.Gst.Event.new_custom(
                self.Gst.EventType.CUSTOM_UPSTREAM, structure
            )
            self.elements["gaze"].get_static_pad("src").send_event(event)

        for element in self.elements.values():
            self.assertFalse(element.get_property("active"))

    def test_initially_active_model_activates_upstream_dependencies(self) -> None:
        # Gaze uses opkinfer's default active=true state; every other model starts
        # disabled so activation can only come from requirements emitted at startup.
        self.create_pipeline(initially_active={"gaze"})
        self.start_pipeline()

        for name in ("gaze", "contact", "face-a"):
            self.assertTrue(self.elements[name].get_property("active"), name)
        self.assertFalse(self.elements["face-b"].get_property("active"))
        self.assertFalse(self.elements["unrelated"].get_property("active"))

    def test_initially_active_model_activates_dependencies_before_preroll(self) -> None:
        self.create_pipeline(
            initially_active={"gaze"}, is_live=False, source_name="source"
        )
        self.assertNotEqual(
            self.pipeline.set_state(self.Gst.State.PAUSED),
            self.Gst.StateChangeReturn.FAILURE,
        )

        source = self.pipeline.get_by_name("source")
        buffer = self.Gst.Buffer.new_allocate(None, 16 * 16 * 4, None)
        self.assertEqual(
            source.emit("push-buffer", buffer), self.Gst.FlowReturn.OK
        )
        state_change, current_state, _ = self.pipeline.get_state(self.Gst.SECOND)
        self.assertEqual(state_change, self.Gst.StateChangeReturn.SUCCESS)
        self.assertEqual(current_state, self.Gst.State.PAUSED)

        for name in ("gaze", "contact", "face-a"):
            self.assertTrue(self.elements[name].get_property("active"), name)
        self.assertFalse(self.elements["face-b"].get_property("active"))
        self.assertFalse(self.elements["unrelated"].get_property("active"))

    def test_active_provider_propagates_its_dependencies(self) -> None:
        self.create_pipeline()
        self.start_pipeline()

        # Activating contact initially enables its face providers. Disable them again
        # to isolate the path where gaze finds contact already active.
        self.elements["contact"].set_property("active", True)
        self.elements["face-a"].set_property("active", False)
        self.elements["face-b"].set_property("active", False)

        self.elements["gaze"].set_property("active", True)

        self.assertTrue(self.elements["face-a"].get_property("active"))
        self.assertFalse(self.elements["face-b"].get_property("active"))

    def test_live_binding_changes_activate_only_the_addressed_compatible_output(self):
        self.create_pipeline()
        self.start_pipeline()
        contact = self.elements["contact"]
        contact.set_property("active", True)
        binding = {"consumerId": "opk-test-qos-delay-Delay-0", "inputId": "input",
                   "payloadType": "open_perception_kit.metadata.BoxDetections",
                   "producerId": "face-b/opk-test-qos-delay-Delay-0"}
        contact.set_property("input-bindings", json.dumps([binding]))
        self.assertTrue(self.elements["face-b"].get_property("active"))
        self.assertEqual(json.loads(contact.get_property("input-bindings")), [binding])
        before = contact.get_property("input-bindings")
        contact.set_property("input-bindings", json.dumps([binding, binding]))
        self.assertEqual(contact.get_property("input-bindings"), before)
        contact.set_property("input-bindings", json.dumps([{**binding, "inputId": "unknown"}]))
        self.assertEqual(contact.get_property("input-bindings"), before)
        binding["producerId"] = "unrelated/opk-test-qos-delay-Delay-0"
        contact.set_property("input-bindings", json.dumps([binding]))
        self.assertFalse(self.elements["unrelated"].get_property("active"))

        self.stop_pipeline()
        self.create_pipeline(is_live=False, source_name="source")
        self.pipeline.set_state(self.Gst.State.PAUSED)
        source = self.pipeline.get_by_name("source")
        source.emit("push-buffer", self.Gst.Buffer.new_allocate(None, 16 * 16 * 4, None))
        state_change, current_state, _ = self.pipeline.get_state(self.Gst.SECOND)
        self.assertEqual(state_change, self.Gst.StateChangeReturn.SUCCESS)
        self.assertEqual(current_state, self.Gst.State.PAUSED)

        contact = self.elements["contact"]
        binding["producerId"] = "face-b/opk-test-qos-delay-Delay-0"
        with ThreadPoolExecutor(max_workers=1) as updates:
            try:
                updates.submit(contact.set_property, "input-bindings", json.dumps([binding])).result(
                    timeout=PROPERTY_UPDATE_TIMEOUT_SECONDS)
                for active in (True, False, True):
                    updates.submit(contact.set_property, "active", active).result(
                        timeout=PROPERTY_UPDATE_TIMEOUT_SECONDS)
                self.assertEqual(json.loads(contact.get_property("input-bindings")), [binding])
                self.assertTrue(self.elements["face-b"].get_property("active"))
                self.assertFalse(self.elements["face-a"].get_property("active"))
                self.pipeline.set_state(self.Gst.State.PLAYING)
                self.assertEqual(self.pipeline.get_state(self.Gst.SECOND)[1], self.Gst.State.PLAYING)
            finally:
                # Release preroll before joining a property update if the regression blocks it.
                self.pipeline.set_state(self.Gst.State.READY)

    def test_duplicate_producer_addresses_report_an_error(self):
        self.create_pipeline()
        for name in ("face-a", "face-b"):
            self.elements[name].set_property("infer-id", "duplicate")
        self.pipeline.set_state(self.Gst.State.PAUSED)
        message = self.pipeline.get_bus().timed_pop_filtered(self.Gst.SECOND, self.Gst.MessageType.ERROR)
        self.assertIsNotNone(message)
        self.assertIn("Producer instance IDs must be unique", str(message.parse_error()))

    def test_opchain_errors_include_the_cause(self) -> None:
        for op, cause in [
            ("Unsupported", "Cannot create op [Unsupported]"),
            ("GenericPostprocess", "ImageNetClassificationParser: input tensor is null"),
        ]:
            with self.subTest(op=op):
                descriptor = self.descriptors["face-a"]
                chain = json.loads(descriptor.read_text())
                chain["ops"] = [{"id": f"opk-std-ops/postprocess/{op}", "attributes": {
                    "parser": "ImageNetClassificationParser"}}]
                descriptor.write_text(json.dumps(chain))
                self.descriptors = {"face-a": descriptor}
                self.create_pipeline(initially_active={"face-a"}, source_name="source")
                try:
                    self.pipeline.set_state(self.Gst.State.PLAYING)
                    self.pipeline.get_by_name("source").emit(
                        "push-buffer", self.Gst.Buffer.new_allocate(None, 16 * 16 * 4, None))
                    message = self.pipeline.get_bus().timed_pop_filtered(
                        5 * self.Gst.SECOND, self.Gst.MessageType.ERROR | self.Gst.MessageType.EOS)
                    self.assertIsNotNone(message)
                    self.assertEqual(message.type, self.Gst.MessageType.ERROR)
                    self.assertEqual(message.src.get_name(), "face-a")
                    error, debug = message.parse_error()
                    self.assertIn(cause, error.message)
                    self.assertNotRegex(error.message, r"\x1b|\\x1b")
                    self.assertIn(str(descriptor), debug)
                finally:
                    self.stop_pipeline()


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
