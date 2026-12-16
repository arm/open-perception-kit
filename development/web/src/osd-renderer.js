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

import {createCoordinateMapper} from './overlay-drawing.js';
import {resolveOverlay} from './overlay-features.js';

// Only current raster owners, not frame history. Detect removals even when the
// caller supplies a replacement overlay list rather than a UI remove event.
const rasterOwners = new WeakMap();

export function renderOsd(canvas, video, index, overlays = [], {now = Date.now(), displayedFrameMatched = false} = {}) {
    const dpr = window.devicePixelRatio || 1;
    const pixelWidth = Math.max(1, Math.round(canvas.clientWidth * dpr));
    const pixelHeight = Math.max(1, Math.round(canvas.clientHeight * dpr));
    if (canvas.width !== pixelWidth || canvas.height !== pixelHeight) {
        canvas.width = pixelWidth;
        canvas.height = pixelHeight;
    }
    const ctx = canvas.getContext('2d');
    const width = canvas.width / dpr;
    const height = canvas.height / dpr;
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, width, height);
    const previous = rasterOwners.get(canvas);
    if (!index.frame) {
        previous?.forEach((feature, overlay) => feature.release(overlay));
        rasterOwners.delete(canvas);
        return;
    }

    const mapper = createCoordinateMapper({canvasWidth: width, canvasHeight: height,
        videoWidth: video.videoWidth, videoHeight: video.videoHeight, perception: index.frame});
    const target = {ctx, canvas, video, mapper, layout: {left: 0, right: 0, performanceY: 10}, now, displayedFrameMatched};
    const passes = [];
    let current;
    for (const overlay of overlays) {
        if (!overlay.enabled) continue;
        const resolved = resolveOverlay(index, overlay, {displayedFrameMatched});
        if (['waiting', 'unsupported'].includes(resolved.state) || resolved.settings.opacity <= 0) continue;
        if (resolved.feature.release) (current ??= new Map()).set(overlay, resolved.feature);
        passes.push({overlay, resolved, method: 'render', order: resolved.feature.renderOrder ?? 0});
        if (resolved.feature.renderAnnotations) passes.push({overlay, resolved, method: 'renderAnnotations', order: 0});
    }
    previous?.forEach((feature, overlay) => {
        if (current?.get(overlay) !== feature) feature.release(overlay);
    });
    if (current) rasterOwners.set(canvas, current);
    else rasterOwners.delete(canvas);
    // Raster features may also contribute annotations at the normal drawing priority.
    for (const {overlay, resolved, method} of passes.sort((a, b) => a.order - b.order)) {
        ctx.save();
        try {
            ctx.globalAlpha = resolved.settings.opacity ?? 1;
            resolved.feature[method]({...target, overlay}, resolved, resolved.settings);
        } finally {
            ctx.restore();
        }
    }
}
