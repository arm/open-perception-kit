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

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repository_root="$(cd "${script_dir}/.." && pwd)"

python=python3
venv="${repository_root}/.venv-python-ops"
runtime_descriptor="${repository_root}/development/ops-python/runtime.json"
sdk_descriptor="${repository_root}/tools/perception/sdk.json"
perception_sdk=
architecture=
numpy_headers=
dry_run=false

usage() {
    cat << 'EOF'
Usage: setup-python-ops-runtime.sh [options]

Options:
  --python PATH                Python interpreter used to create the environment
  --venv PATH                  Destination virtual environment
  --runtime-json PATH          Python Ops runtime dependency descriptor
  --sdk-json PATH              open-perception-kit descriptor
  --perception-sdk PATH        Install a local generated open-perception-kit Python SDK
  --numpy-headers DIR         Install only target NumPy headers for cross compilation
  --architecture ARCH          Target architecture: aarch64 or x86_64
  --dry-run                    Validate inputs and print the resolved setup
  -h, --help                   Show this help
EOF
}

while (($#)); do
    case "$1" in
        --python)
            python="${2:?--python requires a path}"
            shift 2
            ;;
        --venv)
            venv="${2:?--venv requires a path}"
            shift 2
            ;;
        --runtime-json)
            runtime_descriptor="${2:?--runtime-json requires a path}"
            shift 2
            ;;
        --sdk-json)
            sdk_descriptor="${2:?--sdk-json requires a path}"
            shift 2
            ;;
        --perception-sdk)
            perception_sdk="${2:?--perception-sdk requires a path}"
            shift 2
            ;;
        --numpy-headers)
            numpy_headers="${2:?--numpy-headers requires a directory}"
            shift 2
            ;;
        --architecture)
            architecture="${2:?--architecture requires a value}"
            shift 2
            ;;
        --dry-run)
            dry_run=true
            shift
            ;;
        -h | --help)
            usage
            exit 0
            ;;
        *)
            echo "Unknown option: $1" >&2
            usage >&2
            exit 2
            ;;
    esac
done

if [[ "$(uname -s)" != Linux ]]; then
    echo "Python Ops runtime setup is supported only on Linux." >&2
    exit 1
fi
if [[ ! -f "${runtime_descriptor}" ]]; then
    echo "Runtime descriptor not found: ${runtime_descriptor}" >&2
    exit 1
fi
if [[ ! -f "${sdk_descriptor}" ]]; then
    echo "SDK descriptor not found: ${sdk_descriptor}" >&2
    exit 1
fi
if [[ -n "${perception_sdk}" && ! -f "${perception_sdk}/pyproject.toml" ]]; then
    echo "open-perception-kit Python SDK not found: ${perception_sdk}" >&2
    exit 1
fi
if ! command -v "${python}" > /dev/null 2>&1 && [[ ! -x "${python}" ]]; then
    echo "Python interpreter not found: ${python}" >&2
    exit 1
fi

if [[ -z "${architecture}" ]]; then
    architecture="$(uname -m)"
fi
case "${architecture}" in
    amd64 | x86_64)
        architecture=x86_64
        ;;
    arm64 | aarch64)
        architecture=aarch64
        ;;
    *)
        echo "Unsupported Python Ops runtime architecture: ${architecture}" >&2
        exit 1
        ;;
esac

dependency_lock_output="$("${python}" -c \
    'import json, sys
descriptor=json.load(open(sys.argv[1], encoding="utf-8"))
expected_python=descriptor["python"]["version"]
actual_python=f"{sys.version_info.major}.{sys.version_info.minor}"
if actual_python != expected_python:
    raise SystemExit(f"Python Ops requires Python {expected_python}, got {actual_python}")
runtime=descriptor["numpy"]
numpy_wheel=runtime["wheels"][sys.argv[3]]
flatbuffers=json.load(open(sys.argv[2], encoding="utf-8"))["flatbuffers"]
flatbuffers_wheel=flatbuffers["python_wheel"]
print(expected_python)
print(runtime["version"])
print(numpy_wheel["url"])
print(numpy_wheel["sha256"])
print(flatbuffers["version"])
print(flatbuffers_wheel["url"])
print(flatbuffers_wheel["sha256"])
for name, package in descriptor.get("tokenizer", {}).items():
    wheel=package["wheels"][sys.argv[3]]
    print(name + "==" + package["version"] + "|" + wheel["url"] + "#sha256=" + wheel["sha256"])' \
    "${runtime_descriptor}" "${sdk_descriptor}" "${architecture}")"
