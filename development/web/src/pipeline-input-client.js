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

import {roiErrors, validSourceSize} from './roi-geometry.js';

export const INPUT_VERSION = '1.0.0';
export const targetKey = target => JSON.stringify([target?.port, target?.elementPath]);
export const validTarget = target => target?.port === 'roi' && Array.isArray(target.elementPath)
    && Object.keys(target).every(key => ['port', 'elementPath'].includes(key))
    && target.elementPath.length > 0 && target.elementPath.length <= 16
    && target.elementPath.every(name => typeof name === 'string' && name.length > 0 && [...name].length <= 128 && !/[\x00-\x1f\x7f]/.test(name));

export class InputRequestError extends Error {
    constructor(code, message, outcomeUnknown = false) {
        super(message);
        this.code = code;
        this.outcomeUnknown = outcomeUnknown;
    }
}

// One bounded pending map for the existing control connection. Never reconnect or replay here.
export class PipelineInputClient {
    constructor({timeoutMs = 10000, setTimer = (callback, delay) => globalThis.setTimeout(callback, delay),
        clearTimer = timer => globalThis.clearTimeout(timer)} = {}) {
        Object.assign(this, {timeoutMs, setTimer, clearTimer});
        this.pending = new Map();
        this.sequence = 0n;
        this.supported = false;
        this.socket = null;
    }
    bind(socket) {
        this.disconnect(this.socket);
        this.socket = socket;
    }
    disconnect(socket) {
        if (socket !== this.socket) return;
        this.supported = false;
        for (const entry of this.pending.values()) this.finish(entry, null,
            new InputRequestError('disconnected', 'Control disconnected. Read current state after reconnecting.', entry.sent && entry.request.operation === 'set'));
        this.socket = null;
    }
    available() { return this.supported && this.socket?.readyState === 1; }
    finish(entry, result, error) {
        if (!this.pending.delete(entry.request.requestId)) return;
        this.clearTimer(entry.timer);
        entry.signal?.removeEventListener('abort', entry.abort);
        if (error) entry.reject(error);
        else entry.resolve(result);
    }
    async request(input, {signal} = {}) {
        if (!this.available()) throw new InputRequestError('unavailable', 'Connect to a server supporting ROI inputs first.');
        if (this.pending.size >= 8) throw new InputRequestError('busy', 'Eight input requests are already pending.');
        if (!validTarget(input.target) || !Number.isSafeInteger(input.configurationId) || input.configurationId < 0
            || !['get', 'set'].includes(input.operation)
            || input.operation === 'get' && (Object.hasOwn(input, 'value') || Object.hasOwn(input, 'expectedSource'))
            || input.operation === 'set' && (!Object.hasOwn(input, 'value') || Object.keys(roiErrors(input.value)).length)
            || input.expectedSource !== undefined && !validSourceSize(input.expectedSource)
            || input.value?.units === 'pixels' && !validSourceSize(input.expectedSource)) {
            throw new InputRequestError('invalid-request', 'Invalid ROI input request.');
        }
        if (signal?.aborted) throw new InputRequestError('cancelled', 'Input request cancelled.');
        const request = {type: 'pipeline_input', version: INPUT_VERSION, requestId: `roi-${++this.sequence}`,
            operation: input.operation, configurationId: input.configurationId, target: structuredClone(input.target),
            ...(input.operation === 'set' ? {value: structuredClone(input.value)} : {}),
            ...(input.expectedSource ? {expectedSource: {width: input.expectedSource.width, height: input.expectedSource.height}} : {})};
        const encoded = JSON.stringify(request);
        if (new TextEncoder().encode(encoded).length > 8192) throw new InputRequestError('invalid-request', 'Input request exceeds 8192 bytes.');
        return new Promise((resolve, reject) => {
            const entry = {request, resolve, reject, signal, sent: false};
            entry.abort = () => this.finish(entry, null, new InputRequestError('cancelled',
                'Request no longer tracked. Read current state before making further changes.', entry.sent && request.operation === 'set'));
            entry.timer = this.setTimer(() => this.finish(entry, null, new InputRequestError('timeout',
                'No input reply received. Read current state before making further changes.', request.operation === 'set')), this.timeoutMs);
            this.pending.set(request.requestId, entry);
            signal?.addEventListener('abort', entry.abort, {once: true});
            try {
                entry.sent = true;
                this.socket.send(encoded);
            } catch {
                this.finish(entry, null, new InputRequestError('send-failed', 'Input delivery failed. Read current state after reconnecting.', request.operation === 'set'));
            }
        });
    }
    receive(result, socket) {
        if (result?.type !== 'pipeline_input_result' || socket !== this.socket) return false;
        const entry = this.pending.get(result.requestId);
        if (!entry) return true; // Late, cancelled, or unrelated result: never update a current editor.
        const request = entry.request;
        const fail = message => this.finish(entry, null, new InputRequestError('invalid-response', message, request.operation === 'set'));
        const common = ['type', 'version', 'requestId', 'operation', 'configurationId', 'target', 'status'];
        const allowed = [...common, ...(result.status === 'rejected' ? ['error'] : ['value', 'source', 'outputIdentity'])];
        if (!validTarget(result.target) || Object.keys(result).some(key => !allowed.includes(key))
            || result.version !== INPUT_VERSION || result.operation !== request.operation
            || result.configurationId !== request.configurationId || targetKey(result.target) !== targetKey(request.target)) {
            fail('Input reply identity does not match the request. Read current state.');
        } else if (result.status === 'rejected' && typeof result.error?.code === 'string'
            && /^[a-z][a-z-]{0,63}$/.test(result.error.code)
            && typeof result.error?.message === 'string' && result.error.message.length > 0 && result.error.message.length <= 256
            && Object.keys(result.error).every(key => ['code', 'message'].includes(key))) {
            this.finish(entry, null, new InputRequestError(result.error.code, result.error.message));
        } else if (result.status !== (request.operation === 'get' ? 'snapshot' : 'accepted')
            || !Object.hasOwn(result, 'value') || Object.keys(roiErrors(result.value, result.source?.available ? result.source : null)).length
            || typeof result.source?.available !== 'boolean'
            || result.source.available && !validSourceSize(result.source)
            || Object.keys(result.source).some(key => !(result.source.available ? ['available', 'width', 'height'] : ['available']).includes(key))
            || !result.outputIdentity?.producerId || !result.outputIdentity?.inferId
            || typeof result.outputIdentity.producerId !== 'string' || typeof result.outputIdentity.inferId !== 'string'
            || Object.keys(result.outputIdentity).some(key => !['producerId', 'inferId'].includes(key))) {
            fail('Invalid input reply. Read current state.');
        } else this.finish(entry, result);
        return true;
    }
}
