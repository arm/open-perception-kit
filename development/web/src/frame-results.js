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

import {Envelope, ProducerIdentityStatus} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/index.js';
import {FilteredDetectionsT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/filtered-detections.js';
import {BoxDetectionsT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/box-detections.js';
import {ByteBuffer} from 'flatbuffers';
import {WireEnvelope} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/internalfb/wire-envelope.js';
import {_TYPE_REGISTRY} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/registry.js';
import {FrameContextT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/frame-context.js';
import {FrameIdentityT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/frame-identity.js';
import {InferenceRegionT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/inference-region.js';
import {InstanceSegmentationMasksT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/instance-segmentation-masks.js';
import {ObjectEmbeddingsT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/object-embeddings.js';
import {ObjectTracksT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/object-tracks.js';
import {PerformanceMeasurementsT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/performance-measurements.js';
import {GazeMeasurementsT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/gaze-measurements.js';
import {PromptAssociationT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/prompt-association.js';
import {SegmentationMasksT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/segmentation-masks.js';
import {SemanticSegmentationMasksT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/semantic-segmentation-masks.js';
import {maskData} from './mask-data.js';
import {usableEmbedding} from './embedding-data.js';
import {validAudioResult, validAudioWindow} from './audio-data.js';
import {AudioWindowsT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/audio-windows.js';
import {VoiceActivityDetectionsT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/voice-activity-detections.js';
import {TurnDetectionsT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/turn-detections.js';
import {identityData, sampleData, validTrack, validTrace, trackLabel} from './tracking-data.js';
import {TrackTracesT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/track-traces.js';

export const FRAME_RESULTS_ENCODING = 'perception-frame-results+base64';

export class FrameResultsDecodeError extends Error {}

import {imageBox, imagePoint, validImageSpace} from './image-geometry.js';

function text(value) {
    if (value === null || value === undefined) return '';
    if (value instanceof Uint8Array) return new TextDecoder().decode(value);
    return String(value);
}

function identifier(value) {
    return typeof value === 'bigint' ? value.toString() : String(value || 0);
}

function objectData(object) {
    return {
        uuid: identifier(object?.id),
        parentUuid: identifier(object?.parentId),
        creationTsNs: identifier(object?.creationTsNs),
    };
}

function layerData(layer) {
    const producer = layer?.producer;
    return {
        engine: text(layer?.engine),
        model: text(layer?.model),
        tags: text(layer?.tags),
        inferElementId: text(layer?.inferElementId),
        labelFamily: text(layer?.labelFamily),
        compositingMode: text(layer?.compositingMode),
        producer: producer ? {
            instanceId: text(producer.instanceId),
            component: text(producer.component),
            implementation: text(producer.implementation),
        } : null,
    };
}

function layer(payload, payloadType, detections) {
    return {
        ...layerData(payload.layer),
        payloadType,
        payload,
        count: detections.length,
        status: detections.length ? 'available' : 'empty',
        detections,
    };
}

function boxData(item) {
    const geometry = imageBox(item.box);
    return {
        ...objectData(item.object),
        x: Number(item.box?.x ?? 0),
        y: Number(item.box?.y ?? 0),
        width: Number(item.box?.width ?? 0),
        height: Number(item.box?.height ?? 0),
        ...geometry,
        spatialValid: geometry !== null,
        confidence: item.confidence,
        classId: item.classId,
        text: text(item.text),
    };
}

function candidateData(candidate) {
    return {
        confidence: candidate.confidence,
        classId: candidate.classId,
        text: text(candidate.text),
    };
}

function addPayloadLayers(envelope, payloadType, name, mapper, layers) {
    for (const payload of envelope.for_each(payloadType)) {
        try {
            layers.push(layer(payload, name, mapper(payload)));
        } catch {
            layers.push({...layer(payload, name, []), status: 'invalid'});
        }
    }
}

const classificationMappers = new Map([
    ['Classifications', payload => payload.classifications.map(item => ({type: 'Classification', data: {
        ...objectData(item.object), candidates: item.candidates.map(candidateData), labelSet: text(item.labelSet),
        kind: item.kind, subjectUuid: item.subjectId == null ? null : identifier(item.subjectId),
        observedImage: observedImageData(item.observedImage),
    }}))],
    ['CameraContacts', payload => payload.contacts.map(item => ({type: 'CameraContact', data: {
        ...objectData(item.object), subjectUuid: item.subjectId == null ? null : identifier(item.subjectId),
        result: item.result ? {inContact: item.result.inContact, modelClassIndex: item.result.modelClassIndex,
            confidence: item.result.confidence} : null,
    }}))],
    ['PersonPresences', payload => payload.presences.map(item => ({type: 'PersonClassification', data: {
        ...objectData(item.object),
        observedImage: observedImageData(item.observedImage),
        result: item.result ? {personPresent: item.result.personPresent,
            yesScore: item.result.yesScore, noScore: item.result.noScore} : null,
        subjectUuid: item.subjectId == null ? null : identifier(item.subjectId),
    }}))],
]);
classificationMappers.set('ScopedPersonPresences', classificationMappers.get('PersonPresences'));

function observedImageData(space) {
    return space == null ? null : {frameId: identifier(space.frameId), frameWidth: space.width, frameHeight: space.height,
        x: space.originX, y: space.originY, width: space.extentWidth, height: space.extentHeight,
        spatialValid: validImageSpace(space)};
}

function addClassificationLayers(packet, layers) {
    // These were one root before the split. Preserve their relative publication
    // order using generated wire/registry APIs; do not sort by model or timestamp.
    const wire = WireEnvelope.getRootAsWireEnvelope(new ByteBuffer(packet));
    for (let index = 0; index < wire.payloadsLength(); index++) {
        const entry = wire.payloads(index);
        const info = entry && _TYPE_REGISTRY.get(entry.id());
        const mapper = classificationMappers.get(info?.root_type);
        if (!mapper) continue;
        const blob = entry.blobArray();
        if (!blob) continue;
        let payload;
        try {
            const copy = new Uint8Array(blob);
            if (info.verify && !info.verify(copy)) continue;
            payload = info.decode(copy);
        } catch {
            continue; // Same malformed-known-payload policy as Envelope.for_each.
        }
        try {
            layers.push(layer(payload, info.root_type, mapper(payload)));
        } catch {
            layers.push({...layer(payload, info.root_type, []), status: 'invalid'});
        }
    }
}

function decodeBase64(value) {
    if (typeof value !== 'string' || !value || value.length % 4 !== 0) {
        throw new FrameResultsDecodeError('missing or invalid frame_results_packet_b64');
    }
    if (!/^[A-Za-z0-9+/]*={0,2}$/.test(value)) {
        throw new FrameResultsDecodeError('invalid frame_results_packet_b64');
    }
    let decoded;
    try {
        decoded = atob(value);
    } catch (error) {
        throw new FrameResultsDecodeError('invalid frame_results_packet_b64', {cause: error});
    }
    // Instance payloads contain several full-frame masks; avoid an iterator/callback per byte.
    const bytes = new Uint8Array(decoded.length);
    for (let index = 0; index < decoded.length; index++) bytes[index] = decoded.charCodeAt(index);
    return bytes;
}

export function decodeFrameResultsMessage(message) {
    if (message?.frame_results_encoding !== FRAME_RESULTS_ENCODING) {
        throw new FrameResultsDecodeError(
            `unsupported frame_results_encoding: ${String(message?.frame_results_encoding)}`,
        );
    }

    const packet = decodeBase64(message.frame_results_packet_b64);
    const envelope = new Envelope(packet);
    if (!envelope.valid()) {
        throw new FrameResultsDecodeError(
            `invalid frame results packet: ${envelope.error() || 'unknown error'}`,
        );
    }
    const producerIdentity = envelope.producerIdentity();
    if (![ProducerIdentityStatus.ExactMatch, ProducerIdentityStatus.CompatibleMatch].includes(producerIdentity)) {
        throw new FrameResultsDecodeError(
            `incompatible frame results producer identity: ${producerIdentity}`,
        );
    }

    // Typed iteration skips malformed blobs; count wire roots as well so a
    // malformed duplicate cannot disguise an ambiguous transport identity.
    const wire = WireEnvelope.getRootAsWireEnvelope(new ByteBuffer(packet));
    let identityCount = 0;
    for (let index = 0; index < wire.payloadsLength(); index++) {
        const entry = wire.payloads(index);
        if (entry && _TYPE_REGISTRY.get(entry.id())?.root_type === 'FrameIdentity') identityCount++;
    }
    const identities = [...envelope.for_each(FrameIdentityT)];
    if (identityCount > 1 || identities.length !== identityCount ||
        (identityCount === 1 && identities[0].frameId == null)) {
        throw new FrameResultsDecodeError('invalid FrameIdentity: expected one root with a frame_id');
    }
    const frameId = identityCount ? identities[0].frameId.toString() : null;
    // Keep the numeric compatibility field only when it is exact. Consumers
    // needing uint64 identity use frame_results.frame_id, never the JSON mirror.
    const frameCounter = frameId === null ? message.frame_counter : Number(frameId);
    const layers = [];
    const performance = [];
    const exclusions = Array.from(envelope.for_each(FilteredDetectionsT));

    addPayloadLayers(envelope, AudioWindowsT, 'AudioWindows', payload => payload.windows.map(item => ({
        type: 'AudioWindow', data: {...objectData(item.object),
            sourceId: text(item.sourceId), sessionId: text(item.sessionId),
            segmentIndex: identifier(item.segmentIndex), sampleRateHz: item.sampleRateHz,
            windowStartSample: identifier(item.windowStartSample), windowEndSample: identifier(item.windowEndSample),
            windowStartTsNs: item.windowStartTsNs == null ? null : identifier(item.windowStartTsNs),
            windowEndTsNs: item.windowEndTsNs == null ? null : identifier(item.windowEndTsNs),
            discontinuity: item.discontinuity},
    })), layers);

    addPayloadLayers(envelope, FrameContextT, 'FrameContext', (payload) => {
        const detections = [];
        if (payload.video) {
            detections.push({
                type: 'VideoFrame',
                data: {
                    ...objectData(payload.video.object),
                    originalWidth: Number(payload.video.originalWidth),
                    originalHeight: Number(payload.video.originalHeight),
                    presentationTsNs: payload.video.presentationTsNs === null ? null : identifier(payload.video.presentationTsNs),
                },
            });
        }
        if (payload.audio) {
            const audio = payload.audio;
            detections.push({type: 'AudioFrame', data: {...objectData(audio.object),
                originalChannels: identifier(audio.originalChannels), originalFrequency: identifier(audio.originalFrequency),
                originalSampleCount: identifier(audio.originalSampleCount), cutLeftSampleCount: identifier(audio.cutLeftSampleCount),
                cutRightSampleCount: identifier(audio.cutRightSampleCount),
                presentationTsNs: audio.presentationTsNs == null ? null : identifier(audio.presentationTsNs)}});
        }
        return detections;
    }, layers);

    addPayloadLayers(envelope, BoxDetectionsT, 'BoxDetections', (payload) =>
        payload.detections.map((item) => ({type: 'Rect', data: boxData(item)})), layers);

    addPayloadLayers(envelope, InferenceRegionT, 'InferenceRegion', payload => [{
        type: 'InferenceRegion', data: {
            explicitlyConfigured: payload.explicitlyConfigured,
            frameId: identifier(payload.space?.frameId),
            frameWidth: payload.space?.width, frameHeight: payload.space?.height,
            x: payload.space?.originX, y: payload.space?.originY,
            width: payload.space?.extentWidth, height: payload.space?.extentHeight,
            spatialValid: validImageSpace(payload.space),
        },
    }], layers);

    addPayloadLayers(envelope, ObjectTracksT, 'ObjectTracks', (payload) =>
        payload.tracks.map((item) => {
            const trackingValid = validTrack(item);
            return {
                type: 'Rect',
                data: {
                    ...boxData(item),
                    sourceId: item.sourceId == null ? null : identifier(item.sourceId),
                    sourceFrameIndex: item.sourceFrameIndex == null ? null : identifier(item.sourceFrameIndex),
                    identity: identityData(item.identity),
                    sample: sampleData(item.sample), association: item.association,
                    sourceConfidence: item.sourceConfidence,
                    confidence: item.sourceConfidence,
                    displayText: trackLabel(item, payload.displayIdentity),
                    trackingValid, spatialValid: trackingValid,
                },
            };
        }), layers);

    addClassificationLayers(packet, layers);

    addPayloadLayers(envelope, GazeMeasurementsT, 'GazeMeasurements', (payload) =>
        payload.measurements.map((item) => ({
            type: 'GazeMeasurement',
            data: {
                ...objectData(item.object),
                subjectUuid: item.subjectId == null ? null : identifier(item.subjectId),
                confidence: item.confidence,
                angles: item.angles ? {yawDegrees: item.angles.yawDegrees,
                    pitchDegrees: item.angles.pitchDegrees} : null,
            },
        })), layers);

    addPayloadLayers(envelope, TrackTracesT, 'TrackTraces', (payload) =>
        payload.traces.map((item) => ({
            type: 'TrackTrace',
            data: {
                ...objectData(item.object),
                identity: identityData(item.identity),
                trackingValid: validTrace(item),
                spatialValid: validImageSpace(item.space),
                frameWidth: item.space?.width,
                frameHeight: item.space?.height,
                points: validImageSpace(item.space) ? item.points.map(point =>
                    point && Number.isFinite(point.x) && Number.isFinite(point.y)
                        ? {...imagePoint(point.x, point.y, item.space), sample: sampleData(point.sample)} : null) : [],
            },
        })), layers);

    for (const [root, type] of [[SegmentationMasksT, 'SegmentationMask'],
        [SemanticSegmentationMasksT, 'SemanticSegmentationMask'], [InstanceSegmentationMasksT, 'InstanceSegmentationMask']]) {
        addPayloadLayers(envelope, root, type + 's', payload => payload.masks.map(item => ({
            type, data: {...objectData(item?.object), ...maskData(item)},
        })), layers);
    }

    addPayloadLayers(envelope, PromptAssociationT, 'PromptAssociation', (payload) => [{
        type: 'PromptAssociation',
        data: {
            sessionId: text(payload.sessionId),
            requestId: identifier(payload.request?.requestId),
            revision: identifier(payload.request?.revision),
            inferenceInstance: text(payload.request?.destination?.inferenceInstance),
            sourceName: text(payload.request?.destination?.sourceName),
            application: payload.request?.application,
            parentId: identifier(payload.parentId),
            matches: (payload.matches || []).map(match => ({objectId: identifier(match.objectId), groupId: text(match.groupId)})),
        },
    }], layers);

    addPayloadLayers(envelope, ObjectEmbeddingsT, 'ObjectEmbeddings', (payload) =>
        payload.embeddings.map((item) => {
            const data = {...objectData(item?.object), values: [...(item?.values || [])],
                space: item?.space ? {id: text(item.space.id), dimensions: item.space.dimensions, metric: item.space.metric} : null,
                subjectUuid: item?.subjectId == null ? null : identifier(item.subjectId)};
            return {type: 'ObjectEmbedding', data: {...data, usable: usableEmbedding(data)}};
        }), layers);

    for (const [root, name, probability, decision] of [
        [VoiceActivityDetectionsT, 'VoiceActivityDetection', 'speechProbability', 'speechActive'],
        [TurnDetectionsT, 'TurnDetection', 'turnProbability', 'turnComplete'],
    ]) {
        addPayloadLayers(envelope, root, name + 's', payload => payload.detections.map(item => {
            const data = {...objectData(item.object), [probability]: item[probability], [decision]: item[decision],
                windowStartSample: identifier(item.windowStartSample), windowEndSample: identifier(item.windowEndSample),
                windowStartTsNs: item.windowStartTsNs == null ? null : identifier(item.windowStartTsNs),
                windowEndTsNs: item.windowEndTsNs == null ? null : identifier(item.windowEndTsNs), discontinuity: item.discontinuity};
            return {type: name, data: {...data, usable: validAudioResult(data, probability, decision)}};
        }), layers);
    }

    for (const payload of envelope.for_each(PerformanceMeasurementsT)) {
        const data = {
            pixelFormat: text(payload.pixelFormat),
            producer: layerData({producer: payload.producer}).producer,
            timings: payload.timings.filter(Boolean).map(timing => ({
                scopeId: text(timing.scopeId), name: text(timing.name), meanMs: timing.meanMs, p95Ms: timing.p95Ms,
            })),
            frameRate: payload.frameRate ? {fps: payload.frameRate.fps} : null,
        };
        performance.push(data);
        layers.push({...layer(payload, 'PerformanceMeasurements', [{type: 'PerformanceMeasurements', data}]),
            producer: data.producer});
    }

    // Resolve packet-local observation references before retaining or displaying results.
    const subjects = new Map();
    const videoFrames = new Map();
    for (const output of layers) for (const item of output.detections) {
        if (!['AudioWindow', 'AudioFrame', 'VideoFrame', 'Rect'].includes(item.type)) continue;
        if (!item.data.uuid || item.data.uuid === '0') continue;
        if (!subjects.has(item.data.uuid)) subjects.set(item.data.uuid, []);
        subjects.get(item.data.uuid).push(item);
        if (item.type === 'VideoFrame') {
            if (!videoFrames.has(item.data.uuid)) videoFrames.set(item.data.uuid, []);
            videoFrames.get(item.data.uuid).push(item);
        }
    }
    for (const candidates of subjects.values()) {
        if (candidates.length > 1) for (const item of candidates)
            if (item.type === 'AudioWindow') item.data.ambiguousSubject = true;
    }
    const regionProducers = new Map();
    for (const output of layers.filter(output => output.payloadType === 'InferenceRegion')) {
        const producer = output.producer?.instanceId;
        regionProducers.set(producer, (regionProducers.get(producer) || 0) + 1);
    }
    for (const output of layers) for (const item of output.detections) {
        if (item.type === 'InferenceRegion') {
            const data = item.data;
            const candidates = videoFrames.get(data.frameId) || [];
            const frame = candidates.length === 1 && candidates[0].type === 'VideoFrame' ? candidates[0].data : null;
            data.spatialValid = Boolean(data.spatialValid && typeof data.explicitlyConfigured === 'boolean'
                && output.producer?.instanceId && output.producer?.component === 'gstreamer/opkinfer'
                && regionProducers.get(output.producer.instanceId) === 1
                && frame && frame.originalWidth === data.frameWidth && frame.originalHeight === data.frameHeight
                && [data.x, data.y, data.width, data.height].every(Number.isInteger)
                && (data.explicitlyConfigured || data.x === 0 && data.y === 0
                    && data.width === data.frameWidth && data.height === data.frameHeight));
            if (!data.spatialValid) output.status = 'invalid';
        }
        if (!['Classification', 'PersonClassification'].includes(item.type)) continue;
        const observed = item.data.observedImage;
        if (observed) {
            const frames = videoFrames.get(observed.frameId) || [];
            observed.spatialValid = Boolean(observed.spatialValid && (!frames.length || frames.length === 1
                && frames[0].type === 'VideoFrame' && frames[0].data.originalWidth === observed.frameWidth
                && frames[0].data.originalHeight === observed.frameHeight));
        }
        if (item.data.subjectUuid == null) continue;
        const candidates = subjects.get(item.data.subjectUuid) || [];
        const subject = candidates.length === 1 ? candidates[0] : null;
        const valid = subject?.type === 'AudioWindow' ? item.type === 'Classification' && validAudioWindow(subject.data)
            : subject?.type === 'VideoFrame' ? subject.data.originalWidth > 0 && subject.data.originalHeight > 0
                : subject?.type === 'Rect' && subject.data.spatialValid && subject.data.trackingValid !== false;
        item.data.subject = subject ? {type: subject.type, data: subject.data, valid: Boolean(valid)} : null;
    }
    return {
        frame_counter: Number.isSafeInteger(frameCounter) ? frameCounter : undefined,
        frame_results: {
            frame_id: frameId, layers, performance,
            exclusions: exclusions.map(record => ({
                source: text(record.sourceProducer), payloadType: text(record.sourcePayloadType),
                ids: record.filteredObjectIds.map(identifier),
            })),
            unsupportedPayloadCount: envelope.size() - layers.length - identityCount - exclusions.length,
        },
    };
}
