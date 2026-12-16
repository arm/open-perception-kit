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

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "fb/audio_windows_generated.h"
#include "fb/box_detections_generated.h"
#include "fb/box_prompt_inputs_generated.h"
#include "fb/camera_contacts_generated.h"
#include "fb/classifications_generated.h"
#include "fb/filtered_detections_generated.h"
#include "fb/frame_context_generated.h"
#include "fb/frame_identity_generated.h"
#include "fb/gaze_measurements_generated.h"
#include "fb/inference_region_generated.h"
#include "fb/instance_segmentation_masks_generated.h"
#include "fb/internal/wire_envelope_generated.h"
#include "fb/object_embeddings_generated.h"
#include "fb/object_tracks_generated.h"
#include "fb/performance_measurements_generated.h"
#include "fb/person_presences_generated.h"
#include "fb/pitch_estimates_generated.h"
#include "fb/prompt_association_generated.h"
#include "fb/scoped_person_presences_generated.h"
#include "fb/segmentation_masks_generated.h"
#include "fb/semantic_segmentation_masks_generated.h"
#include "fb/text_prompt_inputs_generated.h"
#include "fb/track_traces_generated.h"
#include "fb/turn_detections_generated.h"
#include "fb/visual_prompt_inputs_generated.h"
#include "fb/voice_activity_detections_generated.h"
#include "flatbuffers/flatbuffers.h"

