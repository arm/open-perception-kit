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
export declare class FrameIdentity implements flatbuffers.IUnpackableObject<FrameIdentityT> {
    bb: flatbuffers.ByteBuffer | null;
    bb_pos: number;
    __init(i: number, bb: flatbuffers.ByteBuffer): FrameIdentity;
    static getRootAsFrameIdentity(bb: flatbuffers.ByteBuffer, obj?: FrameIdentity): FrameIdentity;
    static getSizePrefixedRootAsFrameIdentity(bb: flatbuffers.ByteBuffer, obj?: FrameIdentity): FrameIdentity;
    static bufferHasIdentifier(bb: flatbuffers.ByteBuffer): boolean;
    schemaMajor(): number;
    schemaMinor(): number;
    frameId(): bigint | null;
    static startFrameIdentity(builder: flatbuffers.Builder): void;
    static addSchemaMajor(builder: flatbuffers.Builder, schemaMajor: number): void;
    static addSchemaMinor(builder: flatbuffers.Builder, schemaMinor: number): void;
    static addFrameId(builder: flatbuffers.Builder, frameId: bigint): void;
    static endFrameIdentity(builder: flatbuffers.Builder): flatbuffers.Offset;
    static finishFrameIdentityBuffer(builder: flatbuffers.Builder, offset: flatbuffers.Offset): void;
    static finishSizePrefixedFrameIdentityBuffer(builder: flatbuffers.Builder, offset: flatbuffers.Offset): void;
    static createFrameIdentity(builder: flatbuffers.Builder, schemaMajor: number, schemaMinor: number, frameId: bigint | null): flatbuffers.Offset;
    unpack(): FrameIdentityT;
    unpackTo(_o: FrameIdentityT): void;
}
export declare class FrameIdentityT implements flatbuffers.IGeneratedObject {
    schemaMajor: number;
    schemaMinor: number;
    frameId: bigint | null;
    constructor(schemaMajor?: number, schemaMinor?: number, frameId?: bigint | null);
    pack(builder: flatbuffers.Builder): flatbuffers.Offset;
}
