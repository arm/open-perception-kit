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

"""Exercise actual prompt WebSocket ownership and reentrant host shutdown."""

from contextlib import ExitStack
import base64
import faulthandler
import json
from pathlib import Path
import subprocess
import struct
import sys
from threading import Thread
from time import monotonic, sleep

import gi
import flatbuffers
from open_perception_kit.fb.open_perception_kit.metadata.VisualPromptInputs import VisualPromptInputsT
from open_perception_kit.fb.open_perception_kit.metadata.VisualPromptPayload import VisualPromptPayloadT
from open_perception_kit.fb.open_perception_kit.metadata.VisualPromptGroup import VisualPromptGroupT
from open_perception_kit.fb.open_perception_kit.metadata.VisualPromptBox import VisualPromptBoxT
from open_perception_kit.fb.open_perception_kit.metadata.PromptReferenceImage import PromptReferenceImageT
from open_perception_kit.fb.open_perception_kit.metadata.TextPromptInputs import TextPromptInputsT
from open_perception_kit.fb.open_perception_kit.metadata.TextPromptPayload import TextPromptPayloadT
from open_perception_kit.fb.open_perception_kit.metadata.TextPromptGroup import TextPromptGroupT
from open_perception_kit.fb.open_perception_kit.metadata.BoxPromptInputs import BoxPromptInputsT
from open_perception_kit.fb.open_perception_kit.metadata.BoxPromptPayload import BoxPromptPayloadT
from open_perception_kit.fb.open_perception_kit.metadata.PromptBox import PromptBoxT
from open_perception_kit.fb.open_perception_kit.metadata.RequestDestination import RequestDestinationT
from open_perception_kit.fb.open_perception_kit.metadata.RequestEnvelope import RequestEnvelopeT

from opksink_configured_ports_test import reserve_ports
from pipeline_test_utils import load_gstreamer_plugins

gi.require_version("Gst", "1.0")
gi.require_version("Soup", "3.0")
from gi.repository import GLib, GObject, Gst, Soup  # noqa: E402


REQUEST_ID = (1 << 63) + 7


def prompt_packet(revision=1):
    destination = RequestDestinationT(
        inferenceInstance="sam", sourceName="pipelineVideoFrame"
    )
    request = RequestEnvelopeT(
        requestId=REQUEST_ID, revision=revision, destination=destination
    )
    box = PromptBoxT(left=0.1, top=0.1, right=0.9, bottom=0.9)
    payload = BoxPromptPayloadT(box=box)
    packet = BoxPromptInputsT(request=request, payload=payload)
    builder = flatbuffers.Builder(256)
    offset = packet.Pack(builder)
    builder.Finish(offset, file_identifier=b"BPRM")
    return base64.b64encode(builder.Output()).decode("ascii")


def text_packet(revision=1):
    request = RequestEnvelopeT(requestId=REQUEST_ID, revision=revision,
                               destination=RequestDestinationT(inferenceInstance="sam",
                                                               sourceName="pipelineVideoFrame"))
    groups = [TextPromptGroupT(groupId=f"group-{index}", description="é" * 512)
              for index in range(16)]
    packet = TextPromptInputsT(request=request, payload=TextPromptPayloadT(groups=groups))
    builder = flatbuffers.Builder(256)
    offset = packet.Pack(builder)
    builder.Finish(offset, file_identifier=b"TPRM")
    return base64.b64encode(builder.Output()).decode("ascii")


def text_control():
    fixture = Fixture()
    fixture.pipeline.get_by_name("prompts").set_property("formats", "TPRM")
    try:
        fixture.start()
        client = fixture.connect()
        target = client.capabilities["targets"][0]
        assert [item["format"] for item in target["formats"]] == ["TPRM"]
        encoded = text_packet()
        assert len(encoded) > 16 * 1024
        assert_accepted(client.command("submit", payload_b64=encoded))
        assert_accepted(client.command("submit", payload_b64=text_packet(2)), revision=2)
        assert_accepted(client.command("cancel", request_id=str(REQUEST_ID), revision="2"), revision=2)
        client.close()
        replacement = fixture.connect()
        wait_for(lambda: any(item.get("type") == "prompt_capabilities" for item in replacement.messages),
                 "replacement text session")
        assert_accepted(replacement.command("submit", payload_b64=text_packet()))
    finally:
        fixture.finish()