namespace open_perception_kit {

inline constexpr std::string_view OPEN_PERCEPTION_KIT_VERSION = "1.7.0";
inline constexpr std::string_view OPEN_PERCEPTION_KIT_NAME = "open_perception_kit";
inline constexpr std::string_view OPEN_PERCEPTION_KIT_SCHEMA_SET_SHA256 =
    "a72b76feeedf18347bb6b4602045b66fab9e425f897ed08a0da0e4f35a5bfe9e";
inline constexpr std::string_view OPEN_PERCEPTION_KIT_FLATBUFFERS_VERSION_REQUIREMENT =
    "==25.12.19";

namespace detail {

using id_t = std::uint64_t;

template <typename T> struct native_traits;

template <> struct native_traits<open_perception_kit::metadata::AudioWindowsT> {
    using table_type = open_perception_kit::metadata::AudioWindows;
    using native_type = open_perception_kit::metadata::AudioWindowsT;

    static constexpr id_t id = 7964581217120819572ULL;
    static constexpr std::string_view qualified_root_type =
        "open_perception_kit.metadata.AudioWindows";

    static constexpr const char *file_identifier() {
        return "AWIN";
    }

    static auto pack(flatbuffers::FlatBufferBuilder &builder, const native_type *obj) {
        return open_perception_kit::metadata::CreateAudioWindows(builder, obj);
    }
};

template <> struct native_traits<open_perception_kit::metadata::BoxDetectionsT> {
    using table_type = open_perception_kit::metadata::BoxDetections;
    using native_type = open_perception_kit::metadata::BoxDetectionsT;

    static constexpr id_t id = 3248104387212218840ULL;
    static constexpr std::string_view qualified_root_type =
        "open_perception_kit.metadata.BoxDetections";

    static constexpr const char *file_identifier() {
        return "BDET";
    }

    static auto pack(flatbuffers::FlatBufferBuilder &builder, const native_type *obj) {
        return open_perception_kit::metadata::CreateBoxDetections(builder, obj);
    }
};

template <> struct native_traits<open_perception_kit::metadata::BoxPromptInputsT> {
    using table_type = open_perception_kit::metadata::BoxPromptInputs;
    using native_type = open_perception_kit::metadata::BoxPromptInputsT;

    static constexpr id_t id = 2013649934701805985ULL;
    static constexpr std::string_view qualified_root_type =
        "open_perception_kit.metadata.BoxPromptInputs";

    static constexpr const char *file_identifier() {
        return "BPRM";
    }

    static auto pack(flatbuffers::FlatBufferBuilder &builder, const native_type *obj) {
        return open_perception_kit::metadata::CreateBoxPromptInputs(builder, obj);
    }
};

template <> struct native_traits<open_perception_kit::metadata::CameraContactsT> {
    using table_type = open_perception_kit::metadata::CameraContacts;
    using native_type = open_perception_kit::metadata::CameraContactsT;

    static constexpr id_t id = 7630654510173219138ULL;
    static constexpr std::string_view qualified_root_type =
        "open_perception_kit.metadata.CameraContacts";

    static constexpr const char *file_identifier() {
        return "CCON";
    }

    static auto pack(flatbuffers::FlatBufferBuilder &builder, const native_type *obj) {
        return open_perception_kit::metadata::CreateCameraContacts(builder, obj);
    }
};

template <> struct native_traits<open_perception_kit::metadata::ClassificationsT> {
    using table_type = open_perception_kit::metadata::Classifications;
    using native_type = open_perception_kit::metadata::ClassificationsT;

    static constexpr id_t id = 3375056508603945320ULL;
    static constexpr std::string_view qualified_root_type =
        "open_perception_kit.metadata.Classifications";

    static constexpr const char *file_identifier() {
        return "CLSF";
    }

    static auto pack(flatbuffers::FlatBufferBuilder &builder, const native_type *obj) {
        return open_perception_kit::metadata::CreateClassifications(builder, obj);
    }
};

template <> struct native_traits<open_perception_kit::metadata::FilteredDetectionsT> {
    using table_type = open_perception_kit::metadata::FilteredDetections;
    using native_type = open_perception_kit::metadata::FilteredDetectionsT;

    static constexpr id_t id = 7405118185953829734ULL;
    static constexpr std::string_view qualified_root_type =
        "open_perception_kit.metadata.FilteredDetections";

    static constexpr const char *file_identifier() {
        return "FDET";
    }

    static auto pack(flatbuffers::FlatBufferBuilder &builder, const native_type *obj) {
        return open_perception_kit::metadata::CreateFilteredDetections(builder, obj);
    }
};

template <> struct native_traits<open_perception_kit::metadata::FrameContextT> {
    using table_type = open_perception_kit::metadata::FrameContext;
    using native_type = open_perception_kit::metadata::FrameContextT;

    static constexpr id_t id = 5246681475592864076ULL;
    static constexpr std::string_view qualified_root_type =
        "open_perception_kit.metadata.FrameContext";

    static constexpr const char *file_identifier() {
        return "FCTX";
    }

    static auto pack(flatbuffers::FlatBufferBuilder &builder, const native_type *obj) {
        return open_perception_kit::metadata::CreateFrameContext(builder, obj);
    }
};

template <> struct native_traits<open_perception_kit::metadata::FrameIdentityT> {
    using table_type = open_perception_kit::metadata::FrameIdentity;
    using native_type = open_perception_kit::metadata::FrameIdentityT;

    static constexpr id_t id = 2074688595509212520ULL;
    static constexpr std::string_view qualified_root_type =
        "open_perception_kit.metadata.FrameIdentity";

    static constexpr const char *file_identifier() {
        return "FRID";
    }

    static auto pack(flatbuffers::FlatBufferBuilder &builder, const native_type *obj) {
        return open_perception_kit::metadata::CreateFrameIdentity(builder, obj);
    }
};

template <> struct native_traits<open_perception_kit::metadata::GazeMeasurementsT> {
    using table_type = open_perception_kit::metadata::GazeMeasurements;
    using native_type = open_perception_kit::metadata::GazeMeasurementsT;

    static constexpr id_t id = 2646100978796938776ULL;
    static constexpr std::string_view qualified_root_type =
        "open_perception_kit.metadata.GazeMeasurements";

    static constexpr const char *file_identifier() {
        return "GZMS";
    }

    static auto pack(flatbuffers::FlatBufferBuilder &builder, const native_type *obj) {
        return open_perception_kit::metadata::CreateGazeMeasurements(builder, obj);
    }
};

template <> struct native_traits<open_perception_kit::metadata::InferenceRegionT> {
    using table_type = open_perception_kit::metadata::InferenceRegion;
    using native_type = open_perception_kit::metadata::InferenceRegionT;

    static constexpr id_t id = 6128765272610794795ULL;
    static constexpr std::string_view qualified_root_type =
        "open_perception_kit.metadata.InferenceRegion";

    static constexpr const char *file_identifier() {
        return "IREG";
    }

    static auto pack(flatbuffers::FlatBufferBuilder &builder, const native_type *obj) {
        return open_perception_kit::metadata::CreateInferenceRegion(builder, obj);
    }
};

template <> struct native_traits<open_perception_kit::metadata::InstanceSegmentationMasksT> {
    using table_type = open_perception_kit::metadata::InstanceSegmentationMasks;
    using native_type = open_perception_kit::metadata::InstanceSegmentationMasksT;

    static constexpr id_t id = 7634499802271603959ULL;
    static constexpr std::string_view qualified_root_type =
        "open_perception_kit.metadata.InstanceSegmentationMasks";

    static constexpr const char *file_identifier() {
        return "ISGM";
    }

    static auto pack(flatbuffers::FlatBufferBuilder &builder, const native_type *obj) {
        return open_perception_kit::metadata::CreateInstanceSegmentationMasks(builder, obj);
    }
};

template <> struct native_traits<open_perception_kit::metadata::ObjectEmbeddingsT> {
    using table_type = open_perception_kit::metadata::ObjectEmbeddings;
    using native_type = open_perception_kit::metadata::ObjectEmbeddingsT;

    static constexpr id_t id = 6121378805478677067ULL;
    static constexpr std::string_view qualified_root_type =
        "open_perception_kit.metadata.ObjectEmbeddings";

    static constexpr const char *file_identifier() {
        return "EMBE";
    }

    static auto pack(flatbuffers::FlatBufferBuilder &builder, const native_type *obj) {
        return open_perception_kit::metadata::CreateObjectEmbeddings(builder, obj);
    }
};

template <> struct native_traits<open_perception_kit::metadata::ObjectTracksT> {
    using table_type = open_perception_kit::metadata::ObjectTracks;
    using native_type = open_perception_kit::metadata::ObjectTracksT;

    static constexpr id_t id = 5316059591418463553ULL;
    static constexpr std::string_view qualified_root_type =
        "open_perception_kit.metadata.ObjectTracks";

    static constexpr const char *file_identifier() {
        return "TRKS";
    }

    static auto pack(flatbuffers::FlatBufferBuilder &builder, const native_type *obj) {
        return open_perception_kit::metadata::CreateObjectTracks(builder, obj);
    }
};

template <> struct native_traits<open_perception_kit::metadata::PerformanceMeasurementsT> {
    using table_type = open_perception_kit::metadata::PerformanceMeasurements;
    using native_type = open_perception_kit::metadata::PerformanceMeasurementsT;

    static constexpr id_t id = 2630163151625760217ULL;
    static constexpr std::string_view qualified_root_type =
        "open_perception_kit.metadata.PerformanceMeasurements";

    static constexpr const char *file_identifier() {
        return "PMET";
    }

    static auto pack(flatbuffers::FlatBufferBuilder &builder, const native_type *obj) {
        return open_perception_kit::metadata::CreatePerformanceMeasurements(builder, obj);
    }
};

template <> struct native_traits<open_perception_kit::metadata::PersonPresencesT> {
    using table_type = open_perception_kit::metadata::PersonPresences;
    using native_type = open_perception_kit::metadata::PersonPresencesT;

    static constexpr id_t id = 7550522492754457054ULL;
    static constexpr std::string_view qualified_root_type =
        "open_perception_kit.metadata.PersonPresences";

    static constexpr const char *file_identifier() {
        return "PPRS";
    }

    static auto pack(flatbuffers::FlatBufferBuilder &builder, const native_type *obj) {
        return open_perception_kit::metadata::CreatePersonPresences(builder, obj);
    }
};

template <> struct native_traits<open_perception_kit::metadata::PitchEstimatesT> {
    using table_type = open_perception_kit::metadata::PitchEstimates;
    using native_type = open_perception_kit::metadata::PitchEstimatesT;

    static constexpr id_t id = 4206868447697726802ULL;
    static constexpr std::string_view qualified_root_type =
        "open_perception_kit.metadata.PitchEstimates";

    static constexpr const char *file_identifier() {
        return "PTCH";
    }

    static auto pack(flatbuffers::FlatBufferBuilder &builder, const native_type *obj) {
        return open_perception_kit::metadata::CreatePitchEstimates(builder, obj);
    }
};

template <> struct native_traits<open_perception_kit::metadata::PromptAssociationT> {
    using table_type = open_perception_kit::metadata::PromptAssociation;
    using native_type = open_perception_kit::metadata::PromptAssociationT;

    static constexpr id_t id = 5708111647489290303ULL;
    static constexpr std::string_view qualified_root_type =
        "open_perception_kit.metadata.PromptAssociation";

    static constexpr const char *file_identifier() {
        return "PRAS";
    }

    static auto pack(flatbuffers::FlatBufferBuilder &builder, const native_type *obj) {
        return open_perception_kit::metadata::CreatePromptAssociation(builder, obj);
    }
};

template <> struct native_traits<open_perception_kit::metadata::ScopedPersonPresencesT> {
    using table_type = open_perception_kit::metadata::ScopedPersonPresences;
    using native_type = open_perception_kit::metadata::ScopedPersonPresencesT;

    static constexpr id_t id = 6856665566271924322ULL;
    static constexpr std::string_view qualified_root_type =
        "open_perception_kit.metadata.ScopedPersonPresences";

    static constexpr const char *file_identifier() {
        return "SPRS";
    }

    static auto pack(flatbuffers::FlatBufferBuilder &builder, const native_type *obj) {
        return open_perception_kit::metadata::CreateScopedPersonPresences(builder, obj);
    }
};

template <> struct native_traits<open_perception_kit::metadata::SegmentationMasksT> {
    using table_type = open_perception_kit::metadata::SegmentationMasks;
    using native_type = open_perception_kit::metadata::SegmentationMasksT;

    static constexpr id_t id = 3128408959875976772ULL;
    static constexpr std::string_view qualified_root_type =
        "open_perception_kit.metadata.SegmentationMasks";

    static constexpr const char *file_identifier() {
        return "SGMS";
    }

    static auto pack(flatbuffers::FlatBufferBuilder &builder, const native_type *obj) {
        return open_perception_kit::metadata::CreateSegmentationMasks(builder, obj);
    }
};

template <> struct native_traits<open_perception_kit::metadata::SemanticSegmentationMasksT> {
    using table_type = open_perception_kit::metadata::SemanticSegmentationMasks;
    using native_type = open_perception_kit::metadata::SemanticSegmentationMasksT;

    static constexpr id_t id = 133049182594848948ULL;
    static constexpr std::string_view qualified_root_type =
        "open_perception_kit.metadata.SemanticSegmentationMasks";

    static constexpr const char *file_identifier() {
        return "SSGM";
    }

    static auto pack(flatbuffers::FlatBufferBuilder &builder, const native_type *obj) {
        return open_perception_kit::metadata::CreateSemanticSegmentationMasks(builder, obj);
    }
};

template <> struct native_traits<open_perception_kit::metadata::TextPromptInputsT> {
    using table_type = open_perception_kit::metadata::TextPromptInputs;
    using native_type = open_perception_kit::metadata::TextPromptInputsT;

    static constexpr id_t id = 7676226797863811345ULL;
    static constexpr std::string_view qualified_root_type =
        "open_perception_kit.metadata.TextPromptInputs";

    static constexpr const char *file_identifier() {
        return "TPRM";
    }

    static auto pack(flatbuffers::FlatBufferBuilder &builder, const native_type *obj) {
        return open_perception_kit::metadata::CreateTextPromptInputs(builder, obj);
    }
};

template <> struct native_traits<open_perception_kit::metadata::TrackTracesT> {
    using table_type = open_perception_kit::metadata::TrackTraces;
    using native_type = open_perception_kit::metadata::TrackTracesT;

    static constexpr id_t id = 7618457940451616939ULL;
    static constexpr std::string_view qualified_root_type =
        "open_perception_kit.metadata.TrackTraces";

    static constexpr const char *file_identifier() {
        return "TRCE";
    }

    static auto pack(flatbuffers::FlatBufferBuilder &builder, const native_type *obj) {
        return open_perception_kit::metadata::CreateTrackTraces(builder, obj);
    }
};

template <> struct native_traits<open_perception_kit::metadata::TurnDetectionsT> {
    using table_type = open_perception_kit::metadata::TurnDetections;
    using native_type = open_perception_kit::metadata::TurnDetectionsT;

    static constexpr id_t id = 7194963704333257544ULL;
    static constexpr std::string_view qualified_root_type =
        "open_perception_kit.metadata.TurnDetections";

    static constexpr const char *file_identifier() {
        return "TURN";
    }

    static auto pack(flatbuffers::FlatBufferBuilder &builder, const native_type *obj) {
        return open_perception_kit::metadata::CreateTurnDetections(builder, obj);
    }
};

template <> struct native_traits<open_perception_kit::metadata::VisualPromptInputsT> {
    using table_type = open_perception_kit::metadata::VisualPromptInputs;
    using native_type = open_perception_kit::metadata::VisualPromptInputsT;

    static constexpr id_t id = 1751078931098357144ULL;
    static constexpr std::string_view qualified_root_type =
        "open_perception_kit.metadata.VisualPromptInputs";

    static constexpr const char *file_identifier() {
        return "VPRM";
    }

    static auto pack(flatbuffers::FlatBufferBuilder &builder, const native_type *obj) {
        return open_perception_kit::metadata::CreateVisualPromptInputs(builder, obj);
    }
};

template <> struct native_traits<open_perception_kit::metadata::VoiceActivityDetectionsT> {
    using table_type = open_perception_kit::metadata::VoiceActivityDetections;
    using native_type = open_perception_kit::metadata::VoiceActivityDetectionsT;

    static constexpr id_t id = 4750671262425495264ULL;
    static constexpr std::string_view qualified_root_type =
        "open_perception_kit.metadata.VoiceActivityDetections";

    static constexpr const char *file_identifier() {
        return "VACT";
    }

    static auto pack(flatbuffers::FlatBufferBuilder &builder, const native_type *obj) {
        return open_perception_kit::metadata::CreateVoiceActivityDetections(builder, obj);
    }
};

struct encoded_payload {
    std::vector<std::uint8_t> blob;
};

using payload_data = std::variant<encoded_payload,
                                  open_perception_kit::metadata::AudioWindowsT,
                                  open_perception_kit::metadata::BoxDetectionsT,
                                  open_perception_kit::metadata::BoxPromptInputsT,
                                  open_perception_kit::metadata::CameraContactsT,
                                  open_perception_kit::metadata::ClassificationsT,
                                  open_perception_kit::metadata::FilteredDetectionsT,
                                  open_perception_kit::metadata::FrameContextT,
                                  open_perception_kit::metadata::FrameIdentityT,
                                  open_perception_kit::metadata::GazeMeasurementsT,
                                  open_perception_kit::metadata::InferenceRegionT,
                                  open_perception_kit::metadata::InstanceSegmentationMasksT,
                                  open_perception_kit::metadata::ObjectEmbeddingsT,
                                  open_perception_kit::metadata::ObjectTracksT,
                                  open_perception_kit::metadata::PerformanceMeasurementsT,
                                  open_perception_kit::metadata::PersonPresencesT,
                                  open_perception_kit::metadata::PitchEstimatesT,
                                  open_perception_kit::metadata::PromptAssociationT,
                                  open_perception_kit::metadata::ScopedPersonPresencesT,
                                  open_perception_kit::metadata::SegmentationMasksT,
                                  open_perception_kit::metadata::SemanticSegmentationMasksT,
                                  open_perception_kit::metadata::TextPromptInputsT,
                                  open_perception_kit::metadata::TrackTracesT,
                                  open_perception_kit::metadata::TurnDetectionsT,
                                  open_perception_kit::metadata::VisualPromptInputsT,
                                  open_perception_kit::metadata::VoiceActivityDetectionsT>;

struct payload_entry {
    payload_entry(id_t payload_id, payload_data payload_data_in)
        : id(payload_id), data(std::move(payload_data_in)) {}

