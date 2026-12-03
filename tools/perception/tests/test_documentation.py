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

"""Run the published examples and verify documentation in consumer packages."""

import importlib
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest.mock import patch
from urllib.parse import urlsplit

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
documentation = importlib.import_module("documentation")
packaging = importlib.import_module("package")

CONFIG = importlib.import_module("sdk_config").load_sdk_config()
SDK = CONFIG.generated_root


def example(page: str, language: str) -> str:
    text = (SDK / "docs" / page).read_text(encoding="utf-8")
    blocks = re.findall(rf"(?m)^```{language}\n([\s\S]*?)^```$", text)
    if len(blocks) != 1:
        raise AssertionError(f"Expected one runnable {language} example in {page}")
    return blocks[0]


def run(command: list[str], cwd: Path, **kwargs) -> subprocess.CompletedProcess:
    result = subprocess.run(command, cwd=cwd, check=False, text=True, capture_output=True, **kwargs)
    if result.returncode:
        raise RuntimeError(f"{command}:\n{result.stdout}\n{result.stderr}")
    return result


class DocumentationTests(unittest.TestCase):
    def test_snapshot_has_complete_reference_and_local_links(self):
        docs = SDK / "docs"
        manifest = json.loads((SDK / "open-perception-kit-manifest.json").read_text())
        reference = (docs / "reference.md").read_text()
        for payload in manifest["upstream_receipts"]["cpp"]["payloads"]:
            self.assertIn(f"`{payload['qualified_root_type']}`", reference)
            self.assertIn(f"`{payload['file_identifier']}`", reference)
        self.assertIn(CONFIG.python_package_version, reference)
        self.assertIn(CONFIG.cargo_package_version, reference)
        self.assertIn(CONFIG.flatbuffers_version, reference)
        self.assertEqual(
            {path.name for path in docs.glob("*.md")},
            {path.name for path in documentation.SOURCE_DIR.glob("*.md")},
        )
        for page in docs.glob("*.md"):
            text = page.read_text()
            self.assertNotRegex(text, r"@[A-Z_]+@|<!-- SDK_[A-Z_]+ -->")
            for match in documentation.LINK.finditer(documentation.FENCE.sub("", text)):
                link = urlsplit(match[2])
                if link.scheme or link.netloc:
                    continue
                target = (page.parent / link.path).resolve() if link.path else page
                self.assertTrue(target.is_file(), f"{page}: {match[2]}")
                if link.fragment:
                    headings = re.findall(r"(?m)^#+ (.+)$", target.read_text())
                    anchors = {re.sub(r"[^\w -]", "", heading.lower()).replace(" ", "-") for heading in headings}
                    self.assertIn(link.fragment, anchors, f"{page}: {match[2]}")

    def test_registry_readmes_have_no_relative_links(self):
        for directory in ("cpp", "python", "rust", "ts"):
            text = (SDK / directory / "README.md").read_text()
            self.assertNotIn("@SDK_VERSION@", text)
            self.assertFalse(text.startswith("---"))
            for match in documentation.LINK.finditer(documentation.FENCE.sub("", text)):
                self.assertTrue(urlsplit(match[2]).scheme, match[2])

    def test_link_rewriter_preserves_code_and_rejects_missing_sources(self):
        source = documentation.SOURCE_DIR / "index.md"
        code = "```text\n[unchanged](missing.md)\n```\n"
        self.assertEqual(documentation.rewrite_links(code, source), code)
        with self.assertRaisesRegex(RuntimeError, "Missing SDK documentation link"):
            documentation.rewrite_links("[missing](missing.md)", source)


