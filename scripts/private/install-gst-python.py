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

"""Build GStreamer's Python bindings in the calling virtual environment."""

import hashlib
import json
from pathlib import Path
import subprocess
import sys
import sysconfig
import tarfile
import tempfile


def install(requirements: Path) -> None:
    lock = json.loads((requirements / "build.json").read_text())
    name = f"gst-python-{lock['gst-python']}"
    prefix = Path(sys.prefix)
    with tempfile.TemporaryDirectory() as temporary:
        root = Path(temporary)
        archive = root / f"{name}.tar.xz"
        subprocess.run(["curl", "-fsSL", "--retry", "3", "--retry-all-errors", "-o", archive,
                        f"https://gstreamer.freedesktop.org/src/gst-python/{archive.name}"], check=True)
        with archive.open("rb") as source:
            if hashlib.file_digest(source, "sha256").hexdigest() != lock["gst-python-sha256"]:
                raise ValueError(f"SHA-256 mismatch for {archive.name}")
        subprocess.run(["tar", "-xf", archive, "-C", root], check=True)
        pip = [sys.executable, "-m", "pip"]
        constraints = ["-c", requirements / "build.txt"]
        subprocess.run([*pip, "download", "--no-deps", "--no-binary=PyGObject",
                        *constraints, "--dest", root, "PyGObject"], check=True)
        with tarfile.open(next(root.glob("pygobject-*.tar.gz"))) as sdist:
            sdist.extractall(root, filter="data")
        source_dir = next(root.glob("pygobject-*/pyproject.toml")).parent
        patch = requirements / "patches/pygobject-set-property-gil.patch"
        with patch.open("rb") as changes:
            subprocess.run(["patch", "--batch", "--forward", "--fuzz=0", "-p1"],
                           cwd=source_dir, stdin=changes, check=True)
        subprocess.run([*pip, "install", "--no-cache-dir", *constraints, source_dir], check=True)
        overrides = Path(sysconfig.get_path("platlib")) / "gi/overrides"
        build = root / "build"
        subprocess.run(["meson", "setup", build, root / name, f"--prefix={prefix}",
                        f"-Dpython={sys.executable}", f"-Dpygi-overrides-dir={overrides}",
                        "-Dplugin=disabled", "-Dtests=disabled"], check=True)
        subprocess.run(["meson", "install", "-C", build], check=True)
        doc = prefix / "share/doc"
        subprocess.run(["install", "-Dm644", root / name / "COPYING", doc / "gst-python/COPYING"], check=True)
        subprocess.run(["install", "-Dm644", "/usr/share/doc/python-gi-dev/copyright",
                        doc / "pygobject/copyright"], check=True)
        subprocess.run(["install", "-Dm644", patch, doc / "pygobject" / patch.name], check=True)


if __name__ == "__main__":
    install(Path(sys.argv[1]))