    id_t id;
    payload_data data;
};

} // namespace detail

namespace python_bridge {
struct external_key_access;
} // namespace python_bridge

namespace container {

enum class producer_identity_status {
    name_mismatch,
    exact_match,
    compatible_match,
    version_mismatch,
};

class external_payload_ref;
class envelope;

inline constexpr open_perception_kit::detail::id_t external_key_min = 9223372036854775808ULL;
inline constexpr open_perception_kit::detail::id_t external_key_mask = external_key_min - 1ULL;
inline constexpr open_perception_kit::detail::id_t external_hash_offset = 14695981039346656037ULL;
inline constexpr open_perception_kit::detail::id_t external_hash_prime = 1099511628211ULL;

class external_key_t {
  public:
    external_key_t(const external_key_t &) noexcept = default;
    external_key_t(external_key_t &&) noexcept = default;
    external_key_t &operator=(const external_key_t &) noexcept = default;
    external_key_t &operator=(external_key_t &&) noexcept = default;

    [[nodiscard]] constexpr open_perception_kit::detail::id_t value() const noexcept {
        return value_;
    }

    [[nodiscard]] friend constexpr bool operator==(external_key_t lhs,
                                                   external_key_t rhs) noexcept = default;

  private:
    friend class external_payload_ref;
    friend class envelope;
    friend struct open_perception_kit::python_bridge::external_key_access;
    friend constexpr external_key_t external_key(std::string_view key) noexcept;
    friend constexpr bool is_external_key(external_key_t key) noexcept;