def visual_packet(revision=1):
    request = RequestEnvelopeT(requestId=REQUEST_ID, revision=revision,
                               destination=RequestDestinationT(inferenceInstance="sam",
                                                               sourceName="pipelineVideoFrame"))
    image = PromptReferenceImageT(width=640, height=640, encoding=1, pixels=bytes(640 * 640 * 3))
    group = VisualPromptGroupT(groupId="reference", referenceIndex=0,
                               box=VisualPromptBoxT(left=0.1, top=0.1, right=0.9, bottom=0.9))
    packet = VisualPromptInputsT(request=request, payload=VisualPromptPayloadT(references=[image], groups=[group]))
    builder = flatbuffers.Builder(256)
    offset = packet.Pack(builder)
    builder.Finish(offset, file_identifier=b"VPRM")
    return bytes(builder.Output())


def visual_control():
    fixture = Fixture()
    fixture.pipeline.get_by_name("prompts").set_property("formats", "VPRM")
    try:
        fixture.start()
        client = fixture.connect()
        assert client.capabilities["targets"][0]["formats"][0]["format"] == "VPRM"
        for frame in [b"x", struct.pack("<I", 1025) + b"{}", struct.pack("<I", 0xffffffff)]:
            previous = len(client.messages)
            client.socket.send_binary(frame)
            wait_for(lambda: len(client.messages) > previous, "invalid binary header rejection")
            assert client.messages[-1]["type"] == "prompt_error"
        packet = visual_packet()
        assert len(packet) > 1024 * 1024
        assert_accepted(client.command("submit", binary_payload=packet))
        # ROI and binary prompts share a socket, not admission limits or semantic state.
        report = next(item for item in reversed(client.messages) if "models" in item)
        port = next(model for model in report["models"] if model["element_name"] == "mobileSam")["inputPorts"][0]
        for operation in ("get", "set"):
            request_id = f"roi-{operation}"
            client.socket.send_text(json.dumps({
                "type": "pipeline_input", "version": "1.0.0", "requestId": request_id,
                "operation": operation, "configurationId": port["configurationId"],
                "target": port["target"], **({"value": None} if operation == "set" else {})}))
            wait_for(lambda: any(item.get("requestId") == request_id for item in client.messages), "ROI reply")
            reply = next(item for item in client.messages if item.get("requestId") == request_id)
            assert reply["status"] == ("snapshot" if operation == "get" else "accepted"), reply
        other = fixture.connect()
        assert_accepted(other.command("submit", binary_payload=packet), accepted=False)
        assert_accepted(client.command("submit", binary_payload=visual_packet(2)), revision=2)
        assert client.command("submit", binary_payload=base64.b64decode(text_packet()))["type"] == "prompt_error"
        assert client.command("cancel", binary_payload=packet, request_id=str(
            REQUEST_ID), revision="2")["type"] == "prompt_error"
        assert_accepted(client.command("cancel", request_id=str(REQUEST_ID), revision="2"), revision=2)
        client.close()
        assert_accepted(other.command("submit", binary_payload=packet))
    finally:
        fixture.finish()


def wait_for(predicate, description, timeout=5):
    context = GLib.MainContext.default()
    deadline = monotonic() + timeout
    while not predicate():
        assert monotonic() < deadline, f"Timed out waiting for {description}"
        while context.pending():
            context.iteration(False)
        sleep(0.001)


def pump(duration=0.05):
    deadline = monotonic() + duration
    context = GLib.MainContext.default()
    while monotonic() < deadline:
        while context.pending():
            context.iteration(False)
        sleep(0.001)


class Client:
    def __init__(self, port):
        self.http = Soup.Session()
        self.messages = []
        self.sequence = 0
        completed = []
        request = Soup.Message.new("GET", f"ws://127.0.0.1:{port}/ws")

        def connected(owner, result):
            self.socket = self.http.websocket_connect_finish(result)
            self.socket.connect(
                "message",
                lambda owner, kind, data: self.messages.append(json.loads(data.get_data())),
            )
            completed.append(True)

        self.http.websocket_connect_async(
            request,
            None,
            None,
            0,
            None,
            connected,
        )
        wait_for(lambda: completed, "control connection")
        wait_for(
            lambda: any(item.get("type") == "prompt_capabilities" for item in self.messages),
            "prompt capabilities",
        )
        self.capabilities = next(
            item for item in self.messages if item.get("type") == "prompt_capabilities"
        )

    @property
    def binding(self):
        return self.capabilities["targets"][0]["target_binding"]

    def command(self, operation, binary_payload=None, **fields):
        self.sequence += 1
        command_id = f"test-{self.sequence}"
        command = {"type": "prompt_command", "version": 1, "command_id": command_id,
                   "target": "prompts", "target_binding": self.binding, "session_id": self.capabilities["session_id"],
                   "command": operation, **fields}
        header = json.dumps(command).encode("utf-8")
        if binary_payload is None:
            self.socket.send_text(header.decode("utf-8"))
        else:
            self.socket.send_binary(struct.pack("<I", len(header)) + header + binary_payload)
        wait_for(
            lambda: any(item.get("command_id") == command_id for item in self.messages),
            f"{operation} reply",
        )
        replies = [item for item in self.messages if item.get("command_id") == command_id]
        assert len(replies) == 1, replies
        return replies[0]

    def submit(self, revision=1):
        return self.command("submit", payload_b64=prompt_packet(revision))

    def close(self):
        if self.socket.get_state() == Soup.WebsocketState.OPEN:
            self.socket.close(Soup.WebsocketCloseCode.NORMAL, "done")
        wait_for(
            lambda: self.socket.get_state() == Soup.WebsocketState.CLOSED,
            "control disconnect",
        )
        self.http.abort()


