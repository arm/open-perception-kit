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

const MAX_CONTROL_TEXT_BYTES = 1024 * 1024;

export function encodeControlText(message) {
    const payload = JSON.stringify(message);
    if (new Blob([payload]).size > MAX_CONTROL_TEXT_BYTES) {
        throw new Error('Control requests must fit within 1 MiB. Reduce the parameter values and retry.');
    }
    return payload;
}

export function parseControlMessage(raw) {
    let data;
    try {
        data = JSON.parse(raw);
    } catch {
        return null;
    }
    if (!data || typeof data !== 'object' || Array.isArray(data)) {
        return null;
    }
    if (['prompt_capabilities', 'prompt_ack', 'prompt_error', 'prompt_failure'].includes(data.type)) {
        return data.version === 1 ? {kind: 'prompt', data} : null;
    }
    if (['list_detection_filters', 'describe_filter_parameters', 'set_detection_filter'].includes(data.type)) {
        return {kind: 'filter', data};
    }
    if (['model_edit_session', 'control_error', 'model_adaptive_inference_result'].includes(data.type)) {
        return {kind: 'control', data};
    }
    if (data.type !== undefined) {
        return null;
    }
    return {kind: 'status', data};
}

export function sendConnected(socket, message, openState) {
    if (!socket || socket.readyState !== openState) {
        return false;
    }
    try {
        if (message.binaryPayload instanceof Uint8Array) {
            // One complete message keeps command identity and reference bytes inseparable.
            const {binaryPayload, ...command} = message;
            const header = new TextEncoder().encode(JSON.stringify(command));
            if (header.length > 1024 || (socket.bufferedAmount || 0) !== 0) {
                return false;
            }
            const prefix = new Uint8Array(4);
            new DataView(prefix.buffer).setUint32(0, header.length, true);
            socket.send(new Blob([prefix, header, binaryPayload]));
        } else {
            socket.send(JSON.stringify(message));
        }
        return true;
    } catch {
        return false;
    }
}