    constexpr explicit external_key_t(open_perception_kit::detail::id_t value) noexcept
        : value_(value) {}

    open_perception_kit::detail::id_t value_;
};

[[nodiscard]] constexpr bool is_external_key(external_key_t key) noexcept {
    return key.value_ >= external_key_min;
}

[[nodiscard]] constexpr external_key_t external_key(std::string_view key) noexcept {
    auto hash = external_hash_offset;
    for (const char byte : key) {
        hash ^= static_cast<open_perception_kit::detail::id_t>(static_cast<unsigned char>(byte));
        hash *= external_hash_prime;
    }
    return external_key_t((hash & external_key_mask) | external_key_min);
}

template <typename T>
concept native_payload = requires {
    typename open_perception_kit::detail::native_traits<std::remove_cvref_t<T>>::native_type;
    typename open_perception_kit::detail::native_traits<std::remove_cvref_t<T>>::table_type;
    open_perception_kit::detail::native_traits<std::remove_cvref_t<T>>::id;
};

template <native_payload T> class payload_ref {
  public:
    using native_type = std::remove_cvref_t<T>;

    payload_ref(const payload_ref &) noexcept = default;
    payload_ref(payload_ref &&) noexcept = default;
    payload_ref &operator=(const payload_ref &) noexcept = default;
    payload_ref &operator=(payload_ref &&) noexcept = default;

    [[nodiscard]] const native_type &value() const noexcept {
        return *native_;
    }

    [[nodiscard]] const native_type &operator*() const noexcept {
        return value();
    }

    [[nodiscard]] const native_type *operator->() const noexcept {
        return native_;
    }

    [[nodiscard]] const native_type *get() const noexcept {
        return native_;
    }

  private:
    friend class envelope;

    payload_ref(std::shared_ptr<const open_perception_kit::detail::payload_entry> entry,
                const native_type *native) noexcept
        : entry_(std::move(entry)), native_(native) {}

    std::shared_ptr<const open_perception_kit::detail::payload_entry> entry_;
    const native_type *native_;
};

class external_payload_ref {
  public:
    external_payload_ref(const external_payload_ref &) noexcept = default;
    external_payload_ref(external_payload_ref &&) noexcept = default;
    external_payload_ref &operator=(const external_payload_ref &) noexcept = default;
    external_payload_ref &operator=(external_payload_ref &&) noexcept = default;

