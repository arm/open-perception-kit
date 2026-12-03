<!-- Generated from docs/public/sdk/typescript.md; edit the source and run ./scripts/perception-sdk.sh generate. -->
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

# TypeScript SDK

> SDK 1.2.0. The authoritative, version-matched reference and example packet
> are included in `docs/` beside this README.
> Website links below describe the current published documentation and may differ from this package.

The `open-perception-kit` package supplies compiled ES modules, TypeScript
declarations, and generated native payload classes. See the
[requirements](https://developer.arm.com/dev-docs/open-perception-kit/sdk/reference#requirements) for supported Node and runtime versions.
Browser applications bundle the same modules; Node file I/O
in the example is replaced by received `Uint8Array` or `ArrayBuffer` data.

## Install

In your application, with `SDK` pointing to the [extracted bundle](https://developer.arm.com/dev-docs/open-perception-kit/sdk/):

```bash
npm install "$SDK"/typescript/flatbuffers-*.tgz \
  "$SDK"/typescript/open-perception-kit-*.tgz
```

Use the tarballs from one extracted bundle, not a directory of mixed releases.
Retain `package-lock.json`. The tarballs contain the runtime and compiled SDK;
consumers do not need `flatc` or to rebuild the SDK. Use ESM imports, not CommonJS
`require`. TypeScript projects should use module resolution that honors package
exports, such as `NodeNext` or `Bundler`.

## Read a packet

Save as `read-results.mjs` in the application directory and run:

```bash
node read-results.mjs node_modules/open-perception-kit/docs/example.packet detector0
```

The example comes from the installed package; the bundle is no longer needed.
Replace the packet path and producer ID to consume your own results.
This JavaScript example also illustrates the TypeScript API without needing a
compiler. Expected output: `1 detection(s)`.

```javascript
import {readFile} from 'node:fs/promises';
import {Envelope, ProducerIdentityStatus} from 'open-perception-kit';
import {BoxDetectionsT} from 'open-perception-kit/fb/open-perception-kit/metadata/box-detections.js';

const [packetPath, producerId] = process.argv.slice(2);
if (!packetPath || !producerId) throw new Error('provide packet path and producer ID');
const env = new Envelope(await readFile(packetPath));
if (!env.valid()) throw new Error(env.error());
if (![ProducerIdentityStatus.ExactMatch, ProducerIdentityStatus.CompatibleMatch]
    .includes(env.producerIdentity())) {
  throw new Error('incompatible packet producer');
}
const matches = [...env.for_each(BoxDetectionsT)]
  .filter(boxes => boxes.layer?.producer?.instanceId === producerId);
if (!matches.length) throw new Error('selected producer unavailable or undecodable');
const count = matches.reduce((sum, boxes) => sum + (boxes.detections?.length ?? 0), 0);
console.log(`${count} detection(s)`);
```

## Work with results

Payload classes come from the exported `fb/…/*.js` subpaths, not the package root.
Select the native `BoxDetectionsT` class rather than the raw `BoxDetections` table.

| Operation | API |
| --- | --- |
| Iterate every typed payload | `env.for_each(BoxDetectionsT)` |
| Count payloads, not detections | `env.count(BoxDetectionsT)` |
| Get an occurrence, or `null` | `env.get(BoxDetectionsT, index)` |
| Create a packet | `const out = new Envelope(); out.add(boxes); const bytes = out.serialize();` |
| Attach application-owned bytes | `out.add(external_key('com.example.data'), bytes)` |

Import `external_key` from the package root when needed. Generated fields use
camelCase. Keep 64-bit IDs and nanosecond timestamps as `bigint`; converting them
to `number` can lose precision. Explicitly encode them as strings if exporting JSON.

The envelope owns copied input bytes; `get` and `for_each` unpack native values.
Editing these values does not modify the stored packet. Unknown and undecodable
entries are omitted from typed iteration but retained for forwarding. An empty
array is a successful empty result, while a missing selected payload is unavailable
or undecodable. Validate [result semantics](https://developer.arm.com/dev-docs/open-perception-kit/sdk/results) before using values, and
follow the [compatibility and forwarding rules](https://developer.arm.com/dev-docs/open-perception-kit/sdk/compatibility).
