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

import assert from 'node:assert/strict';
import test from 'node:test';
import {classificationHeading, classificationPanelHeight, classificationTextX} from '../../src/overlay-drawing.js';
import {render, select} from '../overlay-test-utils.mjs';
import {resolveOverlay} from '../../src/overlay-features.js';
import {indexFrame} from '../../src/overlay-sources.js';
import {ClassificationKind} from '../../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/classification-kind.js';

test('classification labels retain producer headings and separate left/right columns', () => {
    assert.equal(classificationHeading({producer: {implementation: 'Parser'}}), 'Parser');
    assert.equal(classificationHeading({}), '');
    assert.equal(classificationPanelHeight(5, 'Parser'), 146);
    assert.equal(classificationPanelHeight(5, ''), 125);
    assert.equal(classificationTextX({x: 20, width: 1000}, 10, true), 1010);
    const first = {payloadType: 'Classifications', contentType: 'customClassification', compositingMode: 'bottomLeft',
        producer: {implementation: 'Parser'}, detections: [{type: 'Classification', data: {kind: ClassificationKind.Categorical,
            labelSet: 'test:labels', candidates: [{text: 'chainlink fence', classId: 489, confidence: 0.56}]}}]};
    const second = {...first, compositingMode: 'bottomRight', producer: {implementation: 'script.py'}};
    for (const width of [640, 1000]) {
        const calls = render({layers: [first, second]}, [select('classifications', first), select('classifications', second)], width, 360).calls;
        assert.deepEqual(calls.map((call) => call.text), ['Parser', '#1: chainlink fence (56.0%)', 'script.py', '#1: chainlink fence (56.0%)']);
        assert.ok(calls[0].x < 20);
        assert.ok(calls[2].x > 400);
    }
    const empty = {...first, detections: [{type: 'Classification', data: {candidates: []}}]};
    assert.equal(render({layers: [empty]}, [select('classifications', empty)]).calls.length, 0);
});

test('person presence uses the classification feature without implying face contact', () => {
    const layer = {payloadType: 'PersonPresences', contentType: 'personClassification',
        detections: [{type: 'PersonClassification', data: {result: {personPresent: true, yesScore: 2, noScore: -1}}}]};
    const draw = () => {
        layer.detections[0].data.observedImage = {x: 0, y: 0, width: 640, height: 480,
            frameWidth: 640, frameHeight: 480, spatialValid: true};
        layer.detections[0].data.subject = {type: 'Rect', valid: true,
            data: {x: 0, y: 0, width: 640, height: 480, frameWidth: 640, frameHeight: 480}};
        return render({layers: [layer]}, [select('classifications', layer)]).calls;
    };
    assert.equal(draw()[0].text, 'PERSON');
    layer.detections[0].data = {result: {personPresent: false, yesScore: .1, noScore: .9}};
    assert.equal(draw()[0].text, 'NON-PERSON');
    for (const data of [{result: null}, {result: {personPresent: true, yesScore: .8, noScore: NaN}},
        {result: {personPresent: false, yesScore: .8, noScore: null}}]) {
        layer.detections[0].data = data;
        assert.equal(draw().length, 0);
    }
    layer.detections[0].data = {result: {personPresent: false, yesScore: 0, noScore: 1}};
    assert.equal(draw()[0].text, 'NON-PERSON');
});

test('kind is explicit and invalid confidence is never rendered as zero', () => {
    const data = {kind: ClassificationKind.Unspecified, labelSet: '', candidates: [{text: 'text', classId: null, confidence: null}]};
    const layer = {payloadType: 'Classifications', detections: [{type: 'Classification', data}]};
    const draw = () => render({layers: [layer]}, [select('classifications', layer)]).calls.filter(call => call.text);
    assert.deepEqual(draw(), []);
    data.kind = ClassificationKind.Categorical;
    assert.deepEqual(draw(), []);
    data.kind = ClassificationKind.RecognizedText;
    assert.equal(draw()[0].text, '#1: text');
    data.candidates[0].confidence = NaN;
    assert.deepEqual(draw(), []);
    data.candidates[0].confidence = 0;
    assert.equal(draw()[0].text, '#1: text (0.0%)');
});

test('invalid image classification coverage suppresses drawing and reports partial', () => {
    const data = {kind: ClassificationKind.Categorical, labelSet: 'test', candidates: [{classId: 1, text: 'label'}],
        observedImage: {spatialValid: false}};
    const layer = {payloadType: 'Classifications', detections: [{type: 'Classification', data}]};
    const frame = {layers: [layer]}, overlay = select('classifications', layer);
    assert.equal(resolveOverlay(indexFrame(frame), overlay).state, 'partial');
    assert.deepEqual(render(frame, [overlay]).calls, []);
    delete data.observedImage;
    assert.equal(resolveOverlay(indexFrame(frame), overlay).state, 'ready', 'unknown coverage is not malformed coverage');
});
