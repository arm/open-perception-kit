#!/usr/bin/env bash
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

set -euo pipefail

if [ "$#" -ne 2 ]; then
    echo "Usage: OPK_PYTHON_RUNTIME_VENV=<venv> $0 <archive.tar.gz> <python-operation.py>" >&2
    exit 2
fi

archive="$(realpath "$1")"
python_operation="$(realpath "$2")"
: "${OPK_PYTHON_RUNTIME_VENV:?Set OPK_PYTHON_RUNTIME_VENV to a Python Ops virtual environment}"
test -x "$OPK_PYTHON_RUNTIME_VENV/bin/python"
smoke_root="$(mktemp -d)"
trap 'rm -rf "$smoke_root"' EXIT
package_root="$smoke_root/$(basename "$archive" .tar.gz)"
tar -C "$smoke_root" -xzf "$archive"
test -d "$package_root"
python3 "$(dirname "${BASH_SOURCE[0]}")/ReleaseTool.py" validate-legal \
    --package-root "$package_root" --require-backends

export GST_PLUGIN_PATH="$package_root/lib/gstreamer-1.0"
export LD_LIBRARY_PATH="$package_root/lib/opk"
export GST_REGISTRY="$smoke_root/gstreamer-registry.bin"
if [ -f "$package_root/lib/opk/opk-mlwl-ops.so" ]; then
    python3 -c 'import ctypes, sys; ctypes.CDLL(sys.argv[1])' \
        "$package_root/lib/opk/opk-mlwl-ops.so"
fi
for element in fakesink opusenc opkcomm opkinfer opkprompt opkosd opkperformance \
    opksink opksrc opktracker videoconvert videotestsrc vp8enc webrtcbin; do
    gst-inspect-1.0 "$element" > /dev/null
done

cp "$python_operation" "$smoke_root/runtime_environment.py"
python3 -c \
    'import json, os, sys; schema = json.load(open(sys.argv[3], encoding="utf-8")); json.dump({"version": schema["x-opk-supported-version"], "name": "Python runtime smoke", "description": "Check PythonScript with host dependencies.", "ops": [{"id": "opk-python-ops/postprocess/PythonScript", "attributes": {"script": os.path.abspath(sys.argv[2])}}]}, open(sys.argv[1], "w", encoding="utf-8"))' \
    "$smoke_root/opchain-python-smoke.json" "$smoke_root/runtime_environment.py" \
    "$package_root/share/opk/schemas/json/v3/opchain.schema.json"
env -u OPK_DEVTOOLS_VENV \
    timeout 120s gst-launch-1.0 -q \
    videotestsrc pattern=ball num-buffers=1 ! \
    video/x-raw,format=BGRA,width=320,height=320,framerate=5/1 ! \
    opkinfer opchain-path="$smoke_root/opchain-python-smoke.json" ! \
    fakesink sync=false

timeout 120s gst-launch-1.0 -q \
    videotestsrc pattern=ball num-buffers=5 ! \
    video/x-raw,format=BGRA,width=320,height=320,framerate=5/1 ! \
    opksink