class Fixture:
    def __init__(self):
        chain = Path(__file__).parent / "data/prompt-control/opchain.json"
        with ExitStack() as reservations:
            ports, _ = reserve_ports(reservations, 3)
            self.http, self.rtc, self.ctrl = ports
            self.pipeline = Gst.parse_launch(
                "videotestsrc is-live=true ! "
                "video/x-raw,format=BGRA,width=8,height=8 ! "
                "opkprompt name=prompts destination-element=mobileSam "
                "inference-instance=sam ! "
                f'opkinfer name=mobileSam opchain-path="{chain}" ! '
                f"opksink name=sink host=127.0.0.1 http-port={self.http} "
                f"ws-port={self.rtc} ctrl-port={self.ctrl}"
            )
        self.bus = self.pipeline.get_bus()
        self.clients = []

    def start(self):
        # PAUSED binds the probe contract without processing live frames.
        assert self.pipeline.set_state(Gst.State.PAUSED) != Gst.StateChangeReturn.FAILURE
        assert self.pipeline.get_state(5 * Gst.SECOND)[1] == Gst.State.PAUSED

    def connect(self):
        client = Client(self.ctrl)
        self.clients.append(client)
        return client

    def finish(self):
        self.bus.set_sync_handler(None, None)
        for client in self.clients:
            client.close()
        self.pipeline.set_state(Gst.State.NULL)


def assert_accepted(reply, accepted=True, revision=1):
    assert reply["type"] == "prompt_ack", reply
    assert reply["accepted"] is accepted, reply
    if accepted:
        assert reply["request_id"] == str(REQUEST_ID), reply
        assert reply["revision"] == str(revision), reply


def acquire_after_disconnect(client):
    deadline = monotonic() + 5
    while True:
        reply = client.submit()
        if reply.get("accepted"):
            return reply
        assert monotonic() < deadline, reply
        pump()


def report_order():
    fixture = Fixture()
    try:
        fixture.start()
        sink_pad = fixture.pipeline.get_by_name("sink").get_static_pad("sink")
        infer = fixture.pipeline.get_by_name("mobileSam")
        scans = 0

        def register(name):
            registration = Gst.Structure.new_empty("opk-model-register")
            registration.set_value("element-name", "ordering-probe")
            registration.set_value("model-name", name)
            sink_pad.send_event(Gst.Event.new_custom(Gst.EventType.CUSTOM_DOWNSTREAM_OOB, registration))

        def while_opening(_infer, _instance, _source):
            nonlocal scans
            scans += 1
            # The socket sends its initial report, then reads capabilities to open the session.
            # At the second read the I/O thread is active and the report lock is free.
            if scans == 2:
                worker = Thread(target=register, args=("older",), daemon=True)
                worker.start()
                worker.join(timeout=3)
                if not worker.is_alive():
                    register("newer")

        infer.connect("prompt-capabilities", while_opening)
        client = fixture.connect()

        def delivered():
            return [model["name"] for message in client.messages
                    for model in message.get("models", []) if model["element_name"] == "ordering-probe"]

        wait_for(lambda: {"older", "newer"}.issubset(delivered()), "both model reports")
        assert delivered()[:2] == ["older", "newer"], delivered()
    finally:
        fixture.finish()


