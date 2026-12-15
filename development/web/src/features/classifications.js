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
import {classificationHeading, drawClassification, drawPersonClassification} from '../overlay-drawing.js';

export default defineFeature({
    id: 'classifications', label: 'Classifications',
    accepts: (source) => ['Classifications', 'PersonPresences', 'ScopedPersonPresences'].includes(source.payloadType),
    resolve(result) {
        let invalid = false;
        const items = result.items.map(item => {
            if (!validClassificationContext(item.data) || item.data.observedImage && item.data.observedImage.spatialValid !== true)
                invalid = true;
            if (item.type !== 'PersonClassification') return item;
            const {subject, observedImage} = item.data;
            const coverage = validClassificationContext(item.data) && subject?.type !== 'AudioWindow'
                && observedImage?.spatialValid === true ? observedImage : null;
            return {...item, coverage};
        });
        return {...result, items, ...(invalid || items.some(item => item.type === 'PersonClassification' && !item.coverage)
            ? {state: 'partial', message: 'Assessment subjects or coverage are missing, invalid or ambiguous; affected spatial content omitted.'} : {})};
    },
    render({ctx, mapper, layout, now}, resolved, settings) {
        for (const {type, data, layer, coverage} of resolved.items) {
            if (type === 'PersonClassification' && coverage)
                drawPersonClassification(ctx, data, mapper.rect(coverage), now, settings.color, mapper.display);
            if (type !== 'Classification') continue;
            if (!validClassificationContext(data)) continue;
            const observed = data.observedImage;
            if (observed && !observed.spatialValid) continue;
            let heading = classificationHeading(layer);
            if (observed) {
                const box = mapper.rect(observed);
                ctx.strokeStyle = settings.color;
                ctx.lineWidth = 2;
                ctx.strokeRect(box.x, box.y, box.width, box.height);
                heading += ` [area ${observed.x},${observed.y} ${observed.width}x${observed.height} of ${observed.frameWidth}x${observed.frameHeight}]`;
            } else if (data.subject && data.subject.type !== 'AudioWindow') heading += ' [coverage unknown]';
            const right = layer.compositingMode === 'bottomRight';
            const side = right ? 'right' : 'left';
            layout[side] += drawClassification(ctx, data, mapper.display, settings.color,
                heading, right, layout[side]);
        }
    },
});
