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

"""Run CLI regressions with OPK_TEST_DOCKER_HOST pointing to a disposable Docker daemon."""

from contextlib import redirect_stderr
import importlib.util
import io
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest
from unittest.mock import Mock, patch

ROOT = Path(__file__).resolve().parents[2]
MANAGER = ROOT / "scripts/container-manager.py"
spec = importlib.util.spec_from_file_location("container_manager", MANAGER)
manager = importlib.util.module_from_spec(spec)
spec.loader.exec_module(manager)


class CleanupTest(unittest.TestCase):
    def test_docker_hub_spellings(self):
        for name in ("sample:local", "library/sample:local", "docker.io/library/sample:local"):
            with self.subTest(name=name):
                self.assertEqual(manager.familiar_image_ref(name), "sample:local")
        self.assertEqual(manager.familiar_image_ref("registry:5000/library/sample"), "registry:5000/library/sample")

    def test_interrupt_after_confirmation(self):
        main = Mock(is_relay=False, state="running")
        stderr = io.StringIO()
        with patch.multiple(manager, confirm=lambda *_: True, remove_containers=Mock(side_effect=KeyboardInterrupt)):
            with redirect_stderr(stderr), self.assertRaises(SystemExit) as stopped:
                manager.preview_cleanup(None, "fixture", [main], [("checkout", [main])])
        self.assertEqual(stopped.exception.code, 130)
        self.assertIn("Cleanup interrupted", stderr.getvalue())


