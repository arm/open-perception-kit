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

"""Configured ports, concurrent pipelines, and retry after a failed startup."""

from contextlib import ExitStack
import errno
import os
from pathlib import Path
import random
import socket
import sys
from urllib.error import HTTPError
from urllib.request import Request, urlopen

from pipeline_test_utils import load_gstreamer_plugins, release_pipeline

PORT_PROPERTIES = ("http-port", "ws-port", "ctrl-port", "runtime-log-port")


def make_pipeline(gst, ports):
    http, ws, ctrl, runtime_log = ports
    return gst.parse_launch(
        "videotestsrc is-live=true ! "
        "video/x-raw,format=I420,width=160,height=120,framerate=5/1 ! "
        f"opksink name=sink http-port={http} ws-port={ws} ctrl-port={ctrl} "
        f"runtime-log-port={runtime_log}"
    )


def start_pipeline(gst, pipeline):
    if pipeline.set_state(gst.State.PLAYING) == gst.StateChangeReturn.FAILURE:
        message = pipeline.get_bus().pop_filtered(gst.MessageType.ERROR)
        if message is None:
            raise AssertionError("Pipeline startup failed without a bus error")
        error, debug = message.parse_error()
        raise AssertionError(f"{message.src.get_name()}: {error.message}; {debug}")


def reserve_ports(reservations, count):
    # Linux integration tests hand these sockets off to servers, including restarts.
    # Keep them out of the client auto-bind range so outgoing connections cannot
    # steal a reserved server port between closing its reservation and binding it.
    low, high = map(int, Path("/proc/sys/net/ipv4/ip_local_port_range").read_text().split())
    first = max(1024, int(Path("/proc/sys/net/ipv4/ip_unprivileged_port_start").read_text()))
    candidates = list(range(first, low)) + list(range(max(first, high + 1), 65536))
    random.shuffle(candidates)
    sockets = [reservations.enter_context(socket.socket()) for _ in range(count)]
    for listener in sockets:
        # Match the servers' wildcard bind and exclude clients on other interfaces.
        while candidates:
            try:
                listener.bind(("0.0.0.0", candidates.pop()))
                break
            except OSError as error:
                if error.errno != errno.EADDRINUSE:
                    raise
        else:
            raise OSError(errno.EADDRINUSE, "No free test port outside the client ephemeral range")
    return [listener.getsockname()[1] for listener in sockets], sockets


def check_endpoints(ports):
    http, ws, ctrl, runtime_log = ports
    with urlopen(f"http://127.0.0.1:{http}/opk-config.js", timeout=2) as response:
        config = response.read().decode()
    for field, port in (("wsPort", ws), ("ctrlPort", ctrl), ("runtimeLogPort", runtime_log)):
        expected = os.environ.get(f"OPK_PUBLISHED_PORT_{port}", port)
        assert f'"{field}":{expected}' in config
    try:
        urlopen(f"http://127.0.0.1:{http}/api/model-info?name=anything", timeout=2)
    except HTTPError as error:
        assert error.code == 404
    else:
        raise AssertionError("removed model-info endpoint still responds")
    with urlopen(f"http://127.0.0.1:{http}/opk-config.js", timeout=2) as response:
        assert response.read().decode() == config
    for port in (ws, ctrl, runtime_log):
        with socket.create_connection(("127.0.0.1", port), timeout=2):
            pass


def check_released_ports(ports):
    for port in ports:
        with socket.socket() as client:
            client.settimeout(2)
            assert client.connect_ex(("127.0.0.1", port)) == errno.ECONNREFUSED, port