def basic_control():
    fixture = Fixture()
    try:
        observed = []

        def host_sync(bus, message, data):
            observed.append(message.type)
            return Gst.BusSyncReply.PASS

        fixture.bus.set_sync_handler(host_sync, None)
        fixture.start()
        first = fixture.connect()
        assert any("pipeline_state" in item and "models" in item for item in first.messages)
        target = next(item for item in first.capabilities["targets"] if item["target"] == "prompts")
        assert target["route_supported"], target
        first.socket.send_text(json.dumps({
            "type": "prompt_command", "padding": "x" * (96 * 1024)
        }))
        wait_for(lambda: any(item.get("reason") == "Prompt message exceeds transport limit"
                             for item in first.messages), "oversized prompt rejection")
        assert_accepted(first.submit())
        second = fixture.connect()
        assert first.capabilities["session_id"] != second.capabilities["session_id"]
        assert_accepted(second.submit(), False)
        assert_accepted(first.submit(2), revision=2)
        assert_accepted(first.submit(1), False)

        invalid = first.command("submit", payload_b64="!!!!")
        assert invalid["type"] == "prompt_error", invalid
        invalid = first.command("submit", payload_b64="AAAA")
        assert_accepted(invalid, False)
        assert invalid["request_id"] == "0", invalid
        invalid = first.command("cancel", request_id=str(1 << 64), revision="2")
        assert invalid["type"] == "prompt_error", invalid

        cancel = first.command("cancel", request_id=str(REQUEST_ID), revision="2")
        assert_accepted(cancel, revision=2)
        assert_accepted(second.submit(), False)
        first.close()
        assert_accepted(acquire_after_disconnect(second))

        # Existing malformed-input handling and legacy model controls still work.
        class Model(Gst.Bin):
            active = GObject.Property(type=bool, default=False)

        model = Model(name="legacy-model")
        fixture.pipeline.add(model)
        second.socket.send_text("{")
        second.socket.send_text(json.dumps({"type": "model_toggle", "name": "legacy-model"}))
        wait_for(lambda: model.props.active, "legacy control after malformed JSON")

        inference = fixture.pipeline.get_by_name("mobileSam")

        def failure(session):
            structure = Gst.Structure.new_empty("opk-prompt-failure-v1")
            for name, value in {
                "session-id": session,
                "boundary": "opkinfer",
                "reason": "integration test",
                "request-id": GObject.Value(GObject.TYPE_UINT64, REQUEST_ID),
                "revision": GObject.Value(GObject.TYPE_UINT64, 1),
            }.items():
                structure.set_value(name, value)
            assert inference.post_message(Gst.Message.new_element(inference, structure))

        failure(first.capabilities["session_id"])
        pump()
        assert not any(item.get("type") == "prompt_failure" for item in second.messages)
        failure(second.capabilities["session_id"])
        wait_for(
            lambda: any(item.get("type") == "prompt_failure" for item in second.messages),
            "owned invocation failure",
        )
        assert Gst.MessageType.ELEMENT in observed
        assert fixture.bus.pop_filtered(Gst.MessageType.ELEMENT) is not None
        assert fixture.pipeline.post_message(Gst.Message.new_eos(fixture.pipeline))
        assert fixture.bus.pop_filtered(Gst.MessageType.EOS) is not None
        assert Gst.MessageType.EOS in observed
        second.close()
    finally:
        fixture.finish()


def replace_bound_chain():
    fixture = Fixture()
    try:
        fixture.start()
        owner = fixture.connect()
        observer = fixture.connect()
        assert_accepted(owner.submit())
        old_binding = owner.binding
        assert fixture.pipeline.set_state(Gst.State.READY) != Gst.StateChangeReturn.FAILURE
        assert fixture.pipeline.get_state(5 * Gst.SECOND)[1] == Gst.State.READY
        target = fixture.pipeline.get_by_name("mobileSam")
        target.props.opchain_path = target.props.opchain_path
        fixture.start()

        def renewal():
            return next((message for message in reversed(owner.messages)
                         if message.get("type") == "prompt_capabilities"
                         and message["session_id"] != owner.capabilities["session_id"]), None)

        wait_for(renewal, "prompt session renewal after model replacement")
        assert owner.socket.get_state() == Soup.WebsocketState.OPEN
        current_target = renewal()["targets"][0]
        reply = owner.command("submit", payload_b64=prompt_packet(),
                              target_binding=current_target["target_binding"])
        assert reply["type"] == "prompt_error", reply
        # An untouched second socket can still send its first, stale command.
        reply = observer.command("submit", payload_b64=prompt_packet(), target_binding=old_binding)
        assert reply["type"] == "prompt_error", reply
        current = fixture.connect()
        assert current.binding != old_binding
        assert_accepted(acquire_after_disconnect(current))
    finally:
        fixture.finish()


