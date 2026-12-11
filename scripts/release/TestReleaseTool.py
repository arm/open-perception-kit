#!/usr/bin/env python3
# SPDX-FileCopyrightText: Copyright 2025-2026 Arm Limited and/or its affiliates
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

"""Focused checks for release package staging and validation."""

import hashlib
import io
import json
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest
import zipfile
from contextlib import nullcontext
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import DEFAULT, patch
from urllib.error import HTTPError, URLError

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from scripts.release import ReleaseTool as release_tool  # noqa: E402

TOOL = Path(__file__).with_name("ReleaseTool.py")
REPO_ROOT = TOOL.parents[2]
ONNX_VERSION = json.loads((REPO_ROOT / "requirements/build.json").read_text())["onnxruntime"]
ONNX_VERSION_PREFIX, ONNX_VERSION_PATCH = ONNX_VERSION.rsplit(".", 1)
OTHER_ONNX_VERSION = f"{ONNX_VERSION_PREFIX}.{int(ONNX_VERSION_PATCH) + 1}"
MODEL_DESCRIPTOR = "model.json"
ONNX_MODEL_FILE = "model.onnx"
ONNX_INFERENCE_OP = "opk-onnx-ops/inference/Inference"
EXECUTORCH_INFERENCE_OP = "opk-executorch-ops/inference/Inference"
OPCHAINS_DIR = Path("config/opchains")
PLUGIN_DIR = Path("lib/gstreamer-1.0")
SOURCE_COMMIT = "a" * 40
SOURCE_NOTICES = (
    ("jsoncons", "include/jsoncons/detail/grisu3.hpp"),
    ("nlohmann_json", "include/nlohmann/detail/conversions/to_chars.hpp"),
    ("nlohmann_json", "include/nlohmann/thirdparty/hedley/hedley.hpp"),
)
SOURCE_NOTICE_CONTENT = (
    b"// Synthetic upstream fixture\r\n"
    b"// SPDX-FileCopyrightText: 2009 Florian Loitsch\r\n"
    b"// SPDX-License-Identifier: MIT\r\n"
    b"void upstream_function();\r\n"
)


class FakeDistribution:
    def __init__(self, root: Path, name: str, version: str, files: list[str]) -> None:
        self.root = root
        self.metadata = {"Name": name}
        self.version = version
        self.files = [Path(path) for path in files]

    def locate_file(self, path: object) -> Path:
        return self.root / str(path)


def add_legal_payload(package_root: Path) -> None:
    legal = package_root / "share/opk/licenses"
    document = REPO_ROOT / "docs/third-party-licenses.md"
    for relative in (*release_tool.OPK_LEGAL_NOTICES, *release_tool.CORE_LEGAL_NOTICES,
                     "executorch/LICENSE", "numpy-headers/licenses/LICENSE.txt",
                     "python-numpy/licenses/LICENSE.txt", "python-flatbuffers/LICENSE"):
        path = legal / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(f"Original {relative} terms\n")
    for name, relative in SOURCE_NOTICES:
        path = legal / name / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(SOURCE_NOTICE_CONTENT)
    shutil.copyfile(document, legal / document.name)


def add_model(repo_root: Path, model_id: str, filename: str, op_id: str) -> None:
    model_root = repo_root / "config/models" / model_id
    model_root.mkdir(parents=True, exist_ok=True)
    (model_root / MODEL_DESCRIPTOR).write_text(
        json.dumps({"modelFile": filename}), encoding="utf-8"
    )
    (model_root / "opchain.json").write_text(
        json.dumps(
            {
                "ops": [
                    {
                        "id": op_id,
                        "attributes": {"modelDescriptor": MODEL_DESCRIPTOR},
                    }
                ]
            }
        ),
        encoding="utf-8",
    )


def add_release_models(repo_root: Path) -> None:
    for model_id, (backend, suffix) in release_tool.RELEASE_MODELS.items():
        add_model(repo_root, model_id, f"model{suffix}", backend)
    for relative in ("v1/model.schema.json", "v1/pipeline.schema.json", "v2/model.schema.json", "v3/opchain.schema.json"):
        schema = repo_root / "config/schemas" / relative
        schema.parent.mkdir(parents=True, exist_ok=True)
        schema.write_text("{}\n", encoding="utf-8")


def add_perception_sdk(
    root: Path,
    version: str = "0.1.0",
    commit: str = "a" * 40,
    dirty: bool = False,
) -> Path:
    root.mkdir(parents=True)
    archive = root / f"open-perception-kit-{version}.zip"
    archive.write_bytes(b"sdk")
    (root / f"{archive.name}.sha256").write_text("checksum\n", encoding="utf-8")
    (root / f"{archive.name}.provenance.json").write_text(
        json.dumps({"dirty": dirty, "repository_commit": commit}), encoding="utf-8"
    )
    return archive


def add_release_identity(
    repo_root: Path, product_version: str = "0.1.0", sdk_version: str = "0.1.0"
) -> None:
    development_root = repo_root / "development"
    development_root.mkdir(parents=True, exist_ok=True)
    (development_root / "meson.build").write_text(
        f"project('demo', version: '{product_version}')\n", encoding="utf-8"
    )
    python = repo_root / "generated/open_perception_kit/python/pyproject.toml"
    cargo = repo_root / "generated/open_perception_kit/rust/Cargo.toml"
    python.parent.mkdir(parents=True, exist_ok=True)
    cargo.parent.mkdir(parents=True, exist_ok=True)
    python.write_text(f'[project]\nversion = "{sdk_version}"\n', encoding="utf-8")
    cargo.write_text(f'[package]\nversion = "{sdk_version}"\n', encoding="utf-8")
    descriptor = json.loads((REPO_ROOT / "tools/perception/sdk.json").read_text())
    descriptor["version"] = sdk_version
    descriptor["package_prerelease"] = False
    descriptor["schema_dir"] = "schemas/selected-sdk"
    (repo_root / descriptor["schema_dir"]).mkdir(parents=True, exist_ok=True)
    descriptor_path = repo_root / "tools/perception/sdk.json"
    descriptor_path.parent.mkdir(parents=True, exist_ok=True)
    descriptor_path.write_text(json.dumps(descriptor), encoding="utf-8")


