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
export declare class FilteredDetections implements flatbuffers.IUnpackableObject<FilteredDetectionsT> {
    bb: flatbuffers.ByteBuffer | null;
    bb_pos: number;
    __init(i: number, bb: flatbuffers.ByteBuffer): FilteredDetections;
    static getRootAsFilteredDetections(bb: flatbuffers.ByteBuffer, obj?: FilteredDetections): FilteredDetections;
    static getSizePrefixedRootAsFilteredDetections(bb: flatbuffers.ByteBuffer, obj?: FilteredDetections): FilteredDetections;
    static bufferHasIdentifier(bb: flatbuffers.ByteBuffer): boolean;
    schemaMajor(): number;
    schemaMinor(): number;
    layer(obj?: LayerInfo): LayerInfo | null;
    sourceProducer(): string | null;
    sourceProducer(optionalEncoding: flatbuffers.Encoding): string | Uint8Array | null;
    sourcePayloadType(): string | null;
    sourcePayloadType(optionalEncoding: flatbuffers.Encoding): string | Uint8Array | null;
    filteredObjectIds(index: number): bigint | null;
    filteredObjectIdsLength(): number;
    policyRevision(): bigint;
    static startFilteredDetections(builder: flatbuffers.Builder): void;
    static addSchemaMajor(builder: flatbuffers.Builder, schemaMajor: number): void;
    static addSchemaMinor(builder: flatbuffers.Builder, schemaMinor: number): void;
    static addLayer(builder: flatbuffers.Builder, layerOffset: flatbuffers.Offset): void;
    static addSourceProducer(builder: flatbuffers.Builder, sourceProducerOffset: flatbuffers.Offset): void;
    static addSourcePayloadType(builder: flatbuffers.Builder, sourcePayloadTypeOffset: flatbuffers.Offset): void;
    static addFilteredObjectIds(builder: flatbuffers.Builder, filteredObjectIdsOffset: flatbuffers.Offset): void;
    static createFilteredObjectIdsVector(builder: flatbuffers.Builder, data: bigint[]): flatbuffers.Offset;
    static startFilteredObjectIdsVector(builder: flatbuffers.Builder, numElems: number): void;
    static addPolicyRevision(builder: flatbuffers.Builder, policyRevision: bigint): void;
    static endFilteredDetections(builder: flatbuffers.Builder): flatbuffers.Offset;
    static finishFilteredDetectionsBuffer(builder: flatbuffers.Builder, offset: flatbuffers.Offset): void;
    static finishSizePrefixedFilteredDetectionsBuffer(builder: flatbuffers.Builder, offset: flatbuffers.Offset): void;
    unpack(): FilteredDetectionsT;
    unpackTo(_o: FilteredDetectionsT): void;
}
export declare class FilteredDetectionsT implements flatbuffers.IGeneratedObject {
    schemaMajor: number;
    schemaMinor: number;
    layer: LayerInfoT | null;
    sourceProducer: string | Uint8Array | null;
    sourcePayloadType: string | Uint8Array | null;
    filteredObjectIds: (bigint)[];
    policyRevision: bigint;
    constructor(schemaMajor?: number, schemaMinor?: number, layer?: LayerInfoT | null, sourceProducer?: string | Uint8Array | null, sourcePayloadType?: string | Uint8Array | null, filteredObjectIds?: (bigint)[], policyRevision?: bigint);
    pack(builder: flatbuffers.Builder): flatbuffers.Offset;
}
