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

"""Assemble SDK documentation from authored Markdown and verified SDK metadata."""

import re
import shutil
from pathlib import Path
from urllib.parse import urlsplit

from sdk_config import REPO_ROOT, SdkConfig

SOURCE_DIR = REPO_ROOT / "docs/public/sdk"
SITE_URL = "https://developer.arm.com/dev-docs/open-perception-kit/"
LINK = re.compile(r"(!?\[[^\]\n]*\]\()([^\s)]+)(\))")
FENCE = re.compile(r"^```[^\n]*\n.*?^```[ \t]*$", re.MULTILINE | re.DOTALL)


def authored_inputs() -> list[Path]:
    pages = sorted(SOURCE_DIR.glob("*.md"))
    if not pages:
        raise RuntimeError(f"SDK documentation sources are missing: {SOURCE_DIR}")
    return [Path(__file__).resolve(), *pages]


def without_frontmatter(text: str) -> str:
    return re.sub(r"\A---\n.*?\n---\n", "", text, count=1, flags=re.DOTALL)


def public_url(path: Path) -> str:
    relative = path.relative_to(REPO_ROOT / "docs/public").with_suffix("").as_posix()
    return SITE_URL + (relative.removesuffix("index") if path.name == "index.md" else relative)


def rewrite_links(text: str, source: Path, *, readme: bool = False) -> str:
    def replace(match: re.Match[str]) -> str:
        link = urlsplit(match[2])
        if link.scheme or link.netloc or not link.path or link.path.startswith("/"):
            return match[0]
        target = (source.parent / link.path).resolve()
        if not target.is_relative_to(REPO_ROOT) or not target.is_file():
            raise RuntimeError(f"Missing SDK documentation link: {source}: {match[2]}")
        if target.parent == SOURCE_DIR and not readme:
            return match[0]
        if target.is_relative_to(REPO_ROOT / "docs/public"):
            url = public_url(target)
        else:
            url = "https://github.com/arm/open-perception-kit/blob/main/" + target.relative_to(REPO_ROOT).as_posix()
        if link.fragment:
            url += "#" + link.fragment
        return match[1] + url + match[3]

    # Code examples may contain bracket syntax or URLs; never rewrite their contents.
    parts = []
    previous = 0
    for fence in FENCE.finditer(text):
        parts.extend((LINK.sub(replace, text[previous:fence.start()]), fence[0]))
        previous = fence.end()
    parts.append(LINK.sub(replace, text[previous:]))
    return "".join(parts)


def required_match(pattern: str, path: Path) -> str:
    match = re.search(pattern, path.read_text(encoding="utf-8"))
    if match is None:
        raise RuntimeError(f"Missing SDK documentation requirement in {path}: {pattern}")
    return match[1]


