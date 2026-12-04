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

"""Generate the SDK reference and assemble package copies of readable Markdown."""

import re
import shutil
from pathlib import Path
from urllib.parse import urlsplit

from sdk_config import REPO_ROOT, SdkConfig

SOURCE_DIR = REPO_ROOT / "docs/public/sdk"
REFERENCE_TEMPLATE = Path(__file__).with_name("generator-inputs") / "reference.md"
SITE_URL = "https://developer.arm.com/dev-docs/open-perception-kit/"
LINK = re.compile(r"(!?\[[^\]\n]*\]\()([^\s)]+)(\))")
FENCE = re.compile(r"^```[^\n]*\n.*?^```[ \t]*$", re.MULTILINE | re.DOTALL)


def authored_inputs() -> list[Path]:
    pages = sorted(path for path in SOURCE_DIR.glob("*.md") if path.name != "reference.md")
    if not pages:
        raise RuntimeError(f"SDK documentation sources are missing: {SOURCE_DIR}")
    return [Path(__file__).resolve(), REFERENCE_TEMPLATE, *pages]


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
        if not target.is_relative_to(REPO_ROOT) or (
            not target.is_file() and target != SOURCE_DIR / "reference.md"
        ):
            raise RuntimeError(f"Missing SDK documentation link: {source}: {match[2]}")
        if target.parent == SOURCE_DIR and not readme:
            return match[0]
        if target.is_relative_to(REPO_ROOT / "docs/public"):
            url = public_url(target)
        else:
            url = "https://github.com/arm/open-perception-kit/blob/main/" + target.relative_to(REPO_ROOT).as_posix()
        if link.query:
            url += "?" + link.query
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


def render_reference(config: SdkConfig, root: Path, receipts: dict) -> str:
    python_requirement = required_match(r'requires-python = "([^"]+)"', root / "python/pyproject.toml")
    cpp_standard = required_match(r"cxx_std_(\d+)", root / f"cpp/cmake/{config.public_name}.cmake")
    rust_edition = required_match(r'edition = "([^"]+)"', root / "rust/Cargo.toml")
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
    contracts = {}
    results = (SOURCE_DIR / "results.md").read_text(encoding="utf-8")
    for heading, names in re.findall(r"(?m)^## (.+)\n<!-- SDK payloads: (.+) -->$", results):
        anchor = re.sub(r"[^\w -]", "", heading.lower()).replace(" ", "-")
        for name in names.split():
            if name in contracts:
                raise RuntimeError(f"Duplicate SDK payload contract: {name}")
            contracts[name] = anchor
    inventory = ["| Payload root and contract | File identifier | Schema |", "| --- | --- | --- |"]
    for payload in sorted(receipts["cpp"]["payloads"], key=lambda entry: entry["qualified_root_type"]):
        name = payload["qualified_root_type"].rsplit(".", 1)[-1]
        anchor = contracts.pop(name, None)
        if anchor is None:
            raise RuntimeError(f"Missing SDK result contract for {name}")
        inventory.append(
            f"| [`{payload['qualified_root_type']}`](results.md#{anchor}) | `{payload['file_identifier']}` | `{payload['schema']}` |"
        )
    if contracts:
        raise RuntimeError(f"Unknown SDK payloads in result contracts: {sorted(contracts)}")
    return (REFERENCE_TEMPLATE.read_text(encoding="utf-8")
            .replace("@SDK_VERSION@", config.version)
            .replace("<!-- SDK_REQUIREMENTS -->", requirements)
            .replace("<!-- SDK_PAYLOADS -->", "\n".join(inventory)))


def synchronize_reference(config: SdkConfig, check: bool) -> bool:
    """Keep the checked-in, directly readable site reference equal to the SDK copy."""
    target = SOURCE_DIR / "reference.md"
    expected = (config.generated_root / "docs/reference.md").read_bytes()
    if target.is_file() and target.read_bytes() == expected:
        return True
    if check:
        print("docs/public/sdk/reference.md is stale; run ./scripts/perception-sdk.sh generate")
        return False
    target.write_bytes(expected)
    return True


def render(config: SdkConfig, root: Path, receipts: dict) -> None:
    docs = root / "docs"
    docs.mkdir()
    pages = [(source, source.read_text(encoding="utf-8"))
             for source in authored_inputs() if source.parent == SOURCE_DIR]
    pages.append((SOURCE_DIR / "reference.md", render_reference(config, root, receipts)))
    for source, text in pages:
        if re.search(r"@[A-Z_]+@|<!-- SDK_[A-Z_]+ -->", text):
            raise RuntimeError(f"SDK documentation must be readable Markdown without substitutions: {source}")
        if source.name != "reference.md":
            notice = f"<!-- Generated from docs/public/sdk/{source.name}; edit the source and run ./scripts/perception-sdk.sh generate. -->\n"
            text = re.sub(r"(\A---\n.*?\n---\n)", lambda match: match[1] + notice, text, count=1, flags=re.DOTALL)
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
        location = (
            "`open_perception_kit/docs`, accessible with `importlib.resources.files('open_perception_kit').joinpath('docs')`"
            if directory == "python" else
            "`docs/` beside this README"
        )
        notice = (
            f"> SDK {config.version}. The authoritative, version-matched reference and example packet\n"
            f"> are included in {location}.\n"
            "> Website links below describe the current published documentation and may differ from this package.\n\n"
        )
        text = re.sub(r"(?m)^(# .+\n\n)", lambda match: match[1] + notice, text, count=1)
        (package / "README.md").write_text(text, encoding="utf-8")
    (root / "README.md").write_text(
        "<!-- Generated by tools/perception/documentation.py; do not edit this package index directly. -->\n\n"
        f"# Perception SDK {config.version}\n\n"
        "Read and write typed OPK FrameResults packets. Start with the [SDK overview](docs/index.md).\n\n"
        "- [C++](docs/cpp.md)\n- [Python](docs/python.md)\n- [Rust](docs/rust.md)\n"
        "- [TypeScript](docs/typescript.md)\n- [Result contracts](docs/results.md)\n"
        "- [Compatibility](docs/compatibility.md)\n- [Requirements and payload inventory](docs/reference.md)\n\n"
        "For a release ZIP, set `SDK` to its extracted directory before using bundle installation commands.\n"
        "In a source checkout, start at `docs/public/sdk/index.md` relative to the repository root; bundle installation commands require release artifacts.\n"
        "`docs/example.packet` is synthetic example data; all quick starts read the same packet.\n\n"
        "See [LICENSE](cpp/LICENSE) and [NOTICE](cpp/NOTICE) for redistribution terms. Release ZIPs also include `LICENSING.md`.\n",
        encoding="utf-8",
    )
