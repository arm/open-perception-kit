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

#include "open_perception_kit.h"
#include <cassert>

using namespace open_perception_kit::metadata;
using flatbuffers::FlatBufferBuilder;
using flatbuffers::Offset;
using flatbuffers::Optional;
using Candidates = Offset<flatbuffers::Vector<Offset<ClassificationCandidate>>>;

int main() {
    // Unchanged SDK 1.5 typed addresses, not merely ordinary calls with defaults.
    using OldClassification = Offset<Classification> (*)(FlatBufferBuilder &,
                                                         Offset<ObjectMeta>,
                                                         Candidates,
                                                         Offset<flatbuffers::String>,
                                                         ClassificationKind,
                                                         Optional<uint64_t>);
    using OldPresence = Offset<PersonPresence> (*)(
        FlatBufferBuilder &, Offset<ObjectMeta>, Offset<PersonPresenceResult>, Optional<uint64_t>);
    const OldClassification oldClassification = &CreateClassification;
    const OldPresence oldPresence = &CreatePersonPresence;
    using CurrentClassification = Offset<Classification> (*)(FlatBufferBuilder &,
                                                             Offset<ObjectMeta>,
                                                             Candidates,
                                                             Offset<flatbuffers::String>,
                                                             ClassificationKind,
                                                             Optional<uint64_t>,
                                                             Offset<ImageSpace>);
    using CurrentPresence = Offset<PersonPresence> (*)(FlatBufferBuilder &,
                                                       Offset<ObjectMeta>,
                                                       Offset<PersonPresenceResult>,
                                                       Optional<uint64_t>,
                                                       Offset<ImageSpace>);
    const CurrentClassification classification = &CreateClassification;
    const CurrentPresence presence = &CreatePersonPresence;
    // Preserve the currently unambiguous 1.6 Direct factory address.
    const auto direct = &CreateClassificationDirect;
    FlatBufferBuilder builder;
    builder.Finish(oldClassification(builder, 0, 0, 0, ClassificationKind::Unspecified, 7));
    assert(flatbuffers::GetRoot<Classification>(builder.GetBufferPointer())->subject_id() == 7);
    assert(!flatbuffers::GetRoot<Classification>(builder.GetBufferPointer())->observed_image());
    builder.Clear();
    builder.Finish(oldPresence(builder, 0, 0, 7));
    assert(flatbuffers::GetRoot<PersonPresence>(builder.GetBufferPointer())->subject_id() == 7);
    assert(!flatbuffers::GetRoot<PersonPresence>(builder.GetBufferPointer())->observed_image());
    builder.Clear();
    const auto image = CreateImageSpace(builder, 7, 640, 480, 20, 40, 200, 120);
    builder.Finish(classification(builder, 0, 0, 0, ClassificationKind::Unspecified, 7, image));
    assert(flatbuffers::GetRoot<Classification>(builder.GetBufferPointer())
               ->observed_image()
               ->origin_x() == 20);
    builder.Clear();
    const auto presenceImage = CreateImageSpace(builder, 7, 640, 480, 20, 40, 200, 120);
    builder.Finish(presence(builder, 0, 0, 7, presenceImage));
    assert(flatbuffers::GetRoot<PersonPresence>(builder.GetBufferPointer())
               ->observed_image()
               ->extent_width() == 200);
    builder.Clear();
    const auto directImage = CreateImageSpace(builder, 7, 640, 480, 20, 40, 200, 120);
    builder.Finish(
        direct(builder, 0, nullptr, nullptr, ClassificationKind::Unspecified, 7, directImage));
    assert(flatbuffers::GetRoot<Classification>(builder.GetBufferPointer())
               ->observed_image()
               ->frame_id() == 7);
    builder.Clear();
    builder.Finish(CreateClassification(builder));
    builder.Clear();
    builder.Finish(CreatePersonPresence(builder));
}
