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

import {Builder, ByteBuffer} from 'flatbuffers';
import {Envelope, OPEN_PERCEPTION_KIT_NAME, OPEN_PERCEPTION_KIT_VERSION, external_key} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/index.js';
import {WireEnvelope, WireEnvelopeT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/internalfb/wire-envelope.js';
import {BitmapDataT, BoundingBoxT, LayerInfoT, ObjectMetaT, ProducerInfoT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata.js';
import {FilteredDetectionsT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/filtered-detections.js';
import {BoxDetectionT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/box-detection.js';
import {BoxDetectionsT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/box-detections.js';
import {ClassificationCandidateT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/classification-candidate.js';
import {ClassificationT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/classification.js';
import {ClassificationKind} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/classification-kind.js';
import {ClassificationsT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/classifications.js';
import {CameraContactsT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/camera-contacts.js';
import {CameraContactT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/camera-contact.js';
import {CameraContactResultT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/camera-contact-result.js';
import {PersonPresencesT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/person-presences.js';
import {ScopedPersonPresencesT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/scoped-person-presences.js';
import {PersonPresenceT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/person-presence.js';
import {PersonPresenceResultT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/person-presence-result.js';
import {FrameContextT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/frame-context.js';
import {FrameIdentityT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/frame-identity.js';
import {InferenceRegionT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/inference-region.js';
import {InstanceSegmentationMaskT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/instance-segmentation-mask.js';
import {InstanceSegmentationMasksT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/instance-segmentation-masks.js';
import {AudioFrameContextT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/audio-frame-context.js';
import {AudioWindowT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/audio-window.js';
import {AudioWindowsT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/audio-windows.js';
import {validCandidate, validEmptyClassification, validClassificationContext} from '../src/classification-results.js';
import {validAudioWindow} from '../src/audio-data.js';
import {ObjectTrackT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/object-track.js';
import {TrackIdentityT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/track-identity.js';
import {TrackingSampleT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/tracking-sample.js';
import {TrackTracePointT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/track-trace-point.js';
import {TrackAssociationT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/track-association.js';
import {State, Clock, Kind, trackLabel} from '../src/tracking-data.js';
import {ObjectTracksT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/object-tracks.js';
import {PerformanceMeasurementsT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/performance-measurements.js';
import {FrameRateT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/frame-rate.js';
import {ScopeTimingT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/scope-timing.js';
import {ImageSpaceT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/image-space.js';
import {CoordinateUnits} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/coordinate-units.js';
import {GazeAnglesT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/gaze-angles.js';
import {GazeMeasurementT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/gaze-measurement.js';
import {GazeMeasurementsT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/gaze-measurements.js';
import {SegmentationMaskT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/segmentation-mask.js';
import {SegmentationMasksT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/segmentation-masks.js';
import {SemanticSegmentationMaskT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/semantic-segmentation-mask.js';
import {SemanticSegmentationMasksT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/semantic-segmentation-masks.js';
import {BitmapEncoding, OpacityMeaning, validMask, maskData} from '../src/mask-data.js';
import {ObjectEmbeddingT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/object-embedding.js';
import {ObjectEmbeddingsT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/object-embeddings.js';
import {EmbeddingSpaceT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/embedding-space.js';
import {EmbeddingMetric} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/embedding-metric.js';
import {TrackTraceT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/track-trace.js';
import {TrackTracesT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/track-traces.js';
import {TurnDetectionT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/turn-detection.js';
import {TurnDetectionsT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/turn-detections.js';
import {VideoFrameContextT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/video-frame-context.js';
import {VoiceActivityDetectionT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/voice-activity-detection.js';
import {VoiceActivityDetectionsT} from '../../../generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/voice-activity-detections.js';
import {decodeFrameResultsMessage, FRAME_RESULTS_ENCODING, FrameResultsDecodeError} from '../src/frame-results.js';
import {findVideoFrame} from '../src/overlay-drawing.js';
import {createCoordinateMapper} from '../src/overlay-drawing.js';
import {collectOutputs, indexFrame, outputSource} from '../src/overlay-sources.js';
import {createOverlay, loadOverlays, saveOverlays} from '../src/overlays.js';
import {resolveOverlay} from '../src/overlay-features.js';
import {render, select} from './overlay-test-utils.mjs';

function layer() {
    return new LayerInfoT(
        'engine',
        'model',
        '',
        'infer',
        'labels',
        '',
        new ProducerInfoT('infer/parser', 'opk-std-ops/GenericPostprocess', 'FixtureParser'),
    );
}

test('frame identity roundtrips exact uint64 without becoming an observation layer', () => {
    for (const frameId of [0n, 9007199254740993n, 18446744073709551615n]) {
        const envelope = new Envelope();
        envelope.add(new FrameIdentityT(1, 0, frameId));
        envelope.add(new BoxDetectionsT(1, 0, layer(), []));
        const decoded = decodeFrameResultsMessage({frame_counter: 42,
            frame_results_encoding: FRAME_RESULTS_ENCODING,
            frame_results_packet_b64: Buffer.from(envelope.serialize()).toString('base64')});
        assert.equal(decoded.frame_results.frame_id, frameId.toString());
        assert.equal(decoded.frame_counter, frameId === 0n ? 0 : undefined);
        assert.deepEqual(decoded.frame_results.layers.map(item => item.payloadType), ['BoxDetections']);
        assert.equal(decoded.frame_results.unsupportedPayloadCount, 0);
    }
});

test('absent frame identity is unavailable, not zero or the legacy wrapper counter', () => {
    for (const frameCounter of [undefined, null, 0, 42]) {
        const decoded = decodeFrameResultsMessage({frame_counter: frameCounter,
            frame_results_encoding: FRAME_RESULTS_ENCODING,
            frame_results_packet_b64: encodedFixture()});
        assert.equal(decoded.frame_results.frame_id, null);
        assert.equal(decoded.frame_counter, frameCounter ?? undefined);
        assert.equal(decoded.frame_results.unsupportedPayloadCount, 0);
    }
});

test('duplicate frame identities and present roots without an ID reject the packet', () => {
    for (const ids of [[0n, 0n], [0n, 1n], [null], [0n, null], [null, 0n]]) {
        const envelope = new Envelope();
        for (const frameId of ids) envelope.add(new FrameIdentityT(1, 0, frameId));
        assert.throws(() => decodeFrameResultsMessage({frame_counter: 42,
            frame_results_encoding: FRAME_RESULTS_ENCODING,
            frame_results_packet_b64: Buffer.from(envelope.serialize()).toString('base64')}),
        FrameResultsDecodeError);
    }
});

test('malformed frame identity cannot hide a root or a duplicate behind typed iteration', () => {
    for (const count of [1, 2]) {
        const envelope = new Envelope();
        for (let index = 0; index < count; index++) envelope.add(new FrameIdentityT(1, 0, 0n));
        const wire = WireEnvelope.getRootAsWireEnvelope(new ByteBuffer(envelope.serialize())).unpack();
        wire.payloads[0].blob = [0, 0, 0, 0];
        const builder = new Builder(1024);
        WireEnvelope.finishWireEnvelopeBuffer(builder, wire.pack(builder));
        assert.throws(() => decodeFrameResultsMessage({frame_results_encoding: FRAME_RESULTS_ENCODING,
            frame_results_packet_b64: Buffer.from(builder.asUint8Array()).toString('base64')}),
        FrameResultsDecodeError);
    }
});

test('inference region decoding supplies only validated unique geometry to the ROI overlay', () => {
    const source = new FrameContextT();
    source.video = new VideoFrameContextT();
    source.video.object = new ObjectMetaT(7n);
    source.video.originalWidth = 65n;
    source.video.originalHeight = 47n;
    const region = new InferenceRegionT();
    region.layer = layer();
    region.layer.producer = new ProducerInfoT('infer', 'gstreamer/opkinfer', 'inference-region');
    region.space = new ImageSpaceT(7n, 65, 47, 0, 0, 65, 47);
    const inspect = (...payloads) => {
        const envelope = new Envelope();
        for (const payload of payloads) envelope.add(payload);
        return decodeFrameResultsMessage({frame_results_encoding: FRAME_RESULTS_ENCODING,
            frame_results_packet_b64: Buffer.from(envelope.serialize()).toString('base64')}).frame_results;
    };
    for (const configured of [null, false, true]) {
        region.explicitlyConfigured = configured;
        const result = inspect(source, region);
        const output = result.layers.find(item => item.payloadType === 'InferenceRegion');
        assert.equal(output.detections[0].data.explicitlyConfigured, configured);
        assert.equal(output.detections[0].data.spatialValid, configured !== null);
        assert.equal(output.status, configured === null ? 'invalid' : 'available');
        assert.equal(output.detections[0].type, 'InferenceRegion');
        assert.equal(result.unsupportedPayloadCount, 0);
        const overlay = createOverlay('inference-region', outputSource(output));
        const resolved = resolveOverlay(indexFrame(result), overlay, {displayedFrameMatched: true});
        assert.equal(resolved.state, configured === null ? 'unsupported' : 'ready');
        assert.equal(resolved.items.length, configured === null ? 0 : 1);
    }
    const unrelated = new FrameContextT();
    unrelated.video = new VideoFrameContextT(new ObjectMetaT(99n), 100n, 100n);
    const valid = inspect(unrelated, source, region);
    const overlay = createOverlay('inference-region', outputSource(valid.layers.at(-1)));
    assert.equal(resolveOverlay(indexFrame(valid), overlay, {displayedFrameMatched: true}).items[0].data.frameWidth, 65);
    const sameProducer = new InferenceRegionT();
    sameProducer.layer = layer();
    sameProducer.layer.inferElementId = 'different-infer-id';
    sameProducer.layer.producer = new ProducerInfoT('infer', 'gstreamer/opkinfer', 'inference-region');
    sameProducer.space = region.space;
    sameProducer.explicitlyConfigured = true;
    for (const payloads of [[region], [source, source, region], [source, region, region], [source, region, sameProducer]]) {
        const invalid = inspect(...payloads);
        assert.ok(invalid.layers.filter(item => item.payloadType === 'InferenceRegion').every(item => item.status === 'invalid'));
        assert.equal(resolveOverlay(indexFrame(invalid), overlay, {displayedFrameMatched: true}).items.length, 0);
    }
    region.space.originX = .5;
    assert.equal(inspect(source, region).layers.at(-1).status, 'invalid');
});

test('frame references are typed but assessment subjects reject cross-type duplicate IDs', () => {
    const source = new FrameContextT();
    source.video = new VideoFrameContextT();
    source.video.object = new ObjectMetaT(7n);
    source.video.originalWidth = 640n;
    source.video.originalHeight = 480n;
    const region = new InferenceRegionT();
    region.layer = layer();
    region.layer.producer = new ProducerInfoT('actual/@region', 'gstreamer/opkinfer');
    region.space = new ImageSpaceT(7n, 640, 480, 10, 20, 100, 50);
    region.explicitlyConfigured = true;
    const audio = new FrameContextT();
    audio.audio = new AudioFrameContextT();
    audio.audio.object = new ObjectMetaT(7n);
    const box = new BoxDetectionT();
    box.object = new ObjectMetaT(7n);
    box.box = new BoundingBoxT(0, 0, 10, 10, new ImageSpaceT(7n, 640, 480, 0, 0, 640, 480), CoordinateUnits.Pixels);
    for (const Root of [PersonPresencesT, ScopedPersonPresencesT]) {
        for (const collision of [audio, new BoxDetectionsT(1, 0, layer(), [box]), source]) {
            const presence = new PersonPresenceT(null, new PersonPresenceResultT(false), 7n, region.space);
            const envelope = new Envelope();
            for (const payload of [source, collision, region, new Root(1, 0, layer(), [presence])]) envelope.add(payload);
            const frame = decodeFrameResultsMessage({frame_results_encoding: FRAME_RESULTS_ENCODING,
                frame_results_packet_b64: Buffer.from(envelope.serialize()).toString('base64')}).frame_results;
            const configuration = frame.layers.find(item => item.payloadType === 'InferenceRegion').detections[0].data;
            const assessment = frame.layers.at(-1).detections[0].data;
            assert.equal(configuration.spatialValid, collision !== source);
            assert.equal(assessment.observedImage.spatialValid, collision !== source);
            assert.equal(assessment.subject, null);
            assert.deepEqual(render(frame, [select('classifications', frame.layers.at(-1))]).calls, []);
            assert.equal(resolveOverlay(indexFrame(frame), select('classifications', frame.layers.at(-1))).state, 'partial');
        }
    }
});

test('person verdicts use actual observed coverage, independent of configured ROI and producer aliases', () => {
    const source = new FrameContextT();
    source.video = new VideoFrameContextT();
    source.video.object = new ObjectMetaT(7n);
    source.video.originalWidth = 640n;
    source.video.originalHeight = 480n;
    const region = new InferenceRegionT();
    region.layer = layer();
    region.layer.producer = new ProducerInfoT('actual-element-name', 'gstreamer/opkinfer', 'inference-region');
    region.space = new ImageSpaceT(7n, 640, 480, 20, 40, 200, 120);
    region.explicitlyConfigured = true;
    const presence = new PersonPresenceT(new ObjectMetaT(12n), new PersonPresenceResultT(false, .1, .9), 7n);
    presence.observedImage = new ImageSpaceT(7n, 640, 480, 20, 40, 200, 120);
    const presences = new ScopedPersonPresencesT(1, 0, layer(), [presence]);
    const person = new BoxDetectionT();
    person.object = new ObjectMetaT(88n);
    person.text = 'person';
    person.box = new BoundingBoxT(400, 100, 100, 200,
        new ImageSpaceT(7n, 640, 480, 0, 0, 640, 480), CoordinateUnits.Pixels);
    const boxes = new BoxDetectionsT(1, 0, layer(), [person]);
    const draw = (...payloads) => {
        const envelope = new Envelope();
        for (const payload of payloads) envelope.add(payload);
        const frame = decodeFrameResultsMessage({frame_results_encoding: FRAME_RESULTS_ENCODING,
            frame_results_packet_b64: Buffer.from(envelope.serialize()).toString('base64')}).frame_results;
        const canvas = render(frame, [select('classifications', frame.layers.find(p =>
            ['PersonPresences', 'ScopedPersonPresences'].includes(p.payloadType)))],
            1280, 960);
        for (const call of canvas.calls.filter(call => call.rect))
            assert.ok(canvas.clips.some(bounds => JSON.stringify(bounds) === JSON.stringify(call.rect)),
                'verdict pixels must be clipped to the coverage outline');
        return canvas.calls;
    };
    const calls = draw(source, region, presences, boxes);
    assert.deepEqual(calls[0].rect, [40, 80, 400, 240]);
    assert.equal(calls[1].text, 'NON-PERSON');
    assert.ok(calls[1].x >= 40 && calls[1].x < 440 && calls[1].y >= 80 && calls[1].y < 320);
    assert.deepEqual(draw(source, presences), calls);
    assert.deepEqual(draw(source, region, region, presences), calls);
    assert.deepEqual(draw(source, source, presences), []);
    for (const observed of [null, new ImageSpaceT(7n, 641, 480, 20, 40, 200, 120),
        new ImageSpaceT(7n, 640, 480, -1, 40, 200, 120)]) {
        presence.observedImage = observed;
        assert.deepEqual(draw(source, region, presences), []);
    }
    presence.subjectId = 88n;
    // Documented Python producer-only layer and a different upstream image basis.
    presences.layer = new LayerInfoT();
    presences.layer.producer = new ProducerInfoT('infer/python', 'opk-python-ops/PythonScript', 'test.py');
    person.box = new BoundingBoxT(200, 200, 800, 400,
        new ImageSpaceT(8n, 1280, 960, 0, 0, 1280, 960), CoordinateUnits.Pixels);
    presence.observedImage = new ImageSpaceT(7n, 640, 480, 100, 100, 100, 200);
    const cropped = draw(source, region, presences, boxes);
    assert.deepEqual(cropped[0].rect, [200, 200, 200, 400]);
    assert.equal(cropped[1].text, 'NON-PERSON');
    assert.ok(cropped[1].x >= 200 && cropped[1].x + 10 * 8 <= 400);
    assert.deepEqual(draw(presences, boxes), cropped); // Coverage retains its own basis.
    for (const payloads of [[source, presences], [source, source, region, presences, boxes],
        [source, region, presences, boxes, boxes]]) assert.deepEqual(draw(...payloads), []);
    // Pre-controller full-frame result must not be narrowed by the same element's ROI.
    presence.subjectId = 7n;
    presences.layer = layer();
    presence.observedImage = new ImageSpaceT(7n, 640, 480, 0, 0, 640, 480);
    const full = draw(source, region, presences);
    assert.equal(full.length, 1);
    assert.equal(full[0].text, 'NON-PERSON');
    assert.ok(full[0].x > 500 && full[0].y > 400);
    const legacy = new PersonPresencesT(1, 0, presences.layer, [presence]);
    assert.deepEqual(draw(source, region, legacy), full);
    presence.observedImage = null;
    assert.deepEqual(draw(source, region, legacy), []); // Old wire coverage is unknown, not full-frame.
});

test('image classification panels show assessed coverage and distinguish unknown from invalid', () => {
    const source = new FrameContextT();
    source.video = new VideoFrameContextT();
    source.video.object = new ObjectMetaT(7n);
    source.video.originalWidth = 640n;
    source.video.originalHeight = 480n;
    const item = new ClassificationT();
    item.subjectId = 7n;
    item.kind = ClassificationKind.Categorical;
    item.labelSet = 'test:classes';
    item.candidates = [new ClassificationCandidateT(.9, 1, 'person')];
    item.observedImage = new ImageSpaceT(7n, 640, 480, 20, 40, 100, 200);
    const payload = new ClassificationsT(1, 0, layer(), [item]);
    const draw = () => {
        const packet = new Envelope();
        packet.add(source);
        packet.add(payload);
        const frame = decodeFrameResultsMessage({frame_results_encoding: FRAME_RESULTS_ENCODING,
            frame_results_packet_b64: Buffer.from(packet.serialize()).toString('base64')}).frame_results;
        return render(frame, [select('classifications', frame.layers.find(p => p.payloadType === 'Classifications'))]).calls;
    };
    assert.deepEqual(draw()[0].rect, [20, 40, 100, 200]);
    assert.match(draw().find(call => call.text?.includes('area')).text, /20,40 100x200 of 640x480/);
    item.observedImage = null;
    assert.ok(draw().some(call => call.text?.includes('coverage unknown')));
    item.observedImage = new ImageSpaceT(7n, 640, 480, -1, 40, 100, 200);
    assert.deepEqual(draw(), []);
    item.observedImage = null;
    item.subjectId = null;
    assert.ok(draw().every(call => !call.rect && !call.text?.includes('coverage')));
});

test('performance wire producers remain distinct in live and saved overlay selections', () => {
    const publisher = (id, fps, component = 'opkperformance') => new PerformanceMeasurementsT(
        1, 0, 'BGRA', [], new FrameRateT(fps), new ProducerInfoT(id, component, ''));
    const frame = (...payloads) => {
        const envelope = new Envelope();
        for (const payload of payloads) envelope.add(payload);
        return decodeFrameResultsMessage({frame_results_encoding: FRAME_RESULTS_ENCODING,
            frame_results_packet_b64: Buffer.from(envelope.serialize()).toString('base64')}).frame_results;
    };
    const first = publisher('first', 30), second = publisher('second', 60);
    const decoded = frame(first, second);
    assert.equal(collectOutputs(decoded).size, 2);
    assert.equal(decoded.layers[0].producer.instanceId, 'first');
    const overlay = createOverlay('performance', outputSource(decoded.layers[0]));
    let saved;
    const storage = {getItem: () => saved, setItem: (_key, value) => { saved = value; }};
    assert.equal(saveOverlays(storage, [overlay]), '');
    const restored = loadOverlays(storage).overlays[0];
    const resolved = resolveOverlay(indexFrame(frame(second, first)), restored);
    assert.equal(resolved.state, 'ready');
    assert.equal(resolved.items.length, 1);
    assert.equal(resolved.items[0].data.frameRate.fps, 30);
    for (const replacement of [publisher('replacement', 30), publisher('first', 30, 'other')]) {
        assert.equal(resolveOverlay(indexFrame(frame(second, replacement)), restored).state, 'waiting');
    }
});

function encodedFixture() {
    const envelope = new Envelope();
    envelope.add(new FrameContextT(
        1,
        0,
        layer(),
        new VideoFrameContextT(new ObjectMetaT(10n), 640n, 480n),
    ));
    envelope.add(new BoxDetectionsT(
        1,
        0,
        layer(),
        [new BoxDetectionT(
            new ObjectMetaT(20n, 0n),
            new BoundingBoxT(10, 20, 30, 40, new ImageSpaceT(10n, 640, 480, 0, 0, 640, 480)),
            0.9,
            1,
            'face',
        )],
    ));
    envelope.add(new CameraContactsT(
        1,
        0,
        layer(),
        [new CameraContactT(
            new ObjectMetaT(30n, 20n),
            new CameraContactResultT(true, 0.8, 1), 20n,
        )],
    ));
    envelope.add(new GazeMeasurementsT(
        1,
        0,
        layer(),
        [new GazeMeasurementT(new ObjectMetaT(40n, 999n), 20n, new GazeAnglesT(5, -2), 0.7)],
    ));
    envelope.add(new TrackTracesT(
        1,
        0,
        layer(),
        [new TrackTraceT(new ObjectMetaT(50n), new TrackIdentityT('tracker', 'session', 7n),
            [new TrackTracePointT(1, 2, new TrackingSampleT(1n, 10, Clock.MediaDelta, State.Observed)),
             new TrackTracePointT(3, 4, new TrackingSampleT(2n, 20, Clock.MediaDelta, State.Predicted))],
            new ImageSpaceT(10n, 640, 480, 0, 0, 640, 480))],
    ));
    envelope.add(new PerformanceMeasurementsT(1, 0, null, [], new FrameRateT(30)));
    return Buffer.from(envelope.serialize()).toString('base64');
}

function trackedFixture() {
    const envelope = new Envelope();
    envelope.add(new BoxDetectionsT(
        1,
        0,
        layer(),
        [
            new BoxDetectionT(
                new ObjectMetaT(20n),
                new BoundingBoxT(10, 20, 30, 40, new ImageSpaceT(10n, 640, 480, 0, 0, 640, 480)),
                0.9,
                1,
                'tracked source',
            ),
            new BoxDetectionT(
                new ObjectMetaT(21n),
                new BoundingBoxT(50, 60, 20, 20, new ImageSpaceT(10n, 640, 480, 0, 0, 640, 480)),
                0.8,
                1,
                'untracked',
            ),
        ],
    ));
    envelope.add(new ObjectTracksT(
        1,
        0,
        layer(),
        [new ObjectTrackT(
            new ObjectMetaT(30n),
            20n,
            new TrackIdentityT('tracker', 'session', 7n),
            new BoundingBoxT(12, 22, 30, 40, new ImageSpaceT(10n, 640, 480, 0, 0, 640, 480)),
            0.95,
            1,
            'tracked',
            null,
            new TrackingSampleT(1n, 10, Clock.MediaDelta, State.Observed),
            1n,
        )],
    ));
    return Buffer.from(envelope.serialize()).toString('base64');
}

test('classification identity, candidate order and recognized text round trip without reinterpretation', () => {
    const envelope = new Envelope();
    const recognized = 'Hello\n世界';
    envelope.add(new ClassificationsT(1, 0, layer(), [
        new ClassificationT(new ObjectMetaT(7n), [
            new ClassificationCandidateT(.8, 7, 'display label'),
            new ClassificationCandidateT(.2, 0, 'zero label')], 'test:labels', ClassificationKind.Categorical, 9007199254740993n),
        new ClassificationT(new ObjectMetaT(8n), [new ClassificationCandidateT(null, null, recognized)], '', ClassificationKind.RecognizedText),
        new ClassificationT(new ObjectMetaT(9n), []),
    ]));
    envelope.add(new CameraContactsT(1, 0, layer(), [
        new CameraContactT(new ObjectMetaT(10n), new CameraContactResultT(true, .5, 0), 7n),
        new CameraContactT(new ObjectMetaT(11n)),
    ]));
    envelope.add(new PersonPresencesT(1, 0, layer(), [new PersonPresenceT(new ObjectMetaT(12n), new PersonPresenceResultT(true, 2, -1), 7n)]));
    const frame = decodeFrameResultsMessage({frame_results_encoding: FRAME_RESULTS_ENCODING,
        frame_results_packet_b64: Buffer.from(envelope.serialize()).toString('base64')}).frame_results;
    const classifications = frame.layers.find(item => item.payloadType === 'Classifications').detections;
    assert.equal(classifications[0].data.labelSet, 'test:labels');
    assert.equal(classifications[0].data.kind, ClassificationKind.Categorical);
    assert.equal(classifications[0].data.subjectUuid, '9007199254740993');
    assert.deepEqual(classifications[0].data.candidates.map(item => item.classId), [7, 0]);
    assert.equal(classifications[1].data.labelSet, '');
    assert.equal(classifications[1].data.candidates[0].text, recognized);
    assert.equal(classifications[1].data.candidates[0].classId, null);
    assert.equal(classifications[1].data.candidates[0].confidence, null);
    assert.equal(classifications[1].data.kind, ClassificationKind.RecognizedText);
    assert.deepEqual(classifications[2].data.candidates, []);
    const contacts = frame.layers.find(item => item.payloadType === 'CameraContacts').detections;
    assert.equal(contacts[0].data.subjectUuid, '7');
    assert.deepEqual(contacts[0].data.result, {inContact: true, modelClassIndex: 0, confidence: .5});
    assert.equal(contacts[1].data.result, null);
    assert.equal(frame.layers.find(item => item.payloadType === 'PersonPresences').detections[0].type, 'PersonClassification');
});

test('splitting classification roots preserves their mixed publication order', () => {
    const envelope = new Envelope();
    envelope.add(new PersonPresencesT(1, 0, layer(), []));
    envelope.add(new CameraContactsT(1, 0, layer(), []));
    envelope.add(new ClassificationsT(1, 0, layer(), []));
    envelope.add(new PersonPresencesT(1, 0, layer(), []));
    const frame = decodeFrameResultsMessage({frame_results_encoding: FRAME_RESULTS_ENCODING,
        frame_results_packet_b64: Buffer.from(envelope.serialize()).toString('base64')}).frame_results;
    assert.deepEqual(frame.layers.map(item => item.payloadType), [
        'PersonPresences', 'CameraContacts', 'Classifications', 'PersonPresences']);
    const wire = WireEnvelope.getRootAsWireEnvelope(new ByteBuffer(envelope.serialize())).unpack();
    wire.payloads[0].blob = [0, 0, 0, 0];
    const builder = new Builder(1024);
    WireEnvelope.finishWireEnvelopeBuffer(builder, wire.pack(builder));
    const filtered = decodeFrameResultsMessage({frame_results_encoding: FRAME_RESULTS_ENCODING,
        frame_results_packet_b64: Buffer.from(builder.asUint8Array()).toString('base64')}).frame_results;
    assert.deepEqual(filtered.layers.map(item => item.payloadType), ['CameraContacts', 'Classifications', 'PersonPresences']);
    assert.equal(filtered.unsupportedPayloadCount, 1);
});

test('presence decoding distinguishes unavailable and zero scores without coercing NaN', () => {
    const envelope = new Envelope();
    envelope.add(new PersonPresencesT(1, 0, layer(), [
        new PersonPresenceT(new ObjectMetaT(1n)),
        new PersonPresenceT(new ObjectMetaT(2n), new PersonPresenceResultT(false, 0, 1)),
        new PersonPresenceT(new ObjectMetaT(3n), new PersonPresenceResultT(true, .8, NaN)),
    ]));
    const frame = decodeFrameResultsMessage({frame_results_encoding: FRAME_RESULTS_ENCODING,
        frame_results_packet_b64: Buffer.from(envelope.serialize()).toString('base64')}).frame_results;
    const data = frame.layers[0].detections.map(item => item.data);
    assert.equal(data[0].result, null);
    assert.equal(data[1].result.personPresent, false);
    assert.equal(data[1].result.yesScore, 0);
    assert.equal(data[1].result.noScore, 1);
    assert.ok(Number.isNaN(data[2].result.noScore));
});

test('classification decoding preserves non-finite confidence for validation', () => {
    const envelope = new Envelope();
    envelope.add(new ClassificationsT(1, 0, null, [new ClassificationT(null,
        [new ClassificationCandidateT(NaN, 1, 'label')], 'test:labels', ClassificationKind.Categorical)]));
    const frame = decodeFrameResultsMessage({frame_results_encoding: FRAME_RESULTS_ENCODING,
        frame_results_packet_b64: Buffer.from(envelope.serialize()).toString('base64')}).frame_results;
    assert.ok(Number.isNaN(frame.layers[0].detections[0].data.candidates[0].confidence));
});

test('decodes typed FrameResults into the established WebUI view model', () => {
    const decoded = decodeFrameResultsMessage({
        frame_counter: 42,
        frame_results_encoding: FRAME_RESULTS_ENCODING,
        frame_results_packet_b64: encodedFixture(),
    });

    assert.equal(decoded.frame_counter, 42);
    assert.equal(decoded.frame_results.performance[0].frameRate.fps, 30);
    const video = decoded.frame_results.layers.find((item) => item.payloadType === 'FrameContext');
    assert.equal(video.detections[0].data.originalWidth, 640);
    const face = decoded.frame_results.layers.find((item) => item.payloadType === 'BoxDetections');
    assert.equal(face.payloadType, 'BoxDetections');
    assert.ok(face.payload instanceof BoxDetectionsT);
    assert.deepEqual(face.producer, {
        instanceId: 'infer/parser',
        component: 'opk-std-ops/GenericPostprocess',
        implementation: 'FixtureParser',
    });
    assert.deepEqual(face.detections[0].data, {
        uuid: '20',
        parentUuid: '0',
        creationTsNs: '0',
        x: 10,
        y: 20,
        width: 30,
        height: 40,
        spatialValid: true,
        frameWidth: 640,
        frameHeight: 480,
        confidence: 0.8999999761581421,
        classId: 1,
        text: 'face',
    });
    const gaze = decoded.frame_results.layers.find((item) => item.payloadType === 'GazeMeasurements');
    assert.equal(gaze.detections[0].data.angles.yawDegrees, 5);
    assert.equal(gaze.detections[0].data.subjectUuid, '20');
    assert.equal(gaze.detections[0].data.parentUuid, '999');
    assert.equal(findVideoFrame(decoded.frame_results).originalHeight, 480);
    assert.equal(indexFrame(decoded.frame_results).objects.get('20')[0].data.text, 'face');

    const packet = new Envelope(Buffer.from(encodedFixture(), 'base64'));
    packet.add(new FrameIdentityT(1, 0, 0n));
    packet.add(new FilteredDetectionsT(1, 0, null, 'infer/parser',
        'open_perception_kit.metadata.BoxDetections', [20n], 1n));
    const sharedId = 20n;
    packet.add(new AudioWindowsT(1, 0, layer(), [Object.assign(new AudioWindowT(), {object: new ObjectMetaT(sharedId)})]));
    packet.add(new ClassificationsT(1, 0, layer(), [Object.assign(new ClassificationT(), {subjectId: sharedId})]));
    const filtered = decodeFrameResultsMessage({
        frame_results_encoding: FRAME_RESULTS_ENCODING,
        frame_results_packet_b64: Buffer.from(packet.serialize()).toString('base64'),
    }).frame_results;
    assert.equal(filtered.frame_id, '0');
    assert.equal(filtered.unsupportedPayloadCount, decoded.frame_results.unsupportedPayloadCount);
    const hidden = indexFrame(filtered);
    const visible = indexFrame(filtered, true);
    assert.equal(hidden.byPayload.get('BoxDetections')[0].items.length, 0);
    assert.equal(hidden.byPayload.get('GazeMeasurements')[0].items.length, 0);
    assert.equal(hidden.byPayload.get('Classifications')[0].items.length, 1);
    assert.equal(visible.byPayload.get('Classifications')[0].items[0].data.excluded, undefined);
    assert.equal(visible.byPayload.get('BoxDetections')[0].items[0].data.excluded, true);
    assert.equal(visible.byPayload.get('GazeMeasurements')[0].items[0].data.subjectUuid, '20');
});

test('classifications resolve independent audio subjects without coupling candidate validation', () => {
    const start = 9007199254740993n;
    const window = Object.assign(new AudioWindowT(), {object: new ObjectMetaT(9007199254740995n), sourceId: 'audio/pcm', sessionId: 'run', segmentIndex: 2n,
        sampleRateHz: 16000, windowStartSample: start, windowEndSample: start + 512n,
        windowStartTsNs: 0n, windowEndTsNs: 32000000n, discontinuity: true});
    const decode = (windows = [window], subjectId = window.object.id, extras = []) => {
        const assessment = candidates => Object.assign(new ClassificationT(), {
            kind: ClassificationKind.Categorical, labelSet: 'test:commands', subjectId, candidates,
        });
        const envelope = new Envelope();
        envelope.add(new ClassificationsT(1, 0, layer(), [assessment([new ClassificationCandidateT(0, 0, 'open')]), assessment([])]));
        envelope.add(new AudioWindowsT(1, 0, layer(), windows));
        for (const extra of extras) envelope.add(extra);
        return decodeFrameResultsMessage({frame_results_encoding: FRAME_RESULTS_ENCODING,
            frame_results_packet_b64: Buffer.from(envelope.serialize()).toString('base64')}).frame_results;
    };
    const assessments = frame => frame.layers.find(item => item.payloadType === 'Classifications').detections.map(item => item.data);
    const decoded = decode();
    const [value, empty] = assessments(decoded);
    assert.equal(decoded.unsupportedPayloadCount, 0);
    assert.equal(value.subjectUuid, window.object.id.toString());
    assert.equal(value.subject.type, 'AudioWindow');
    const data = value.subject.data;
    assert.equal(data.windowStartSample, start.toString());
    assert.equal(data.windowEndSample, (start + 512n).toString());
    assert.equal(data.windowStartTsNs, '0');
    assert.equal(data.segmentIndex, '2');
    assert.equal(data.sessionId, 'run');
    assert.equal(data.sampleRateHz, 16000);
    assert.equal(data.discontinuity, true);
    assert.equal(Object.hasOwn(value, 'audioWindow'), false);
    assert.ok(validCandidate(value, value.candidates[0]));
    assert.ok(validEmptyClassification(empty));
    const unknownPts = Object.assign(new AudioWindowT(), window, {windowStartTsNs: null, windowEndTsNs: null});
    assert.ok(validEmptyClassification(assessments(decode([unknownPts]))[1]));
    for (const changes of [{sourceId: ''}, {sessionId: ''}, {segmentIndex: '0'}, {sampleRateHz: 0},
        {windowEndSample: start.toString()}, {windowEndTsNs: null}, {windowEndTsNs: '0'},
        {windowStartSample: Number(start)}, {windowEndSample: '18446744073709551616'}]) {
        assert.equal(validAudioWindow({...data, ...changes}), false);
    }
    const collision = new FrameContextT(1, 0, null, new VideoFrameContextT(new ObjectMetaT(window.object.id), 100n, 100n));
    for (const frame of [decode([window, window]), decode([window], window.object.id, [collision])]) {
        const windows = frame.layers.find(item => item.payloadType === 'AudioWindows').detections;
        assert.ok(windows.every(item => !validAudioWindow(item.data)), 'colliding standalone windows cannot reset sources');
    }
    for (const frame of [decode([]), decode([window, window]), decode([window], 0n), decode([window], 7n),
        decode([Object.assign(new AudioWindowT(), window, {sampleRateHz: 0})]), decode([window], window.object.id, [collision])]) {
        const [invalid, invalidEmpty] = assessments(frame);
        assert.equal(validClassificationContext(invalid), false);
        assert.equal(validEmptyClassification(invalidEmpty), false);
        assert.ok(validCandidate(invalid, invalid.candidates[0]), 'candidate scores do not own subject validation');
    }
    assert.ok(validClassificationContext(assessments(decode([], null))[0]));
});

test('decodes audio assessments with exact sample positions, timestamp presence and resets', () => {
    const envelope = new Envelope();
    const largeSample = 9007199254740993n;
    envelope.add(new VoiceActivityDetectionsT(1, 0, layer('custom-voice'), [
        new VoiceActivityDetectionT(new ObjectMetaT(1n), 0, false, 0n, 512n, 0n, 32000000n, true),
        new VoiceActivityDetectionT(new ObjectMetaT(2n), 1, true, largeSample, largeSample + 400n),
    ]));
    envelope.add(new TurnDetectionsT(1, 0, layer('custom-turn'), [
        new TurnDetectionT(new ObjectMetaT(3n), 0.75, true, 0n, 16000n),
    ]));
    const {frame_results: frame} = decodeFrameResultsMessage({
        frame_results_encoding: FRAME_RESULTS_ENCODING,
        frame_results_packet_b64: Buffer.from(envelope.serialize()).toString('base64'),
    });
    const voice = frame.layers.find(item => item.payloadType === 'VoiceActivityDetections');
    assert.equal(voice.producer.instanceId, 'infer/parser');
    assert.equal(voice.count, 2);
    assert.equal(voice.detections[0].type, 'VoiceActivityDetection');
    assert.deepEqual(voice.detections[0].data, {
        uuid: '1', parentUuid: '0', creationTsNs: '0',
        windowStartSample: '0', windowEndSample: '512',
        windowStartTsNs: '0', windowEndTsNs: '32000000', discontinuity: true,
        speechProbability: 0, speechActive: false, usable: true,
    });
    assert.equal(voice.detections[1].data.windowStartSample, largeSample.toString());
    assert.equal(voice.detections[1].data.windowEndSample, (largeSample + 400n).toString());
    assert.equal(voice.detections[1].data.windowStartTsNs, null);
    assert.equal(voice.detections[1].data.windowEndTsNs, null);
    assert.equal(voice.detections[1].data.speechActive, true);
    const turn = frame.layers.find(item => item.payloadType === 'TurnDetections');
    assert.equal(turn.detections[0].type, 'TurnDetection');
    assert.equal(turn.detections[0].data.turnProbability, 0.75);
    assert.equal(turn.detections[0].data.turnComplete, true);
    assert.equal(turn.detections[0].data.windowEndSample, '16000');
    assert.equal(turn.detections[0].data.discontinuity, false);
});

test('renders, copies and retains audio assessments until their source resets or stops', async (t) => {
    const originals = Object.fromEntries(['document', 'window', 'navigator']
        .map(name => [name, Object.getOwnPropertyDescriptor(globalThis, name)]));
    const element = () => ({
        children: [], textContent: '', dataset: {}, listeners: new Map(),
        appendChild(child) { this.children.push(child); },
        replaceChildren(...children) { this.children = children; },
        addEventListener(name, listener) { this.listeners.set(name, listener); },
        setAttribute() {}, getAttribute() { return 'Copy output'; }, querySelector() { return null; },
    });
    const body = element();
    const button = element();
    let copied;
    globalThis.document = {getElementById: id => id === 'inferenceOutputBody' ? body : button,
        createElement: element};
    const listeners = new Map();
    globalThis.window = {addEventListener(name, listener) { listeners.set(name, listener); }};
    Object.defineProperty(globalThis, 'navigator', {configurable: true,
        value: {clipboard: {async writeText(value) { copied = value; }}}});
    try {
        const {renderInferenceOutput} = await import('../src/inference-output.js');
        const bounds = {windowStartSample: '0', windowEndSample: '512', discontinuity: true, usable: true};
        renderInferenceOutput({layers: [{model: 'audio', payloadType: 'VoiceActivityDetections', contentType: 'voiceActivity', count: 4,
            detections: [
                {type: 'VoiceActivityDetection', data: {...bounds, speechProbability: 1, speechActive: true}},
                {type: 'VoiceActivityDetection', data: {...bounds, speechProbability: 0, speechActive: false}},
                {type: 'TurnDetection', data: {...bounds, turnProbability: 0.75, turnComplete: true}},
                {type: 'TurnDetection', data: {...bounds, turnProbability: 0.25, turnComplete: false}},
            ]}]});
        const texts = node => [node.textContent, ...node.children.flatMap(texts)];
        const rendered = texts(body).join('\n');
        for (const title of ['Speech active', 'Silence', 'Turn assessment: complete', 'Turn assessment: ongoing'])
            assert.ok(rendered.includes(title), title);
        assert.ok(rendered.includes('audio samples [0, 512); stream reset'));
        assert.equal(button.disabled, false);
        button.listeners.get('click')();
        await new Promise(resolve => setImmediate(resolve));
        assert.ok(copied.includes('Speech active [1.00]'));
        assert.ok(copied.includes('Silence [0.00]'));
        assert.ok(copied.includes('Turn assessment: complete [0.75]'));
        assert.ok(copied.includes('Turn assessment: ongoing [0.25]'));

        const coverage = {frameId: '7', frameWidth: 640, frameHeight: 480,
            x: 100, y: 50, width: 20, height: 10, spatialValid: true};
        for (const payloadType of ['Classifications', 'PersonPresences', 'ScopedPersonPresences']) {
            for (const observed of [undefined, {...coverage, spatialValid: false}, coverage]) {
                const isClassification = payloadType === 'Classifications';
                const data = {observedImage: observed, result: {personPresent: false},
                    kind: ClassificationKind.Categorical, labelSet: 'test', candidates: [{text: 'label', classId: 1}]};
                renderInferenceOutput({layers: [{payloadType, count: 1,
                    detections: [{type: isClassification ? 'Classification' : 'PersonClassification', data}]}]});
                button.listeners.get('click')();
                await new Promise(resolve => setImmediate(resolve));
                const expected = !observed ? 'Observed area unknown/not applicable'
                    : observed.spatialValid ? 'frame 7; source 640x480; origin (100,50); extent (20,10)' : 'Observed area invalid';
                for (const text of [texts(body).join('\n'), copied]) assert.ok(text.includes(expected), text);
                if (!isClassification) {
                    data.subjectUuid = '7';
                    data.subject = null;
                    renderInferenceOutput({layers: [{payloadType, count: 1, detections: [{type: 'PersonClassification', data}]}]});
                    button.listeners.get('click')();
                    await new Promise(resolve => setImmediate(resolve));
                    for (const text of [texts(body).join('\n'), copied]) {
                        assert.ok(text.includes('Subject missing, ambiguous or invalid'));
                        assert.ok(!text.includes('No person;'));
                    }
                }
            }
        }
        renderInferenceOutput({layers: [{payloadType: 'InferenceRegion', model: 'alias',
            producer: {instanceId: 'actual/@region'}, count: 1,
            detections: [{type: 'InferenceRegion', data: {...coverage, explicitlyConfigured: true}}]}]});
        button.listeners.get('click')();
        await new Promise(resolve => setImmediate(resolve));
        for (const text of [texts(body).join('\n'), copied]) {
            assert.ok(text.includes('actual/@region'));
            assert.ok(text.includes('frame 7; source 640x480; x 100 y 50 w 20 h 10'));
        }

        const audioLayer = (model, payloadType, type, data) => ({
            model, payloadType, contentType: 'custom-audio', inferElementId: 'voice',
            producer: {instanceId: `voice/${model}`}, count: 1, detections: [{type, data}],
        });
        const voice = audioLayer('voice-score', 'VoiceActivityDetections', 'VoiceActivityDetection',
            {...bounds, discontinuity: false, speechProbability: 0.8, speechActive: true});
        const turn = audioLayer('turn-score', 'TurnDetections', 'TurnDetection',
            {...bounds, discontinuity: false, turnProbability: 0.2, turnComplete: false});
        const video = {model: 'video-boxes', payloadType: 'BoxDetections', contentType: 'genericObject', count: 1,
            detections: [{type: 'Rect', data: {text: 'person'}}]};
        const send = layers => listeners.get('metadata-message')({detail: {inference_output: {layers}}});
        const renderedText = () => texts(body).join('\n');
        send([voice, {...voice, detections: [{type: 'VoiceActivityDetection',
            data: {...voice.detections[0].data, speechActive: false}}]}]);
        send([]);
        assert.ok(renderedText().includes('Speech active'));
        assert.ok(renderedText().includes('Silence'));
        send([voice]);
        send([turn]);
        send([]);
        assert.ok(renderedText().includes('Speech active'));
        assert.ok(renderedText().includes('Turn assessment: ongoing'));
        assert.equal(button.disabled, false);
        button.listeners.get('click')();
        await new Promise(resolve => setImmediate(resolve));
        assert.ok(copied.includes('Speech active [0.80]'));
        assert.ok(copied.includes('Turn assessment: ongoing [0.20]'));

        send([video]);
        assert.ok(renderedText().includes('person'));
        send([]);
        assert.ok(!renderedText().includes('person'));
        assert.ok(renderedText().includes('Speech active'));
        send([{...voice, detections: [{type: 'VoiceActivityDetection',
            data: {...voice.detections[0].data, speechActive: false}}]}]);
        assert.ok(renderedText().includes('Silence'));
        assert.ok(renderedText().includes('Turn assessment: ongoing'));

        const independent = {...voice, model: 'independent-score', inferElementId: 'other-voice',
            producer: {instanceId: 'other-voice/post'}};
        send([independent]);
        send([{...voice, detections: [{type: 'VoiceActivityDetection',
            data: {...voice.detections[0].data, discontinuity: true}}]}]);
        assert.ok(renderedText().includes('Speech active'));
        assert.ok(!renderedText().includes('Turn assessment: ongoing'));
        assert.ok(renderedText().includes('independent-score'));
        listeners.get('models-change')({detail: [
            {element_name: 'voice', active: false}, {element_name: 'other-voice', active: false},
        ]});
        assert.equal(button.disabled, true);
        send([voice]);
        assert.equal(button.disabled, true);
        listeners.get('models-change')({detail: [{element_name: 'voice', active: true}]});
        assert.equal(button.disabled, true);

        send([voice]);
        listeners.get('metadata-connection')({detail: {connected: false}});
        assert.equal(button.disabled, true);
        listeners.get('metadata-connection')({detail: {connected: true}});
        assert.equal(button.disabled, true);

        send([voice, video]);
        window.OPK_FEED_PAUSED = true;
        listeners.get('feed-pause-change')();
        assert.equal(button.disabled, true);
        window.OPK_FEED_PAUSED = false;
        listeners.get('feed-pause-change')();
        assert.ok(renderedText().includes('person'));
        assert.ok(!renderedText().includes('Speech active'));
        send([]);
        assert.equal(button.disabled, true);

        send([voice]);
        listeners.get('microphone-state')({detail: {active: false}});
        assert.equal(button.disabled, true);
        const keywordWindow = {uuid: '42', sourceId: 'keywords/pcm', sessionId: 'run', segmentIndex: '1', sampleRateHz: 16000,
            windowStartSample: '0', windowEndSample: '512', windowStartTsNs: '0', windowEndTsNs: '32000000', discontinuity: true};
        const keyword = {model: 'commands', payloadType: 'Classifications', inferElementId: 'keywords',
            producer: {instanceId: 'keywords/output'}, count: 1, detections: [{type: 'Classification', data: {
                kind: ClassificationKind.Categorical, labelSet: 'test:commands', subjectUuid: '42',
                subject: {type: 'AudioWindow', valid: true, data: keywordWindow}, candidates: [{classId: 0, text: 'Open command', confidence: .9}],
            }}]};
        const windowLayer = classification => ({...classification, payloadType: 'AudioWindows',
            detections: classification.detections.filter(item => item.data.subject?.type === 'AudioWindow')
                .map(item => ({type: 'AudioWindow', data: item.data.subject.data}))});
        await t.test('mixed classification outputs retain only audio observations', async () => {
            const image = {type: 'Classification', data: {kind: ClassificationKind.Categorical,
                labelSet: 'test:images', subjectUuid: '84',
                subject: {type: 'VideoFrame', valid: true, data: {uuid: '84', originalWidth: 100, originalHeight: 100}},
                candidates: [{classId: 1, confidence: .9, text: 'image-only-result'}]}};
            for (const separateRoots of [false, true]) {
                listeners.get('pipeline-stopped')();
                const layers = separateRoots ? [keyword, {...keyword, detections: [image]}]
                    : [{...keyword, count: 2, detections: [...keyword.detections, image]}];
                send([windowLayer(keyword), ...layers, {payloadType: 'FrameContext', count: 1,
                    detections: [{type: 'VideoFrame', data: image.data.subject.data}]}]);
                assert.ok(renderedText().includes('image-only-result'));
                send([]);
                assert.ok(renderedText().includes('Open command'));
                assert.ok(!renderedText().includes('image-only-result'), `separateRoots=${separateRoots}`);
                button.listeners.get('click')();
                await new Promise(resolve => setImmediate(resolve));
                assert.ok(copied.includes('Open command'));
                assert.ok(!copied.includes('image-only-result'));
            }
        });
        await t.test('audio epochs reset by logical source, including across producers', () => {
            const source = (name, id, inferElementId, segment = '1', producer = name) => ({...keyword,
                model: producer, inferElementId, producer: {instanceId: `${producer}/output`},
                detections: [{type: 'Classification', data: {...keyword.detections[0].data, subjectUuid: id,
                    candidates: [{classId: 0, confidence: .9, text: `source-${producer}`}],
                    subject: {type: 'AudioWindow', valid: true, data: {...keywordWindow, uuid: id,
                        sourceId: `capture/${name}`, segmentIndex: segment, discontinuity: false}}}}]});
            for (const inferElementId of ['', 'shared']) {
                listeners.get('pipeline-stopped')();
                const first = source('a', '81', inferElementId);
                const independent = source('b', '82', inferElementId);
                send([windowLayer(first), first, windowLayer(independent), independent]);
                const next = source('a', '83', inferElementId, '2');
                send([windowLayer(next), next]);
                send([]);
                assert.ok(renderedText().includes('source-b'), `inferElementId=${inferElementId}`);
                assert.ok(renderedText().includes('segment 2'));
                const rebound = source('a', '85', inferElementId, '3', 'rebound');
                send([windowLayer(rebound), rebound]);
                send([]);
                assert.ok(renderedText().includes('source-b'));
                assert.ok(renderedText().includes('source-rebound'));
                assert.ok(!renderedText().includes('source-a'));
            }
        });
        await t.test('invalid windows cannot reset another producer on the same source', () => {
            for (const changes of [{sampleRateHz: 0, segmentIndex: '2'},
                {sampleRateHz: 0, discontinuity: true}, {ambiguousSubject: true, segmentIndex: '2'}]) {
                for (const standalone of [false, true]) {
                    listeners.get('pipeline-stopped')();
                    send([keyword]);
                    const invalid = {...keyword, model: 'invalid', producer: {instanceId: 'other/output'},
                        detections: [{type: 'Classification', data: {...keyword.detections[0].data,
                            subject: {type: 'AudioWindow', valid: false, data: {...keywordWindow, discontinuity: false, ...changes}}}}]};
                    send([standalone ? windowLayer(invalid) : invalid]);
                    send([]);
                    assert.ok(renderedText().includes('Open command'), JSON.stringify({changes, standalone}));
                }
            }
        });
        send([voice]);
        listeners.get('metadata-message')({detail: {inference_output: {layers: []}, decode_error: 'invalid packet'}});
        assert.equal(button.disabled, true);

        send([keyword]);
        send([]);
        assert.ok(renderedText().includes('Open command'));
        assert.ok(renderedText().includes('samples [0, 512) at 16000 Hz'));
        button.listeners.get('click')();
        await new Promise(resolve => setImmediate(resolve));
        assert.ok(copied.includes('PTS [0, 32000000) ns'));
        send([{...voice, inferElementId: 'keywords', producer: {instanceId: 'keywords/vad'}}]);
        assert.ok(renderedText().includes('Speech active'));
        const emptyKeyword = {...keyword, detections: [{type: 'Classification', data: {
            ...keyword.detections[0].data, candidates: [], subject: {type: 'AudioWindow', valid: true, data: {...keywordWindow, segmentIndex: '2', discontinuity: false}},
        }}]};
        send([emptyKeyword]);
        send([]);
        assert.ok(renderedText().includes('No candidates'));
        assert.ok(renderedText().includes('segment 2'));
        assert.ok(!renderedText().includes('Open command'));
        assert.ok(!renderedText().includes('Speech active'));
        send([{...keyword, detections: [{type: 'Classification', data: {
            ...keyword.detections[0].data, subject: {type: 'AudioWindow', valid: false, data: {...keywordWindow, sampleRateHz: 0}},
        }}]}]);
        assert.ok(renderedText().includes('Classification unavailable'));
        send([{...keyword, detections: [{type: 'Classification', data: {
            ...keyword.detections[0].data, subject: null,
        }}]}]);
        assert.ok(renderedText().includes('Classification unavailable'));
        assert.ok(!renderedText().includes('Open command'));
        send([]);
        assert.equal(button.disabled, true, 'missing subjects must not retain an earlier audio assessment');
        listeners.get('microphone-state')({detail: {active: false}});
        assert.equal(button.disabled, true);
    } finally {
        clearTimeout(button.copyFeedbackTimer);
        for (const [name, descriptor] of Object.entries(originals)) {
            if (descriptor) Object.defineProperty(globalThis, name, descriptor);
            else delete globalThis[name];
        }
    }
});

test('gaze decoding preserves optional values, precise subject IDs and non-finite angles', () => {
    const envelope = new Envelope();
    envelope.add(new GazeMeasurementsT(1, 0, layer(), [
        new GazeMeasurementT(new ObjectMetaT(1n), null, null, null),
        new GazeMeasurementT(new ObjectMetaT(2n), 9007199254740993n, new GazeAnglesT(0, 0), 0),
        new GazeMeasurementT(new ObjectMetaT(3n), 20n, new GazeAnglesT(NaN, 15), .9),
    ]));
    const frame = decodeFrameResultsMessage({frame_results_encoding: FRAME_RESULTS_ENCODING,
        frame_results_packet_b64: Buffer.from(envelope.serialize()).toString('base64')}).frame_results;
    const data = frame.layers.find(item => item.payloadType === 'GazeMeasurements').detections.map(item => item.data);
    assert.equal(data[0].subjectUuid, null);
    assert.equal(data[0].angles, null);
    assert.equal(data[0].confidence, null);
    assert.equal(data[1].subjectUuid, '9007199254740993');
    assert.deepEqual(data[1].angles, {yawDegrees: 0, pitchDegrees: 0});
    assert.equal(data[1].confidence, 0);
    assert.ok(Number.isNaN(data[2].angles.yawDegrees));
});

test('retains detector and tracker outputs for independent overlay selection', () => {
    const decoded = decodeFrameResultsMessage({
        frame_results_encoding: FRAME_RESULTS_ENCODING,
        frame_results_packet_b64: trackedFixture(),
    });

    const rects = decoded.frame_results.layers
        .filter((item) => ['BoxDetections', 'ObjectTracks'].includes(item.payloadType))
        .flatMap((item) => item.detections)
        .filter((item) => item.type === 'Rect')
        .map((item) => item.data);

    assert.deepEqual(rects.map((item) => item.uuid), ['20', '21', '30']);
    assert.equal(rects[1].text, 'untracked');
    assert.equal(rects[2].sourceId, '20');
    assert.equal(rects[2].identity.trackId, '7');
    assert.deepEqual(decoded.frame_results.layers.map((item) => item.payloadType), ['BoxDetections', 'ObjectTracks']);
});

test('projects cropped normalized geometry independently of parents and first frame metadata', () => {
    const envelope = new Envelope();
    // An unrelated first frame must not determine the box's coordinate basis.
    envelope.add(new FrameContextT(1, 0, layer(),
        new VideoFrameContextT(new ObjectMetaT(99n), 10n, 10n)));
    const space = new ImageSpaceT(42n, 640, 480, 100, 50, 200, 100);
    envelope.add(new BoxDetectionsT(1, 0, layer(), [
        new BoxDetectionT(new ObjectMetaT(7n, 999n), new BoundingBoxT(.25, .5, .5, .25, space, CoordinateUnits.Normalized)),
        new BoxDetectionT(new ObjectMetaT(8n, 99n), new BoundingBoxT(50, 50, 100, 25)),
    ]));
    const frame = decodeFrameResultsMessage({frame_results_encoding: FRAME_RESULTS_ENCODING,
        frame_results_packet_b64: Buffer.from(envelope.serialize()).toString('base64')}).frame_results;
    const [good, missing] = frame.layers.find(item => item.payloadType === 'BoxDetections').detections.map(item => item.data);
    assert.equal(good.parentUuid, '999');
    const mapper = createCoordinateMapper({canvasWidth: 1280, canvasHeight: 960,
        videoWidth: 1280, videoHeight: 960, perception: frame});
    assert.deepEqual(mapper.rect(good), {x: 300, y: 200, width: 200, height: 50});
    assert.equal(mapper.rect(missing), null);
});

test('retains empty outputs, mask bytes and performance payloads', () => {
    const envelope = new Envelope();
    envelope.add(new BoxDetectionsT(1, 0, layer(), []));
    const maskLayer = layer();
    maskLayer.compositingMode = 'backgroundReplacement';
    envelope.add(new SegmentationMasksT(1, 0, maskLayer, [
        new SegmentationMaskT(new ObjectMetaT(1n), new BitmapDataT(2, 2, BitmapEncoding.Uint8, [0, 64, 128, 255],
            new ImageSpaceT(9n, 2, 2, 0, 0, 2, 2)), OpacityMeaning.BackgroundOpacity),
    ]));
    envelope.add(new PerformanceMeasurementsT(1, 0, 'BGRA', [new ScopeTimingT('Inference', 0, 2.5, 'infer')],
        new FrameRateT(null), new ProducerInfoT('metrics', 'opkperformance', '')));
    const {frame_results: frame} = decodeFrameResultsMessage({
        frame_results_encoding: FRAME_RESULTS_ENCODING,
        frame_results_packet_b64: Buffer.from(envelope.serialize()).toString('base64'),
    });
    assert.equal(frame.layers[0].payloadType, 'BoxDetections');
    assert.equal(frame.layers[0].count, 0);
    assert.equal(frame.layers[0].status, 'empty');
    const mask = frame.layers.find((item) => item.payloadType === 'SegmentationMasks');
    assert.deepEqual([...mask.detections[0].data.pixels], [0, 64, 128, 255]);
    assert.ok(mask.detections[0].data.pixels instanceof Uint8Array);
    assert.equal(validMask(mask.detections[0].data, 'SegmentationMask'), true);
    assert.deepEqual([...mask.detections[0].data.pixels], mask.payload.masks[0].bitmap.pixels);
    assert.equal(resolveOverlay(indexFrame(frame), createOverlay('background-replacement', outputSource(mask))).state, 'ready');
    const performance = frame.layers.find((item) => item.payloadType === 'PerformanceMeasurements');
    assert.deepEqual(performance.detections[0].data, {
        pixelFormat: 'BGRA', producer: {instanceId: 'metrics', component: 'opkperformance', implementation: ''},
        timings: [{scopeId: 'infer', name: 'Inference', meanMs: 0, p95Ms: 2.5}], frameRate: {fps: null},
    });
    assert.deepEqual(frame.performance[0], performance.detections[0].data);
});

test('decodes semantic class maps separately from alpha masks, preserving zero and provenance', () => {
    const envelope = new Envelope();
    const info = layer();
    info.labelFamily = 'cityscapes';
    envelope.add(new FrameContextT(1, 0, layer(),
        new VideoFrameContextT(new ObjectMetaT(42n), 3n, 1n)));
    envelope.add(new SemanticSegmentationMasksT(1, 0, info, [
        new SemanticSegmentationMaskT(new ObjectMetaT(7n, 99n), new BitmapDataT(3, 1, BitmapEncoding.Uint8, [0, 18, 255], new ImageSpaceT(42n, 3, 1, 0, 0, 3, 1)), 'test:classes'),
    ]));
    envelope.add(new SegmentationMasksT(1, 0, layer(), [
        new SegmentationMaskT(new ObjectMetaT(8n, 42n), new BitmapDataT(3, 1, BitmapEncoding.Uint8, [0, 128, 255], new ImageSpaceT(42n, 3, 1, 0, 0, 3, 1)), OpacityMeaning.BackgroundOpacity),
    ]));
    const {frame_results: frame} = decodeFrameResultsMessage({
        frame_results_encoding: FRAME_RESULTS_ENCODING,
        frame_results_packet_b64: Buffer.from(envelope.serialize()).toString('base64'),
    });
    const semantic = frame.layers.find(item => item.payloadType === 'SemanticSegmentationMasks');
    assert.equal(semantic.labelFamily, 'cityscapes');
    assert.equal(semantic.producer.instanceId, 'infer/parser');
    assert.equal(semantic.detections[0].type, 'SemanticSegmentationMask');
    assert.equal(semantic.detections[0].data.parentUuid, '99');
    assert.ok(semantic.detections[0].data.pixels instanceof Uint8Array);
    assert.deepEqual([...semantic.detections[0].data.pixels], [0, 18, 255]);
    assert.equal(frame.layers.find(item => item.payloadType === 'SegmentationMasks').detections[0].type, 'SegmentationMask');
    const overlay = createOverlay('semantic-segmentation', outputSource(semantic));
    const result = resolveOverlay(indexFrame(frame), overlay);
    assert.equal(result.state, 'ready');
    assert.equal(result.feature.legend(result).entries[0].label, 'Class 0');

    const empty = new Envelope();
    empty.add(new SemanticSegmentationMasksT(1, 0, info, []));
    const decoded = decodeFrameResultsMessage({frame_results_encoding: FRAME_RESULTS_ENCODING,
        frame_results_packet_b64: Buffer.from(empty.serialize()).toString('base64')});
    assert.equal(decoded.frame_results.layers[0].count, 0);
    assert.equal(resolveOverlay(indexFrame(decoded.frame_results), overlay).state, 'ready');
});

test('decodes instance masks with separate binary pixels, wide class IDs, confidence and boxes', () => {
    const envelope = new Envelope();
    envelope.add(new FrameContextT(1, 0, layer(), new VideoFrameContextT(new ObjectMetaT(42n), 3n, 1n)));
    envelope.add(new InstanceSegmentationMasksT(1, 0, layer(), [
        new InstanceSegmentationMaskT(new ObjectMetaT(7n, 99n), new BitmapDataT(3, 1, BitmapEncoding.Uint8, [0, 1, 0], new ImageSpaceT(42n, 3, 1, 0, 0, 3, 1)),
            500, 0.75, new BoundingBoxT(1, 0, 1, 1, new ImageSpaceT(42n, 3, 1, 0, 0, 3, 1), CoordinateUnits.Pixels), 'test:classes'),
    ]));
    envelope.add(new SemanticSegmentationMasksT(1, 0, layer(), []));
    const {frame_results: frame} = decodeFrameResultsMessage({frame_results_encoding: FRAME_RESULTS_ENCODING,
        frame_results_packet_b64: Buffer.from(envelope.serialize()).toString('base64')});
    const output = frame.layers.find(item => item.payloadType === 'InstanceSegmentationMasks');
    assert.equal(output.producer.instanceId, 'infer/parser');
    const item = output.detections[0];
    assert.equal(item.type, 'InstanceSegmentationMask');
    assert.equal(item.data.parentUuid, '99');
    assert.equal(validMask(item.data, item.type), true);
    assert.equal(item.data.encoding, BitmapEncoding.Uint8);
    assert.equal(item.data.labelSet, 'test:classes');
    assert.equal(item.data.classId, 500);
    assert.deepEqual([...item.data.pixels], [0, 1, 0]);
    const resolved = resolveOverlay(indexFrame(frame), createOverlay('instance-segmentation', outputSource(output)));
    assert.equal(resolved.state, 'ready');
    assert.equal(resolved.feature.legend(resolved).entries[0].label, 'Class 500');
    assert.equal(frame.layers.find(item => item.payloadType === 'SemanticSegmentationMasks').count, 0);
});

test('OCR wire payloads preserve recognized text, explicit subjects and invalid numeric values', () => {
    const envelope = new Envelope();
    envelope.add(new FrameContextT(1, 0, null, new VideoFrameContextT(new ObjectMetaT(42n), 640n, 480n)));
    const detectorInfo = layer();
    detectorInfo.model = 'detector';
    envelope.add(new BoxDetectionsT(1, 0, detectorInfo, [
        new BoxDetectionT(new ObjectMetaT(9007199254740993n, 42n), new BoundingBoxT(20, 30, 400, 50,
            new ImageSpaceT(42n, 640, 480, 0, 0, 640, 480), CoordinateUnits.Pixels), 0.8, null, ''),
    ]));
    const readerInfo = layer();
    readerInfo.model = 'reader';
    envelope.add(new ClassificationsT(1, 0, readerInfo, [new ClassificationT(new ObjectMetaT(10n, 999n), [
        new ClassificationCandidateT(0.9, null, '東京 <text>'),
    ], null, ClassificationKind.RecognizedText, 9007199254740993n,
    new ImageSpaceT(42n, 640, 480, 20, 30, 100, 50))]));
    const {frame_results: frame} = decodeFrameResultsMessage({frame_results_encoding: FRAME_RESULTS_ENCODING,
        frame_results_packet_b64: Buffer.from(envelope.serialize()).toString('base64')});
    const reader = frame.layers.find(item => item.payloadType === 'Classifications');
    assert.equal(reader.detections[0].data.parentUuid, '999');
    assert.equal(reader.detections[0].data.subjectUuid, '9007199254740993');
    const overlay = createOverlay('ocr', outputSource(reader));
    const resolved = resolveOverlay(indexFrame(frame), overlay);
    assert.equal(resolved.state, 'ready');
    assert.equal(resolved.regions[0].text, '東京 <text>');
    assert.equal(resolved.regions[0].box.x, 20);
    assert.deepEqual(resolved.regions[0].box, {x: 20, y: 30, width: 100, height: 50});

    const malformed = new Envelope();
    malformed.add(new BoxDetectionsT(1, 0, detectorInfo, [
        new BoxDetectionT(new ObjectMetaT(1n, 42n), new BoundingBoxT(NaN, 0, 10, 10), NaN),
    ]));
    malformed.add(new ClassificationsT(1, 0, readerInfo, [new ClassificationT(new ObjectMetaT(2n, 1n), [
        new ClassificationCandidateT(NaN, null, 'bad score'),
    ])]));
    const decoded = decodeFrameResultsMessage({frame_results_encoding: FRAME_RESULTS_ENCODING,
        frame_results_packet_b64: Buffer.from(malformed.serialize()).toString('base64')}).frame_results;
    assert.ok(Number.isNaN(decoded.layers[0].detections[0].data.x));
    assert.ok(Number.isNaN(decoded.layers[0].detections[0].data.confidence));
    assert.ok(Number.isNaN(decoded.layers[1].detections[0].data.candidates[0].confidence));
});

test('OCR uses observed coverage rather than larger normalized subjects, even without parent frames', () => {
    const envelope = new Envelope();
    const subject = 9007199254740993n;
    envelope.add(new BoxDetectionsT(1, 0, layer(), [
        new BoxDetectionT(new ObjectMetaT(subject), new BoundingBoxT(.25, .125, .5, .5,
            new ImageSpaceT(42n, 640, 480, 100, 50, 200, 100), CoordinateUnits.Normalized), .8),
    ]));
    envelope.add(new ClassificationsT(1, 0, layer(), [
        new ClassificationT(new ObjectMetaT(2n, 999n), [new ClassificationCandidateT(null, null, 'ROI 東京')],
            null, ClassificationKind.RecognizedText, subject, new ImageSpaceT(42n, 640, 480, 175, 62.5, 25, 50)),
    ]));
    const frame = decodeFrameResultsMessage({frame_results_encoding: FRAME_RESULTS_ENCODING,
        frame_results_packet_b64: Buffer.from(envelope.serialize()).toString('base64')}).frame_results;
    const reader = frame.layers.find(item => item.payloadType === 'Classifications');
    const resolved = resolveOverlay(indexFrame(frame), createOverlay('ocr', outputSource(reader)));
    assert.equal(resolved.state, 'ready');
    assert.deepEqual(resolved.regions[0].box, {x: 175, y: 62.5, width: 25, height: 50});
    assert.equal(resolved.regions[0].text, 'ROI 東京');
    assert.equal(resolved.regions[0].recognitionScore, null);
    envelope.add(new AudioWindowsT(1, 0, layer(), [
        Object.assign(new AudioWindowT(), {object: new ObjectMetaT(subject)}),
    ]));
    envelope.add(new FilteredDetectionsT(1, 0, null, 'infer/parser',
        'open_perception_kit.metadata.BoxDetections', [subject], 1n));
    const collision = decodeFrameResultsMessage({frame_results_encoding: FRAME_RESULTS_ENCODING,
        frame_results_packet_b64: Buffer.from(envelope.serialize()).toString('base64')}).frame_results;
    const ambiguous = resolveOverlay(indexFrame(collision), createOverlay('ocr', outputSource(reader)));
    assert.equal(ambiguous.state, 'ambiguous');
    assert.deepEqual(ambiguous.regions, []);
});

test('audio roots preserve unavailable values, zero PTS and false decisions without role guessing', () => {
    const envelope = new Envelope();
    envelope.add(new FrameContextT(1, 0, layer(), null,
        new AudioFrameContextT(null, 1n, 16000n, 512n, 0n, 0n, 0n)));
    envelope.add(new VoiceActivityDetectionsT(1, 0, layer(), [
        new VoiceActivityDetectionT(null, null, null, 0n, 512n),
        new VoiceActivityDetectionT(null, 0, false, 0n, 512n, 0n, 32000000n, true),
    ]));
    envelope.add(new TurnDetectionsT(1, 0, layer(), [
        new TurnDetectionT(null, .5, false, 512n, 16000n),
    ]));
    const result = decodeFrameResultsMessage({frame_results_encoding: FRAME_RESULTS_ENCODING,
        frame_results_packet_b64: Buffer.from(envelope.serialize()).toString('base64')}).frame_results;
    assert.equal(result.unsupportedPayloadCount, 0);
    assert.equal(result.layers[0].detections[0].data.presentationTsNs, '0');
    const [missing, zero] = result.layers[1].detections.map(item => item.data);
    assert.equal(missing.speechProbability, null);
    assert.equal(missing.speechActive, null);
    assert.equal(missing.usable, false);
    assert.equal(zero.speechProbability, 0);
    assert.equal(zero.speechActive, false);
    assert.equal(zero.windowStartTsNs, '0');
    assert.equal(zero.usable, true);
    assert.equal(result.layers[2].detections[0].data.turnComplete, false);
    assert.equal(result.layers[2].detections[0].data.usable, true);
});

test('unsupported payloads are reported rather than presented as an empty successful result', () => {
    const envelope = new Envelope();
    envelope.add(external_key('test:unsupported'), new Uint8Array([1, 2, 3]));
    const result = decodeFrameResultsMessage({frame_results_encoding: FRAME_RESULTS_ENCODING,
        frame_results_packet_b64: Buffer.from(envelope.serialize()).toString('base64')}).frame_results;
    assert.equal(result.layers.length, 0);
    assert.equal(result.unsupportedPayloadCount, 1);
});

const maskBitmap = () => new BitmapDataT(2, 1, BitmapEncoding.Uint8, [0, 1], new ImageSpaceT(1n, 100, 100, 10, 20, 30, 40));

test('each mask root retains explicit meaning, zero identities and self-contained geometry', () => {
    const envelope = new Envelope();
    envelope.add(new SegmentationMasksT(1, 0, null, [new SegmentationMaskT(null, maskBitmap(), OpacityMeaning.BackgroundOpacity)]));
    envelope.add(new SemanticSegmentationMasksT(1, 0, null, [new SemanticSegmentationMaskT(null, maskBitmap(), 'test:labels', 0)]));
    envelope.add(new InstanceSegmentationMasksT(1, 0, null, [new InstanceSegmentationMaskT(null, maskBitmap(), 0, 0, null, 'test:labels')]));
    const frame = decodeFrameResultsMessage({frame_results_encoding: FRAME_RESULTS_ENCODING,
        frame_results_packet_b64: Buffer.from(envelope.serialize()).toString('base64')}).frame_results;
    assert.equal(frame.layers.length, 3);
    assert.ok(frame.layers.every(layer => validMask(layer.detections[0].data, layer.detections[0].type)));
    assert.deepEqual(frame.layers.map(layer => layer.detections[0].data.space.originX), [10, 10, 10]);
    assert.equal(frame.layers[1].detections[0].data.voidValue, 0);
    assert.equal(frame.layers[2].detections[0].data.classId, 0);
    assert.equal(frame.layers[2].detections[0].data.confidence, 0);
});

test('invalid encoding, dimensions, image space and family-specific values are rejected', () => {
    const alpha = maskData(new SegmentationMaskT(null, maskBitmap(), OpacityMeaning.RegionOpacity));
    assert.equal(validMask(alpha, 'SegmentationMask'), true);
    for (const changes of [{encoding: 0}, {encoding: 99}, {space: null}, {width: 0}, {width: 0xffffffff},
        {pixels: new Uint8Array(3)}, {pixels: new Uint8Array(1)}, {meaning: 0}]) {
        assert.equal(validMask({...alpha, ...changes}, 'SegmentationMask'), false);
    }
    const instance = {...alpha, classId: null, confidence: null, labelSet: ''};
    assert.equal(validMask(instance, 'InstanceSegmentationMask'), true);
    for (const changes of [{pixels: new Uint8Array([0, 255])}, {classId: 0}, {confidence: NaN}]) {
        assert.equal(validMask({...instance, ...changes}, 'InstanceSegmentationMask'), false);
    }
    const semantic = {...alpha, labelSet: 'test:labels', voidValue: null};
    assert.equal(validMask(semantic, 'SemanticSegmentationMask'), true);
    assert.equal(validMask({...semantic, voidValue: 0}, 'SemanticSegmentationMask'), true);
    assert.equal(validMask({...semantic, voidValue: 256}, 'SemanticSegmentationMask'), false);
    assert.equal(validMask({...semantic, encoding: BitmapEncoding.Uint32LE, voidValue: 0xffffffff,
        pixels: new Uint8Array([0, 0, 0, 0, 0x78, 0x56, 0x34, 0x12])}, 'SemanticSegmentationMask'), true);
    assert.equal(validMask(maskData(null), 'SegmentationMask'), false);
});

test('mask adaptation avoids a redundant membership scan while consumers still reject invalid pixels', (t) => {
    const scan = t.mock.method(Uint8Array.prototype, 'every');
    const bitmap = maskBitmap();
    bitmap.pixels = [0, 255];
    const data = maskData(new InstanceSegmentationMaskT(null, bitmap));
    assert.equal(scan.mock.callCount(), 0);
    assert.equal(Object.hasOwn(data, 'valid'), false);
    assert.equal(validMask(data, 'InstanceSegmentationMask'), false);
    assert.equal(scan.mock.callCount(), 1);
});

test('box and track category IDs preserve absence and zero, and confidence is not coerced', () => {
    const envelope = new Envelope();
    envelope.add(new BoxDetectionsT(1, 0, layer(), [
        new BoxDetectionT(new ObjectMetaT(1n), null, NaN, null, 'unclassified'),
        new BoxDetectionT(new ObjectMetaT(2n), null, 0, 0, 'zero'),
    ]));
    const track = new ObjectTrackT();
    track.sourceConfidence = NaN;
    envelope.add(new ObjectTracksT(1, 0, layer(), [track]));
    const frame = decodeFrameResultsMessage({frame_results_encoding: FRAME_RESULTS_ENCODING,
        frame_results_packet_b64: Buffer.from(envelope.serialize()).toString('base64')}).frame_results;
    const boxes = frame.layers.find(item => item.payloadType === 'BoxDetections').detections;
    assert.equal(boxes[0].data.classId, null);
    assert.ok(Number.isNaN(boxes[0].data.confidence));
    assert.equal(boxes[1].data.classId, 0);
    assert.equal(boxes[1].data.confidence, 0);
    const tracked = frame.layers.find(item => item.payloadType === 'ObjectTracks').detections[0].data;
    assert.equal(tracked.classId, null);
    assert.ok(Number.isNaN(tracked.confidence));
});

test('embeddings preserve space, subject, multiple outputs and unusable values', () => {
    const envelope = new Envelope();
    const space = new EmbeddingSpaceT('test:a', 2, EmbeddingMetric.Cosine);
    envelope.add(new ObjectEmbeddingsT(1, 0, layer(), [
        new ObjectEmbeddingT(new ObjectMetaT(10n, 999n), [3, 4], space, 7n),
        new ObjectEmbeddingT(null, [1, 0], new EmbeddingSpaceT('test:b', 2, EmbeddingMetric.Cosine), 7n),
        new ObjectEmbeddingT(new ObjectMetaT(12n, 7n), [1, 0]),
        new ObjectEmbeddingT(null, [0, 0], space),
        new ObjectEmbeddingT(null, [NaN, 1], space),
        new ObjectEmbeddingT(null, [1, 0], new EmbeddingSpaceT('test:a', 3, EmbeddingMetric.Cosine)),
        new ObjectEmbeddingT(null, [1, 0], new EmbeddingSpaceT('test:a', 2, EmbeddingMetric.Unspecified)),
    ]));
    const frame = decodeFrameResultsMessage({frame_results_encoding: FRAME_RESULTS_ENCODING,
        frame_results_packet_b64: Buffer.from(envelope.serialize()).toString('base64')}).frame_results;
    const values = frame.layers[0].detections.map(item => item.data);
    assert.deepEqual(values.map(item => item.usable), [true, true, false, false, false, false, false]);
    assert.equal(values[0].subjectUuid, '7');
    assert.equal(values[0].parentUuid, '999');
    assert.equal(values[2].subjectUuid, null);
    assert.equal(values[1].space.id, 'test:b');
    assert.deepEqual(values[0].values, [3, 4]);
});

test('track labels are presentation only and preserve native score rounding', () => {
    const track = new ObjectTrackT();
    track.identity = new TrackIdentityT('tracker', 'session', 7n);
    track.text = 'person';
    track.sample = new TrackingSampleT(2n, 20, Clock.MediaDelta, State.Observed);
    for (const [score, expected] of [[.125, '0.12'], [-.125, '-0.12'], [-.0001, '-0.00']]) {
        track.association = new TrackAssociationT(Kind.CosineScore, score);
        assert.equal(trackLabel(track, true), `person [ID:7 REID:${expected}]`);
        assert.equal(trackLabel(track, false), 'person');
        assert.equal(track.text, 'person');
    }
    track.sample.state = State.Predicted;
    track.association = null;
    assert.equal(trackLabel(track, true), 'person [ID:7 PRED]');
});

test('rejects a packet from an incompatible producer identity', () => {
    const builder = new Builder(128);
    const offset = new WireEnvelopeT(
        [],
        'other_sdk',
        '0.1.0',
        '0'.repeat(64),
    ).pack(builder);
    WireEnvelope.finishWireEnvelopeBuffer(builder, offset);

    assert.throws(
        () => decodeFrameResultsMessage({
            frame_results_encoding: FRAME_RESULTS_ENCODING,
            frame_results_packet_b64: Buffer.from(builder.asUint8Array()).toString('base64'),
        }),
        /name_mismatch/,
    );
});

test('accepts same-major identities with different schema digests and rejects legacy versions', () => {
    const major = OPEN_PERCEPTION_KIT_VERSION.split('.')[0];
    for (const version of [OPEN_PERCEPTION_KIT_VERSION, `${major}.999.0`, '0.1.2', '9.9.9', 'invalid', null]) {
        const builder = new Builder(128);
        const offset = new WireEnvelopeT([], OPEN_PERCEPTION_KIT_NAME, version, 'different-digest').pack(builder);
        WireEnvelope.finishWireEnvelopeBuffer(builder, offset);
        const decode = () => decodeFrameResultsMessage({
            frame_results_encoding: FRAME_RESULTS_ENCODING,
            frame_results_packet_b64: Buffer.from(builder.asUint8Array()).toString('base64'),
        });
        if (version === OPEN_PERCEPTION_KIT_VERSION || version === `${major}.999.0`) {
            assert.deepEqual(decode().frame_results.layers, []);
        } else {
            assert.throws(decode, /version_mismatch/);
        }
    }
});

test('rejects unsupported encoding and malformed base64', () => {
    assert.throws(
        () => decodeFrameResultsMessage({frame_results_encoding: 'json'}),
        FrameResultsDecodeError,
    );
    assert.throws(
        () => decodeFrameResultsMessage({
            frame_results_encoding: FRAME_RESULTS_ENCODING,
            frame_results_packet_b64: 'not-base64',
        }),
        FrameResultsDecodeError,
    );
});

test('metadata connection reports disconnects and invalid packets clear the current frame', async () => {
    const originals = Object.fromEntries(['window', 'location', 'WebSocket', 'CustomEvent']
        .map((key) => [key, Object.getOwnPropertyDescriptor(globalThis, key)]));
    const events = [];
    const listeners = new Map();
    let socket;
    globalThis.window = {OPK_CONFIG: {}, dispatchEvent: (event) => events.push(event),
        addEventListener: (name, callback) => listeners.set(name, callback), setTimeout() {}};
    globalThis.location = {protocol: 'http:', hostname: 'localhost'};
    globalThis.CustomEvent = class {
        constructor(type, options) { this.type = type; this.detail = options.detail; }
    };
    globalThis.WebSocket = class {
        constructor() { socket = this; }
    };
    try {
        await import('../src/metadata-ws.js');
        socket.onopen();
        assert.deepEqual(events.at(-1).detail, {connected: true});
        socket.onmessage({data: JSON.stringify({
            frame_results_encoding: FRAME_RESULTS_ENCODING,
            frame_results_packet_b64: encodedFixture(),
        })});
        assert.ok(events.at(-1).detail.frame_results.layers.length > 0);
        assert.deepEqual(events.at(-1).detail.performance, {measurements: [
            {pixelFormat: '', producer: null, timings: [], frameRate: {fps: 30}},
        ]});
        socket.onmessage({data: JSON.stringify({frame_results_encoding: 'unsupported'})});
        assert.equal(events.at(-1).detail.frame_results, null);
        assert.ok(events.at(-1).detail.decode_error);
        socket.onmessage({data: '{'});
        assert.equal(events.at(-1).detail.frame_results, null);
        assert.equal(events.at(-1).detail.decode_error, 'Invalid metadata JSON');
        socket.onclose();
        assert.equal(events.at(-1).type, 'metadata-connection');
        assert.deepEqual(events.at(-1).detail, {connected: false});
        listeners.get('video-frame-metadata')({detail: {
            frame_results_encoding: FRAME_RESULTS_ENCODING,
            frame_results_packet_b64: encodedFixture(),
        }});
        assert.equal(events.at(-1).type, 'video-frame-results');
        assert.ok(events.at(-1).detail.layers.length > 0);
        listeners.get('video-frame-metadata')({detail: null});
        assert.equal(events.at(-1).detail, null);
        assert.equal(events.at(-2).type, 'video-frame-results');
        listeners.get('video-frame-metadata')({detail: {frame_results_encoding: 'invalid'}});
        assert.equal(events.at(-2).type, 'video-frame-reset');
        assert.equal(events.at(-1).type, 'video-frame-results');
        assert.equal(events.at(-1).detail, null);
    } finally {
        for (const [key, descriptor] of Object.entries(originals)) {
            if (descriptor) Object.defineProperty(globalThis, key, descriptor);
            else delete globalThis[key];
        }
    }
});
