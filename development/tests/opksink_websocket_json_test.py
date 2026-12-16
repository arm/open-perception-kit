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

"""Exercise valid and invalid messages through the control and WebRTC sockets."""

from collections import deque
from contextlib import ExitStack
import ctypes
import json
import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
from threading import Event
from time import monotonic, sleep

import gi
from gi.repository import GLib, GObject

from pipeline_test_utils import load_gstreamer_plugins, release_pipeline, write_test_opchain
from opksink_configured_ports_test import PORT_PROPERTIES, reserve_ports

MODEL_TOGGLE_BURST_SIZE = 16
CROSS_MODEL_TOGGLE_PAIR_COUNT = 100
REPORT_SETTLE_SECONDS = 0.5
EDIT_CALLBACK_TIMEOUT_SECONDS = 10


def wait_for(predicate, context="WebSocket activity", *, timeout=5):
    deadline = monotonic() + timeout
    timer = GLib.timeout_add(timeout * 1000, lambda: True)
    try:
        while not predicate():
            assert monotonic() < deadline, f"Timed out waiting for {context}"
            GLib.MainContext.default().iteration(True)
    finally:
        GLib.source_remove(timer)


def connect_websocket(session, port, context="WebSocket connection", *, path="/"):
    from gi.repository import Soup

    request = Soup.Message.new("GET", f"ws://127.0.0.1:{port}{path}")
    connected = []
    session.websocket_connect_async(
        request, None, None, 0, None, lambda _, result: connected.append(result)
    )
    wait_for(lambda: connected, context)
    return session.websocket_connect_finish(connected[0])


def check_empty_runtime_replay(session, pipeline):
    log_port = pipeline.get_by_name("sink").get_property("runtime-log-port")
    client = connect_websocket(session, log_port, path="/ws")
    reports = []
    client.connect("message", lambda _, kind, data: reports.append(json.loads(data.get_data())))
    try:
        client.send_text('{"type":"subscribe_runtime_logs"}')
        wait_for(lambda: reports, "empty runtime replay")
        assert reports == [{"type": "runtime_logs", "reset": True, "replayComplete": True, "records": []}]
    finally:
        client.close(1000, "done")


