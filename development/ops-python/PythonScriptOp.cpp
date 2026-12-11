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

#include "PythonScriptOp.h"

#include <algorithm>
#include <atomic>
#include <fstream>
#include <iterator>
#include <utility>

#include <fmt/format.h>

#include "PythonBridgeError.h"
#include "PythonRuntime.h"
#include "TensorBridge.h"
#include "op/OpChainDescriptor.h"
#include "perf/PerformanceMetrics.h"
#include "python_bridge/open_perception_kit_python_bridge.h"

#ifndef OPK_DEVELOPMENT_PYTHON_PATH
#define OPK_DEVELOPMENT_PYTHON_PATH ""
#endif

namespace opk::python {
namespace {

std::atomic_uint64_t nextModuleId = 0;

std::string readScript(const std::filesystem::path &path) {
    std::ifstream input(path, std::ios::binary);
    if (!input)
        throw PythonBridgeError("Failed to open Python script: " + path.string());
    return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

void appendUniquePath(std::vector<std::filesystem::path> &paths,
                      const std::filesystem::path &path) {
    if (path.empty() || !std::filesystem::is_directory(path))
        return;
    if (std::ranges::find(paths, path) == paths.end())
        paths.push_back(path);
}

void removeModule(const std::string &moduleName) noexcept {
    if (!moduleName.empty() &&
        PyDict_DelItemString(PyImport_GetModuleDict(), moduleName.c_str()) < 0) {
        PyErr_Clear();
    }
}

PyObjectPtr makePythonProducerInfo(const std::string &instanceId,
                                   const std::string &component,
                                   const std::string &implementation) {
    PyObjectPtr producerModule(
        PyImport_ImportModule("open_perception_kit.fb.open_perception_kit.metadata.ProducerInfo"));
    PyObjectPtr producerType(
        producerModule ? PyObject_GetAttrString(producerModule.get(), "ProducerInfoT") : nullptr);
    if (!producerType || !PyCallable_Check(producerType.get()))
        return PyObjectPtr();
    return PyObjectPtr(PyObject_CallFunction(
        producerType.get(), "sss", instanceId.c_str(), component.c_str(), implementation.c_str()));
}

opk::Result<void> validateProcessSignature(PyObject *processFunction,
                                           const std::filesystem::path &scriptPath) {
    PyObjectPtr inspectModule(PyImport_ImportModule("inspect"));
    PyObjectPtr signatureFunction(
        inspectModule ? PyObject_GetAttrString(inspectModule.get(), "signature") : nullptr);
    if (!signatureFunction || !PyCallable_Check(signatureFunction.get())) {
        return tl::unexpected(
            OPK_ERROR(opk::ErrorFlag::SystemFailure,
                      "Failed to initialize Python signature validation:\n" + formatPythonError()));
    }

    PyObjectPtr signature(
        PyObject_CallFunctionObjArgs(signatureFunction.get(), processFunction, nullptr));
    if (!signature) {
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData,
                                        fmt::format("Cannot inspect {} process signature:\n{}",
                                                    scriptPath.string(),
                                                    formatPythonError())));
    }

    PyObjectPtr bindFunction(PyObject_GetAttrString(signature.get(), "bind"));
    if (PyObjectPtr boundArguments(bindFunction
                                       ? PyObject_CallFunctionObjArgs(
                                             bindFunction.get(), Py_None, Py_None, Py_None, nullptr)
                                       : nullptr);
        !boundArguments) {
        return tl::unexpected(
            OPK_ERROR(opk::ErrorFlag::InvalidData,
                      fmt::format("{} process must accept three positional arguments "
                                  "(env, tensors, context):\n{}",
                                  scriptPath.string(),
                                  formatPythonError())));
    }

    return {};
}

} // namespace

