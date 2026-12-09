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

#include "YoloePromptPrepareOp.h"
#include "PythonRuntime.h"
#include "YoloePreparedPrompt.h"
#include "op/OpChainContext.h"
#include "opk/BilinearImageTensor.h"
#include "opk/QueryPromptInputs.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <numeric>

namespace opk::python {
YoloePreparedPrompt::YoloePreparedPrompt(std::shared_ptr<const PromptSnapshot> snapshot_,
                                         std::vector<std::string> groupIds_,
                                         std::vector<float> conditioning_)
    : PreparedPrompt(std::move(snapshot_), YoloePreparationContract),
      groupIds(std::move(groupIds_)), conditioning(std::move(conditioning_)) {}

size_t YoloePreparedPrompt::ownedBytes() const {
    size_t bytes = sizeof(*this) + conditioning.capacity() * sizeof(float) +
                   groupIds.capacity() * sizeof(std::string);
    for (const auto &group : groupIds) {
        bytes += group.capacity() + 1;
    }
    return bytes;
}

namespace {
constexpr int FeatureWidth = 512;
class YoloePreparationAdapter final : public op::PromptPreparationAdapter {
  public:
    ~YoloePreparationAdapter() override;
    Result<void> configure(const AttributeMap &attributes) override;
    Result<void>
    bind(const op::Op &owner, const size_t index, const std::vector<op::Op *> &ops) override;
    Result<void> validatePromptEdit(const PromptSnapshot &snapshot) const override;
    bool acceptsPrompt(const PromptFormat format,
                       const std::string_view inferenceId,
                       const std::string_view source) const override;
    std::span<const op::PromptConsumerCapability> promptCapabilities() const override;
    PreparationContract preparationContract() const override {
        return YoloePreparationContract;
    }
    size_t maxPreparedBytes() const override {
        return size_t{64} * 1024;
    }
    Result<std::shared_ptr<const PreparedPrompt>>
    prepare(const std::shared_ptr<const PromptSnapshot> &snapshot) override;
    size_t encoderBatchCount() const {
        return encoderBatches;
    }

    Result<void> begin(const std::shared_ptr<const PromptSnapshot> &snapshot);
    Result<bool> collect(op::OpChainContext &context);