def render(config: SdkConfig, root: Path, receipts: dict) -> None:
    python_requirement = required_match(r'requires-python = "([^"]+)"', root / "python/pyproject.toml")
    cpp_standard = required_match(r"cxx_std_(\d+)", root / f"cpp/cmake/{config.public_name}.cmake")
    rust_edition = required_match(r'edition = "([^"]+)"', root / "rust/Cargo.toml")
    values = {
        "SDK_VERSION": config.version,
        "PYTHON_VERSION": config.python_package_version,
        "NPM_VERSION": config.cargo_package_version,
        "PYTHON_REQUIREMENT": python_requirement,
        "NODE_REQUIREMENT": f">={config.node_minimum_major}",
        "CPP_STANDARD": cpp_standard,
        "FLATBUFFERS_VERSION": config.flatbuffers_version,
        "TS_RUNTIME_VERSION": config.typescript_runtime.version,
    }
    python_runtime = next(
        entry["version_requirement"] for entry in receipts["python"]["flatbuffers_runtimes"]
        if entry["package"] == "flatbuffers"
    )
    requirements = (
        "| Language | Package version | Requirement | FlatBuffers |\n"
        "| --- | --- | --- | --- |\n"
        f"| C++ | {config.version} | C++{cpp_standard} | Exactly {config.flatbuffers_version} headers; install separately |\n"
        f"| Python | {config.python_package_version} | Python {python_requirement} | `{python_runtime}`; bundle supplies {config.flatbuffers_wheel.version} |\n"
        f"| Rust | {config.cargo_package_version} | Edition {rust_edition}; compatible toolchain and dependencies | Exactly {config.flatbuffers_version}; vendor tree in ZIP |\n"
        f"| TypeScript | {config.cargo_package_version} | Node >={config.node_minimum_major}; ES modules | {config.typescript_runtime.version}; tarball in ZIP |"
    )
    inventory = ["| Payload root | File identifier | Schema |", "| --- | --- | --- |"]
    for payload in sorted(receipts["cpp"]["payloads"], key=lambda entry: entry["qualified_root_type"]):
        inventory.append(
            f"| `{payload['qualified_root_type']}` | `{payload['file_identifier']}` | `{payload['schema']}` |"
        )
    docs = root / "docs"
    docs.mkdir()
    for source in sorted(SOURCE_DIR.glob("*.md")):
        text = source.read_text(encoding="utf-8")
        for key, value in values.items():
            text = text.replace(f"@{key}@", value)
        text = text.replace("<!-- SDK_REQUIREMENTS -->", requirements)
        text = text.replace("<!-- SDK_PAYLOADS -->", "\n".join(inventory))
        if re.search(r"@[A-Z_]+@|<!-- SDK_[A-Z_]+ -->", text):
            raise RuntimeError(f"Unresolved SDK documentation substitution: {source}")
        (docs / source.name).write_text(rewrite_links(text, source), encoding="utf-8")
    fixture = root / "rust/tests/fixtures/opk-box-detections.hex"
    (docs / "example.packet").write_bytes(bytes.fromhex(fixture.read_text(encoding="utf-8")))

    for directory, page in (("cpp", "cpp"), ("python", "python"), ("rust", "rust"), ("ts", "typescript")):
        package = root / directory
        offline = package / "docs" if directory != "python" else package / f"src/{config.public_name}/docs"
        shutil.copytree(docs, offline)
        for path in offline.glob("*.md"):
            path.write_text(without_frontmatter(path.read_text(encoding="utf-8")), encoding="utf-8")
        text = without_frontmatter((docs / f"{page}.md").read_text(encoding="utf-8"))
        text = rewrite_links(text, SOURCE_DIR / f"{page}.md", readme=True)
        text += "\n## Offline reference\n\n"
        text += (
            "The installed package includes version-matched guides and `example.packet` in\n"
            "`open_perception_kit/docs`, accessible with `importlib.resources.files('open_perception_kit').joinpath('docs')`.\n"
            if directory == "python" else
            "Version-matched guides and the example packet are included in `docs/` beside this README.\n"
        )
        (package / "README.md").write_text(text, encoding="utf-8")
    (root / "README.md").write_text(
        f"# Perception SDK {config.version}\n\n"
        "Read and write typed OPK FrameResults packets. Start with the [SDK overview](docs/index.md).\n\n"
        "- [C++](docs/cpp.md)\n- [Python](docs/python.md)\n- [Rust](docs/rust.md)\n"
        "- [TypeScript](docs/typescript.md)\n- [Result contracts](docs/results.md)\n"
        "- [Compatibility](docs/compatibility.md)\n- [Requirements and payload inventory](docs/reference.md)\n\n"
        "Set `SDK` to this extracted directory before using the installation commands.\n"
        "`docs/example.packet` is synthetic example data; all quick starts read the same packet.\n\n"
        "See [LICENSE](LICENSE), [NOTICE](NOTICE), and [LICENSING.md](LICENSING.md) for redistribution terms.\n",
        encoding="utf-8",
    )