class LoadedScript {
  public:
    static opk::Result<std::unique_ptr<LoadedScript>>
    load(const std::filesystem::path &scriptPath,
         const std::vector<std::filesystem::path> &pythonPaths,
         std::string moduleName) {
        try {
            const std::string source = readScript(scriptPath);
            const auto absolutePath = std::filesystem::absolute(scriptPath);
            GILGuard gil;
            PythonPathTemplate pathTemplate(pythonPaths);
            PythonPathGuard pathGuard(pathTemplate);

            if (PyObjectPtr runtimeModule(PyImport_ImportModule("opk_python_ops"));
                !runtimeModule) {
                return tl::unexpected(OPK_ERROR(opk::ErrorFlag::SystemFailure,
                                                "Failed to initialize Python operation support:\n" +
                                                    formatPythonError()));
            }

            PyObjectPtr scriptModule(PyModule_New(moduleName.c_str()));
            if (!scriptModule)
                return tl::unexpected(
                    OPK_ERROR(opk::ErrorFlag::SystemFailure, formatPythonError()));

            PyObject *globals = PyModule_GetDict(scriptModule.get());
            PyObjectPtr fileName(PyUnicode_FromString(absolutePath.string().c_str()));
            if (PyObjectPtr packageName(PyUnicode_FromString(""));
                globals == nullptr || !fileName || !packageName ||
                PyDict_SetItemString(globals, "__builtins__", PyEval_GetBuiltins()) < 0 ||
                PyDict_SetItemString(globals, "__file__", fileName.get()) < 0 ||
                PyDict_SetItemString(globals, "__package__", packageName.get()) < 0 ||
                PyDict_SetItemString(
                    PyImport_GetModuleDict(), moduleName.c_str(), scriptModule.get()) < 0) {
                return tl::unexpected(
                    OPK_ERROR(opk::ErrorFlag::SystemFailure, formatPythonError()));
            }

            PyObjectPtr code(
                Py_CompileString(source.c_str(), absolutePath.string().c_str(), Py_file_input));
            if (!code) {
                removeModule(moduleName);
                return tl::unexpected(OPK_ERROR(opk::ErrorFlag::ParseError,
                                                fmt::format("Failed to compile {}:\n{}",
                                                            scriptPath.string(),
                                                            formatPythonError())));
            }

            if (PyObjectPtr evaluation(PyEval_EvalCode(code.get(), globals, globals));
                !evaluation) {
                removeModule(moduleName);
                return tl::unexpected(OPK_ERROR(opk::ErrorFlag::ParseError,
                                                fmt::format("Failed to load {}:\n{}",
                                                            scriptPath.string(),
                                                            formatPythonError())));
            }

            PyObjectPtr processFunction(PyObject_GetAttrString(scriptModule.get(), "process"));
            if (!processFunction || !PyCallable_Check(processFunction.get())) {
                PyErr_Clear();
                removeModule(moduleName);
                return tl::unexpected(
                    OPK_ERROR(opk::ErrorFlag::InvalidData,
                              fmt::format("{} must define callable process(env, tensors, context)",
                                          scriptPath.string())));
            }

            if (const auto signatureResult =
                    validateProcessSignature(processFunction.get(), scriptPath);
                !signatureResult) {
                removeModule(moduleName);
                return tl::unexpected(signatureResult.error());
            }

            return std::make_unique<LoadedScript>(std::move(moduleName),
                                                  std::move(scriptModule),
                                                  std::move(processFunction),
                                                  std::move(pathTemplate));
        } catch (const std::exception &error) {
            return tl::unexpected(OPK_ERROR(opk::ErrorFlag::SystemFailure, error.what()));
        }
    }

    LoadedScript(const LoadedScript &) = delete;
    LoadedScript &operator=(const LoadedScript &) = delete;

    LoadedScript(std::string moduleName,
                 PyObjectPtr moduleObject,
                 PyObjectPtr callable,
                 PythonPathTemplate pathTemplate)
        : moduleName(std::move(moduleName)), moduleObject(std::move(moduleObject)),
          callable(std::move(callable)), pathTemplate(std::move(pathTemplate)) {}

    ~LoadedScript() {
        reset();
    }

    [[nodiscard]] PyObject *processFunction() const noexcept {
        return callable.get();
    }

    [[nodiscard]] const PythonPathTemplate &pythonPathTemplate() const noexcept {
        return pathTemplate;
    }

  private:
    void reset() noexcept {
        if (!moduleObject && !callable)
            return;
        if (!Py_IsInitialized()) {
            static_cast<void>(moduleObject.release());
            static_cast<void>(callable.release());
            pathTemplate.release();
            return;
        }

        GILGuard gil;
        removeModule(moduleName);
        callable = PyObjectPtr();
        moduleObject = PyObjectPtr();
        pathTemplate = PythonPathTemplate();
    }

