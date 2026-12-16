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

"""Focused generated assessment API checks; run after owner regeneration."""
import importlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
SDK = ROOT / "generated/open_perception_kit"
FIXTURES = Path(__file__).with_name("fixtures")
sys.path.insert(0, str(ROOT / "tools/perception"))
generate = importlib.import_module("generate")


class AssessmentCompatibilityTests(unittest.TestCase):
    def test_raw_cpp_owner_factory_roundtrip(self):
        # Exercise the owner on fresh flatc output without regenerating the SDK.
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            shutil.copytree(SDK / "cpp", root / "cpp")
            schemas = ROOT / "schemas/perception/metadata"
            subprocess.run(["flatc", "--cpp", "--gen-object-api", "--scoped-enums",
                            "-o", str(root / "cpp/fb"),
                            str(schemas / "classifications.fbs"), str(schemas / "person_presences.fbs")], check=True)
            generate.preserve_cpp_assessment_factories(root)
            generate.preserve_cpp_verifier_api(root)
            binary = root / "assessment"
            subprocess.run(["c++", "-std=c++20", "-pthread", "-I", str(root / "cpp"),
                            str(FIXTURES / "assessment_compatibility.cpp"), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True)

    def test_cpp_typed_factories(self):
        with tempfile.TemporaryDirectory() as temp:
            binary = Path(temp) / "assessment"
            subprocess.run(["c++", "-std=c++20", "-pthread", "-I", str(SDK / "cpp"),
                            str(FIXTURES / "assessment_compatibility.cpp"), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True)

    def test_typescript_structural_construction(self):
        with tempfile.TemporaryDirectory() as temp:
            project = Path(temp) / "ts"
            shutil.copytree(SDK / "ts", project)
            modules = project / "node_modules"
            modules.mkdir(exist_ok=True)
            global_modules = Path(subprocess.check_output(["npm", "root", "--global"], text=True).strip())
            (modules / "flatbuffers").symlink_to(global_modules / "flatbuffers", target_is_directory=True)
            shutil.copyfile(FIXTURES / "assessment_compatibility.ts", project / "src/assessment_compatibility.ts")
            subprocess.run(["tsc", "--project", str(project / "tsconfig.json")], check=True)
            subprocess.run(["node", str(project / "dist/assessment_compatibility.js")], check=True)

    def test_rust_documented_args_migration(self):
        # Execute the authored migration example, rather than a second maintained copy.
        text = (ROOT / "docs/public/sdk/compatibility.md").read_text()
        examples = re.findall(r"(?m)^```rust\n([\s\S]*?)^```$", text)
        self.assertEqual(len(examples), 1)
        with tempfile.TemporaryDirectory() as temp:
            project = Path(temp) / "rust"
            shutil.copytree(SDK / "rust", project)
            (project / "tests/assessment_compatibility.rs").write_text(examples[0])
            artifact_dir = os.environ.get("OPK_SDK_ARTIFACT_DIR")
            importlib.import_module("package").prepare_rust_vendor(
                rust_root=project, workspace=Path(temp),
                config=importlib.import_module("sdk_config").load_sdk_config(),
                artifact_dir=Path(artifact_dir) if artifact_dir else None)
            subprocess.run(["cargo", "test", "--offline", "--test", "assessment_compatibility"],
                           cwd=project, check=True)

    def test_owner_transformations_fail_closed_on_unknown_shapes(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            cpp = root / "cpp/fb"
            cpp.mkdir(parents=True)
            (cpp / "classifications_generated.h").write_text("// changed factory shape\n")
            with self.assertRaisesRegex(RuntimeError, "shape changed"):
                generate.preserve_cpp_assessment_factories(root)
            ts = root / "ts/src/open_perception_kit/fb/open-perception-kit/metadata"
            ts.mkdir(parents=True)
            (ts / "classification.ts").write_text("// changed native object shape\n")
            with self.assertRaisesRegex(RuntimeError, "shape changed"):
                generate.preserve_typescript_assessment_objects(root)


if __name__ == "__main__":
    unittest.main()