def check_runtime_logs(session, pipeline, gst):
    from gi.repository import Soup

    sink = pipeline.get_by_name("sink")
    log_port = sink.get_property("runtime-log-port")
    subscription = json.dumps({"type": "subscribe_runtime_logs"})
    canonical_stage = "detector-canonical"

    def connect(port):
        socket = connect_websocket(session, port, path="/ws")
        reports = []
        socket.connect("message", lambda _, kind, data: reports.append(json.loads(data.get_data())))
        return socket, reports

    def log_opchain_error(marker, owner, *, stage_id=None):
        stage = gst.ElementFactory.make("opkinfer", "setup-stage")
        if stage_id is not None:
            stage.set_property("infer-id", stage_id)
        stage.set_property("opchain-path", f"/nonexistent/opk-log-test/{marker}.json")
        stage.set_locked_state(True)
        owner.add(stage)
        assert stage.get_parent() == owner
        try:
            assert stage.set_state(gst.State.PAUSED) == gst.StateChangeReturn.FAILURE
        finally:
            stage.set_state(gst.State.NULL)
            owner.remove(stage)

    def batches(reports):
        return [report for report in reports if report.get("type") == "runtime_logs"]

    def records(reports, marker):
        prefix = f"Error while setting up op-chain [/nonexistent/opk-log-test/{marker}"
        return [record for batch in batches(reports) for record in batch["records"]
                if record["message"].startswith(prefix)]

    def inference_errors(reports):
        return [record for batch in batches(reports) for record in batch["records"]
                if record["severity"] == "Error" and "runtime-inference-failure" in record["message"]]

    def trigger_inference_error(reports):
        with TemporaryDirectory() as directory:
            descriptor = write_test_opchain(
                directory, "runtime-inference", {"process-error": "runtime-inference-failure"}
            )
            stage = gst.parse_bin_from_description(
                "videotestsrc num-buffers=1 ! video/x-raw,format=BGRA,width=32,height=32 ! "
                f'opkinfer name=inference-stage infer-id={canonical_stage} opchain-path="{descriptor}" ! '
                "fakesink async=false", False
            )
            pipeline.add(stage)
            assert stage.get_parent() == pipeline
            try:
                assert stage.sync_state_with_parent()
                wait_for(lambda: inference_errors(reports), "live inference error")
            finally:
                stage.set_state(gst.State.NULL)
                pipeline.remove(stage)

    def send_overrun_burst(control, marker):
        # Each malformed command emits a Debug record. The last command logs a
        # marker after those messages are handled, without changing pipeline state.
        for _ in range(1600):
            control.send_text("{")
        control.send_text(json.dumps({"type": "model_toggle", "name": marker + "\0"}))

    def has_marker(reports, marker):
        return any(marker in record["message"] for batch in batches(reports)
                   for record in batch["records"])

    def overruns(reports):
        return [batch for batch in batches(reports) if "droppedRecords" in batch]

    def replay_completions(reports):
        return [batch for batch in batches(reports) if batch.get("replayComplete") is True]

    initial_marker = "runtime-replay-before-subscribe"
    log_opchain_error(initial_marker, pipeline, stage_id=canonical_stage)
    fallback_marker = "runtime-fallback-stage-id"
    log_opchain_error(fallback_marker, pipeline)
    control, control_reports = connect(sink.get_property("ctrl-port"))
    client, reports = connect(log_port)
    try:
        control.send_text(subscription)
        for invalid in ("{", "[]", "{}", '{"type":null}'):
            client.send_text(invalid)
        client.send_text(subscription)
        wait_for(lambda: replay_completions(reports), "initial runtime replay")
        assert batches(reports)[0]["reset"] is True
        assert "droppedRecords" not in batches(reports)[0]
        [initial] = records(reports, initial_marker)
        assert initial["severity"] == "Error"
        assert initial["stageId"] == canonical_stage
        [fallback] = records(reports, fallback_marker)
        assert fallback["stageId"] == "setup-stage"
        assert isinstance(initial["timestampMs"], int) and initial["timestampMs"] > 0
        assert int(initial["sequence"]) < int(fallback["sequence"])
        assert any("pipeline_state" in report for report in control_reports)

        live_marker = "runtime-live-after-subscribe"
        client.send_text(json.dumps({"type": "change_pipeline_state", "state": "READY"}))
        log_opchain_error(live_marker + "x" * 1500, pipeline, stage_id=canonical_stage)
        wait_for(lambda: records(reports, live_marker), "live runtime log")
        assert batches(reports)[-1]["reset"] is False
        assert "droppedRecords" not in batches(reports)[-1]
        assert "replayComplete" not in batches(reports)[-1]
        [live] = records(reports, live_marker)
        assert live["stageId"] == canonical_stage
        assert len(live["message"].encode("utf-8")) == 1024
        assert live["timestampMs"] >= initial["timestampMs"]
        assert pipeline.get_state(0)[1] == gst.State.PLAYING

        other_pipeline = gst.Pipeline.new(None)
        foreign_marker = "other-pipeline-with-same-stage-id"
        log_opchain_error(foreign_marker, other_pipeline, stage_id=canonical_stage)
        wait_for(lambda: records(reports, foreign_marker), "process-wide foreign log")
        [foreign] = records(reports, foreign_marker)
        assert "stageId" not in foreign

        trigger_inference_error(reports)
        [inference] = inference_errors(reports)
        assert inference["stageId"] == canonical_stage

        client.close(1000, "test runtime replay on reconnect")
        wait_for(lambda: client.get_state() == Soup.WebsocketState.CLOSED, "old log socket closure")
        client, reports = connect(log_port)
        client.send_text(subscription)
        wait_for(lambda: replay_completions(reports), "runtime replay after reconnect")
        assert batches(reports)[0]["reset"] is True
        assert "droppedRecords" not in batches(reports)[0]
        assert records(reports, initial_marker) == [initial]
        assert records(reports, fallback_marker) == [fallback]
        assert records(reports, live_marker) == [live]
        assert records(reports, foreign_marker) == [foreign]
        assert inference_errors(reports) == [inference]

        unsubscribed, unsubscribed_reports = connect(log_port)
        try:
            for marker in ("runtime-first-overrun", "runtime-second-overrun"):
                previous_overruns = len(overruns(reports))
                send_overrun_burst(control, marker)
                wait_for(lambda: len(overruns(reports)) > previous_overruns
                         and has_marker(reports, marker), f"runtime log gap and marker {marker}")

            assert all(batch["reset"] is False for batch in batches(reports)[1:])
            for batch in overruns(reports):
                assert "replayComplete" not in batch
                assert type(batch["droppedRecords"]) is int and batch["droppedRecords"] > 0
                assert len(batch["records"]) == 64
                assert all(record["severity"] == "Debug" for record in batch["records"])
                assert all("\x1b" not in record["message"] for record in batch["records"])
            assert not batches(control_reports)
            assert all(report.get("type") == "runtime_logs" for report in reports)
            assert not batches(unsubscribed_reports)

            # The burst filled the ring. A full snapshot completes on its 16th batch,
            # even if a newer record arrives while the replay is still in progress.
            unsubscribed.send_text(subscription)
            wait_for(lambda: batches(unsubscribed_reports), "first full-ring replay batch")
            later_marker = "runtime-emitted-during-replay"
            log_opchain_error(later_marker, pipeline)
            wait_for(lambda: records(unsubscribed_reports, later_marker),
                     "live record after replay boundary", timeout=8)
            replay = batches(unsubscribed_reports)
            assert replay[0]["reset"] is True
            assert [len(batch["records"]) for batch in replay[:16]] == [64] * 16
            assert not overruns(replay)
            assert replay_completions(replay) == [replay[15]]
            first_sequence = int(replay[0]["records"][0]["sequence"])
            assert [int(record["sequence"]) for batch in replay[:16] for record in batch["records"]] == list(
                range(first_sequence, first_sequence + 1024)
            )
            assert records(replay[:16], later_marker) == []

            # A replay can overrun before reaching its original boundary. The catch-up
            # batch completes it when the cursor jumps beyond that boundary.
            unsubscribed_reports.clear()
            unsubscribed.send_text(subscription)
            wait_for(lambda: batches(unsubscribed_reports), "first batch before overrun")
            assert unsubscribed_reports[0]["reset"] is True
            assert not replay_completions(unsubscribed_reports)
            send_overrun_burst(control, "runtime-overrun-during-replay")
            wait_for(lambda: replay_completions(unsubscribed_reports), "replay completion after overrun")
            [completion] = replay_completions(unsubscribed_reports)
            assert completion in overruns(unsubscribed_reports)
            assert completion["reset"] is False
        finally:
            unsubscribed.close(1000, "done")
    finally:
        control.close(1000, "done")
        if client.get_state() == Soup.WebsocketState.OPEN:
            client.close(1000, "done")