    std::string moduleName;
    PyObjectPtr moduleObject;
    PyObjectPtr callable;
    PythonPathTemplate pathTemplate;
};

PythonScriptOp::PythonScriptOp() = default;
PythonScriptOp::~PythonScriptOp() = default;

opk::Result<void> PythonScriptOp::configure(const opk::AttributeMap &attributes) {
    try {
        for (const auto &[key, value] : attributes.raw())
            if (key != "script" && key != "pythonPaths" && key != "providedOutputs" &&
                key != "requiredInputs")
                throw opk::AttributeError("Unknown PythonScript attribute: " + key);
        std::vector<opk::OutputCapability> provided;
        if (attributes.contains("providedOutputs")) {
            for (const auto &entry : attributes.getArray("providedOutputs")) {
                if (!entry.isObject())
                    throw opk::AttributeError("Output declarations must be objects");
                const auto &fields = *entry.asMapPtr();
                opk::OutputCapability output{fields.getString("payloadType")};
                if (fields.raw().size() != 1 || !opk::isKnownPayloadType(output.payloadType))
                    throw opk::AttributeError(
                        "Output declaration must name a generated SDK payload type");
                if (std::ranges::find(provided, output) == provided.end())
                    provided.push_back(std::move(output));
            }
        }
        std::vector<opk::InputReference> required;
        if (attributes.contains("requiredInputs")) {
            for (const auto &entry : attributes.getArray("requiredInputs")) {
                if (!entry.isObject())
                    throw opk::AttributeError("Input declarations must be objects");
                const auto &fields = *entry.asMapPtr();
                for (const auto &[key, value] : fields.raw())
                    if (key != "inputId" && key != "payloadType" && key != "producerId" &&
                        key != "sourceOp")
                        throw opk::AttributeError("Unknown input declaration field: " + key);
                opk::InputReference input{fields.getString("inputId"),
                                          fields.getString("payloadType"),
                                          fields.getStringOrDefault("producerId", ""),
                                          fields.getStringOrDefault("sourceOp", "")};
                if (input.inputId.empty() || !opk::isKnownPayloadType(input.payloadType) ||
                    (fields.contains("sourceOp") &&
                     (input.sourceOp.empty() || fields.contains("producerId"))) ||
                    std::ranges::any_of(required, [&](const auto &other) {
                        return other.inputId == input.inputId;
                    }))
                    throw opk::AttributeError("Invalid or duplicate Python input declaration");
                required.push_back(std::move(input));
            }
        }
        const std::filesystem::path candidateScriptPath = attributes.getString("script");
        if (!std::filesystem::is_regular_file(candidateScriptPath)) {
            return tl::unexpected(OPK_ERROR(
                opk::ErrorFlag::FileNotFound,
                fmt::format("Python script does not exist: {}", candidateScriptPath.string())));
        }

        std::vector<std::filesystem::path> candidatePythonPaths;
        appendUniquePath(candidatePythonPaths, installedPythonRuntimePath());
        appendUniquePath(candidatePythonPaths,
                         std::filesystem::absolute(candidateScriptPath).parent_path());
        if (attributes.contains("pythonPaths")) {
            for (const auto &value : attributes.getArray("pythonPaths")) {
                const std::filesystem::path path(value.asString());
                if (!std::filesystem::is_directory(path)) {
                    return tl::unexpected(OPK_ERROR(
                        opk::ErrorFlag::FileNotFound,
                        fmt::format("Python import path does not exist: {}", path.string())));
                }
                appendUniquePath(candidatePythonPaths, path);
            }
        }
        appendUniquePath(candidatePythonPaths, packagedPythonPath());
        appendUniquePath(candidatePythonPaths, OPK_DEVELOPMENT_PYTHON_PATH);
        if (instanceId.empty())
            instanceId = opk::op::makeDefaultInstanceId("opk-python-ops/PythonScript", 0);

        ensureRuntime(candidatePythonPaths);
        auto candidateScript =
            LoadedScript::load(candidateScriptPath,
                               candidatePythonPaths,
                               fmt::format("_opk_python_script_{}", nextModuleId.fetch_add(1)));
        if (!candidateScript)
            return tl::unexpected(candidateScript.error());

        scriptPath = candidateScriptPath;
        loadedScript = std::move(*candidateScript);
        model = nullptr;
        providedOutputs = provided;
        requiredInputs = required;
    } catch (const opk::AttributeError &error) {
        return tl::unexpected(
            OPK_ERROR(opk::ErrorFlag::InvalidOpChain,
                      fmt::format("Invalid PythonScript attributes: {}", error.what())));
    } catch (const std::exception &error) {
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::SystemFailure, error.what()));
    }

    return {};
}

