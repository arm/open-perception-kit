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
import { ObjectMeta, ObjectMetaT } from '../../open-perception-kit/metadata/object-meta.js';
import { SpeakerInterval, SpeakerIntervalT } from '../../open-perception-kit/metadata/speaker-interval.js';
export declare class SpeakerDiarization implements flatbuffers.IUnpackableObject<SpeakerDiarizationT> {
    bb: flatbuffers.ByteBuffer | null;
    bb_pos: number;
    __init(i: number, bb: flatbuffers.ByteBuffer): SpeakerDiarization;
    static getRootAsSpeakerDiarization(bb: flatbuffers.ByteBuffer, obj?: SpeakerDiarization): SpeakerDiarization;
    static getSizePrefixedRootAsSpeakerDiarization(bb: flatbuffers.ByteBuffer, obj?: SpeakerDiarization): SpeakerDiarization;
    object(obj?: ObjectMeta): ObjectMeta | null;
    subjectId(): bigint | null;
    intervals(index: number, obj?: SpeakerInterval): SpeakerInterval | null;
    intervalsLength(): number;
    static startSpeakerDiarization(builder: flatbuffers.Builder): void;
    static addObject(builder: flatbuffers.Builder, objectOffset: flatbuffers.Offset): void;
    static addSubjectId(builder: flatbuffers.Builder, subjectId: bigint): void;
    static addIntervals(builder: flatbuffers.Builder, intervalsOffset: flatbuffers.Offset): void;
    static createIntervalsVector(builder: flatbuffers.Builder, data: flatbuffers.Offset[]): flatbuffers.Offset;
    static startIntervalsVector(builder: flatbuffers.Builder, numElems: number): void;
    static endSpeakerDiarization(builder: flatbuffers.Builder): flatbuffers.Offset;
    static createSpeakerDiarization(builder: flatbuffers.Builder, objectOffset: flatbuffers.Offset, subjectId: bigint | null, intervalsOffset: flatbuffers.Offset): flatbuffers.Offset;
    unpack(): SpeakerDiarizationT;
    unpackTo(_o: SpeakerDiarizationT): void;
}
export declare class SpeakerDiarizationT implements flatbuffers.IGeneratedObject {
    object: ObjectMetaT | null;
    subjectId: bigint | null;
    intervals: (SpeakerIntervalT)[];
    constructor(object?: ObjectMetaT | null, subjectId?: bigint | null, intervals?: (SpeakerIntervalT)[]);
    pack(builder: flatbuffers.Builder): flatbuffers.Offset;
}
