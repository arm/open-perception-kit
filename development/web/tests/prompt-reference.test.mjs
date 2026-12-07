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
import {capturePromptReference, rgbaToRgb, validateReferenceSize} from '../src/prompt-reference.js';

const capability = {maxReferenceDimension: 2048, maxReferenceBytes: 16 * 1024 * 1024};

test('RGB conversion drops alpha without channel swaps and bounds reference allocations', () => {
    assert.deepEqual([...rgbaToRgb(new Uint8Array([1, 2, 3, 255, 4, 5, 6, 255]))], [1, 2, 3, 4, 5, 6]);
    for (const [width, height] of [[0, 1], [1, 2049], [1.5, 2]]) {
        assert.throws(() => validateReferenceSize(width, height, capability));
    }
    assert.throws(() => validateReferenceSize(10, 10, {...capability, maxReferenceBytes: 299}));
});

test('snapshot preserves decoded video dimensions and pixels and rejects unavailable or oversized frames', () => {
    const video = {readyState: 2, videoWidth: 2, videoHeight: 1};
    const calls = [];
    const context = {drawImage: (...args) => calls.push(args),
        getImageData: () => ({data: new Uint8Array([255, 255, 255, 255, 1, 2, 3, 255])})};
    const canvas = {getContext: () => context};
    const dependencies = {document: {createElement: () => canvas}};
    const reference = capturePromptReference(video, capability, dependencies);
    assert.deepEqual(calls, [[video, 0, 0]]);
    assert.equal(reference.width, 2);
    assert.equal(reference.height, 1);
    assert.deepEqual([...reference.pixels], [255, 255, 255, 1, 2, 3]);
    for (const invalid of [{...video, readyState: 1}, {...video, videoWidth: 0}, {...video, videoWidth: 2049}]) {
        assert.throws(() => capturePromptReference(invalid, capability, dependencies));
    }
    assert.equal(calls.length, 1);
    context.getImageData = () => { throw new Error('Canvas cannot be read'); };
    assert.throws(() => capturePromptReference(video, capability, dependencies), /cannot be read/);
});