def create_sdp_offer(gst):
    gi.require_version("GstWebRTC", "1.0")
    from gi.repository import GstWebRTC

    peer = gst.ElementFactory.make("webrtcbin")
    try:
        for media, codec, rate, payload in (
            ("video", "VP8", 90000, 96),
            ("audio", "OPUS", 48000, 97),
        ):
            caps = gst.Caps.from_string(
                f"application/x-rtp,media={media},encoding-name={codec},"
                f"clock-rate={rate},payload={payload}"
            )
            peer.emit("add-transceiver", GstWebRTC.WebRTCRTPTransceiverDirection.RECVONLY, caps)
        peer.set_state(gst.State.PLAYING)
        promise = gst.Promise.new()
        peer.emit("create-offer", None, promise)
        assert promise.wait() == gst.PromiseResult.REPLIED
        reply = promise.get_reply()
        description = reply.get_value("offer")
        return description.sdp.as_text()
    finally:
        peer.set_state(gst.State.NULL)


def check_control(session, pipeline, gst):
    from gi.repository import Soup

    sink = pipeline.get_by_name("sink")
    model = pipeline.get_by_name("model")
    websocket = connect_websocket(session, sink.get_property("ctrl-port"))
    applied_values = []
    model_handler = model.connect(
        "notify::active", lambda owner, _spec: GLib.idle_add(applied_values.append, owner.props.active)
    )
    reports = deque()
    errors = []

    def receive_control(_socket, _kind, data):
        message = json.loads(data.get_data())
        if "pipeline_state" in message:
            reports.append(message["pipeline_state"])
        elif message.get("type") == "control_error":
            errors.append(message)

    websocket.connect("message", receive_control)

    def check_playback_after(message):
        for state in ("PAUSED", "PLAYING", "READY", "PLAYING"):
            reports.clear()
            websocket.send_text(json.dumps({"type": "change_pipeline_state", "state": state}))
            wait_for(lambda: reports, f"pipeline state after {message!r}")
            while True:
                report = reports.popleft()
                if report["state"] == state and not report["pending"] and not report["busy"]:
                    break
                wait_for(lambda: reports, f"pipeline state after {message!r}")
            assert pipeline.get_state(0)[1] == getattr(gst.State, state), (
                f"Unexpected pipeline state after {message!r}"
            )
            if state == "PLAYING":
                decoder = pipeline.get_by_name("decoder")
                wait_for(
                    lambda: decoder.srcpads and all(pad.is_linked() for pad in decoder.srcpads),
                    "recreated decoder output connection",
                )

    try:
        # JSON
        message = "{"
        websocket.send_text(message)
        check_playback_after(message)
        error = errors.pop()
        assert error["code"] == "invalid-json"

        # type
        message = '{"type":1}'
        websocket.send_text(message)
        check_playback_after(message)
        error = errors.pop()
        assert error["code"] == "unsupported-type"

        # name: valid toggles the model; invalid leaves it unchanged.
        valid = json.dumps({"type": "model_toggle", "name": "model"})
        invalid = json.dumps({"type": "model_toggle", "name": "model\0extra"})
        websocket.send_text(valid)
        wait_for(lambda: applied_values, "model toggle")
        check_playback_after(valid)
        assert model.props.active, f"Unexpected model state after {valid!r}"
        websocket.send_text(invalid)
        check_playback_after(invalid)
        assert model.props.active, f"Unexpected model state after {invalid!r}"

        bindings = [{"consumerId": "crop", "inputId": "input",
                     "payloadType": "open_perception_kit.metadata.BoxDetections",
                     "producerId": "detector/output"}]
        binding_update = json.dumps({"type": "model_inputs", "name": "model", "bindings": bindings})
        websocket.send_text(binding_update)
        check_playback_after(binding_update)
        assert json.loads(model.props.input_bindings) == bindings
        for update in ({"name": "model\0extra", "bindings": []},
                       {"name": "model", "bindings": "invalid"},
                       {"name": "model", "bindings": [bindings[0]] * 129}):
            invalid = json.dumps({"type": "model_inputs", **update})
            websocket.send_text(invalid)
            check_playback_after(invalid)
            assert json.loads(model.props.input_bindings) == bindings

        applied_values.clear()
        for _ in range(MODEL_TOGGLE_BURST_SIZE):
            websocket.send_text(valid)
        wait_for(lambda: len(applied_values) == MODEL_TOGGLE_BURST_SIZE, "model toggle burst")
        assert applied_values == [bool(index % 2) for index in range(MODEL_TOGGLE_BURST_SIZE)]

        dependent_model = pipeline.get_by_name("dependent-model")
        applied_models = []

        def record_model_change(owner, _spec):
            GLib.idle_add(applied_models.append, owner.get_name())

        model_order_handler = model.connect("notify::active", record_model_change)
        dependent_order_handler = dependent_model.connect("notify::active", record_model_change)
        dependent_toggle = json.dumps({"type": "model_toggle", "name": "dependent-model"})
        try:
            for index in range(CROSS_MODEL_TOGGLE_PAIR_COUNT):
                websocket.send_text(valid)
                websocket.send_text(dependent_toggle)
                # Keep this ordering regression within the bounded queue's admission budget.
                if (index + 1) % 16 == 0:
                    wait_for(lambda: len(applied_models) == (index + 1) * 2, "ordered toggle batch")
            expected_models = ["model", "dependent-model"] * CROSS_MODEL_TOGGLE_PAIR_COUNT
            wait_for(lambda: len(applied_models) == len(expected_models), "ordered model toggles")
            assert applied_models == expected_models, applied_models
            assert not errors, errors

            def activate_provider(owner, _spec):
                if owner.props.active:
                    model.props.active = True

            dependency_handler = dependent_model.connect("notify::active", activate_provider)
            try:
                # Disabling the provider before enabling its consumer must reactivate the provider.
                applied_models.clear()
                websocket.send_text(valid)
                websocket.send_text(dependent_toggle)
                expected_models = ["model", "dependent-model", "model"]
                wait_for(lambda: len(applied_models) == len(expected_models), "provider activation")
                assert applied_models == expected_models, applied_models
                assert model.props.active and dependent_model.props.active
            finally:
                dependent_model.disconnect(dependency_handler)
        finally:
            model.disconnect(model_order_handler)
            dependent_model.disconnect(dependent_order_handler)

        stopped = []

        def stop_on_activation(_model, _spec):
            pipeline.set_state(gst.State.NULL)
            GLib.idle_add(stopped.append, True)

        stop_handler = model.connect("notify::active", stop_on_activation)
        try:
            websocket.send_text(valid)
            wait_for(lambda: stopped, "shutdown from a model property callback")
            assert pipeline.get_state(0)[1] == gst.State.NULL
        finally:
            model.disconnect(stop_handler)
    finally:
        model.disconnect(model_handler)
        if websocket.get_state() == Soup.WebsocketState.OPEN:
            websocket.close(1000, "done")