  private:
    Result<std::vector<int64_t>>
    encodeDescriptions(const open_perception_kit::metadata::TextPromptPayload &payload) const;
    Result<void> prepareText(const std::shared_ptr<const PromptSnapshot> &snapshot);
    Result<void> prepareVisual(const std::shared_ptr<const PromptSnapshot> &snapshot);
    Result<void> writeVisualInputs(const BilinearImageTensor &image,
                                   const std::span<const float> regions);
    std::string mode;
    std::string inferenceInstance;
    std::string sourceName;
    const op::OpInterfaceInference *encoder = nullptr;
    op::OpInterfaceResizableInput *resizable = nullptr;
    std::weak_ptr<const PromptSnapshot> pending;
    std::vector<std::string> groups;
    std::vector<float> features;
    std::vector<size_t> indices;
    size_t nextReference = 0;
    mutable std::mutex tokenizerMutex;
    PyObjectPtr tokenizer;
    size_t encoderBatches = 0;
};

constexpr size_t TokenCount = 77;
constexpr size_t MaxConditioningBytes = MaxQueryPromptGroups * FeatureWidth * sizeof(float);

Result<PyObjectPtr> loadTokenizer(const std::filesystem::path &script,
                                  const std::filesystem::path &vocabulary) {
    PyObjectPtr utility(PyImport_ImportModule("importlib.util"));
    PyObjectPtr spec(utility ? PyObject_CallMethod(utility.get(),
                                                   "spec_from_file_location",
                                                   "ss",
                                                   "opk_query_tokenizer",
                                                   script.c_str())
                             : nullptr);
    PyObjectPtr module(
        spec ? PyObject_CallMethod(utility.get(), "module_from_spec", "O", spec.get()) : nullptr);
    PyObjectPtr loader(spec ? PyObject_GetAttrString(spec.get(), "loader") : nullptr);
    PyObjectPtr loaded(module && loader
                           ? PyObject_CallMethod(loader.get(), "exec_module", "O", module.get())
                           : nullptr);
    PyObjectPtr tokenizer(
        loaded ? PyObject_CallMethod(module.get(), "create_tokenizer", "s", vocabulary.c_str())
               : nullptr);
    if (!tokenizer || !PyCallable_Check(tokenizer.get())) {
        return tl::unexpected(OPK_ERROR(ErrorFlag::InvalidData,
                                        "Unable to load query tokenizer: " + formatPythonError()));
    }
    return tokenizer;
}

YoloePreparationAdapter::~YoloePreparationAdapter() {
    if (tokenizer) {
        const GILGuard gil;
        tokenizer = PyObjectPtr{};
    }
}

Result<void> YoloePreparationAdapter::configure(const AttributeMap &attributes) {
    encoderBatches = 0;
    if (tokenizer) {
        const GILGuard gil;
        tokenizer = PyObjectPtr{};
    }
    encoder = nullptr;
    resizable = nullptr;
    try {
        mode = attributes.getStringOrDefault("mode", "text");
        inferenceInstance = attributes.getString("inferenceInstance");
        sourceName = attributes.getStringOrDefault("inputImageSourceName", "pipelineVideoFrame");
        if ((mode != "text" && mode != "visual") || inferenceInstance.empty() ||
            sourceName.empty()) {
            return tl::unexpected(OPK_ERROR(
                ErrorFlag::InvalidOpChain,
                "Query preparation requires text or visual mode and an explicit destination"));
        }
        if (mode == "visual") {
            return {};
        }
        ensureRuntime();
        const GILGuard gil;
        auto loaded = loadTokenizer(attributes.getString("tokenizerScript"),
                                    attributes.getString("tokenizerVocabulary"));
        if (!loaded) {
            return tl::unexpected(loaded.error());
        }
        tokenizer = std::move(*loaded);
        return {};
    } catch (const std::exception &error) {
        return tl::unexpected(OPK_ERROR(ErrorFlag::InvalidOpChain, error.what()));
    }
}

Result<void> validateEncoderGraph(const Model &graph, const std::string_view mode) {
    if (mode == "text" &&
        (graph.inputs.size() != 1 || graph.outputs.size() != 1 ||
         graph.inputs[0].name != "tokens" || graph.outputs[0].name != "conditioning" ||
         graph.inputs[0].valueType != Dtype::Int64 ||
         !(graph.inputs[0].shape == Shape(-1, static_cast<int>(TokenCount))))) {
        return tl::unexpected(OPK_ERROR(ErrorFlag::InvalidData,
                                        "Text encoder does not expose dynamic int64 tokens[Q,77]"));
    }
    if (mode == "visual" &&
        (graph.inputs.size() != 2 || graph.outputs.size() != 1 ||
         graph.inputs[0].name != "reference" || graph.inputs[1].name != "regions" ||
         graph.outputs[0].name != "conditioning" || graph.inputs[0].valueType != Dtype::Float32 ||
         graph.inputs[1].valueType != Dtype::Float32 ||
         !(graph.inputs[0].shape == Shape(1, 3, 640, 640)) ||
         !(graph.inputs[1].shape == Shape(1, -1, 80, 80)))) {
        return tl::unexpected(
            OPK_ERROR(ErrorFlag::InvalidData,
                      "Visual encoder requires RGB reference[1,3,640,640] and regions[1,Q,80,80]"));
    }
    const auto &outputShape = graph.outputs[0].shape;
    if (graph.outputs[0].valueType != Dtype::Float32 || outputShape.rank != 3 ||
        (outputShape.dims[0] != 1 && outputShape.dims[0] != -1) || outputShape.dims[1] != -1 ||
        (outputShape.dims[2] != FeatureWidth && outputShape.dims[2] != -1)) {
        return tl::unexpected(
            OPK_ERROR(ErrorFlag::InvalidData,
                      "Query encoder must produce final Float32 conditioning[1,Q,512]"));
    }
    return {};
}

Result<void> YoloePreparationAdapter::bind(const op::Op &owner,
                                           const size_t index,
                                           const std::vector<op::Op *> &ops) {
    if (!owner.loopId || index + 2 >= ops.size() ||
        (index && ops[index - 1]->loopId == owner.loopId) ||
        ops[index + 1]->loopId != owner.loopId || ops[index + 2]->loopId != owner.loopId ||
        !ops[index + 2]->as<YoloePromptCollectOp>() ||
        (index + 3 < ops.size() && ops[index + 3]->loopId == owner.loopId)) {
        return tl::unexpected(
            OPK_ERROR(ErrorFlag::InvalidOpChain,
                      "Query encoding requires one contiguous prepare/inference/collect loop"));
    }
    encoder = ops[index + 1]->as<op::OpInterfaceInference>();
    resizable = ops[index + 1]->as<op::OpInterfaceResizableInput>();
    if (!encoder || !resizable) {
        return tl::unexpected(OPK_ERROR(ErrorFlag::InvalidOpChain,
                                        "Query encoder requires inference with resizable inputs"));
    }
    if (const auto valid = validateEncoderGraph(resizable->getDeclaredModel(), mode); !valid) {
        return valid;
    }
    for (size_t target = index + 3; target < ops.size(); ++target) {
        if (ops[target]->instanceId == inferenceInstance && ops[target]->loopId == 0 &&
            ops[target]->as<op::OpInterfaceInference>()) {
            return {};
        }
    }
    return tl::unexpected(
        OPK_ERROR(ErrorFlag::InvalidOpChain, "Query preparation destination inference is missing"));
}

bool YoloePreparationAdapter::acceptsPrompt(const PromptFormat format,
                                            const std::string_view inferenceId,
                                            const std::string_view source) const {
    return ((mode == "text" && format == TextPromptFormat) ||
            (mode == "visual" && format == VisualPromptFormat)) &&
           inferenceId == inferenceInstance && source == sourceName;
}

std::span<const op::PromptConsumerCapability> YoloePreparationAdapter::promptCapabilities() const {
    static constexpr std::array text{
        op::PromptConsumerCapability{TextPromptFormat,
                                     "yoloe-reprta-savpe-conditioning-v1",
                                     {MaxQueryPromptGroups, 0, 0, 0, MaxPromptDescriptionBytes},
                                     77}};
    static constexpr std::array visual{
        op::PromptConsumerCapability{VisualPromptFormat,
                                     "yoloe-reprta-savpe-conditioning-v1",
                                     {MaxQueryPromptGroups,
                                      MaxPromptReferences,
                                      MaxPromptReferenceDimension,
                                      MaxPromptReferenceBytes}}};
    return mode == "text" ? std::span<const op::PromptConsumerCapability>{text}
                          : std::span<const op::PromptConsumerCapability>{visual};
}

Result<std::vector<int64_t>> YoloePreparationAdapter::encodeDescriptions(
    const open_perception_kit::metadata::TextPromptPayload &payload) const {
    // Admission and streaming can interleave while the tokenizer releases the GIL.
    const auto lock = lockWithoutGil(tokenizerMutex);
    const size_t count = payload.groups()->size();
    std::vector<int64_t> tokens(count * TokenCount);
    const GILGuard gil;
    PyObjectPtr descriptions(PyList_New(static_cast<Py_ssize_t>(count)));
    if (!descriptions) {
        return tl::unexpected(OPK_ERROR(ErrorFlag::InvalidData, formatPythonError()));
    }
    for (size_t index = 0; index < count; ++index) {
        const auto *const group = payload.groups()->Get(index);
        PyObject *const text = PyUnicode_DecodeUTF8(
            group->description()->c_str(), group->description()->size(), "strict");
        if (!text) {
            return tl::unexpected(OPK_ERROR(ErrorFlag::InvalidData, formatPythonError()));
        }
        PyList_SET_ITEM(descriptions.get(), static_cast<Py_ssize_t>(index), text);
    }
    PyObjectPtr encoded(PyObject_CallOneArg(tokenizer.get(), descriptions.get()));
    if (!encoded || !PyList_Check(encoded.get()) ||
        PyList_Size(encoded.get()) != static_cast<Py_ssize_t>(count)) {
        return tl::unexpected(
            OPK_ERROR(ErrorFlag::InvalidData, "Query tokenization failed: " + formatPythonError()));
    }
    for (size_t group = 0; group < count; ++group) {
        PyObject *const row = PyList_GetItem(encoded.get(), static_cast<Py_ssize_t>(group));
        if (!PyList_Check(row) || PyList_Size(row) != TokenCount) {
            return tl::unexpected(OPK_ERROR(ErrorFlag::InvalidData,
                                            "Tokenizer must return exactly 77 tokens per group"));
        }
        for (size_t index = 0; index < TokenCount; ++index) {
            const int64_t token =
                PyLong_AsLongLong(PyList_GetItem(row, static_cast<Py_ssize_t>(index)));
            if (PyErr_Occurred() || token < 0 || token >= 49408) {
                PyErr_Clear();
                return tl::unexpected(OPK_ERROR(ErrorFlag::InvalidData,
                                                "Tokenizer returned an invalid vocabulary index"));
            }
            tokens[group * TokenCount + index] = token;
        }
    }
    return tokens;
}

constexpr size_t GridSide = 80;
constexpr size_t EncoderSide = 640;

size_t firstGridCell(const float coordinate) {
    return static_cast<size_t>(
        std::clamp(std::ceil(coordinate * GridSide), 0.0F, static_cast<float>(GridSide)));
}

// Admission and rasterization share the encoder's Float32 xyxy/xywh conversion.
std::pair<size_t, size_t> gridInterval(
    const double from, const double to, const size_t length, const size_t pad, const float gain) {
    const float first = (static_cast<float>(from * length) * gain + pad) / EncoderSide;
    const float last = (static_cast<float>(to * length) * gain + pad) / EncoderSide;
    const float center = (first + last) / 2;
    const float half = (last - first) / 2;
    return {firstGridCell(center - half), firstGridCell(center + half)};
}

Result<PixelRect>
visualGridRegion(const open_perception_kit::metadata::PromptReferenceImage &reference,
                 const open_perception_kit::metadata::VisualPromptBox &box) {
    const auto rect =
        bilinearLetterboxRect(reference.width(), reference.height(), EncoderSide, EncoderSide);
    const float gain =
        std::min(double{EncoderSide} / reference.width(), double{EncoderSide} / reference.height());
    const auto [left, right] =
        gridInterval(box.left(), box.right(), reference.width(), rect.x, gain);
    const auto [top, bottom] =
        gridInterval(box.top(), box.bottom(), reference.height(), rect.y, gain);
    if (left >= right || top >= bottom) {
        return tl::unexpected(OPK_ERROR(
            ErrorFlag::InvalidData, "Visual prompt region is empty at the encoder's 80x80 grid"));
    }
    return PixelRect{left, top, right - left, bottom - top};
}

Result<void> YoloePreparationAdapter::validatePromptEdit(const PromptSnapshot &snapshot) const {
    if (mode != "text") {
        const auto valid = validateVisualPrompt(snapshot, inferenceInstance, sourceName);
        if (!valid || !snapshot.payload) {
            return valid;
        }
        const auto &payload = static_cast<const VisualPromptPayload &>(*snapshot.payload).value();
        for (const auto *const group : *payload.groups()) {
            const auto &reference = *payload.references()->Get(group->reference_index());
            const auto region = visualGridRegion(reference, *group->box());
            if (!region) {
                return tl::unexpected(region.error());
            }
        }
        return {};
    }
    const auto valid = validateTextPrompt(snapshot, inferenceInstance, sourceName);
    if (!valid || !snapshot.payload) {
        return valid;
    }
    const auto &payload = static_cast<const TextPromptPayload &>(*snapshot.payload).value();
    // Only the model tokenizer can enforce the content limit before replacing a
    // revision.
    const auto tokens = encodeDescriptions(payload);
    if (!tokens) {
        return tl::unexpected(tokens.error());
    }
    return {};
}

Result<void>
YoloePreparationAdapter::prepareText(const std::shared_ptr<const PromptSnapshot> &snapshot) {
    const auto validation = validateTextPrompt(*snapshot, inferenceInstance, sourceName);
    if (!validation) {
        return tl::unexpected(validation.error());
    }
    const auto &payload = static_cast<const TextPromptPayload &>(*snapshot->payload).value();
    const size_t count = payload.groups()->size();
    indices.resize(count);
    std::iota(indices.begin(), indices.end(), 0);
    for (const auto *const group : *payload.groups()) {
        groups.push_back(group->group_id()->str());
    }
    const auto tokens = encodeDescriptions(payload);
    if (!tokens) {
        return tl::unexpected(tokens.error());
    }
    const auto resized =
        resizable->resizeInputTensor(0,
                                     Shape(static_cast<int>(count), static_cast<int>(TokenCount)),
                                     Dtype::Int64,
                                     MaxQueryPromptGroups * TokenCount * sizeof(int64_t));
    if (!resized) {
        return tl::unexpected(resized.error());
    }
    auto *const destination = encoder->getTensorDataAddress(0);
    if (!destination) {
        return tl::unexpected(OPK_ERROR(ErrorFlag::TensorError, "Missing encoder token storage"));
    }
    std::memcpy(destination, tokens->data(), tokens->size() * sizeof(int64_t));
    return {};
}

Result<std::vector<float>>
rasterizeRegions(const open_perception_kit::metadata::VisualPromptPayload &payload,
                 const size_t referenceIndex,
                 const std::span<const size_t> indices) {
    const auto &reference = *payload.references()->Get(referenceIndex);
    std::vector<float> regions(indices.size() * GridSide * GridSide);
    for (size_t local = 0; local < indices.size(); ++local) {
        const auto &box = *payload.groups()->Get(indices[local])->box();
        const auto region = visualGridRegion(reference, box);
        if (!region) {
            return tl::unexpected(region.error());
        }
        for (size_t y = region->y; y < region->y + region->height; ++y) {
            auto *const row = regions.data() + (local * GridSide + y) * GridSide;
            std::fill_n(row + region->x, region->width, 1.0F);
        }
    }
    return regions;
}

Result<void> YoloePreparationAdapter::writeVisualInputs(const BilinearImageTensor &image,
                                                        const std::span<const float> regions) {
    constexpr size_t imageElements = size_t{3} * 640 * 640;
    const auto imageResized = resizable->resizeInputTensor(
        0, Shape(1, 3, 640, 640), Dtype::Float32, imageElements * sizeof(float));
    if (!imageResized) {
        return tl::unexpected(imageResized.error());
    }
    const auto regionsResized =
        resizable->resizeInputTensor(1,
                                     Shape(1, static_cast<int>(indices.size()), 80, 80),
                                     Dtype::Float32,
                                     MaxQueryPromptGroups * 80 * 80 * sizeof(float));
    if (!regionsResized) {
        return tl::unexpected(regionsResized.error());
    }
    auto *const pixels = encoder->getTensorDataAddress(0);
    auto *const masks = encoder->getTensorDataAddress(1);
    if (!pixels || !masks || image.pixels.size() != imageElements) {
        return tl::unexpected(OPK_ERROR(ErrorFlag::TensorError,
                                        "Invalid visual encoder input storage or image size"));
    }
    std::memcpy(pixels, image.pixels.data(), image.pixels.size() * sizeof(float));
    std::memcpy(masks, regions.data(), regions.size() * sizeof(float));
    return {};
}

Result<void>
YoloePreparationAdapter::prepareVisual(const std::shared_ptr<const PromptSnapshot> &snapshot) {
    const auto &payload = static_cast<const VisualPromptPayload &>(*snapshot->payload).value();
    const size_t count = payload.groups()->size();
    while (nextReference < payload.references()->size()) {
        const size_t referenceIndex = nextReference++;
        indices.clear();
        for (size_t group = 0; group < count; ++group) {
            if (payload.groups()->Get(group)->reference_index() == referenceIndex) {
                indices.push_back(group);
            }
        }
        if (indices.empty()) {
            continue;
        }
        const auto &reference = *payload.references()->Get(referenceIndex);
        const auto image =
            buildBilinearImageTensor({reference.pixels()->data(), reference.pixels()->size()},
                                     reference.width(),
                                     reference.height(),
                                     static_cast<size_t>(reference.width()) * 3,
                                     RawImagePixelFormat::Rgb,
                                     encoder->getModel().inputs[0]);
        if (!image) {
            return tl::unexpected(image.error());
        }
        const auto regions = rasterizeRegions(payload, referenceIndex, indices);
        if (!regions) {
            return tl::unexpected(regions.error());
        }
        return writeVisualInputs(*image, *regions);
    }
    indices.clear();
    return {};
}

Result<void> YoloePreparationAdapter::begin(const std::shared_ptr<const PromptSnapshot> &snapshot) {
    pending = snapshot;
    groups.clear();
    features.clear();
    indices.clear();
    nextReference = 0;
    if (mode == "text") {
        const auto written = prepareText(snapshot);
        if (!written) {
            return written;
        }
    } else {
        const auto valid = validateVisualPrompt(*snapshot, inferenceInstance, sourceName);
        if (!valid) {
            return valid;
        }
        const auto &payload = static_cast<const VisualPromptPayload &>(*snapshot->payload).value();
        for (const auto *const group : *payload.groups()) {
            groups.push_back(group->group_id()->str());
        }
        const auto written = prepareVisual(snapshot);
        if (!written) {
            return written;
        }
    }
    features.resize(groups.size() * FeatureWidth);
    return {};
}

Result<bool> YoloePreparationAdapter::collect(op::OpChainContext &context) {
    if (!context.prompt || pending.lock() != context.prompt || indices.empty() ||
        context.inferenceOutputTensorCount != 1) {
        return tl::unexpected(OPK_ERROR(ErrorFlag::TensorError, "Missing prompt encoder batch"));
    }

    const auto &output = context.inferenceOutputTensors[0];
    if (!output.isValid() || output.getValueType() != Dtype::Float32 ||
        output.getShape() != Shape(1, static_cast<int>(indices.size()), FeatureWidth)) {
        return tl::unexpected(
            OPK_ERROR(ErrorFlag::TensorError, "Unexpected encoder conditioning output"));
    }
    // The encoder batches by reference. Restore caller group order for detector conditioning.
    for (size_t row = 0; row < indices.size(); ++row) {
        float *const destination = features.data() + indices[row] * FeatureWidth;
        std::memcpy(destination,
                    output.getData() + row * FeatureWidth * sizeof(float),
                    FeatureWidth * sizeof(float));
        if (!std::all_of(destination, destination + FeatureWidth, [](const float value) {
                return std::isfinite(value);
            })) {
            return tl::unexpected(OPK_ERROR(ErrorFlag::TensorError, "Non-finite conditioning"));
        }
    }
    // Count successful encoder batches, including each reference in a visual edit.
    ++encoderBatches;
    context.inferenceOutputTensors = {};
    context.inferenceOutputTensorCount = 0;
    if (mode == "visual") {
        const auto next = prepareVisual(context.prompt);
        if (!next) {
            return tl::unexpected(next.error());
        }
        if (!indices.empty()) {
            return false;
        }
    }
    return true;
}

Result<std::shared_ptr<const PreparedPrompt>>
YoloePreparationAdapter::prepare(const std::shared_ptr<const PromptSnapshot> &snapshot) {
    // All batches have succeeded before this revision enters the preparation cache.
    pending.reset();
    return std::make_shared<const YoloePreparedPrompt>(
        snapshot, std::move(groups), std::move(features));
}

} // namespace

Result<void> YoloePromptPackOp::configure(const AttributeMap &attributes) {
    try {
        packed.reset();
        preparationInstances.clear();
        if (attributes.contains("preparationInstances")) {
            if (attributes.contains("preparationInstance")) {
                return tl::unexpected(
                    OPK_ERROR(ErrorFlag::InvalidOpChain, "Conflicting preparation bindings"));
            }
            for (const auto &name : attributes.getArray("preparationInstances")) {
                preparationInstances.push_back(name.asString());
            }
        } else {
            preparationInstances.push_back(attributes.getString("preparationInstance"));
        }
        inferenceInstance = attributes.getString("inferenceInstance");
        sourceName = attributes.getStringOrDefault("inputImageSourceName", "pipelineVideoFrame");
        if (preparationInstances.empty() || inferenceInstance.empty() || sourceName.empty()) {
            return tl::unexpected(
                OPK_ERROR(ErrorFlag::InvalidOpChain, "Query packing requires explicit bindings"));
        }
        return {};
    } catch (const std::exception &error) {
        return tl::unexpected(OPK_ERROR(ErrorFlag::InvalidOpChain, error.what()));
    }
}

op::InferenceInputBinding YoloePromptPackOp::getInputBinding() const {
    return {inferenceInstance, sourceName, {&tensorIndex, 1}};
}

bool YoloePromptPackOp::acceptsPrompt(const PromptFormat format,
                                      const std::string_view inferenceId,
                                      const std::string_view source) const {
    return inferenceId == inferenceInstance && source == sourceName &&
           std::ranges::find(routes, format, &Route::format) != routes.end();
}

Result<void> YoloePromptPackOp::validatePromptEdit(const PromptSnapshot &snapshot) const {
    if (!snapshot.payload) {
        return {};
    }
    const auto route = std::ranges::find(routes, snapshot.payload->format(), &Route::format);
    if (route == routes.end()) {
        return tl::unexpected(
            OPK_ERROR(ErrorFlag::InvalidData, "No encoder for the prompt format"));
    }
    return route->support->validatePromptEdit(snapshot);
}

Result<void> YoloePromptPackOp::bindProviders(const std::span<op::Op *const> candidates) {
    routes.clear();
    capabilities.clear();
    packed.reset();
    for (const auto &name : preparationInstances) {
        const auto found = std::ranges::find(candidates, name, &op::Op::instanceId);
        if (name.empty() || found == candidates.end()) {
            return tl::unexpected(
                OPK_ERROR(ErrorFlag::InvalidOpChain, "Missing preparation instance: " + name));
        }
        const auto *const provider = (*found)->as<PreparedPromptProvider>();
        const auto *const consumer = (*found)->as<op::PromptFormatSupport>();
        if (!provider || !consumer) {
            return tl::unexpected(
                OPK_ERROR(ErrorFlag::InvalidOpChain, "Invalid preparation provider: " + name));
        }
        const auto count = routes.size();
        for (const auto format : {TextPromptFormat, VisualPromptFormat}) {
            if (!consumer->acceptsPrompt(format, inferenceInstance, sourceName)) {
                continue;
            }
            if (std::ranges::find(routes, format, &Route::format) != routes.end()) {
                return tl::unexpected(
                    OPK_ERROR(ErrorFlag::InvalidOpChain,
                              "Ambiguous preparation format: " + std::string(format.id)));
            }
            routes.push_back({format, provider, consumer});
            for (const auto &capability : consumer->promptCapabilities()) {
                if (capability.format == format) {
                    capabilities.push_back(capability);
                }
            }
        }
        if (routes.size() == count) {
            return tl::unexpected(OPK_ERROR(ErrorFlag::InvalidOpChain,
                                            "Preparation rejects query destination: " + name));
        }
    }
    return {};
}

Result<void> YoloePromptPackOp::bind(const size_t index, const std::vector<op::Op *> &ops) {
    if (index == 0 || index + 1 >= ops.size() || loopId != 0 || ops[index + 1]->loopId != 0) {
        return tl::unexpected(
            OPK_ERROR(ErrorFlag::InvalidOpChain,
                      "Query packing requires an unlooped image/pack/inference sequence"));
    }
    const auto *const image = ops[index - 1]->as<op::OpInterfaceImageInputPreprocessor>();
    inference = ops[index + 1]->as<op::OpInterfaceInference>();
    resizable = ops[index + 1]->as<op::OpInterfaceResizableInput>();
    shared = ops[index + 1]->as<op::OpInterfaceSharedInput>();
    auto bindings = bindProviders(std::span(ops).first(index - 1));
    if (!bindings) {
        return bindings;
    }
    const auto imageBinding = image ? image->getImageInputBinding() : op::InferenceInputBinding{};
    if (!image || imageBinding.tensorIndices.size() != 1 || !inference || !resizable ||
        ops[index + 1]->instanceId != inferenceInstance ||
        imageBinding.inferenceInstance != inferenceInstance ||
        imageBinding.sourceName != sourceName || imageBinding.tensorIndices[0] != 0 ||
        inference->getModel().inputs.size() != 2) {
        return tl::unexpected(OPK_ERROR(
            ErrorFlag::InvalidOpChain,
            "Query packing requires matching preparation/image/dynamic inference bindings"));
    }
    const auto &imageInput = inference->getModel().inputs[0];
    // The allocated group count changes between invocations; the graph contract does
    // not.
    const auto &declared = resizable->getDeclaredModel();
    if (declared.inputs.size() != 2 || declared.inputs[1].shape != Shape(1, -1, FeatureWidth) ||
        declared.inputs[1].valueType != Dtype::Float32) {
        return tl::unexpected(OPK_ERROR(ErrorFlag::InvalidOpChain,
                                        "Detector requires Float32 conditioning[1,Q,512]"));
    }
    const auto &input = inference->getModel().inputs[1];
    if (!(imageInput.shape == Shape(1, 3, 640, 640)) || imageInput.valueType != Dtype::Float32 ||
        imageInput.dataKind != DataKind::ImageRgbChw || !imageInput.keepAspectRatio ||
        !MeanStd::isDefaultMean(imageInput.mean) || !MeanStd::isDefaultStd(imageInput.std) ||
        imageInput.letterboxRed != DefaultLetterboxColor ||
        imageInput.letterboxGreen != DefaultLetterboxColor ||
        imageInput.letterboxBlue != DefaultLetterboxColor || !imageInput.valueInputs.empty() ||
        imageInput.matchShapeOutputIndex != InvalidTensorIndex ||
        input.valueType != Dtype::Float32 || !input.valueInputs.empty() ||
        input.matchShapeOutputIndex != InvalidTensorIndex) {
        return tl::unexpected(
            OPK_ERROR(ErrorFlag::InvalidOpChain,
                      "Query packing requires the qualified RGB640 / conditioning512 contract"));
    }
    return {};
}

Result<void> YoloePromptPackOp::writeInputs(op::OpChainContext &context) {
    packed.reset();
    const auto route = std::ranges::find(routes, context.prompt->payload->format(), &Route::format);
    if (route == routes.end()) {
        return tl::unexpected(
            OPK_ERROR(ErrorFlag::InvalidData, "No encoder for the active prompt format"));
    }
    const auto state = route->provider->preparedFor(context.prompt, YoloePreparationContract);
    const auto prepared = std::dynamic_pointer_cast<const YoloePreparedPrompt>(state);
    const auto &geometry = context.inferenceInfo.image;
    if (!prepared || prepared->snapshot != context.prompt ||
        prepared->contract != YoloePreparationContract || prepared->groupIds.empty() ||
        prepared->groupIds.size() > MaxQueryPromptGroups ||
        prepared->conditioning.size() != prepared->groupIds.size() * FeatureWidth ||
        geometry.modelWidth != 640 || geometry.modelHeight != 640 || geometry.cropX != 0 ||
        geometry.cropY != 0 || geometry.frameId == 0 ||
        context.inferenceInfo.parentId != geometry.frameId ||
        geometry.width != geometry.frameWidth || geometry.height != geometry.frameHeight) {
        return tl::unexpected(
            OPK_ERROR(ErrorFlag::InvalidData,
                      "Query packing lacks matching prepared state or full target geometry"));
    }
    const auto resized = resizable->resizeInputTensor(
        tensorIndex,
        Shape(1, static_cast<int>(prepared->groupIds.size()), FeatureWidth),
        Dtype::Float32,
        MaxConditioningBytes);
    if (!resized) {
        return tl::unexpected(resized.error());
    }
    if (shared) {
        const auto owned = shared->setOwnedInputStorage(tensorIndex);
        if (!owned) {
            return tl::unexpected(owned.error());
        }
    }
    auto *const target = inference->getTensorDataAddress(tensorIndex);
    if (!target) {
        return tl::unexpected(
            OPK_ERROR(ErrorFlag::TensorError, "Conditioning input has no storage"));
    }
    std::memcpy(
        target, prepared->conditioning.data(), prepared->conditioning.size() * sizeof(float));
    packed = prepared;
    return {};
}

YoloePromptPrepareOp::YoloePromptPrepareOp()
    : op::PromptPrepareOp(std::make_unique<YoloePreparationAdapter>()) {}

std::span<const std::string_view> YoloePromptPrepareOp::descriptorFileAttributes() const {
    static constexpr std::array<std::string_view, 2> files{"tokenizerScript",
                                                           "tokenizerVocabulary"};
    return files;
}

Result<op::OpSignal> YoloePromptPrepareOp::process(op::OpChainContext &context) try {
    const auto action = beginPreparation(context);
    if (!action) {
        return tl::unexpected(action.error());
    }
    switch (*action) {
    case PreparationDecision::NoPrompt:
        return op::OpSignal::AbortChain;
    case PreparationDecision::CacheHit:
    case PreparationDecision::RoutedToPeer:
        return op::OpSignal::BreakLoop;
    case PreparationDecision::Prepare:
        break;
    }
    auto &adapter = static_cast<YoloePreparationAdapter &>(preparationAdapter());
    const auto written = adapter.begin(context.prompt);
    if (!written) {
        return tl::unexpected(written.error());
    }
    return op::OpSignal::Continue;
} catch (const std::exception &error) {
    return tl::unexpected(OPK_ERROR(ErrorFlag::InvalidData, error.what()));
}

Result<op::OpSignal> YoloePromptPrepareOp::collect(op::OpChainContext &context) try {
    auto &adapter = static_cast<YoloePreparationAdapter &>(preparationAdapter());
    const auto complete = adapter.collect(context);
    if (!complete) {
        return tl::unexpected(complete.error());
    }
    if (!*complete) {
        return op::OpSignal::Continue;
    }
    auto published = finishPreparation(context);
    if (!published) {
        return published;
    }
    return op::OpSignal::BreakLoop;
} catch (const std::exception &error) {
    return tl::unexpected(OPK_ERROR(ErrorFlag::InvalidData, error.what()));
}

Result<void> YoloePromptCollectOp::configure(const AttributeMap &) {
    return {};
}

Result<void> YoloePromptCollectOp::bind(const size_t index, const std::vector<op::Op *> &ops) {
    preparer = index >= 2 ? ops[index - 2]->as<YoloePromptPrepareOp>() : nullptr;
    if (!preparer || !loopId || preparer->loopId != loopId) {
        return tl::unexpected(
            OPK_ERROR(ErrorFlag::InvalidOpChain, "Missing prompt encoder preparation"));
    }
    return {};
}

Result<op::OpSignal> YoloePromptCollectOp::process(op::OpChainContext &context) {
    return preparer->collect(context);
}

size_t YoloePromptPrepareOp::encoderBatchCount() const {
    return static_cast<const YoloePreparationAdapter &>(preparationAdapter()).encoderBatchCount();
}

std::shared_ptr<const PreparedPrompt>
YoloePromptPackOp::preparedFor(const std::shared_ptr<const PromptSnapshot> &snapshot,
                               const PreparationContract contract) const {
    // The packer borrows the preparer's state only for this invocation.
    const auto value = packed.lock();
    return value && value->snapshot == snapshot && value->contract == contract ? value : nullptr;
}

} // namespace opk::python