    [[nodiscard]] external_key_t key() const noexcept {
        return key_;
    }

    [[nodiscard]] std::span<const std::uint8_t> bytes() const noexcept {
        return std::span<const std::uint8_t>(blob_->data(), blob_->size());
    }

  private:
    friend class envelope;

    external_payload_ref(std::shared_ptr<const open_perception_kit::detail::payload_entry> entry,
                         const std::vector<std::uint8_t> *blob) noexcept
        : entry_(std::move(entry)), blob_(blob), key_(entry_->id) {}

    std::shared_ptr<const open_perception_kit::detail::payload_entry> entry_;
    const std::vector<std::uint8_t> *blob_;
    external_key_t key_;
};

class envelope {
  public:
    envelope() = default;
    ~envelope() = default;

    envelope(const envelope &other) {
        std::scoped_lock lock(other.mutex());
        payloads_ = clone_payloads(other.payloads_);
        valid_ = other.valid_;
        error_ = other.error_;
        producer_sdk_name_ = other.producer_sdk_name_;
        producer_sdk_version_ = other.producer_sdk_version_;
        producer_schema_set_sha256_ = other.producer_schema_set_sha256_;
    }

    envelope(envelope &&other) noexcept
        : payloads_(std::move(other.payloads_)), valid_(other.valid_),
          error_(std::move(other.error_)), producer_sdk_name_(std::move(other.producer_sdk_name_)),
          producer_sdk_version_(std::move(other.producer_sdk_version_)),
          producer_schema_set_sha256_(std::move(other.producer_schema_set_sha256_)) {}

    envelope &operator=(const envelope &other) {
        if (this == &other) {
            return *this;
        }

        std::scoped_lock lock(mutex(), other.mutex());
        payloads_ = clone_payloads(other.payloads_);
        valid_ = other.valid_;
        error_ = other.error_;
        producer_sdk_name_ = other.producer_sdk_name_;
        producer_sdk_version_ = other.producer_sdk_version_;
        producer_schema_set_sha256_ = other.producer_schema_set_sha256_;
        return *this;
    }

