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

"""Build-time checks and staging for OPK release packages."""

from __future__ import annotations

import argparse
import configparser
import filecmp
import hashlib
import importlib.metadata
import io
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import zipfile
from pathlib import Path
from urllib.error import HTTPError, URLError
from urllib.request import Request, urlopen

ARCHITECTURES = {"x86_64", "aarch64"}
MESON_COMPONENTS = {
    "asio", "cpp-httplib", "fmt", "gtest", "jsoncons", "magic_enum",
    "nlohmann_json", "stb", "tl-expected", "websocketpp",
}
LEGAL_PREFIXES = ("license", "licence", "copying", "notice", "copyright", "thirdpartynotices", "git_commit_id")
# These source files carry upstream attributions absent from the top-level licences.
# Preserve their complete original bytes in the legal tree, including embedded terms.
SOURCE_LEGAL_NOTICES = (
    ("jsoncons", "include/jsoncons/detail/grisu3.hpp"),
    ("nlohmann_json", "include/nlohmann/detail/conversions/to_chars.hpp"),
    ("nlohmann_json", "include/nlohmann/thirdparty/hedley/hedley.hpp"),
)
OPK_LEGAL_NOTICES = ("LICENSE", "NOTICE", "third-party-licenses.md", "README.md")
# Required original files in the staged notice tree.
CORE_LEGAL_NOTICES = (
    "asio/COPYING", "asio/LICENSE_1_0.txt", "cpp-httplib/LICENSE", "fmt/LICENSE",
    "gtest/LICENSE", "jsoncons/LICENSE", "magic_enum/LICENSE", "nlohmann_json/LICENSE.MIT",
    "stb/LICENSE", "tl-expected/COPYING", "websocketpp/COPYING",
    "onnxruntime/LICENSE", "onnxruntime/ThirdPartyNotices.txt",
    "flatbuffers/LICENSE", "lucide/LICENSE", "wafer/NOTICE",
    "wafer/LICENSES/Lato.txt", "wafer/LICENSES/Cousine.txt",
)
MLWL_LEGAL_NOTICES = (
    "mlwl/LICENSES/Apache-2.0.txt", "vgf/LICENSES/Apache-2.0.txt", "flatbuffers/LICENSE",
    "Vulkan-Headers/LICENSES/Apache-2.0.txt", "Vulkan-Headers/LICENSES/MIT.txt",
    "ai-ml-workload-library.spdx.json",
    "patches/0001-vulkan-device-compatibility.patch",
)
MLWL_RUNTIME_LIBRARY = "libmlworkloadlib.so"
ONNX_INFERENCE_OP = "opk-onnx-ops/inference/Inference"
ONNX_MODEL_SUFFIX = ".onnx"
EXECUTORCH_INFERENCE_OP = "opk-executorch-ops/inference/Inference"
EXECUTORCH_MODEL_SUFFIX = ".pte"
RELEASE_MODELS = {
    "mobilegaze-mobilenet-v2": (ONNX_INFERENCE_OP, ONNX_MODEL_SUFFIX),
    "mobilegaze-mobilenet-v2-executorch": (
        EXECUTORCH_INFERENCE_OP,
        EXECUTORCH_MODEL_SUFFIX,
    ),
    "nitec-resnet-18": (ONNX_INFERENCE_OP, ONNX_MODEL_SUFFIX),
    "nitec-resnet-18-executorch": (
        EXECUTORCH_INFERENCE_OP,
        EXECUTORCH_MODEL_SUFFIX,
    ),
    "ultraface-rfb-320": (ONNX_INFERENCE_OP, ONNX_MODEL_SUFFIX),
    "yolo26n-320": (ONNX_INFERENCE_OP, ONNX_MODEL_SUFFIX),
    "yolo26n-480": (ONNX_INFERENCE_OP, ONNX_MODEL_SUFFIX),
    "yolo26n-640": (ONNX_INFERENCE_OP, ONNX_MODEL_SUFFIX),
    "yolo26s-320": (ONNX_INFERENCE_OP, ONNX_MODEL_SUFFIX),
    "yolo26s-480": (ONNX_INFERENCE_OP, ONNX_MODEL_SUFFIX),
    "yolo26s-640": (ONNX_INFERENCE_OP, ONNX_MODEL_SUFFIX),
}
RELEASE_MODEL_NAMES = set(RELEASE_MODELS)
PLUGIN_NAMES = {
    "libopkcomm.so",
    "libopkinfer.so",
    "libopkosd.so",
    "libopkperformance.so",
    "libopkprompt.so",
    "libopksink.so",
    "libopksrc.so",
    "libopktracker.so",
}
OP_MODULE_NAMES = {
    "opk-executorch-ops.so",
    "opk-onnx-ops.so",
    "opk-python-ops.so",
    "opk-std-ops.so",
}
OPTIONAL_OP_MODULE_NAMES = {"opk-gpu-ops.so", "opk-mlwl-ops.so", "opk-or-ops.so"}
PYTHON_RUNTIME_DISTRIBUTIONS = {"open-perception-kit"}
PYTHON_RUNTIME_ROOT = Path("share/opk/python")
PYTHON_RUNTIME_MANIFEST = "opk-runtime.json"
PYTHON_OPS_FILES = ("opk_python_ops.pyi", "opk_detection_filter.py")
PYTHON_RUNTIME_EXCLUDED_PARTS = {
    "__pycache__",
    "examples",
    "include",
    "src",
    "test",
    "tests",
}
PYTHON_RUNTIME_EXCLUDED_SUFFIXES = {".a", ".h", ".hh", ".hpp", ".pyc", ".pyo"}
RUNTIME_LIBRARY_NAME = "opk-runtime.so"
# Temporary EXPKITS-1084 quality gate for retired release payloads.
RETIRED_RELEASE_PATH_MARKERS = ("hailo",)
RETIRED_RELEASE_SUFFIXES = {".hef"}
SYSTEM_LIBRARY_PREFIXES = (
    "ld-linux-",
    "libblkid.so.",
    "libbrotlicommon.so.",
    "libbrotlidec.so.",
    "libbrotlienc.so.",
    "libc.so.",
    "libcap.so.",
    "libcrypto.so.",
    "libdl.so.",
    "libdw.so.",
    "libelf.so.",
    "libffi.so.",
    "libgcc_s.so.",
    "libgio-2.0.so.",
    "libglib-2.0.so.",
    "libgmodule-2.0.so.",
    "libgobject-2.0.so.",
    "libgst",
    "libjson-glib-1.0.so.",
    "libm.so.",
    "libmount.so.",
    "libnice.so.",
    "liborc-0.4.so.",
    "libpcre2-8.so.",
    "libpthread.so.",
    "libresolv.so.",
    "librt.so.",
    "libselinux.so.",
    "libsoup-3.0.so.",
    "libssl.so.",
    "libstdc++.so.",
    "libunwind.so.",
    "libusb-1.0.so.",
    "libvulkan.so.",
    "libz.so.",
    "libzstd.so.",
)
VERSION_PATTERN = re.compile(r"^\d+\.\d+\.\d+$", re.ASCII)
JSON_GLOB = "*.json"
REPO_ROOT = Path(__file__).resolve().parents[2]

GIT_COMMIT_PATTERN = re.compile(r"^[0-9a-f]{40}$", re.ASCII)
PERCEPTION_SDK_ARCHIVE_PATTERN = re.compile(
    r"^open-perception-kit-(\d+\.\d+\.\d+)\.zip$", re.ASCII
)