@unittest.skipUnless(os.environ.get("OPK_TEST_DOCKER_HOST"), "requires a disposable Docker daemon")
class DockerCleanupTest(unittest.TestCase):
    def setUp(self):
        env = dict(os.environ, DOCKER_HOST=os.environ["OPK_TEST_DOCKER_HOST"])
        env.pop("DOCKER_CONTEXT", None)
        self.env = env

    def docker(self, *args, stdin=None):
        return subprocess.check_output(["docker", *args], env=self.env, input=stdin, text=True).strip()

    def cli(self, *args, stdin=None):
        return subprocess.check_output([MANAGER, *args], env=self.env, input=stdin, text=True)

    def image(self, reference):
        return json.loads(self.docker("image", "inspect", reference))[0]

    def containers(self):
        return set(self.docker("ps", "-aq", "--no-trunc").split())

    def cleanup(self, *args):
        self.addCleanup(subprocess.run, ["docker", *args], env=self.env,
                        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def create(self, command, *args):
        container = self.docker(command, "--stop-timeout", "1", *args)
        self.cleanup("rm", "-f", container)
        return container

    def clean_folder(self, folder):
        group = re.search(r"^\[(\d+)\] " + re.escape(str(folder)) + "$", self.cli("--list"), re.MULTILINE)
        self.assertIsNotNone(group, folder)
        return self.cli(stdin=f"{group[1]} +images\n\nq\n")

    def check_quick_start(self):
        project = subprocess.check_output(["bash", "-c", 'source scripts/private/workspace-name.sh; get_compose_project_name opk-dev'],
                                          cwd=ROOT, text=True).strip()
        owned = set(self.docker("ps", "-aq", "--no-trunc", "--filter",
                    f"label=com.docker.compose.project={project}").split())
        self.assertTrue(owned)
        self.assertEqual(self.containers(), owned, "expected only the real quick-start checkout on this runner")
        base = f"{project}-build-base:latest"
        image = self.image(base)
        self.clean_folder(ROOT)
        self.assertFalse(self.containers())
        self.check_tag_after_cleanup(base, image)

    def check_tag_after_cleanup(self, tag, image):
        tags = self.docker("image", "ls", "--format", "{{.Repository}}:{{.Tag}}").splitlines()
        can_pin = (image.get("Descriptor") or {}).get("digest") == image["Id"]
        self.assertEqual(tag in tags, not can_pin, tag)

    def test_workspace_cleanup(self):
        if os.environ.get("OPK_TEST_QUICK_START") == "1":
            self.check_quick_start()
        self.assertFalse(self.containers(), "run this test on a disposable daemon with no other containers")
        busybox = "busybox:1.36"
        application = "opk-fixture-app:local"
        foreign_base = "opk-fixture-a-build-base:latest"
        owned_base = "opk-fixture-b-build-base:latest"
        relay_tag = "coturn/coturn:fixture"
        alias = "open-perception-kit-dev:fixture"
        active = "opk-fixture-a-build-base:active"
        fixture_tags = {application, foreign_base, owned_base, relay_tag, alias, active}
        existing_tags = self.docker("image", "ls", "--format", "{{.Repository}}:{{.Tag}}").splitlines()
        self.assertFalse(fixture_tags.intersection(existing_tags), "fixture tags already exist")
        for tag in fixture_tags:
            self.cleanup("image", "rm", tag)

        self.docker("run", "--rm", "--network", "none", busybox, "true")
        control = self.create("run", "-d", "--name", "fixture-unrelated", "--network", "none", busybox, "sleep", "600")
        self.docker("tag", busybox, alias)
        self.docker("tag", busybox, relay_tag)
        self.assertNotIn("fixture-unrelated", self.cli("--list"))
        with tempfile.TemporaryDirectory() as directory:
            build = Path(directory)
            (build / "Dockerfile").write_text(
                f"FROM {busybox} AS opk-build-base\nENV OPK_PYTHON_RUNTIME_VENV=/opt/opk-venvs/python-ops-runtime\n")
            override = {"services": {"opk-build-base": {"image": owned_base, "build": {"context": directory}}}}
            self.docker("compose", "-p", "opk-fixture-b", "-f", str(ROOT / ".devcontainer/compose.devcont.yaml"), "-f", "-",
                        "build", "opk-build-base", stdin=json.dumps(override))
            self.docker("build", "-t", application, "-",
                        stdin=f"FROM {busybox}\nENV OPK_PYTHON_RUNTIME_VENV=/opt/opk-venvs/python-ops-runtime\n")
            self.docker("build", "-t", foreign_base, "-", stdin=f"FROM {busybox}\nLABEL purpose=independent\n")

        def launch(project, folder, *options, image=application):
            return self.create("run", "-d", "--label", f"com.docker.compose.project={project}", "--label",
                               "com.docker.compose.config-hash=fixture", "--label", "com.docker.compose.service=opk-dev",
                               "-v", f"{folder}:/work:ro", *options, image, "sleep", "600")

        folder_a, folder_b = "/fixture/a", "/Users/example/fixture-b"
        relay = self.create("run", "-d", "--network", "none", "--label", "com.docker.compose.project=opk-fixture-b",
                            "--label", "com.docker.compose.config-hash=fixture", "--label",
                            f"com.docker.compose.project.working_dir={folder_b}/.devcontainer", relay_tag, "sleep", "600")
        main_a = launch("opk-fixture-a", folder_a, "--network", f"container:{relay}")
        main_b = launch("opk-fixture-b", "/host_mnt" + folder_b, "--network", "none", "--label",
                        f"com.docker.compose.project.working_dir={folder_b}/.devcontainer", image="library/" + application)
        custom = self.create("create", "--name", "fixture-custom-venv", "-v", f"{folder_a}:/work:ro", "-e",
                             "OPK_PYTHON_RUNTIME_VENV=/review-runtime", application, "true")
        control_image = self.image(busybox)["Id"]
        uncertain = self.create("create", "--name", "fixture-id-launch", control_image, "true")
        listing = self.cli("--list")
        self.assertIn("fixture-custom-venv", listing)
        self.assertIn("fixture-id-launch", listing.split("Possible OPK containers")[1])
        self.assertEqual(self.containers(), {control, uncertain, main_a, main_b, custom, relay})
        shared, foreign, base = (self.image(tag) for tag in (application, foreign_base, owned_base))

        self.clean_folder(folder_a)
        self.assertEqual(self.containers(), {control, uncertain, main_b, relay})
        for tag, image in ((application, shared), (foreign_base, foreign), (owned_base, base)):
            self.assertEqual(self.image(tag)["Id"], image["Id"])

        self.cli(stdin="a +images\n\nq\n")
        self.assertEqual(self.containers(), {control, uncertain})
        self.assertEqual(self.docker("inspect", "--format", "{{.State.Running}}", control), "true")
        self.assertEqual(self.image(alias)["Id"], control_image)
        self.assertEqual(self.image(foreign_base)["Id"], foreign["Id"])
        self.check_tag_after_cleanup(application, shared)
        self.check_tag_after_cleanup(owned_base, base)

        # Move a confirmed tag after the manager's last inspect, before the engine processes rm.
        self.docker("tag", foreign_base, active)
        docker = manager.docker

        def republish(*args, **kwargs):
            if args[:2] == ("image", "rm"):
                self.docker("tag", busybox, active)
            return docker(*args, **kwargs)

        messages = []
        with patch.dict(os.environ, self.env, clear=True), patch.object(manager, "docker", republish):
            manager.remove_images({foreign["Id"]: [active]}, messages)
        self.assertTrue(any(active in message for message in messages), messages)
        self.assertEqual(self.image(foreign_base)["Id"], foreign["Id"])
        if (foreign.get("Descriptor") or {}).get("digest") == foreign["Id"]:
            self.assertEqual(self.image(active)["Id"], control_image)
        else:
            self.assertEqual(self.image(active)["Id"], foreign["Id"])


if __name__ == "__main__":
    unittest.main()
