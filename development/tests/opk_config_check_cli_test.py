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
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


class OpkConfigCheckCliTest(unittest.TestCase):
    executable: Path
    repository_root: Path

    @classmethod
    def setUpClass(cls) -> None:
        cls.executable = Path(sys.argv[1]).resolve()
        cls.repository_root = Path(sys.argv[2]).resolve()

    def run_cli(self, *args: str) -> subprocess.CompletedProcess[str]:
        environment = dict(os.environ) | {
            "OPK_LOG_LEVEL": "3",
            "OPK_LOG_TARGETS": "stderr",
        }
        return subprocess.run(
            [str(self.executable), *args],
            check=False,
            capture_output=True,
            env=environment,
            text=True,
        )

    def test_help_is_written_to_stdout(self) -> None:
        result = self.run_cli("--help")

        self.assertEqual(result.returncode, 0)
        self.assertIn("Usage:", result.stdout)
        self.assertEqual(result.stderr, "")

    def test_invocation_error_is_written_to_stderr(self) -> None:
        result = self.run_cli()

        self.assertEqual(result.returncode, 2)
        self.assertEqual(result.stdout, "")
        self.assertIn("E: opk-config-check:", result.stderr)
        self.assertIn("--root is required", result.stderr)
        self.assertIn("Usage:", result.stderr)
        self.assertTrue(result.stderr.endswith("\n"))

    def test_validation_failure_is_written_to_stderr(self) -> None:
        with tempfile.TemporaryDirectory() as temporary_directory:
            root = Path(temporary_directory)
            shutil.copytree(
                self.repository_root / "config/schemas",
                root / "config/schemas",
            )
            for name in ("invalid", "bad\nmodel"):
                model_dir = root / "config/models" / name
                model_dir.mkdir(parents=True)
                (model_dir / "model.json").write_text("{}")
            (root / "config/opchains").mkdir(parents=True)
            (root / "config/pipelines").mkdir(parents=True)

            result = self.run_cli("--root", str(root))

            self.assertEqual(result.returncode, 1)
            self.assertEqual(result.stdout, "")
            self.assertIn(
                "E: config/models/invalid/model.json",
                result.stderr,
            )
            self.assertEqual(len(result.stderr.splitlines()), 2)
            self.assertIn(r"config/models/bad\nmodel/model.json", result.stderr)
            self.assertTrue(result.stderr.endswith("\n"))

    def test_version_compatibility_for_each_contract(self) -> None:
        PATCH_REVISION_INCREMENT = 1
        sources = {
            "models/model.json": ("models/yolo26n-320/model.json", "model.schema.json"),
            "opchains/opchain.json": ("models/yolo26n-320/opchain.json", "opchain.schema.json"),
            "opchains/opchain-audio.json": ("models/silero-vad/opchain.json", "opchain.schema.json"),
            "pipelines/demo.json": ("pipelines/yolo26n-320.json", "pipeline.schema.json"),
        }
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            shutil.copytree(self.repository_root / "config/schemas", root / "config/schemas")
            for name in ("models", "opchains", "pipelines"):
                (root / "config" / name).mkdir()
            for target, (source, schema) in sources.items():
                path = root / "config" / target
                document = json.loads((self.repository_root / "config" / source).read_text())
                schema_major = {"pipeline.schema.json": "v1", "model.schema.json": "v2",
                                "opchain.schema.json": "v3"}[schema]
                supported_version = json.loads((root / "config/schemas" / schema_major / schema).read_text())[
                    "x-opk-supported-version"]
                supported_major_minor, supported_patch = supported_version.rsplit(".", 1)
                patch_variant = f"{supported_major_minor}.{int(supported_patch) + PATCH_REVISION_INCREMENT}"
                for version in (supported_version, patch_variant, "1.0.0", "1.0.37", "2.1.0", "2.4.2", "3.1.0", "0.9.0", "2.0.0"):
                    with self.subTest(target=target, version=version):
                        document["version"] = version
                        path.write_text(json.dumps(document))
                        result = self.run_cli("--root", str(root))
                        if version.split(".")[0] != supported_version.split(".")[0]:
                            self.assertEqual(result.returncode, 1, result.stdout)
                            self.assertIn("incompatible descriptor major", result.stderr)
                        else:
                            self.assertEqual(result.returncode, 0, result.stderr)
                            if version.rsplit(".", 1)[0] != supported_major_minor:
                                self.assertIn("W:", result.stderr)
                                self.assertIn("minor version differs", result.stderr)
                                self.assertIn(target + ":/version", result.stderr)
                            else:
                                self.assertEqual(result.stderr, "")
                path.unlink()

    def test_python_payload_names_are_checked_without_loading_a_script(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            shutil.copytree(self.repository_root / "config/schemas", root / "config/schemas")
            for name in ("models", "opchains", "pipelines"):
                (root / "config" / name).mkdir()
            path = root / "config/opchains/opchain.json"
            for field in ("providedOutputs", "requiredInputs"):
                for payload, accepted in (
                    ("open_perception_kit.metadata.BoxDetections", True),
                    ("open_perception_kit.metadata.Classifications", True),
                    ("open_perception_kit.metadata.NotAPayload", False),
                    ("open_perception_kit.metadata.ImageSpace", False),
                ):
                    with self.subTest(field=field, payload=payload):
                        entry = {"payloadType": payload}
                        if field == "requiredInputs":
                            entry["inputId"] = "input"
                        path.write_text(json.dumps({"version": "3.0.0", "name": "payload-preflight",
                                                    "description": "Validate payload names before loading Python",
                                                    "ops": [{"id": "opk-python-ops/postprocess/PythonScript", "attributes": {
                                                        "script": str(root / "not-installed.py"), field: [entry]}}]}))
                        result = self.run_cli("--root", str(root))
                        self.assertEqual(result.returncode, 0 if accepted else 1, result.stderr)
                        if not accepted:
                            self.assertIn(f"/ops/0/attributes/{field}/0/payloadType", result.stderr)
                            self.assertIn("opchain.v3.python-payload-type", result.stderr)
                            self.assertIn(payload, result.stderr)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
