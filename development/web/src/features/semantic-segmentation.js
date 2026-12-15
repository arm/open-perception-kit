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
import {CLASS_CONTROLS, MASK_CONTROLS, MAX_CLASSES, MAX_MASK_PIXELS, classStyle, classLegend, classRenderSignature, withClassSettings, maskGeometryError, maskValueReader, maskPlacement} from './segmentation.js';
const presentClasses = new WeakMap();
const surfaces = new WeakMap();
const resolvedFrames = new WeakMap();

function classesIn(mask) {
    if (!mask) return new Set();
    if (!presentClasses.has(mask)) {
        // Hidden overlays still need presence, without allocating a raster.
        const seen = new Set();
        const sample = maskValueReader(mask);
        for (let i = 0; i < mask.width * mask.height; i++) {
            const id = sample(i);
            if (id !== mask.voidValue) seen.add(id);
            if (seen.size > MAX_CLASSES) break;
        }
        presentClasses.set(mask, seen);
    }
    return presentClasses.get(mask);
}

function colorize(mask, settings) {
    const colors = new Map([...classesIn(mask)].map(id => {
        const style = classStyle(id, settings);
        const rgb = style.color.slice(1).match(/../g).map(hex => parseInt(hex, 16));
        return [id, [...rgb, style.enabled ? Math.round(style.opacity * 255) : 0]];
    }));
    const rgba = new Uint8ClampedArray(mask.width * mask.height * 4);
    const sample = maskValueReader(mask);
    for (let i = 0; i < mask.width * mask.height; i++) {
        const id = sample(i);
        if (id === mask.voidValue) continue;
        const color = colors.get(id);
        const offset = i * 4;
        rgba[offset] = color[0];
        rgba[offset + 1] = color[1];
        rgba[offset + 2] = color[2];
        rgba[offset + 3] = color[3];
    }
    return rgba;
}

function resolve(result) {
    if (resolvedFrames.has(result.output)) return resolvedFrames.get(result.output);
    const finish = value => { resolvedFrames.set(result.output, value); return value; };
    const items = result.items.filter(item => item.type === 'SemanticSegmentationMask');
    const invalid = (state, message) => finish({...result, items: [], masks: [], present: new Set(), state, message});
    const masks = items.map(item => item.data);
    // Bound aggregate work and cached raster memory, not just each individual map.
    if (masks.length > 512 || masks.reduce((sum, mask) => sum + (mask?.width || 0) * (mask?.height || 0), 0) > MAX_MASK_PIXELS)
        return invalid('unsupported', 'Too many mask samples for this source.');
    const present = new Set();
    for (const mask of masks) {
        const error = maskGeometryError(mask || {}, 'SemanticSegmentationMask');
        if (error) return invalid(error.state, error.message);
        if (['frameId', 'width', 'height'].some(key => mask.space[key] !== masks[0].space[key]))
            return invalid('unsupported', 'Class maps have incompatible source frames or dimensions.');
        if (mask.labelSet !== masks[0].labelSet) return invalid('unsupported', 'Class maps have different label sets.');
        classesIn(mask).forEach(id => present.add(id));
        if (present.size > MAX_CLASSES) return invalid('unsupported', `Too many classes (maximum ${MAX_CLASSES}).`);
    }
    return finish({...result, items, masks, present});
}

function release(overlay) {
    for (const surface of surfaces.get(overlay) || []) surface.canvas.width = surface.canvas.height = 0;
    surfaces.delete(overlay);
}

function render({ctx, mapper, overlay}, resolved, settings = resolved.settings) {
    const masks = resolved.masks || [];
    if (!masks.length) { release(overlay); return; }
    const signature = classRenderSignature(settings);
    const current = surfaces.get(overlay) || [];
    for (let index = masks.length; index < current.length; index++)
        current[index].canvas.width = current[index].canvas.height = 0;
    current.length = masks.length;
    for (const [index, mask] of masks.entries()) {
        if (!current[index]) {
            const canvas = document.createElement('canvas');
            current[index] = {canvas, context: canvas.getContext('2d')};
        }
        const surface = current[index];
        if (surface.mask !== mask || surface.signature !== signature
            || surface.canvas.width !== mask.width || surface.canvas.height !== mask.height) {
            if (surface.canvas.width !== mask.width) surface.canvas.width = mask.width;
            if (surface.canvas.height !== mask.height) surface.canvas.height = mask.height;
            surface.context.putImageData(new ImageData(colorize(mask, settings), mask.width, mask.height), 0, 0);
            surface.mask = mask;
            surface.signature = signature;
        }
        ctx.imageSmoothingEnabled = false;
        ctx.drawImage(surface.canvas, ...maskPlacement(mask.space, mapper.display));
    }
    surfaces.set(overlay, current); // Retain slots only for the current masks, including empty results.
}

export default withClassSettings(defineFeature({
    id: 'semantic-segmentation', label: 'Semantic segmentation', renderOrder: -1,
    accepts: source => source.payloadType === 'SemanticSegmentationMasks',
    controls: MASK_CONTROLS,
    defaults: () => ({classes: {}}),
    classControls: CLASS_CONTROLS,
    resolve, render, release,
    legend(resolved, settings = resolved.settings) {
        const message = !resolved.masks?.length ? resolved.message || 'No class map in the displayed frame.' : '';
        return {...classLegend(resolved.present || new Set(), settings, message),
            presenceLabels: ['Present in masks', 'Absent from masks']};
    },
}));
