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
import { LayerInfo, LayerInfoT } from '../../open-perception-kit/metadata/layer-info.js';
import { SpeakerDiarization, SpeakerDiarizationT } from '../../open-perception-kit/metadata/speaker-diarization.js';
export declare class SpeakerDiarizations implements flatbuffers.IUnpackableObject<SpeakerDiarizationsT> {
    bb: flatbuffers.ByteBuffer | null;
    bb_pos: number;
    __init(i: number, bb: flatbuffers.ByteBuffer): SpeakerDiarizations;
    static getRootAsSpeakerDiarizations(bb: flatbuffers.ByteBuffer, obj?: SpeakerDiarizations): SpeakerDiarizations;
    static getSizePrefixedRootAsSpeakerDiarizations(bb: flatbuffers.ByteBuffer, obj?: SpeakerDiarizations): SpeakerDiarizations;
    static bufferHasIdentifier(bb: flatbuffers.ByteBuffer): boolean;
    schemaMajor(): number;
    schemaMinor(): number;
    layer(obj?: LayerInfo): LayerInfo | null;
    diarizations(index: number, obj?: SpeakerDiarization): SpeakerDiarization | null;
    diarizationsLength(): number;
    static startSpeakerDiarizations(builder: flatbuffers.Builder): void;
    static addSchemaMajor(builder: flatbuffers.Builder, schemaMajor: number): void;
    static addSchemaMinor(builder: flatbuffers.Builder, schemaMinor: number): void;
    static addLayer(builder: flatbuffers.Builder, layerOffset: flatbuffers.Offset): void;
    static addDiarizations(builder: flatbuffers.Builder, diarizationsOffset: flatbuffers.Offset): void;
    static createDiarizationsVector(builder: flatbuffers.Builder, data: flatbuffers.Offset[]): flatbuffers.Offset;
    static startDiarizationsVector(builder: flatbuffers.Builder, numElems: number): void;
    static endSpeakerDiarizations(builder: flatbuffers.Builder): flatbuffers.Offset;
    static finishSpeakerDiarizationsBuffer(builder: flatbuffers.Builder, offset: flatbuffers.Offset): void;
    static finishSizePrefixedSpeakerDiarizationsBuffer(builder: flatbuffers.Builder, offset: flatbuffers.Offset): void;
    unpack(): SpeakerDiarizationsT;
    unpackTo(_o: SpeakerDiarizationsT): void;
}
export declare class SpeakerDiarizationsT implements flatbuffers.IGeneratedObject {
    schemaMajor: number;
    schemaMinor: number;
    layer: LayerInfoT | null;
    diarizations: (SpeakerDiarizationT)[];
    constructor(schemaMajor?: number, schemaMinor?: number, layer?: LayerInfoT | null, diarizations?: (SpeakerDiarizationT)[]);
    pack(builder: flatbuffers.Builder): flatbuffers.Offset;
}