def main() -> None:
    gst = load_gstreamer_plugins([Path(sys.argv[1])])
    defaults = gst.ElementFactory.make("opksink")
    assert defaults.get_property("runtime-log-port") == 8005
    spec = defaults.find_property("runtime-log-port")
    assert (spec.minimum, spec.maximum) == (1, 65535)
    port_count = len(PORT_PROPERTIES)
    pipelines = []
    try:
        # Hold distinct ports until both pipelines have been constructed.
        with ExitStack() as reservations:
            ports, _ = reserve_ports(reservations, 2 * port_count)
            port_sets = [ports[:port_count], ports[port_count:]]
            for pipeline_ports in port_sets:
                pipelines.append(make_pipeline(gst, pipeline_ports))

        for internal, published in zip(port_sets[0][1:], port_sets[1][1:]):
            os.environ[f"OPK_PUBLISHED_PORT_{internal}"] = str(published)
        host_ip = "192.0.2.20"
        turn_port = "3578"
        os.environ.update(WEBRTC_HOST_IP=host_ip, OPK_WEBRTC_TURN_PORT=turn_port)
        sink = pipelines[0].get_by_name("sink")
        sink.set_property("webrtc-stun-server", f"stun://{host_ip}:{turn_port}")
        for _ in range(2):
            for pipeline in pipelines:
                start_pipeline(gst, pipeline)
                assert pipeline.get_state(5 * gst.SECOND)[1] == gst.State.PLAYING
            for pipeline_ports in port_sets:
                check_endpoints(pipeline_ports)
            config_url = f"http://127.0.0.1:{port_sets[0][0]}/opk-config.js"
            for host, local in (("localhost", True), ("[::1]:9099", True), ("[2001:db8::1]:9099", False), (host_ip, False)):
                request = Request(config_url, headers={"Host": host})
                with urlopen(request, timeout=2) as response:
                    config = response.read().decode()
                assert f"stun:{host_ip}:{turn_port}" in config
                assert (f"stun:127.0.0.1:{turn_port}" in config) == local
            for pipeline in pipelines:
                release_pipeline(pipeline, gst)
            for pipeline_ports in port_sets:
                check_released_ports(pipeline_ports)

        # An unrelated pipeline must remain usable when another cannot start.
        for pipeline in pipelines:
            start_pipeline(gst, pipeline)

        # Listening endpoints cannot change until the element returns to NULL.
        for pipeline, ports in zip(pipelines, port_sets):
            sink = pipeline.get_by_name("sink")
            for name, candidate in (("host", "invalid-host"), ("http-port", 1),
                                    ("ws-port", 1), ("ctrl-port", 1), ("runtime-log-port", 1),
                                    ("metadata-port", 1), ("static-files", "/missing"),
                                    ("webrtc-stun-server", "stun://invalid-host:1"),
                                    ("webrtc-turn-server", "turn://invalid-host:1")):
                original = sink.get_property(name)
                sink.set_property(name, candidate)
                assert sink.get_property(name) == original, name
                warning = pipeline.get_bus().timed_pop_filtered(gst.SECOND, gst.MessageType.WARNING)
                assert warning is not None, name
                assert name in warning.parse_warning()[0].message
            check_endpoints(ports)

        # Keep the other pipeline running while this instance changes ports.
        for index, pipeline in enumerate(pipelines):
            assert pipelines[1 - index].get_state(0)[1] == gst.State.PLAYING
            with ExitStack() as reservations:
                new_ports, _ = reserve_ports(reservations, port_count)
                release_pipeline(pipeline, gst)
                check_released_ports(port_sets[index])
                check_endpoints(port_sets[1 - index])
                sink = pipeline.get_by_name("sink")
                for name, port in zip(PORT_PROPERTIES, new_ports):
                    sink.set_property(name, port)
            start_pipeline(gst, pipeline)
            assert pipeline.get_state(5 * gst.SECOND)[1] == gst.State.PLAYING
            check_endpoints(new_ports)
            port_sets[index] = new_ports

        # Failed HTTP startup must leave the other pipeline usable and allow retry.
        pipeline = pipelines[1]
        sink = pipeline.get_by_name("sink")
        for name, value in (("host", None), ("http-port", port_sets[0][0])):
            release_pipeline(pipeline, gst)
            original = sink.get_property(name)
            sink.set_property(name, value)
            assert pipeline.set_state(gst.State.READY) == gst.StateChangeReturn.FAILURE
            assert pipeline.get_bus().timed_pop_filtered(gst.SECOND, gst.MessageType.ERROR)
            assert pipelines[0].get_state(0)[1] == gst.State.PLAYING
            check_endpoints(port_sets[0])
            check_released_ports(port_sets[1])
            release_pipeline(pipeline, gst)
            sink.set_property(name, original)
            start_pipeline(gst, pipeline)
            assert pipeline.get_state(5 * gst.SECOND)[1] == gst.State.PLAYING
            check_endpoints(port_sets[1])

        for conflict in range(port_count):
            with ExitStack() as reservations:
                blocked_ports, sockets = reserve_ports(reservations, port_count)
                for index, listener in enumerate(sockets):
                    if index != conflict:
                        listener.close()
                blocked = make_pipeline(gst, blocked_ports)
                bus = blocked.get_bus()
                control_connections = []

                def on_startup_error(bus, message, ctrl_port):
                    if message.type == gst.MessageType.ERROR:
                        with socket.socket() as client:
                            client.settimeout(2)
                            control_connections.append(client.connect_ex(("127.0.0.1", ctrl_port)))
                    return gst.BusSyncReply.PASS

                if conflict == 0:
                    # Control commands must not be accepted before HTTP startup succeeds.
                    bus.set_sync_handler(on_startup_error, blocked_ports[2])
                try:
                    assert blocked.set_state(gst.State.READY) == gst.StateChangeReturn.FAILURE
                    message = bus.timed_pop_filtered(gst.SECOND, gst.MessageType.ERROR)
                    assert message is not None
                    if PORT_PROPERTIES[conflict] == "runtime-log-port":
                        error, _ = message.parse_error()
                        assert f"runtime logs={blocked_ports[conflict]}" in error.message
                    if conflict == 0:
                        assert control_connections == [errno.ECONNREFUSED], control_connections
                    # Rollback must release ports before the failed pipeline is destroyed.
                    check_released_ports([
                        port for index, port in enumerate(blocked_ports) if index != conflict
                    ])
                    for pipeline_ports in port_sets:
                        check_endpoints(pipeline_ports)
                    release_pipeline(blocked, gst)
                    sockets[conflict].close()
                    start_pipeline(gst, blocked)
                    assert blocked.get_state(5 * gst.SECOND)[1] == gst.State.PLAYING
                    check_endpoints(blocked_ports)
                finally:
                    bus.set_sync_handler(None, None)
                    release_pipeline(blocked, gst)
    finally:
        for pipeline in pipelines:
            release_pipeline(pipeline, gst)


if __name__ == "__main__":
    main()