def check_webrtc_message(session, sink, message, *, expect_answer=False, offer_after=None):
    websocket = connect_websocket(
        session, sink.get_property("ws-port"), f"WebSocket connection for {message!r}"
    )
    removed, received = [], []
    websocket.connect("message", lambda _, kind, data: received.append(
        json.loads(data.get_data())["type"]
    ))

    def on_removed(_, element):
        if element.get_factory().get_name() == "webrtcbin":
            GLib.idle_add(removed.append, True)

    handler = sink.connect("element-removed", on_removed)
    try:
        websocket.send_text(message)
        if offer_after:
            # ICE has no reply. The next offer must still get an answer.
            websocket.send_text(offer_after)
        wait_for(lambda: removed or "answer" in received, f"response to {message!r}")
        if expect_answer:
            assert not removed, f"Unexpected session cleanup after {message!r}"
        else:
            assert removed, f"Missing session cleanup after {message!r}"
    finally:
        websocket.close(1000, "done")
        wait_for(lambda: removed, f"session cleanup after {message!r}")
        sink.disconnect(handler)


def check_webrtc(session, pipeline, gst):
    sink = pipeline.get_by_name("sink")
    sdp = create_sdp_offer(gst)
    offer = json.dumps({"type": "offer", "sdp": sdp})
    ice = {"candidate": "candidate:1 1 UDP 2122260223 127.0.0.1 9 typ host", "sdpMLineIndex": 0}

    # JSON
    valid = offer
    invalid = "{"
    check_webrtc_message(session, sink, valid, expect_answer=True)
    check_webrtc_message(session, sink, invalid)

    # type
    valid = offer
    invalid = json.dumps({"type": 1, "sdp": sdp})
    check_webrtc_message(session, sink, valid, expect_answer=True)
    check_webrtc_message(session, sink, invalid)

    # sdp
    valid = offer
    invalid = json.dumps({"type": "offer", "sdp": sdp + "\0"})
    check_webrtc_message(session, sink, valid, expect_answer=True)
    check_webrtc_message(session, sink, invalid)

    # ice
    valid = json.dumps({"type": "candidate", "ice": ice})
    invalid = json.dumps({"type": "candidate", "ice": None})
    check_webrtc_message(session, sink, valid, expect_answer=True, offer_after=offer)
    check_webrtc_message(session, sink, invalid, offer_after=offer)

    # ice.candidate
    valid = json.dumps({"type": "candidate", "ice": ice})
    invalid = json.dumps(
        {"type": "candidate", "ice": {**ice, "candidate": ice["candidate"] + "\r\n"}}
    )
    check_webrtc_message(session, sink, valid, expect_answer=True, offer_after=offer)
    check_webrtc_message(session, sink, invalid, offer_after=offer)

    # ice.sdpMLineIndex
    valid = json.dumps({"type": "candidate", "ice": ice})
    invalid = json.dumps({"type": "candidate", "ice": {**ice, "sdpMLineIndex": -1}})
    check_webrtc_message(session, sink, valid, expect_answer=True, offer_after=offer)
    check_webrtc_message(session, sink, invalid, offer_after=offer)

    assert pipeline.get_state(0)[1] == gst.State.PLAYING, (
        f"Unexpected pipeline state after {invalid!r}"
    )


