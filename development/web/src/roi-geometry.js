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

import {calculateContainedRect} from './overlay-drawing.js';

export const ROI_FIELDS = ['x', 'y', 'width', 'height'];
export const validSourceSize = source => Number.isInteger(source?.width) && source.width > 0 && source.width <= 0xffffffff
    && Number.isInteger(source?.height) && source.height > 0 && source.height <= 0xffffffff;

// Numeric fields are never clipped. Pixel endpoint rounding matches the native ROI contract.
export function roiErrors(value, source = null) {
    if (value === null) return {};
    if (!value || typeof value !== 'object' || Array.isArray(value)) return {width: 'Enter a rectangle or choose Full frame.'};
    const errors = {};
    const pixels = value.units === 'pixels';
    if (Object.keys(value).some(key => ![...ROI_FIELDS, 'units'].includes(key))
        || value.units !== undefined && !['normalized', 'pixels'].includes(value.units)) {
        return {width: 'Unsupported ROI fields or units.'};
    }
    for (const key of ROI_FIELDS) {
        const number = value[key];
        const extent = key === 'width' || key === 'height';
        if (!Number.isFinite(number) || (pixels && !Number.isInteger(number)))
            errors[key] = pixels ? 'Enter an integer number of source pixels.' : 'Enter a finite number.';
        else if (number < 0 || extent && number === 0)
            errors[key] = extent ? 'Extent must be greater than zero.' : 'Coordinate must not be negative.';
    }
    const limits = pixels ? source || {width: 0xffffffff, height: 0xffffffff} : {width: 1, height: 1};
    for (const [origin, extent] of [['x', 'width'], ['y', 'height']]) {
        if (errors[origin] || errors[extent]) continue;
        if (value[origin] >= limits[extent]) errors[origin] = 'Coordinate must be inside the source image.';
        if (value[origin] + value[extent] > limits[extent]) errors[extent] = 'Rectangle must fit inside the source image.';
        if (!pixels && source && Math.round((value[origin] + value[extent]) * source[extent]) <= Math.round(value[origin] * source[extent]))
            errors[extent] = 'Region must cover at least one source pixel.';
    }
    return errors;
}

export function roiPixels(value, source) {
    if (!validSourceSize(source) || Object.keys(roiErrors(value, source)).length) return null;
    if (value === null) return {x: 0, y: 0, width: source.width, height: source.height};
    if (value.units === 'pixels') return Object.fromEntries(ROI_FIELDS.map(key => [key, value[key]]));
    const x = Math.round(value.x * source.width), y = Math.round(value.y * source.height);
    return {x, y, width: Math.round((value.x + value.width) * source.width) - x,
        height: Math.round((value.y + value.height) * source.height) - y};
}

export function pixelsToRoi(rect, units, source) {
    if (units === 'pixels') return {...rect, units};
    const x = rect.x / source.width, y = rect.y / source.height;
    return {x, y, width: (rect.x + rect.width) / source.width - x,
        height: (rect.y + rect.height) / source.height - y};
}

export function roiKey(value) {
    return value === null ? 'null' : JSON.stringify([value?.units || 'normalized', ...ROI_FIELDS.map(key => value?.[key])]);
}

export function pointerPosition(clientX, clientY, bounds, cssWidth, cssHeight, videoWidth, videoHeight, source, mirrorX = false) {
    if (![bounds.width, bounds.height, cssWidth, cssHeight, videoWidth, videoHeight].every(value => Number.isFinite(value) && value > 0)
        || !validSourceSize(source)) return null;
    const display = calculateContainedRect(cssWidth, cssHeight, videoWidth, videoHeight);
    let x = (clientX - bounds.left) * cssWidth / bounds.width;
    if (mirrorX) x = cssWidth - x;
    const y = (clientY - bounds.top) * cssHeight / bounds.height;
    const sourceX = (x - display.x) * source.width / display.width;
    const sourceY = (y - display.y) * source.height / display.height;
    return {x: Math.max(0, Math.min(source.width, sourceX)), y: Math.max(0, Math.min(source.height, sourceY)),
        cssX: x, cssY: y, inside: sourceX >= 0 && sourceY >= 0 && sourceX <= source.width && sourceY <= source.height};
}

export function dragRegion(mode, start, end, base, source) {
    const clamp = (value, max) => Math.max(0, Math.min(max, Math.round(value)));
    if (mode === 'move') return {...base,
        x: clamp(base.x + end.x - start.x, source.width - base.width),
        y: clamp(base.y + end.y - start.y, source.height - base.height)};
    let left = mode === 'draw' ? clamp(start.x, source.width) : base.x;
    let top = mode === 'draw' ? clamp(start.y, source.height) : base.y;
    let right = mode === 'draw' ? clamp(end.x, source.width) : base.x + base.width;
    let bottom = mode === 'draw' ? clamp(end.y, source.height) : base.y + base.height;
    if (mode !== 'draw') {
        if (mode.includes('w')) left = clamp(base.x + end.x - start.x, source.width);
        if (mode.includes('e')) right = clamp(base.x + base.width + end.x - start.x, source.width);
        if (mode.includes('n')) top = clamp(base.y + end.y - start.y, source.height);
        if (mode.includes('s')) bottom = clamp(base.y + base.height + end.y - start.y, source.height);
    }
    return {x: Math.min(left, right), y: Math.min(top, bottom), width: Math.abs(right - left), height: Math.abs(bottom - top)};
}

export function regionHandles(box) {
    return [['nw', 0, 0], ['n', .5, 0], ['ne', 1, 0], ['e', 1, .5],
        ['se', 1, 1], ['s', .5, 1], ['sw', 0, 1], ['w', 0, .5]]
        .map(([mode, x, y]) => ({mode, x: box.x + x * box.width, y: box.y + y * box.height}));
}

export function hitRegion(point, box) {
    if (!box) return 'draw';
    const handle = regionHandles(box).find(handle => Math.abs(handle.x - point.cssX) <= 8 && Math.abs(handle.y - point.cssY) <= 8);
    if (handle) return handle.mode;
    return point.cssX >= box.x && point.cssX <= box.x + box.width && point.cssY >= box.y && point.cssY <= box.y + box.height ? 'move' : 'draw';
}
