---
title: SDK requirements and payloads
sidebar_position: 8
description: Version-matched package requirements and the generated payload inventory.
---
<!--
SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates
SPDX-License-Identifier: Apache-2.0

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at https://www.apache.org/licenses/LICENSE-2.0
Unless required by applicable law or agreed to in writing, software distributed
under the License is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR
CONDITIONS OF ANY KIND, either express or implied. See the License for the
specific language governing permissions and limitations under the License.
-->

# SDK requirements and payloads

<!-- Generated from tools/perception/generator-inputs/reference.md and SDK metadata. Run ./scripts/perception-sdk.sh generate; do not edit the public reference copy directly. -->

This reference is generated from the SDK descriptor, language integrations, and
verified generation receipts. It describes SDK **@SDK_VERSION@**, independently
of the OPK product version. Use the copy shipped with your package when versions differ.

## Requirements

<!-- SDK_REQUIREMENTS -->

The Python dependency range permits compatible installed runtimes; the bundle
supplies its checksum-locked runtime. TypeScript's npm runtime version can differ
from the FlatBuffers compiler version; the generator's declared compatibility
range is checked during generation. C++ and Rust require their exact pins.

## Payload inventory

<!-- SDK_PAYLOADS -->

Use generated native payload types (`T` suffix) as API selectors. Numeric IDs and
file identifiers are diagnostic information, not substitutes for typed selection
or SDK compatibility checks. The bundle's `schemas/` contains field definitions.
Interpretation rules are in [result contracts](results.md).