def fail(message: str) -> None:
    raise RuntimeError(message)


def load_json(path: Path) -> object:
    with path.open(encoding="utf-8") as stream:
        return json.load(stream)


def write_json(path: Path, value: object) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("w", encoding="utf-8") as stream:
        json.dump(value, stream, indent=2)
        stream.write("\n")


def check_safe_relative(value: str, field: str) -> Path:
    path = Path(value)
    if not value or path.is_absolute() or ".." in path.parts:
        fail(f"{field} must be a safe relative path: {value!r}")
    return path


def resolve_model_path(model_root: Path, value: object, field: str) -> Path:
    if not isinstance(value, str):
        fail(f"{field} must be a path")
    path = Path(value)
    if path.is_absolute():
        try:
            path = path.relative_to(Path("/work/config/models") / model_root.name)
        except ValueError:
            fail(f"{field} is outside its model directory: {value!r}")
    path = check_safe_relative(str(path), field)
    resolved = (model_root / path).resolve()
    try:
        resolved.relative_to(model_root.resolve())
    except ValueError:
        fail(f"{field} resolves outside its model directory: {value!r}")
    return resolved


def find_primary_descriptor(model_root: Path, model_id: str) -> Path:
    opchain_path = model_root / "opchain.json"
    if not opchain_path.is_file():
        fail(f"{model_id}: opchain.json does not exist")
    opchain = load_json(opchain_path)
    if not isinstance(opchain, dict) or not isinstance(opchain.get("ops"), list):
        fail(f"{model_id}: invalid model opchain")

    expected_backend = RELEASE_MODELS[model_id][0]
    inference_ops = []
    for op in opchain["ops"]:
        if not isinstance(op, dict):
            fail(f"{model_id}: invalid op entry")
        if op.get("id") == expected_backend:
            inference_ops.append(op)
    if len(inference_ops) != 1:
        fail(
            f"{model_id}: model opchain must contain exactly one {expected_backend} op"
        )
    attributes = inference_ops[0].get("attributes")
    if not isinstance(attributes, dict) or "modelDescriptor" not in attributes:
        fail(f"{model_id}: inference op has no modelDescriptor")
    return resolve_model_path(
        model_root, attributes["modelDescriptor"], f"{model_id}.modelDescriptor"
    )


def collect_model_files(
    model_root: Path, model_id: str, primary_descriptor: Path
) -> list[Path]:
    config_paths = sorted(model_root.rglob(JSON_GLOB))
    model_suffix = RELEASE_MODELS[model_id][1]
    for config_path in config_paths:
        config = load_json(config_path)
        if not isinstance(config, dict):
            fail(f"{model_id}: invalid model config: {config_path.name}")
        if "modelFile" not in config:
            if config_path == primary_descriptor:
                fail(f"{model_id}: modelDescriptor is not a model config")
            continue
        model_path = resolve_model_path(
            model_root, config["modelFile"], f"{model_id}.{config_path.name}.modelFile"
        )
        if model_path.suffix != model_suffix:
            fail(f"{model_id}: unsupported model file: {model_path.name}")
    if primary_descriptor not in config_paths:
        fail(f"{model_id}: modelDescriptor is not a model config")
    return config_paths


def discover_models(repo_root: Path) -> dict[str, dict[str, object]]:
    models_root = repo_root / "config/models"
    if not models_root.is_dir():
        fail(f"Model directory does not exist: {models_root}")
    models: dict[str, dict[str, object]] = {}
    for model_id in sorted(RELEASE_MODEL_NAMES):
        model_root = models_root / model_id
        if not model_root.is_dir():
            fail(f"Release model directory does not exist: {model_root}")
        config_paths = collect_model_files(
            model_root, model_id, find_primary_descriptor(model_root, model_id)
        )
        models[model_id] = {
            "config_paths": config_paths,
            "root": model_root,
        }
    return models


def rewrite_model_opchain(opchain: object, model_id: str, source_root: Path) -> object:
    if not isinstance(opchain, dict) or not isinstance(opchain.get("ops"), list):
        fail(f"{model_id}: invalid model opchain")
    for op in opchain["ops"]:
        if not isinstance(op, dict):
            fail(f"{model_id}: invalid op entry")
        attributes = op.get("attributes")
        if isinstance(attributes, dict) and "modelDescriptor" in attributes:
            descriptor_path = resolve_model_path(
                source_root,
                attributes["modelDescriptor"],
                f"{model_id}.modelDescriptor",
            )
            attributes["modelDescriptor"] = str(descriptor_path.relative_to(source_root))
    return opchain


def resolve_shared_model_descriptor(
    value: object, source_path: Path, models_root: Path
) -> tuple[str, str] | None:
    if not isinstance(value, str):
        return None
    descriptor_path = Path(value)
    if descriptor_path.is_absolute():
        try:
            descriptor_path = models_root / descriptor_path.relative_to(
                "/work/config/models"
            )
        except ValueError:
            return None
    else:
        descriptor_path = source_path.parent / descriptor_path
    try:
        model_id, descriptor_name = descriptor_path.resolve().relative_to(
            models_root.resolve()
        ).parts
    except ValueError:
        return None
    return model_id, descriptor_name


def rewrite_shared_opchain(
    opchain: object,
    source_path: Path,
    destination_path: Path,
    models_root: Path,
    selected: dict[str, dict[str, object]],
    stage_root: Path,
) -> object | None:
    if not isinstance(opchain, dict) or not isinstance(opchain.get("ops"), list):
        return None
    for op in opchain["ops"]:
        if not isinstance(op, dict):
            return None
        attributes = op.get("attributes")
        if not isinstance(attributes, dict) or "modelDescriptor" not in attributes:
            continue
        resolved = resolve_shared_model_descriptor(
            attributes["modelDescriptor"], source_path, models_root
        )
        if resolved is None:
            return None
        model_id, descriptor_name = resolved
        descriptor_path = models_root / model_id / descriptor_name
        if (
            model_id not in selected
            or descriptor_path not in selected[model_id]["config_paths"]
        ):
            return None
        target_descriptor = stage_root / "share/opk/models" / model_id / descriptor_name
        attributes["modelDescriptor"] = os.path.relpath(
            target_descriptor, destination_path.parent
        )
    return opchain


def stage_models(args: argparse.Namespace) -> None:
    repo_root = Path(args.repo_root).resolve()
    stage_root = Path(args.stage_root).resolve()
    selected = discover_models(repo_root)

    for model_id, entry in selected.items():
        source_root = entry["root"]
        model_root = stage_root / "share/opk/models" / model_id
        model_root.mkdir(parents=True, exist_ok=False)
        for source_path in entry["config_paths"]:
            destination_path = model_root / source_path.relative_to(source_root)
            config = load_json(source_path)
            if source_path.name == "opchain.json":
                config = rewrite_model_opchain(config, model_id, source_root)
            elif "modelFile" in config:
                source_model = resolve_model_path(
                    source_root,
                    config["modelFile"],
                    f"{model_id}.{source_path.name}.modelFile",
                )
                config["modelFile"] = os.path.relpath(
                    model_root / source_model.relative_to(source_root),
                    destination_path.parent,
                )
            write_json(destination_path, config)

    source_root = repo_root / "config/opchains"
    target_root = stage_root / "share/opk/opchains"
    for source_path in source_root.rglob(JSON_GLOB):
        destination_path = target_root / source_path.relative_to(source_root)
        rewritten = rewrite_shared_opchain(
            load_json(source_path),
            source_path,
            destination_path,
            repo_root / "config/models",
            selected,
            stage_root,
        )
        if rewritten is not None:
            write_json(destination_path, rewritten)

    source_root = repo_root / "config/schemas"
    validate_schema_tree(source_root)
    shutil.copytree(source_root, stage_root / "share/opk/schemas/json")

    for json_path in (stage_root / "share/opk").rglob(JSON_GLOB):
        content = json_path.read_text(encoding="utf-8")
        if "/work/" in content:
            fail(f"Build-machine path remains in {json_path}")


