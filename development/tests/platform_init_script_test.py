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

import json
import os
import re
import runpy
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock, patch


REPOSITORY_ARGUMENT = Path(sys.argv[1]) if len(sys.argv) > 1 else None
REPOSITORY_ROOT = (
    REPOSITORY_ARGUMENT.resolve()
    if REPOSITORY_ARGUMENT is not None and REPOSITORY_ARGUMENT.is_dir()
    else Path(__file__).resolve().parents[2]
)
PLATFORM_INIT_PATH = ".devcontainer/platform_init.sh"
CURRENT_IP = "192.0.2.20"
STALE_IP = "192.0.2.10"
COMPOSE_LABEL = "com.docker.compose."

FAKE_DOCKER = r'''#!/usr/bin/env python3
import json
import os
import re
import sys
from pathlib import Path

arguments = sys.argv[1:]
state_path = Path(os.environ["OPK_PLATFORM_INIT_TEST_STATE"])
state = json.loads(state_path.read_text(encoding="utf-8"))
with Path(os.environ["OPK_PLATFORM_INIT_TEST_LOG"]).open("a", encoding="utf-8") as log:
    log.write(json.dumps(arguments) + "\n")
command = arguments[0]
failure = state.get("failure")
if (failure == command and (
    command != "ps" or any(value in arguments for value in ("--all", "-a"))
)) or (
    command == "inspect"
    and ".State.Running" in arguments[arguments.index("--format") + 1]
    and failure == "inspect-running-" + arguments[-1]
):
    print("Simulated Docker " + failure + " failure", file=sys.stderr)
    sys.exit(1)

containers = state["containers"]
if command == "compose":
    workspace = Path(arguments[arguments.index("-f") + 1])
    print(json.dumps({"name": workspace.read_text().splitlines()[0].removeprefix("name: ")}))
elif command == "ps":
    filters = [arguments[i + 1] for i, value in enumerate(arguments) if value == "--filter"]
    template = arguments[arguments.index("--format") + 1]
    for container_id, container in containers.items():
        if not container["running"] and not any(value in arguments for value in ("--all", "-a")):
            continue
        selected = True
        for value in filters:
            assert value.startswith("label="), value
            label, separator, expected = value[6:].partition("=")
            actual = container["labels"].get(label)
            if actual is None or (separator and actual != expected):
                selected = False
        if selected:
            output = template.replace("{{.ID}}", container_id)
            output = re.sub(
                r'{{\s*\.Label "([^"]+)"\s*}}',
                lambda match: container["labels"].get(match.group(1), ""),
                output,
            )
            assert "{{" not in output, output
            print(output)
elif command == "inspect":
    template = arguments[arguments.index("--format") + 1]
    container = containers[arguments[-1]]
    if ".Config.Labels" in template:
        label = re.search(r'"([^"]+)"', template).group(1)
        print(container["labels"].get(label, ""))
    elif ".Config.Env" in template:
        print("\n".join(container["env"]))
    elif ".Config.Cmd" in template:
        print("\n".join(container["cmd"]))
    elif ".HostConfig.RestartPolicy.Name" in template:
        print(container["restart"])
    elif ".State.Running" in template:
        print(str(container["running"]).lower())
    else:
        raise AssertionError("Unsupported inspect template: " + template)
elif command in ("rm", "stop", "start", "update"):
    for container_id in (value for value in arguments[1:] if not value.startswith("-")):
        if command == "rm":
            del containers[container_id]
        elif command == "stop":
            containers[container_id]["running"] = False
        elif command == "start":
            containers[container_id]["running"] = True
        else:
            assert "--restart=no" in arguments, arguments
            containers[container_id]["restart"] = "no"
    state_path.write_text(json.dumps(state), encoding="utf-8")
else:
    raise AssertionError("Unsupported Docker command: " + repr(arguments))
'''


