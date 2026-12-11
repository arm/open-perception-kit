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

import {INPUT_VERSION, targetKey, validTarget} from './pipeline-input-client.js';
import {roiErrors, roiKey, roiPixels, validSourceSize} from './roi-geometry.js';
import {resolveOverlay} from './overlay-features.js';

export function displayedRegion(index, port) {
    if (!index || !port?.source?.available) return null;
    const identity = port.outputIdentity;
    const outputs = (index.byPayload.get('InferenceRegion') || []).filter(output =>
        output.source.producerComponent === 'gstreamer/opkinfer'
        && output.source.producerInstanceId === identity?.producerId && output.source.inferElementId === identity?.inferId);
    if (outputs.length !== 1) return null;
    const source = outputs[0].source;
    const resolved = resolveOverlay(index, {featureId: 'inference-region', selection: {primary: source}, settings: {}}, {displayedFrameMatched: true});
    if (resolved.state !== 'ready' || resolved.items.length !== 1) return null;
    const region = resolved.items[0].data;
    return region.frameWidth === port.source.width && region.frameHeight === port.source.height ? {source, region} : null;
}

function portStatus(port, pipeline, connected) {
    const supported = Boolean(connected && port?.supported === true && port.version === INPUT_VERSION
        && validTarget(port.target) && Number.isSafeInteger(port.configurationId) && port.configurationId >= 0);
    const stopped = !pipeline || ['READY', 'NULL'].includes(pipeline.state) || pipeline.pending === 'READY';
    const reason = !connected ? 'Control disconnected. Waiting for fresh state.'
        : !supported ? 'ROI input is unavailable for this stage.'
            : stopped ? 'Waiting for video. Start the pipeline to edit ROI.'
                : pipeline.pending ? 'Pipeline is changing state.'
                    : !['PAUSED', 'PLAYING'].includes(pipeline.state) || !port.source?.available || !validSourceSize(port.source)
                        ? 'Waiting for negotiated video dimensions.' : '';
    return {supported, stopped, reason};
}

export function editableRegions(index, models, pipeline, connected) {
    const ports = models.flatMap(model => model.inputPorts || []).filter(port => validTarget(port?.target));
    const targets = new Map(), identities = new Map();
    const identityKey = port => JSON.stringify([port.outputIdentity?.producerId, port.outputIdentity?.inferId]);
    for (const port of ports) {
        const target = targetKey(port.target), identity = identityKey(port);
        targets.set(target, (targets.get(target) || 0) + 1);
        identities.set(identity, (identities.get(identity) || 0) + 1);
    }
    return ports.flatMap(port => {
        if (targets.get(targetKey(port.target)) !== 1 || identities.get(identityKey(port)) !== 1
            || portStatus(port, pipeline, connected).reason) return [];
        const displayed = displayedRegion(index, port);
        return displayed ? [{port, region: displayed.region}] : [];
    });
}

// Only the open editor's transient draft/readback, never a runtime ROI registry or persisted state.
export class RoiEditorState {
    constructor() { this.revision = 0; this.editRevision = 0; this.close(); }
    invalidate() {
        this.revision++;
        this.editRevision++;
        this.known = false;
        this.draft = undefined;
        this.confirmed = undefined;
        this.dirty = false;
        this.pending = false;
    }
    close() { this.invalidate(); this.target = null; this.port = null; this.basis = ''; }
    open(target) { this.close(); this.target = structuredClone(target); }
    observe(models, pipeline, connected) {
        const ports = models.flatMap(model => model.inputPorts || []).filter(port => targetKey(port.target) === targetKey(this.target));
        const port = ports.length === 1 ? ports[0] : null;
        const {supported, stopped, reason} = portStatus(port, pipeline, connected);
        const basis = JSON.stringify([supported, stopped, port?.configurationId, port?.source?.available,
            port?.source?.width, port?.source?.height, port?.outputIdentity?.producerId, port?.outputIdentity?.inferId]);
        const changed = basis !== this.basis;
        if (changed) this.invalidate();
        this.basis = basis;
        this.port = port;
        this.canRead = supported;
        this.reason = reason;
        return changed;
    }
    accept(result, revision, editRevision = this.editRevision) {
        if (revision !== this.revision || result.configurationId !== this.port?.configurationId
            || targetKey(result.target) !== targetKey(this.target)) return false;
        if (result.source.available !== this.port.source?.available
            || result.source.available && (result.source.width !== this.port.source.width || result.source.height !== this.port.source.height)
            || result.outputIdentity.producerId !== this.port.outputIdentity?.producerId
            || result.outputIdentity.inferId !== this.port.outputIdentity?.inferId) return false;
        this.known = true;
        this.confirmed = structuredClone(result.value);
        if (editRevision === this.editRevision) this.restore();
        else this.dirty = roiKey(this.draft) !== roiKey(this.currentValue);
        return true;
    }
    get currentValue() {
        const pixels = this.port?.source?.available ? roiPixels(this.confirmed, this.port.source) : null;
        return this.confirmed === null ? null : pixels ? {...pixels, units: 'pixels'} : undefined;
    }
    restore() {
        this.draft = this.currentValue;
        this.dirty = false;
        this.editRevision++;
    }
    edit(value) {
        this.draft = value;
        this.dirty = this.pending || roiKey(value) !== roiKey(this.currentValue);
        this.editRevision++;
    }
    get pixels() { return this.known && this.port?.source?.available ? roiPixels(this.draft, this.port.source) : null; }
    get editable() { return this.canRead && this.known && !this.reason; }
    get errors() { return roiErrors(this.draft, this.port?.source?.available ? this.port.source : null); }
    get canCommit() { return this.editable && !this.pending && this.dirty && !Object.keys(this.errors).length; }
    get reportDiffers() { return this.known && roiKey(this.port?.value) !== roiKey(this.confirmed); }
    request(operation) {
        if (operation === 'set' && !this.canCommit) throw new Error('ROI is not ready to update.');
        return {operation, target: structuredClone(this.target), configurationId: this.port.configurationId,
            ...(operation === 'set' ? {value: structuredClone(this.draft),
                ...(this.draft === null ? {} : {expectedSource: {width: this.port.source.width, height: this.port.source.height}})} : {})};
    }
}
