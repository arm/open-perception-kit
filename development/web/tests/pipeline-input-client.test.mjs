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
import {PipelineInputClient} from '../src/pipeline-input-client.js';

const input = {operation: 'get', configurationId: 7, target: {port: 'roi', elementPath: ['bin', 'infer']}};
function fixture() {
    const sent = [], timers = new Map();
    let sequence = 0;
    const client = new PipelineInputClient({setTimer: callback => { timers.set(++sequence, callback); return sequence; }, clearTimer: id => timers.delete(id)});
    const socket = {readyState: 1, send: data => sent.push(JSON.parse(data))};
    client.bind(socket); client.supported = true;
    const reply = request => ({type: 'pipeline_input_result', version: '1.0.0', requestId: request.requestId,
        operation: request.operation, configurationId: request.configurationId, target: request.target,
        status: request.operation === 'get' ? 'snapshot' : 'accepted', value: request.value ?? null,
        source: {available: true, width: 640, height: 480}, outputIdentity: {producerId: 'infer', inferId: 'canonical'}});
    return {client, socket, sent, timers, reply};
}

test('input client bounds pending operations, correlates out of order and cleans every completion', async () => {
    const {client, socket, sent, timers, reply} = fixture();
    const pending = Array.from({length: 8}, () => client.request(input));
    await assert.rejects(client.request(input), error => error.code === 'busy' && !error.outcomeUnknown);
    assert.equal(sent.length, 8);
    assert.equal(new Set(sent.map(request => request.requestId)).size, 8);
    for (const request of [...sent].reverse()) client.receive(reply(request), socket);
    assert.deepEqual((await Promise.all(pending)).map(result => result.requestId), sent.map(request => request.requestId));
    assert.equal(timers.size, 0);
    assert.equal(client.pending.size, 0);
});

test('mismatched and malformed replies cannot fabricate acceptance; uncorrelated errors leave requests alone', async () => {
    const {client, socket, sent, reply} = fixture();
    for (const change of [result => result.target.elementPath = ['wrong'], result => result.configurationId++,
        result => result.operation = 'get', result => result.version = '2.0.0', result => result.status = 'executed',
        result => result.value = {x: 0, y: 0, width: 9999, height: 2, units: 'pixels'},
        result => result.source = {available: true, width: 0, height: 1}, result => result.outputIdentity = null,
        result => result.extra = true]) {
        const pending = client.request({...input, operation: 'set', value: null});
        const rejected = assert.rejects(pending, error => error.code === 'invalid-response' && error.outcomeUnknown);
        assert.equal(client.receive({type: 'control_error', error: 'legacy error'}, socket), false);
        assert.equal(client.pending.size, 1);
        const result = structuredClone(reply(sent.at(-1)));
        change(result);
        client.receive(result, socket);
        await rejected;
    }
    const pending = client.request(input);
    const rejected = assert.rejects(pending, error => error.code === 'source-unavailable' && !error.outcomeUnknown);
    const {value, source, outputIdentity, ...response} = reply(sent.at(-1));
    client.receive({...response, status: 'rejected', error: {code: 'source-unavailable', message: 'No video'}}, socket);
    await rejected;
});

test('timeout, abort and reconnect release requests without replay; old connection replies are ignored', async () => {
    const {client, socket, sent, timers, reply} = fixture();
    const first = client.request({...input, operation: 'set', value: null});
    const timedOut = assert.rejects(first, error => error.code === 'timeout' && error.outcomeUnknown);
    [...timers.values()][0](); await timedOut;
    client.receive(reply(sent[0]), socket);
    const controller = new AbortController();
    const second = client.request(input, {signal: controller.signal});
    const aborted = assert.rejects(second, error => error.code === 'cancelled');
    controller.abort(); await aborted;
    const third = client.request({...input, operation: 'set', value: null});
    const disconnected = assert.rejects(third, error => error.code === 'disconnected' && error.outcomeUnknown);
    const replacement = {readyState: 1, send: socket.send};
    client.bind(replacement); await disconnected;
    assert.equal(sent.length, 3);
    assert.equal(client.available(), false, 'new connection requires fresh protocol capabilities');
    client.supported = true;
    const fresh = client.request(input);
    assert.equal(client.receive(reply(sent[2]), socket), false);
    assert.equal(client.pending.size, 1);
    client.receive(reply(sent[3]), replacement);
    await fresh;
    assert.equal(timers.size, 0);
    assert.equal(sent.length, 4, 'only explicitly requested reads/writes were sent');
});

test('client constructs only versioned roi requests and rejects unsafe source or revision values', async () => {
    const {client, socket, sent, reply} = fixture();
    for (const bad of [{...input, value: null}, {...input, configurationId: Number.MAX_SAFE_INTEGER + 1},
        {...input, target: {port: 'active', elementPath: ['infer']}},
        {...input, operation: 'set', value: {x: 0, y: 0, width: 1, height: 1, units: 'pixels'}},
        {...input, operation: 'set', value: null, expectedSource: {width: -1, height: 1}}]) {
        await assert.rejects(client.request(bad), error => error.code === 'invalid-request');
    }
    assert.equal(sent.length, 0);
    const pending = client.request({...input, operation: 'set', value: {x: 0, y: 0, width: 10, height: 20, units: 'pixels'},
        expectedSource: {width: 640, height: 480}});
    assert.equal(sent[0].version, '1.0.0');
    assert.deepEqual(sent[0].expectedSource, {width: 640, height: 480});
    client.receive(reply(sent[0]), socket); await pending;
});
