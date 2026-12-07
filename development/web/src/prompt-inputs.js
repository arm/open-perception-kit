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

import {Builder} from 'flatbuffers';
import {BoxPromptInputs, BoxPromptInputsT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/box-prompt-inputs.js';
import {BoxPromptPayloadT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/box-prompt-payload.js';
import {PromptBoxT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/prompt-box.js';
import {RequestEnvelopeT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/request-envelope.js';
import {RequestDestinationT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/request-destination.js';
import {TextPromptInputs, TextPromptInputsT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/text-prompt-inputs.js';
import {TextPromptPayloadT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/text-prompt-payload.js';
import {TextPromptGroupT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/text-prompt-group.js';
import {VisualPromptInputs, VisualPromptInputsT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/visual-prompt-inputs.js';
import {VisualPromptPayloadT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/visual-prompt-payload.js';
import {VisualPromptGroupT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/visual-prompt-group.js';
import {VisualPromptBoxT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/visual-prompt-box.js';
import {PromptReferenceImageT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/prompt-reference-image.js';
import {PromptReferenceEncoding} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/prompt-reference-encoding.js';
import {validateReferenceSize} from './prompt-reference.js';
import {calculateContainedRect} from './overlay-drawing.js';

const MAX_UINT64 = (1n << 64n) - 1n;

export function validPromptBox(box) {
    return box && ['left', 'top', 'right', 'bottom'].every(key => Number.isFinite(box[key]))
        && box.left >= 0 && box.left < box.right && box.right <= 1
        && box.top >= 0 && box.top < box.bottom && box.bottom <= 1;
}

export function promptPoint(x, y, width, height, videoWidth, videoHeight, clamp = false) {
    if (![x, y, width, height, videoWidth, videoHeight].every(Number.isFinite)
        || Math.min(width, height, videoWidth, videoHeight) <= 0) {
        return null;
    }
    const rect = calculateContainedRect(width, height, videoWidth, videoHeight);
    const point = {x: (x - rect.x) / rect.width, y: (y - rect.y) / rect.height};
    if (!clamp && (point.x < 0 || point.x > 1 || point.y < 0 || point.y > 1)) {
        return null;
    }
    return {x: Math.max(0, Math.min(1, point.x)), y: Math.max(0, Math.min(1, point.y))};
}

function requestEnvelope(target, requestId, revision) {
    if (typeof requestId !== 'bigint' || typeof revision !== 'bigint'
        || requestId <= 0n || requestId > MAX_UINT64 || revision <= 0n || revision > MAX_UINT64
        || !target?.inference_instance || !target?.source_name) {
        throw new Error('A destination and nonzero uint64 request/revision are required.');
    }
    const destination = new RequestDestinationT(target.inference_instance, target.source_name);
    return new RequestEnvelopeT(requestId, revision, destination);
}

export function encodeBoxPrompt(target, requestId, revision, box) {
    const request = requestEnvelope(target, requestId, revision);
    if (!validPromptBox(box)) {
        throw new Error('A valid box is required.');
    }
    const payload = new BoxPromptPayloadT(new PromptBoxT(box.left, box.top, box.right, box.bottom));
    const packet = new BoxPromptInputsT(1, 0, request, payload);
    const builder = new Builder();
    const root = packet.pack(builder);
    BoxPromptInputs.finishBoxPromptInputsBuffer(builder, root);
    return btoa(String.fromCharCode(...builder.asUint8Array()));
}

export function textPromptGroups(text, capability) {
    const descriptions = text.split(/\r?\n/).map(line => line.trim()).filter(Boolean);
    const encoder = new TextEncoder();
    if (!descriptions.length || descriptions.length > capability.maxGroups
        || descriptions.some(value => value.includes("\0") || encoder.encode(value).length > capability.maxDescriptionBytes)) {
        throw new Error(`Enter 1–${capability.maxGroups} categories, one per line (up to ${capability.maxDescriptionBytes} UTF-8 bytes each).`);
    }
    return descriptions.map((description, index) => new TextPromptGroupT(`group-${index + 1}`, description));
}

export function encodeTextPrompt(target, requestId, revision, text, capability) {
    const request = requestEnvelope(target, requestId, revision);
    const groups = textPromptGroups(text, capability);
    const packet = new TextPromptInputsT(1, 0, request, new TextPromptPayloadT(groups));
    const builder = new Builder();
    const root = packet.pack(builder);
    TextPromptInputs.finishTextPromptInputsBuffer(builder, root);
    const bytes = builder.asUint8Array();
    if (bytes.length > capability.maxSerializedBytes) {
        throw new Error('Text prompt exceeds the target packet size limit.');
    }
    return btoa(Array.from(bytes, byte => String.fromCharCode(byte)).join(''));
}

export function encodeVisualPrompt(target, requestId, revision, {reference, box}, capability) {
    const request = requestEnvelope(target, requestId, revision);
    if (!reference || !validPromptBox(box)) {
        throw new Error('A reference image and valid box are required.');
    }
    validateReferenceSize(reference.width, reference.height, capability);
    if (!(reference.pixels instanceof Uint8Array) || reference.pixels.length !== reference.width * reference.height * 3) {
        throw new Error('Reference pixels must be complete RGB8 data.');
    }
    const image = new PromptReferenceImageT(reference.width, reference.height, PromptReferenceEncoding.RGB8, reference.pixels);
    const region = new VisualPromptBoxT(box.left, box.top, box.right, box.bottom);
    const group = new VisualPromptGroupT('group-1', null, 0, region);
    const packet = new VisualPromptInputsT(1, 0, request, new VisualPromptPayloadT([image], [group]));
    const builder = new Builder();
    const root = packet.pack(builder);
    VisualPromptInputs.finishVisualPromptInputsBuffer(builder, root);
    const bytes = builder.asUint8Array();
    if (bytes.length > capability.maxSerializedBytes) {
        throw new Error('Visual prompt exceeds the target packet size limit.');
    }
    return bytes;
}

export function matchingPromptResult(frame, target, sessionId, request) {
    if (!frame || !target || !sessionId || !request) {
        return false;
    }
    for (const association of frame.layers || []) {
        if (association.payloadType !== 'PromptAssociation'
            || association.inferElementId !== target.infer_id) {
            continue;
        }
        for (const {data} of association.detections || []) {
            if (data.application !== 0 || data.sessionId !== sessionId || data.requestId !== String(request.requestId)
                || data.revision !== String(request.revision) || data.parentId === '0'
                || data.inferenceInstance !== target.inference_instance || data.sourceName !== target.source_name) {
                continue;
            }
            const producer = association.producer;
            if (!producer?.instanceId || !producer.component) {
                continue;
            }
            if (['TPRM', 'VPRM'].includes(request.format) && Array.isArray(data.matches) && data.matches.length === 0) {
                return true;
            }
            if ((frame.layers || []).some(layer => layer.payloadType === 'InstanceSegmentationMasks'
                && layer.inferElementId === association.inferElementId
                && layer.producer?.instanceId === producer.instanceId
                && layer.producer?.component === producer.component
                && (layer.detections || []).some(item => item.type === 'InstanceSegmentationMask'
                    && item.data.parentUuid === data.parentId))) {
                return true;
            }
        }
    }
    return false;
}
