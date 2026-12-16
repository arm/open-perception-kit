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

#include "TextDisplay.h"
#include "opk/AudioResults.h"
#include <gtest/gtest.h>

TEST(MetadataTextDisplay, FrameIdentityShowsZeroAndFullWidthIds) {
    open_perception_kit::metadata::FrameIdentityT payload;
    EXPECT_EQ(TextDisplay::formatText(payload), "FrameIdentity: frame_id=unavailable");
    payload.frame_id = 0;
    EXPECT_EQ(TextDisplay::formatText(payload), "FrameIdentity: frame_id=0");
    payload.frame_id = UINT64_MAX;
    EXPECT_EQ(TextDisplay::formatText(payload), "FrameIdentity: frame_id=18446744073709551615");
}

TEST(MetadataTextDisplay, InferenceRegionShowsGeometryAndOptionalConfiguration) {
    open_perception_kit::metadata::InferenceRegionT payload;
    const auto absent = TextDisplay::formatText(payload);
    EXPECT_NE(absent.find("explicitly_configured=unavailable"), std::string::npos);
    EXPECT_NE(absent.find("invalid inference region"), std::string::npos);
    const auto producer = open_perception_kit::makeProducerInfo(
        "nested/infer/@region", "gstreamer/opkinfer", "inference-region");
    payload.layer = open_perception_kit::makeLayerInfo({.producer = producer.get()});
    payload.space = std::make_unique<open_perception_kit::metadata::ImageSpaceT>();
    payload.space->frame_id = 7;
    payload.space->width = 640;
    payload.space->height = 480;
    payload.space->origin_x = 10;
    payload.space->origin_y = 20;
    payload.space->extent_width = 100;
    payload.space->extent_height = 50;
    payload.explicitly_configured = true;
    const auto configured = TextDisplay::formatText(payload);
    EXPECT_NE(configured.find("explicitly_configured=true"), std::string::npos);
    EXPECT_NE(configured.find("frame=7 original=640x480 origin=(10,20) extent=(100,50)"),
              std::string::npos);
    EXPECT_NE(configured.find("producer=nested/infer/@region"), std::string::npos);
    payload.space->origin_x = 10.5;
    EXPECT_NE(TextDisplay::formatText(payload).find("invalid inference region"), std::string::npos);
    payload.space->origin_x = 10;
    payload.explicitly_configured = flatbuffers::nullopt;
    EXPECT_NE(TextDisplay::formatText(payload).find("invalid inference region"), std::string::npos);
    payload.explicitly_configured = false;
    EXPECT_NE(TextDisplay::formatText(payload).find("invalid inference region"), std::string::npos);
    payload.space->origin_x = payload.space->origin_y = 0;
    payload.space->extent_width = 640;
    payload.space->extent_height = 480;
    EXPECT_NE(TextDisplay::formatText(payload).find("explicitly_configured=false"),
              std::string::npos);
    payload.space->extent_width = 0;
    EXPECT_NE(TextDisplay::formatText(payload).find("invalid inference region"), std::string::npos);
}

TEST(MetadataTextDisplay, ImageClassificationCoverageIsExplicitAndNeverInferredFromSubject) {
    open_perception_kit::metadata::ClassificationsT payload;
    auto item = std::make_unique<open_perception_kit::metadata::ClassificationT>();
    item->subject_id = 99;
    payload.classifications.push_back(std::move(item));
    EXPECT_NE(TextDisplay::formatText(payload).find("coverage: unknown/not applicable"),
              std::string::npos);
    auto &observed = payload.classifications[0]->observed_image;
    observed = open_perception_kit::makeImageSpace({.width = 20,
                                                    .height = 10,
                                                    .frameId = 7,
                                                    .frameWidth = 640,
                                                    .frameHeight = 480,
                                                    .cropX = 100,
                                                    .cropY = 50});
    EXPECT_NE(TextDisplay::formatText(payload).find(
                  "frame=7 origin=(100,50) extent=(20,10) source=640x480"),
              std::string::npos);
    observed->extent_width = 0;
    EXPECT_NE(TextDisplay::formatText(payload).find("coverage: invalid"), std::string::npos);
}

TEST(MetadataTextDisplay, UnknownBitmapTypesAreNotReinterpretedAsBytes) {
    open_perception_kit::metadata::SegmentationMasksT payload;
    auto mask = std::make_unique<open_perception_kit::metadata::SegmentationMaskT>();
    mask->bitmap = std::make_unique<open_perception_kit::metadata::BitmapDataT>();
    mask->bitmap->encoding = static_cast<open_perception_kit::metadata::BitmapEncoding>(99);
    mask->bitmap->pixels = {1, 2, 3, 4};
    payload.masks.push_back(std::move(mask));
    const auto text = TextDisplay::formatText(payload);
    EXPECT_NE(text.find("invalid-bitmap"), std::string::npos);
    EXPECT_EQ(text.find("min="), std::string::npos);
}