    envelope &operator=(envelope &&other) noexcept {
        if (this == &other) {
            return *this;
        }

        payloads_.swap(other.payloads_);
        std::swap(valid_, other.valid_);
        error_.swap(other.error_);
        producer_sdk_name_.swap(other.producer_sdk_name_);
        producer_sdk_version_.swap(other.producer_sdk_version_);
        producer_schema_set_sha256_.swap(other.producer_schema_set_sha256_);
        return *this;
    }

    explicit envelope(std::span<const std::uint8_t> packet) {
        valid_ = false;
        producer_sdk_name_.clear();
        producer_sdk_version_.clear();
        producer_schema_set_sha256_.clear();
        if (flatbuffers::Verifier verifier(packet.data(), packet.size());
            !verifier.VerifyBuffer<open_perception_kit::internalfb::WireEnvelope>("FLWD")) {
            error_ = "invalid open_perception_kit envelope";
            return;
        }

        const auto *envelope =
            flatbuffers::GetRoot<open_perception_kit::internalfb::WireEnvelope>(packet.data());
        if (!envelope) {
            error_ = "invalid open_perception_kit envelope root";
            return;
        }

        if (const auto *payloads = envelope->payloads()) {
            payloads_.reserve(payloads->size());
            for (const auto *entry : *payloads) {
                if (!entry) {
                    continue;
                }
                std::vector<std::uint8_t> blob;
                if (const auto *bytes = entry->blob()) {
                    blob.assign(bytes->Data(), bytes->Data() + bytes->size());
                }
                payloads_.push_back(std::make_shared<open_perception_kit::detail::payload_entry>(
                    entry->id(),
                    open_perception_kit::detail::payload_data{
                        open_perception_kit::detail::encoded_payload{std::move(blob)}}));
            }
        }

        if (const auto *value = envelope->producer_sdk_name()) {
            producer_sdk_name_ = value->str();
        }
        if (const auto *value = envelope->producer_sdk_version()) {
            producer_sdk_version_ = value->str();
        }
        if (const auto *value = envelope->producer_schema_set_sha256()) {
            producer_schema_set_sha256_ = value->str();
        }

        valid_ = true;
    }

    [[nodiscard]] bool valid() const noexcept {
        return valid_;
    }

    [[nodiscard]] const std::string &error() const noexcept {
        return error_;
    }

    [[nodiscard]] std::string producer_sdk_name() const {
        std::scoped_lock lock(mutex());
        return producer_sdk_name_;
    }

    [[nodiscard]] std::string producer_sdk_version() const {
        std::scoped_lock lock(mutex());
        return producer_sdk_version_;
    }

    [[nodiscard]] std::string producer_schema_set_sha256() const {
        std::scoped_lock lock(mutex());
        return producer_schema_set_sha256_;
    }

    [[nodiscard]] producer_identity_status producer_identity() const {
        std::scoped_lock lock(mutex());
        if (producer_sdk_name_ != OPEN_PERCEPTION_KIT_NAME) {
            return producer_identity_status::name_mismatch;
        }
        if (!valid_semantic_version(producer_sdk_version_)) {
            return producer_identity_status::version_mismatch;
        }
        if (producer_sdk_version_ == OPEN_PERCEPTION_KIT_VERSION) {
            return producer_identity_status::exact_match;
        }
        const auto producer_major =
            std::string_view(producer_sdk_version_).substr(0, producer_sdk_version_.find('.'));
        const auto sdk_major =
            OPEN_PERCEPTION_KIT_VERSION.substr(0, OPEN_PERCEPTION_KIT_VERSION.find('.'));
        return producer_major == sdk_major ? producer_identity_status::compatible_match
                                           : producer_identity_status::version_mismatch;
    }

    [[nodiscard]] bool empty() const noexcept {
        return size() == 0;
    }

    [[nodiscard]] std::size_t size() const noexcept {
        std::scoped_lock lock(mutex());
        return valid_ ? payloads_.size() : 0;
    }

    void reserve(std::size_t payload_count) {
        std::scoped_lock lock(mutex());
        if (!valid_) {
            throw std::logic_error("cannot reserve invalid open_perception_kit envelope");
        }
        payloads_.reserve(payload_count);
    }

    template <native_payload T> void add(T &&value) {
        using native_type = std::remove_cvref_t<T>;
        using traits = open_perception_kit::detail::native_traits<native_type>;

        std::scoped_lock lock(mutex());
        if (!valid_) {
            throw std::logic_error("cannot add to invalid open_perception_kit envelope");
        }
        payloads_.push_back(std::make_shared<open_perception_kit::detail::payload_entry>(
            traits::id,
            open_perception_kit::detail::payload_data{native_type(std::forward<T>(value))}));
    }

    void add(external_key_t key, std::span<const std::uint8_t> blob) {
        std::vector<std::uint8_t> owned(blob.begin(), blob.end());
        add_keyed_blob_entry(key.value(), std::move(owned));
    }

    void add(external_key_t key, std::vector<std::uint8_t> blob) {
        add_keyed_blob_entry(key.value(), std::move(blob));
    }

    // Count matching entries without decoding, including malformed payload blobs.
    template <native_payload T> [[nodiscard]] std::size_t count_entries() const {
        using native_type = std::remove_cvref_t<T>;
        using traits = open_perception_kit::detail::native_traits<native_type>;
        std::scoped_lock lock(mutex());
        if (!valid_) {
            return 0;
        }

        std::size_t matches = 0;
        for (const auto &entry : payloads_) {
            if (entry && entry->id == traits::id) {
                ++matches;
            }
        }
        return matches;
    }