class ConsumerExamples(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temporary = tempfile.TemporaryDirectory(prefix="opk-sdk-doc-tests-")
        cls.addClassCleanup(cls.temporary.cleanup)
        cls.root = Path(cls.temporary.name)
        # Generate semantic edge cases through the real SDK, not hand-built wire bytes.
        sys.path.insert(0, str(SDK / "python/src"))
        from open_perception_kit import sdk
        from open_perception_kit.packet import Envelope, decode
        from open_perception_kit.fb.open_perception_kit.metadata.BoxDetections import BoxDetectionsT
        original = (SDK / "docs/example.packet").read_bytes()
        (cls.root / "valid.packet").write_bytes(original)
        native = decode(original).get(BoxDetectionsT)
        assert native.layer.producer.instanceId == b"detector0"
        assert native.detections[0].classId == 3
        assert native.detections[0].box.space.width == 640
        empty = BoxDetectionsT(layer=native.layer, detections=[])
        for name, payloads in (("empty", [empty]), ("repeated", [native, native]), ("absent", [])):
            env = Envelope()
            for payload in payloads:
                env.add(payload)
            (cls.root / f"{name}.packet").write_bytes(env.serialize())
        (cls.root / "invalid.packet").write_bytes(b"not a packet")
        with patch.object(sdk, "SDK_VERSION", "999.0.0"):
            (cls.root / "incompatible.packet").write_bytes(decode(original).serialize())

    def check_reader(self, command, cwd, env=None):
        for name, expected in (("valid", 1), ("empty", 0), ("repeated", 2)):
            with self.subTest(packet=name):
                result = run([*command, str(self.root / f"{name}.packet"), "detector0"], cwd, env=env)
                self.assertEqual(result.stdout.strip(), f"{expected} detection(s)")
        for name, producer in (("invalid", "detector0"), ("incompatible", "detector0"),
                               ("absent", "detector0"), ("valid", "missing-producer")):
            with self.subTest(packet=name, producer=producer):
                result = subprocess.run(
                    [*command, str(self.root / f"{name}.packet"), producer], cwd=cwd,
                    env=env, capture_output=True, text=True, check=False,
                )
                self.assertNotEqual(result.returncode, 0)
                self.assertTrue(result.stderr.strip())

    def test_python_wheel_example_and_installed_reference(self):
        work = self.root / "python"
        shutil.copytree(SDK / "python", work / "source")
        wheel = packaging.build_perception_wheel(
            python=sys.executable, python_project=work / "source", wheel_dir=work / "wheels",
            name=CONFIG.public_name, version=CONFIG.python_package_version,
        )
        with zipfile.ZipFile(wheel) as archive:
            metadata = next(name for name in archive.namelist() if name.endswith(".dist-info/METADATA"))
            self.assertIn("# Python SDK", archive.read(metadata).decode())
            self.assertIn("open_perception_kit/docs/results.md", archive.namelist())
            self.assertEqual(archive.read("open_perception_kit/docs/example.packet"),
                             (SDK / "docs/example.packet").read_bytes())
        run([sys.executable, "-m", "pip", "install", "--no-deps", "--no-index",
             "--target", str(work / "installed"), str(wheel)], work)
        script = work / "read_results.py"
        script.write_text(example("python.md", "python"))
        self.check_reader([sys.executable, str(script)], work,
                          {**os.environ, "PYTHONPATH": str(work / "installed")})

    @unittest.skipUnless(shutil.which("cmake") and shutil.which("c++"), "CMake/C++ toolchain required")
    def test_cpp_cmake_example(self):
        work = self.root / "cpp"
        work.mkdir()
        (work / "read_results.cpp").write_text(example("cpp.md", "cpp"))
        (work / "CMakeLists.txt").write_text(example("cpp.md", "cmake"))
        run(["cmake", "-S", str(work), "-B", str(work / "build"), f"-DSDK={SDK}"], work)
        run(["cmake", "--build", str(work / "build")], work)
        self.check_reader([str(work / "build/read_results")], work)

    @unittest.skipUnless(shutil.which("cargo"), "Cargo required")
    def test_rust_example_and_crate_reference(self):
        work = self.root / "rust"
        (work / "src").mkdir(parents=True)
        shutil.copytree(SDK / "rust", work / "sdk", ignore=shutil.ignore_patterns("target", "Cargo.lock"))
        (work / "src/main.rs").write_text(example("rust.md", "rust"))
        (work / "Cargo.toml").write_text(
            '[package]\nname = "sdk-reader"\nversion = "0.0.0"\nedition = "2021"\n'
            '\n[dependencies]\nopen_perception_kit = { path = "sdk" }\n'
        )
        run(["cargo", "build", "--quiet"], work)
        listed = run(["cargo", "package", "--list", "--allow-dirty", "--manifest-path", "sdk/Cargo.toml"], work)
        self.assertIn("docs/results.md", listed.stdout.splitlines())
        self.assertIn("README.md", listed.stdout.splitlines())
        self.check_reader([str(work / "target/debug/sdk-reader")], work)

    @unittest.skipUnless(shutil.which("node") and shutil.which("npm"), "Node/npm required")
    def test_typescript_tarball_example_and_reference(self):
        work = self.root / "typescript"
        work.mkdir()
        archive = work / "sdk.tgz"
        packaging.write_deterministic_npm_package(SDK / "ts", archive)
        with tarfile.open(archive) as package:
            self.assertIn("package/README.md", package.getnames())
            self.assertIn("package/docs/results.md", package.getnames())
        cache = Path("/opt/opk-deps/open-perception-kit-artifacts")
        runtime = packaging.acquire_artifact(
            CONFIG.typescript_runtime, work,
            cache_dir=cache if cache.is_dir() else None,
        )
        run(["npm", "install", "--offline", "--ignore-scripts", "--no-audit", "--no-fund", str(runtime), str(archive)], work)
        script = work / "read-results.mjs"
        script.write_text(example("typescript.md", "javascript"))
        self.check_reader(["node", str(script)], work)


if __name__ == "__main__":
    unittest.main()