def synchronous_shutdown(operation):
    fixture = Fixture()
    completed = []
    try:
        def host_sync(bus, message, data):
            structure = message.get_structure()
            if (
                structure
                and structure.get_name() == "opk-prompt-ack-v1"
                and structure.get_value("command") == operation
            ):
                completed.append(fixture.pipeline.set_state(Gst.State.NULL))
            return Gst.BusSyncReply.PASS

        fixture.bus.set_sync_handler(host_sync, None)
        fixture.start()
        client = fixture.connect()
        if operation == "end-session":
            assert_accepted(client.submit())
            client.close()
        else:
            client.socket.send_text(json.dumps({
                "type": "prompt_command", "version": 1, "command_id": "stop-submit",
                "target": "prompts", "target_binding": client.binding, "session_id": client.capabilities["session_id"],
                "command": "submit",
                "payload_b64": prompt_packet(),
            }))
        wait_for(lambda: completed, f"host synchronous {operation} shutdown")
        assert completed[0] != Gst.StateChangeReturn.FAILURE
        assert fixture.pipeline.get_state(0)[1] == Gst.State.NULL
        fixture.bus.set_sync_handler(None, None)
        fixture.start()
        replacement = fixture.connect()
        assert replacement.capabilities["session_id"] != client.capabilities["session_id"]
        assert_accepted(acquire_after_disconnect(replacement))
        replacement.close()
    finally:
        fixture.finish()


def notification_backlog():
    fixture = Fixture()
    try:
        fixture.start()
        client = fixture.connect()
        assert_accepted(client.submit())
        ended = []

        def host_sync(bus, message, data):
            structure = message.get_structure()
            if (
                structure
                and structure.get_name() == "opk-prompt-ack-v1"
                and structure.get_value("command") == "end-session"
                and structure.get_value("accepted")
            ):
                ended.append(True)
            return Gst.BusSyncReply.PASS

        fixture.bus.set_sync_handler(host_sync, None)
        inference = fixture.pipeline.get_by_name("mobileSam")
        structure = Gst.Structure.new_empty("opk-prompt-failure-v1")
        for name, value in {
            "session-id": client.capabilities["session_id"],
            "boundary": "opkinfer",
            # A bounded reason whose JSON escaping fills the socket promptly.
            "reason": "\x01" * 1024,
            "request-id": GObject.Value(GObject.TYPE_UINT64, REQUEST_ID),
            "revision": GObject.Value(GObject.TYPE_UINT64, 1),
        }.items():
            structure.set_value(name, value)
        # Do not iterate GLib here: the Soup client deliberately stops reading.
        # Bound the flood even if a regression removes notification/backlog limits.
        for _ in range(20000):
            assert inference.post_message(Gst.Message.new_element(inference, structure.copy()))
            if ended:
                break
        wait_for(lambda: ended, "slow-client session cleanup")
        wait_for(
            lambda: client.socket.get_state() == Soup.WebsocketState.CLOSED,
            "slow-client control close",
        )
        replacement = fixture.connect()
        assert_accepted(acquire_after_disconnect(replacement))
        replacement.close()
    finally:
        fixture.finish()


def main():
    if len(sys.argv) > 2 and sys.argv[1] == "--scenario":
        faulthandler.dump_traceback_later(15, exit=True)
        load_gstreamer_plugins([Path(path) for path in sys.argv[3:]])
        if sys.argv[2] == "basic":
            basic_control()
        elif sys.argv[2] == "visual":
            visual_control()
        elif sys.argv[2] == "text":
            text_control()
        elif sys.argv[2] == "report-order":
            report_order()
        elif sys.argv[2] == "replace":
            replace_bound_chain()
        elif sys.argv[2] == "backlog":
            notification_backlog()
        else:
            synchronous_shutdown(sys.argv[2])
        faulthandler.cancel_dump_traceback_later()
        return
    # Isolate shutdown regressions so a deadlock/abort gives a bounded failure.
    for scenario in ("basic", "text", "visual", "submit", "end-session", "backlog", "replace", "report-order"):
        result = subprocess.run(
            [sys.executable, __file__, "--scenario", scenario, *sys.argv[1:]],
            capture_output=True,
            text=True,
            timeout=20,
            check=False,
        )
        assert result.returncode == 0, (
            f"{scenario} failed ({result.returncode})\n{result.stdout}\n{result.stderr}"
        )
        print(f"PASS: prompt control {scenario}")


if __name__ == "__main__":
    main()