def canonical_distribution_name(name: str) -> str:
    return re.sub(r"[-_.]+", "-", name).lower()


def stage_python_distribution(
    distribution: importlib.metadata.Distribution,
    target_root: Path,
) -> int:
    source_root = Path(distribution.locate_file("")).resolve()
    copied = 0
    for entry in distribution.files or ():
        source = Path(distribution.locate_file(entry)).resolve()
        try:
            relative = source.relative_to(source_root)
        except ValueError:
            continue
        if (
            PYTHON_RUNTIME_EXCLUDED_PARTS & set(relative.parts)
            or source.suffix.lower() in PYTHON_RUNTIME_EXCLUDED_SUFFIXES
            or source.name in {"RECORD", "direct_url.json"}
            or not source.is_file()
        ):
            continue
        destination = target_root / relative
        destination.parent.mkdir(parents=True, exist_ok=True)
        if destination.exists():
            if not filecmp.cmp(source, destination, shallow=False):
                fail(f"Python runtime distribution collision: {relative}")
            continue
        shutil.copy2(source, destination)
        copied += 1
    return copied


def clear_python_runtime(target_root: Path) -> None:
    for path in target_root.iterdir():
        if path.name in PYTHON_OPS_FILES:
            continue
        if path.is_dir() and not path.is_symlink():
            shutil.rmtree(path)
        else:
            path.unlink()


def installed_python_runtime_distribution(
    requested_name: str,
) -> tuple[str, importlib.metadata.Distribution]:
    try:
        distribution = importlib.metadata.distribution(requested_name)
    except importlib.metadata.PackageNotFoundError:
        fail(f"Python runtime distribution is not installed: {requested_name}")
    distribution_name = distribution.metadata["Name"]
    if not distribution_name:
        fail(f"Python runtime distribution has no name: {requested_name}")
    name = canonical_distribution_name(distribution_name)
    if name != requested_name:
        fail(f"Unexpected Python runtime distribution: {name}")
    return name, distribution


def stage_python_runtime(args: argparse.Namespace) -> None:
    target_root = Path(args.stage_root).resolve() / PYTHON_RUNTIME_ROOT
    target_root.mkdir(parents=True, exist_ok=True)
    clear_python_runtime(target_root)
    requested_distributions = set(
        getattr(args, "distribution", None) or PYTHON_RUNTIME_DISTRIBUTIONS
    )
    versions: dict[str, str] = {}
    for requested_name in sorted(requested_distributions):
        name, distribution = installed_python_runtime_distribution(requested_name)
        if stage_python_distribution(distribution, target_root) == 0:
            fail(f"Python runtime distribution has no package files: {name}")
        versions[name] = distribution.version
    (target_root / PYTHON_RUNTIME_MANIFEST).write_text(
        json.dumps({"distributions": versions}, indent=2, sort_keys=True) + "\n",
        encoding="utf-8",
    )


def json_mapping(path: Path) -> dict[str, object]:
    value = load_json(path)
    if not isinstance(value, dict):
        fail(f"Expected a JSON object in {path}")
    return value


def payload_files(root: Path) -> set[Path]:
    if root.is_symlink() or (root.exists() and not root.is_dir()):
        fail(f"Release payload directory is invalid: {root}")
    if not root.exists():
        return set()
    files: set[Path] = set()
    for path in root.rglob("*"):
        if path.is_symlink() or (not path.is_file() and not path.is_dir()):
            fail(f"Release payload contains a non-regular entry: {path}")
        if path.is_file():
            files.add(path.relative_to(root))
    return files


def validate_schema_tree(root: Path) -> set[Path]:
    # Keep non-schema commands usable with the standard library alone.
    from jsonschema import Draft202012Validator
    from jsonschema.exceptions import SchemaError
    from referencing import Registry
    from referencing.exceptions import Unresolvable
    from referencing.jsonschema import DRAFT202012
    from urllib.parse import urljoin

    files = payload_files(root)
    if not files:
        fail(f"Descriptor schema directory is missing or empty: {root}")
    resources = {}
    for relative in sorted(files):
        path = root / relative
        if path.suffix != ".json":
            fail(f"Descriptor schema is not JSON: {path}")
        document = load_json(path)
        try:
            Draft202012Validator.check_schema(document)
        except SchemaError as error:
            fail(f"Invalid descriptor schema {path}: {error.message}")
        resources[path.resolve().as_uri()] = DRAFT202012.create_resource(document)

    # Claim retrieval URIs as well as canonical IDs before the registry can
    # overwrite either. Only schema-valued children establish resource scopes.
    owners = {uri: (resource.contents, uri) for uri, resource in resources.items()}
    for uri, resource in resources.items():
        pending = [(resource, uri)]
        index = 0
        while pending:
            current, base = pending.pop()
            origin = f"{uri} (subschema {index})"
            index += 1
            if current.id() is not None:
                base = urljoin(base, current.id()).rstrip("#")
                previous = owners.get(base)
                if previous is not None and previous[0] is not current.contents:
                    fail(f"Duplicate schema resource {base!r}: {previous[1]} and {origin}")
                owners[base] = (current.contents, origin)
            pending.extend((child, base) for child in current.subresources())

    # The registry has no retrieval callback: references must resolve entirely
    # within the packaged resources, never from the network or other local files.
    registry = Registry().with_resources(resources.items()).crawl()
    for uri, resource in resources.items():
        pending = [(resource, registry.resolver(uri))]
        while pending:
            current, resolver = pending.pop()
            resolver = resolver.in_subresource(current)
            if isinstance(current.contents, dict):
                for keyword in ("$ref", "$dynamicRef"):
                    if keyword not in current.contents:
                        continue
                    ref = current.contents[keyword]
                    try:
                        target = resolver.lookup(ref).contents
                    except Unresolvable as error:
                        fail(f"Unresolved {keyword} {ref!r} in {uri}: {error}")
                    if not isinstance(target, (dict, bool)):
                        fail(f"Reference {ref!r} in {uri} does not target a schema")
            # Follow schema-valued keywords only, not instance data in examples
            # or defaults. Do not expand references, so valid cycles terminate.
            pending.extend((child, resolver) for child in current.subresources())
    return files


def copy_legal_files(source: Path, destination: Path, required: tuple[str, ...] = ()) -> None:
    files = {path for path in source.rglob("*")
             if path.is_file() and path.name.lower().startswith(LEGAL_PREFIXES)}
    files.update(source / check_safe_relative(relative, "licence notice") for relative in required)
    if not files:
        fail(f"Required licence evidence is missing: {source}")
    for path in sorted(files):
        if not path.resolve().is_relative_to(source.resolve()) or not path.is_file() or not path.stat().st_size:
            fail(f"Invalid, missing or empty licence evidence: {path}")
        relative = path.relative_to(source)
        target = destination / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(path, target)


