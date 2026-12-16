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

"""Start the checkout's network namespace before configuring browser-facing ports."""

import json
import os
import shlex
import subprocess
import sys
from pathlib import Path
from string import Template
from tempfile import NamedTemporaryFile

DEFAULT_RELAY_MIN = 49000
RELAY_PORT_COUNT = 51
LAST_PORT = 65535
DEFAULT_LISTENER = 3478
TURN_TEMPLATE = Path(__file__).resolve().parents[2] / ".devcontainer/docker-compose.devcont.turn.yaml.in"
AUTOMATIC_SLOTS = 10
PORT_STRIDE = 100
WEB_UI_BASE_PORT = 9099
BASE_HOST_PORTS = {
    "web_ui": WEB_UI_BASE_PORT, "ssh": 2022, "docs": 3003, "plain_docs": 8080,
    "signaling": 8000, "control": 8001, "metadata_ws": 8002, "microphone": 8003,
    "runtime_logs": 18005, "metadata_tcp": 7001,
}


def write_private(path, contents):
    with NamedTemporaryFile(mode="w", dir=path.parent, suffix=".tmp", delete=False) as temporary:
        temporary.write(contents)
    Path(temporary.name).replace(path)


def export_turn_overrides(project, selected=""):
    selection = Path(".cache") / f"{project}.env-file"
    env_file = selected or (selection.read_text() if selection.exists() else "")
    # A generated IP in the default .env belongs to a previous launch. Detect it afresh.
    keys = ["OPK_WEBRTC_TURN_MIN_PORT", "OPK_WEBRTC_TURN_MAX_PORT",
            "OPK_WEBRTC_TURN_USERNAME", "OPK_WEBRTC_TURN_CREDENTIAL"]
    if env_file:
        keys.append("WEBRTC_HOST_IP")
    service = {"image": "coturn/coturn", "environment": keys}
    source = env_file or (".env" if Path(".env").exists() else os.devnull)
    config = subprocess.check_output(
        ["docker", "compose", "--env-file", source, "-p", project, "-f", "-", "config", "--format", "json"],
        input=json.dumps({"services": {"coturn": service}}), text=True,
    )
    values = json.loads(config)["services"]["coturn"]["environment"]
    # Older initializers wrote the slot-one bounds to .env. Keep explicit overrides.
    legacy_bounds = {
        "OPK_WEBRTC_TURN_MIN_PORT": str(DEFAULT_RELAY_MIN),
        "OPK_WEBRTC_TURN_MAX_PORT": str(DEFAULT_RELAY_MIN + RELAY_PORT_COUNT - 1),
    }
    if not env_file and all(key in os.environ or values.get(key) == port for key, port in legacy_bounds.items()):
        for key in legacy_bounds:
            if key not in os.environ:
                values.pop(key, None)
    if env_file:
        print(f"export OPK_COMPOSE_ENV_FILE={shlex.quote(env_file)}")
    for key in keys:
        if values.get(key):
            print(f"export {key}={shlex.quote(values[key])}")


def compose_literal(value):
    return json.dumps(value.replace("$", "$$"))


def preferred_slot(running):
    value = os.environ.get("OPK_PORT_SLOT")
    active = None
    if running:
        port = published_ports(running).get("OPK_PUBLISHED_PORT_9999")
        if port is None:
            raise SystemExit("Running relay has no published Web UI port. Stop the checkout before restarting.")
        offset, remainder = divmod(int(port) - WEB_UI_BASE_PORT, PORT_STRIDE)
        if offset < 0 or remainder:
            raise SystemExit(f"Running relay has unexpected Web UI port {port}. Stop the checkout before restarting.")
        active = offset + 1
    if value is None:
        return active
    if not value.isascii() or not value.isdecimal() or int(value) < 1:
        raise SystemExit(f"Invalid port slot {value!r}. Set OPK_PORT_SLOT to a positive integer.")
    requested = int(value)
    if active and active != requested:
        raise SystemExit(f"Stop this checkout before moving it to port slot {requested}.")
    return requested


