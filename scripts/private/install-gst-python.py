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
import tempfile

from dependency_patches import prepare_sources, stage_patches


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
        sources, patches = prepare_sources({"pygobject": lock["pygobject"]}, root, requirements)
        subprocess.run([sys.executable, "-m", "pip", "install", "--no-cache-dir",
                        "-c", requirements / "build.txt", sources["pygobject"]], check=True)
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
        notices = doc / "pygobject"
        with tempfile.TemporaryDirectory(dir=notices) as staging:
            staged = Path(staging)
            stage_patches(patches, staged, requirements)
            if (notices / "patches").exists():
                (notices / "patches").rename(staged / "previous")
            (staged / "patches").rename(notices / "patches")
            (staged / "patches.json").replace(notices / "patches.json")


if __name__ == "__main__":
    install(Path(sys.argv[1]))
