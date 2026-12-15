/*
 * SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates
 * SPDX-License-Identifier: Apache-2.0
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     https://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

import {Builder, ByteBuffer} from 'flatbuffers';
import {Envelope} from './open_perception_kit/index.js';
import {Classification, ClassificationT} from './open_perception_kit/fb/open-perception-kit/metadata/classification.js';
import {ClassificationKind} from './open_perception_kit/fb/open-perception-kit/metadata/classification-kind.js';
import {ClassificationsT} from './open_perception_kit/fb/open-perception-kit/metadata/classifications.js';
import {PersonPresenceT} from './open_perception_kit/fb/open-perception-kit/metadata/person-presence.js';
import {PersonPresencesT} from './open_perception_kit/fb/open-perception-kit/metadata/person-presences.js';
import {ImageSpaceT} from './open_perception_kit/fb/open-perception-kit/metadata/image-space.js';

function assert(condition: unknown): asserts condition {
    if (!condition) throw new Error('assessment compatibility assertion failed');
}

// These structural objects intentionally omit the appended property. No cast
// may hide the compile-time compatibility obligation.
const oldClassification: ClassificationT = {
    object: null, candidates: [], labelSet: null, kind: ClassificationKind.Unspecified,
    subjectId: 7n, pack: ClassificationT.prototype.pack,
};
const oldPresence: PersonPresenceT = {
    object: null, result: null, subjectId: 7n, pack: PersonPresenceT.prototype.pack,
};
const image = new ImageSpaceT(7n, 640, 480, 20, 40, 200, 120);
const forms = [{}, {observedImage: undefined}, {observedImage: null}, {observedImage: image}];
for (const coverage of forms) {
    const envelope = new Envelope();
    envelope.add(new ClassificationsT(1, 0, null, [{...oldClassification, ...coverage,
        pack: ClassificationT.prototype.pack}]));
    envelope.add(new PersonPresencesT(1, 0, null, [{...oldPresence, ...coverage,
        pack: PersonPresenceT.prototype.pack}]));
    const decoded = new Envelope(envelope.serialize());
    const classification = decoded.get(ClassificationsT)!.classifications[0];
    const presence = decoded.get(PersonPresencesT)!.presences[0];
    assert(classification.subjectId === 7n && presence.subjectId === 7n);
    for (const item of [classification, presence]) {
        if (coverage.observedImage == null) assert(item.observedImage === null);
        else assert(item.observedImage?.originX === 20 && item.observedImage.extentWidth === 200);
    }
}
assert(new ClassificationT().observedImage === null);
assert(new PersonPresenceT().observedImage === null);
assert(new PersonPresenceT(null, null, null, undefined).observedImage === null);
for (const explicit of [false, true]) {
    const builder = new Builder();
    const offset = explicit ? image.pack(builder) : 0;
    const value = explicit
        ? Classification.createClassification(builder, 0, 0, 0, ClassificationKind.Unspecified, 7n, offset)
        : Classification.createClassification(builder, 0, 0, 0, ClassificationKind.Unspecified, 7n);
    builder.finish(value);
    const decoded = Classification.getRootAsClassification(new ByteBuffer(builder.asUint8Array()));
    assert(decoded.subjectId() === 7n);
    assert(explicit ? decoded.observedImage()?.originX() === 20 : decoded.observedImage() === null);
}
