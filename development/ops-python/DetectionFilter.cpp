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

#include "opk/DetectionFilter.h"
#include "PythonRuntime.h"
#include "python_bridge/open_perception_kit_python_bridge.h"

namespace {
using namespace opk::python;

class PythonFilter {
  public:
    PythonFilter(PyObjectPtr callable, PythonPathTemplate paths)
        : m_callable(std::move(callable)), m_paths(std::move(paths)) {}
    ~PythonFilter() {
        if (!Py_IsInitialized()) {
            static_cast<void>(m_callable.release());
            m_paths.release();
            return;
        }
        GILGuard gil;
        m_callable = PyObjectPtr();
        m_paths = PythonPathTemplate();
    }

    opk::Result<std::vector<bool>>
    filter(open_perception_kit::FrameResults &results,
           const std::vector<opk::DetectionInfo> &detectionsInFilteringScope) const {
        try {
            GILGuard gil;
            PythonPathGuard paths(m_paths);
            open_perception_kit::python_bridge::scoped_envelope envelope(results);
            PyObjectPtr addresses(
                PyList_New(static_cast<Py_ssize_t>(detectionsInFilteringScope.size())));
            if (!addresses)
                throw std::runtime_error(formatPythonError());
            for (size_t i = 0; i < detectionsInFilteringScope.size(); ++i) {
                const auto &[source, id] = detectionsInFilteringScope[i];
                PyObject *address =
                    Py_BuildValue("(sK)", source.c_str(), static_cast<unsigned long long>(id));
                if (!address)
                    throw std::runtime_error(formatPythonError());
                PyList_SET_ITEM(addresses.get(), static_cast<Py_ssize_t>(i), address);
            }
            PyObjectPtr mask(PyObject_CallFunctionObjArgs(
                m_callable.get(), envelope.py_object(), addresses.get(), nullptr));
            if (!mask)
                throw std::runtime_error(formatPythonError());
            if (!PyBytes_Check(mask.get()) || static_cast<size_t>(PyBytes_GET_SIZE(mask.get())) !=
                                                  detectionsInFilteringScope.size())
                throw std::runtime_error("Filter returned an invalid selection mask");
            const char *data = PyBytes_AS_STRING(mask.get());
            return std::vector<bool>(data, data + detectionsInFilteringScope.size());
        } catch (const std::exception &error) {
            return tl::unexpected(OPK_ERROR(opk::ErrorFlag::InvalidData, error.what()));
        }
    }

  private:
    PyObjectPtr m_callable;
    PythonPathTemplate m_paths;
};

std::vector<std::filesystem::path> filterImportPaths(const std::string &filterScript) {
    std::vector<std::filesystem::path> paths;
    for (const auto &path : {packagedPythonPath(),
                             std::filesystem::path(OPK_FILTER_PYTHON_PATH),
                             std::filesystem::path(OPK_DEVELOPMENT_PYTHON_PATH),
                             installedPythonRuntimePath(),
                             std::filesystem::absolute(filterScript).parent_path()}) {
        if (!path.empty() && std::filesystem::is_directory(path)) {
            paths.push_back(path);
        }
    }
    return paths;
}

PyObjectPtr importFilterModule() {
    PyObjectPtr module(PyImport_ImportModule("opk_detection_filter"));
    if (!module) {
        throw std::runtime_error(formatPythonError());
    }
    return module;
}
} // namespace

extern "C" bool opk_describe_filter_parameters(const std::string &filterScript,
                                               std::string &description,
                                               std::string &error) {
    try {
        const auto paths = filterImportPaths(filterScript);
        ensureRuntime(paths);
        const GILGuard gil;
        const PythonPathTemplate pathTemplate(paths);
        const PythonPathGuard guard(pathTemplate);
        const auto module = importFilterModule();
        opk::python::PyObjectPtr result(
            PyObject_CallMethod(module.get(), "describe_filter_parameters", "s", filterScript.c_str()));
        const auto *encoded = result ? PyUnicode_AsUTF8(result.get()) : nullptr;
        if (!encoded)
            throw std::runtime_error(opk::python::formatPythonError());
        description = encoded;
        return true;
    } catch (const std::exception &exception) {
        error = exception.what();
        return false;
    }
}

extern "C" bool opk_load_detection_filter(const std::string &filterScript,
                                          const std::string &parameters,
                                          opk::DetectionFilterFunction &filter,
                                          std::string &error) {
    try {
        const auto paths = filterImportPaths(filterScript);
        ensureRuntime(paths);
        const GILGuard gil;
        PythonPathTemplate pathTemplate(paths);
        const PythonPathGuard guard(pathTemplate);
        const auto module = importFilterModule();
        opk::python::PyObjectPtr callable(PyObject_CallMethod(
            module.get(), "load_filter", "ss", filterScript.c_str(), parameters.c_str()));
        if (!callable)
            throw std::runtime_error(opk::python::formatPythonError());
        auto pythonFilter = std::make_shared<PythonFilter>(std::move(callable), std::move(pathTemplate));
        filter = [pythonFilter](auto &results, const auto &detectionsInFilteringScope) {
            return pythonFilter->filter(results, detectionsInFilteringScope);
        };
        return true;
    } catch (const std::exception &exception) {
        error = exception.what();
        return false;
    }
}
