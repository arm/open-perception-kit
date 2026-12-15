/*
 * SPDX-FileCopyrightText: Copyright 2025-2026 Arm Limited and/or its affiliates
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

#include "op/Op.h"

#include <cstring>

#include "GenericAudioPreprocessOp.h"
#include "AudioFrameTrimOp.h"
#include "NemotronFeaturePreprocessOp.h"
#include "NemotronCacheUpdateOp.h"
#include "NemotronProbabilityTrimOp.h"
#include "NemotronAudioPreprocessOp.h"
#include "GenericImagePreprocessOp.h"
#include "GenericPostprocessOp.h"
#include "InferenceControllerOp.h"
#include "PaddleOcrPreprocessOp.h"
#include "TurnDetectorOp.h"

opk::op::Op *createOp(const std::string &opName) {
    if (opName == "NemotronProbabilityTrim")
        return new opk::stdop::NemotronProbabilityTrimOp();
    if (opName == "NemotronCacheUpdate")
        return new opk::stdop::NemotronCacheUpdateOp();
    if (opName == "NemotronFeaturePreprocess")
        return new opk::stdop::NemotronFeaturePreprocessOp();
    if (opName == "AudioFrameTrim")
        return new opk::stdop::AudioFrameTrimOp();
    if (opName == "GenericPostprocess")
        return new opk::stdop::GenericPostprocessOp();
    if (opName == "NemotronAudioPreprocess")
        return new opk::stdop::NemotronAudioPreprocessOp();
    if (opName == "GenericAudioPreprocess")
        return new opk::stdop::GenericAudioPreprocessOp();
    if (opName == "GenericImagePreprocess")
        return new opk::stdop::GenericImagePreprocessOp();
    if (opName == "PaddleOcrPreprocess")
        return new opk::stdop::PaddleOcrPreprocessOp();
    if (opName == "InferenceController")
        return new opk::stdop::InferenceControllerOp();
    if (opName == "TurnDetector")
        return new opk::stdop::TurnDetectorOp();
    return nullptr;
}

// ---

extern "C" void opk_delete_op_instance(void *opInstacnce) {
    delete (opk::op::Op *)opInstacnce;
}

extern "C" void *opk_create_op_instance(const char *opName) {
    if (!opName)
        return nullptr;
    return createOp(opName);
}
