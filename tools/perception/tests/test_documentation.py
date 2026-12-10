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
    def test_public_markdown_is_readable_and_reference_matches(self):
        for page in documentation.SOURCE_DIR.glob("*.md"):
            text = page.read_text()
            self.assertNotRegex(text, r"@[A-Z_]+@|<!-- SDK_[A-Z_]+ -->")
            for match in documentation.LINK.finditer(documentation.FENCE.sub("", text)):
                link = urlsplit(match[2])
                if not link.scheme and not link.netloc and link.path:
                    self.assertTrue((page.parent / link.path).is_file(), f"{page}: {match[2]}")
        self.assertEqual((documentation.SOURCE_DIR / "reference.md").read_bytes(),
                         (SDK / "docs/reference.md").read_bytes())
        self.assertNotIn(documentation.SOURCE_DIR / "reference.md", documentation.authored_inputs())

    def test_site_stages_authored_markdown_without_an_sdk_snapshot(self):
        sys.path.insert(0, str(documentation.REPO_ROOT / "scripts/private"))
        site_generator = importlib.import_module("generate_docs")
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source = root / "repository/docs/public/sdk"
            source.mkdir(parents=True)
            text = "# SDK guide\n\nFresh prose, not yet copied into a package.\n"
            (source / "index.md").write_text(text)
            with patch.object(site_generator, "SOURCE", root / "repository"):
                site, pages = site_generator.prepare_site(root / "work", publishing=True)
                site_generator.prepare_markdown(site, pages, publishing=True)
            self.assertEqual((site / "sdk/index.md").read_text(), text)

    def test_reference_drift_check_does_not_write(self):
        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary)
            target = source / "reference.md"
            target.write_text("stale reference\n")
            with patch.object(documentation, "SOURCE_DIR", source), patch("builtins.print") as warning:
                self.assertFalse(documentation.synchronize_reference(CONFIG, check=True))
                self.assertEqual(target.read_text(), "stale reference\n")
                self.assertTrue(documentation.synchronize_reference(CONFIG, check=False))
                self.assertTrue(documentation.synchronize_reference(CONFIG, check=True))
                warning.assert_called_once()

    def test_generated_inventory_requires_a_contract_for_each_payload(self):
        manifest = json.loads((SDK / "open-perception-kit-manifest.json").read_text())
        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary)
            text = (documentation.SOURCE_DIR / "results.md").read_text()
            (source / "results.md").write_text(text.replace("SDK payloads: BoxDetections", "SDK payloads:"))
            with patch.object(documentation, "SOURCE_DIR", source):
                with self.assertRaisesRegex(RuntimeError, "Missing SDK result contract for BoxDetections"):
                    documentation.render_reference(CONFIG, SDK, manifest["upstream_receipts"])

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
        for match in documentation.LINK.finditer((SDK / "README.md").read_text()):
            link = urlsplit(match[2])
            if not link.scheme and link.path:
                self.assertTrue((SDK / link.path).is_file(), match[2])

    def test_registry_readmes_have_no_relative_links(self):
        for directory in ("cpp", "python", "rust", "ts"):
            text = (SDK / directory / "README.md").read_text()
            self.assertIn("Generated from docs/public/sdk/", text)
            self.assertIn(f"> SDK {CONFIG.version}.", text)
            self.assertIn("authoritative, version-matched reference", text)
            self.assertIn("current published documentation", text)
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
        env = {**os.environ, "PYTHONPATH": str(work / "installed")}
        self.assertEqual(run([sys.executable, str(script)], work, env=env).stdout.strip(), "1 detection(s)")
        self.check_reader([sys.executable, str(script)], work, env)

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
        self.assertEqual(run([str(work / "target/debug/sdk-reader")], work).stdout.strip(), "1 detection(s)")
        run(["cargo", "doc", "--package", "open_perception_kit", "--no-deps", "--offline", "--locked"], work)
        self.assertTrue((work / "target/doc/open_perception_kit/index.html").is_file())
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
        installed_example = "node_modules/open-perception-kit/docs/example.packet"
        self.assertEqual(run(["node", str(script), installed_example, "detector0"],
                         work).stdout.strip(), "1 detection(s)")
        self.check_reader(["node", str(script)], work)
        # Reuse the locked compiler supplied by the SDK generation environment.
        compiler = Path(run(["npm", "root", "--global"], work).stdout.strip()) / "typescript"
        compiler_version = json.loads((compiler / "package.json").read_text())["version"]
        self.assertEqual(compiler_version, CONFIG.typescript_compiler.version)
        builder_test = work / "classification-builder.mts"
        builder_test.write_text('''import {Builder, ByteBuffer} from 'flatbuffers';
import {Classification} from 'open-perception-kit/fb/open-perception-kit/metadata/classification.js';
import {ClassificationKind} from 'open-perception-kit/fb/open-perception-kit/metadata/classification-kind.js';
import {ImageSpaceT} from 'open-perception-kit/fb/open-perception-kit/metadata/image-space.js';

function expect(value: boolean): void { if (!value) throw new Error('factory compatibility'); }
for (const withCoverage of [false, true]) {
  const builder = new Builder(128);
  const objectOffset = 0;
  const candidatesOffset = Classification.createCandidatesVector(builder, []);
  const labelSetOffset = builder.createString('test:labels');
  const kind = ClassificationKind.Categorical;
  const subjectId = 71n;
  const observed = withCoverage ? new ImageSpaceT(99n, 640, 480, 20, 30, 100, 80).pack(builder) : 0;
  // Unchanged SDK 1.2-style call must still compile and execute via the public subpath.
  const offset = withCoverage
    ? Classification.createClassification(builder, objectOffset, candidatesOffset, labelSetOffset, kind, subjectId, observed)
    : Classification.createClassification(builder, objectOffset, candidatesOffset, labelSetOffset, kind, subjectId);
  builder.finish(offset);
  const value = Classification.getRootAsClassification(new ByteBuffer(builder.asUint8Array()));
  expect(value.subjectId() === 71n && value.kind() === kind && value.labelSet() === 'test:labels');
  if (withCoverage) {
    expect(value.observedImage()?.frameId() === 99n);
    expect(value.observedImage()?.originX() === 20 && value.observedImage()?.extentWidth() === 100);
  } else expect(value.observedImage() === null);
}
console.log('factory-compatible');
''')
        run(["node", str(compiler / "bin/tsc"), builder_test.name, "--strict",
             "--target", "ES2020", "--module", "NodeNext", "--moduleResolution", "NodeNext"], work)
        self.assertEqual(run(["node", "classification-builder.mjs"], work).stdout.strip(), "factory-compatible")


if __name__ == "__main__":
    unittest.main()