def turn_username():
    return os.environ.get("OPK_WEBRTC_TURN_USERNAME") or "test"


def turn_credential():
    return os.environ.get("OPK_WEBRTC_TURN_CREDENTIAL") or "test123"


def slot_network(template, slot, relay_name):
    offset = (slot - 1) * PORT_STRIDE
    ports = {name: base + offset for name, base in BASE_HOST_PORTS.items()}
    listener = DEFAULT_LISTENER + offset
    try:
        minimum = int(os.environ.get("OPK_WEBRTC_TURN_MIN_PORT", DEFAULT_RELAY_MIN + offset))
        maximum = int(os.environ.get("OPK_WEBRTC_TURN_MAX_PORT", minimum + RELAY_PORT_COUNT - 1))
    except ValueError:
        raise SystemExit("TURN relay ports must be integers.") from None
    if max(*ports.values(), listener) > LAST_PORT or not 0 < minimum <= maximum <= LAST_PORT:
        raise SystemExit(f"Port slot {slot} or its TURN relay range exceeds the valid port range.")
    relay = template.safe_substitute(
        ports, relay_name=relay_name, relay_min=minimum, relay_max=maximum, listener=listener,
        turn_user=compose_literal("--user=" + turn_username() + ":" + turn_credential()),
        external_ip=compose_literal("--external-ip=" + os.environ.get("WEBRTC_HOST_IP", "")),
    )
    return relay, listener, minimum, maximum


def relay_compose_command(project):
    env_file = Path(os.environ.get("OPK_COMPOSE_ENV_FILE", ".env")).resolve()
    return ["docker", "compose", "--env-file", str(env_file), "-p", project, "-f", "-"]


def start_network(project, relay_name):
    template = Template(TURN_TEMPLATE.read_text())
    preferred = preferred_slot(running_relay(project))
    slots = [preferred] if preferred else range(1, AUTOMATIC_SLOTS + 1)
    if preferred and preferred > AUTOMATIC_SLOTS:
        print(f"Warning: automatic port selection covers slots 1–{AUTOMATIC_SLOTS} only. "
              f"Trying manual slot {preferred} once.", file=sys.stderr)
    compose = relay_compose_command(project)
    for slot in slots:
        relay, listener, minimum, maximum = slot_network(template, slot, relay_name)
        # Docker reserves the entire slot, including the TURN range, before we advertise it.
        result = subprocess.run(
            [*compose, "up", "-d", "--no-deps", "coturn"],
            input=relay, text=True, stderr=subprocess.PIPE, cwd=".devcontainer",
        )
        if result.returncode == 0:
            return relay, listener, minimum, maximum
        if not any(error in result.stderr.lower() for error in (
            "already allocated", "address already in use", "ports are not available",
        )):
            sys.stderr.write(result.stderr)
            raise SystemExit(result.returncode)
        if preferred:
            sys.stderr.write(result.stderr)
            raise SystemExit(f"Port slot {slot} is busy. Free its ports or set OPK_PORT_SLOT to a different slot.")
        print(f"Port slot {slot} is busy: {result.stderr.strip().splitlines()[-1]}", file=sys.stderr)
    raise SystemExit(f"All {AUTOMATIC_SLOTS} automatic port slots are busy. "
                     "More checkouts can run with OPK_PORT_SLOT set to a free manual slot.")


def running_relay(project):
    relay_id = subprocess.check_output(
        ["docker", "ps", "--no-trunc", "--filter", f"label=com.docker.compose.project={project}",
         "--filter", "label=com.docker.compose.service=coturn",
         "--filter", "label=com.docker.compose.oneoff=False", "--format", "{{.ID}}"], text=True,
    ).strip()
    if not relay_id:
        return None
    return json.loads(subprocess.check_output(["docker", "inspect", relay_id]))[0]


