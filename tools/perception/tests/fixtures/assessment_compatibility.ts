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
import {Classification, ClassificationT, ClassificationPackInput} from './open_perception_kit/fb/open-perception-kit/metadata/classification.js';
import {ClassificationKind} from './open_perception_kit/fb/open-perception-kit/metadata/classification-kind.js';
import {ClassificationsT} from './open_perception_kit/fb/open-perception-kit/metadata/classifications.js';
import {PersonPresence, PersonPresenceT, PersonPresencePackInput} from './open_perception_kit/fb/open-perception-kit/metadata/person-presence.js';
import {PersonPresencesT} from './open_perception_kit/fb/open-perception-kit/metadata/person-presences.js';
import {ImageSpaceT} from './open_perception_kit/fb/open-perception-kit/metadata/image-space.js';

function assert(condition: unknown): asserts condition {
    if (!condition) throw new Error('assessment compatibility assertion failed');
}

// These structural objects intentionally omit the appended property. No cast
// may hide the compile-time compatibility obligation.
const oldClassification: ClassificationPackInput = {
    object: null, candidates: [], labelSet: null, kind: ClassificationKind.Unspecified,
    subjectId: 7n,
};
const oldPresence: PersonPresencePackInput = {
    object: null, result: null, subjectId: 7n,
};

// SDK 1.6-style readers must compile without adding ?? null or a cast.
function classificationCoverage(item: ClassificationT): ImageSpaceT|null { return item.observedImage; }
function presenceCoverage(item: PersonPresenceT): ImageSpaceT|null { return item.observedImage; }
function unpackClassificationCoverage(item: Classification): ImageSpaceT|null { return item.unpack().observedImage; }
function unpackPresenceCoverage(item: PersonPresence): ImageSpaceT|null { return item.unpack().observedImage; }
const image = new ImageSpaceT(7n, 640, 480, 20, 40, 200, 120);
const forms = [{}, {observedImage: undefined}, {observedImage: null}, {observedImage: image}];
for (const coverage of forms) {
    const cBuilder = new Builder();
    cBuilder.finish(ClassificationT.prototype.pack.call({...oldClassification, ...coverage}, cBuilder));
    const cWire = Classification.getRootAsClassification(new ByteBuffer(cBuilder.asUint8Array()));
    const pBuilder = new Builder();
    pBuilder.finish(PersonPresenceT.prototype.pack.call({...oldPresence, ...coverage}, pBuilder));
    const pWire = PersonPresence.getRootAsPersonPresence(new ByteBuffer(pBuilder.asUint8Array()));
    const envelope = new Envelope();
    envelope.add(new ClassificationsT(1, 0, null, [cWire.unpack()]));
    envelope.add(new PersonPresencesT(1, 0, null, [pWire.unpack()]));
    const decoded = new Envelope(envelope.serialize());
    const classification = decoded.get(ClassificationsT)!.classifications[0];
    const presence = decoded.get(PersonPresencesT)!.presences[0];
    assert(classification.subjectId === 7n && presence.subjectId === 7n);
    for (const observed of [classificationCoverage(classification), presenceCoverage(presence),
        unpackClassificationCoverage(cWire), unpackPresenceCoverage(pWire)]) {
        if (coverage.observedImage == null) assert(observed === null);
        else assert(observed?.originX === 20 && observed.extentWidth === 200);
    }
}
assert(new ClassificationT().observedImage === null);
assert(new PersonPresenceT().observedImage === null);
assert(new PersonPresenceT(null, null, null, undefined).observedImage === null);
assert(classificationCoverage(new ClassificationT()) === null);
assert(presenceCoverage(new PersonPresenceT()) === null);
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