readarray -t dependency_lock <<< "${dependency_lock_output}"

if ((${#dependency_lock[@]} < 7)); then
    echo "Invalid Python Ops dependency descriptors." >&2
    exit 1
fi

python_version="${dependency_lock[0]}"
numpy_version="${dependency_lock[1]}"
numpy_wheel="${dependency_lock[2]}#sha256=${dependency_lock[3]}"
flatbuffers_version="${dependency_lock[4]}"
flatbuffers_wheel="${dependency_lock[5]}#sha256=${dependency_lock[6]}"
tokenizer_wheels=()
for dependency in "${dependency_lock[@]:7}"; do
    tokenizer_wheels+=("${dependency#*|}")
done
venv="$("${python}" -c 'import os, sys; print(os.path.abspath(sys.argv[1]))' "${venv}")"

if [[ "${dry_run}" == true ]]; then
    printf 'python=%s\n' "${python}"
    printf 'python_version=%s\n' "${python_version}"
    printf 'venv=%s\n' "${venv}"
    printf 'architecture=%s\n' "${architecture}"
    printf 'numpy=%s\n' "${numpy_version}"
    printf 'flatbuffers=%s\n' "${flatbuffers_version}"
    if [[ -n "${perception_sdk}" ]]; then
        printf 'perception_sdk=%s\n' "${perception_sdk}"
    fi
    for dependency in "${dependency_lock[@]:7}"; do
        printf 'tokenizer=%s\n' "${dependency%%|*}"
    done
    exit 0
fi

if [[ -n "${numpy_headers}" ]]; then
    wheel_root="$(mktemp -d)"
    trap 'rm -rf -- "${wheel_root}"' EXIT
    "${python}" -m pip install --target "${wheel_root}" --no-deps --only-binary=:all: \
        --platform "manylinux_2_28_${architecture}" "${numpy_wheel}"
    mkdir -p "${numpy_headers}"
    cp -a "${wheel_root}/numpy/_core/include/numpy" "${numpy_headers}/"
    exit 0
fi

if [[ -e "${venv}" && ! -x "${venv}/bin/python" ]]; then
    echo "Destination exists but is not a Python virtual environment: ${venv}" >&2
    exit 1
fi
if [[ ! -x "${venv}/bin/python" ]]; then
    "${python}" -m venv "${venv}"
fi

"${venv}/bin/python" -m pip install --no-cache-dir \
    "${numpy_wheel}" \
    "${flatbuffers_wheel}" "${tokenizer_wheels[@]}"
if [[ -n "${perception_sdk}" ]]; then
    "${venv}/bin/python" -m pip install --no-cache-dir --no-deps "${perception_sdk}"
fi

"${venv}/bin/python" -c \
    'import flatbuffers, numpy, sys, json, importlib.metadata
expected_numpy, expected_flatbuffers, descriptor = sys.argv[1:]
for name, package in json.load(open(descriptor)).get("tokenizer", {}).items():
    if importlib.metadata.version(name) != package["version"]:
        raise SystemExit(f"unexpected tokenizer dependency version: {name}")
if numpy.__version__ != expected_numpy:
    raise SystemExit(f"unexpected NumPy version: {numpy.__version__}")
if flatbuffers.__version__ != expected_flatbuffers:
    raise SystemExit(f"unexpected FlatBuffers version: {flatbuffers.__version__}")' \
    "${numpy_version}" "${flatbuffers_version}" "${runtime_descriptor}"
if [[ -n "${perception_sdk}" ]]; then
    "${venv}/bin/python" -c 'import open_perception_kit'
fi

printf 'Python Ops runtime ready.\n'
printf 'export OPK_PYTHON_RUNTIME_VENV=%q\n' "${venv}"
