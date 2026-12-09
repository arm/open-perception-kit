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
import {validClassificationContext} from '../classification-results.js';
import {inferenceCrop} from '../image-geometry.js';
import {classificationHeading, drawClassification, drawPersonClassification} from '../overlay-drawing.js';

export default defineFeature({
    id: 'classifications', label: 'Classifications',
    accepts: (source) => ['Classifications', 'PersonPresences'].includes(source.payloadType),
    resolve(result, index) {
        const items = result.items.map(item => {
            if (item.type !== 'PersonClassification') return item;
            const {subject} = item.data;
            const inferId = item.layer.inferElementId;
            let coverage = null;
            if (subject?.valid && subject.type === 'Rect' && !inferId) coverage = subject.data;
            if (subject?.valid && inferId && ['VideoFrame', 'Rect'].includes(subject.type)) {
                // Match the effective infer ID, not the region's GStreamer name:
                // explicit infer-id aliases also namespace the Op producer IDs.
                const regions = (index.byPayload.get('InferenceRegion') || []).flatMap(output => output.items)
                    .filter(region => inferId && region.layer.inferElementId === inferId);
                if (item.layer.producer?.instanceId?.startsWith(`${inferId}/`) && regions.length === 1
                    && regions[0].data.spatialValid === true) {
                    const region = regions[0].data;
                    if (subject.type === 'Rect') coverage = inferenceCrop(subject.data, region);
                    else if (region.frameId === item.data.subjectUuid) coverage = region;
                }
            }
            return {...item, coverage};
        });
        return {...result, items, ...(items.some(item => item.type === 'PersonClassification' && !item.coverage)
            ? {state: 'partial', message: 'Person-presence coverage is missing, invalid or ambiguous.'} : {})};
    },
    render({ctx, mapper, layout, now}, resolved, settings) {
        for (const {type, data, layer, coverage} of resolved.items) {
            if (type === 'PersonClassification' && coverage)
                drawPersonClassification(ctx, data, mapper.rect(coverage), now, settings.color, mapper.display);
            if (type !== 'Classification') continue;
            if (!validClassificationContext(data)) continue;
            const right = layer.compositingMode === 'bottomRight';
            const side = right ? 'right' : 'left';
            layout[side] += drawClassification(ctx, data, mapper.display, settings.color,
                classificationHeading(layer), right, layout[side]);
        }
    },
});