def has_op_module(stage_root: Path, backend: str) -> bool:
    return any(
        (stage_root / relative / f"opk-{backend}-ops.so").is_file()
        for relative in (
            "lib/opk",
            "development/build/meson-out",
        )
    )


def stage_legal(args: argparse.Namespace) -> None:
    repo_root = Path(args.repo_root).resolve()
    deps_root = Path(args.deps_root).resolve()
    stage_root = Path(args.stage_root).resolve()
    legal_root = stage_root / "share/opk/licenses"
    legal_root.mkdir(parents=True, exist_ok=False)
    document = repo_root / "docs/third-party-licenses.md"

    def collect(name: str, source: Path) -> None:
        required = tuple(relative for component, relative in SOURCE_LEGAL_NOTICES if component == name)
        copy_legal_files(source, legal_root / name, required)

    for name in ("LICENSE", "NOTICE"):
        shutil.copyfile(repo_root / name, legal_root / name)
    shutil.copyfile(document, legal_root / document.name)
    shutil.copyfile(repo_root / "docs/public/licensing.md", legal_root / "README.md")
    subprojects = repo_root / "development/subprojects"
    if {path.stem for path in subprojects.glob("*.wrap")} != MESON_COMPONENTS:
        fail("Meson dependencies changed; update the third-party report and required notices before releasing")
    for name in sorted(MESON_COMPONENTS):
        wrap = configparser.ConfigParser(interpolation=None)
        wrap.read(subprojects / f"{name}.wrap")
        directory = check_safe_relative(wrap["wrap-file"]["directory"], "wrap directory")
        collect(name, subprojects / directory)

    collect("onnxruntime", Path(args.onnx_license_dir or deps_root / "onnxruntime/share/doc/onnxruntime"))
    vendor = repo_root / "development/web/content/vendor"
    collect("flatbuffers", vendor / "flatbuffers")
    collect("lucide", vendor / "lucide")
    copy_legal_files(vendor / "wafer", legal_root / "wafer", ("LICENSES/Lato.txt", "LICENSES/Cousine.txt"))

    executorch = Path(args.executorch_license_dir or deps_root / "executorch-legal-documentation")
    if args.executorch_license_dir or executorch.is_dir():
        collect("executorch", executorch)
    if has_op_module(stage_root, "mlwl"):
        copy_legal_files(deps_root / "mlwl/share/doc/mlwl", legal_root / "mlwl", MLWL_LEGAL_NOTICES)
    needs_numpy_headers = has_op_module(stage_root, "python") and not args.include_python
    if needs_numpy_headers or args.include_python:
        for name in ("numpy", "flatbuffers"):
            if name == "flatbuffers" and not args.include_python:
                continue
            distribution = importlib.metadata.distribution(name)
            metadata_files = [entry for entry in distribution.files or ()
                              if ".dist-info/" in str(entry) and entry.name == "METADATA"]
            if len(metadata_files) != 1:
                fail(f"Cannot locate installed {name} distribution metadata")
            source = Path(distribution.locate_file(metadata_files[0])).parent
            if name == "flatbuffers" and not (source / "LICENSE").exists():
                # Some wheels omit LICENSE. Use the verified source for the installed version.
                version = check_safe_relative(distribution.version, "FlatBuffers version")
                source = deps_root / "flatbuffers" / version
            collect(f"python-{name}" if args.include_python else "numpy-headers", source)

    validate_legal_documentation(stage_root, require_backends=False, require_python=args.include_python)


def validate_legal_documentation(
    package_root: Path, *, require_backends: bool = True, require_python: bool = False
) -> None:
    legal_root = package_root / "share/opk/licenses"
    files = payload_files(legal_root)
    required = set(OPK_LEGAL_NOTICES) | set(CORE_LEGAL_NOTICES)
    required.update(f"{name}/{relative}" for name, relative in SOURCE_LEGAL_NOTICES)
    if require_python:
        required.update(("python-numpy/licenses/LICENSE.txt", "python-flatbuffers/LICENSE"))
    if has_op_module(package_root, "python") and not require_python:
        required.add("numpy-headers/licenses/LICENSE.txt")
    if has_op_module(package_root, "mlwl") or (legal_root / "mlwl").exists():
        required.update(f"mlwl/{relative}" for relative in MLWL_LEGAL_NOTICES)
    missing = required - {path.as_posix() for path in files}
    if missing:
        fail(f"Packaged licence evidence is missing: {sorted(missing)}")
    if require_backends or (legal_root / "executorch").exists():
        if not any(path.parts[0] == "executorch" and not path.name.lower().startswith("git_commit_id")
                   and path.name.lower().startswith(LEGAL_PREFIXES)
                   for path in files):
            fail("Packaged licence evidence is missing: executorch")
    for relative in files:
        if not (legal_root / relative).stat().st_size:
            fail(f"Packaged licence evidence is empty: {relative}")


def validate_release_payload(package_root: Path, repo_root: Path | None) -> None:
    for path in (package_root / "share/opk/models").rglob("*"):
        if path.is_symlink() or (path.is_file() and path.suffix != ".json"):
            fail(f"Packaged model payload must contain only configuration files: {path}")
    packaged_schema_root = package_root / "share/opk/schemas/json"
    schemas = validate_schema_tree(packaged_schema_root)
    required = {Path("v1/pipeline.schema.json"), Path("v2/model.schema.json"), Path("v3/opchain.schema.json")}
    missing = required - schemas
    if missing:
        fail(f"Required descriptor schemas are missing: {sorted(str(path) for path in missing)}")
    if repo_root is None:
        return

    with tempfile.TemporaryDirectory() as temporary:
        expected_root = Path(temporary) / "expected"
        stage_models(
            argparse.Namespace(
                repo_root=str(repo_root),
                stage_root=str(expected_root),
            )
        )
        for payload in ("models", "opchains", "schemas/json"):
            expected = expected_root / "share/opk" / payload
            packaged = package_root / "share/opk" / payload
            expected_files = payload_files(expected)
            packaged_files = payload_files(packaged)
            if packaged_files != expected_files:
                fail(f"Packaged {payload} payload does not match the selected source")
            for relative in expected_files:
                packaged_path = packaged / relative
                if packaged_path.suffix == ".json" and "/work/" in packaged_path.read_text(
                    encoding="utf-8"
                ):
                    fail(f"Build-machine path remains in {packaged_path}")
                if not filecmp.cmp(expected / relative, packaged_path, shallow=False):
                    fail(f"Packaged payload differs from the selected source: {packaged_path}")


def perception_sdk_archive(perception_sdk_root: Path) -> Path:
    if perception_sdk_root.is_symlink() or not perception_sdk_root.is_dir():
        fail(f"open-perception-kit directory is missing or invalid: {perception_sdk_root}")
    entries = list(perception_sdk_root.iterdir())
    if any(path.is_symlink() or not path.is_file() for path in entries):
        fail("open-perception-kit directory must contain only regular files")

    archives = [
        path
        for path in entries
        if PERCEPTION_SDK_ARCHIVE_PATTERN.fullmatch(path.name)
    ]
    if len(archives) != 1:
        fail("open-perception-kit directory must contain exactly one versioned ZIP")
    archive = archives[0]
    expected_names = {
        archive.name,
        f"{archive.name}.sha256",
        f"{archive.name}.provenance.json",
    }
    if {path.name for path in entries} != expected_names:
        fail("open-perception-kit directory must contain exactly the matching triplet")
    return archive


