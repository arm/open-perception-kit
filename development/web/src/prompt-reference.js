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

// Preserve the full decoded video frame, without browser overlays or CSS transforms.
export function validateReferenceSize(width, height, capability) {
    if (!Number.isInteger(width) || !Number.isInteger(height) || width < 1 || height < 1
        || width > capability.maxReferenceDimension || height > capability.maxReferenceDimension
        || width * height * 3 > capability.maxReferenceBytes || width * height * 3 > capability.maxSerializedBytes) {
        throw new Error(`Reference must fit ${capability.maxReferenceDimension} pixels per side and the target RGB byte limit. Use a lower-resolution video stream.`);
    }
}

export function rgbaToRgb(rgba) {
    const pixels = new Uint8Array(rgba.length / 4 * 3);
    for (let source = 0, destination = 0; source < rgba.length; source += 4, destination += 3) {
        pixels[destination] = rgba[source];
        pixels[destination + 1] = rgba[source + 1];
        pixels[destination + 2] = rgba[source + 2];
    }
    return pixels;
}

export function capturePromptReference(video, capability, {document = globalThis.document} = {}) {
    if (video.readyState < 2 || !video.videoWidth || !video.videoHeight) {
        throw new Error('Wait for a decoded video frame before taking a snapshot.');
    }
    validateReferenceSize(video.videoWidth, video.videoHeight, capability);
    const canvas = document.createElement('canvas');
    canvas.width = video.videoWidth;
    canvas.height = video.videoHeight;
    const context = canvas.getContext('2d', {colorSpace: 'srgb', willReadFrequently: true});
    context.drawImage(video, 0, 0);
    const rgba = context.getImageData(0, 0, canvas.width, canvas.height).data;
    return {width: canvas.width, height: canvas.height, pixels: rgbaToRgb(rgba), canvas};
}