    template <native_payload T> [[nodiscard]] std::size_t count() const {
        using native_type = std::remove_cvref_t<T>;
        using traits = open_perception_kit::detail::native_traits<native_type>;
        std::scoped_lock lock(mutex());
        if (!valid_) {
            return 0;
        }

        std::size_t matches = 0;
        for (const auto &entry : payloads_) {
            if (entry && entry->id == traits::id && ensure_native<native_type>(*entry)) {
                ++matches;
            }
        }
        return matches;
    }

    template <native_payload T> [[nodiscard]] bool contains() const {
        return count<T>() > 0;
    }

    [[nodiscard]] std::size_t count(external_key_t key) const {
        std::scoped_lock lock(mutex());
        if (!valid_) {
            return 0;
        }

        std::size_t matches = 0;
        for (const auto &entry : payloads_) {
            if (entry && entry->id == key.value() && external_blob(*entry)) {
                ++matches;
            }
        }
        return matches;
    }

    [[nodiscard]] bool contains(external_key_t key) const {
        return count(key) > 0;
    }

    template <native_payload T>
    [[nodiscard]] std::optional<payload_ref<std::remove_cvref_t<T>>>
    get(std::size_t index = 0) const {
        using native_type = std::remove_cvref_t<T>;
        std::scoped_lock lock(mutex());
        return ref_at<native_type>(index);
    }

    [[nodiscard]] std::optional<external_payload_ref> get(external_key_t key,
                                                          std::size_t index = 0) const {
        std::scoped_lock lock(mutex());
        return external_ref_at(key, index);
    }

    template <native_payload T> [[nodiscard]] auto payload_refs() const {
        using native_type = std::remove_cvref_t<T>;
        using traits = open_perception_kit::detail::native_traits<native_type>;
        std::vector<payload_ref<native_type>> refs;

        {
            std::scoped_lock lock(mutex());
            if (valid_) {
                for (const auto &entry : payloads_) {
                    if (!entry || entry->id != traits::id) {
                        continue;
                    }
                    const auto *native = ensure_native<native_type>(*entry);
                    if (native) {
                        refs.push_back(payload_ref<native_type>(entry, native));
                    }
                }
            }
        }

        return refs;
    }

    template <native_payload T, typename Fn> void for_each(Fn &&fn) const {
        for (const auto &ref : payload_refs<T>()) {
            fn(ref.value());
        }
    }

    template <typename Fn> void for_each(external_key_t key, Fn &&fn) const {
        std::vector<external_payload_ref> refs;

        {
            std::scoped_lock lock(mutex());
            if (valid_) {
                refs.reserve(payloads_.size());
                for (const auto &entry : payloads_) {
                    if (!entry || entry->id != key.value()) {
                        continue;
                    }
                    const auto *blob = external_blob(*entry);
                    if (blob) {
                        refs.push_back(external_payload_ref(entry, blob));
                    }
                }
            }
        }

        for (const auto &ref : refs) {
            fn(ref.bytes());
        }
    }

    [[nodiscard]] flatbuffers::DetachedBuffer serialize() const {
        std::scoped_lock lock(mutex());
        if (!valid_) {
            throw std::logic_error("cannot serialize invalid open_perception_kit envelope");
        }
        flatbuffers::FlatBufferBuilder builder;
        std::vector<flatbuffers::Offset<open_perception_kit::internalfb::WirePayload>>
            payload_offsets;
        payload_offsets.reserve(payloads_.size());

        for (const auto &p : payloads_) {
            if (!p) {
                continue;
            }
            const auto blob = make_payload_blob(builder, p->data);
            payload_offsets.push_back(
                open_perception_kit::internalfb::CreateWirePayload(builder, p->id, blob));
        }

        const auto payloads_vec = builder.CreateVector(payload_offsets);
        const auto producer_sdk_name = builder.CreateString(OPEN_PERCEPTION_KIT_NAME);
        const auto producer_sdk_version = builder.CreateString(OPEN_PERCEPTION_KIT_VERSION);
        const auto producer_schema_set_sha256 =
            builder.CreateString(OPEN_PERCEPTION_KIT_SCHEMA_SET_SHA256);
        const auto envelope =
            open_perception_kit::internalfb::CreateWireEnvelope(builder,
                                                                payloads_vec,
                                                                producer_sdk_name,
                                                                producer_sdk_version,
                                                                producer_schema_set_sha256);
        builder.Finish(envelope, "FLWD");

        return builder.Release();
    }

  private:
    using entry_ptr = std::shared_ptr<open_perception_kit::detail::payload_entry>;
    using entry_list = std::vector<entry_ptr>;

    [[nodiscard]] static bool valid_semantic_version(std::string_view value) {
        std::size_t component_start = 0;
        int component_count = 0;
        for (std::size_t index = 0; index <= value.size(); ++index) {
            if (index != value.size() && value[index] != '.') {
                if (value[index] < '0' || value[index] > '9') {
                    return false;
                }
                continue;
            }
            if (const auto length = index - component_start;
                length == 0 || (length > 1 && value[component_start] == '0')) {
                return false;
            }
            ++component_count;
            component_start = index + 1;
        }
        return component_count == 3;
    }

