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

import {defineFeature} from '../overlay-feature.js';
import {drawTextChip} from '../overlay-drawing.js';
import {sourceKey} from '../overlay-sources.js';
import {roiColor, roiStageLabel} from '../roi-presentation.js';

// ROI outlines follow current frame producers, independently of saved overlay preferences.
export function inferenceRegionOverlays(index, edited = null) {
    const sources = new Map((index.byPayload.get('InferenceRegion') || []).map(output => [sourceKey(output.source), output.source]));
    return [...sources.values()].filter(source => !edited || source.producerComponent !== 'gstreamer/opkinfer'
        || source.producerInstanceId !== edited.producerId || source.inferElementId !== edited.inferId)
        .map(source => ({featureId: 'inference-region', selection: {primary: source}, enabled: true, settings: {},
            sourceLabel: roiStageLabel({producerId: source.producerInstanceId, inferId: source.inferElementId})}));
}

export default defineFeature({
    id: 'inference-region', label: 'Inference region',
    requiresFreshMatch: true,
    defaults: {opacity: 1},
    controls: [],
    accepts: source => source.payloadType === 'InferenceRegion',
    resolve(result) {
        if (result.items.length !== 1) return {...result, items: [], state: 'ambiguous',
            message: 'Expected one inference region from the selected source.'};
        const {type, data} = result.items[0];
        // spatialValid is the decoder's validation of the unique producer and FrameContext.
        // Require the explicit pixel basis here too: the mapper must never infer one for ROI.
        if (type !== 'InferenceRegion' || data.spatialValid !== true
            || typeof data.explicitlyConfigured !== 'boolean'
            || ![data.x, data.y, data.width, data.height, data.frameWidth, data.frameHeight].every(Number.isSafeInteger)
            || data.x < 0 || data.y < 0 || data.width <= 0 || data.height <= 0
            || data.x + data.width > data.frameWidth || data.y + data.height > data.frameHeight
            || !data.explicitlyConfigured && (data.x !== 0 || data.y !== 0
                || data.width !== data.frameWidth || data.height !== data.frameHeight)) {
            return {...result, items: [], state: 'unsupported', message: 'Inference region geometry is unavailable.'};
        }
        return result;
    },
    render({ctx, mapper, video, overlay, layout}, resolved) {
        if (!resolved.items.length || !(video.videoWidth > 0 && video.videoHeight > 0)) return;
        const region = resolved.items[0].data;
        const box = mapper.rect(region);
        const display = mapper.display;
        const source = resolved.output.source;
        const color = roiColor({producerId: source.producerInstanceId, inferId: source.inferElementId});
        ctx.save();
        ctx.beginPath();
        ctx.rect(display.x, display.y, display.width, display.height);
        ctx.clip();
        ctx.strokeStyle = color;
        ctx.lineWidth = 2;
        ctx.setLineDash([]);
        ctx.strokeRect(box.x, box.y, box.width, box.height);
        const kind = region.explicitlyConfigured ? 'ROI' : 'Full frame';
        const label = overlay?.sourceLabel ? `${overlay.sourceLabel} · ${kind}` : kind;
        ctx.font = '13px monospace';
        const width = ctx.measureText(label).width + 8;
        const height = 17;
        if (width <= display.width && height <= display.height) {
            const labels = layout.roiLabels ||= new Map();
            const anchor = `${box.x},${box.y}`;
            const offset = labels.get(anchor) || 0;
            labels.set(anchor, offset + height);
            const start = Math.max(display.y, Math.min(box.y + 4, display.y + display.height - height));
            const direction = start > display.y + display.height / 2 ? -1 : 1;
            const room = direction === 1 ? display.y + display.height - height - start : start - display.y;
            const preferredOffset = Math.floor(room / height) * height;
            const y = offset <= preferredOffset ? start + direction * offset
                : start - direction * (offset - preferredOffset);
            if (y >= display.y && y + height <= display.y + display.height) drawTextChip(ctx, label,
                Math.max(display.x, Math.min(box.x + 4, display.x + display.width - width)),
                y,
                13, color);
        }
        ctx.restore();
    },
});