class ReleaseToolTests(unittest.TestCase):
    def run_tool(self, *arguments: str, cwd: Path = REPO_ROOT) -> subprocess.CompletedProcess[str]:
        environment = os.environ.copy()
        environment.pop("GITHUB_OUTPUT", None)
        return subprocess.run(
            ["python3", str(TOOL), *arguments],
            cwd=cwd,
            env=environment,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )

    def test_package_versions_match_the_sdk_version(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            add_release_identity(root)
            self.assertEqual(
                release_tool.read_package_versions(root),
                ("0.1.0", "0.1.0"),
            )

            python = root / "generated/open_perception_kit/python/pyproject.toml"
            cargo = root / "generated/open_perception_kit/rust/Cargo.toml"
            python.write_text('[project]\nversion = "0.1.0.dev0"\n', encoding="utf-8")
            cargo.write_text('[package]\nversion = "0.1.0-dev.0"\n', encoding="utf-8")
            with self.assertRaisesRegex(RuntimeError, "do not match"):
                release_tool.read_package_versions(root)

            python.write_text('[project]\nversion = "0.1.0"\n', encoding="utf-8")
            cargo.write_text('[package]\nversion = "0.2.0"\n', encoding="utf-8")
            with self.assertRaisesRegex(RuntimeError, "do not match"):
                release_tool.read_package_versions(root)

    def test_rejects_prerelease_sdk_for_product_release(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            add_release_identity(root, product_version="0.1.4", sdk_version="1.0.0")
            path = root / "tools/perception/sdk.json"
            descriptor = json.loads(path.read_text())
            descriptor["package_prerelease"] = True
            path.write_text(json.dumps(descriptor))
            with self.assertRaisesRegex(RuntimeError, "prerelease"):
                release_tool.read_package_versions(root)

    def test_prepare_keeps_product_and_sdk_versions_independent(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            add_release_identity(root, product_version="0.1.4", sdk_version="1.0.0")
            (root / "CHANGELOG.md").write_text("## [0.1.4]\n\nChanges\n")
            result = self.run_tool("prepare", "--repo-root", str(root), "--commit", "a" * 40)
            self.assertEqual(result.returncode, 0, result.stderr)
            outputs = dict(line.split("=", 1) for line in result.stdout.splitlines())
            self.assertEqual(outputs["version"], "0.1.4")
            self.assertEqual(outputs["sdk_version"], "1.0.0")
            self.assertEqual(outputs["python_package_version"], "1.0.0")
            self.assertEqual(outputs["cargo_package_version"], "1.0.0")
            self.assertEqual(outputs["arm_archive"], "opk-0.1.4-linux-aarch64.tar.gz")
            config = release_tool.read_sdk_config(root)
            self.assertEqual(config.schema_dir, root / "schemas/selected-sdk")
            self.assertEqual(config.generated_root, root / "generated/open_perception_kit")
            self.assertTrue(config.flowdata_generator.is_relative_to(root))
            self.assertTrue(config.internal_meson_path.is_relative_to(root))

    def test_release_tree_rejects_redistributed_python_packages(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            for relative in (
                "lib/opk/opk-python-ops.so",
                "share/opk/models/example/postprocess.py",
                "share/opk/python/opk_python_ops.pyi",
                "share/opk/python/opk_detection_filter.py",
                "share/opk/python/pyproject.toml",
                "share/opk/python/requirements.txt",
                "share/opk/open-perception-kit/open-perception-kit-0.1.0.zip",
            ):
                path = root / relative
                path.parent.mkdir(parents=True, exist_ok=True)
                path.touch()
            release_tool.validate_release_tree(root)

            package = root / "share/opk/python/numpy/__init__.py"
            package.parent.mkdir(parents=True)
            package.touch()
            with self.assertRaisesRegex(RuntimeError, "Redistributed Python package"):
                release_tool.validate_release_tree(root)
            shutil.rmtree(package.parent)

            wheel = root / "lib/opk/numpy-2.4.2.whl"
            wheel.parent.mkdir(parents=True, exist_ok=True)
            wheel.touch()
            with self.assertRaisesRegex(RuntimeError, "Python wheel"):
                release_tool.validate_release_tree(root)
            wheel.unlink()
            wheel.symlink_to("missing.whl")
            with self.assertRaisesRegex(RuntimeError, "Python wheel"):
                release_tool.validate_release_tree(root)

    def test_onnxruntime_provenance_requires_locked_source_and_notices(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            package_root = root / "package"
            library = package_root / f"lib/opk/libonnxruntime.so.{ONNX_VERSION}"
            library.parent.mkdir(parents=True)
            library.write_bytes(b"onnxruntime")
            legal_root = package_root / "share/opk/licenses/onnxruntime"
            legal_root.mkdir(parents=True)
            (legal_root / "LICENSE").write_text("license", encoding="utf-8")
            notice = legal_root / "ThirdPartyNotices.txt"
            notice.write_text("notices", encoding="utf-8")
            repo_root = root / "source"
            descriptor = repo_root / "requirements/build.json"
            descriptor.parent.mkdir(parents=True)
            descriptor.write_text(json.dumps({
                "onnxruntime": ONNX_VERSION,
                "onnxruntime-sha256-x64": "a" * 64,
                "onnxruntime-sha256-nuget": "b" * 64,
            }), encoding="utf-8")
            import hashlib
            receipt = release_tool.onnxruntime_archive_source(descriptor, "x86_64")
            receipt["library_sha256"] = hashlib.sha256(library.read_bytes()).hexdigest()
            library.with_name(f"{library.name}.provenance.json").write_text(
                json.dumps(receipt), encoding="utf-8"
            )
            release_tool.validate_onnxruntime_provenance(package_root, repo_root, "x86_64")
            release_tool.validate_onnxruntime_provenance(package_root, None, "x86_64")
            locked_source = descriptor.read_text()
            descriptor.write_text(locked_source.replace(f'"{ONNX_VERSION}"', f'"{OTHER_ONNX_VERSION}"'))
            with self.assertRaisesRegex(RuntimeError, "does not match the selected source"):
                release_tool.validate_onnxruntime_provenance(package_root, repo_root, "x86_64")
            descriptor.write_text(locked_source)
            (library.parent / "libonnxruntime.so.1").symlink_to(library.name)
            with patch.object(release_tool, "dynamic_values", return_value=["libonnxruntime.so.1"]):
                release_tool.validate_onnx_runtime(library.parent)
            notice.unlink()
            with self.assertRaisesRegex(RuntimeError, "legal file"):
                release_tool.validate_onnxruntime_provenance(package_root, repo_root, "x86_64")
            notice.write_text("notices", encoding="utf-8")
            library.write_bytes(b"changed")
            with self.assertRaisesRegex(RuntimeError, "library SHA-256 mismatch"):
                release_tool.validate_onnxruntime_provenance(package_root, repo_root, "x86_64")

    def test_onnx_runtime_rejects_missing_ambiguous_or_unversioned_libraries(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            for names in ((), (f"libonnxruntime.so.{ONNX_VERSION}", f"libonnxruntime.so.{OTHER_ONNX_VERSION}"),
                          ("libonnxruntime.so.unknown",)):
                with self.subTest(libraries=names):
                    for name in names:
                        (root / name).write_bytes(b"onnxruntime")
                    with self.assertRaisesRegex(RuntimeError, "exactly one versioned ONNX Runtime library"):
                        release_tool.validate_onnx_runtime(root)
                    for name in names:
                        (root / name).unlink()

    def test_stages_selected_python_runtime_distribution(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source_root = root / "site-packages"
            distribution = FakeDistribution(
                source_root,
                "open_perception_kit",
                "0.3.0",
                [
                    "open_perception_kit/__init__.py",
                    "open_perception_kit-0.3.0.dist-info/METADATA",
                ],
            )
            for entry in distribution.files:
                path = distribution.locate_file(entry)
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(str(entry), encoding="utf-8")

            stage_root = root / "stage"
            with patch.object(
                release_tool.importlib.metadata,
                "distribution",
                return_value=distribution,
            ):
                release_tool.stage_python_runtime(
                    SimpleNamespace(
                        stage_root=str(stage_root),
                        distribution=["open-perception-kit"],
                    )
                )

            runtime_root = stage_root / release_tool.PYTHON_RUNTIME_ROOT
            self.assertTrue((runtime_root / "open_perception_kit").is_dir())
            self.assertFalse((runtime_root / "numpy").exists())
            self.assertFalse((runtime_root / "flatbuffers").exists())
            manifest = json.loads(
                (runtime_root / release_tool.PYTHON_RUNTIME_MANIFEST).read_text(
                    encoding="utf-8"
                )
            )
            self.assertEqual(
                manifest["distributions"], {"open-perception-kit": "0.3.0"}
            )

    def test_validate_package_compares_python_only_with_an_explicit_source(self) -> None:
        selected = json.loads((REPO_ROOT / "development/ops-python/runtime.json").read_text())["python"]["version"]
        major, minor = selected.split(".")
        foreign = f"{major}.{int(minor) + 1}"
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            package = root / "archive"
            private = package / "lib/opk"
            private.mkdir(parents=True)
            (private / "opk-python-ops.so").write_bytes(b"\x7fELF")
            descriptor = root / "development/ops-python/runtime.json"
            descriptor.parent.mkdir(parents=True)
            cli = ["ReleaseTool.py", "validate-package", "--package-root", str(package),
                   "--architecture", "x86_64", "--expected-commit", SOURCE_COMMIT]
            dynamic = f"(NEEDED) Shared library: [libpython{foreign}.so.1.0]\n(RUNPATH) [$ORIGIN]"

            with (
                patch.object(release_tool, "validate_runtime_files", return_value=private),
                patch.multiple(release_tool, validate_legal_documentation=DEFAULT, validate_release_payload=DEFAULT,
                               validate_perception_sdk=DEFAULT, validate_onnx_runtime=DEFAULT,
                               validate_onnxruntime_provenance=DEFAULT),
                patch.object(release_tool, "read_elf", side_effect=lambda _, flag:
                             "Machine: Advanced Micro Devices X86-64" if flag == "-hW" else dynamic),
            ):
                with patch.object(sys, "argv", cli):
                    self.assertEqual(release_tool.main(), 0)
                with patch.object(sys, "argv", [*cli, "--repo-root", str(root)]):
                    for value, error in ((foreign, None), (selected, "selected Python"), (None, "major.minor")):
                        with self.subTest(value=value):
                            descriptor.write_text(json.dumps({"python": {"version": value}}))
                            if error is None:
                                self.assertEqual(release_tool.main(), 0)
                            else:
                                with patch("sys.stderr", new_callable=io.StringIO) as stderr:
                                    self.assertNotEqual(release_tool.main(), 0)
                                self.assertIn(error, stderr.getvalue())

    def test_elf_dependencies_can_resolve_through_rpath(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            package_root = Path(temporary)
            library_root = package_root / "share/opk/testlibs"
            library_root.mkdir(parents=True)
            extension = library_root / "libextension.so"
            dependency = library_root / "libdependency.so"
            extension.touch()
            dependency.touch()

            def fake_read_elf(path: Path, *arguments: str) -> str:
                if arguments == ("-hW",):
                    return "Machine: AArch64\n"
                if path == extension:
                    return """
 0x000000000000000f (RPATH) Library rpath: [$ORIGIN]
 0x0000000000000001 (NEEDED) Shared library: [libdependency.so]
"""
                return ""

            with patch.object(release_tool, "read_elf", side_effect=fake_read_elf):
                release_tool.validate_elf(
                    extension,
                    package_root,
                    "AArch64",
                    {dependency.name: [dependency]},
                )

    def test_stages_descriptors_without_local_model_binaries(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / OPCHAINS_DIR).mkdir(parents=True)
            add_release_models(root)
            model_root = root / "config/models/nitec-resnet-18"
            (model_root / "secondary.onnx").write_bytes(b"secondary")
            (model_root / "unreferenced.onnx").write_bytes(b"unreferenced")
            (model_root / "secondary.json").write_text(
                json.dumps({"modelFile": "secondary.onnx"}), encoding="utf-8"
            )
            stage_root = root / "stage"
            completed = self.run_tool(
                "stage-models",
                "--repo-root",
                str(root),
                "--stage-root",
                str(stage_root),
            )
            self.assertEqual(completed.returncode, 0, completed.stderr)
            descriptor = json.loads(
                (stage_root / "share/opk/models/nitec-resnet-18/model.json").read_text(
                    encoding="utf-8"
                )
            )
            opchain = json.loads(
                (stage_root / "share/opk/models/nitec-resnet-18/opchain.json").read_text(
                    encoding="utf-8"
                )
            )
            self.assertEqual(descriptor["modelFile"], ONNX_MODEL_FILE)
            self.assertEqual(
                opchain["ops"][0]["attributes"]["modelDescriptor"], MODEL_DESCRIPTOR
            )
            self.assertTrue(
                (stage_root / "share/opk/models/nitec-resnet-18/secondary.json").is_file()
            )
            self.assertFalse(list(stage_root.rglob("*.onnx")))
            self.assertFalse(list(stage_root.rglob("*.pte")))

    def test_stages_only_release_model_allowlist(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / OPCHAINS_DIR).mkdir(parents=True)
            add_release_models(root)
            add_model(root, "not-released", ONNX_MODEL_FILE, ONNX_INFERENCE_OP)
            stage_root = root / "stage"
            completed = self.run_tool(
                "stage-models",
                "--repo-root",
                str(root),
                "--stage-root",
                str(stage_root),
            )
            self.assertEqual(completed.returncode, 0, completed.stderr)
            self.assertEqual(
                {
                    path.name
                    for path in (stage_root / "share/opk/models").iterdir()
                },
                release_tool.RELEASE_MODEL_NAMES,
            )

    def test_rejects_wrong_executorch_backend_or_suffix(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / OPCHAINS_DIR).mkdir(parents=True)
            add_release_models(root)
            model_root = root / "config/models/nitec-resnet-18-executorch"
            opchain_path = model_root / "opchain.json"
            opchain = json.loads(opchain_path.read_text(encoding="utf-8"))
            opchain["ops"][0]["id"] = ONNX_INFERENCE_OP
            opchain_path.write_text(json.dumps(opchain), encoding="utf-8")
            with self.assertRaisesRegex(RuntimeError, EXECUTORCH_INFERENCE_OP):
                release_tool.discover_models(root)

            opchain["ops"][0]["id"] = EXECUTORCH_INFERENCE_OP
            opchain_path.write_text(json.dumps(opchain), encoding="utf-8")
            descriptor = model_root / "model.json"
            descriptor.write_text(
                json.dumps({"modelFile": "model.onnx"}), encoding="utf-8"
            )
            with self.assertRaisesRegex(RuntimeError, "unsupported model file"):
                release_tool.discover_models(root)

    def test_rejects_wrong_release_model_backend_or_suffix(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / OPCHAINS_DIR).mkdir(parents=True)
            add_release_models(root)
            yolo26n_opchain = root / "config/models/yolo26n-320/opchain.json"
            opchain = json.loads(yolo26n_opchain.read_text(encoding="utf-8"))
            opchain["ops"][0]["id"] = EXECUTORCH_INFERENCE_OP
            yolo26n_opchain.write_text(json.dumps(opchain), encoding="utf-8")
            with self.assertRaisesRegex(RuntimeError, ONNX_INFERENCE_OP):
                release_tool.discover_models(root)

            opchain["ops"][0]["id"] = ONNX_INFERENCE_OP
            yolo26n_opchain.write_text(json.dumps(opchain), encoding="utf-8")
            descriptor = root / "config/models/yolo26n-320/model.json"
            descriptor.write_text(json.dumps({"modelFile": "model.pte"}), encoding="utf-8")
            with self.assertRaisesRegex(RuntimeError, "unsupported model file"):
                release_tool.discover_models(root)

    def test_rejects_retired_release_content(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            package_root = Path(temporary)
            for relative in (
                "lib/opk/libhailort.so",
                "share/opk/models/retired/model.hef",
            ):
                with self.subTest(relative=relative):
                    payload = package_root / relative
                    payload.parent.mkdir(parents=True, exist_ok=True)
                    payload.touch()
                    with self.assertRaisesRegex(
                        RuntimeError, "Forbidden retired release path"
                    ):
                        release_tool.validate_release_tree(package_root)
                    payload.unlink()

    def test_rejects_bundled_gnu_runtimes_without_source_review(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            package_root = Path(temporary)
            for name in ("libgfortran.so.5", "libquadmath.so.0"):
                with self.subTest(name=name):
                    payload = package_root / "lib/opk" / name
                    payload.parent.mkdir(parents=True, exist_ok=True)
                    payload.touch()
                    with self.assertRaisesRegex(RuntimeError, "source review"):
                        release_tool.validate_release_tree(package_root)
                    payload.unlink()

    def test_rejects_bundled_models_in_any_release_directory(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            for relative in (
                "share/opk/models/example/model.onnx",
                "lib/opk/model.pte",
                "work/config/models/example/renamed.bin",
                "work/config/models/example/renamed.bin.part",
                "share/opk/licenses/model.ONNX",
            ):
                with self.subTest(relative=relative):
                    path = root / relative
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.touch()
                    with self.assertRaisesRegex(RuntimeError, "Forbidden model binary"):
                        release_tool.validate_release_tree(root)
                    path.unlink()

    def test_allows_source_named_legal_documentation_directories(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            package_root = Path(temporary)
            plugin_root = package_root / PLUGIN_DIR
            plugin_root.mkdir(parents=True)
            for plugin_name in release_tool.PLUGIN_NAMES:
                (plugin_root / plugin_name).touch()
            legal_root = package_root / "share/opk/licenses/libexecutorch-dev/examples"
            legal_root.mkdir(parents=True)
            (legal_root / "LICENSE").write_text("ExecuTorch", encoding="utf-8")

            with (
                patch.object(
                    release_tool,
                    "is_elf",
                    side_effect=lambda path: path.name in release_tool.PLUGIN_NAMES,
                ),
                self.assertRaisesRegex(RuntimeError, "Packaged model directory"),
            ):
                release_tool.validate_runtime_files(package_root)

    def test_rejects_incomplete_model_allowlist(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            package_root = Path(temporary)
            plugin_root = package_root / PLUGIN_DIR
            model_root = package_root / "share/opk/models"
            plugin_root.mkdir(parents=True)
            model_root.mkdir(parents=True)
            for plugin_name in release_tool.PLUGIN_NAMES:
                (plugin_root / plugin_name).touch()
            for model_name in sorted(release_tool.RELEASE_MODEL_NAMES)[:-1]:
                (model_root / model_name).mkdir()

            with (
                patch.object(
                    release_tool,
                    "is_elf",
                    side_effect=lambda path: path.name in release_tool.PLUGIN_NAMES,
                ),
                self.assertRaisesRegex(RuntimeError, "Packaged models must be exactly"),
            ):
                release_tool.validate_runtime_files(package_root)

    def test_or_module_is_optional_but_unknown_modules_are_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            plugin_root = root / PLUGIN_DIR
            private_root = root / "lib/opk"
            plugin_root.mkdir(parents=True)
            private_root.mkdir()
            for name in release_tool.PLUGIN_NAMES:
                (plugin_root / name).touch()
            for name in release_tool.OP_MODULE_NAMES:
                (private_root / name).touch()
            for name in (release_tool.RUNTIME_LIBRARY_NAME, "libopk-common.so", "libopk-onnx.so"):
                (private_root / name).touch()
            for name in release_tool.RELEASE_MODEL_NAMES:
                (root / "share/opk/models" / name).mkdir(parents=True)
            stub = root / "share/opk/python/opk_python_ops.pyi"
            stub.parent.mkdir()
            stub.touch()
            stub.with_name("opk_detection_filter.py").touch()

            with patch.object(release_tool, "is_elf", return_value=True):
                self.assertEqual(release_tool.validate_runtime_files(root), private_root)

                (private_root / "opk-or-ops.so").touch()
                self.assertEqual(release_tool.validate_runtime_files(root), private_root)

                (private_root / "opk-unknown-ops.so").touch()
                with self.assertRaisesRegex(RuntimeError, "op modules must include"):
                    release_tool.validate_runtime_files(root)

    def test_rejects_missing_or_non_elf_runtime_modules(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            package_root = Path(temporary)
            plugin_root = package_root / PLUGIN_DIR
            private_root = package_root / "lib/opk"
            model_root = package_root / "share/opk/models"
            plugin_root.mkdir(parents=True)
            private_root.mkdir()
            model_root.mkdir(parents=True)
            for model_name in release_tool.RELEASE_MODEL_NAMES:
                (model_root / model_name).mkdir()
            plugin_names = sorted(release_tool.PLUGIN_NAMES)
            for plugin_name in plugin_names[:-1]:
                (plugin_root / plugin_name).touch()
            arguments = SimpleNamespace(
                architecture="x86_64", package_root=str(package_root)
            )

            with self.assertRaisesRegex(RuntimeError, "Packaged plugins must be exactly"):
                release_tool.validate_package(arguments)

            (plugin_root / plugin_names[-1]).touch()
            with self.assertRaisesRegex(RuntimeError, "regular ELF files"):
                release_tool.validate_package(arguments)

            with (
                patch.object(
                    release_tool,
                    "is_elf",
                    side_effect=lambda path: path.name in release_tool.PLUGIN_NAMES,
                ),
                self.assertRaisesRegex(RuntimeError, "op modules must include"),
            ):
                release_tool.validate_package(arguments)

            for module_name in release_tool.OP_MODULE_NAMES:
                (private_root / module_name).touch()
            with (
                patch.object(
                    release_tool,
                    "is_elf",
                    side_effect=lambda path: path.name in release_tool.PLUGIN_NAMES,
                ),
                self.assertRaisesRegex(RuntimeError, "op modules must be regular ELF"),
            ):
                release_tool.validate_package(arguments)

            for module_name in release_tool.OPTIONAL_OP_MODULE_NAMES:
                (private_root / module_name).touch()
            runtime_elf_objects = (
                release_tool.PLUGIN_NAMES | release_tool.OP_MODULE_NAMES
                | release_tool.OPTIONAL_OP_MODULE_NAMES
            )
            with (
                patch.object(
                    release_tool,
                    "is_elf",
                    side_effect=lambda path: path.name in runtime_elf_objects,
                ),
                self.assertRaisesRegex(RuntimeError, "runtime library"),
            ):
                release_tool.validate_package(arguments)

    def test_requires_regular_python_stub(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            for name in ("libopkcomm.so", "libopkinfer.so", "libopkosd.so", "libopkperformance.so",
                         "libopkprompt.so", "libopksink.so", "libopksrc.so", "libopktracker.so"):
                path = root / PLUGIN_DIR / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b"\x7fELF")
            for name in release_tool.OP_MODULE_NAMES | {release_tool.RUNTIME_LIBRARY_NAME, "libopk-common.so", "libopk-onnx.so"}:
                path = root / "lib/opk" / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b"\x7fELF")
            for name in release_tool.RELEASE_MODEL_NAMES:
                (root / "share/opk/models" / name).mkdir(parents=True)
            stub = root / "share/opk/python/opk_python_ops.pyi"
            stub.parent.mkdir()
            stub.write_text("# PythonScript types\n")
            stub.with_name("opk_detection_filter.py").touch()
            release_tool.validate_runtime_files(root)

            backend_library = root / "lib/opk/libopk-onnx.so"
            backend_library.unlink()
            with self.assertRaisesRegex(RuntimeError, "libopk-onnx.so is missing or invalid"):
                release_tool.validate_runtime_files(root)
            backend_library.write_bytes(b"\x7fELF")

            microphone_plugin = root / PLUGIN_DIR / "libopksrc.so"
            microphone_plugin.unlink()
            with self.assertRaisesRegex(RuntimeError, "Packaged plugins must be exactly"):
                release_tool.validate_runtime_files(root)
            microphone_plugin.write_bytes(b"\x7fELF")

            stub.unlink()
            with self.assertRaisesRegex(RuntimeError, "opk_python_ops.pyi"):
                release_tool.validate_runtime_files(root)
            stub.mkdir()
            with self.assertRaisesRegex(RuntimeError, "opk_python_ops.pyi"):
                release_tool.validate_runtime_files(root)
            stub.rmdir()
            stub.symlink_to(root / "lib/opk/libopk-common.so")
            with self.assertRaisesRegex(RuntimeError, "opk_python_ops.pyi"):
                release_tool.validate_runtime_files(root)

    def test_requires_complete_original_legal_evidence(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            package_root = Path(temporary)
            legal_root = package_root / "share/opk/licenses"
            add_legal_payload(package_root)
            release_tool.validate_legal_documentation(package_root, require_python=True)
            for relative in (*release_tool.CORE_LEGAL_NOTICES, "executorch/LICENSE",
                             "python-numpy/licenses/LICENSE.txt", "python-flatbuffers/LICENSE"):
                path = legal_root / relative
                original = path.read_bytes()
                for content in (None, b""):
                    with self.subTest(notice=relative, missing_or_empty=content):
                        if content is None:
                            path.unlink()
                        else:
                            path.write_bytes(content)
                        with self.assertRaisesRegex(RuntimeError, "licence evidence is (missing|empty)"):
                            release_tool.validate_legal_documentation(package_root, require_python=True)
                path.write_bytes(original)

    def test_release_legal_validation_does_not_require_host_python_notices(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            add_legal_payload(root)
            legal = root / "share/opk/licenses"
            for name in ("python-numpy", "python-flatbuffers"):
                shutil.rmtree(legal / name)
            release_tool.validate_legal_documentation(root)
            standalone = root / "scripts/release/ReleaseTool.py"
            standalone.parent.mkdir(parents=True)
            shutil.copyfile(TOOL, standalone)
            result = subprocess.run(
                [sys.executable, str(standalone), "validate-legal", "--package-root", str(root)],
                cwd=root, capture_output=True, text=True,
            )
            self.assertEqual(result.returncode, 0, result.stderr)

    def test_python_module_requires_numpy_header_notice(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            add_legal_payload(root)
            plugin = root / "lib/opk/opk-python-ops.so"
            plugin.parent.mkdir(parents=True)
            plugin.touch()
            release_tool.validate_legal_documentation(root, require_backends=False)

            legal = root / "share/opk/licenses"
            shutil.rmtree(legal / "numpy-headers")
            with self.assertRaisesRegex(RuntimeError, "numpy-headers"):
                release_tool.validate_legal_documentation(root, require_backends=False)

    def test_requires_notices_for_installed_image_runtimes(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            add_legal_payload(root)
            legal = root / "share/opk/licenses"
            for name in ("python-numpy", "python-flatbuffers", "executorch"):
                shutil.rmtree(legal / name)
            # Cairn ships neither the OPK Python environment nor ExecuTorch.
            release_tool.validate_legal_documentation(root, require_backends=False)
            with self.assertRaisesRegex(RuntimeError, "python-flatbuffers.*python-numpy"):
                release_tool.validate_legal_documentation(
                    root, require_backends=False, require_python=True
                )
            with self.assertRaisesRegex(RuntimeError, "executorch"):
                release_tool.validate_legal_documentation(root, require_backends=True)
            (legal / "executorch").mkdir()
            (legal / "executorch/GIT_COMMIT_ID").write_text("a" * 40 + "\n")
            with self.assertRaisesRegex(RuntimeError, "executorch"):
                release_tool.validate_legal_documentation(root, require_backends=False)

    def test_stage_legal_uses_markdown_and_copies_it_unchanged(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            repo = root / "source"
            for relative in ("LICENSE", "NOTICE", "docs/third-party-licenses.md", "docs/public/licensing.md"):
                target = repo / relative
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(REPO_ROOT / relative, target)
            document = repo / "docs/third-party-licenses.md"
            for name in release_tool.MESON_COMPONENTS:
                subprojects = repo / "development/subprojects"
                source = subprojects / f"{name}-test"
                source.mkdir(parents=True)
                (subprojects / f"{name}.wrap").write_text(f"[wrap-file]\ndirectory = {source.name}\n")
                for notice in release_tool.CORE_LEGAL_NOTICES:
                    if notice.startswith(f"{name}/"):
                        (source / Path(notice).name).write_bytes(b"Synthetic upstream owner\r\nOriginal terms\r\n")
                for component, relative in SOURCE_NOTICES:
                    if component == name:
                        embedded_notice = source / relative
                        embedded_notice.parent.mkdir(parents=True, exist_ok=True)
                        embedded_notice.write_bytes(SOURCE_NOTICE_CONTENT)
            for notice in release_tool.CORE_LEGAL_NOTICES:
                if notice.split("/")[0] not in {"flatbuffers", "lucide", "wafer"}:
                    continue
                source = repo / "development/web/content/vendor" / notice
                source.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(REPO_ROOT / "development/web/content/vendor" / notice, source)
            onnx = root / "deps/onnxruntime/share/doc/onnxruntime"
            onnx.mkdir(parents=True)
            for filename in ("LICENSE", "ThirdPartyNotices.txt"):
                (onnx / filename).write_text("Synthetic ONNX Runtime evidence\n")
            args = SimpleNamespace(repo_root=repo, deps_root=root / "deps",
                                   onnx_license_dir=None, executorch_license_dir=None,
                                   stage_root=root / "stage", include_python=False)
            plugin = args.stage_root / "lib/opk/opk-python-ops.so"
            plugin.parent.mkdir(parents=True)
            plugin.touch()
            (plugin.parent / "opk-mlwl-ops.so").touch()
            mlwl_legal = root / "deps/mlwl/share/doc/mlwl"
            for relative in release_tool.MLWL_LEGAL_NOTICES:
                notice = mlwl_legal / relative
                notice.parent.mkdir(parents=True, exist_ok=True)
                notice.write_bytes(f"Original {relative} terms\r\n".encode())
            wheel_metadata = root / "installed/numpy-2.4.2.dist-info"
            (wheel_metadata / "licenses").mkdir(parents=True)
            (wheel_metadata / "licenses/LICENSE.txt").write_text("Synthetic installed NumPy terms\n")
            distribution = SimpleNamespace(
                files=[Path("numpy-2.4.2.dist-info/METADATA")],
                locate_file=lambda _: wheel_metadata / "METADATA",
            )
            with patch.object(release_tool.importlib.metadata, "distribution", return_value=distribution):
                release_tool.stage_legal(args)
            with self.assertRaises(FileExistsError):
                release_tool.stage_legal(args)
            legal = args.stage_root / "share/opk/licenses"
            release_tool.validate_legal_documentation(args.stage_root, require_backends=False)
            for relative in release_tool.MLWL_LEGAL_NOTICES:
                self.assertEqual((legal / "mlwl" / relative).read_bytes(), (mlwl_legal / relative).read_bytes())
            self.assertEqual((legal / "asio/COPYING").read_bytes(), b"Synthetic upstream owner\r\nOriginal terms\r\n")
            report = legal / "third-party-licenses.md"
            self.assertEqual(report.read_bytes(), document.read_bytes())
            self.assertFalse((legal / "THIRD_PARTY_LICENSES.md").exists())
            self.assertFalse((legal / "components.json").exists())
            # Original source evidence belongs only in the legal-documentation tree.
            release_tool.validate_release_tree(args.stage_root)
            self.assertFalse((legal / "python-numpy").exists())
            self.assertFalse((legal / "python-flatbuffers").exists())
            self.assertEqual(
                (legal / "numpy-headers/licenses/LICENSE.txt").read_bytes(),
                (wheel_metadata / "licenses/LICENSE.txt").read_bytes(),
            )
            for name, relative in SOURCE_NOTICES:
                notice = f"{name}/{relative}"
                self.assertEqual((legal / notice).read_bytes(), SOURCE_NOTICE_CONTENT)
                source_notice = repo / "development/subprojects" / f"{name}-test" / relative
                for content in (None, b""):
                    with self.subTest(component=name, missing_or_empty=content):
                        if content is None:
                            source_notice.unlink()
                        else:
                            source_notice.write_bytes(content)
                        args.stage_root = root / f"invalid-{name}-{Path(relative).name}-{content is None}"
                        with self.assertRaisesRegex(RuntimeError, "licence evidence"):
                            release_tool.stage_legal(args)
                source_notice.write_bytes(SOURCE_NOTICE_CONTENT)
            args.stage_root = root / "stage"
            report.unlink()
            with self.assertRaisesRegex(RuntimeError, "licence evidence is missing"):
                release_tool.validate_legal_documentation(args.stage_root, require_backends=False)

            executorch = root / "deps/executorch-legal-documentation"
            executorch.mkdir()
            (executorch / "LICENSE").write_text("Synthetic ExecuTorch evidence\n")
            (executorch / "GIT_COMMIT_ID").write_text("a" * 40 + "\n")
            args.stage_root = root / "with-executorch"
            release_tool.stage_legal(args)
            self.assertEqual(
                (args.stage_root / "share/opk/licenses/executorch/GIT_COMMIT_ID").read_text(), "a" * 40 + "\n")
            (executorch / "GIT_COMMIT_ID").unlink()
            args.stage_root = root / "without-executorch-provenance"
            release_tool.stage_legal(args)
            self.assertFalse((args.stage_root / "share/opk/licenses/executorch/GIT_COMMIT_ID").exists())

            flatbuffers_metadata = root / "installed/flatbuffers-25.9.23.dist-info"
            flatbuffers_metadata.mkdir()
            (flatbuffers_metadata / "LICENSE").write_text("Synthetic installed FlatBuffers terms\n")
            distributions = {
                "numpy": distribution,
                "flatbuffers": SimpleNamespace(
                    version="25.9.23",
                    files=[Path("flatbuffers-25.9.23.dist-info/METADATA")],
                    locate_file=lambda _: flatbuffers_metadata / "METADATA",
                ),
            }
            args.stage_root = root / "with-python"
            args.onnx_license_dir = onnx.rename(root / "custom-onnx-notices")
            args.executorch_license_dir = executorch.rename(root / "custom-executorch-notices")
            args.include_python = True
            with patch.object(release_tool.importlib.metadata, "distribution", side_effect=distributions.__getitem__):
                release_tool.stage_legal(args)
            release_tool.validate_legal_documentation(args.stage_root, require_python=True)
            self.assertFalse((args.stage_root / "share/opk/licenses/components.json").exists())

            (flatbuffers_metadata / "LICENSE").unlink()
            source_license = args.deps_root / "flatbuffers/25.9.23/LICENSE"
            with patch.object(release_tool.importlib.metadata, "distribution", side_effect=distributions.__getitem__):
                args.stage_root = root / "without-flatbuffers-evidence"
                with self.assertRaisesRegex(RuntimeError, "licence evidence is missing"):
                    release_tool.stage_legal(args)
                source_license.parent.mkdir(parents=True)
                source_license.write_bytes(b"Original FlatBuffers source terms\r\n")
                args.stage_root = root / "with-flatbuffers-source-licence"
                release_tool.stage_legal(args)
            staged_license = args.stage_root / "share/opk/licenses/python-flatbuffers/LICENSE"
            self.assertEqual(staged_license.read_bytes(), source_license.read_bytes())

    def test_legal_validation_rejects_symlinks_and_empty_nested_notices(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            legal = root / "share/opk/licenses"
            add_legal_payload(root)
            outside = root / "outside"
            outside.mkdir()
            (outside / "LICENSE").write_text("External terms\n")
            for target in (outside, outside / "LICENSE"):
                with self.subTest(target=target):
                    link = legal / "asio/third-party"
                    link.symlink_to(target)
                    with self.assertRaisesRegex(RuntimeError, "non-regular entry"):
                        release_tool.validate_legal_documentation(root)
                    link.unlink()
            nested = legal / "asio/third-party/NOTICE"
            nested.parent.mkdir()
            nested.touch()
            with self.assertRaisesRegex(RuntimeError, "licence evidence is empty"):
                release_tool.validate_legal_documentation(root)

    def test_requires_embedded_upstream_notices(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            for name, relative in SOURCE_NOTICES:
                for content in (None, b""):
                    with self.subTest(component=name, missing_or_empty=content):
                        add_legal_payload(root)
                        legal = root / "share/opk/licenses"
                        notice = f"{name}/{relative}"
                        if content is None:
                            (legal / notice).unlink()
                        else:
                            (legal / notice).write_bytes(content)
                        with self.assertRaisesRegex(RuntimeError, "licence evidence"):
                            release_tool.validate_legal_documentation(root, require_backends=False)

    def test_legal_validation_requires_artifact_notices(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            legal = root / "share/opk/licenses"
            for name in ("python-numpy", "python-flatbuffers"):
                with self.subTest(component=name):
                    add_legal_payload(root)
                    shutil.rmtree(legal / name)
                    result = self.run_tool("validate-legal", "--package-root", str(root), "--require-python")
                    self.assertNotEqual(result.returncode, 0)
                    self.assertIn("licence evidence is missing", result.stderr)
                    # Cairn does not contain the OPK Python runtime or ExecuTorch.
                    release_tool.validate_legal_documentation(root, require_backends=False)
            for notice in ("LICENSE", "NOTICE", "third-party-licenses.md", "README.md"):
                with self.subTest(notice=notice):
                    add_legal_payload(root)
                    (legal / notice).unlink()
                    with self.assertRaisesRegex(RuntimeError, "licence evidence is missing"):
                        release_tool.validate_legal_documentation(root, require_backends=False)

    def test_legal_validation_accepts_demo_media(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            add_legal_payload(root)
            media = root / "work/data/images/GettyImages-1140581459-thumbnail.jpg"
            media.parent.mkdir(parents=True)
            media.write_bytes(b"image")
            release_tool.validate_legal_documentation(root, require_backends=False)
            release_tool.validate_legal_documentation(root, require_backends=False, require_python=True)

    def test_notice_collection_preserves_upstream_bytes_and_nested_notices(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source = root / "source"
            (source / "third-party/dependency").mkdir(parents=True)
            (source / "LICENSE").write_bytes(b"Upstream owner\r\nOriginal terms\r\n")
            (source / "third-party/dependency/NOTICE").write_text("Another owner\n")
            (source / "source.cpp").write_text("code")
            destination = root / "notices"
            release_tool.copy_legal_files(source, destination)
            self.assertEqual(
                release_tool.payload_files(destination),
                {Path("LICENSE"), Path("third-party/dependency/NOTICE")},
            )
            for path in ("LICENSE", "third-party/dependency/NOTICE"):
                self.assertEqual((source / path).read_bytes(), (destination / path).read_bytes())
            (source / "LICENSE").write_bytes(b"")
            with self.assertRaisesRegex(RuntimeError, "empty licence"):
                release_tool.copy_legal_files(source, root / "invalid")

    def test_validates_selected_model_and_opchain_payload(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            repo_root = root / "source"
            shared_root = repo_root / OPCHAINS_DIR / "tracking"
            shared_root.mkdir(parents=True)

            add_release_models(repo_root)
            (shared_root / "demo.json").write_text(
                json.dumps(
                    {
                        "ops": [
                            {
                                "id": ONNX_INFERENCE_OP,
                                "attributes": {
                                    "modelDescriptor": (
                                        "../../models/yolo26n-320/model.json"
                                    )
                                },
                            },
                            {
                                "id": ONNX_INFERENCE_OP,
                                "attributes": {
                                    "modelDescriptor": (
                                        "/work/config/models/ultraface-rfb-320/model.json"
                                    )
                                },
                            }
                        ]
                    }
                ),
                encoding="utf-8",
            )

            package_root = root / "package"
            release_tool.stage_models(
                SimpleNamespace(
                    repo_root=str(repo_root),
                    stage_root=str(package_root),
                )
            )
            staged_opchain = json.loads(
                (
                    package_root / "share/opk/opchains/tracking/demo.json"
                ).read_text(encoding="utf-8")
            )
            self.assertEqual(
                [
                    op["attributes"]["modelDescriptor"]
                    for op in staged_opchain["ops"]
                ],
                [
                    "../../models/yolo26n-320/model.json",
                    "../../models/ultraface-rfb-320/model.json",
                ],
            )
            release_tool.validate_release_payload(package_root, repo_root)

            model_path = package_root / "share/opk/models/yolo26n-320" / MODEL_DESCRIPTOR
            model = model_path.read_bytes()
            model_path.unlink()
            with self.assertRaisesRegex(RuntimeError, "models payload"):
                release_tool.validate_release_payload(package_root, repo_root)
            model_path.write_bytes(model)

            unexpected_model = model_path.with_name("unexpected.bin")
            unexpected_model.write_bytes(b"model")
            with self.assertRaisesRegex(RuntimeError, "only configuration files"):
                release_tool.validate_release_payload(package_root, None)
            unexpected_model.unlink()

            opchain_path = package_root / "share/opk/opchains/tracking/demo.json"
            opchain = opchain_path.read_bytes()
            opchain_path.unlink()
            with self.assertRaisesRegex(RuntimeError, "opchains payload"):
                release_tool.validate_release_payload(package_root, repo_root)
            opchain_path.write_bytes(opchain)

            model_opchain = package_root / "share/opk/models/yolo26n-320/opchain.json"
            model_opchain.write_text(
                json.dumps(
                    {"modelDescriptor": "/work/config/models/yolo26n-320/model.json"}
                ),
                encoding="utf-8",
            )
            with self.assertRaisesRegex(RuntimeError, "Build-machine path"):
                release_tool.validate_release_payload(package_root, repo_root)

    def test_stages_and_validates_descriptor_schemas(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            repo_root = root / "source"
            (repo_root / OPCHAINS_DIR).mkdir(parents=True)
            add_release_models(repo_root)
            nested_schema = repo_root / "config/schemas/v3/opchain/common.schema.json"
            nested_schema.parent.mkdir(parents=True)
            nested_schema.write_bytes(b'{"title": "common"}\n')
            legacy_schema = repo_root / "metadata/api/perception.schema.json"
            legacy_schema.parent.mkdir(parents=True)
            legacy_schema.write_text("{}\n", encoding="utf-8")

            package_root = root / "package"
            release_tool.stage_models(
                SimpleNamespace(repo_root=str(repo_root), stage_root=str(package_root))
            )
            packaged_schema = (
                package_root / "share/opk/schemas/json/v3/opchain/common.schema.json"
            )
            self.assertEqual(packaged_schema.read_bytes(), nested_schema.read_bytes())
            self.assertTrue(
                (package_root / "share/opk/schemas/json/v1/model.schema.json").is_file()
            )
            self.assertFalse(
                (package_root / "share/opk/schemas/json/perception.schema.json").exists()
            )
            release_tool.validate_release_payload(package_root, repo_root)

            packaged_schema.write_text("{}\n", encoding="utf-8")
            with self.assertRaisesRegex(RuntimeError, "differs from the selected source"):
                release_tool.validate_release_payload(package_root, repo_root)
            packaged_schema.write_bytes(nested_schema.read_bytes())
            (packaged_schema.parent / "extra.json").write_text("{}\n", encoding="utf-8")
            with self.assertRaisesRegex(RuntimeError, "schemas/json payload"):
                release_tool.validate_release_payload(package_root, repo_root)
            (packaged_schema.parent / "extra.json").unlink()
            packaged_schema.unlink()
            with self.assertRaisesRegex(RuntimeError, "schemas/json payload"):
                release_tool.validate_release_payload(package_root, repo_root)

    def test_standalone_validation_requires_descriptor_entrypoints(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            schemas = root / "share/opk/schemas/json"
            required = ("v1/pipeline.schema.json", "v2/model.schema.json", "v3/opchain.schema.json")
            for relative in required:
                path = schemas / relative
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text("{}\n", encoding="utf-8")
            release_tool.validate_release_payload(root, None)
            for relative in required:
                with self.subTest(missing=relative):
                    path = schemas / relative
                    path.unlink()
                    try:
                        with self.assertRaisesRegex(RuntimeError, "Required descriptor schemas are missing"):
                            release_tool.validate_release_payload(root, None)
                    finally:
                        path.write_text("{}\n", encoding="utf-8")

    def test_standalone_validation_requires_referenced_opchain_schema(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            schemas = root / "share/opk/schemas/json"
            shutil.copytree(REPO_ROOT / "config/schemas", schemas)
            release_tool.validate_release_payload(root, None)

            (schemas / "v3/opchain/common.schema.json").unlink()
            with self.assertRaisesRegex(RuntimeError, "urn:arm:opk:schema:opchain-common:v3"):
                release_tool.validate_release_payload(root, None)

    def test_rejects_unsafe_descriptor_schema_trees(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            schema_root = root / "schemas"
            schema_root.mkdir()
            schema = schema_root / "model.schema.json"
            schema.write_text("{}\n", encoding="utf-8")
            release_tool.validate_schema_tree(schema_root)

            schema.write_text("{", encoding="utf-8")
            with self.assertRaises(json.JSONDecodeError):
                release_tool.validate_schema_tree(schema_root)
            schema.write_text("{}\n", encoding="utf-8")
            (schema_root / "README").write_text("not JSON", encoding="utf-8")
            with self.assertRaisesRegex(RuntimeError, "not JSON"):
                release_tool.validate_schema_tree(schema_root)
            (schema_root / "README").unlink()
            (schema_root / "linked.json").symlink_to(schema)
            with self.assertRaisesRegex(RuntimeError, "non-regular entry"):
                release_tool.validate_schema_tree(schema_root)

    def test_standalone_package_rejects_missing_referenced_schema(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            package_root = Path(temporary)
            schemas = package_root / "share/opk/schemas/json"
            shutil.copytree(REPO_ROOT / "config/schemas", schemas)
            release_tool.validate_release_payload(package_root, None)
            for relative in ("v3/opchain/common.schema.json", "v3/opchain/ops/generic-postprocess.schema.json"):
                with self.subTest(missing=relative):
                    missing = schemas / relative
                    contents = missing.read_bytes()
                    missing.unlink()
                    with self.assertRaisesRegex(RuntimeError, "Unresolved"):
                        release_tool.validate_release_payload(package_root, None)
                    missing.write_bytes(contents)

    def test_packaged_schema_references_resolve_offline_with_fragments_and_scopes(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            add_release_models(root)
            schemas = root / "config/schemas"
            entry = schemas / "v3/opchain.schema.json"
            common = schemas / "v3/common.schema.json"
            release_tool.write_json(common, {
                "$id": "urn:test:common",
                "$defs": {"value": {"$anchor": "value", "type": "string"}},
                "$ref": "#/$defs/value",
            })
            for ref in ("common.schema.json#/$defs/value", "urn:test:common#value"):
                with self.subTest(ref=ref):
                    release_tool.write_json(entry, {"$ref": ref})
                    release_tool.validate_schema_tree(schemas)
            # Local fragments use an embedded resource's own ID scope. A reference
            # cycle is valid and must not make the dependency check recurse forever.
            release_tool.write_json(entry, {
                "$id": "urn:test:entry",
                "$defs": {"embedded": {"$id": "urn:test:embedded", "$ref": "urn:test:entry"}},
                "$ref": "urn:test:embedded",
                "examples": [{"$ref": "not-a-schema-reference"}],
                "default": {"$ref": "also-instance-data"},
            })
            release_tool.validate_schema_tree(schemas)
            release_tool.write_json(entry, {
                "$defs": {"embedded": {"$id": "urn:test:embedded", "$defs": {"value": False},
                                       "$ref": "#/$defs/value"}},
            })
            release_tool.validate_schema_tree(schemas)

            release_tool.write_json(entry, {"$defs": {"a/b~c": False}, "$ref": "#/$defs/a~1b~0c"})
            release_tool.validate_schema_tree(schemas)
            release_tool.write_json(entry, {"$defs": {"node": {"$dynamicAnchor": "node"}}, "$dynamicRef": "#node"})
            release_tool.validate_schema_tree(schemas)
            release_tool.write_json(entry, {"$dynamicRef": "#missing"})
            with self.assertRaisesRegex(RuntimeError, "Unresolved.*dynamicRef"):
                release_tool.validate_schema_tree(schemas)

            outside = root / "outside.schema.json"
            release_tool.write_json(outside, {})
            for ref in ("urn:test:missing", "urn:test:common#/$defs/missing", "urn:test:common#missing",
                        "common.schema.json#/$defs/missing", "https://example.invalid/schema", outside.as_uri()):
                with self.subTest(ref=ref):
                    release_tool.write_json(entry, {"$ref": ref})
                    with self.assertRaisesRegex(RuntimeError, "Unresolved"):
                        release_tool.validate_schema_tree(schemas)

    def test_rejects_colliding_schema_resource_ids(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            schemas = Path(temporary)
            first, second = schemas / "first.json", schemas / "second.json"
            duplicate = "https://example.test/shared"
            for document in (
                {"$id": duplicate, "type": "string"},
                {"$id": "https://example.test/base", "$defs": {
                    "embedded": {"$id": "shared", "type": "string"}}},
                {"$id": second.as_uri(), "type": "string"},
            ):
                with self.subTest(document=document):
                    release_tool.write_json(first, document)
                    release_tool.write_json(second, {"$id": duplicate, "type": "number"})
                    with self.assertRaisesRegex(RuntimeError, "Duplicate schema resource") as error:
                        release_tool.validate_schema_tree(schemas)
                    self.assertIn("first.json", str(error.exception))
                    self.assertIn("second.json", str(error.exception))
            second.unlink()
            release_tool.write_json(first, {"$id": "https://example.test/root", "$defs": {
                "a": {"$id": "shared", "type": "string"},
                "b": {"$id": "./shared#", "type": "number"}}})
            with self.assertRaisesRegex(RuntimeError, "Duplicate schema resource"):
                release_tool.validate_schema_tree(schemas)
            # Identical relative names in different scopes are distinct. Instance
            # data is not a schema resource, even if it contains an apparent $id.
            release_tool.write_json(first, {"$id": "https://example.test/a/", "$defs": {
                "child": {"$id": "shared"}}, "examples": [{"$id": duplicate}, {"$id": duplicate}]})
            release_tool.write_json(second, {"$id": "https://example.test/b/", "$defs": {
                "child": {"$id": "shared"}}})
            release_tool.validate_schema_tree(schemas)

    def test_validates_perception_sdk_triplet(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            sdk_root = root / "perception-sdk"
            archive = add_perception_sdk(sdk_root, version="1.0.0")
            repo_root = root / "source"
            add_release_identity(repo_root, product_version="0.1.4", sdk_version="1.0.0")

            with patch.object(release_tool.subprocess, "run") as verifier:
                release_tool.validate_perception_sdk(
                    sdk_root, SOURCE_COMMIT, repo_root
                )
            verifier.assert_called_once_with(
                [
                    str(repo_root / "scripts/perception-sdk.sh"),
                    "verify",
                    str(archive),
                    "--require-sidecars",
                ],
                check=True,
                cwd=repo_root,
            )

            with patch.object(release_tool.subprocess, "run"):
                release_tool.validate_perception_sdk(sdk_root, SOURCE_COMMIT)

            (sdk_root / "extra").write_text("extra", encoding="utf-8")
            with self.assertRaisesRegex(RuntimeError, "matching triplet"):
                release_tool.validate_perception_sdk(sdk_root, SOURCE_COMMIT)
            (sdk_root / "extra").unlink()
            (sdk_root / f"{archive.name}.sha256").unlink()
            with self.assertRaisesRegex(RuntimeError, "matching triplet"):
                release_tool.validate_perception_sdk(sdk_root, SOURCE_COMMIT)

    def test_rejects_invalid_perception_sdk_provenance_and_entries(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            sdk_root = root / "perception-sdk"
            archive = add_perception_sdk(sdk_root, dirty=True)
            provenance = sdk_root / f"{archive.name}.provenance.json"

            with (
                patch.object(release_tool.subprocess, "run"),
                self.assertRaisesRegex(RuntimeError, "dirty=false"),
            ):
                release_tool.validate_perception_sdk(sdk_root, SOURCE_COMMIT)

            provenance.write_text(
                json.dumps({"dirty": False, "repository_commit": "invalid"}),
                encoding="utf-8",
            )
            with (
                patch.object(release_tool.subprocess, "run"),
                self.assertRaisesRegex(RuntimeError, "commit is invalid"),
            ):
                release_tool.validate_perception_sdk(sdk_root, SOURCE_COMMIT)

            provenance.unlink()
            provenance.symlink_to(archive)
            with self.assertRaisesRegex(RuntimeError, "regular files"):
                release_tool.validate_perception_sdk(sdk_root, SOURCE_COMMIT)

    def test_rejects_perception_sdk_selected_source_mismatch_and_verify_failure(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            sdk_root = root / "perception-sdk"
            add_perception_sdk(sdk_root)
            repo_root = root / "source"
            add_release_identity(repo_root, product_version="0.1.4", sdk_version="1.0.0")

            with self.assertRaisesRegex(RuntimeError, "version does not match"):
                release_tool.validate_perception_sdk(
                    sdk_root, SOURCE_COMMIT, repo_root
                )

            add_release_identity(repo_root, product_version="0.1.4")
            with (
                patch.object(release_tool.subprocess, "run"),
                self.assertRaisesRegex(RuntimeError, "commit does not match"),
            ):
                release_tool.validate_perception_sdk(sdk_root, "b" * 40, repo_root)

            with (
                patch.object(
                    release_tool.subprocess,
                    "run",
                    side_effect=subprocess.CalledProcessError(1, "verify"),
                ),
                self.assertRaises(subprocess.CalledProcessError),
            ):
                release_tool.validate_perception_sdk(sdk_root, SOURCE_COMMIT)

    def test_preparation_requires_matching_changelog(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            add_release_identity(root)
            (root / "CHANGELOG.md").write_text("# Changelog\n", encoding="utf-8")
            arguments = (
                "prepare",
                "--repo-root",
                str(root),
                "--commit",
                "a" * 40,
            )

            final = self.run_tool(*arguments)
            self.assertNotEqual(final.returncode, 0)
            self.assertIn("no non-empty 0.1.0 section", final.stderr)

            (root / "CHANGELOG.md").write_text(
                "# Changelog\n\n## [0.1.0]\n\nInitial release\n", encoding="utf-8"
            )
            final = self.run_tool(*arguments)
            self.assertEqual(final.returncode, 0, final.stderr)
            self.assertIn("version=0.1.0", final.stdout.splitlines())

    def test_published_version_check_rejects_each_destination(self) -> None:
        destinations = ("GitHub tag", "GitHub release", "Artifactory destination")
        for existing in range(len(destinations)):
            with self.subTest(destination=destinations[existing]):
                checked = 0

                def open_version(request, timeout):
                    nonlocal checked
                    self.assertEqual(timeout, 15)
                    current = checked
                    checked += 1
                    if current == existing:
                        return nullcontext()
                    raise HTTPError(request.full_url, 404, "Not Found", {}, None)

                with patch.object(release_tool, "urlopen", side_effect=open_version):
                    with self.assertRaisesRegex(RuntimeError, destinations[existing]):
                        release_tool.check_published_version("0.1.0", "arm/open-perception-kit", "token")
                self.assertEqual(checked, existing + 1)

        seen = []

        def missing_version(request, timeout):
            seen.append(request.full_url)
            raise HTTPError(request.full_url, 404, "Not Found", {}, None)

        with patch.object(release_tool, "urlopen", side_effect=missing_version):
            release_tool.check_published_version("0.1.0", "arm/open-perception-kit", "token")
        self.assertEqual(len(seen), len(destinations))
        self.assertTrue(seen[0].endswith("/git/ref/tags/v0.1.0"))
        self.assertTrue(seen[1].endswith("/releases/tags/v0.1.0"))
        self.assertTrue(seen[2].endswith("/v0.1.0/"))

    def test_published_version_check_fails_on_unavailable_destination(self) -> None:
        for error in (HTTPError("url", 403, "Forbidden", {}, None), URLError("offline")):
            with self.subTest(error=error):
                with patch.object(release_tool, "urlopen", side_effect=error):
                    with self.assertRaisesRegex(RuntimeError, "Could not check GitHub tag"):
                        release_tool.check_published_version("0.1.0", "arm/open-perception-kit", "token")

    def test_crate_publication_decision(self) -> None:
        content = b"unchanged SDK crate"
        metadata = {
            "crate": "open_perception_kit", "num": "1.0.0", "yanked": False,
            "checksum": hashlib.sha256(content).hexdigest(),
        }
        cases = (
            (HTTPError("url", 404, "Not Found", {}, None), 0, "true"),
            ({"version": metadata}, 0, "false"),
            ({"version": {**metadata, "checksum": "0" * 64}}, 1, ""),
            ({"version": {**metadata, "yanked": True}}, 1, ""),
            ({"version": {**metadata, "num": "0.1.4"}}, 1, ""),
            ({"version": {**metadata, "crate": "another_crate"}}, 1, ""),
            ({"version": {**metadata, "checksum": "bad"}}, 1, ""),
            ({"version": {**metadata, "yanked": None}}, 1, ""),
            ({}, 1, ""),
            ([], 1, ""),
            (HTTPError("url", 403, "Forbidden", {}, None), 1, ""),
            (HTTPError("url", 500, "Server error", {}, None), 1, ""),
            (URLError("offline"), 1, ""),
        )
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            crate = root / "open_perception_kit-1.0.0.crate"
            crate.write_bytes(content)
            output = root / "output"
            argv = [str(TOOL), "check-crate", "--sdk-version", "1.0.0", "--crate", str(crate)]
            for response, status, publish in cases:
                with self.subTest(response=response):
                    output.write_text("")

                    def open_version(request, timeout):
                        self.assertEqual(timeout, 15)
                        self.assertEqual(request.full_url,
                                         "https://crates.io/api/v1/crates/open_perception_kit/1.0.0")
                        self.assertIsNone(request.get_header("Authorization"))
                        if isinstance(response, Exception):
                            raise response
                        return io.StringIO(json.dumps(response))

                    with patch.object(release_tool, "urlopen", side_effect=open_version), \
                            patch.object(sys, "argv", argv), \
                            patch.dict(os.environ, {"GITHUB_OUTPUT": str(output)}), \
                            patch.object(sys, "stderr", io.StringIO()):
                        self.assertEqual(release_tool.main(), status)
                    self.assertEqual(output.read_text(),
                                     f"publish_crate={publish}\n" if publish else "")

    def test_sdk_reuse_checks_every_language_payload(self) -> None:
        version = "1.0.0"
        prefix = f"open-perception-kit-{version}/"
        payloads = {
            "cpp/sdk.h": b"header", "python/sdk.whl": b"wheel", "rust/src/lib.rs": b"crate",
            "typescript/sdk.tgz": b"npm", "schemas/packet.fbs": b"schema",
        }

        def bundle(contents, receipt):
            result = io.BytesIO()
            with zipfile.ZipFile(result, "w") as archive:
                archive.writestr(prefix + "open-perception-kit-release-manifest.json", json.dumps({
                    "artifact": {"name": "open-perception-kit", "version": version},
                }))
                archive.writestr(prefix + "metadata/receipt.json", receipt)
                for name, content in contents.items():
                    archive.writestr(prefix + name, content)
            return result.getvalue()

        previous = bundle(payloads, "old receipt")
        package = io.BytesIO()
        with tarfile.open(fileobj=package, mode="w:gz") as archive:
            entry = tarfile.TarInfo("opk-0.1.4-linux-aarch64/share/opk/open-perception-kit/" + prefix[:-1] + ".zip")
            entry.size = len(previous)
            archive.addfile(entry, io.BytesIO(previous))
        crate_content = b"same published crate"
        metadata = {"version": {
            "crate": "open_perception_kit", "num": version, "yanked": False,
            "checksum": hashlib.sha256(crate_content).hexdigest(),
        }}
        release = {"tag_name": "v0.1.4", "draft": False, "prerelease": False,
                   "assets": [{"name": "opk-0.1.4-linux-aarch64.tar.gz"}]}

        def crate_link(tag, sdk_version):
            return (f"https://artifacts.tools.arm.com/open-perception-kit/{tag}/"
                    f"opk-release-artifacts/open_perception_kit-{sdk_version}.crate")

        matching = crate_link("v0.1.4", version)
        release["body"] = f"### Artifactory\r\n\r\n{matching}\r\n"
        newer = {"tag_name": "v0.1.5", "draft": False, "prerelease": False,
                 "assets": [{"name": "opk-0.1.5-linux-aarch64.tar.gz"}],
                 "body": "### Artifactory\r\n\r\n" + crate_link("v0.1.5", "1.1.0") + "\r\n"}
        requested = []

        def published(request, timeout):
            url = request if isinstance(request, str) else request.full_url
            requested.append(url)
            if url.startswith("https://crates.io/"):
                return io.StringIO(json.dumps(metadata))
            if url.startswith("https://api.github.com/"):
                return io.StringIO(json.dumps([newer, release] if url.endswith("page=1") else []))
            self.assertEqual(
                url, "https://github.com/arm/open-perception-kit/releases/download/v0.1.4/opk-0.1.4-linux-aarch64.tar.gz")
            return io.BytesIO(package.getvalue())

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            crate = root / f"open_perception_kit-{version}.crate"
            crate.write_bytes(crate_content)
            candidate = root / "sdk.zip"
            for changed in (None, *payloads):
                with self.subTest(changed=changed):
                    contents = dict(payloads)
                    if changed:
                        contents[changed] = b"changed payload"
                    candidate.write_bytes(bundle(contents, "new receipt"))
                    argv = [str(TOOL), "check-sdk", "--sdk-version", version, "--crate", str(crate),
                            "--archive", str(candidate), "--repository", "arm/open-perception-kit"]
                    with patch.object(release_tool, "urlopen", side_effect=published), \
                            patch.object(sys, "argv", argv), patch.object(sys, "stderr", io.StringIO()) as errors, \
                            patch.object(release_tool, "write_github_output"):
                        self.assertEqual(release_tool.main(), 1 if changed else 0)
                    if changed:
                        self.assertIn("bump the SDK version", errors.getvalue())
            self.assertTrue(any("releases/download/" in url for url in requested))
            candidate.write_bytes(bundle(payloads, "new receipt"))
            with patch.object(release_tool, "urlopen", side_effect=HTTPError("url", 404, "Not Found", {}, None)) as network, \
                    patch.object(release_tool, "write_github_output"):
                release_tool.check_sdk(version, crate, candidate, "arm/open-perception-kit", "token")
                network.assert_called_once()
            other = crate_link("v0.1.4", "1.1.0")
            for body in (None, other, f"### Changelog\n{other}", f"### Artifactory\n{matching}\n{other}",
                         f"### Artifactory\n{matching}\n### Artifactory\n{other}"):
                release["body"] = body
                with self.subTest(body=body), patch.object(release_tool, "urlopen", side_effect=published), \
                        patch.object(release_tool, "write_github_output"):
                    release_tool.check_sdk(version, crate, candidate, "arm/open-perception-kit", "token")
            with self.assertRaisesRegex(RuntimeError, "unexpected root"):
                release_tool.sdk_payloads(candidate, "0.1.4")
            release["assets"] = []
            with patch.object(release_tool, "urlopen", side_effect=published), \
                    patch.object(release_tool, "write_github_output"), \
                    self.assertRaisesRegex(RuntimeError, "cannot verify reuse"):
                release_tool.check_sdk(version, crate, candidate, "arm/open-perception-kit", "token")

    def test_cargo_publish_recovers_only_an_identical_unyanked_winner(self) -> None:
        content = b"expected crate"
        missing = HTTPError("url", 404, "Not Found", {}, None)
        metadata = {"crate": "open_perception_kit", "num": "1.0.0", "yanked": False,
                    "checksum": hashlib.sha256(content).hexdigest()}
        cases = (
            ({"version": metadata}, None),
            ({"version": {**metadata, "checksum": "0" * 64}}, RuntimeError),
            ({"version": {**metadata, "yanked": True}}, RuntimeError),
            (missing, subprocess.CalledProcessError),
            (URLError("offline"), RuntimeError),
        )
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            crate = root / "open_perception_kit-1.0.0.crate"
            crate.write_bytes(content)
            with patch.object(release_tool, "urlopen", return_value=io.StringIO(json.dumps({"version": metadata}))), \
                    patch.object(release_tool, "write_github_output"), patch.object(release_tool.subprocess, "run") as cargo:
                release_tool.publish_crate("1.0.0", crate, root)
                cargo.assert_not_called()
            with patch.object(release_tool, "urlopen", side_effect=missing) as network, \
                    patch.object(release_tool, "write_github_output"), patch.object(release_tool.subprocess, "run") as cargo:
                release_tool.publish_crate("1.0.0", crate, root)
                cargo.assert_called_once()
                network.assert_called_once()
            for winner, error in cases:
                with self.subTest(winner=winner):
                    response = winner if isinstance(winner, Exception) else io.StringIO(json.dumps(winner))
                    with patch.object(release_tool, "urlopen", side_effect=[missing, response]) as network, \
                            patch.object(release_tool, "write_github_output"), \
                            patch.object(release_tool.subprocess, "run", side_effect=subprocess.CalledProcessError(101, "cargo")) as cargo:
                        with self.assertRaises(error) if error else nullcontext():
                            release_tool.publish_crate("1.0.0", crate, root)
                        self.assertEqual(network.call_count, 2)
                        cargo.assert_called_once_with(
                            ["cargo", "publish", "--locked", "--registry", "crates-io"], cwd=root, check=True)

    def test_crate_check_validates_local_input_before_network(self) -> None:
        with tempfile.TemporaryDirectory() as temporary, \
                patch.object(release_tool, "urlopen") as network:
            root = Path(temporary)
            for version, name, error in (
                ("1.0.0", "open_perception_kit-0.1.4.crate", RuntimeError),
                ("1.0.0-dev.0", "open_perception_kit-1.0.0-dev.0.crate", RuntimeError),
                ("1.0.0", "open_perception_kit-1.0.0.crate", FileNotFoundError),
            ):
                with self.subTest(version=version, name=name), self.assertRaises(error):
                    release_tool.check_crate(version, root / name)
            network.assert_not_called()

    def test_model_path_cannot_escape_its_directory(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            model_root = root / "config/models/mobilegaze-mobilenet-v2"
            model_root.mkdir(parents=True)
            (root / OPCHAINS_DIR).mkdir(parents=True)
            (root / "config/models/escape.onnx").write_bytes(b"model")
            (model_root / MODEL_DESCRIPTOR).write_text(
                json.dumps({"modelFile": "../escape.onnx"}), encoding="utf-8"
            )
            (model_root / "opchain.json").write_text(
                json.dumps(
                    {
                        "ops": [
                            {
                                "id": ONNX_INFERENCE_OP,
                                "attributes": {"modelDescriptor": MODEL_DESCRIPTOR},
                            }
                        ]
                    }
                ),
                encoding="utf-8",
            )
            completed = self.run_tool(
                "stage-models",
                "--repo-root",
                str(root),
                "--stage-root",
                str(root / "stage"),
            )
            self.assertNotEqual(completed.returncode, 0)
            self.assertIn("safe relative path", completed.stderr)


if __name__ == "__main__":
    unittest.main()
