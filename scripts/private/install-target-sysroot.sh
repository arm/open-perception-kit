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

architecture="${1:?Target architecture is required (arm64)}"
archives_dir="/var/cache/apt/archives/${architecture}-sysroot"
sysroot="/opt/opk-sysroots/${architecture}"

if [[ "${architecture}" != arm64 ]]; then
    echo "Unsupported target architecture: ${architecture}. Expected arm64." >&2
    exit 1
fi

descriptor="${2:?Perception SDK descriptor is required}"

python_minor="${3:?Target Python minor version is required}"

compiler_packages=(
    gcc-aarch64-linux-gnu
    g++-aarch64-linux-gnu
    binutils-aarch64-linux-gnu
)

dpkg --add-architecture "${architecture}"
apt-get update
apt-get install -y --no-install-recommends "${compiler_packages[@]}"

mkdir -p "${archives_dir}/partial" "${sysroot}"
ln -sfn usr/lib "${sysroot}/lib"
apt-get install -y --no-install-recommends --download-only \
    -o "Dir::Cache::archives=${archives_dir}" \
    "libpython${python_minor}-dev:${architecture}" \
    "libssl-dev:${architecture}" \
    "libfmt-dev:${architecture}" \
    "libfftw3-dev:${architecture}" \
    "libvulkan-dev:${architecture}" \
    "libsoup-3.0-dev:${architecture}" \
    "libjson-glib-dev:${architecture}" \
    "libgstreamer1.0-dev:${architecture}" \
    "libgstreamer-plugins-base1.0-dev:${architecture}" \
    "libgstreamer-plugins-bad1.0-dev:${architecture}"

find "${archives_dir}" -maxdepth 1 -type f -name "*.deb" -print0 |
    while IFS= read -r -d "" package; do
        case "$(dpkg-deb --field "${package}" Architecture)" in
            "${architecture}" | all)
                dpkg-deb --extract "${package}" "${sysroot}"
                ;;
        esac
    done

while read -r package; do
    dpkg-query --listfiles "${package}"
done < <(dpkg-query --show --showformat='${binary:Package} ${Architecture}\n' |
    awk '$2 == "all" { print $1 }') |
    sort --unique |
    while read -r path; do
        if [[ -f "${path}" || -L "${path}" ]]; then
            printf '%s\0' "${path#/}"
        fi
    done |
    tar --directory=/ --null --files-from=- --create --file=- |
    tar --extract --file=- --directory="${sysroot}"

# flatc runs on the build host; the sysroot only needs the target library.
DESTDIR="${sysroot}" install-perception-flatbuffers "${descriptor}" \
    -DCMAKE_C_COMPILER=aarch64-linux-gnu-gcc \
    -DCMAKE_CXX_COMPILER=aarch64-linux-gnu-g++ \
    -DCMAKE_INSTALL_PREFIX=/usr \
    -DCMAKE_INSTALL_LIBDIR=lib/aarch64-linux-gnu \
    -DFLATBUFFERS_BUILD_FLATC=OFF