def published_ports(relay):
    bindings = relay["NetworkSettings"]["Ports"]
    return {
        f"OPK_PUBLISHED_PORT_{port.split('/')[0]}": addresses[0]["HostPort"]
        for port, addresses in bindings.items() if port.endswith("/tcp") and addresses
    }


def matches_network(container, relay_id, environment):
    settings = json.loads(subprocess.check_output(["docker", "inspect", container]))[0]
    return (settings["HostConfig"]["NetworkMode"] == f"container:{relay_id}"
            and all(f"{key}={value}" in settings["Config"]["Env"] for key, value in environment.items()))


def report_network(project, ports, *, ssh):
    # Commit the dotenv selection only after Docker has accepted the requested network.
    selected = os.environ.get("OPK_COMPOSE_ENV_FILE")
    selection = Path(".cache") / f"{project}.env-file"
    if selected and (not selection.exists() or selection.read_text() != selected):
        write_private(selection, selected)

    print(f"Published endpoints for {Path.cwd()}")
    for label, key in (("OPK browser", "9999"), ("Documentation", "3003"), ("Plain HTML", "8080")):
        port = ports.get(f"OPK_PUBLISHED_PORT_{key}")
        if port:
            print(f"  {label}: http://localhost:{port}")
    if ssh:
        print(f"  SSH: ssh -p {ports['OPK_PUBLISHED_PORT_2222']} dev@localhost")


def main(project, service, kind, relay_name, existing_dev=""):
    overlay = Path(f".devcontainer/docker-compose.{kind}.network.yaml")
    relay, listener, minimum, maximum = start_network(project, relay_name)
    running = running_relay(project)
    if not running:
        raise SystemExit("TURN container exited during startup")
    environment = published_ports(running)
    environment["WEBRTC_HOST_IP"] = os.environ["WEBRTC_HOST_IP"]
    environment.update(
        OPK_WEBRTC_TURN_PORT=str(listener),
        OPK_WEBRTC_TURN_USERNAME=turn_username(),
        OPK_WEBRTC_TURN_CREDENTIAL=turn_credential(),
    )
    if existing_dev and not matches_network(existing_dev, running["Id"], environment):
        # VS Code can restart a stopped container without applying a changed Compose config.
        subprocess.run(["docker", "rm", "-f", existing_dev], check=True)
    app = f"\n  {service}:\n    network_mode: service:coturn\n    restart: 'no'\n    environment:\n"
    write_private(overlay, relay + app + "".join(f"      {key}: {compose_literal(value)}\n"
                                                 for key, value in environment.items()))
    print(f"TURN listener {environment['WEBRTC_HOST_IP']}:{listener}, "
          f"relay {minimum}-{maximum}")
    report_network(project, environment, ssh=service == "opk-dev")


def print_running_endpoints(project, container):
    # Empty output means the configuration differs. A failed inspection aborts the caller.
    running = running_relay(project)
    if not running:
        return
    ports = published_ports(running)
    slot = preferred_slot(running)
    if not matches_network(container, running["Id"], {**ports, "WEBRTC_HOST_IP": os.environ["WEBRTC_HOST_IP"]}):
        return

    relay, *_ = slot_network(Template(TURN_TEMPLATE.read_text()), slot, running["Name"].lstrip("/"))
    # Compare the same interpolated service specification that Compose used at startup.
    _, service_hash = subprocess.check_output(
        [*relay_compose_command(project), "config", "--hash", "coturn"], input=relay, text=True, cwd=".devcontainer",
    ).split()
    if service_hash == running["Config"]["Labels"]["com.docker.compose.config-hash"]:
        report_network(project, ports, ssh=True)


if __name__ == "__main__":
    try:
        if sys.argv[1] == "--export-turn-overrides":
            export_turn_overrides(*sys.argv[2:])
            sys.exit(0)

        status = sys.argv[1] == "--running-endpoints"
        project, *arguments = sys.argv[2:] if status else sys.argv[1:]
        if status:
            print_running_endpoints(project, *arguments)
        else:
            main(project, *arguments)
    except subprocess.CalledProcessError as error:
        sys.exit(error.returncode)