def check_model_edit_lifecycle(gst, port_properties):
    from gi.repository import Soup

    pipeline = gst.parse_launch("videotestsrc ! opksink name=first")
    nested = gst.Bin.new("nested")
    nested.add(gst.ElementFactory.make("opksink", "second"))
    pipeline.add(nested)
    try:
        assert pipeline.set_state(gst.State.READY) == gst.StateChangeReturn.FAILURE
        error = pipeline.get_bus().timed_pop_filtered(gst.SECOND, gst.MessageType.ERROR)
        assert error is not None
        assert "Only one opksink" in error.parse_error()[0].message
    finally:
        release_pipeline(pipeline, gst)

    for stop_on_removal in (False, True):
        with ExitStack() as reservations:
            ports, _ = reserve_ports(reservations, len(port_properties))
            pipeline = gst.parse_launch(
                "videotestsrc name=source ! opkinfer name=shared-model ! opksink name=sink"
                if stop_on_removal else
                "bin.( name=first-group videotestsrc name=source ! opkinfer name=shared-model ! identity ) ! "
                "bin.( name=second-group identity name=source ! opkinfer name=shared-model ! identity name=output ) ! "
                "opksink name=sink"
            )
            model_parent = pipeline if stop_on_removal else pipeline.get_by_name("second-group")
            model = model_parent.get_by_name("shared-model")
            model.set_property("infer-id", "edit-canonical-stage")
            sink = pipeline.get_by_name("sink")
            for name, port in zip(port_properties, ports):
                sink.set_property(name, port)
        session = Soup.Session()
        reports = [[], []]
        replies = [[], []]
        stopped = Event()
        removal_started = Event()
        finish_removal = Event()
        try:
            assert pipeline.set_state(gst.State.READY) != gst.StateChangeReturn.FAILURE
            sockets = []

            def receive(_websocket, _kind, data, index):
                message = json.loads(data.get_data())
                if message.get("type") in ("model_edit_session", "control_error"):
                    replies[index].append(message)
                elif "pipeline_state" in message:
                    reports[index].append(message)

            for index in range(len(reports)):
                websocket = connect_websocket(session, sink.get_property("ctrl-port"))
                websocket.connect("message", receive, index)
                sockets.append(websocket)
            wait_for(lambda: all(reports), "both browser snapshots")
            stage_ids = {model["stageId"] for model in reports[0][-1]["models"]}
            assert stage_ids == ({"edit-canonical-stage"} if stop_on_removal
                                 else {"shared-model", "edit-canonical-stage"})
            target_name = "shared-model" if stop_on_removal else "second-group/shared-model"
            if not stop_on_removal:
                assert {item["element_name"] for item in reports[0][-1]["models"]} == {
                    "first-group/shared-model", "second-group/shared-model"}
                first = pipeline.get_by_name("first-group").get_by_name("shared-model")
                sockets[0].send_text(json.dumps({"type": "model_toggle", "name": target_name}))
                wait_for(lambda: not model.props.active, "qualified second model toggle")
                assert first.props.active
                sockets[0].send_text(json.dumps({"type": "model_toggle", "name": "shared-model"}))
                sockets[0].send_text(json.dumps({"type": "model_toggle", "name": "first-group/shared-model"}))
                wait_for(lambda: not first.props.active, "qualified first model toggle")
                assert not model.props.active, "ambiguous bare name toggled a sibling"
            editor = reports[0][-1]["model_editor"]
            group_ids = [group["id"] for group in editor["modelGroups"]]
            assert len(set(group_ids)) == len(group_ids), "Nested groups must have distinct IDs"
            request = {"type": "model_edit", "action": "remove", "modelGroup": group_ids[-1],
                       "name": target_name, "configurationId": editor["configurationId"]}

            def request_session(index, active=True):
                replies[index].clear()
                sockets[index].send_text(json.dumps({"type": "model_edit_session", "active": active}))
                if active:
                    wait_for(lambda: replies[index], "edit session response")
                    return replies[index][-1]

            # Raw edits cannot bypass Edit Pipeline, and only one browser can own the editor.
            sockets[1].send_text(json.dumps(request))
            wait_for(lambda: replies[1], "edit without ownership rejected")
            assert replies[1][-1]["type"] == "control_error"
            assert request_session(0)["active"]
            denied = request_session(1)
            assert not denied["active"] and "another session" in denied["error"]
            active = model.get_property("active")
            for blocked in (request, {"type": "model_toggle", "name": "shared-model"},
                            {"type": "model_inputs", "name": "shared-model", "bindings": []},
                            {"type": "change_pipeline_state", "state": "PLAYING"}):
                replies[1].clear()
                sockets[1].send_text(json.dumps(blocked))
                wait_for(lambda: replies[1], "non-owner command rejected")
                assert replies[1][-1]["type"] == "control_error"
            assert model_parent.get_by_name("shared-model") == model
            assert model.get_property("active") == active
            assert pipeline.get_state(0)[1] == gst.State.READY
            assert not reports[0][-1]["pipeline_state"]["error"], "Rejection affected the owner"

            # A different tab cannot release the owner; Discard and disconnect do release it.
            request_session(1, False)
            assert not request_session(1)["active"]
            request_session(0, False)
            wait_for(lambda: not reports[0][-1]["model_editor"]["editing"], "discard releases ownership")
            assert request_session(1)["active"]
            sockets[1].close(1000, "done")
            wait_for(lambda: sockets[1].get_state() == Soup.WebsocketState.CLOSED, "owner disconnect")
            wait_for(lambda: not reports[0][-1]["model_editor"]["editing"], "disconnect releases ownership")
            assert request_session(0)["active"]

            def observe_removal(_parent, element):
                if element != model:
                    return
                if stop_on_removal:
                    # Let periodic status reporting overlap the removal callback.
                    sleep(REPORT_SETTLE_SECONDS)
                    pipeline.set_state(gst.State.NULL)
                    stopped.set()
                else:
                    removal_started.set()
                    finish_removal.wait(EDIT_CALLBACK_TIMEOUT_SECONDS)

            model_parent.connect("element-removed", observe_removal)
            reports[0].clear()
            sockets[0].send_text(json.dumps(request))
            if stop_on_removal:
                wait_for(stopped.is_set, "shutdown from model removal")
                assert pipeline.get_state(0)[1] == gst.State.NULL
            else:
                try:
                    wait_for(removal_started.is_set, "model removal callback")
                    wait_for(lambda: any(report["pipeline_state"]["busy"] for report in reports[0]),
                             "snapshot during model removal")
                    assert reports[0][-1]["model_editor"]["configurationId"] == request["configurationId"], (
                        "The configuration ID must not advance before publishing the edited group"
                    )
                finally:
                    finish_removal.set()
                wait_for(lambda: any(
                    report["model_editor"]["configurationId"] > request["configurationId"] and
                    not report["pipeline_state"]["busy"] for report in reports[0]
                ), "model removal")
                assert model_parent.get_by_name("shared-model") is None
                assert pipeline.get_by_name("first-group").get_by_name("shared-model") is not None
                source = model_parent.get_by_name("source").get_static_pad("src")
                assert source.get_peer() == model_parent.get_by_name("output").get_static_pad("sink")
                remaining_models = reports[0][-1]["models"]
                assert len(remaining_models) == 1 and remaining_models[0]["modelGroup"] == group_ids[0]
                assert [group["id"] for group in reports[0][-1]["model_editor"]["modelGroups"]] == group_ids
                request_session(0, False)
                wait_for(lambda: not reports[0][-1]["model_editor"]["editing"], "save releases ownership")
            for websocket in sockets:
                if websocket.get_state() == Soup.WebsocketState.OPEN:
                    websocket.close(1000, "done")
            wait_for(lambda: all(websocket.get_state() == Soup.WebsocketState.CLOSED for websocket in sockets),
                     "editor connections closed")
        finally:
            finish_removal.set()
            session.abort()
            release_pipeline(pipeline, gst)