opk::Result<void> PythonScriptOp::bind(size_t index, const std::vector<opk::op::Op *> &ops) {
    model = nullptr;
    for (size_t upstream = index; upstream > 0; --upstream) {
        const auto *inference = ops[upstream - 1]->as<opk::op::OpInterfaceInference>();
        if (inference != nullptr) {
            model = &inference->getModel();
            break;
        }
    }
    return {};
}

opk::Result<opk::op::OpSignal> PythonScriptOp::process(opk::op::OpChainContext &context) {
    const auto metricName =
        fmt::format("python/Script/{}/{}", context.inferenceInfo.modelName, instanceId);
    OPK_PERF_SCOPE(metricName);

    if (!loadedScript) {
        return tl::unexpected(
            OPK_ERROR(opk::ErrorFlag::SystemFailure, "Python script Op is not configured"));
    }
    if (context.frameResults == nullptr) {
        return tl::unexpected(
            OPK_ERROR(opk::ErrorFlag::InvalidData, "Python script Op requires FrameResults"));
    }

    try {
        GILGuard gil;
        PythonPathGuard pathGuard(loadedScript->pythonPathTemplate());
        open_perception_kit::python_bridge::scoped_envelope envelope(*context.frameResults);
        const auto producer = producerInfo(context.inferenceInfo.inferElementId,
                                           scriptPath.filename().string(),
                                           "opk-python-ops/PythonScript");
        PyObjectPtr pythonProducerInfo(makePythonProducerInfo(
            producer.instance_id, producer.component, producer.implementation));
        PyObjectPtr inputProducers(PyDict_New());
        if (!inputProducers)
            throw PythonBridgeError("Could not create input connections: " + formatPythonError());
        for (const auto &input : requiredInputs) {
            const auto source = context.inputProducerId(instanceId, input);
            PyObjectPtr key(PyUnicode_FromStringAndSize(
                input.inputId.data(), static_cast<Py_ssize_t>(input.inputId.size())));
            PyObjectPtr value(
                PyUnicode_FromStringAndSize(source.data(), static_cast<Py_ssize_t>(source.size())));
            if (!key || !value || PyDict_SetItem(inputProducers.get(), key.get(), value.get()) < 0)
                throw PythonBridgeError("Could not expose input connection: " +
                                        formatPythonError());
        }
        PyObjectPtr scriptContext(pythonProducerInfo ? wrapContext(pythonProducerInfo.get(),
                                                                   inputProducers.get(),
                                                                   context.inferenceInfo.image,
                                                                   context.inputsInvalidated)
                                                     : nullptr);
        if (!scriptContext) {
            return tl::unexpected(
                OPK_ERROR(opk::ErrorFlag::SystemFailure,
                          "Failed to expose Python operation context:\n" + formatPythonError()));
        }
        PyObjectPtr tensors(wrapTensors(context, model));
        if (!tensors) {
            return tl::unexpected(
                OPK_ERROR(opk::ErrorFlag::TensorError,
                          "Failed to expose inference tensors:\n" + formatPythonError()));
        }

        PyObjectPtr result(PyObject_CallFunctionObjArgs(loadedScript->processFunction(),
                                                        envelope.py_object(),
                                                        tensors.get(),
                                                        scriptContext.get(),
                                                        nullptr));
        if (!result) {
            return tl::unexpected(OPK_ERROR(opk::ErrorFlag::GenericError,
                                            fmt::format("Python script failed: {}\n{}",
                                                        scriptPath.string(),
                                                        formatPythonError())));
        }
        if (result.get() != Py_None) {
            return tl::unexpected(
                OPK_ERROR(opk::ErrorFlag::InvalidData,
                          fmt::format("{} process(env, tensors, context) must return None",
                                      scriptPath.string())));
        }
    } catch (const std::exception &error) {
        return tl::unexpected(OPK_ERROR(opk::ErrorFlag::SystemFailure, error.what()));
    }

    return opk::op::OpSignal::Continue;
}

} // namespace opk::python