def validate_perception_sdk(
    perception_sdk_root: Path,
    expected_commit: str,
    repo_root: Path | None = None,
) -> None:
    archive = perception_sdk_archive(perception_sdk_root)
    version = archive.name.removeprefix("open-perception-kit-").removesuffix(".zip")

    verification_root = repo_root or REPO_ROOT
    if repo_root is not None and read_sdk_config(repo_root).version != version:
        fail("open-perception-kit version does not match the selected source")
    subprocess.run(
        [
            str(verification_root / "scripts/perception-sdk.sh"),
            "verify",
            str(archive),
            "--require-sidecars",
        ],
        check=True,
        cwd=verification_root,
    )

    provenance = load_json(perception_sdk_root / f"{archive.name}.provenance.json")
    if not isinstance(provenance, dict) or provenance.get("dirty") is not False:
        fail("open-perception-kit provenance must record dirty=false")
    commit = provenance.get("repository_commit")
    if not isinstance(commit, str) or not GIT_COMMIT_PATTERN.fullmatch(commit):
        fail("open-perception-kit provenance commit is invalid")
    if not GIT_COMMIT_PATTERN.fullmatch(expected_commit):
        fail("Expected open-perception-kit commit is invalid")
    if commit != expected_commit:
        fail("open-perception-kit provenance commit does not match the selected source")


