# syntax=docker/dockerfile:1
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


# APT revisions follow the selected distribution so security updates stay resolvable.
# hadolint global ignore=DL3008

ARG BUILDPLATFORM
ARG TARGETPLATFORM
ARG TARGETARCH
ARG UV_BASE=ghcr.io/astral-sh/uv:0.13.5-trixie-slim@sha256:95611d89b7324e0517fe7257bb00979cf1f68461e5fb2b2d027d039da054bc07

# ==============================================================================
# External Base Images
# ==============================================================================

# ==============================================================================
# Development Tooling Images
# ==============================================================================

FROM --platform=$BUILDPLATFORM debian:trixie-slim AS opk-python-lock
RUN apt-get update && apt-get install -y --no-install-recommends jq python3-minimal && rm -rf /var/lib/apt/lists/*
COPY development/ops-python/runtime.json /runtime.json
WORKDIR /selection
# Use the distro interpreter for its own minor and the upstream patch for other minors.
RUN set -eu; request="$(jq -r '.python | "\(.version).\(.patch)"' /runtime.json)"; \
  python_package="python${request%.*}"; \
  touch runtime-debs dev-debs; \
  if [ "$python_package" = "$(py3versions -d)" ]; then \
    echo "${python_package}-venv lib${python_package}" > runtime-debs; \
    echo "${python_package}-dev" > dev-debs; \
    request="/usr/bin/$python_package"; \
  fi; \
  echo "$request" > python

FROM --platform=${BUILDPLATFORM} ${UV_BASE} AS opk-python-tools

RUN --mount=from=opk-python-lock,source=/selection,target=/selection \
  apt-get update && xargs -a /selection/runtime-debs apt-get install -y --no-install-recommends ca-certificates && \
  rm -rf /var/lib/apt/lists/* && \
  UV_PYTHON_INSTALL_DIR=/opt/python/managed uv venv --python "$(cat /selection/python)" /opt/python/env
ENV PATH=/opt/python/env/bin:${PATH}
RUN python3 -c 'import sysconfig; print(sysconfig.get_config_var("LIBDIR"))' > /etc/ld.so.conf.d/opk-python.conf && ldconfig
CMD ["bash"]

FROM opk-python-tools AS opk-build-base

# Match the headers and libraries packaged by scripts/private/executorch/setup-executorch-1.3.1-deps.sh.
ARG EXECUTORCH_VERSION=1.3.1
# Match that SDK builder's Debian revision, including its dependency layout.
ARG EXECUTORCH_DEB_REVISION=3
ARG EXECUTORCH_ARTIFACTORY_SERVER=https://artifactory.arm.com:443
ARG EXECUTORCH_ARTIFACTORY_REPOSITORY=ai-expkits-internal.opk-deb
ARG EXECUTORCH_ARTIFACTORY_DISTRIBUTION=trixie
ARG EXECUTORCH_ARTIFACTORY_COMPONENT=main
ARG CRATES_FALLBACK_REGISTRY=https://crates.io/api/v1/crates
ARG NPM_FALLBACK_REGISTRY=https://artifactory.arm.com:443/artifactory/api/npm/mirrors.npmjs_org
ARG PYPI_FALLBACK_REPOSITORY=https://artifactory.arm.com:443/artifactory/api/pypi/ml-opk.pypi

ENV DEBIAN_FRONTEND=noninteractive \
  LANG=C.UTF-8 \
  LC_ALL=C.UTF-8 \
  PIP_DISABLE_PIP_VERSION_CHECK=1 \
  PYTHONDONTWRITEBYTECODE=1 \
  PATH=/opt/opk-venvs/devtools/bin:${PATH} \
  LD_LIBRARY_PATH=/opt/opk-deps/onnxruntime/lib

SHELL ["/bin/bash", "-o", "pipefail", "-c"]

# ignore version pinning
# hadolint ignore=DL3008
RUN --mount=type=cache,target=/var/cache/apt,sharing=locked \
  --mount=type=cache,target=/var/lib/apt/lists,sharing=locked \
  --mount=from=opk-python-lock,source=/selection/dev-debs,target=/dev-debs \
  set -eux; \
  apt-get update; \
  xargs -a /dev-debs apt-get install -y --no-install-recommends \
  build-essential \
  ca-certificates \
  cargo \
  ccache \
  cmake \
  curl \
  git \
  glslang-tools \
  libvulkan-dev \
  mesa-vulkan-drivers \
  libfftw3-dev \
  libfmt-dev \
  libgstreamer-plugins-bad1.0-dev \
  libgstreamer-plugins-base1.0-dev \
  libgstreamer1.0-dev \
  libjson-glib-dev \
  libsoup-3.0-dev \
  libssl-dev \
  ninja-build \
  pkg-config \
  rustc \
  rustfmt \
  unzip; \
  update-ca-certificates

# Meson is shared with native builds; ONNX Runtime archives have version-specific SHA-256 locks.
COPY requirements/build.json requirements/meson.txt requirements/common.txt /opt/opk-deps/requirements/
RUN python3 -m venv /opt/opk-venvs/devtools && \
  /opt/opk-venvs/devtools/bin/pip install --no-cache-dir \
    -r /opt/opk-deps/requirements/meson.txt -r /opt/opk-deps/requirements/common.txt

# SDK generator/runtime versions and NumPy wheels must match their checksums and Python ABI.
COPY tools/perception/sdk.json /tmp/perception-sdk.json
COPY development/ops-python/runtime.json /tmp/python-ops-runtime.json
COPY --chmod=0755 scripts/private/install-perception-flatbuffers.sh /usr/local/bin/install-perception-flatbuffers
COPY --chmod=0755 scripts/setup-python-ops-runtime.sh /usr/local/bin/setup-python-ops-runtime

RUN set -eux; \
  install-perception-flatbuffers /tmp/perception-sdk.json; \
  mkdir -p /opt/opk-deps/open-perception-kit-artifacts; \
  python3 -c 'import json; d=json.load(open("/tmp/perception-sdk.json")); artifacts=[*d["python_build"]["tools"], d["flatbuffers"]["python_wheel"], *d["flatbuffers"]["rust_crates"], d["typescript_build"]["flatbuffers_runtime"]]; [print(a["filename"], a["url"], a["sha256"], a.get("name", ""), a.get("version", ""), sep="\t") for a in artifacts]' | \
  while IFS=$'\t' read -r filename url sha256 name version; do \
    fallback_user_agent='curl'; \
    case "${url}" in \
      https://files.pythonhosted.org/*) \
        fallback_url="${PYPI_FALLBACK_REPOSITORY}/${url#https://files.pythonhosted.org/}" ;; \
      https://static.crates.io/crates/*) \
        fallback_url="${CRATES_FALLBACK_REGISTRY}/${name}/${version}/download"; \
        fallback_user_agent='cargo' ;; \
      https://registry.npmjs.org/*) \
        fallback_url="${NPM_FALLBACK_REGISTRY}/${url#https://registry.npmjs.org/}" ;; \
      *) echo "Unsupported open-perception-kit artifact URL: ${url}" >&2; exit 1 ;; \
    esac; \
    destination="/opt/opk-deps/open-perception-kit-artifacts/${filename}"; \
    timeout 30s curl \
      --fail --location --proto '=https' --proto-redir '=https' \
      --retry 1 --retry-all-errors --output "${destination}" "${url}" || \
      timeout 180s curl \
        --fail --location --proto '=https' --proto-redir '=https' \
        --retry 3 --retry-all-errors --user-agent "${fallback_user_agent}" \
        --output "${destination}" "${fallback_url}"; \
    echo "${sha256}  ${destination}" | sha256sum --check --strict; \
  done; \
  setup-python-ops-runtime \
    --venv /opt/opk-venvs/python-ops-runtime \
    --runtime-json /tmp/python-ops-runtime.json \
    --sdk-json /tmp/perception-sdk.json; \
  rm -f /tmp/perception-sdk.json /tmp/python-ops-runtime.json

ARG OPK_ONNXRUNTIME_SOURCE

FROM opk-build-base AS opk-cross-build-base

# Optional development dependencies, cached independently of OPK sources.
FROM opk-build-base AS opk-mlwl-deps

ARG OPK_MLWL=disabled
WORKDIR /work
COPY tools/perception tools/perception
COPY requirements/mlwl.json requirements/vulkan-emulation.json requirements/
COPY requirements/patches/mlwl requirements/patches/mlwl
COPY scripts/private/install-mlwl.py scripts/private/install-vulkan-emulation.py scripts/private/
RUN set -eu; \
  mkdir -p /opt/opk-mlwl; \
  case "${OPK_MLWL}" in \
    enabled) \
      python3 scripts/private/install-mlwl.py /opt/opk-mlwl/mlwl && \
      python3 scripts/private/install-vulkan-emulation.py /opt/opk-mlwl/vulkan-emulation ;; \
    disabled|auto) ;; \
    *) echo 'OPK_MLWL must be enabled, disabled or auto' >&2; exit 1 ;; \
  esac

# Downloadable demo media is isolated so development and deployment images can
# reuse it without coupling it to source or tool layers.
FROM --platform=${BUILDPLATFORM} debian:trixie-slim AS opk-demo-media

# ignore version pinning
# hadolint ignore=DL3008
RUN --mount=type=cache,target=/var/cache/apt,sharing=locked \
  --mount=type=cache,target=/var/lib/apt/lists,sharing=locked \
  set -eux; \
  apt-get update; \
  apt-get install -y --no-install-recommends \
    bash ca-certificates curl; \
  update-ca-certificates

ARG NO_EXAMPLE_CONTENT=false
ARG HF_DOWNLOAD_CACHEBUST

WORKDIR /work
COPY --chmod=0444 scripts/private/demo-videos.manifest scripts/private/demo-videos.manifest
COPY --chmod=0755 scripts/private/download-demo-videos.sh scripts/private/download-demo-videos.sh
# Secret values do not invalidate BuildKit caches; reuse quick-start's per-build key.
RUN --mount=type=secret,id=huggingface_token,env=HF_TOKEN \
    if [ "${NO_EXAMPLE_CONTENT}" != "true" ]; then \
      if [ -n "${HF_TOKEN:-}" ] && [ -z "${HF_DOWNLOAD_CACHEBUST}" ]; then \
        echo "HF_DOWNLOAD_CACHEBUST is required for authenticated demo media builds" >&2; \
        exit 1; \
      fi; \
      HF_DOWNLOAD_CACHEBUST="${HF_DOWNLOAD_CACHEBUST}" ./scripts/private/download-demo-videos.sh; \
    else \
      mkdir -p data/videos; \
    fi

# Model artifacts are resolved in a dedicated stage so Hugging Face tokens stay
# scoped to build-time model download.
FROM opk-python-tools AS opk-models

ENV PATH=/opt/opk-venvs/tools/bin:${PATH} \
  PIP_DISABLE_PIP_VERSION_CHECK=1 \
  PYTHONDONTWRITEBYTECODE=1

COPY requirements/common.txt requirements/models.txt /opt/opk-deps/requirements/
RUN python3 -m venv /opt/opk-venvs/tools && \
  python3 -m pip install --no-cache-dir -r /opt/opk-deps/requirements/models.txt

WORKDIR /work
COPY config config
COPY --chmod=0755 scripts/download-models.py scripts/download-models.py
COPY tools/config_versions.py tools/config_versions.py
ARG HF_DOWNLOAD_CACHEBUST
# BuildKit excludes secret values from cache keys, so anonymous builds must use
# an explicit key too or an authenticated build could reuse their model layer.
RUN --mount=type=cache,target=/root/.cache/huggingface \
  --mount=type=secret,id=huggingface_token,env=HF_TOKEN \
  if [ -z "${HF_DOWNLOAD_CACHEBUST}" ]; then \
    echo "HF_DOWNLOAD_CACHEBUST is required for model image builds" >&2; \
    exit 1; \
  fi; \
  HF_DOWNLOAD_CACHEBUST="${HF_DOWNLOAD_CACHEBUST}" \
  ./scripts/download-models.py --models-dir config/models

# Filter descriptor-resolved model paths before any release source COPY. The
# read-only context mount keeps excluded bytes out of the resulting image layers.
FROM opk-python-tools AS opk-release-sources

RUN --network=none --mount=type=bind,target=/source,readonly \
  python3 /source/scripts/private/copy-without-models.py /source /work

# Development base extends the shared native build tooling. OPK source and build
# outputs come from the mounted checkout, not from this image.
FROM opk-build-base AS opk-dev-base

SHELL ["/bin/bash", "-o", "pipefail", "-c"]

ARG NPM_FALLBACK_REGISTRY=https://artifactory.arm.com:443/artifactory/api/npm/mirrors.npmjs_org
# Container account name, not an authentication credential.
# hadolint ignore=DL3064
ARG USERNAME=dev
ARG USER_UID=1000
ARG USER_GID=1000
ARG OPK_MLWL=disabled

COPY --from=opk-mlwl-deps /opt/opk-mlwl/ /opt/opk-deps/
ENV MLWorkloadLibraryForVulkan_DIR=/opt/opk-deps/mlwl/lib64/cmake/MLWorkloadLibraryForVulkan \
  CMAKE_PREFIX_PATH=/opt/opk-deps/mlwl \
  VK_ADD_LAYER_PATH=/opt/opk-deps/vulkan-emulation/share/vulkan/explicit_layer.d

RUN set -eu; \
  if [ "${OPK_MLWL}" = enabled ]; then \
    printf '%s\n' /opt/opk-deps/mlwl/lib64 /opt/opk-deps/vulkan-emulation/lib64 \
      > /etc/ld.so.conf.d/opk-mlwl.conf; \
    ldconfig; \
  fi

COPY tools/perception/sdk.json /tmp/perception-sdk.json
COPY development/ops-python/runtime.json /tmp/python-ops-runtime.json
COPY development/web/package-lock.json /tmp/opk-web-package-lock.json

RUN set -eux; uname -a; cat /etc/os-release; dpkg --print-architecture

# ignore version pinning
# hadolint ignore=DL3008
RUN --mount=type=cache,target=/var/cache/apt,sharing=locked \
  --mount=type=cache,target=/var/lib/apt/lists,sharing=locked \
  set -eux; \
  apt-get update; \
  apt-get install -y --no-install-recommends \
  file gnupg gosu \
  gstreamer1.0-gl gstreamer1.0-nice gstreamer1.0-pipewire \
  gstreamer1.0-plugins-bad gstreamer1.0-plugins-base \
  gstreamer1.0-plugins-good gstreamer1.0-plugins-ugly \
  gstreamer1.0-tools gstreamer1.0-x lldb-17 \
  pre-commit \
  gir1.2-gst-plugins-base-1.0 libcairo2-dev libgirepository-2.0-dev python-gi-dev \
  shellcheck shfmt sudo \
  wget xz-utils zip; \
  update-ca-certificates; \
  if [ "${OPK_MLWL}" = enabled ]; then \
    apt-get install -y --no-install-recommends mesa-vulkan-drivers vulkan-tools; \
  fi

COPY --chmod=0755 scripts/private/install-node.sh /usr/local/bin/install-node
RUN install-node /opt/opk-deps/requirements/build.json

# SHELL selects Bash; hadolint 2.15.1 misclassifies this derived stage as sh.
# hadolint ignore=SC3043
RUN set -eux; \
  esbuild_url="$(node -e 'const lock=require("/tmp/opk-web-package-lock.json"); console.log(lock.packages["node_modules/esbuild-wasm"].resolved)')"; \
  esbuild_integrity="$(node -e 'const lock=require("/tmp/opk-web-package-lock.json"); console.log(lock.packages["node_modules/esbuild-wasm"].integrity)')"; \
  flatbuffers_url="$(node -e 'const config=require("/tmp/perception-sdk.json"); console.log(config.typescript_build.flatbuffers_runtime.url)')"; \
  flatbuffers_sha256="$(node -e 'const config=require("/tmp/perception-sdk.json"); console.log(config.typescript_build.flatbuffers_runtime.sha256)')"; \
  typescript_url="$(node -e 'const config=require("/tmp/perception-sdk.json"); console.log(config.typescript_build.typescript.url)')"; \
  typescript_sha256="$(node -e 'const config=require("/tmp/perception-sdk.json"); console.log(config.typescript_build.typescript.sha256)')"; \
  download_once() { \
    local max_time="$1"; local retries="$2"; local url="$3"; local destination="$4"; \
    timeout "${max_time}" curl \
      --fail --location --proto '=https' --proto-redir '=https' \
      --retry "${retries}" --retry-all-errors --output "${destination}" "${url}"; \
  }; \
  download() { \
    local url="$1"; local destination="$2"; \
    download_once 30s 1 "${url}" "${destination}" || \
      download_once 180s 3 \
        "${NPM_FALLBACK_REGISTRY}/${url#https://registry.npmjs.org/}" "${destination}"; \
  }; \
  download "${esbuild_url}" /tmp/esbuild-wasm.tgz; \
  download "${flatbuffers_url}" /tmp/flatbuffers.tgz; \
  download "${typescript_url}" /tmp/typescript.tgz; \
  ESBUILD_INTEGRITY="${esbuild_integrity}" node -e 'const crypto=require("crypto"); const fs=require("fs"); const [algorithm, expected]=process.env.ESBUILD_INTEGRITY.split("-", 2); const actual=crypto.createHash(algorithm).update(fs.readFileSync("/tmp/esbuild-wasm.tgz")).digest("base64"); if (actual !== expected) throw new Error("esbuild-wasm integrity mismatch")'; \
  echo "${flatbuffers_sha256}  /tmp/flatbuffers.tgz" | sha256sum --check --strict; \
  echo "${typescript_sha256}  /tmp/typescript.tgz" | sha256sum --check --strict; \
  npm install --global --ignore-scripts --no-audit --no-fund \
    /tmp/esbuild-wasm.tgz /tmp/flatbuffers.tgz /tmp/typescript.tgz; \
  rm -f /tmp/esbuild-wasm.tgz /tmp/flatbuffers.tgz /tmp/typescript.tgz \
    /tmp/opk-web-package-lock.json

# .vscode/settings.json loads liblldb-17.so.1, so the debugger and server must stay on LLVM 17.
RUN ln -sf /usr/bin/lldb-17 /usr/local/bin/lldb && \
  ln -sf /usr/bin/lldb-server-17 /usr/local/bin/lldb-server

# Keep workflow diagnostics consistent with Dockerfile.pre-commit and scripts/setup-lxc-dev.sh.
ARG ACTIONLINT_VERSION=1.7.12

RUN set -eux; \
  arch="$(dpkg --print-architecture)"; \
  case "${arch}" in \
    amd64) actionlint_arch="amd64" ;; \
    i386) actionlint_arch="386" ;; \
    arm64) actionlint_arch="arm64" ;; \
    armel|armhf) actionlint_arch="armv6" ;; \
    *) echo "Unsupported actionlint architecture: ${arch}" >&2; exit 1 ;; \
  esac; \
  actionlint_archive="actionlint_${ACTIONLINT_VERSION}_linux_${actionlint_arch}.tar.gz"; \
  actionlint_base_url="https://github.com/rhysd/actionlint/releases/download/v${ACTIONLINT_VERSION}"; \
  tmp_dir="$(mktemp -d)"; \
  curl --location --retry 3 --retry-all-errors --retry-delay 2 -fsSLo \
    "${tmp_dir}/${actionlint_archive}" "${actionlint_base_url}/${actionlint_archive}"; \
  curl --location --retry 3 --retry-all-errors --retry-delay 2 -fsSLo \
    "${tmp_dir}/checksums.txt" "${actionlint_base_url}/actionlint_${ACTIONLINT_VERSION}_checksums.txt"; \
  checksum="$(grep " ${actionlint_archive}$" "${tmp_dir}/checksums.txt")"; \
  echo "${checksum%% *}  ${tmp_dir}/${actionlint_archive}" | sha256sum --check --strict; \
  tar -xzf "${tmp_dir}/${actionlint_archive}" -C "${tmp_dir}" actionlint; \
  install -m 0755 "${tmp_dir}/actionlint" /usr/local/bin/actionlint; \
  rm -rf "${tmp_dir}"; \
  actionlint -version; \
  shellcheck --version

COPY --chmod=0755 scripts/private/install-onnxruntime.sh /usr/local/bin/install-onnxruntime
RUN install-onnxruntime /opt/opk-deps/requirements/build.json

RUN set -eux; \
  getent group "${USER_GID}" >/dev/null || groupadd --gid "${USER_GID}" "${USERNAME}"; \
  id -u "${USERNAME}" >/dev/null 2>&1 || useradd -l -m -u "${USER_UID}" -g "${USER_GID}" -s /bin/bash "${USERNAME}"; \
  getent group video >/dev/null 2>&1 || groupadd video; \
  getent group render >/dev/null 2>&1 || groupadd render; \
  getent group audio >/dev/null 2>&1 || groupadd audio; \
  usermod -aG video,audio,render "${USERNAME}"; \
  mkdir -p /etc/sudoers.d; \
  echo "${USERNAME} ALL=(ALL) NOPASSWD:ALL" > "/etc/sudoers.d/90-${USERNAME}"; \
  chmod 0440 "/etc/sudoers.d/90-${USERNAME}"; \
  mkdir -p /work; \
  chown -R "${USER_UID}:${USER_GID}" /work; \
  test -p /tmp/opkcomm || mkfifo --mode=640 /tmp/opkcomm; \
  chown "${USERNAME}" /tmp/opkcomm

COPY requirements/build.json requirements/build.txt requirements/common.txt requirements/meson.txt \
  scripts/private/install-gst-python.py /tmp/opk-gst/
RUN /opt/opk-venvs/devtools/bin/python /tmp/opk-gst/install-gst-python.py /tmp/opk-gst && rm -rf /tmp/opk-gst

COPY tools/opk-ci /tmp/opk-tools/opk-ci
COPY tools/plumber /tmp/opk-tools/plumber
COPY generated/open_perception_kit/python /tmp/opk-tools/perception
COPY requirements/common.txt requirements/models.txt requirements/sdk.txt /opt/opk-deps/requirements/
RUN set -eux; \
  runtime_arch="$(dpkg --print-architecture)"; \
  case "${runtime_arch}" in amd64) runtime_arch=x86_64 ;; arm64) runtime_arch=aarch64 ;; *) exit 1 ;; esac; \
  numpy_wheel="$(python3 -c 'import json, sys; wheel=json.load(open(sys.argv[1]))["numpy"]["wheels"][sys.argv[2]]; print(wheel["url"] + "#sha256=" + wheel["sha256"])' /tmp/python-ops-runtime.json "${runtime_arch}")"; \
  flatbuffers_wheel="$(python3 -c 'import json; wheel=json.load(open("/tmp/perception-sdk.json"))["flatbuffers"]["python_wheel"]; print(wheel["url"] + "#sha256=" + wheel["sha256"])')"; \
  uv pip install --python /opt/opk-venvs/devtools/bin/python \
  -c /opt/opk-deps/requirements/sdk.txt \
  /tmp/opk-tools/opk-ci \
  /tmp/opk-tools/perception \
  /tmp/opk-tools/plumber \
  -r /opt/opk-deps/requirements/models.txt \
  "${numpy_wheel}" \
  "${flatbuffers_wheel}"; \
  uv pip install --python /opt/opk-venvs/python-ops-runtime/bin/python \
    --no-deps /tmp/opk-tools/perception; \
  /opt/opk-venvs/devtools/bin/python -I -c 'import open_perception_kit, plumber, gi; gi.require_version("Gst", "1.0"); from gi.repository import Gst; Gst.init(None)'; \
  /opt/opk-venvs/python-ops-runtime/bin/python -I -c 'import open_perception_kit'; \
  echo "export PATH=/opt/opk-venvs/devtools/bin:\$PATH" > /etc/profile.d/opk-devtools.sh; \
  chown -R "${USER_UID}:${USER_GID}" /opt/opk-venvs/devtools; \
  rm -rf /tmp/opk-tools /tmp/perception-sdk.json /tmp/python-ops-runtime.json

EXPOSE 8000 8001 8003 8005 9999 8080 2222

ENV GST_DEBUG=2 \
  GST_PLUGIN_PATH=/work/development/build/meson-out \
  LD_LIBRARY_PATH=/opt/opk-deps/onnxruntime/lib:/work/development/build/meson-out \
  OPK_PYTHON_RUNTIME_VENV=/opt/opk-venvs/python-ops-runtime \
  OPK_DEVTOOLS_VENV=/opt/opk-venvs/devtools

USER ${USERNAME}
WORKDIR /work

COPY --chmod=0755 scripts/private/development-entrypoint.sh /usr/local/bin/development-entrypoint
ENTRYPOINT ["/usr/local/bin/development-entrypoint"]

# Developer shell, editor, debugger, and network tooling.
FROM opk-dev-base AS opk-dev-tools

# Container account name, not an authentication credential.
# hadolint ignore=DL3064
ARG USERNAME=dev
ARG USER_UID=1000
ARG USER_GID=1000
ARG TARGETARCH

USER 0

RUN --mount=type=bind,source=var,target=/tmp/opk-executorch-packages,ro \
    --mount=type=bind,source=scripts/private/executorch/install-executorch-deb.sh,target=/tmp/install-executorch-deb.sh,ro \
    --mount=type=secret,id=executorch_artifactory_username,env=EXECUTORCH_ARTIFACTORY_USERNAME \
    --mount=type=secret,id=executorch_artifactory_password,env=EXECUTORCH_ARTIFACTORY_PASSWORD \
  bash /tmp/install-executorch-deb.sh

# ignore version pinning
# hadolint ignore=DL3008
# Lua 5.1 matches Neovim's LuaJIT ABI for the jsregexp LuaRock installed below.
RUN --mount=type=cache,target=/var/cache/apt,sharing=locked \
  --mount=type=cache,target=/var/lib/apt/lists,sharing=locked \
  set -eux; \
  apt-get update; \
  apt-get install -y --no-install-recommends \
  bash-completion bat clangd \
  bind9-dnsutils eza fd-find \
  ffmpeg fonts-powerline \
  gdb gcovr iproute2 \
  iputils-arping iputils-ping less \
  locales lua5.1 luarocks \
  mc nano neovim net-tools \
  nmap openssh-client powerline ripgrep \
  tcpdump tmux traceroute tree-sitter-cli \
  v4l-utils vim wl-clipboard \
  xz-utils zsh; \
  if apt-get install -y --no-install-recommends --dry-run gstreamer1.0-libav; then \
    apt-get install -y --no-install-recommends gstreamer1.0-libav; \
  else \
    echo 'NOTE: gstreamer1.0-libav not available on this image/mirror'; \
  fi; \
  sed -i 's/^# *\(en_US.UTF-8 UTF-8\)/\1/' /etc/locale.gen; \
  locale-gen en_US.UTF-8; \
  update-locale LANG=en_US.UTF-8; \
  chsh -s /usr/bin/zsh "${USERNAME}"

RUN set -eux; \
  case "${TARGETARCH}" in \
    amd64) nvim_arch=x86_64; cpptools_arch=x64 ;; \
    arm64) nvim_arch=arm64; cpptools_arch=arm64 ;; \
    *) echo "Unsupported development-tools architecture: ${TARGETARCH}" >&2; exit 1 ;; \
  esac; \
  nvim_archive="nvim-linux-${nvim_arch}.tar.gz"; \
  curl --proto "=https" --retry 3 --retry-all-errors --retry-delay 2 -fsSLo "/tmp/${nvim_archive}" \
  "https://github.com/neovim/neovim/releases/latest/download/${nvim_archive}"; \
  mkdir -p /opt/nvim; \
  tar -xzf "/tmp/${nvim_archive}" --strip-components=1 -C /opt/nvim; \
  cpptools_archive="cpptools-linux-${cpptools_arch}.vsix"; \
  curl --proto "=https" --retry 3 --retry-all-errors --retry-delay 2 -fsSLo "/tmp/${cpptools_archive}" \
  "https://github.com/microsoft/vscode-cpptools/releases/latest/download/${cpptools_archive}"; \
  mkdir -p "/home/${USERNAME}/bin/cpptools"; \
  unzip -q "/tmp/${cpptools_archive}" -d "/home/${USERNAME}/bin/cpptools"; \
  chown -R "${USER_UID}:${USER_GID}" "/home/${USERNAME}/bin"; \
  rm -f "/tmp/${nvim_archive}" "/tmp/${cpptools_archive}"

RUN set -eux; \
  luarocks install jsregexp; \
  ln -sf /opt/nvim/bin/nvim /usr/local/bin/nvim; \
  update-alternatives --install /usr/bin/vi vi /usr/local/bin/nvim 60; \
  update-alternatives --install /usr/bin/vim vim /usr/local/bin/nvim 60; \
  update-alternatives --set vim /usr/local/bin/nvim; \
  update-alternatives --set vi /usr/local/bin/nvim; \
  chmod +x "/home/${USERNAME}/bin/cpptools/extension/debugAdapters/bin/OpenDebugAD7"; \
  ln -sf "/home/${USERNAME}/bin/cpptools/extension/debugAdapters/bin/OpenDebugAD7" /usr/local/bin/OpenDebugAD7; \
  runuser -u "${USERNAME}" -- \
    git clone --quiet --depth 1 https://github.com/ohmyzsh/ohmyzsh.git "/home/${USERNAME}/.oh-my-zsh"; \
  mkdir -p "/home/${USERNAME}/.config" "/home/${USERNAME}/configs"; \
  ln -sfn "/home/${USERNAME}/configs/zshrc" "/home/${USERNAME}/.zshrc"; \
  ln -sfn "/home/${USERNAME}/configs/nvchad_2026_04" "/home/${USERNAME}/.config/nvim"; \
  chown -R "${USER_UID}:${USER_GID}" "/home/${USERNAME}/.config" "/home/${USERNAME}/configs" "/home/${USERNAME}/.zshrc"

COPY --chmod=0444 .devcontainer/configs/zshrc /home/${USERNAME}/configs/zshrc

ENV LANG=en_US.UTF-8 \
  LC_ALL=en_US.UTF-8 \
  SHELL=/bin/zsh \
  SSH_AUTH_SOCK=/ssh-agent

USER ${USERNAME}

# Final devcontainer image. Contract: tools and dependency libraries only. The
# repository is mounted at /work; OPK binaries are built from that checkout.
FROM opk-dev-tools AS opk-dev

# Container account name, not an authentication credential.
# hadolint ignore=DL3064
ARG USERNAME=dev
ARG OPK_PICAMERA=disabled

USER 0

# ignore version pinning
# hadolint ignore=DL3008
RUN --mount=type=cache,target=/var/cache/apt,sharing=locked \
  --mount=type=cache,target=/var/lib/apt/lists,sharing=locked \
  set -eux; \
  if [ "${OPK_PICAMERA}" = enabled ]; then \
    test "$(dpkg --print-architecture)" = arm64; \
    echo "deb [arch=arm64 trusted=yes] https://archive.raspberrypi.com/debian trixie main" \
    > /etc/apt/sources.list.d/raspberrypi.list; \
    set -- gstreamer1.0-libcamera libcamera-ipa; \
  fi; \
  apt-get update; \
  apt-get install -y --no-install-recommends openssh-server "$@"; \
  echo "if [[ -n \$SSH_CONNECTION && -r ~/.opk-ssh-env ]]; then source ~/.opk-ssh-env; fi" >> /etc/zsh/zshenv; \
  rm -f /etc/ssh/ssh_host_*_key*

RUN set -eux; \
  rm -rf /opt/opk-deps/onnxruntime-arm64; \
  if [ "$(dpkg --print-architecture)" = arm64 ]; then \
    ln -s onnxruntime /opt/opk-deps/onnxruntime-arm64; \
  else \
    install-onnxruntime /opt/opk-deps/requirements/build.json arm64 /opt/opk-deps/onnxruntime-arm64; \
  fi

USER ${USERNAME}
WORKDIR /work
COPY --from=opk-demo-media \
  /work/data/videos /opt/opk-app/data/videos
COPY --from=opk-models \
  /work/config/models /opt/opk-app/config/models

# Prewarm the macOS CI compiler cache on the native Arm64 image publisher.
FROM opk-dev AS opk-dev-macos-cache-build

USER 0
RUN install -d /opt/opk-ccache

ENV CCACHE_DIR=/opt/opk-ccache \
  CCACHE_MAXSIZE=2G

RUN --mount=type=bind,source=.,target=/work,rw \
  ./scripts/build.sh && ccache --show-stats
# The account is created in the parent image and supports configurable UIDs.
# hadolint ignore=DL3066
USER dev

FROM opk-dev AS opk-dev-macos-ci

USER 0
COPY --from=opk-dev-macos-cache-build /opt/opk-ccache /opt/opk-ccache
# The account is created in the parent image and supports configurable UIDs.
# hadolint ignore=DL3066
USER dev

# ==============================================================================
# Documentation Image Lane
# ==============================================================================

FROM opk-python-tools AS opk-docs-prepare

ENV DEBIAN_FRONTEND=noninteractive

# Keep diagram output and the versioned JAR path used by gen-doc.sh, setup.sh and VS Code aligned.
ARG PLANTUML_VERSION=1.2026.2

# ignore version pinning
# hadolint ignore=DL3008
RUN --mount=type=cache,target=/var/cache/apt,sharing=locked \
  --mount=type=cache,target=/var/lib/apt/lists,sharing=locked \
  set -eux; \
  apt-get update; \
  apt-get install -y --no-install-recommends \
  ca-certificates curl default-jre-headless graphviz fonts-dejavu-core

RUN set -eux; \
  mkdir -p /opt/opk-deps; \
  plantuml_jar="plantuml-mit-${PLANTUML_VERSION}.jar"; \
  plantuml_base_url="https://github.com/plantuml/plantuml/releases/download/v${PLANTUML_VERSION}"; \
  curl --location --retry 3 --retry-all-errors --retry-delay 2 -fsSLo "/opt/opk-deps/${plantuml_jar}" "${plantuml_base_url}/${plantuml_jar}"

WORKDIR /work

FROM opk-dev-base AS opk-docs

# Container account name, not an authentication credential.
# hadolint ignore=DL3064
ARG USERNAME=dev
ARG ARM_DOCS_VERSION=0.12.1
ARG PNPM_VERSION=12.21.0
ARG NPM_REGISTRY=https://registry.npmjs.org

ENV NPM_CONFIG_REGISTRY=${NPM_REGISTRY} \
  PNPM_CONFIG_REGISTRY=${NPM_REGISTRY}

USER 0

# ignore version pinning
# hadolint ignore=DL3008
RUN --mount=type=cache,target=/var/cache/apt,sharing=locked \
  --mount=type=cache,target=/var/lib/apt/lists,sharing=locked \
  set -eux; \
  apt-get update; \
  apt-get install -y --no-install-recommends \
  doxygen graphviz \
  default-jdk fonts-dejavu-core

COPY --from=opk-docs-prepare /opt/opk-deps/ /opt/opk-deps/

RUN npm install --global "pnpm@${PNPM_VERSION}"
RUN set -eux; \
  curl --location --retry 3 --retry-all-errors --retry-delay 2 -fsSLo /tmp/arm-docs.deb \
    "https://artifacts.tools.arm.com/tools-deb/pool/arm-docs-github-action_${ARM_DOCS_VERSION}_$(dpkg --print-architecture).deb"; \
  dpkg --install /tmp/arm-docs.deb; \
  rm /tmp/arm-docs.deb

USER ${USERNAME}
WORKDIR /work

# ==============================================================================
# Deployment Build and Runtime Images
# ==============================================================================

FROM ${UV_BASE} AS opk-gst-python
RUN --mount=from=opk-python-lock,source=/selection,target=/selection \
  apt-get update && xargs -a /selection/dev-debs apt-get install -y --no-install-recommends \
    ca-certificates curl xz-utils build-essential meson pkg-config libcairo2-dev libgirepository-2.0-dev \
    python-gi-dev libgstreamer-plugins-base1.0-dev && rm -rf /var/lib/apt/lists/* && \
  UV_PYTHON_INSTALL_DIR=/opt/python/managed uv venv --seed --python "$(cat /selection/python)" /opt/python/env
ENV PATH=/opt/python/env/bin:${PATH}
COPY requirements/build.json requirements/build.txt requirements/common.txt requirements/meson.txt \
  scripts/private/install-gst-python.py /tmp/opk-gst/
RUN /opt/python/env/bin/python /tmp/opk-gst/install-gst-python.py /tmp/opk-gst && rm -rf /tmp/opk-gst

FROM debian:trixie-slim AS opk-gstreamer-runtime-base

COPY --from=opk-gst-python /opt/python/ /opt/python/
ENV PATH=/opt/python/env/bin:${PATH}

ENV DEBIAN_FRONTEND=noninteractive \
  LANG=C.UTF-8 \
  LC_ALL=C.UTF-8

# ignore version pinning
# hadolint ignore=DL3008
RUN --mount=type=cache,target=/var/cache/apt,sharing=locked \
  --mount=type=cache,target=/var/lib/apt/lists,sharing=locked \
  --mount=from=opk-python-lock,source=/selection/runtime-debs,target=/runtime-debs \
  set -eux; \
  apt-get update; \
  xargs -a /runtime-debs apt-get install -y --no-install-recommends \
  ca-certificates \
  gstreamer1.0-plugins-base \
  gstreamer1.0-tools \
  libgstreamer1.0-0 \
  libvulkan1 \
  mesa-vulkan-drivers \
  libcairo2 libgirepository-2.0-0 gir1.2-gst-plugins-base-1.0; \
  python3 -c 'import sysconfig; print(sysconfig.get_config_var("LIBDIR"))' > /etc/ld.so.conf.d/opk-python.conf; \
  bindings="$(python3 -c 'import sysconfig; print(sysconfig.get_path("platlib"))')"; \
  base_python="$(readlink -f /opt/python/env/bin/python)"; \
  system_site="$("$base_python" -c 'import sysconfig; print(sysconfig.get_path("platlib"))')"; \
  mkdir -p "$system_site"; \
  ln -s "$bindings"/gi "$bindings"/cairo "$bindings"/pygtkcompat \
    "$bindings"/pygobject-*.dist-info "$bindings"/pycairo-*.dist-info "$system_site/"; \
  ldconfig; \
  update-ca-certificates; \
  rm -rf /var/lib/apt/lists/*

FROM opk-gstreamer-runtime-base AS opk-python-ops-runtime

ENV PIP_DISABLE_PIP_VERSION_CHECK=1 \
  PYTHONDONTWRITEBYTECODE=1

COPY tools/perception/sdk.json /tmp/perception-sdk.json
COPY development/ops-python/runtime.json /tmp/python-ops-runtime.json
COPY --chmod=0755 scripts/setup-python-ops-runtime.sh /usr/local/bin/setup-python-ops-runtime

RUN set -eux; \
  setup-python-ops-runtime \
    --venv /opt/opk-venvs/python-ops-runtime \
    --runtime-json /tmp/python-ops-runtime.json \
    --sdk-json /tmp/perception-sdk.json; \
  rm -rf \
    /tmp/perception-sdk.json \
    /tmp/python-ops-runtime.json

COPY --from=opk-release-sources /work/generated/open_perception_kit/python /tmp/perception-python
RUN set -eux; \
  /opt/opk-venvs/python-ops-runtime/bin/pip install --no-cache-dir --no-deps \
    /tmp/perception-python; \
  /opt/opk-venvs/python-ops-runtime/bin/python -c 'import open_perception_kit'; \
  rm -rf /tmp/perception-python

FROM opk-cross-build-base AS opk-deployment-build-base

SHELL ["/bin/bash", "-o", "pipefail", "-c"]

ARG TARGETARCH
ARG NO_EXAMPLE_CONTENT=false
ARG OPK_RELEASE_BUILD=false
ARG OPK_MLWL=disabled

COPY --from=opk-release-sources /work/tools/perception/sdk.json /work/tools/perception/sdk.json
COPY --from=opk-release-sources /work/development/ops-python/runtime.json /tmp/python-ops-runtime.json
COPY --from=opk-release-sources --chmod=0755 /work/scripts/private/install-target-sysroot.sh /usr/local/bin/install-target-sysroot
# ignore version pinning
# hadolint ignore=DL3008
RUN --mount=type=cache,target=/var/cache/apt,sharing=locked \
  --mount=type=cache,target=/var/lib/apt/lists,sharing=locked \
  set -eux; \
  case "${TARGETARCH}" in amd64 | arm64) ;; *) exit 1 ;; esac; \
  if [ "${TARGETARCH}" != "$(dpkg --print-architecture)" ]; then \
    test "${TARGETARCH}" = arm64; \
    python_minor="$(python3 -c 'import sysconfig; print(sysconfig.get_python_version())')"; \
    install-target-sysroot "${TARGETARCH}" /work/tools/perception/sdk.json "${python_minor}"; \
    setup-python-ops-runtime --architecture "${TARGETARCH}" --numpy-headers /opt/opk-sysroots/arm64/usr/include \
      --runtime-json /tmp/python-ops-runtime.json --sdk-json /work/tools/perception/sdk.json; \
  elif [ "${OPK_RELEASE_BUILD}" = true ]; then \
    apt-get update; \
    apt-get install -y --no-install-recommends \
      binutils libusb-1.0-0-dev zlib1g-dev; \
  fi

COPY --from=opk-release-sources --chmod=0755 /work/scripts/private/install-onnxruntime.sh /usr/local/bin/install-onnxruntime
RUN install-onnxruntime \
  /opt/opk-deps/requirements/build.json "${TARGETARCH}" /opt/opk-deps/onnxruntime

RUN --mount=type=bind,source=var,target=/tmp/opk-executorch-packages,ro \
    --mount=type=bind,source=scripts/private/executorch/install-executorch-deb.sh,target=/tmp/install-executorch-deb.sh,ro \
    --mount=type=secret,id=executorch_artifactory_username \
    --mount=type=secret,id=executorch_artifactory_password \
  set -eu; \
  if [ "${OPK_RELEASE_BUILD}" = true ]; then \
    test "${TARGETARCH}" = "$(dpkg --print-architecture)"; \
    EXECUTORCH_ARTIFACTORY_USERNAME="$(cat /run/secrets/executorch_artifactory_username 2>/dev/null || true)"; \
    EXECUTORCH_ARTIFACTORY_PASSWORD="$(cat /run/secrets/executorch_artifactory_password 2>/dev/null || true)"; \
    export EXECUTORCH_ARTIFACTORY_USERNAME EXECUTORCH_ARTIFACTORY_PASSWORD; \
    bash /tmp/install-executorch-deb.sh; \
  fi

WORKDIR /work
COPY --from=opk-release-sources /work/tools/perception tools/perception
COPY --from=opk-release-sources /work/scripts/private/install-mlwl.py scripts/private/install-mlwl.py
COPY --from=opk-release-sources /work/requirements/mlwl.json requirements/mlwl.json
COPY --from=opk-release-sources /work/requirements/patches/mlwl requirements/patches/mlwl
RUN set -eu; \
  case "${OPK_MLWL}" in \
    enabled) \
      test "${TARGETARCH}" = "$(dpkg --print-architecture)"; \
      python3 scripts/private/install-mlwl.py /opt/opk-deps/mlwl ;; \
    disabled) ;; \
    *) echo 'OPK_MLWL must be enabled or disabled' >&2; exit 1 ;; \
  esac

ENV MLWorkloadLibraryForVulkan_DIR=/opt/opk-deps/mlwl/lib64/cmake/MLWorkloadLibraryForVulkan \
  CMAKE_PREFIX_PATH=/opt/opk-deps/mlwl

COPY --from=opk-release-sources /work/development/meson.build /work/development/meson.options development/
COPY --from=opk-release-sources /work/development/subprojects/*.wrap development/subprojects/
COPY --from=opk-release-sources /work/development/subprojects/packagefiles development/subprojects/packagefiles
RUN meson subprojects download --sourcedir /work/development

COPY --from=opk-release-sources /work/scripts/build.sh scripts/build.sh
COPY --from=opk-release-sources /work/scripts/private/shtools.sh scripts/private/shtools.sh
COPY --from=opk-release-sources /work/scripts/private/deployment-runtime.sh scripts/private/deployment-runtime.sh
COPY --from=opk-release-sources --chmod=0755 /work/scripts/perception-sdk.sh scripts/perception-sdk.sh
COPY --from=opk-release-sources --chmod=0755 /work/scripts/private/run-perception-sdk.sh scripts/private/run-perception-sdk.sh
COPY --from=opk-release-sources /work/scripts/release/ReleaseTool.py scripts/release/
COPY --from=opk-release-sources /work/.clang-format /work/.cmake-format.yaml ./
COPY --from=opk-release-sources /work/tools/config_versions.py tools/config_versions.py

COPY --from=opk-release-sources /work/tools/flowdata-sdk tools/flowdata-sdk
COPY --from=opk-release-sources /work/schemas/perception/metadata schemas/perception/metadata
COPY --from=opk-release-sources /work/schemas/control schemas/control
COPY --from=opk-release-sources /work/development development
COPY --from=opk-release-sources /work/generated generated
COPY --from=opk-release-sources /work/LICENSE /work/NOTICE ./
COPY --from=opk-release-sources /work/docs/third-party-licenses.md docs/third-party-licenses.md
COPY --from=opk-release-sources /work/docs/public/licensing.md docs/public/licensing.md
COPY --from=opk-release-sources /work/docs/public/sdk docs/public/sdk
COPY --from=opk-release-sources /work/requirements/build.json /work/requirements/python-ops.txt requirements/
COPY --from=opk-release-sources /work/data data
# Release and deployment images contain descriptors only. Users download models
# through the quick-start development flow with their own Hugging Face access.
COPY --from=opk-release-sources /work/config config

ARG OPK_RELEASE_SOURCE_COMMIT=""
ARG NINJAFLAGS=-j2

FROM opk-deployment-build-base AS opk-deployment-build

# SHELL selects Bash; hadolint 2.15.1 misclassifies this derived stage as sh.
# hadolint ignore=SC3054
RUN --mount=type=cache,id=opk-deployment-ccache,target=/work/.cache/ccache,sharing=locked \
  set -eux; \
  export CCACHE_DIR=/work/.cache/ccache; \
  export CCACHE_MAXSIZE=2G; \
  export CCACHE_UMASK=000; \
  ccache --zero-stats; \
  /opt/opk-venvs/python-ops-runtime/bin/python -m pip install --no-cache-dir --no-deps \
    /work/generated/open_perception_kit/python; \
  /opt/opk-venvs/python-ops-runtime/bin/python -c \
    'import flatbuffers, numpy, open_perception_kit'; \
  native_arch="$(dpkg --print-architecture)"; \
  extra_setup_args=(); \
  if [ "${OPK_RELEASE_BUILD}" = true ]; then \
    extra_setup_args=("--extra-setup-args=-Drelease_package=true,-Dprefix=/,-Dlibdir=lib"); \
  elif [ "${TARGETARCH}" != "${native_arch}" ]; then \
    extra_setup_args=("--extra-setup-args=--cross-file=/work/development/cross/aarch64-linux-gnu.ini"); \
  fi; \
  mkdir -p /work/tools; \
  executorch=auto; \
  if [ "${OPK_RELEASE_BUILD}" = true ]; then \
    executorch=enabled; \
  fi; \
  OPK_EXECUTORCH="${executorch}" \
  OPK_PYTHON_OPS=enabled \
  OPK_PYTHON_RUNTIME_VENV=/opt/opk-venvs/python-ops-runtime \
  OPK_ONNXRUNTIME_ROOT=/opt/opk-deps/onnxruntime \
  NINJAFLAGS="${NINJAFLAGS}" \
  ./scripts/build.sh release false "${extra_setup_args[@]}"; \
  ccache --show-stats; \
  mkdir -p /opt/opk-app/development/build/meson-out /opt/opk-app/tools /opt/opk-app/scripts/private; \
  find /work/development/build \
    -path /work/development/build/subprojects -prune -o \
    -type f -name "*.so" -exec cp {} /opt/opk-app/development/build/meson-out/ \; ; \
  if [ "${OPK_MLWL}" = enabled ]; then \
    cp /opt/opk-deps/mlwl/lib64/libmlworkloadlib.so \
      /opt/opk-app/development/build/meson-out/; \
  fi; \
  cp /work/tools/opk-menu /opt/opk-app/tools/; \
  cp /work/scripts/private/deployment-runtime.sh /opt/opk-app/scripts/private/; \
  /opt/opk-venvs/python-ops-runtime/bin/python \
    /work/scripts/release/ReleaseTool.py stage-legal \
    --repo-root /work --stage-root /opt/opk-app --include-python; \
  chmod +x /opt/opk-app/tools/opk-menu /opt/opk-app/scripts/private/deployment-runtime.sh; \
  mkdir -p /opt/opk-release-artifacts; \
  if [ "${OPK_RELEASE_BUILD}" = true ]; then \
    case "${TARGETARCH}" in \
      amd64) architecture=x86_64 ;; \
      arm64) architecture=aarch64 ;; \
    esac; \
    package_root=/opt/opk-release-root; \
    test -n "${OPK_RELEASE_SOURCE_COMMIT}"; \
    /work/scripts/perception-sdk.sh package \
      --output-dir /tmp/open-perception-kit-input \
      --artifact-dir /opt/opk-deps/open-perception-kit-artifacts \
      --repository-commit "${OPK_RELEASE_SOURCE_COMMIT}"; \
    mkdir -p \
      "${package_root}/lib/opk" \
      "${package_root}/share/opk" \
      "${package_root}/share/opk/open-perception-kit"; \
    /work/tools/opk-config-check --root /work; \
    DESTDIR="${package_root}" meson install \
      -C /work/development/build --skip-subprojects; \
    onnxruntime_version="$(python3 -c 'import json; print(json.load(open("/opt/opk-deps/requirements/build.json"))["onnxruntime"])')"; \
    cp "/opt/opk-deps/onnxruntime/lib/libonnxruntime.so.${onnxruntime_version}" \
      "${package_root}/lib/opk/"; \
    ln -s "libonnxruntime.so.${onnxruntime_version}" \
      "${package_root}/lib/opk/libonnxruntime.so.1"; \
    if [ "${OPK_MLWL}" = enabled ]; then \
      cp /opt/opk-deps/mlwl/lib64/libmlworkloadlib.so \
        /opt/opk-deps/mlwl/lib64/libmlworkloadlib.so.provenance.json \
        "${package_root}/lib/opk/"; \
    fi; \
    /opt/opk-venvs/python-ops-runtime/bin/python /work/scripts/release/ReleaseTool.py stage-legal \
      --repo-root /work --stage-root "${package_root}"; \
    cp -a /tmp/open-perception-kit-input/. \
      "${package_root}/share/opk/open-perception-kit/"; \
    cp /work/generated/open_perception_kit/python/pyproject.toml \
      "${package_root}/share/opk/python/"; \
    cp /work/requirements/python-ops.txt \
      "${package_root}/share/opk/python/requirements.txt"; \
    cp /opt/opk-deps/onnxruntime/provenance.json \
      "${package_root}/lib/opk/libonnxruntime.so.${onnxruntime_version}.provenance.json"; \
    python3 /work/scripts/release/ReleaseTool.py stage-models \
      --repo-root /work --stage-root "${package_root}"; \
    python3 /work/scripts/release/ReleaseTool.py validate-package \
      --architecture "${architecture}" \
      --expected-commit "${OPK_RELEASE_SOURCE_COMMIT}" \
      --repo-root /work --package-root "${package_root}"; \
    rm -rf /tmp/open-perception-kit-input; \
  fi; \
  rm -rf /work/development/build

ARG OPK_RELEASE_VERSION=""
RUN set -eux; \
  if [ -n "${OPK_RELEASE_VERSION}" ]; then \
    test "${OPK_RELEASE_BUILD}" = true; \
    case "${TARGETARCH}" in \
      amd64) architecture=x86_64 ;; \
      arm64) architecture=aarch64 ;; \
    esac; \
    package_name="opk-${OPK_RELEASE_VERSION}-linux-${architecture}"; \
    package_root="/tmp/opk-release/${package_name}"; \
    mkdir -p /tmp/opk-release; \
    cp -a /opt/opk-release-root "${package_root}"; \
    archive="/opt/opk-release-artifacts/${package_name}.tar.gz"; \
    tar -C /tmp/opk-release -czf "${archive}" "${package_name}"; \
    tar --occurrence=1 -tzf "${archive}" "${package_name}/share/opk/python/opk_detection_filter.py"; \
    sha256sum "${archive}"; \
    rm -rf /tmp/opk-release; \
  fi

FROM opk-python-ops-runtime AS opk-deployment-base

# Container account name, not an authentication credential.
# hadolint ignore=DL3064
ARG USERNAME=opk
ARG USER_UID=1000
ARG USER_GID=1000
ARG OPK_PIPELINE=yolo26n-320
ARG OPK_PICAMERA=disabled

ENV DEBIAN_FRONTEND=noninteractive \
  LANG=C.UTF-8 \
  LC_ALL=C.UTF-8 \
  GST_DEBUG=2 \
  GST_PLUGIN_PATH=/work/development/build/meson-out \
  OPK_PLUGIN_PATH=/work/development/build/meson-out \
  LD_LIBRARY_PATH=/opt/opk-deps/onnxruntime/lib:/work/development/build/meson-out \
  OPK_PYTHON_RUNTIME_VENV=/opt/opk-venvs/python-ops-runtime \
  OPK_PIPELINE=${OPK_PIPELINE}

SHELL ["/bin/bash", "-o", "pipefail", "-c"]

# ignore version pinning
# hadolint ignore=DL3008
RUN --mount=type=cache,target=/var/cache/apt,sharing=locked \
  --mount=type=cache,target=/var/lib/apt/lists,sharing=locked \
  set -eux; \
  apt-get update; \
  apt-get install -y --no-install-recommends \
  gstreamer1.0-nice \
  gstreamer1.0-pipewire \
  gstreamer1.0-plugins-bad \
  gstreamer1.0-plugins-good \
  libfftw3-single3 \
  libfmt10 \
  libjson-glib-1.0-0 \
  libsoup-3.0-0 \
  libssl3t64 \
  libusb-1.0-0 \
  zlib1g; \
  if [ "${OPK_PICAMERA}" = enabled ]; then \
    test "$(dpkg --print-architecture)" = arm64; \
    echo "deb [arch=arm64 trusted=yes] https://archive.raspberrypi.com/debian trixie main" \
    > /etc/apt/sources.list.d/raspberrypi.list; \
    apt-get update; \
    apt-get install -y --no-install-recommends \
    gstreamer1.0-libcamera libcamera-ipa; \
  fi; \
  ptp_helpers=(/usr/lib/*-linux-gnu/gstreamer1.0/gstreamer-1.0/gst-ptp-helper); \
  test "${#ptp_helpers[@]}" -eq 1; \
  install -m 0755 "${ptp_helpers[0]}" /tmp/gst-ptp-helper; \
  mv /tmp/gst-ptp-helper "${ptp_helpers[0]}"; \
  update-ca-certificates; \
  rm -rf /var/lib/apt/lists/*

RUN set -eux; \
  getent group "${USER_GID}" >/dev/null || groupadd --gid "${USER_GID}" "${USERNAME}"; \
  id -u "${USERNAME}" >/dev/null 2>&1 || useradd -l -m -u "${USER_UID}" -g "${USER_GID}" -s /bin/bash "${USERNAME}"; \
  getent group video >/dev/null 2>&1 || groupadd video; \
  getent group render >/dev/null 2>&1 || groupadd render; \
  getent group audio >/dev/null 2>&1 || groupadd audio; \
  usermod -aG video,audio,render "${USERNAME}"; \
  mkdir -p /work /tmp; \
  test -p /tmp/opkcomm || mkfifo --mode=640 /tmp/opkcomm; \
  chown -R "${USER_UID}:${USER_GID}" /work /tmp/opkcomm

COPY --from=opk-deployment-build /opt/opk-deps/onnxruntime/lib /opt/opk-deps/onnxruntime/lib
COPY --from=opk-deployment-build /work/config /work/config
COPY --from=opk-release-sources /work/data /work/data
COPY --from=opk-demo-media /work/data/videos /work/data/videos
COPY --from=opk-release-sources /work/development/web /work/development/web
COPY --from=opk-release-sources /work/development/ops-python/opk_detection_filter.py /work/share/opk/python/
COPY --from=opk-deployment-build /opt/opk-app/development/build /work/development/build
COPY --from=opk-deployment-build /opt/opk-app/tools /work/tools
COPY --from=opk-deployment-build /opt/opk-app/scripts /work/scripts
COPY --from=opk-deployment-build /opt/opk-app/share/opk/licenses /share/opk/licenses
COPY --from=opk-release-sources /work/scripts/release/ReleaseTool.py /work/scripts/release/ReleaseTool.py
COPY --from=opk-release-sources --chmod=0755 /work/scripts/release/smoke-opk-package.sh /work/scripts/release/smoke-opk-package.sh
COPY --from=opk-deployment-build /opt/opk-release-artifacts /opt/opk-release-artifacts

RUN --mount=type=bind,from=opk-release-sources,source=/work/scripts/release/smoke-detection-filter.py,target=/tmp/smoke-detection-filter.py \
  set -eux; \
  python3 /work/scripts/release/ReleaseTool.py validate-legal --package-root / --require-python; \
  dpkg-query -W -f='${Package}\t${Version}\n' > /share/opk/licenses/debian-packages.tsv; \
  /opt/opk-venvs/python-ops-runtime/bin/python -c \
    'import flatbuffers, numpy, open_perception_kit'; \
  python_ops=/work/development/build/meson-out/opk-python-ops.so; \
  test -f "${python_ops}"; \
  if ldd "${python_ops}" | grep -q 'not found'; then exit 1; fi; \
  /opt/opk-venvs/python-ops-runtime/bin/python /tmp/smoke-detection-filter.py

EXPOSE 8000
EXPOSE 8001
EXPOSE 8005
EXPOSE 9999
EXPOSE 8080
EXPOSE 2222

USER ${USERNAME}
WORKDIR /work

ARG TARGETARCH
ARG OPK_RELEASE_VERSION=""
RUN --network=none \
  --mount=type=bind,source=development/tests/python_script_op/runtime_environment.py,target=/tmp/runtime_environment.py,readonly \
  set -eux; \
  if [ -z "${OPK_RELEASE_VERSION}" ]; then \
    exit 0; \
  fi; \
  case "${TARGETARCH}" in \
    amd64) architecture=x86_64 ;; \
    arm64) architecture=aarch64 ;; \
    *) exit 1 ;; \
  esac; \
  package_name="opk-${OPK_RELEASE_VERSION}-linux-${architecture}"; \
  /work/scripts/release/smoke-opk-package.sh \
    "/opt/opk-release-artifacts/${package_name}.tar.gz" \
    /tmp/runtime_environment.py

ENTRYPOINT ["/work/scripts/private/deployment-runtime.sh"]

# ==============================================================================
# Debian package artifacts
# ==============================================================================

FROM opk-deployment-build-base AS opk-debian-build

COPY --from=opk-release-sources /work/scripts/private/packaging scripts/private/packaging
COPY --from=opk-release-sources /work/docs docs
COPY --from=opk-models /work/config/models config/models
COPY --from=opk-demo-media /work/data/videos data/videos

RUN --mount=type=cache,id=opk-deployment-ccache,target=/work/.cache/ccache,sharing=locked \
  set -eux; \
  test "${OPK_RELEASE_BUILD}" = true; \
  export CCACHE_DIR=/work/.cache/ccache; \
  export CCACHE_MAXSIZE=2G; \
  export CCACHE_UMASK=000; \
  /opt/opk-venvs/python-ops-runtime/bin/pip install --no-cache-dir --no-deps \
    /work/generated/open_perception_kit/python; \
  multiarch="$(dpkg-architecture -qDEB_HOST_MULTIARCH)"; \
  OPK_EXECUTORCH=enabled \
  OPK_PYTHON_OPS=enabled \
  OPK_PYTHON_RUNTIME_VENV=/opt/opk-venvs/python-ops-runtime \
  OPK_ONNXRUNTIME_ROOT=/opt/opk-deps/onnxruntime \
  NINJAFLAGS="${NINJAFLAGS}" \
  ./scripts/build.sh release false \
    "--extra-setup-args=-Drelease_package=true,-Ddeb_package=true,-Ddemo_deb_package=true,-Dprefix=/usr,-Dlibdir=lib/${multiarch}"; \
  meson compile -C /work/development/build -j 2 opk-runtime-deb opk-demo-deb; \
  mkdir -p /opt/opk-debian-artifacts; \
  cp /work/development/build/meson-out/opk-runtime_*.deb \
    /work/development/build/meson-out/opk-demo_*.deb /opt/opk-debian-artifacts/

FROM scratch AS opk-debian-packages

COPY --from=opk-debian-build /opt/opk-debian-artifacts/ /

# ==============================================================================
# Cairn Integration Runtime
# ==============================================================================

FROM opk-build-base AS opk-cairn-build

ARG TARGETARCH

WORKDIR /work
COPY --from=opk-release-sources /work/development development
COPY --from=opk-release-sources /work/generated generated
COPY --from=opk-release-sources /work/config/schemas config/schemas
COPY --from=opk-release-sources /work/schemas/control schemas/control
COPY --from=opk-release-sources /work/requirements/build.json requirements/build.json
COPY --from=opk-release-sources /work/LICENSE /work/NOTICE ./
COPY --from=opk-release-sources /work/docs/third-party-licenses.md docs/third-party-licenses.md
COPY --from=opk-release-sources /work/docs/public/licensing.md docs/public/licensing.md
COPY --from=opk-release-sources /work/scripts/release/ReleaseTool.py scripts/release/
COPY --from=opk-release-sources /work/data data
COPY --from=opk-release-sources /work/config/models/yolo26n-320 config/models/yolo26n-320
COPY --from=opk-release-sources --chmod=0755 /work/scripts/build.sh scripts/build.sh
COPY --from=opk-release-sources --chmod=0755 /work/scripts/private/install-onnxruntime.sh scripts/private/install-onnxruntime.sh
COPY --from=opk-release-sources /work/scripts/private/shtools.sh scripts/private/shtools.sh

RUN set -eux; \
  mkdir -p tools; \
  scripts/private/install-onnxruntime.sh \
    /opt/opk-deps/requirements/build.json "${TARGETARCH}" /opt/opk-deps/onnxruntime; \
  OPK_EXECUTORCH=disabled \
  OPK_ONNXRUNTIME_ROOT=/opt/opk-deps/onnxruntime \
    scripts/build.sh release false; \
  python3 scripts/release/ReleaseTool.py stage-legal \
    --repo-root /work --stage-root /opt/opk-app

FROM opk-gstreamer-runtime-base AS opk-cairn-runtime

# Container account name, not an authentication credential.
# hadolint ignore=DL3064
ARG USERNAME=opk
ARG USER_UID=1000
ARG USER_GID=1000

ENV DEBIAN_FRONTEND=noninteractive \
  LANG=C.UTF-8 \
  LC_ALL=C.UTF-8 \
  GST_PLUGIN_PATH=/work/runtime \
  LD_LIBRARY_PATH=/work/runtime

RUN set -eux; \
  getent group "${USER_GID}" >/dev/null || groupadd --gid "${USER_GID}" "${USERNAME}"; \
  id -u "${USERNAME}" >/dev/null 2>&1 || useradd -l -m -u "${USER_UID}" -g "${USER_GID}" -s /bin/bash "${USERNAME}"

WORKDIR /work
COPY --from=opk-cairn-build /opt/opk-app/share/opk/licenses /share/opk/licenses
COPY --from=opk-release-sources /work/scripts/release/ReleaseTool.py scripts/release/ReleaseTool.py
COPY --from=opk-cairn-build /opt/opk-deps/onnxruntime/lib/ runtime/
COPY --from=opk-cairn-build \
  /work/development/build/meson-out/libfmt.so \
  /work/development/build/meson-out/libopk-common.so \
  /work/development/build/meson-out/libopk-onnx.so \
  /work/development/build/meson-out/libopkinfer.so \
  /work/development/build/meson-out/opk-gpu-ops.so \
  /work/development/build/meson-out/opk-onnx-ops.so \
  /work/development/build/meson-out/opk-runtime.so \
  /work/development/build/meson-out/opk-std-ops.so \
  runtime/
COPY --from=opk-cairn-build /work/config/models/yolo26n-320/ config/models/yolo26n-320/
COPY --from=opk-cairn-build \
  /work/data/images/GettyImages-1140581459-thumbnail.jpg \
  data/images/GettyImages-1140581459-thumbnail.jpg

RUN python3 scripts/release/ReleaseTool.py validate-legal --package-root / && \
  dpkg-query -W -f='${Package}\t${Version}\n' > /share/opk/licenses/debian-packages.tsv

USER ${USERNAME}
