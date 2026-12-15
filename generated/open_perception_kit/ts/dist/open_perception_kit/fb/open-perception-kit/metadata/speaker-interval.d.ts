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
export declare class SpeakerInterval implements flatbuffers.IUnpackableObject<SpeakerIntervalT> {
    bb: flatbuffers.ByteBuffer | null;
    bb_pos: number;
    __init(i: number, bb: flatbuffers.ByteBuffer): SpeakerInterval;
    static getRootAsSpeakerInterval(bb: flatbuffers.ByteBuffer, obj?: SpeakerInterval): SpeakerInterval;
    static getSizePrefixedRootAsSpeakerInterval(bb: flatbuffers.ByteBuffer, obj?: SpeakerInterval): SpeakerInterval;
    speakerId(): number;
    startSample(): bigint;
    endSample(): bigint;
    static startSpeakerInterval(builder: flatbuffers.Builder): void;
    static addSpeakerId(builder: flatbuffers.Builder, speakerId: number): void;
    static addStartSample(builder: flatbuffers.Builder, startSample: bigint): void;
    static addEndSample(builder: flatbuffers.Builder, endSample: bigint): void;
    static endSpeakerInterval(builder: flatbuffers.Builder): flatbuffers.Offset;
    static createSpeakerInterval(builder: flatbuffers.Builder, speakerId: number, startSample: bigint, endSample: bigint): flatbuffers.Offset;
    unpack(): SpeakerIntervalT;
    unpackTo(_o: SpeakerIntervalT): void;
}
export declare class SpeakerIntervalT implements flatbuffers.IGeneratedObject {
    speakerId: number;
    startSample: bigint;
    endSample: bigint;
    constructor(speakerId?: number, startSample?: bigint, endSample?: bigint);
    pack(builder: flatbuffers.Builder): flatbuffers.Offset;
}
