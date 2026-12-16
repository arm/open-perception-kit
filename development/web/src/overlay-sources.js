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

import {State, trackKey} from './tracking-data.js';
export {trackKey};

const SOURCE_FIELDS = [
    'payloadType', 'engine', 'model', 'inferElementId', 'labelFamily',
    'producerInstanceId', 'producerComponent', 'producerImplementation',
];
const SOURCE_FIELD_LABELS = {
    payloadType: 'Payload type', engine: 'Engine', model: 'Model',
    inferElementId: 'Inference element', labelFamily: 'Label family',
    producerInstanceId: 'Producer instance', producerComponent: 'Component', producerImplementation: 'Implementation',
};

export function outputSource(layer) {
    return {
        payloadType: layer.payloadType || '',
        engine: layer.engine || '',
        model: layer.model || '',
        inferElementId: layer.inferElementId || '',
        labelFamily: layer.labelFamily || '',
        producerInstanceId: layer.producer?.instanceId || '',
        producerComponent: layer.producer?.component || '',
        producerImplementation: layer.producer?.implementation || '',
    };
}

export function sourceKey(source) {
    return JSON.stringify(SOURCE_FIELDS.map((field) => source[field]));
}

export function validSource(source) {
    return SOURCE_FIELDS.every((field) => typeof source?.[field] === 'string') && source.payloadType.length > 0;
}

export function copySource(source) {
    return Object.fromEntries(SOURCE_FIELDS.map(field => [field, source[field]]));
}

// Relationship identity is deliberately independent of model, engine, label
// family and the full selector used to persist a user's source choice.
export function producerKey(source) {
    return source.producerInstanceId
        ? JSON.stringify([source.producerComponent, source.producerInstanceId]) : null;
}

export function objectId(value) {
    return value == null || String(value) === '0' ? '' : String(value);
}

export function sourceLabel(source) {
    if (source.payloadType === 'PerformanceMeasurements') return 'Pipeline performance';
    return source.model || source.producerImplementation || source.producerInstanceId
        || source.inferElementId || source.producerComponent || 'Unspecified source';
}

export function sourceDetails(source) {
    return SOURCE_FIELDS.map((field) => [SOURCE_FIELD_LABELS[field], source[field] || 'Not provided']);
}

// Labels are presentation only. Group by the unchanged full source key first.
export function sourceLabels(sources, groupByPayload = true) {
    const groups = new Map();
    for (const source of new Map([...sources].map((source) => [sourceKey(source), source])).values()) {
        const groupKey = JSON.stringify([groupByPayload ? source.payloadType : '', sourceLabel(source)]);
        if (!groups.has(groupKey)) groups.set(groupKey, []);
        groups.get(groupKey).push(source);
    }
    const labels = new Map();
    for (const group of groups.values()) {
        if (group.length === 1) {
            labels.set(sourceKey(group[0]), sourceLabel(group[0]));
            continue;
        }
        const fields = SOURCE_FIELDS.filter((field) => new Set(group.map((source) => source[field])).size > 1);
        const qualify = (source, selected) => selected.map((field) =>
            source[field] || `${SOURCE_FIELD_LABELS[field]} not provided`).join(' · ');
        // The identity has a fixed, small field set. Try the fewest qualifiers,
        // then the shortest text, so a short engine name beats a long instance ID.
        const choices = [[]];
        for (const field of fields) choices.push(...choices.map((choice) => [...choice, field]));
        const length = (choice) => group.reduce((total, source) => total + qualify(source, choice).length, 0);
        choices.sort((a, b) => a.length - b.length || length(a) - length(b));
        const choice = choices.find((candidate) => new Set(group.map((source) => qualify(source, candidate))).size === group.length);
        for (const source of group) {
            // Labelled JSON is a last resort for metadata containing ambiguous delimiters.
            const qualifier = choice ? qualify(source, choice)
                : JSON.stringify(Object.fromEntries(fields.map((field) => [SOURCE_FIELD_LABELS[field], source[field]])));
            labels.set(sourceKey(source), `${sourceLabel(source)} (${qualifier})`);
        }
    }
    return labels;
}