TEST(MetadataTextDisplay, PresenceShowsRawScoresRatherThanInventedProbabilities) {
    open_perception_kit::metadata::PersonPresencesT payload;
    auto presence = std::make_unique<open_perception_kit::metadata::PersonPresenceT>();
    presence->result = std::make_unique<open_perception_kit::metadata::PersonPresenceResultT>();
    presence->result->person_present = true;
    presence->result->yes_score = 2;
    presence->result->no_score = -1;
    payload.presences.push_back(std::move(presence));
    const auto text = TextDisplay::formatText(payload);
    EXPECT_NE(text.find("outcome=person"), std::string::npos);
    EXPECT_NE(text.find("raw_yes=2.000 raw_no=-1.000"), std::string::npos);
    EXPECT_NE(text.find("coverage: unknown"), std::string::npos);
    open_perception_kit::metadata::ScopedPersonPresencesT scoped;
    scoped.presences = std::move(payload.presences);
    EXPECT_EQ(TextDisplay::formatText(scoped).find("outcome=person"), std::string::npos);
    scoped.presences[0]->observed_image = open_perception_kit::makeImageSpace({.width = 20,
                                                                               .height = 10,
                                                                               .frameId = 7,
                                                                               .frameWidth = 64,
                                                                               .frameHeight = 48,
                                                                               .cropX = 4,
                                                                               .cropY = 5});
    const auto scopedText = TextDisplay::formatText(scoped);
    EXPECT_NE(scopedText.find("ScopedPersonPresences:"), std::string::npos);
    EXPECT_NE(scopedText.find("outcome=person"), std::string::npos);
    EXPECT_NE(scopedText.find("origin=(4,5) extent=(20,10)"), std::string::npos);
}

TEST(MetadataTextDisplay, AudioMissingAndMeasuredZeroRemainDistinct) {
    open_perception_kit::metadata::VoiceActivityDetectionsT payload;
    auto value = std::make_unique<open_perception_kit::metadata::VoiceActivityDetectionT>();
    value->window_end_sample = 512;
    EXPECT_FALSE(opk::audio_results::valid(*value));
    value->speech_probability = 0;
    value->speech_active = false;
    value->window_start_ts_ns = 0;
    value->window_end_ts_ns = 32000000;
    EXPECT_TRUE(opk::audio_results::valid(*value));
    payload.detections.push_back(std::move(value));
    const auto text = TextDisplay::formatText(payload);
    EXPECT_NE(text.find("active=false probability=0.000"), std::string::npos);
    EXPECT_NE(text.find("pts=[0,32000000)"), std::string::npos);
    payload.detections[0]->speech_active = flatbuffers::nullopt;
    EXPECT_NE(TextDisplay::formatText(payload).find("unavailable"), std::string::npos);
}

TEST(MetadataTextDisplay, EmbeddingsExposeComparisonSpaceAndExplicitSubject) {
    open_perception_kit::metadata::ObjectEmbeddingsT payload;
    auto value = std::make_unique<open_perception_kit::metadata::ObjectEmbeddingT>();
    value->subject_id = 7;
    value->values = {1, 0};
    value->space = std::make_unique<open_perception_kit::metadata::EmbeddingSpaceT>();
    value->space->id = "test:space:v1";
    value->space->dimensions = 2;
    value->space->metric = open_perception_kit::metadata::EmbeddingMetric::Cosine;
    payload.embeddings.push_back(std::move(value));
    const auto text = TextDisplay::formatText(payload);
    EXPECT_NE(text.find("subject=7 space=test:space:v1 dimensions=2 metric=Cosine usable=true"),
              std::string::npos);
}

TEST(MetadataTextDisplay, ClassificationShowsTheAnalyzedAudioWindowWithoutAnInputBuffer) {
    open_perception_kit::metadata::ClassificationsT payload;
    auto value = std::make_unique<open_perception_kit::metadata::ClassificationT>();
    value->kind = open_perception_kit::metadata::ClassificationKind::Categorical;
    value->label_set = "test:commands";
    opk::AudioInferenceMetadata audio;
    audio.sourceId = "audio/pcm";
    audio.sessionId = "run";
    audio.segmentIndex = 2;
    audio.sampleRateHz = 16000;
    audio.windowEndSample = 512;
    audio.windowStartTimestampNs = 0;
    audio.windowEndTimestampNs = 32000000;
    audio.discontinuity = true;
    auto window = opk::audio_results::makeWindow(audio);
    ASSERT_TRUE(window);
    value->subject_id = window->object->id;
    const auto expectedSubject = std::to_string(window->object->id);
    open_perception_kit::metadata::AudioWindowsT windows;
    windows.windows.push_back(std::move(window));
    payload.classifications.push_back(std::move(value));
    const auto text = TextDisplay::formatText(payload) + TextDisplay::formatText(windows);
    EXPECT_NE(text.find("candidates=0"), std::string::npos);
    EXPECT_NE(text.find("source=audio/pcm session=run segment=2 rate_hz=16000 samples=[0,512)"),
              std::string::npos);
    EXPECT_NE(text.find("pts=[0,32000000) discontinuity=true valid=true"), std::string::npos);
    EXPECT_NE(text.find("subject=" + expectedSubject), std::string::npos);
    windows.windows[0]->sample_rate_hz = 0;
    EXPECT_NE(TextDisplay::formatText(windows).find("valid=false"), std::string::npos);
}
