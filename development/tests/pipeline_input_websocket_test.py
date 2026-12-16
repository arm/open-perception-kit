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

"""Real control sockets, current inventory targeting, native ROI action and bounded delivery."""
from contextlib import ExitStack
import ctypes
import json
import os
from pathlib import Path
import socket
import struct
import sys
import tempfile
import threading
from time import monotonic
import unittest

import gi

from opksink_configured_ports_test import PORT_PROPERTIES, reserve_ports
from opksink_websocket_json_test import connect_websocket, wait_for
from pipeline_test_utils import load_gstreamer_plugins, release_pipeline

ROI = {"x": .25, "y": .25, "width": .5, "height": .5}
PIXELS = {"x": 16, "y": 12, "width": 32, "height": 24, "units": "pixels"}
MISSING = object()


class PipelineInputWebSocketTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        gi.require_version("Soup", "3.0")
        from gi.repository import GLib, Soup
        cls.GLib = GLib
        cls.Soup = Soup
        cls.gst = load_gstreamer_plugins([Path(sys.argv[1]), Path(sys.argv[2])])
        cls.backend = ctypes.CDLL(sys.argv[3])

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory(prefix="opk-input-ws-")
        self.addCleanup(self.directory.cleanup)
        root = Path(self.directory.name)
        folder = root / "config" / "models" / "fixture"
        folder.mkdir(parents=True)
        # Existing artifact-free test backend ignores these bytes; the catalog checks existence.
        (folder / "unused").write_bytes(b"test")
        (folder / "model.json").write_text(json.dumps({
            "version": "2.0.0", "name": "test-image", "modelFile": "unused", "dynamicOutput": True,
            "inputTensors": [{"shape": [1, 8, 8, 3], "dataKind": "ImageRgbHwc"}]}))
        self.descriptor = folder / "opchain.json"
        self.descriptor.write_text(json.dumps({
            "version": "3.0.0", "name": "input-test", "description": "Artifact-free input test",
            "ops": [
                {"id": "opk-std-ops/controller/InferenceController", "attributes": {}},
                {"id": "opk-std-ops/image-preprocess/GenericImagePreprocess", "attributes": {}},
                {"id": "opk-test-qos-delay/inference/Inference", "attributes": {"modelDescriptor": "model.json"}},
                {"id": "opk-std-ops/postprocess/GenericPostprocess", "attributes": {"parser": "DummyParser"}}]}))
        original_root = os.environ.get("OPK_PROJECT_ROOT")
        os.environ["OPK_PROJECT_ROOT"] = str(root)
        self.addCleanup(lambda: os.environ.pop("OPK_PROJECT_ROOT", None) if original_root is None
                        else os.environ.__setitem__("OPK_PROJECT_ROOT", original_root))
        self.session = self.Soup.Session()
        self.addCleanup(self.session.abort)
        self.sequence = 0

    def start(self, nested=False, playing=True, large_inventory=False):
        if large_inventory:
            descriptor = json.loads(self.descriptor.read_text())
            descriptor["ops"][2]["attributes"]["modelDescriptor"] = str(self.descriptor.parent / "model.json")
            for index in range(512):
                folder = self.descriptor.parent.parent / f"inventory-{index}"
                folder.mkdir()
                descriptor.update(version="3.0.1", name=f"inventory-{index}-" + "x" * 2048)
                (folder / "opchain.json").write_text(json.dumps(descriptor))
        stage = f'opkinfer name=infer active=false opchain-path="{self.descriptor}"'
        if nested:
            stage = (f'bin.( name=left opkinfer name=shared active=false opchain-path="{self.descriptor}" ) ! '
                     f'bin.( name=right opkinfer name=shared active=false opchain-path="{self.descriptor}" )')
        self.pipeline = self.gst.parse_launch(
            'videotestsrc is-live=true ! video/x-raw,format=BGRA,width=64,height=48,framerate=10/1 ! '
            + stage + ' ! opksink name=sink')
        self.addCleanup(release_pipeline, self.pipeline, self.gst)
        self.sink = self.pipeline.get_by_name("sink")
        with ExitStack() as reservations:
            ports, _ = reserve_ports(reservations, len(PORT_PROPERTIES))
            for name, port in zip(PORT_PROPERTIES, ports):
                self.sink.set_property(name, port)
        if not nested:
            self.pipeline.get_by_name("infer").set_property("roi", json.dumps(ROI))
        state = self.gst.State.PLAYING if playing else self.gst.State.READY
        self.assertNotEqual(self.pipeline.set_state(state), self.gst.StateChangeReturn.FAILURE)
        self.assertEqual(self.pipeline.get_state(5 * self.gst.SECOND)[1], state)
        self.client, self.messages = self.connect()
        wait_for(lambda: self.reports(self.messages), "initial input capabilities")
        if large_inventory:
            self.client.send_text('{"type":"refresh_available_opchains"}')
            wait_for(lambda: len(self.reports(self.messages)[-1]["model_editor"]["availableOpChains"]) == 513,
                     "large inventory delivered", timeout=20)
        if playing:
            wait_for(lambda: all(row["inputPorts"][0]["source"]["available"]
                                 for row in self.reports(self.messages)[-1]["models"]), "source caps")

    def connect(self):
        client = connect_websocket(self.session, self.sink.get_property("ctrl-port"))
        # Soup's default receive ceiling is below the large-inventory regression payload.
        client.set_max_incoming_payload_size(4 * 1024 * 1024)
        messages = []
        client.connect("message", lambda _socket, _kind, data: messages.append(json.loads(data.get_data())))
        return client, messages

    @staticmethod
    def reports(messages):
        return [message for message in messages if "pipeline_state" in message]

    def request(self, value=MISSING, path=None, configuration=None):
        self.sequence += 1
        return {"type": "pipeline_input", "version": "1.0.0", "requestId": f"r-{self.sequence}",
                "operation": "get" if value is MISSING else "set",
                "configurationId": self.reports(self.messages)[-1]["model_editor"]["configurationId"]
                if configuration is None else configuration,
                "target": {"elementPath": path or ["infer"], "port": "roi"},
                **({} if value is MISSING else {"value": value})}

    def exchange(self, request, client=None, messages=None):
        client = client or self.client
        messages = self.messages if messages is None else messages
        client.send_text(json.dumps(request))
        wait_for(lambda: any(m.get("requestId") == request["requestId"] for m in messages), "input result")
        result = next(m for m in messages if m.get("requestId") == request["requestId"])
        self.assertEqual(result["type"], "pipeline_input_result")
        for field in ("requestId", "operation", "target", "configurationId", "version"):
            self.assertEqual(result[field], request[field])
        return result

    def idle(self, messages=None):
        messages = self.messages if messages is None else messages
        wait_for(lambda: self.reports(messages) and self.reports(messages)[-1]["control"]["pendingCommands"] == 0
                 and not self.reports(messages)[-1]["pipeline_state"]["busy"], "control queue drained")

    def command_reply(self, command, client=None, messages=None):
        client = client or self.client
        messages = self.messages if messages is None else messages
        before = len(messages)
        client.send_text(json.dumps(command))
        wait_for(lambda: any(m.get("type") == command["type"] for m in messages[before:]), "typed command result")
        return next(m for m in messages[before:] if m.get("type") == command["type"])

    def block_worker(self, callback=None, command=None, signal="notify::active"):
        entered, release = threading.Event(), threading.Event()
        infer = self.pipeline.get_by_name("infer")

        def gate(_owner, _spec):
            self.GLib.idle_add(entered.set)
            assert release.wait(10), "worker test gate timed out"
            if callback:
                callback()

        handler = infer.connect(signal, gate)
        self.addCleanup(infer.disconnect, handler)
        self.addCleanup(release.set)
        self.client.send_text(json.dumps(command or {"type": "model_toggle", "name": "infer"}))
        wait_for(entered.is_set, "worker entered property callback")
        return release

    def test_native_roundtrip_origin_only_guards_and_ready_startup(self):
        self.start(playing=False)
        observer, observed = self.connect()
        infer = self.pipeline.get_by_name("infer")
        initial = self.exchange(self.request())
        self.assertEqual(initial["value"], ROI)
        self.assertEqual(initial["source"], {"available": False})
        rejected = self.exchange(self.request(ROI))
        self.assertEqual(rejected["error"]["code"], "source-unavailable")
        self.client.send_text('{"type":"change_pipeline_state","state":"PLAYING"}')
        wait_for(lambda: any(m.get("models") and m["models"][0]["inputPorts"][0].get("source", {}).get("available")
                             for m in self.messages), "video after rejected READY input")
        for value in (ROI, PIXELS, None):
            request = self.request(value)
            request["expectedSource"] = {"width": 64, "height": 48}
            result = self.exchange(request)
            self.assertEqual(result["status"], "accepted")
            self.assertEqual(result["value"], value)
            self.assertEqual(result["source"], {"available": True, "width": 64, "height": 48})
            self.assertEqual(result["outputIdentity"], {"producerId": "infer/@region", "inferId": "infer"})
            self.assertEqual(json.loads(infer.get_property("roi")), value)
            wait_for(lambda: self.reports(observed) and self.reports(observed)[-1]["models"][0]["inputPorts"][0]["value"] == value,
                     "other client authoritative capability snapshot")
            self.assertFalse(any(m.get("type") == "pipeline_input_result" for m in observed))
        stale = self.request(PIXELS)
        stale["expectedSource"] = {"width": 65, "height": 48}
        self.assertEqual(self.exchange(stale)["error"]["code"], "source-mismatch")
        self.assertIsNone(json.loads(infer.get_property("roi")))
        self.assertEqual(self.exchange(self.request(path=["missing"]))["error"]["code"], "target-unavailable")
        self.assertIsNone(self.pipeline.get_bus().pop_filtered(self.gst.MessageType.ERROR))
        observer.close(1000, "done")

    def test_raw_validation_before_dispatch_and_socket_survival(self):
        self.start()
        valid = json.dumps(self.request())
        malformed = [
            ("{", "invalid-json"), ("[]", "unsupported-type"),
            (valid.replace('"version": "1.0.0"', '"version": "2.0.0"'), "unsupported-version"),
            (valid.replace('"port": "roi"', '"port": "active"'), "unsupported-port"),
            (valid.replace('"operation": "get"', '"operation": "set"'), "missing-value"),
            (valid[:-1] + ',"unknown":1}', "invalid-request"),
            (valid.replace('"port": "roi"', '"port": "roi", "other":1'), "invalid-request"),
            ('{"type":"pipeline_input","type":"model_toggle","name":"infer"}', "duplicate-key"),
            (valid.replace('"port": "roi"', '"port":"roi","port":"roi"'), "duplicate-key"),
            (valid[:-1] + ',"value":{"x":0,"x":1}}', "duplicate-key"),
            (valid + " " * 8192, "request-too-large"),
            ('{"type":"pipeline_input","value":' + '[' * 40 + '0' + ']' * 40 + '}', "nesting-too-deep")]
        infer = self.pipeline.get_by_name("infer")
        for text, code in malformed:
            before = len(self.messages)
            self.client.send_text(text)
            wait_for(lambda: any(m.get("type") ==
                     "control_error" for m in self.messages[before:]), "bounded parse error")
            error = next(m for m in self.messages[before:] if m.get("type") == "control_error")
            self.assertEqual(error["code"], code)
            self.assertLess(len(error["error"]), 256)
            self.assertNotIn("requestId", error)
            self.assertEqual(self.exchange(self.request())["value"], ROI)
        self.assertFalse(infer.get_property("active"), "Duplicate type must not dispatch the last type")

    def test_nested_noneditable_same_names_route_only_exact_record(self):
        self.start(nested=True)
        rows = self.reports(self.messages)[-1]["models"]
        self.assertEqual(self.reports(self.messages)[-1]["model_editor"]["modelGroups"], [])
        self.assertEqual({tuple(row["inputPorts"][0]["target"]["elementPath"]) for row in rows},
                         {("left", "shared"), ("right", "shared")})
        self.assertTrue(all(row["inputPorts"][0]["supported"] for row in rows))
        self.assertEqual({row["element_name"] for row in rows}, {"left/shared", "right/shared"})
        result = self.exchange(self.request(ROI, ["right", "shared"]))
        self.assertEqual(result["status"], "accepted")
        self.assertEqual(result["outputIdentity"]["producerId"], "right/shared/@region")
        self.assertIsNone(json.loads(self.pipeline.get_by_name("left").get_by_name("shared").get_property("roi")))
        self.assertEqual(json.loads(self.pipeline.get_by_name("right").get_by_name("shared").get_property("roi")), ROI)
        self.assertEqual(self.exchange(self.request(path=["shared"]))["error"]["code"], "target-unavailable")
        self.assertEqual(self.exchange(self.request(path=[self.pipeline.get_name(), "right", "shared"]))[
                         "error"]["code"], "target-unavailable")
        other, others = self.connect()
        left = self.request(None, ["left", "shared"])
        right = self.request(None, ["right", "shared"])
        other.send_text(json.dumps(left))
        self.client.send_text(json.dumps(right))
        wait_for(lambda: any(m.get("requestId") == left["requestId"] for m in others)
                 and any(m.get("requestId") == right["requestId"] for m in self.messages), "concurrent distinct targets")
        self.assertFalse(any(m.get("requestId") == left["requestId"] for m in self.messages))
        self.assertFalse(any(m.get("requestId") == right["requestId"] for m in others))

    def test_malformed_edit_session_has_typed_error_and_socket_survives(self):
        self.start(playing=False)
        for active in (MISSING, "false", None, 0, [], {}):
            with self.subTest(active=active):
                command = {"type": "model_edit_session"}
                if active is not MISSING:
                    command["active"] = active
                reply = self.command_reply(command)
                self.assertFalse(reply["active"])
                self.assertEqual(reply["code"], "invalid-request")
                self.assertTrue(reply["error"])
                self.assertEqual(self.exchange(self.request())["status"], "snapshot")
        self.assertTrue(self.command_reply({"type": "model_edit_session", "active": True})["active"])
        self.assertEqual(self.command_reply({"type": "model_edit_session", "active": None})[
                         "code"], "invalid-request")
        self.assertEqual(self.exchange(self.request())["error"]["code"], "editing",
                         "Malformed release must not clear ownership")

    def test_queued_acquire_release_cycles_preserve_same_socket_order(self):
        self.start(playing=False)
        release = self.block_worker()
        requests = []
        before = len(self.messages)
        for _ in range(3):
            self.client.send_text('{"type":"model_edit_session","active":true}')
            owned = self.request()
            self.client.send_text(json.dumps(owned))
            self.client.send_text('{"type":"model_edit_session","active":false}')
            unowned = self.request()
            self.client.send_text(json.dumps(unowned))
            requests.extend(((owned, "rejected"), (unowned, "snapshot")))
        wait_for(lambda: self.reports(self.messages)[-1]["control"]["pendingCommands"] == 13,
                 "all ordered acquisitions, releases and inputs admitted")
        release.set()
        wait_for(lambda: all(any(m.get("requestId") == r["requestId"] for m in self.messages)
                             for r, _ in requests), "ordered cycle results")
        for request, status in requests:
            result = next(m for m in self.messages if m.get("requestId") == request["requestId"])
            self.assertEqual(result["status"], status)
            if status == "rejected":
                self.assertEqual(result["error"]["code"], "editing")
        grants = [m for m in self.messages[before:] if m.get("type") == "model_edit_session"]
        self.assertEqual(len(grants), 3)
        self.assertTrue(all(m["active"] for m in grants))
        self.idle()
        self.assertFalse(self.reports(self.messages)[-1]["model_editor"]["editing"])

    def test_replacement_rechecks_queued_revision_without_replaying_roi(self):
        self.start(playing=False)
        self.client.send_text('{"type":"refresh_available_opchains"}')
        wait_for(lambda: self.reports(self.messages)[-1]["model_editor"]["availableOpChains"], "fixture catalog")
        editor = self.reports(self.messages)[-1]["model_editor"]
        self.client.send_text('{"type":"model_edit_session","active":true}')
        wait_for(lambda: any(m.get("type") ==
                 "model_edit_session" and m["active"] for m in self.messages), "replacement ownership")
        entered, release = threading.Event(), threading.Event()
        self.addCleanup(release.set)
        infer = self.pipeline.get_by_name("infer")

        def replacement(_owner, _spec):
            self.GLib.idle_add(entered.set)
            assert release.wait(10)

        handler = infer.connect("notify::opchain-path", replacement)
        self.addCleanup(infer.disconnect, handler)
        self.client.send_text(json.dumps({"type": "model_edit", "action": "replace", "name": "infer",
                                          "path": str(self.descriptor), "modelGroup": editor["modelGroups"][0]["id"],
                                          "configurationId": editor["configurationId"]}))
        wait_for(entered.is_set, "replacement in flight")
        stale = self.request(None)
        self.client.send_text('{"type":"model_edit_session","active":false}')
        self.client.send_text(json.dumps(stale))
        release.set()
        wait_for(lambda: any(m.get("requestId") == stale["requestId"]
                 for m in self.messages), "stale replacement input")
        result = next(m for m in self.messages if m.get("requestId") == stale["requestId"])
        self.assertEqual(result["error"]["code"], "stale-configuration")
        wait_for(lambda: self.reports(self.messages)[-1]["model_editor"]
                 ["configurationId"] > editor["configurationId"], "replacement published")
        self.assertEqual(self.exchange(self.request())["value"], ROI)

    def test_per_client_and_global_admission_exception_accounting(self):
        self.start()
        other, others = self.connect()
        release = self.block_worker()
        requests = [self.request(None) for _ in range(8)]
        for request in requests:
            self.client.send_text(json.dumps(request))
        self.assertEqual(self.exchange(self.request(None))["error"]["code"], "busy")
        # The running legacy command plus 8 inputs and 55 other legacy jobs fill the global cap.
        for _ in range(55):
            other.send_text('{"type":"change_pipeline_state","state":"INVALID"}')
        wait_for(lambda: self.reports(others) and self.reports(others)[-1]["control"]["pendingCommands"] == 64,
                 "global admission cap includes legacy jobs")
        self.assertEqual(self.exchange(self.request(None), other, others)["error"]["code"], "busy")
        other.send_text('{"type":"model_toggle","name":"infer"}')
        wait_for(lambda: any(m.get("type") == "control_error" and m.get(
            "code") == "busy" for m in others), "legacy overflow rejection")
        for command in ({"type": "list_detection_filters"}, {"type": "describe_filter_parameters"},
                        {"type": "set_detection_filter"}, {"type": "model_edit_session", "active": True}):
            reply = self.command_reply(command, other, others)
            self.assertEqual(reply["code"], "busy")
            self.assertTrue(reply["error"])
            if command["type"] == "model_edit_session":
                self.assertFalse(reply["active"])
        release.set()
        wait_for(lambda: all(any(m.get("requestId") == r["requestId"]
                 for m in self.messages) for r in requests), "accepted queued inputs")
        self.idle()
        self.assertEqual(self.exchange(self.request())["value"], None)
        self.assertTrue(self.pipeline.get_by_name("infer").get_property("active"))
        self.assertEqual(self.reports(self.messages)[-1]["control"]["enqueueFailures"], 0)

    def test_disconnect_discards_queued_inputs_and_restart_isolates_generations(self):
        self.start()
        release = self.block_worker()
        departing, departed = self.connect()
        for _ in range(8):
            departing.send_text(json.dumps(self.request(None)))
        departing.send_text('{"type":"model_edit_session","active":true}')
        departing.send_text('{"type":"model_edit_session","active":false}')
        wait_for(lambda: self.reports(self.messages)[-1]["control"]
                 ["pendingCommands"] == 11, "queued disconnected inputs and release barrier")
        departing.close(1000, "discard pending requests")
        wait_for(lambda: self.reports(self.messages)[-1]["control"]["connectedClients"] == 1,
                 "server observed disconnect")
        release.set()
        self.idle()
        self.assertEqual(self.exchange(self.request())["value"], ROI)
        # Stop/restart from the existing worker callback while old input jobs are queued.
        restarted = threading.Event()

        def restart():
            self.pipeline.set_state(self.gst.State.NULL)
            self.pipeline.set_state(self.gst.State.READY)
            self.GLib.idle_add(restarted.set)

        release = self.block_worker(restart)
        for _ in range(8):
            self.client.send_text(json.dumps(self.request(None)))
        self.client.send_text('{"type":"model_edit_session","active":true}')
        self.client.send_text('{"type":"model_edit_session","active":false}')
        wait_for(lambda: self.reports(self.messages)[-1]["control"]["pendingCommands"] == 11, "old generation jobs")
        release.set()
        wait_for(restarted.is_set, "worker stop/restart", timeout=8)
        self.client, self.messages = self.connect()
        wait_for(lambda: self.reports(self.messages), "fresh generation snapshot")
        self.assertEqual(self.exchange(self.request())["value"], ROI)
        self.idle()

    def test_edit_ownership_and_execution_time_revision_after_removal(self):
        self.start(playing=False)
        other, others = self.connect()
        self.client.send_text('{"type":"model_edit_session","active":true}')
        wait_for(lambda: any(m.get("type") ==
                 "model_edit_session" and m["active"] for m in self.messages), "edit ownership")
        for client, messages in ((self.client, self.messages), (other, others)):
            self.assertEqual(self.exchange(self.request(None), client, messages)["error"]["code"], "editing")
        entered, release = threading.Event(), threading.Event()
        self.addCleanup(release.set)
        infer = self.pipeline.get_by_name("infer")

        def removal(_pipeline, element):
            if element == infer:
                self.GLib.idle_add(entered.set)
                assert release.wait(10)

        self.pipeline.connect("element-removed", removal)
        editor = self.reports(self.messages)[-1]["model_editor"]
        stale = self.request(None)
        self.client.send_text(json.dumps({"type": "model_edit", "action": "remove", "name": "infer",
                                          "modelGroup": editor["modelGroups"][0]["id"], "configurationId": editor["configurationId"]}))
        wait_for(entered.is_set, "removal in flight")
        self.client.send_text('{"type":"model_edit_session","active":false}')
        self.client.send_text(json.dumps(stale))
        release.set()
        wait_for(lambda: any(m.get("requestId") == stale["requestId"]
                 for m in self.messages), "stale queued target rejected")
        result = next(m for m in self.messages if m.get("requestId") == stale["requestId"])
        self.assertEqual(result["error"]["code"], "stale-configuration")
        wait_for(lambda: self.reports(self.messages)[-1]["model_editor"]
                 ["configurationId"] > editor["configurationId"], "published revision")
        self.assertEqual(self.exchange(self.request())["error"]["code"], "target-unavailable")
        self.assertIsNone(self.pipeline.get_by_name("infer"))

    def test_owner_can_release_while_mutation_queue_is_full(self):
        self.start(playing=False)
        self.client.send_text('{"type":"refresh_available_opchains"}')
        wait_for(lambda: self.reports(self.messages)[-1]["model_editor"]["availableOpChains"], "fixture catalog")
        other, others = self.connect()
        self.assertTrue(self.command_reply({"type": "model_edit_session", "active": True})["active"])
        editor = self.reports(self.messages)[-1]["model_editor"]
        release = self.block_worker(command={
            "type": "model_edit", "action": "replace", "name": "infer", "path": str(self.descriptor),
            "modelGroup": editor["modelGroups"][0]["id"], "configurationId": editor["configurationId"],
        }, signal="notify::opchain-path")
        # A second valid replacement must execute before the later release, too.
        self.client.send_text(json.dumps({
            "type": "model_edit", "action": "replace", "name": "infer", "path": str(self.descriptor),
            "modelGroup": editor["modelGroups"][0]["id"], "configurationId": editor["configurationId"] + 1,
        }))
        wait_for(lambda: self.reports(self.messages)[-1]["control"]["pendingCommands"] == 2,
                 "replacement admitted behind running mutation")
        for _ in range(62):
            other.send_text('{"type":"change_pipeline_state","state":"INVALID"}')
        wait_for(lambda: self.reports(others) and self.reports(others)[-1]["control"]["pendingCommands"] == 64,
                 "full queue during graph edit")
        self.assertEqual(self.command_reply({"type": "model_edit_session",
                         "active": True}, other, others)["code"], "busy")
        # A non-owner cannot release someone else's session, even when the queue is full.
        other.send_text('{"type":"model_edit_session","active":false}')
        barrier = self.request()
        self.assertEqual(self.exchange(barrier, other, others)["error"]["code"], "busy")
        self.assertTrue(self.reports(others)[-1]["model_editor"]["editing"])
        self.client.send_text('{"type":"model_edit_session","active":false}')
        wait_for(lambda: self.reports(others)[-1]["control"]["pendingCommands"] == 66,
                 "both releases admitted beyond ordinary queue budget")
        self.assertTrue(self.reports(others)[-1]["model_editor"]["editing"],
                        "Release must not overtake either admitted replacement")
        # Rejected ordinary commands must not split coalesced releases into more queue jobs.
        before = len(self.messages)
        for _ in range(128):
            self.client.send_text('{"type":"model_edit_session","active":true}')
            self.client.send_text('{"type":"model_edit_session","active":false}')
        self.assertEqual(self.exchange(self.request())["error"]["code"], "busy")
        self.assertEqual(sum(m.get("type") == "model_edit_session" and m.get("code") == "busy"
                             for m in self.messages[before:]), 128)
        self.assertEqual(self.reports(self.messages)[-1]["control"]["pendingCommands"], 66)
        self.assertTrue(self.reports(self.messages)[-1]["model_editor"]["editing"])
        before_drain = len(others)
        release.set()
        self.idle(others)
        self.assertTrue(any(report["control"]["pendingCommands"] == 1 and report["model_editor"]["editing"]
                            for report in self.reports(others[before_drain:])),
                        "Executed non-owner release must leave ownership for the final owner release")
        self.assertFalse(self.reports(others)[-1]["model_editor"]["editing"])
        self.assertEqual(self.reports(others)[-1]["model_editor"]["configurationId"],
                         editor["configurationId"] + 2)
        self.assertTrue(self.command_reply({"type": "model_edit_session", "active": True}, other, others)["active"])

    def test_typed_failures_and_owner_release_under_state_lock_contention(self):
        self.start(playing=False)
        self.assertTrue(self.command_reply({"type": "model_edit_session", "active": True})["active"])
        other, others = self.connect()
        entered, release = threading.Event(), threading.Event()

        def hold_state_lock():
            self.pipeline.state_lock.lock()
            try:
                entered.set()
                release.wait(10)
            finally:
                self.pipeline.state_lock.unlock()

        thread = threading.Thread(target=hold_state_lock)
        thread.start()
        self.addCleanup(thread.join, 12)
        self.addCleanup(release.set)
        wait_for(entered.is_set, "state lock held by another thread")
        for command in ({"type": "list_detection_filters"}, {"type": "describe_filter_parameters"},
                        {"type": "set_detection_filter"}, {"type": "model_edit_session", "active": True}):
            reply = self.command_reply(command)
            self.assertEqual(reply["code"], "pipeline-busy")
            self.assertTrue(reply["error"])
            if command["type"] == "model_edit_session":
                self.assertFalse(reply["active"])
        self.client.send_text('{"type":"model_edit_session","active":false}')
        wait_for(lambda: not self.reports(self.messages)
                 [-1]["model_editor"]["editing"], "owner release bypasses state lock")
        release.set()
        thread.join(2)
        self.assertFalse(thread.is_alive())
        self.assertTrue(self.command_reply({"type": "model_edit_session", "active": True})["active"])
        # Also exercise a non-owner release with no pending work, after contention ends.
        other.send_text('{"type":"model_edit_session","active":false}')
        self.assertEqual(self.exchange(self.request(), other, others)["error"]["code"], "editing")

    def test_large_initial_inventory_reaches_fast_client_intact(self):
        self.start(playing=False, large_inventory=True)
        other, others = self.connect()
        wait_for(lambda: self.reports(others), "large first report to a new connection")
        report = self.reports(others)[-1]
        self.assertGreater(len(json.dumps(report)), 1024 * 1024)
        self.assertEqual(len(report["model_editor"]["availableOpChains"]), 513)
        self.assertEqual(report["models"][0]["name"], "input-test")
        self.assertEqual(report["control"]["backpressureCloses"], 0)
        self.assertEqual(self.exchange(self.request(), other, others)["status"], "snapshot")

    def test_slow_reader_is_closed_without_blocking_other_clients_or_stop(self):
        self.start(large_inventory=True)
        slow = socket.socket()
        self.addCleanup(slow.close)
        slow.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1024)
        slow.settimeout(3)
        slow.connect(("127.0.0.1", self.sink.get_property("ctrl-port")))
        slow.sendall(b"GET / HTTP/1.1\r\nHost: localhost\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                     b"Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n")
        handshake = b""
        while b"\r\n\r\n" not in handshake:
            handshake += slow.recv(4096)
        self.assertIn(b"101 Switching Protocols", handshake)
        payload = json.dumps(self.request(path=["x" * 128] * 16)).encode()
        mask = b"abcd"
        frame = b"\x81\xfe" + struct.pack("!H", len(payload)) + mask + bytes(
            byte ^ mask[index % 4] for index, byte in enumerate(payload))
        finished = threading.Event()

        def flood():
            try:
                slow.sendall(frame * 4096)
            except OSError:
                pass  # Closing the backpressured peer may interrupt its request flood.
            finally:
                self.GLib.idle_add(finished.set)

        thread = threading.Thread(target=flood)
        thread.start()
        self.addCleanup(thread.join, 4)
        wait_for(finished.is_set, "slow-reader flood bounded", timeout=8)
        wait_for(lambda: self.reports(self.messages)[-1]["control"]["backpressureCloses"] > 0,
                 "slow-reader backpressure closure", timeout=20)
        # Observe the server's completed close callback without draining the slow peer's
        # tiny TCP receive window. Kernel-buffered data is not a live server connection.
        wait_for(lambda: self.reports(self.messages)[-1]["control"]["connectedClients"] == 1,
                 "slow peer removed after close handshake timeout")
        self.assertEqual(self.exchange(self.request())["status"], "snapshot")
        started = monotonic()
        self.pipeline.set_state(self.gst.State.NULL)
        self.assertLess(monotonic() - started, 3, "control shutdown blocked on slow reader")


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