// Identical provenance denotes one output, including repeated payloads from crop loops.
// Never use array positions or per-frame object IDs as persistent source identities.
export function collectOutputs(frame) {
    const outputs = new Map();
    for (const layer of frame?.layers || []) {
        if (!layer.payloadType || layer.payloadType === 'FrameContext') continue;
        const source = outputSource(layer);
        const key = sourceKey(source);
        if (!outputs.has(key)) outputs.set(key, {key, source, layers: []});
        outputs.get(key).layers.push(layer);
    }
    return outputs;
}

function append(index, key, value) {
    if (!key) return;
    if (!index.has(key)) index.set(key, []);
    index.get(key).push(value);
}

// Build once when a metadata frame arrives. Candidate arrays preserve ambiguity;
// plugins must not pick an arbitrary first object or trajectory.
export function indexFrame(frame, showExcluded = false) {
    const outputs = collectOutputs(frame);
    const index = {frame, outputs, byPayload: new Map(), byProducer: new Map(), objects: new Map(), byTrack: new Map()};
    // Source observations also participate in subject-ID uniqueness, even when
    // a renderer only accepts box/track subjects.
    for (const layer of frame?.layers || []) {
        if (layer.payloadType !== 'FrameContext') continue;
        const source = outputSource(layer);
        for (const item of layer.detections || []) {
            if (item?.data) append(index.objects, objectId(item.data.uuid), {...item, layer, source});
        }
    }
    for (const output of outputs.values()) {
        append(index.byPayload, output.source.payloadType, output);
        append(index.byProducer, producerKey(output.source), output);
        output.items = [];
        for (const layer of output.layers) {
            for (const item of layer.detections || []) {
                if (!item?.data) continue;
                const entry = {...item, layer, source: output.source};
                output.items.push(entry);
                append(index.objects, objectId(item.data.uuid), entry);
                append(index.byTrack, trackKey(item.data.identity), entry);
            }
        }
    }
    if (frame?.exclusions?.length) applyExclusions(index, frame.exclusions, showExcluded);
    return index;
}

function applyExclusions(index, exclusions, showExcluded) {
    const hidden = new Set();
    for (const {source, payloadType, ids} of exclusions) {
        for (const id of ids) {
            for (const item of index.objects.get(id) || []) {
                if (item.source.producerInstanceId === source &&
                    payloadType === 'open_perception_kit.metadata.' + item.source.payloadType) hidden.add(item);
            }
        }
    }
    function hiddenSubject(id, types) {
        const matches = (index.objects.get(id) || []).filter(item => types.includes(item.source.payloadType));
        return matches.length === 1 && hidden.has(matches[0]);
    }
    for (const output of index.byPayload.get('ObjectTracks') || []) {
        for (const item of output.items) {
            if (item.data.trackingValid && item.data.sample.state === State.Observed &&
                hiddenSubject(item.data.sourceId, ['BoxDetections'])) hidden.add(item);
        }
    }
    for (const output of index.outputs.values()) {
        for (const item of output.items) {
            const subjectCanBeDetection = !['Classification', 'PersonClassification'].includes(item.type)
                || item.data.subject?.type === 'Rect';
            if (item.data.subjectUuid != null && subjectCanBeDetection &&
                hiddenSubject(item.data.subjectUuid, ['BoxDetections', 'ObjectTracks']))
                hidden.add(item);
            if (item.type === 'TrackTrace') {
                const tracks = (index.byTrack.get(trackKey(item.data.identity)) || [])
                    .filter(link => link.source.payloadType === 'ObjectTracks');
                if (tracks.length === 1 && hidden.has(tracks[0])) hidden.add(item);
            }
        }
        if (!showExcluded) output.items = output.items.filter(item => !hidden.has(item));
    }
    if (showExcluded) {
        for (const item of hidden) item.data = {...item.data, excluded: true};
    }
}