def check_model_registration(session, pipeline, gst):
    """Check registration events and their model reports through the control socket."""
    sink = pipeline.get_by_name("sink")
    websocket = connect_websocket(session, sink.get_property("ctrl-port"))
    reports = []

    def receive_models(_socket, _kind, data):
        message = json.loads(data.get_data())
        if "models" in message:
            reports.append(message["models"])

    websocket.connect("message", receive_models)
    pad = sink.get_static_pad("sink")
    provided = [
        {"payloadType": "open_perception_kit.metadata.BoxDetections",
         "producerId": producer}
        for producer in ("first/output", "second/output")
    ]
    required = [{"consumerId": "consumer", "inputId": "input",
                 "payloadType": "open_perception_kit.metadata.ObjectEmbeddings",
                 "producerId": "embed/output"}]
    try:
        # Missing required names must not create records.
        for fields in ({}, {"model-name": "Custom"}):
            registration = gst.Structure.new_empty("opk-model-register")
            for name, value in fields.items():
                registration.set_value(name, value)
            pad.send_event(gst.Event.new_custom(gst.EventType.CUSTOM_DOWNSTREAM_OOB, registration))

        registration = gst.Structure.new_empty("opk-model-register")
        for name, value in {
            "model-name": "YoloV11", "element-name": "reported-model", "active": True,
            "display-name": "YOLOv11n", "task": "Object detection", "runtime": "ONNX",
        }.items():
            registration.set_value(name, value)
        field_names = {"payloadType": "payload-type", "producerId": "producer-id",
                       "consumerId": "consumer-id", "inputId": "input-id"}
        registration_text = registration.to_string().removesuffix(";")
        for field, entries in (("provided-outputs", provided), ("required-inputs", required)):
            structures = []
            for entry in entries:
                output = gst.Structure.new_empty("opk-output")
                for name, value in entry.items():
                    output.set_value(field_names[name], value)
                structures.append(json.dumps(output.to_string()))
            registration_text += f", {field}=(structure){{{', '.join(structures)}}}"
        registration, _ = gst.Structure.from_string(registration_text + ";")
        pad.send_event(gst.Event.new_custom(gst.EventType.CUSTOM_DOWNSTREAM_OOB, registration))
        wait_for(lambda: reports and reports[-1] and reports[-1][0]["name"] == "YoloV11",
                 "registered model metadata")
        assert reports[-1] == [{
            "name": "YoloV11", "element_name": "reported-model", "active": True,
            "displayName": "YOLOv11n", "task": "Object detection", "runtime": "ONNX",
            "providedOutputs": provided, "requiredInputs": required, "availableInputs": [],
            "inputPorts": [{"port": "roi", "supported": False, "reason": "element-unavailable"}],
        }]

        # Malformed lists are ignored; absent metadata stays absent in the wire report.
        malformed = gst.Structure.new_empty("opk-model-register")
        for name, value in {
            "model-name": "Custom", "element-name": "reported-model",
            "provided-outputs": "not-a-string-vector",
        }.items():
            malformed.set_value(name, value)
        malformed.set_value("required-inputs", GObject.Value(GObject.TYPE_STRV, []))
        pad.send_event(gst.Event.new_custom(gst.EventType.CUSTOM_DOWNSTREAM_OOB, malformed))
        wait_for(lambda: reports and reports[-1] and reports[-1][0]["name"] == "Custom",
                 "model registration with malformed lists")
        assert reports[-1] == [{
            "name": "Custom", "element_name": "reported-model", "active": False,
            "providedOutputs": [], "requiredInputs": [], "availableInputs": [],
            "inputPorts": [{"port": "roi", "supported": False, "reason": "element-unavailable"}],
        }]
    finally:
        websocket.close(1000, "done")


