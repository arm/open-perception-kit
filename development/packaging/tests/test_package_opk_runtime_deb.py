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
# Copyright (C) 2026 Arm Limited. All rights reserved.

import hashlib
import json
import os
import shutil
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


REPO_ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO_ROOT))

from scripts.release import ReleaseTool  # noqa: E402

ONNX_VERSION = json.loads((REPO_ROOT / "requirements/build.json").read_text())["onnxruntime"]
PACKAGE_SCRIPT = (
    REPO_ROOT / "scripts/private/packaging/package-opk-runtime-deb.sh"
)


class PackageOpkRuntimeDebTests(unittest.TestCase):
    def run_command(
        self,
        arguments: list[str],
        *,
        cwd: Path | None = None,
        env: dict[str, str] | None = None,
        umask: int = -1,
    ) -> subprocess.CompletedProcess[str]:
        try:
            return subprocess.run(
                arguments,
                check=True,
                cwd=cwd,
                env=env,
                umask=umask,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )
        except subprocess.CalledProcessError as error:
            self.fail(
                f"command failed: {arguments!r}\n"
                f"stdout:\n{error.stdout}\n"
                f"stderr:\n{error.stderr}"
            )

    def compile_library(
        self,
        output: Path,
        runpath: str,
        soname: str = "",
        link_library: Path | None = None,
        cxx: bool = False,
    ) -> None:
        source = output.with_suffix(".cpp" if cxx else ".c")
        if cxx:
            source.write_text(
                "#include <string>\n"
                'extern "C" unsigned long opk_package_fixture(void) {\n'
                '    return std::string{"opk"}.size();\n'
                "}\n",
                encoding="utf-8",
            )
        elif link_library is None:
            source.write_text(
                '#include <stdio.h>\nvoid opk_package_fixture(void) { puts("opk"); }\n',
                encoding="utf-8",
            )
        else:
            source.write_text(
                "void opk_package_fixture(void);\n"
                "void opk_link_fixture(void) { opk_package_fixture(); }\n",
                encoding="utf-8",
            )
        command = [
            "c++" if cxx else "cc",
            "-shared",
            "-fPIC",
            str(source),
            f"-Wl,-rpath,{runpath}",
            "-o",
            str(output),
        ]
        if soname:
            command.insert(-2, f"-Wl,-soname,{soname}")
        if link_library is not None:
            command.insert(-2, str(link_library))
        self.run_command(command)
        source.unlink()

    def test_builds_runtime_package_with_expected_payload(self) -> None:
        self.build_runtime_package(False)

    def test_includes_locked_tokenizer_closure_in_postinstall(self) -> None:
        self.build_runtime_package(True)

    def build_runtime_package(self, tokenizer: bool) -> None:
        architecture = self.run_command(
            ["dpkg-architecture", "-qDEB_BUILD_ARCH"]
        ).stdout.strip()
        multiarch = self.run_command(
            ["dpkg-architecture", "-qDEB_BUILD_MULTIARCH"]
        ).stdout.strip()

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            build_dir = root / "build"
            installed_libdir = f"lib/{multiarch}"
            install_fixture = root / "install-fixture/usr" / installed_libdir
            plugin_root = install_fixture / "gstreamer-1.0"
            private_root = install_fixture / "opk"
            python_share = root / "install-fixture/usr/share/opk/python"
            web_root = root / "install-fixture/usr/web/content"
            onnx_license_dir = root / "onnxruntime-licenses"
            executorch_license_dir = root / "executorch-licenses"
            flatbuffers_schema_dir = root / "flatbuffers-schemas"
            repo_root = root / "repo"
            docs_root = repo_root / "docs"
            output = root / f"opk-runtime_0.3.1-1_{architecture}.deb"
            extracted = root / "extracted"
            control_root = root / "control"
            build_dir.mkdir()
            plugin_root.mkdir(parents=True)
            private_root.mkdir(parents=True)
            python_share.mkdir(parents=True)
            web_root.mkdir(parents=True)
            onnx_license_dir.mkdir()
            (executorch_license_dir / "third-party/example").mkdir(parents=True)
            flatbuffers_schema_dir.mkdir()
            (repo_root / "scripts").mkdir(parents=True)
            (docs_root / "public/how-to").mkdir(parents=True)
            (docs_root / "arch").mkdir()
            (docs_root / "public/how-to/example.md").write_text(
                "# Example\n", encoding="utf-8"
            )
            (docs_root / "arch/example.md").write_text(
                "# Architecture\n", encoding="utf-8"
            )

            for name in (
                "libopkcomm.so",
                "libopkinfer.so",
                "libopkprompt.so",
                "libopkosd.so",
                "libopkperformance.so",
                "libopksink.so",
                "libopksrc.so",
                "libopktracker.so",
            ):
                self.compile_library(plugin_root / name, "$ORIGIN/../opk")

            (repo_root / "requirements").mkdir()
            (repo_root / "requirements/build.json").write_text(
                json.dumps({"onnxruntime": ONNX_VERSION}), encoding="utf-8"
            )
            onnx_runtime = root / f"libonnxruntime.so.{ONNX_VERSION}"
            self.compile_library(
                onnx_runtime,
                "$ORIGIN",
                soname="libonnxruntime.so.1",
            )
            for name in (
                "LICENSE",
                "ThirdPartyNotices.txt",
                "GIT_COMMIT_ID",
                "VERSION_NUMBER",
            ):
                (onnx_license_dir / name).write_text(
                    f"ONNX Runtime {name}\n", encoding="utf-8"
                )
            for name in ("LICENSE", "GIT_COMMIT_ID", "VERSION_NUMBER"):
                (executorch_license_dir / name).write_text(
                    f"ExecuTorch {name}\n", encoding="utf-8"
                )
            (executorch_license_dir / "third-party/example/LICENSE").write_text(
                "Example third-party license\n", encoding="utf-8"
            )
            for name in ("common.fbs", "frame_context.fbs"):
                (flatbuffers_schema_dir / name).write_text(
                    f"// {name}\n", encoding="utf-8"
                )
            for name in (
                "libopk-common.so",
                "libopk-onnx.so",
                "opk-runtime.so",
                "opk-executorch-ops.so",
                "opk-gpu-ops.so",
                "opk-std-ops.so",
            ):
                self.compile_library(
                    private_root / name,
                    "$ORIGIN",
                    cxx=name == "libopk-common.so",
                )
            self.compile_library(
                private_root / "opk-onnx-ops.so",
                "$ORIGIN",
                link_library=onnx_runtime,
            )

            python_extension = root / "numpy-fixture.so"
            python_extension_source = root / "numpy-fixture.cpp"
            python_extension_source.write_text(
                "#include <string>\n"
                "extern \"C\" unsigned long opk_numpy_fixture(void) {\n"
                "    return std::string{\"opk\"}.size();\n"
                "}\n",
                encoding="utf-8",
            )
            self.run_command(
                [
                    "c++",
                    "-shared",
                    "-fPIC",
                    str(python_extension_source),
                    "-o",
                    str(python_extension),
                ]
            )

            release_tool = repo_root / "scripts/release/ReleaseTool.py"
            release_tool.parent.mkdir(parents=True)
            release_tool.write_text(
                "import json, os, pathlib, shutil, sys\n"
                f"sys.path.insert(0, {str(REPO_ROOT)!r})\n"
                "from scripts.release.ReleaseTool import (MLWL_RUNTIME_LIBRARY, MLWL_LEGAL_NOTICES,\n"
                "                                         copy_legal_files, validate_mlwl_runtime,\n"
                "                                         validate_python_operation_runtime)\n"
                "if __name__ == '__main__':\n"
                "    root = pathlib.Path(sys.argv[sys.argv.index('--stage-root') + 1])\n"
                "    if sys.argv[1] == 'stage-legal':\n"
                "        (root / 'share/opk/licenses').mkdir(parents=True)\n"
                "        (root / 'share/opk/licenses/NOTICE').write_bytes(b'Original notice\\r\\n')\n"
                "        sys.exit(0)\n"
                "    target = root / 'share/opk/python'\n"
                "    target.mkdir(parents=True, exist_ok=True)\n"
                "    modules = ('open_perception_kit',) if '--distribution' in sys.argv "
                "else ('flatbuffers', 'numpy', 'open_perception_kit')\n"
                "    for module in modules:\n"
                "        (target / module).mkdir(exist_ok=True)\n"
                "    if 'numpy' in modules:\n"
                "        (target / 'numpy/_core').mkdir()\n"
                "        shutil.copy2(os.environ['OPK_TEST_PYTHON_EXTENSION'], "
                "target / 'numpy/_core/_fixture.so')\n"
                "    (target / 'opk-runtime.json').write_text(json.dumps({\n"
                "        'distributions': {\n"
                "            'open-perception-kit': '0.3.1',\n"
                "        }\n"
                "    }) + '\\n')\n",
                encoding="utf-8",
            )
            (repo_root / "development/ops-python").mkdir(parents=True)
            (repo_root / "tools/perception").mkdir(parents=True)
            lock = json.loads((REPO_ROOT / "development/ops-python/runtime.json").read_text())
            # A fixed production package name must fail against this fixture.
            major, minor = lock["python"]["version"].split(".")
            python_minor = f"{major}.{int(minor) + 1}"
            libpython = root / f"libpython{python_minor}.so.1.0"
            self.compile_library(libpython, "", soname=libpython.name)
            self.compile_library(private_root / "opk-python-ops.so", "$ORIGIN", link_library=libpython)
            self.assertEqual(ReleaseTool.validate_python_operation_runtime(private_root), libpython.name)
            (repo_root / "development/ops-python/runtime.json").write_text(
                json.dumps(
                    {
                        "python": {"version": python_minor},
                        **({"tokenizer": {
                            name: {"version": "1.2.3", "wheels": {
                                arch: {"url": f"https://example.test/{name}-{arch}.whl", "sha256": "c" * 64}
                                for arch in ("x86_64", "aarch64")}}
                            for name in ("ftfy", "regex", "wcwidth")
                        }} if tokenizer else {}),
                        "numpy": {
                            "version": "2.4.2",
                            "wheels": {
                                "x86_64": {
                                    "url": "https://example.test/numpy-amd64.whl",
                                    "sha256": "a" * 64,
                                },
                                "aarch64": {
                                    "url": "https://example.test/numpy-arm64.whl",
                                    "sha256": "b" * 64,
                                },
                            },
                        },
                    }
                ),
                encoding="utf-8",
            )
            (repo_root / "tools/perception/sdk.json").write_text(
                json.dumps(
                    {
                        "flatbuffers": {
                            "version": "25.9.23",
                            "python_wheel": {
                                "url": "https://example.test/flatbuffers.whl",
                                "sha256": "c" * 64,
                            },
                        }
                    }
                ),
                encoding="utf-8",
            )
            shutil.copy2(REPO_ROOT / "development/ops-python/opk_detection_filter.py", python_share)
            (python_share / "opk_python_ops.pyi").write_text(
                "", encoding="utf-8"
            )
            (web_root / "index.html").write_text(
                "<!doctype html><title>OPK</title>\n", encoding="utf-8"
            )
            (web_root / "opk-web.js").write_text("", encoding="utf-8")
            fake_meson = root / "meson"
            fake_meson.write_text(
                "#!/usr/bin/env bash\ncp -a \"${OPK_TEST_INSTALL_FIXTURE}/.\" \"${DESTDIR}/\"\n",
                encoding="utf-8",
            )
            fake_meson.chmod(0o755)

            environment = os.environ.copy()
            environment["LD_LIBRARY_PATH"] = str(root)
            environment["OPK_TEST_INSTALL_FIXTURE"] = str(
                root / "install-fixture"
            )
            environment["OPK_TEST_PYTHON_EXTENSION"] = str(python_extension)
            package_command = [
                str(PACKAGE_SCRIPT),
                "--build-dir", str(build_dir),
                "--meson", str(fake_meson),
                "--repo-root", str(repo_root),
                "--installed-prefix", "/usr",
                "--installed-libdir", installed_libdir,
                "--python-runtime", os.sys.executable,
                "--onnx-runtime", str(onnx_runtime),
                "--onnx-license-dir", str(onnx_license_dir),
                "--executorch-license-dir", str(executorch_license_dir),
                "--flatbuffers-schema-dir", str(flatbuffers_schema_dir),
                "--version", "0.3.1",
                "--revision", "1",
                "--architecture", architecture,
                "--multiarch", multiarch,
                "--output", str(output),
            ]
            descriptor_path = repo_root / "development/ops-python/runtime.json"
            descriptor = descriptor_path.read_text()
            stale = json.loads(descriptor)
            stale["python"]["version"] = lock["python"]["version"]
            descriptor_path.write_text(json.dumps(stale))
            rejected = subprocess.run(package_command, env=environment, capture_output=True, text=True)
            self.assertNotEqual(rejected.returncode, 0)
            self.assertIn(f"Python operation requires {libpython.name}", rejected.stderr)
            self.assertFalse(output.exists())
            descriptor_path.write_text(descriptor)
            self.run_command(package_command, env=environment)

            self.assertTrue(output.is_file())
            self.run_command(
                ["dpkg-deb", "--extract", str(output), str(extracted)]
            )
            self.run_command(
                ["dpkg-deb", "--control", str(output), str(control_root)]
            )
            control = self.run_command(
                ["dpkg-deb", "--field", str(output)]
            ).stdout
            self.assertIn("Package: opk-runtime", control)
            self.assertIn("Version: 0.3.1-1", control)
            self.assertIn(f"Architecture: {architecture}", control)
            self.assertIn("ca-certificates", control)
            self.assertIn("gstreamer1.0-plugins-bad", control)
            depends = self.run_command(["dpkg-deb", "--field", str(output), "Depends"]).stdout.strip().split(", ")
            self.assertIn(f"libpython{python_minor}", depends)
            self.assertIn(f"python{python_minor}", depends)
            self.assertIn("python3-pip", control)
            self.assertIn("libstdc++6", control)
            self.assertTrue((extracted / f"usr/lib/{multiarch}/opk/libopk-onnx.so").is_file())
            self.assertNotIn("libonnxruntime", control)
            self.assertNotIn("libvulkan1", control)
            self.assertFalse((extracted / f"usr/lib/{multiarch}/opk/opk-mlwl-ops.so").exists())

            packaged_plugins = {
                path.name
                for path in (
                    extracted / f"usr/lib/{multiarch}/gstreamer-1.0"
                ).iterdir()
            }
            self.assertEqual(
                packaged_plugins,
                {
                    "libopkcomm.so",
                    "libopkinfer.so",
                    "libopkprompt.so",
                    "libopkosd.so",
                    "libopkperformance.so",
                    "libopksink.so",
                    "libopksrc.so",
                    "libopktracker.so",
                },
            )
            self.assertTrue(
                (
                    extracted
                    / f"usr/lib/{multiarch}/opk/opk-executorch-ops.so"
                ).is_file()
            )
            self.assertTrue(
                (
                    extracted
                    / f"usr/lib/{multiarch}/opk/opk-runtime.so"
                ).is_file()
            )
            self.assertTrue(
                (extracted / f"usr/lib/{multiarch}/opk/opk-gpu-ops.so").is_file()
            )
            self.assertTrue(
                (
                    extracted
                    / f"usr/lib/{multiarch}/opk/opk-python-ops.so"
                ).is_file()
            )
            self.assertFalse(
                (extracted / "usr/share/opk/python/numpy").exists()
            )
            self.assertFalse(
                (extracted / "usr/share/opk/python/flatbuffers").exists()
            )
            self.assertTrue(
                (extracted / "usr/share/opk/python/open_perception_kit").is_dir()
            )
            self.assertTrue(
                (extracted / "usr/share/opk/python/opk_python_ops.pyi").is_file()
            )
            self.assertTrue((extracted / "usr/share/opk/python/opk_detection_filter.py").is_file())
            postinst = (control_root / "postinst").read_text(encoding="utf-8")
            self.run_command(["sh", "-n", str(control_root / "postinst")])
            self.assertIn(f"/usr/bin/python{python_minor} -m pip install", postinst)
            expected_numpy_wheel = {
                "amd64": "numpy-amd64.whl",
                "arm64": "numpy-arm64.whl",
            }[architecture]
            self.assertIn(expected_numpy_wheel, postinst)
            self.assertIn("flatbuffers.whl", postinst)
            if tokenizer:
                for name in ("ftfy", "regex", "wcwidth"):
                    self.assertIn(f"{name}=1.2.3:" + "c" * 64, postinst)
                    self.assertIn(f"{name}-", postinst)
                    self.assertIn(f'"{name}": "1.2.3"', postinst)
            else:
                self.assertNotIn("wcwidth", postinst)

            self.assertIn("/var/lib/opk/python", postinst)
            self.assertIn(".opk-runtime-contract", postinst)
            self.assertTrue(os.access(control_root / "postinst", os.X_OK))
            postrm = (control_root / "postrm").read_text(encoding="utf-8")
            self.run_command(["sh", "-n", str(control_root / "postrm")])
            self.assertIn("/var/lib/opk/python", postrm)
            self.assertTrue(
                (extracted / "usr/share/opk/web/index.html").is_file()
            )
            self.assertTrue(
                (extracted / "usr/share/opk/web/opk-web.js").is_file()
            )
            self.assertEqual(
                os.readlink(
                    extracted
                    / f"usr/lib/{multiarch}/opk/libonnxruntime.so.1"
                ),
                onnx_runtime.name,
            )
            self.assertFalse(
                (extracted / "usr/share/opk/open-perception-kit").exists()
            )
            packaged_onnx_files = {
                path.name
                for path in (
                    extracted / "usr/share/opk/licenses/onnxruntime"
                ).iterdir()
            }
            self.assertEqual(
                packaged_onnx_files,
                {
                    "LICENSE",
                    "ThirdPartyNotices.txt",
                    "GIT_COMMIT_ID",
                    "VERSION_NUMBER",
                },
            )
            self.assertEqual(
                (extracted / "usr/share/opk/licenses/NOTICE").read_bytes(),
                b"Original notice\r\n",
            )
            packaged_executorch_root = (
                extracted / "usr/share/opk/licenses/executorch"
            )
            self.assertTrue((packaged_executorch_root / "LICENSE").is_file())
            self.assertTrue(
                (packaged_executorch_root / "GIT_COMMIT_ID").is_file()
            )
            self.assertTrue(
                (packaged_executorch_root / "VERSION_NUMBER").is_file()
            )
            self.assertTrue(
                (
                    packaged_executorch_root
                    / "third-party/example/LICENSE"
                ).is_file()
            )
            packaged_schemas = {
                path.name
                for path in (
                    extracted / "usr/share/opk/schemas/flatbuffers"
                ).iterdir()
            }
            self.assertEqual(
                packaged_schemas, {"common.fbs", "frame_context.fbs"}
            )
            self.assertTrue(
                (
                    extracted
                    / "usr/share/opk/docs/public/how-to/example.md"
                ).is_file()
            )
            self.assertTrue(
                (extracted / "usr/share/opk/docs/arch/example.md").is_file()
            )

            mlwl_prefix = root / "mlwl"
            library = mlwl_prefix / "lib64" / ReleaseTool.MLWL_RUNTIME_LIBRARY
            library.parent.mkdir(parents=True)
            self.compile_library(library, "", soname=library.name)
            self.compile_library(
                private_root / "opk-mlwl-ops.so", "$ORIGIN", link_library=library
            )
            sources = json.loads((REPO_ROOT / "requirements/mlwl.json").read_text())
            (repo_root / "requirements/mlwl.json").write_text(json.dumps(sources))
            patches = repo_root / "requirements/patches/mlwl"
            shutil.copytree(REPO_ROOT / "requirements/patches/mlwl", patches)
            receipt = library.with_suffix(".so.provenance.json")
            receipt_data = {
                "sources": sources,
                "patches": {path.name: hashlib.sha256(path.read_bytes()).hexdigest()
                            for path in patches.glob("*.patch")},
                "library_sha256": hashlib.sha256(library.read_bytes()).hexdigest(),
            }
            receipt.write_text(json.dumps(receipt_data))
            for relative in ReleaseTool.MLWL_LEGAL_NOTICES:
                notice = mlwl_prefix / "share/doc/mlwl" / relative
                notice.parent.mkdir(parents=True, exist_ok=True)
                notice.write_bytes(f"Original {relative} terms\r\n".encode())

            self.run_command(
                package_command + ["--mlwl-prefix", str(mlwl_prefix)],
                env=environment, umask=0o077,
            )
            extracted_mlwl = root / "extracted-mlwl"
            self.run_command(["dpkg-deb", "--extract", str(output), str(extracted_mlwl)])
            self.assertIn("libvulkan1", self.run_command(
                ["dpkg-deb", "--field", str(output), "Depends"]
            ).stdout)
            packaged_private = extracted_mlwl / f"usr/lib/{multiarch}/opk"
            self.assertTrue((packaged_private / "opk-mlwl-ops.so").is_file())
            payload = [(source, packaged_private / source.name) for source in (library, receipt)]
            payload.extend(
                (mlwl_prefix / "share/doc/mlwl" / relative,
                 extracted_mlwl / "usr/share/opk/licenses/mlwl" / relative)
                for relative in ReleaseTool.MLWL_LEGAL_NOTICES
            )
            for source, packaged in payload:
                with self.subTest(mlwl_payload=packaged.relative_to(extracted_mlwl)):
                    self.assertEqual(packaged.read_bytes(), source.read_bytes())
                    self.assertEqual(packaged.stat().st_mode & 0o444, 0o444)
            ReleaseTool.validate_mlwl_runtime(packaged_private, repo_root)
            (patches / "0001-vulkan-device-compatibility.patch").write_text("Changed patch\n")
            with self.assertRaisesRegex(RuntimeError, "patches do not match"):
                ReleaseTool.validate_mlwl_runtime(packaged_private, repo_root)
            receipt_data["sources"]["vgf"]["sha256"] = "0" * 64
            (packaged_private / receipt.name).write_text(json.dumps(receipt_data))
            with self.assertRaisesRegex(RuntimeError, "source does not match"):
                ReleaseTool.validate_mlwl_runtime(packaged_private, repo_root)


if __name__ == "__main__":
    unittest.main()