    void add_keyed_blob_entry(open_perception_kit::detail::id_t key,
                              std::vector<std::uint8_t> blob) {
        std::scoped_lock lock(mutex());
        if (!valid_) {
            throw std::logic_error("cannot add to invalid open_perception_kit envelope");
        }
        payloads_.push_back(std::make_shared<open_perception_kit::detail::payload_entry>(
            key,
            open_perception_kit::detail::payload_data{
                open_perception_kit::detail::encoded_payload{std::move(blob)}}));
    }

    template <native_payload T>
    [[nodiscard]] std::optional<payload_ref<std::remove_cvref_t<T>>>
    ref_at(std::size_t index) const {
        using native_type = std::remove_cvref_t<T>;
        using traits = open_perception_kit::detail::native_traits<native_type>;
        std::size_t seen = 0;
        for (const auto &entry : payloads_) {
            if (!entry || entry->id != traits::id) {
                continue;
            }

            const auto *native = ensure_native<native_type>(*entry);
            if (!native) {
                continue;
            }

            if (seen == index) {
                return payload_ref<native_type>(entry, native);
            }
            ++seen;
        }

        return std::nullopt;
    }

    [[nodiscard]] std::optional<external_payload_ref> external_ref_at(external_key_t key,
                                                                      std::size_t index) const {
        std::size_t seen = 0;
        for (const auto &entry : payloads_) {
            if (!entry || entry->id != key.value()) {
                continue;
            }

            const auto *blob = external_blob(*entry);
            if (!blob) {
                continue;
            }

            if (seen == index) {
                return external_payload_ref(entry, blob);
            }
            ++seen;
        }

        return std::nullopt;
    }

    template <native_payload T>
    [[nodiscard]] const std::remove_cvref_t<T> *
    ensure_native(open_perception_kit::detail::payload_entry &entry) const {
        using native_type = std::remove_cvref_t<T>;
        if (const auto *native = std::get_if<native_type>(&entry.data)) {
            return native;
        }

        const auto *encoded =
            std::get_if<open_perception_kit::detail::encoded_payload>(&entry.data);
        if (!encoded) {
            return nullptr;
        }

        const auto *root = decode_blob<native_type>(encoded->blob);
        if (!root) {
            return nullptr;
        }

        native_type decoded{};
        root->UnPackTo(&decoded);
        entry.data = std::move(decoded);
        return std::get_if<native_type>(&entry.data);
    }

    [[nodiscard]] static const std::vector<std::uint8_t> *
    external_blob(const open_perception_kit::detail::payload_entry &entry) {
        const auto *encoded =
            std::get_if<open_perception_kit::detail::encoded_payload>(&entry.data);
        if (!encoded) {
            return nullptr;
        }
        return &encoded->blob;
    }

    [[nodiscard]] static flatbuffers::Offset<flatbuffers::Vector<std::uint8_t>>
    make_payload_blob(flatbuffers::FlatBufferBuilder &builder,
                      const open_perception_kit::detail::payload_data &data) {
        return std::visit(
            [&]<typename Value>(
                const Value &value) -> flatbuffers::Offset<flatbuffers::Vector<std::uint8_t>> {
                using value_type = std::remove_cvref_t<Value>;
                if constexpr (std::is_same_v<value_type,
                                             open_perception_kit::detail::encoded_payload>) {
                    return builder.CreateVector(value.blob);
                } else {
                    using traits = open_perception_kit::detail::native_traits<value_type>;

                    flatbuffers::FlatBufferBuilder payload_builder;
                    const auto offset = traits::pack(payload_builder, std::addressof(value));
                    payload_builder.Finish(offset, traits::file_identifier());

                    const auto *payload_data = payload_builder.GetBufferPointer();
                    const auto payload_size = payload_builder.GetSize();
                    return builder.CreateVector(payload_data, payload_size);
                }
            },
            data);
    }

    template <native_payload T>
    [[nodiscard]] static const typename detail::native_traits<std::remove_cvref_t<T>>::table_type *
    decode_blob(const std::vector<std::uint8_t> &blob) {
        using native_type = std::remove_cvref_t<T>;
        using traits = open_perception_kit::detail::native_traits<native_type>;
        if (flatbuffers::Verifier verifier(blob.data(), blob.size());
            !verifier.VerifyBuffer<typename traits::table_type>(traits::file_identifier())) {
            return {};
        }

        return flatbuffers::GetRoot<typename traits::table_type>(blob.data());
    }

    [[nodiscard]] static entry_list clone_payloads(const entry_list &payloads) {
        entry_list cloned;
        cloned.reserve(payloads.size());
        for (const auto &payload : payloads) {
            if (payload) {
                cloned.push_back(
                    std::make_shared<open_perception_kit::detail::payload_entry>(*payload));
            }
        }
        return cloned;
    }

    [[nodiscard]] std::mutex &mutex() const noexcept {
        return mutex_;
    }

    mutable std::mutex mutex_;
    mutable entry_list payloads_;
    bool valid_ = true;
    std::string error_;
    std::string producer_sdk_name_{OPEN_PERCEPTION_KIT_NAME};
    std::string producer_sdk_version_{OPEN_PERCEPTION_KIT_VERSION};
    std::string producer_schema_set_sha256_{OPEN_PERCEPTION_KIT_SCHEMA_SET_SHA256};
};

} // namespace container
} // namespace open_perception_kit
