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

import {encodeBoxPrompt, encodeTextPrompt, encodeVisualPrompt} from './prompt-inputs.js';

function matchesIdentity(message, request) {
    return request && message.request_id === String(request.requestId) && message.revision === String(request.revision);
}

export class PromptSession {
    constructor(send) {
        this.send = send;
        this.disconnect();
    }

    disconnect() {
        this.sessionId = '';
        this.targets = [];
        this.states = new Map();
        this.nextRequestId = 1n;
        this.nextCommandId = 1n;
    }

    capabilities(message) {
        if (message.version !== 1 || typeof message.session_id !== 'string' || !message.session_id
            || !Array.isArray(message.targets)) {
            return false;
        }
        if (this.sessionId !== message.session_id) {
            this.disconnect();
        }
        this.sessionId = message.session_id;
        this.updateTargets(message.targets);
        return true;
    }

    updateTargets(targets) {
        const previous = this.targets;
        this.targets = targets.filter(target => target && typeof target.target === 'string'
            && Array.isArray(target.formats)
            && typeof target.inference_instance === 'string' && typeof target.source_name === 'string'
            && typeof target.destination_element === 'string');
        for (const target of previous) {
            const next = this.targets.find(candidate => candidate.target === target.target);
            if (!next || ['target_binding', 'destination_element', 'source_name', 'inference_instance', 'infer_id']
                .some(key => target[key] !== next[key])) {
                this.states.delete(target.target);
            }
        }
    }

    get busy() {
        return Array.from(this.states.values()).some(state => state.pending);
    }

    state(name) {
        if (!this.states.has(name)) {
            this.states.set(name, {active: null, pending: null, message: ''});
        }
        return this.states.get(name);
    }

    command(name, command, value, format = 'BPRM') {
        const target = this.targets.find(item => item.target === name);
        const state = this.state(name);
        if (!this.sessionId || !target || this.busy) {
            return false;
        }
        if (command === 'submit' && !target.route_supported) {
            return false;
        }
        const commandId = `ui-${this.nextCommandId++}`;
        const wire = {type: 'prompt_command', version: 1, session_id: this.sessionId, command_id: commandId,
            target: name, target_binding: target.target_binding, command};
        let request = state.active;
        if (command === 'submit') {
            request = state.active ? {requestId: state.active.requestId, revision: state.active.revision + 1n, format}
                : {requestId: this.nextRequestId++, revision: 1n, format};
            const capability = target.formats.find(item => item.format === format && item.major === 1 && item.minor === 0);
            if (!capability) {
                return false;
            }
            if (format === 'VPRM') {
                wire.binaryPayload = encodeVisualPrompt(target, request.requestId, request.revision, value, capability);
            } else {
                wire.payload_b64 = format === 'TPRM'
                    ? encodeTextPrompt(target, request.requestId, request.revision, value, capability)
                    : encodeBoxPrompt(target, request.requestId, request.revision, value);
            }
        } else if (command === 'cancel') {
            if (!request) {
                return false;
            }
            wire.request_id = String(request.requestId);
            wire.revision = String(request.revision);
        } else {
            return false;
        }
        // The snapshot pixels belong to the editable draft. A reply needs only its identity and box.
        const submitted = command === 'submit' && format === 'VPRM'
            ? {snapshotNumber: value.reference.number, box: value.box} : value;
        state.pending = {commandId, command, request, value: submitted};
        if (!this.send(wire)) {
            state.pending = null;
            state.message = 'Unable to send. Check the control connection and try again.';
            return false;
        }
        state.message = 'Awaiting ingress reply.';
        return true;
    }

    receive(message) {
        if (message.version !== 1 || (message.session_id && message.session_id !== this.sessionId)) {
            return false;
        }
        const state = this.states.get(message.target);
        if (!state) {
            return false;
        }
        const pending = state.pending;
        if (message.type === 'prompt_failure') {
            if (message.session_id !== this.sessionId) {
                return false;
            }
            const failure = `Invocation failed: ${message.reason || 'Unknown failure'}`;
            if (pending?.command === 'submit' && matchesIdentity(message, pending.request)) {
                pending.failure = failure;
            } else if (matchesIdentity(message, state.active)) {
                state.message = failure;
            } else {
                return false;
            }
            return true;
        }
        if (!pending || message.command_id !== pending.commandId) {
            return false;
        }
        if (message.type === 'prompt_error') {
            state.pending = null;
            state.message = `Command not dispatched: ${message.reason || 'Unknown transport error'}`;
            return true;
        }
        if (message.type !== 'prompt_ack' || message.session_id !== this.sessionId
            || message.command !== pending.command || typeof message.accepted !== 'boolean') {
            return false;
        }
        const identityMatches = matchesIdentity(message, pending.request);
        if (message.accepted && !identityMatches && !(message.basis === 'event-return'
            && message.request_id === '0' && message.revision === '0')) {
            return false;
        }
        state.pending = null;
        if (message.accepted) {
            state.active = pending.command === 'submit' ? pending.request : null;
            state.applied = pending.command === 'submit' ? pending.value : null;
            state.observed = Boolean(pending.observed);
            state.message = pending.command === 'cancel' ? 'Prompt cleared.' : pending.failure || '';
        } else {
            state.message = `Ingress rejected command: ${message.reason || 'No reason supplied'}`;
        }
        return true;
    }
}