def check_filter_target_replacement(session, pipeline, gst):
    sink = pipeline.get_by_name("sink")
    client = connect_websocket(session, sink.get_property("ctrl-port"))
    targets = []
    replies = []

    def receive(_, kind, data):
        message = json.loads(data.get_data())
        targets.extend(t for t in message.get("inputFilterTargets", []) if t["element"] == "chosen")
        if message.get("type") == "set_detection_filter":
            replies.append(message)

    client.connect("message", receive)

    def disable_filter(target):
        replies.clear()
        client.send_text(json.dumps({"type": "set_detection_filter", "targetId": target["targetId"],
                                     "memberId": "input", "script": "", "params": {}}))
        wait_for(lambda: replies, "filter reply")
        return replies[0]

    try:
        original = gst.ElementFactory.make("opktracker", "chosen")
        pipeline.add(original)
        assert pipeline.get_by_name("chosen") == original
        wait_for(lambda: targets, "original tracker")
        old_target = targets[-1]
        pipeline.remove(original)
        assert pipeline.get_by_name("chosen") is None
        replacement = gst.ElementFactory.make("opktracker", "chosen")
        pipeline.add(replacement)
        assert pipeline.get_by_name("chosen") == replacement
        assert "no longer available" in disable_filter(old_target)["error"]
        wait_for(lambda: targets[-1]["targetId"] != old_target["targetId"], "replacement tracker")
        assert targets[-1]["path"] == old_target["path"]
        assert targets[-1]["memberIds"] == old_target["memberIds"] == ["input"]
        assert "error" not in disable_filter(targets[-1])
    finally:
        client.close(1000, "done")


