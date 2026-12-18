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


"""Report microphone availability through the control WebSocket."""

from contextlib import ExitStack
import json
from pathlib import Path
import sys

from opksink_configured_ports_test import PORT_PROPERTIES, reserve_ports
from opksrc_signaling_test import connect, wait_for
from pipeline_test_utils import load_gstreamer_plugins, release_pipeline
from gi.repository import Soup


def main():
    gst = load_gstreamer_plugins([Path(path) for path in sys.argv[1:]])
    session = Soup.Session()
    pipeline = gst.parse_launch(
        "videotestsrc is-live=true ! video/x-raw,format=BGRA ! opksink name=sink"
    )
    nested = gst.Bin.new("nested")
    pipeline.add(nested)
    microphone = gst.ElementFactory.make("opksrc", "arbitrary-name")
    sink = pipeline.get_by_name("sink")
    with ExitStack() as reservations:
        ports, _ = reserve_ports(reservations, len(PORT_PROPERTIES))
        for name, port in zip(PORT_PROPERTIES, ports):
            sink.set_property(name, port)
    try:
        assert pipeline.set_state(gst.State.READY) != gst.StateChangeReturn.FAILURE
        for present in (False, True, False):
            if present:
                nested.add(microphone)
            elif microphone.get_parent() is not None:
                nested.remove(microphone)
            messages = []
            websocket = connect(session, sink.get_property("ctrl-port"))

            def receive_status(_socket, _kind, data):
                message = json.loads(data.get_data())
                if "pipeline_state" in message:
                    messages.append(message)

            websocket.connect("message", receive_status)
            wait_for(lambda: messages, "Initial control status")
            assert messages[-1]["pipeline_state"]["microphone"] is present, messages
            websocket.close(1000, "done")
            wait_for(lambda: websocket.get_state() == Soup.WebsocketState.CLOSED,
                     "Control socket closed")
    finally:
        session.abort()
        release_pipeline(pipeline, gst)


if __name__ == "__main__":
    main()