class PlatformInitScriptTests(unittest.TestCase):
    def setUp(self) -> None:
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.temporary_root = Path(temporary.name)
        self.checkout = self.temporary_root / "checkout with spaces"
        (self.checkout / ".devcontainer").mkdir(parents=True)
        (self.checkout / "scripts/private").mkdir(parents=True)
        shutil.copy2(
            REPOSITORY_ROOT / PLATFORM_INIT_PATH,
            self.checkout / PLATFORM_INIT_PATH,
        )
        for helper in ("scripts/private/workspace-name.sh", ".devcontainer/docker-compose.devcont.macos-cache.yaml",
                       ".devcontainer/docker-compose.devcont.wayland.yaml"):
            shutil.copy2(REPOSITORY_ROOT / helper, self.checkout / helper)
        (self.checkout / "scripts/private/workspace-network.py").write_text(
            "import os, sys\n"
            "if sys.argv[1] == '--export-turn-overrides':\n"
            "    from pathlib import Path\n"
            "    selection = Path('.cache') / (sys.argv[2] + '.env-file')\n"
            "    if selection.exists():\n"
            "        assert selection.read_text() == os.environ['OPK_TEST_SELECTED_FILE']\n"
            "        print('export WEBRTC_HOST_IP=' + os.environ['OPK_TEST_RESOLVED_IP'])\n"
            "else:\n"
            "    print('Starting checkout network', sys.argv[4])\n", encoding="utf-8"
        )

        scripts = {
            "dev-init.sh": "exit 0\n",
            "generate-hf-download-cachebust.sh": "echo test-cachebust\n",
            "detect-webrtc-host-ip.sh": (
                'echo called >> "$OPK_PLATFORM_INIT_TEST_DETECTOR_LOG"\n'
                f"echo {CURRENT_IP}\n"
            ),
        }
        for name, contents in scripts.items():
            script = self.checkout / "scripts/private" / name
            script.write_text("#!/bin/sh\n" + contents, encoding="utf-8")
            script.chmod(0o755)
        for name in (".env", ".devcontainer/.env", "devices.env"):
            (self.checkout / name).write_text(
                f"WEBRTC_HOST_IP={STALE_IP}\nOPK_TEST_SENTINEL=preserve\n",
                encoding="utf-8",
            )

        self.bin_dir = self.temporary_root / "fake-bin"
        self.bin_dir.mkdir()
        docker = self.bin_dir / "docker"
        docker.write_text(FAKE_DOCKER, encoding="utf-8")
        docker.chmod(0o755)
        self.state_path = self.temporary_root / "docker-state.json"
        self.log_path = self.temporary_root / "docker-invocations.jsonl"
        self.detector_log = self.temporary_root / "detector-invocations"
        workspace_hash = subprocess.run(
            ["git", "hash-object", "--stdin"],
            input=str(self.checkout),
            capture_output=True,
            text=True,
            check=True,
        ).stdout.strip()[:8]
        self.project = f"opk-dev-checkout-with-spaces-{workspace_hash}"
        self.container_name = f"opk-checkout-with-spaces-{workspace_hash}"
        self.relay_name = f"opk-checkout-with-spaces-turn-{workspace_hash}"

    def container(
        self,
        service: str,
        ip: str | None = STALE_IP,
        *,
        running: bool = True,
        restart: str = "unless-stopped",
        oneoff: bool = False,
        project: str | None = None,
        working_dir: Path | None = None,
        compose_file: str = "compose.devcont.yaml",
    ) -> dict[str, object]:
        return {
            "labels": {
                COMPOSE_LABEL + "project": project or self.project,
                COMPOSE_LABEL + "service": service,
                COMPOSE_LABEL + "oneoff": str(oneoff),
                COMPOSE_LABEL + "project.config_files": str(
                    self.checkout / ".devcontainer" / compose_file
                ),
                COMPOSE_LABEL + "project.working_dir": str(
                    working_dir or self.checkout / ".devcontainer"
                ),
            },
            "running": running,
            "env": ["OPK_TEST_SENTINEL=preserve"]
            + ([f"WEBRTC_HOST_IP={ip}"] if service == "opk-dev" and ip is not None else []),
            "cmd": (
                ["--listening-port=3478"]
                + ([f"--external-ip={ip}"] if ip is not None else [])
                if service == "coturn"
                else ["sleep", "infinity"]
            ),
            "restart": restart,
        }

    def set_containers(
        self,
        containers: dict[str, dict[str, object]],
        *,
        failure: str | None = None,
    ) -> None:
        self.state_path.write_text(
            json.dumps({"containers": containers, "failure": failure}),
            encoding="utf-8",
        )
        self.log_path.unlink(missing_ok=True)

    def run_init(
        self,
        *,
        service: str = "opk-dev",
        turn: str = "enabled",
        kind: str = "devcont",
        cleanup: bool = True,
        explicit_ip: str | None = None,
    ) -> subprocess.CompletedProcess[str]:
        environment = os.environ.copy()
        for name in (
            "WEBRTC_HOST_IP",
            "COMPOSE_PROJECT_NAME",
            "OPK_COMPOSE_ENV_FILE",
            "OPK_DEV_CONTAINER_NAME",
            "HF_DOWNLOAD_CACHEBUST",
            "OPK_WEBRTC_TURN_MIN_PORT",
            "OPK_WEBRTC_TURN_MAX_PORT",
        ):
            environment.pop(name, None)
        environment.update(
            {
                "PATH": f"{self.bin_dir}{os.pathsep}{environment['PATH']}",
                "OPK_PLATFORM_INIT_TEST_STATE": str(self.state_path),
                "OPK_PLATFORM_INIT_TEST_LOG": str(self.log_path),
                "OPK_PLATFORM_INIT_TEST_DETECTOR_LOG": str(self.detector_log),
                "OPK_BUILD_BASE_IMAGE": "test-build-base",
            }
        )
        if explicit_ip is not None:
            environment["WEBRTC_HOST_IP"] = explicit_ip
        arguments = [service, "disabled", turn, kind]
        if cleanup:
            arguments.append("vscode")
        return subprocess.run(
            ["bash", str(self.checkout / PLATFORM_INIT_PATH), *arguments],
            cwd=self.temporary_root,
            env=environment,
            capture_output=True,
            text=True,
            check=False,
        )

    def containers(self) -> dict[str, dict[str, object]]:
        return json.loads(self.state_path.read_text(encoding="utf-8"))["containers"]

    def invocations(self, command: str) -> list[list[str]]:
        if not self.log_path.exists():
            return []
        return [
            arguments
            for line in self.log_path.read_text(encoding="utf-8").splitlines()
            if (arguments := json.loads(line))[0] == command
        ]

    def assert_removed(self, *container_ids: str) -> None:
        removals = self.invocations("rm")
        self.assertEqual(
            sorted(
                value
                for call in removals
                for value in call[1:]
                if not value.startswith("-")
            ),
            sorted(container_ids),
        )
        for call in removals:
            self.assertIn("-f", call)
            self.assertFalse(any("v" in value for value in call[1:] if value.startswith("-")))

    def test_relay_binding_retries_only_automatic_slots(self) -> None:
        network = runpy.run_path(str(REPOSITORY_ROOT / "scripts/private/workspace-network.py"))
        bind = network["start_network"]
        bounds = {"OPK_WEBRTC_TURN_MIN_PORT": "49000", "OPK_WEBRTC_TURN_MAX_PORT": "49050"}
        config = json.dumps({"services": {"coturn": {"environment": bounds}}})
        with (patch.dict(os.environ, {}, clear=True), patch.object(subprocess, "check_output", return_value=config),
              patch("builtins.print") as export):
            network["export_turn_overrides"](self.project)
            export.assert_not_called()
            network["export_turn_overrides"](self.project, "turn.env")
            for key, port in bounds.items():
                export.assert_any_call(f"export {key}={port}")
        conflict = subprocess.CompletedProcess([], 1, stderr="port is already allocated")
        success = subprocess.CompletedProcess([], 0, stderr="")
        with (patch.dict(os.environ, {}, clear=True), patch.object(subprocess, "check_output", return_value=""),
              patch.object(subprocess, "run", side_effect=[conflict, success]) as launch):
            relay, listener, minimum, maximum = bind(self.project, self.relay_name)
            self.assertEqual(launch.call_count, 2)
            self.assertEqual((listener, minimum, maximum), (3578, 49100, 49150))
            self.assertIn("49100-49150:49100-49150/udp", relay)
            self.assertIn(f'container_name: "{self.relay_name}"', relay)
            self.assertIn('restart: "no"', relay)
            self.assertIn("9199:9999", relay)
            self.assertIn("2122:2222", relay)
        with (patch.dict(os.environ, {}, clear=True), patch.object(subprocess, "check_output", return_value=""),
              patch.object(subprocess, "run", return_value=conflict) as launch):
            with self.assertRaisesRegex(SystemExit, "All 10 automatic port slots are busy"):
                bind(self.project, self.relay_name)
            self.assertEqual(launch.call_count, network["AUTOMATIC_SLOTS"])
            self.assertIn("9099:9999", launch.call_args_list[0].kwargs["input"])
        with (patch.dict(os.environ, {"OPK_PORT_SLOT": "21", "OPK_WEBRTC_TURN_MIN_PORT": "52000"}, clear=True),
              patch.object(subprocess, "check_output", return_value=""),
              patch.object(subprocess, "run", return_value=success) as launch):
            relay, listener, minimum, maximum = bind(self.project, self.relay_name)
            self.assertEqual(launch.call_count, 1)
            self.assertEqual((listener, minimum, maximum), (5478, 52000, 52050))
            self.assertIn("11099:9999", relay)

        running = {"NetworkSettings": {"Ports": {"9999/tcp": [{"HostPort": "9199"}]}}}
        with patch.dict(os.environ, {}, clear=True):
            self.assertEqual(network["preferred_slot"](running), 2)
        with patch.dict(os.environ, OPK_PORT_SLOT="1"):
            with self.assertRaisesRegex(SystemExit, "Stop this checkout"):
                network["preferred_slot"](running)

    def test_dev_replacement_waits_for_an_accepted_relay(self) -> None:
        network = runpy.run_path(str(REPOSITORY_ROOT / "scripts/private/workspace-network.py"))
        main = network["main"]
        arguments = (self.project, "opk-dev", "devcont", self.relay_name, "existing-dev")
        with patch.dict(main.__globals__, start_network=Mock(side_effect=SystemExit("invalid slot"))), \
                patch.object(subprocess, "run") as docker:
            with self.assertRaisesRegex(SystemExit, "invalid slot"):
                main(*arguments)
            docker.assert_not_called()

        for matches in (True, False):
            with self.subTest(matches=matches), patch.dict(
                main.__globals__, start_network=Mock(return_value=("services:", 3478, 49000, 49050)),
                running_relay=Mock(return_value={"Id": "new-relay"}), published_ports=Mock(return_value={}),
                matches_network=Mock(return_value=matches), write_private=Mock(), report_network=Mock(),
            ), patch.dict(os.environ, WEBRTC_HOST_IP=CURRENT_IP), patch.object(subprocess, "run") as docker:
                main(*arguments)
                if matches:
                    docker.assert_not_called()
                else:
                    docker.assert_called_once_with(["docker", "rm", "-f", "existing-dev"], check=True)

    def test_no_existing_pair_needs_no_removal_or_policy_update(self) -> None:
        self.set_containers({})
        completed = self.run_init()
        self.assertEqual(completed.returncode, 0, completed.stderr)
        self.assert_removed()
        self.assertEqual(self.invocations("update"), [])
        self.assertEqual(self.invocations("start"), [])

    def test_oneoff_containers_are_excluded_from_pair_reconciliation(self) -> None:
        for service in ("opk-dev", "coturn"):
            for running in (True, False):
                with self.subTest(service=service, running=running):
                    containers = {
                        "dev-current": self.container("opk-dev", CURRENT_IP, restart="no"),
                        "turn-current": self.container("coturn", CURRENT_IP, restart="no"),
                        "oneoff": self.container(service, STALE_IP, running=running, oneoff=True),
                    }
                    self.set_containers(containers)
                    completed = self.run_init()
                    self.assertEqual(completed.returncode, 0, completed.stderr)
                    self.assert_removed()
                    self.assertEqual(self.containers(), containers)
                    for command in ("stop", "start", "update"):
                        self.assertEqual(self.invocations(command), [])

    def test_matching_pair_is_kept_and_only_legacy_policies_are_updated(self) -> None:
        for dev_restart, turn_restart, expected_updates in (
            ("no", "no", []),
            ("unless-stopped", "unless-stopped", ["dev-current", "turn-current"]),
            ("no", "unless-stopped", ["turn-current"]),
        ):
            with self.subTest(dev_restart=dev_restart, turn_restart=turn_restart):
                self.set_containers(
                    {
                        "dev-current": self.container(
                            "opk-dev", CURRENT_IP, restart=dev_restart
                        ),
                        "turn-current": self.container(
                            "coturn", CURRENT_IP, restart=turn_restart
                        ),
                    }
                )
                completed = self.run_init()
                self.assertEqual(completed.returncode, 0, completed.stderr)
                self.assert_removed()
                self.assertEqual(self.invocations("start"), [])
                updates = self.invocations("update")
                self.assertEqual(
                    sorted(
                        value
                        for call in updates
                        for value in call[1:]
                        if not value.startswith("-")
                    ),
                    expected_updates,
                )
                for call in updates:
                    self.assertIn("--restart=no", call)
                self.assertEqual(set(self.containers()), {"dev-current", "turn-current"})
                self.assertTrue(
                    all(item["restart"] == "no" for item in self.containers().values())
                )

    def test_stopped_relay_is_reconciled_by_network_setup(self) -> None:
        self.set_containers({
            "dev-current": self.container("opk-dev", CURRENT_IP),
            "turn-current": self.container("coturn", CURRENT_IP, running=False),
        })
        completed = self.run_init()
        self.assertEqual(completed.returncode, 0, completed.stderr)
        self.assertIn(f"Starting checkout network {self.relay_name}", completed.stdout)
        workspace = self.checkout / ".devcontainer/docker-compose.devcont.workspace.yaml"
        self.assertIn(f"container_name: {self.container_name}\n", workspace.read_text())
        self.assert_removed()

    def test_other_projects_working_directories_and_services_are_untouched(self) -> None:
        other_directory = self.temporary_root / "other checkout"
        other_directory.mkdir()
        cases = {
            "wrong-working-directory": {
                "dev-other": self.container("opk-dev", working_dir=other_directory),
                "turn-other": self.container("coturn", working_dir=other_directory),
            },
            "other-project": {
                "dev-other": self.container("opk-dev", project="other-project", working_dir=other_directory),
                "turn-other": self.container("coturn", project="other-project", working_dir=other_directory),
            },
            "rich": {
                "dev-rich": self.container(
                    "opk-dev-rich", compose_file="docker-compose.rich.yaml"
                ),
                "turn-rich": self.container(
                    "coturn", compose_file="docker-compose.rich.yaml"
                ),
            },
            "other-service": {"unrelated": self.container("unrelated")},
        }
        for name, containers in cases.items():
            with self.subTest(name=name):
                self.set_containers(containers)
                completed = self.run_init()
                self.assertEqual(completed.returncode, 0, completed.stderr)
                self.assertEqual(self.containers(), containers)
                self.assert_removed()
                self.assertEqual(self.invocations("update"), [])
                self.assertEqual(self.invocations("stop"), [])
                self.assertEqual(self.invocations("start"), [])

    def test_reconciliation_only_applies_to_vscode_turn_launch(self) -> None:
        for arguments in (
            {"turn": "disabled"}, {"cleanup": False}, {"service": "opk-dev-rich"},
            {"service": "opk-dev-rich", "kind": "rich"},
        ):
            with self.subTest(arguments=arguments):
                workspace = self.checkout / ".devcontainer/docker-compose.devcont.workspace.yaml"
                workspace.unlink(missing_ok=True)
                containers = {
                    "dev-current": self.container("opk-dev"),
                    "turn-current": self.container("coturn"),
                }
                self.set_containers(containers)
                completed = self.run_init(**arguments)
                self.assertEqual(completed.returncode, 0, completed.stderr)
                self.assertEqual(self.containers(), containers)
                self.assert_removed()
                self.assertEqual(self.invocations("update"), [])
                self.assertEqual(self.invocations("start"), [])

    def test_explicit_ip_is_used_for_reconciliation_and_env_without_detection(self) -> None:
        explicit_ip = "198.51.100.7"
        self.set_containers(
            {
                "dev-current": self.container("opk-dev", explicit_ip, restart="no"),
                "turn-current": self.container("coturn", explicit_ip, restart="no"),
            }
        )
        completed = self.run_init(explicit_ip=explicit_ip)
        self.assertEqual(completed.returncode, 0, completed.stderr)
        self.assert_removed()
        self.assertEqual(self.invocations("update"), [])
        self.assertFalse(self.detector_log.exists())
        for name in (".env", ".devcontainer/.env", "devices.env"):
            self.assertNotIn(
                f"WEBRTC_HOST_IP={explicit_ip}\n",
                (self.checkout / name).read_text(encoding="utf-8"),
            )

        env_file = self.checkout / ".env"
        ip_expression = "WEBRTC_HOST_IP=${LAN_IP}"
        env_file.write_text(ip_expression + "\n", encoding="utf-8")
        containers = self.containers()
        (self.checkout / ".cache" / f"{self.project}.env-file").write_text(str(env_file), encoding="utf-8")
        self.set_containers(containers)
        with patch.dict(os.environ, {"OPK_TEST_SELECTED_FILE": str(env_file), "OPK_TEST_RESOLVED_IP": explicit_ip}):
            completed = self.run_init()
        self.assertEqual(completed.returncode, 0, completed.stderr)
        self.assertEqual(self.containers(), containers)
        self.assertFalse(self.detector_log.exists())
        self.assertIn(ip_expression, env_file.read_text(encoding="utf-8").splitlines())

    def test_docker_discovery_inspection_removal_and_update_failures_are_fatal(self) -> None:
        for command in ("ps", "inspect", "update"):
            with self.subTest(command=command):
                ip = CURRENT_IP if command == "update" else STALE_IP
                self.set_containers(
                    {
                        "dev-current": self.container("opk-dev", ip),
                        "turn-current": self.container("coturn", ip),
                    },
                    failure=command,
                )
                completed = self.run_init()
                self.assertNotEqual(completed.returncode, 0, completed.stdout)
                self.assertIn(f"Simulated Docker {command} failure", completed.stderr)

        # Reconnect must distinguish an inspection error from a confirmed stale pair.
        network = REPOSITORY_ROOT / "scripts/private/workspace-network.py"
        self.set_containers({"relay": self.container("coturn", CURRENT_IP)}, failure="inspect")
        reconnect = subprocess.run(
            [sys.executable, str(network), "--running-endpoints", self.project, self.container_name],
            cwd=self.checkout, capture_output=True, text=True,
            env={**os.environ, "PATH": f"{self.bin_dir}{os.pathsep}{os.environ['PATH']}",
                 "OPK_PLATFORM_INIT_TEST_STATE": str(self.state_path),
                 "OPK_PLATFORM_INIT_TEST_LOG": str(self.log_path)},
        )
        self.assertNotEqual(reconnect.returncode, 0)
        self.assertIn("Simulated Docker inspect failure", reconnect.stderr)
        self.assertFalse(self.invocations("rm"))


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