def check_messages():
    gi.require_version("Soup", "3.0")
    from gi.repository import Soup

    plugin, endpoint, inference_plugin, test_op, *extra_plugins = sys.argv[1:]
    if endpoint == "runtime-logs-empty":
        os.environ["OPK_LOG_LEVEL"] = "0"
        os.environ["OPK_LOG_TARGETS"] = "none"
    elif endpoint == "runtime-logs":
        os.environ["OPK_LOG_LEVEL"] = "5"
        os.environ["OPK_LOG_TARGETS"] = "none"
        ctypes.CDLL(test_op)
    gst = load_gstreamer_plugins([Path(path) for path in (plugin, inference_plugin, *extra_plugins)])
    port_properties = PORT_PROPERTIES
    with ExitStack() as reservations:
        ports, _ = reserve_ports(reservations, len(port_properties))
        pipeline = gst.parse_launch(
            "videotestsrc is-live=true ! "
            "video/x-raw,format=I420,width=160,height=120,framerate=5/1 ! "
            "decodebin name=decoder ! opksink name=sink"
        )
        sink = pipeline.get_by_name("sink")
        for name, port in zip(port_properties, ports):
            sink.set_property(name, port)
    if endpoint == "control":
        class Model(gst.Bin):
            active = GObject.Property(type=bool, default=False)
            input_bindings = GObject.Property(type=str, default="[]")

        pipeline.add(Model(name="model"))
        pipeline.add(Model(name="dependent-model"))
    session = Soup.Session()
    try:
        assert pipeline.set_state(gst.State.PLAYING) != gst.StateChangeReturn.FAILURE
        assert pipeline.get_state(5 * gst.SECOND)[1] == gst.State.PLAYING
        if endpoint == "control":
            check_model_registration(session, pipeline, gst)
            check_control(session, pipeline, gst)
        elif endpoint == "filter-targets":
            check_filter_target_replacement(session, pipeline, gst)
        elif endpoint == "runtime-logs":
            check_runtime_logs(session, pipeline, gst)
        elif endpoint == "runtime-logs-empty":
            check_empty_runtime_replay(session, pipeline)
        else:
            check_webrtc(session, pipeline, gst)
    finally:
        session.abort()
        release_pipeline(pipeline, gst)

    if endpoint == "control":
        check_model_edit_lifecycle(gst, port_properties)


if __name__ == "__main__":
    check_messages()