def read_elf(path: Path, *arguments: str) -> str:
    completed = subprocess.run(
        ["readelf", *arguments, str(path)],
        check=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    return completed.stdout


def is_elf(path: Path) -> bool:
    if not path.is_file() or path.is_symlink():
        return False
    with path.open("rb") as stream:
        return stream.read(4) == b"\x7fELF"


def dynamic_values(path: Path, tag: str) -> list[str]:
    pattern = re.compile(rf"\({re.escape(tag)}\).*\[([^\]]+)\]")
    return [
        match.group(1)
        for line in read_elf(path, "-dW").splitlines()
        if (match := pattern.search(line))
    ]


def validate_release_tree(package_root: Path) -> None:
    forbidden_parts = {
        "examples",
        "tests",
        "pipelines",
        "src",
        "include",
    }
    legal_root = package_root / "share/opk/licenses"
    for path in package_root.rglob("*"):
        relative = path.relative_to(package_root)
        if path.name.casefold().endswith((".onnx", ".onnx.part", ".pte", ".pte.part", ".bin", ".bin.part", ".vgf", ".vgf.part")):
            fail(f"Forbidden model binary in release: {relative}")
        if path.is_file() and path.name.startswith(("libgfortran", "libquadmath")) and ".so" in path.name:
            fail(f"GNU runtime library needs separate source review before release: {relative}")
        if path.suffix.casefold() == ".whl":
            fail(f"Python wheel is forbidden in release archive: {relative}")
        if legal_root in path.parents:
            continue
        if (
            PYTHON_RUNTIME_ROOT in relative.parents and (
                relative.parent != PYTHON_RUNTIME_ROOT
                or path.name not in (*PYTHON_OPS_FILES, "pyproject.toml", "requirements.txt")
            )
        ):
            fail(f"Redistributed Python package in release: {relative}")
        if forbidden_parts & set(relative.parts):
            fail(f"Forbidden release path: {relative}")
        if path.suffix.casefold() in RETIRED_RELEASE_SUFFIXES or any(
            marker in part.casefold()
            for marker in RETIRED_RELEASE_PATH_MARKERS
            for part in relative.parts
        ):
            fail(f"Forbidden retired release path: {relative}")
        if path.name == "opk-menu" or path.name.startswith("libfmt.so"):
            fail(f"Forbidden release file: {relative}")
        if path.is_file() and path.suffix.lower() in {".a", ".h", ".hh", ".hpp"}:
            fail(f"Forbidden SDK file: {relative}")


def validate_runtime_files(package_root: Path) -> Path:
    plugin_root = package_root / "lib/gstreamer-1.0"
    if not plugin_root.is_dir():
        fail("Plugin directory is missing")
    plugins = list(plugin_root.iterdir())
    plugin_names = {path.name for path in plugins}
    if plugin_names != PLUGIN_NAMES:
        fail(f"Packaged plugins must be exactly {sorted(PLUGIN_NAMES)}; found {sorted(plugin_names)}")
    if any(not is_elf(path) for path in plugins):
        fail("GStreamer plugins must be regular ELF files")

    validate_release_tree(package_root)
    model_root = package_root / "share/opk/models"
    if not model_root.is_dir() or model_root.is_symlink():
        fail("Packaged model directory is missing or invalid")
    model_entries = list(model_root.iterdir())
    if any(not path.is_dir() or path.is_symlink() for path in model_entries):
        fail("Packaged models must be directories")
    model_names = {path.name for path in model_entries}
    if model_names != RELEASE_MODEL_NAMES:
        fail(f"Packaged models must be exactly {sorted(RELEASE_MODEL_NAMES)}")

    private_root = package_root / "lib/opk"
    op_modules = list(private_root.glob("opk-*-ops.so"))
    module_names = {path.name for path in op_modules}
    if (not OP_MODULE_NAMES <= module_names
            or module_names - OP_MODULE_NAMES - OPTIONAL_OP_MODULE_NAMES):
        fail(f"OPK op modules must include {sorted(OP_MODULE_NAMES)}; "
             f"optional modules: {sorted(OPTIONAL_OP_MODULE_NAMES)}")
    if any(not is_elf(path) for path in op_modules):
        fail("OPK op modules must be regular ELF files")

    runtime_library = private_root / RUNTIME_LIBRARY_NAME
    if not is_elf(runtime_library) or any(
        private_root.glob(f"{RUNTIME_LIBRARY_NAME}.*")
    ):
        fail("Packaged OPK runtime library is missing or invalid")

    for library_name in ("libopk-common.so", "libopk-onnx.so"):
        library = private_root / library_name
        if not is_elf(library) or any(private_root.glob(f"{library_name}.*")):
            fail(f"Packaged OPK library {library_name} is missing or invalid")
    for name in PYTHON_OPS_FILES:
        module = package_root / "share/opk/python" / name
        if not module.is_file() or module.is_symlink():
            fail(f"Packaged Python Ops file is missing or invalid: {name}")
    return private_root


def onnxruntime_archive_source(descriptor: Path, architecture: str) -> dict[str, str]:
    config = json_mapping(descriptor)
    version = config["onnxruntime"]
    archive_arch = {"x86_64": "x64", "aarch64": "aarch64"}[architecture]
    source = os.environ.get("OPK_ONNXRUNTIME_SOURCE") or "github"
    archive = f"onnxruntime-linux-{archive_arch}-{version}.tgz"
    url = f"https://github.com/microsoft/onnxruntime/releases/download/v{version}/{archive}"
    if source == "nuget":
        archive = f"microsoft.ml.onnxruntime.{version}.nupkg"
        url = f"https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime/{version}/{archive}"
        archive_arch = "nuget"
    elif source != "github":
        fail(f"Unsupported ONNX Runtime source: {source}")
    return {
        "archive_url": url,
        "archive_sha256": config[f"onnxruntime-sha256-{archive_arch}"],
        "library": f"libonnxruntime.so.{version}",
    }


def validate_onnxruntime_provenance(
    package_root: Path, repo_root: Path | None, architecture: str
) -> None:
    private_root = package_root / "lib/opk"
    library = onnxruntime_library(private_root)
    receipt_path = library.with_name(f"{library.name}.provenance.json")
    if not receipt_path.is_file() or receipt_path.is_symlink():
        fail("Packaged ONNX Runtime provenance receipt is missing or invalid")
    receipt = json_mapping(receipt_path)
    if receipt.get("library") != library.name or receipt.get("library_sha256") != hashlib.sha256(library.read_bytes()).hexdigest():
        fail("Packaged ONNX Runtime library SHA-256 mismatch")
    if repo_root is not None:
        expected = onnxruntime_archive_source(repo_root / "requirements/build.json", architecture)
        if {key: receipt.get(key) for key in expected} != expected:
            fail("Packaged ONNX Runtime source does not match the selected source")
    else:
        if not isinstance(receipt.get("archive_url"), str) or not receipt["archive_url"].startswith("https://"):
            fail("Packaged ONNX Runtime archive URL is invalid")
        if not isinstance(receipt.get("archive_sha256"), str) or not re.fullmatch(r"[0-9a-f]{64}", receipt["archive_sha256"]):
            fail("Packaged ONNX Runtime archive SHA-256 is invalid")
    legal_root = package_root / "share/opk/licenses/onnxruntime"
    for filename in ("LICENSE", "ThirdPartyNotices.txt"):
        path = legal_root / filename
        if not path.is_file() or path.is_symlink() or not path.stat().st_size:
            fail(f"Packaged ONNX Runtime legal file is missing or invalid: {filename}")


def onnxruntime_library(private_root: Path) -> Path:
    regular_onnx = [
        path
        for path in private_root.glob("libonnxruntime.so.*")
        if path.is_file() and not path.is_symlink()
        and not path.name.endswith(".provenance.json")
    ]
    if len(regular_onnx) != 1 or not re.fullmatch(r"libonnxruntime\.so\.[0-9]+\.[0-9]+\.[0-9]+", regular_onnx[0].name):
        fail("Package must contain exactly one versioned ONNX Runtime library")
    return regular_onnx[0]


def validate_onnx_runtime(private_root: Path) -> None:
    library = onnxruntime_library(private_root)
    soname_link = private_root / "libonnxruntime.so.1"
    if not soname_link.is_symlink() or os.readlink(soname_link) != library.name:
        fail("ONNX Runtime SONAME link is missing or incorrect")
    if dynamic_values(library, "SONAME") != ["libonnxruntime.so.1"]:
        fail("Pinned ONNX Runtime has an unexpected SONAME")


def validate_mlwl_runtime(private_root: Path, repo_root: Path | None) -> None:
    library = private_root / MLWL_RUNTIME_LIBRARY
    receipt_path = library.with_suffix(".so.provenance.json")
    if not (private_root / "opk-mlwl-ops.so").is_file():
        if library.exists() or receipt_path.exists():
            fail("MLWL runtime was packaged without its OPK module")
        return
    if not is_elf(library) or dynamic_values(library, "SONAME") != [MLWL_RUNTIME_LIBRARY]:
        fail("Packaged MLWL runtime is missing or invalid")
    if not receipt_path.is_file() or receipt_path.is_symlink():
        fail("Packaged MLWL provenance receipt is missing or invalid")
    receipt = json_mapping(receipt_path)
    if receipt.get("library_sha256") != hashlib.sha256(library.read_bytes()).hexdigest():
        fail("Packaged MLWL library SHA-256 mismatch")
    if repo_root is not None:
        locked = json_mapping(repo_root / "requirements/mlwl.json")
        if receipt.get("sources") != locked:
            fail("Packaged MLWL source does not match the selected source")
        patches = {
            path.name: hashlib.sha256(path.read_bytes()).hexdigest()
            for path in (repo_root / "requirements/patches/mlwl").glob("*.patch")
        }
        if receipt.get("patches") != patches:
            fail("Packaged MLWL patches do not match the selected source")


def validate_python_operation_runtime(private_root: Path, runtime: dict | None = None) -> str:
    libraries = [
        name for name in dynamic_values(private_root / "opk-python-ops.so", "NEEDED")
        if name.startswith("libpython")
    ]
    if len(libraries) != 1 or not re.fullmatch(r"libpython[0-9]+\.[0-9]+\.so\.1\.0", libraries[0]):
        fail(f"Python operation requires one versioned libpython SONAME, found {libraries}")
    soname = libraries[0]
    if runtime is not None:
        expected_minor = runtime["python"]["version"]
        if not isinstance(expected_minor, str) or not re.fullmatch(r"[0-9]+\.[0-9]+", expected_minor):
            fail("development/ops-python/runtime.json requires a major.minor string for python.version")
        if soname != f"libpython{expected_minor}.so.1.0":
            fail(f"Python operation requires {soname}, but the selected Python is {expected_minor}")
    return soname


def validate_elf_dependency(
    path: Path,
    library: str,
    packaged_library_paths: dict[str, list[Path]],
    internal_search_directories: set[Path],
    python_soname: str | None,
) -> None:
    if library == "libfmt.so" or library.startswith("libfmt.so."):
        fail(f"{path} has forbidden dependency {library}")
    if library != python_soname and library not in packaged_library_paths and not library.startswith(
        SYSTEM_LIBRARY_PREFIXES
    ):
        fail(f"{path} has unresolved or unclassified dependency {library}")
    if library in packaged_library_paths and not any(
        (directory / library).is_file() for directory in internal_search_directories
    ):
        fail(f"{path} cannot resolve packaged dependency {library} through its RUNPATH")


def validate_elf(
    path: Path,
    package_root: Path,
    expected_machine: str,
    packaged_library_paths: dict[str, list[Path]],
    python_soname: str | None = None,
) -> None:
    header = read_elf(path, "-hW")
    machine = next(
        (
            line.partition(":")[2].strip()
            for line in header.splitlines()
            if line.strip().startswith("Machine:")
        ),
        "",
    )
    if machine != expected_machine:
        fail(f"Wrong ELF architecture: {path}")
    runpaths = dynamic_values(path, "RUNPATH")
    search_paths = runpaths + dynamic_values(path, "RPATH")
    internal_search_directories = {
        (path.parent / entry.replace("$ORIGIN", str(path.parent))).resolve()
        for search_path in search_paths
        for entry in search_path.split(":")
        if entry
    }
    for library in dynamic_values(path, "NEEDED"):
        validate_elf_dependency(
            path, library, packaged_library_paths, internal_search_directories, python_soname
        )

    relative = path.relative_to(package_root)
    if relative.parts[:2] == ("lib", "gstreamer-1.0"):
        expected_runpath = "$ORIGIN/../opk"
    elif relative.parts[:2] == ("lib", "opk") and len(relative.parts) == 3 and path.name != MLWL_RUNTIME_LIBRARY:
        expected_runpath = "$ORIGIN"
    else:
        expected_runpath = ""
    if expected_runpath and expected_runpath not in runpaths:
        fail(f"{path} has RUNPATH {runpaths}, expected {expected_runpath}")


def validate_package(args: argparse.Namespace) -> None:
    package_root = Path(args.package_root).resolve()
    architecture = args.architecture
    repo_root_value = getattr(args, "repo_root", None)
    repo_root = Path(repo_root_value).resolve() if repo_root_value else None
    private_root = validate_runtime_files(package_root)
    validate_legal_documentation(package_root)
    validate_release_payload(package_root, repo_root)
    validate_perception_sdk(
        package_root / "share/opk/open-perception-kit",
        args.expected_commit,
        repo_root,
    )
    validate_onnx_runtime(private_root)
    validate_onnxruntime_provenance(package_root, repo_root, architecture)
    validate_mlwl_runtime(private_root, repo_root)
    runtime = json_mapping(repo_root / "development/ops-python/runtime.json") if repo_root is not None else None
    python_soname = validate_python_operation_runtime(private_root, runtime)

    elf_paths = [path for path in package_root.rglob("*") if is_elf(path)]
    if not elf_paths:
        fail("Package contains no ELF objects")
    packaged_library_paths: dict[str, list[Path]] = {}
    for packaged_path in package_root.rglob("*"):
        if packaged_path.is_file():
            packaged_library_paths.setdefault(packaged_path.name, []).append(packaged_path)
    expected_machine = (
        "Advanced Micro Devices X86-64" if architecture == "x86_64" else "AArch64"
    )
    for path in elf_paths:
        validate_elf(path, package_root, expected_machine, packaged_library_paths, python_soname)


def read_version(repo_root: Path) -> str:
    content = (repo_root / "development/meson.build").read_text(encoding="utf-8")
    match = re.search(r"project\([^)]*version:\s*'([^']+)'", content, re.DOTALL)
    if not match or not VERSION_PATTERN.fullmatch(match.group(1)):
        fail("development/meson.build must contain a stable MAJOR.MINOR.PATCH version")
    return match.group(1)


def read_sdk_config(repo_root: Path):
    # Runtime images also use this script without the SDK tooling for legal checks.
    sys.path.insert(0, str(REPO_ROOT / "tools/perception"))
    from sdk_config import load_sdk_config

    return load_sdk_config(repo_root / "tools/perception/sdk.json", repo_root=repo_root)


def read_package_versions(repo_root: Path) -> tuple[str, str]:
    config = read_sdk_config(repo_root)
    if config.package_prerelease:
        fail("Release SDK packages must not be prereleases")
    paths = {
        "Python": repo_root / "generated/open_perception_kit/python/pyproject.toml",
        "Cargo": repo_root / "generated/open_perception_kit/rust/Cargo.toml",
    }
    versions: dict[str, str] = {}
    for language, path in paths.items():
        match = re.search(
            r'^version\s*=\s*"([^"]+)"',
            path.read_text(encoding="utf-8"),
            re.MULTILINE,
        )
        if match is None:
            fail(f"Generated Perception {language} package version is missing")
        versions[language] = match.group(1)
    result = (versions["Python"], versions["Cargo"])
    if result != (config.python_package_version, config.cargo_package_version):
        fail("Generated Perception package versions do not match the SDK version")
    return result


def changelog_section(repo_root: Path, version: str) -> str:
    content = (repo_root / "CHANGELOG.md").read_text(encoding="utf-8")
    match = re.search(
        rf"^## \[{re.escape(version)}\][^\n]*\n(?P<body>.*?)(?=^## \[|\Z)",
        content,
        re.MULTILINE | re.DOTALL,
    )
    if not match or not match.group("body").strip():
        fail(f"CHANGELOG.md has no non-empty {version} section")
    return match.group(0).strip()


def write_github_output(values: dict[str, str]) -> None:
    output_path = os.environ.get("GITHUB_OUTPUT")
    if not output_path:
        for key, value in values.items():
            print(f"{key}={value}")
        return
    with Path(output_path).open("a", encoding="utf-8") as stream:
        for key, value in values.items():
            stream.write(f"{key}={value}\n")


def prepare(args: argparse.Namespace) -> None:
    repo_root = Path(args.repo_root).resolve()
    version = read_version(repo_root)
    python_package_version, cargo_package_version = read_package_versions(repo_root)
    changelog_section(repo_root, version)
    commit = args.commit
    if not GIT_COMMIT_PATTERN.fullmatch(commit):
        fail("Source commit must be a full SHA")
    write_github_output(
        {
            "version": version,
            "sdk_version": python_package_version,
            "python_package_version": python_package_version,
            "cargo_package_version": cargo_package_version,
            "commit": commit,
            "x86_archive": f"opk-{version}-linux-x86_64.tar.gz",
            "arm_archive": f"opk-{version}-linux-aarch64.tar.gz",
        }
    )


def check_published_version(version: str, repository: str, token: str) -> None:
    if not VERSION_PATTERN.fullmatch(version):
        fail("Release version must be stable MAJOR.MINOR.PATCH")
    if not re.fullmatch(r"[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+", repository):
        fail("GitHub repository must be OWNER/REPO")
    if not token:
        fail("GH_TOKEN is required to check GitHub releases")

    checks = (
        ("GitHub tag", version, f"https://api.github.com/repos/{repository}/git/ref/tags/v{version}"),
        ("GitHub release", version, f"https://api.github.com/repos/{repository}/releases/tags/v{version}"),
        ("Artifactory destination", version, f"https://artifacts.tools.arm.com/open-perception-kit/v{version}/"),
    )
    for destination, checked_version, url in checks:
        headers = {"User-Agent": "open-perception-kit-release-check"}
        if url.startswith("https://api.github.com/"):
            headers["Authorization"] = f"Bearer {token}"
            headers["Accept"] = "application/vnd.github+json"
        try:
            with urlopen(Request(url, headers=headers), timeout=15):
                fail(f"v{checked_version} already exists at {destination}: {url}")
        except HTTPError as error:
            if error.code == 404:
                continue
            fail(f"Could not check {destination}: HTTP {error.code}")
        except URLError as error:
            fail(f"Could not check {destination}: {error.reason}")


def check_crate(version: str, crate: Path) -> bool:
    if not VERSION_PATTERN.fullmatch(version):
        fail("SDK version must be stable MAJOR.MINOR.PATCH")
    if crate.name != f"open_perception_kit-{version}.crate":
        fail("Crate filename does not match the SDK version")
    checksum = hashlib.sha256(crate.read_bytes()).hexdigest()
    url = f"https://crates.io/api/v1/crates/open_perception_kit/{version}"
    request = Request(url, headers={"User-Agent": "open-perception-kit-release-check"})
    try:
        with urlopen(request, timeout=15) as response:
            payload = json.load(response)
    except HTTPError as error:
        if error.code == 404:
            write_github_output({"publish_crate": "true"})
            return True
        fail(f"Could not check crates.io: HTTP {error.code}")
    except URLError as error:
        fail(f"Could not check crates.io: {error.reason}")

    metadata = payload.get("version") if isinstance(payload, dict) else None
    if not isinstance(metadata, dict) or (
        metadata.get("crate") != "open_perception_kit"
        or metadata.get("num") != version
        or not isinstance(metadata.get("checksum"), str)
        or not re.fullmatch(r"[0-9a-f]{64}", metadata["checksum"])
    ):
        fail("Invalid crates.io version metadata")
    if metadata.get("yanked") is not False:
        fail(f"SDK {version} is yanked or its status is unknown")
    if metadata["checksum"] != checksum:
        fail(f"SDK {version} already exists with different crate contents; bump the SDK version")
    write_github_output({"publish_crate": "false"})
    return False


def sdk_payloads(archive: Path | io.BytesIO, version: str) -> dict[str, str]:
    prefix = f"open-perception-kit-{version}/"
    manifest_name = "open-perception-kit-release-manifest.json"
    with zipfile.ZipFile(archive) as bundle:
        names = bundle.namelist()
        if len(names) != len(set(names)) or any(not name.startswith(prefix) for name in names):
            fail("SDK archive has duplicated entries or an unexpected root")
        manifest = json.loads(bundle.read(prefix + manifest_name))
        if manifest.get("artifact") != {"name": "open-perception-kit", "version": version}:
            fail("SDK archive identity does not match the selected SDK version")
        # Generation receipts may change on product-only releases; consumer files may not.
        payloads = {
            name.removeprefix(prefix): hashlib.sha256(bundle.read(name)).hexdigest()
            for name in names
            if name != prefix + manifest_name and not name.startswith(prefix + "metadata/")
        }
    if not payloads:
        fail("SDK archive contains no consumer payloads")
    return payloads


def sdk_version_in_release_notes(tag: str, notes: str) -> str | None:
    notes = "\n" + notes.replace("\r\n", "\n")
    sections = notes.split("\n### Artifactory\n")
    if len(sections) != 2:
        return None
    links = sections[1].partition("\n#")[0]
    prefix = f"https://artifacts.tools.arm.com/open-perception-kit/{tag}/opk-release-artifacts/open_perception_kit-"
    versions = set(re.findall(rf"^{re.escape(prefix)}([0-9]+\.[0-9]+\.[0-9]+)\.crate$", links, re.MULTILINE))
    return versions.pop() if len(versions) == 1 else None


def check_sdk(version: str, crate: Path, archive: Path, repository: str, token: str) -> None:
    if not re.fullmatch(r"[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+", repository):
        fail("GitHub repository must be OWNER/REPO")
    candidate = sdk_payloads(archive, version)
    if check_crate(version, crate):
        return
    headers = {"User-Agent": "open-perception-kit-release-check", "Accept": "application/vnd.github+json"}
    if token:
        headers["Authorization"] = f"Bearer {token}"
    page = 1
    while True:
        url = f"https://api.github.com/repos/{repository}/releases?per_page=100&page={page}"
        with urlopen(Request(url, headers=headers), timeout=15) as response:
            releases = json.load(response)
        if not isinstance(releases, list):
            fail("Invalid GitHub releases response")
        if not releases:
            fail(f"No released SDK {version} bundle found; cannot verify reuse")
        for release in releases:
            tag = release["tag_name"]
            if release["draft"] or release["prerelease"] or not re.fullmatch(r"v[0-9]+\.[0-9]+\.[0-9]+", tag):
                continue
            filename = f"opk-{tag[1:]}-linux-aarch64.tar.gz"
            if not any(asset["name"] == filename for asset in release["assets"]):
                continue
            if sdk_version_in_release_notes(tag, release.get("body") or "") not in (None, version):
                continue
            url = f"https://github.com/{repository}/releases/download/{tag}/{filename}"
            suffix = f"/share/opk/open-perception-kit/open-perception-kit-{version}.zip"
            with urlopen(url, timeout=60) as response, tarfile.open(fileobj=response, mode="r|gz") as package:
                for entry in package:
                    if entry.isfile() and entry.name.endswith(suffix):
                        with package.extractfile(entry) as stream:
                            previous = sdk_payloads(io.BytesIO(stream.read()), version)
                        if previous != candidate:
                            fail(f"SDK {version} payloads differ from {tag}; bump the SDK version")
                        return
        page += 1


def publish_crate(version: str, crate: Path, source: Path) -> None:
    if not check_crate(version, crate):
        return
    try:
        subprocess.run(["cargo", "publish", "--locked", "--registry", "crates-io"], cwd=source, check=True)
    except subprocess.CalledProcessError:
        # Another product release may have published the same SDK after our check.
        if check_crate(version, crate):
            raise


def main() -> int:
    parser = argparse.ArgumentParser()
    subparsers = parser.add_subparsers(dest="command", required=True)

    stage_models_parser = subparsers.add_parser("stage-models")
    stage_models_parser.add_argument("--repo-root", default=".")
    stage_models_parser.add_argument("--stage-root", required=True)

    stage_python_runtime_parser = subparsers.add_parser("stage-python-runtime")
    stage_python_runtime_parser.add_argument("--stage-root", required=True)
    stage_python_runtime_parser.add_argument(
        "--distribution",
        action="append",
        choices=sorted(PYTHON_RUNTIME_DISTRIBUTIONS),
    )

    stage_legal_parser = subparsers.add_parser("stage-legal")
    stage_legal_parser.add_argument("--repo-root", default=".")
    stage_legal_parser.add_argument("--deps-root", default="/opt/opk-deps")
    stage_legal_parser.add_argument("--onnx-license-dir")
    stage_legal_parser.add_argument("--executorch-license-dir")
    stage_legal_parser.add_argument("--stage-root", required=True)
    stage_legal_parser.add_argument("--include-python", action="store_true")

    validate_legal_parser = subparsers.add_parser("validate-legal")
    validate_legal_parser.add_argument("--package-root", required=True)
    validate_legal_parser.add_argument("--require-backends", action="store_true")
    validate_legal_parser.add_argument("--require-python", action="store_true")

    validate_package_parser = subparsers.add_parser("validate-package")
    validate_package_parser.add_argument("--architecture", choices=sorted(ARCHITECTURES), required=True)
    validate_package_parser.add_argument("--package-root", required=True)
    validate_package_parser.add_argument("--repo-root")
    validate_package_parser.add_argument("--expected-commit", required=True)

    prepare_parser = subparsers.add_parser("prepare")
    prepare_parser.add_argument("--repo-root", default=".")
    prepare_parser.add_argument("--commit", required=True)

    check_version_parser = subparsers.add_parser("check-version")
    check_version_parser.add_argument("--version", required=True)
    check_version_parser.add_argument("--repository", required=True)

    check_crate_parser = subparsers.add_parser("check-crate")
    check_crate_parser.add_argument("--sdk-version", required=True)
    check_crate_parser.add_argument("--crate", type=Path, required=True)

    check_sdk_parser = subparsers.add_parser("check-sdk")
    check_sdk_parser.add_argument("--sdk-version", required=True)
    check_sdk_parser.add_argument("--crate", type=Path, required=True)
    check_sdk_parser.add_argument("--archive", type=Path, required=True)
    check_sdk_parser.add_argument("--repository", required=True)

    publish_crate_parser = subparsers.add_parser("publish-crate")
    publish_crate_parser.add_argument("--sdk-version", required=True)
    publish_crate_parser.add_argument("--crate", type=Path, required=True)
    publish_crate_parser.add_argument("--source", type=Path, required=True)

    args = parser.parse_args()
    try:
        if args.command == "stage-models":
            stage_models(args)
        elif args.command == "stage-python-runtime":
            stage_python_runtime(args)
        elif args.command == "stage-legal":
            stage_legal(args)
        elif args.command == "validate-legal":
            validate_legal_documentation(
                Path(args.package_root), require_backends=args.require_backends, require_python=args.require_python
            )
        elif args.command == "validate-package":
            validate_package(args)
        elif args.command == "prepare":
            prepare(args)
        elif args.command == "check-version":
            check_published_version(args.version, args.repository, os.environ.get("GH_TOKEN", ""))
        elif args.command == "check-crate":
            check_crate(args.sdk_version, args.crate)
        elif args.command == "check-sdk":
            check_sdk(args.sdk_version, args.crate, args.archive, args.repository, os.environ.get("GH_TOKEN", ""))
        elif args.command == "publish-crate":
            publish_crate(args.sdk_version, args.crate, args.source)
        return 0
    except (OSError, RuntimeError, subprocess.CalledProcessError, ValueError, tarfile.TarError, zipfile.BadZipFile, KeyError) as error:
        print(f"release error: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
