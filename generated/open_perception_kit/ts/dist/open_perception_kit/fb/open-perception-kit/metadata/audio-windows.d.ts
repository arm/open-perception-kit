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
// Generated file. Do not edit.
// SDK users: change schemas or generator inputs, then regenerate this file.
import * as flatbuffers from 'flatbuffers';
import { AudioWindow, AudioWindowT } from '../../open-perception-kit/metadata/audio-window.js';
import { LayerInfo, LayerInfoT } from '../../open-perception-kit/metadata/layer-info.js';
export declare class AudioWindows implements flatbuffers.IUnpackableObject<AudioWindowsT> {
    bb: flatbuffers.ByteBuffer | null;
    bb_pos: number;
    __init(i: number, bb: flatbuffers.ByteBuffer): AudioWindows;
    static getRootAsAudioWindows(bb: flatbuffers.ByteBuffer, obj?: AudioWindows): AudioWindows;
    static getSizePrefixedRootAsAudioWindows(bb: flatbuffers.ByteBuffer, obj?: AudioWindows): AudioWindows;
    static bufferHasIdentifier(bb: flatbuffers.ByteBuffer): boolean;
    schemaMajor(): number;
    schemaMinor(): number;
    layer(obj?: LayerInfo): LayerInfo | null;
    windows(index: number, obj?: AudioWindow): AudioWindow | null;
    windowsLength(): number;
    static startAudioWindows(builder: flatbuffers.Builder): void;
    static addSchemaMajor(builder: flatbuffers.Builder, schemaMajor: number): void;
    static addSchemaMinor(builder: flatbuffers.Builder, schemaMinor: number): void;
    static addLayer(builder: flatbuffers.Builder, layerOffset: flatbuffers.Offset): void;
    static addWindows(builder: flatbuffers.Builder, windowsOffset: flatbuffers.Offset): void;
    static createWindowsVector(builder: flatbuffers.Builder, data: flatbuffers.Offset[]): flatbuffers.Offset;
    static startWindowsVector(builder: flatbuffers.Builder, numElems: number): void;
    static endAudioWindows(builder: flatbuffers.Builder): flatbuffers.Offset;
    static finishAudioWindowsBuffer(builder: flatbuffers.Builder, offset: flatbuffers.Offset): void;
    static finishSizePrefixedAudioWindowsBuffer(builder: flatbuffers.Builder, offset: flatbuffers.Offset): void;
    unpack(): AudioWindowsT;
    unpackTo(_o: AudioWindowsT): void;
}
export declare class AudioWindowsT implements flatbuffers.IGeneratedObject {
    schemaMajor: number;
    schemaMinor: number;
    layer: LayerInfoT | null;
    windows: (AudioWindowT)[];
    constructor(schemaMajor?: number, schemaMinor?: number, layer?: LayerInfoT | null, windows?: (AudioWindowT)[]);
    pack(builder: flatbuffers.Builder): flatbuffers.Offset;
}
