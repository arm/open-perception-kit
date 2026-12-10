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

#include "prompt_targets.h"

#include "gst/Tools.h"
#include "opk/PromptInputs.h"

#include <algorithm>
#include <set>
#include <vector>

namespace {
using json = nlohmann::json;
using Element = std::shared_ptr<GstElement>;
constexpr size_t MaxRouteElements = 16;

Element own(GstElement *const element) {
    return Element(element, [](GstElement *const value) {
        if (value) {
            gst_object_unref(value);
        }
    });
}

std::string elementName(GstElement *const element) {
    g_autofree gchar *name = gst_element_get_name(element);
    return name ? name : "";
}

std::string factoryName(GstElement *const element) {
    GstElementFactory *const factory = gst_element_get_factory(element);
    return factory ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)) : "";
}

std::string property(GstElement *const element, const char *const name) {
    gchar *value = nullptr;
    g_object_get(element, name, &value, nullptr);
    const std::string result = value ? value : "";
    g_free(value);
    return result;
}

std::optional<std::vector<Element>> elements(GstElement *const pipeline) {
    std::vector<Element> result;
    GstIterator *const iterator = gst_bin_iterate_recurse(GST_BIN(pipeline));
    GValue value = G_VALUE_INIT;
    bool complete = false;
    bool done = false;
    size_t retries = 0;
    while (!done) {
        switch (gst_iterator_next(iterator, &value)) {
        case GST_ITERATOR_OK:
            result.push_back(own(GST_ELEMENT(g_value_dup_object(&value))));
            g_value_reset(&value);
            break;
        case GST_ITERATOR_RESYNC:
            result.clear();
            if (++retries > 3) {
                done = true;
            } else {
                gst_iterator_resync(iterator);
            }
            break;
        case GST_ITERATOR_ERROR:
            result.clear();
            done = true;
            break;
        case GST_ITERATOR_DONE:
            complete = true;
            done = true;
            break;
        }
    }
    g_value_unset(&value);
    gst_iterator_free(iterator);
    // Only a complete scan can establish that a previously bound target is gone.
    if (!complete) {
        return std::nullopt;
    }
    return result;
}

// Return exactly one src pad. Multiple outputs cannot establish display identity.
GstPad *singleSource(GstElement *const element) {
    GstIterator *const iterator = gst_element_iterate_src_pads(element);
    GValue value = G_VALUE_INIT;
    GstPad *result = nullptr;
    const GstIteratorResult first = gst_iterator_next(iterator, &value);
    if (first == GST_ITERATOR_OK) {
        result = GST_PAD(g_value_dup_object(&value));
        g_value_reset(&value);
        if (gst_iterator_next(iterator, &value) != GST_ITERATOR_DONE) {
            gst_clear_object(&result);
        }
    }
    g_value_unset(&value);
    gst_iterator_free(iterator);
    return result;
}

Element nextElement(GstElement *const element, GstElement *const destination) {
    g_autoptr(GstPad) source = singleSource(element);
    if (!source) {
        return {};
    }
    GstPad *pad = gst_pad_get_peer(source);
    // Ghost/proxy pads may cross a nested bin boundary without changing pixels.
    for (size_t depth = 0; pad && depth < MaxRouteElements; ++depth) {
        if (GST_IS_GHOST_PAD(pad)) {
            GstElement *parent = gst_pad_get_parent_element(pad);
            if (parent == destination) {
                g_autofree gchar *name = gst_pad_get_name(pad);
                const bool videoInput = std::string_view(name) == "sink";
                gst_object_unref(pad);
                if (videoInput) {
                    return own(parent);
                }
                gst_object_unref(parent);
                return {};
            }
            gst_clear_object(&parent);
            GstPad *const target = gst_ghost_pad_get_target(GST_GHOST_PAD(pad));
            gst_object_unref(pad);
            pad = target;
            continue;
        }
        GstElement *const parent = gst_pad_get_parent_element(pad);
        if (parent) {
            gst_object_unref(pad);
            return own(parent);
        }
        GstPad *const internal = GST_IS_PROXY_PAD(pad)
                                     ? GST_PAD(gst_proxy_pad_get_internal(GST_PROXY_PAD(pad)))
                                     : nullptr;
        gst_object_unref(pad);
        pad = internal ? gst_pad_get_peer(internal) : nullptr;
        if (internal) {
            gst_object_unref(internal);
        }
    }
    gst_clear_object(&pad);
    return {};
}

bool displayRoute(GstElement *const start, GstElement *const destination) {
    Element current = own(GST_ELEMENT(gst_object_ref(start)));
    std::set<GstElement *> visited;
    for (size_t depth = 0; depth <= MaxRouteElements; ++depth) {
        if (!visited.insert(current.get()).second) {
            return false;
        }
        Element next = nextElement(current.get(), destination);
        if (!next) {
            return false;
        }
        if (next.get() == destination) {
            return true;
        }
        const std::string factory = factoryName(next.get());
        if (factory != "identity" && factory != "queue" && factory != "opkcomm" &&
            factory != "opkprompt" && factory != "opkinfer") {
            return false;
        }
        current = std::move(next);
    }
    return false;
}

json intersectFormats(const json &ingress, const json &consumer) {
    auto formats = json::array();
    if (!ingress.is_array() || !consumer.is_array()) {
        return formats;
    }
    // Multiple stages accepting one format must all be able to use what the editor sends.
    for (auto format : ingress) {
        bool supported = false;
        for (const auto &entry : consumer) {
            if (format.at("format") != entry.at("format") ||
                format.at("major") != entry.at("major") ||
                format.at("minor") != entry.at("minor")) {
                continue;
            }
            supported = true;
            for (const char *const key : {"maxGroups",
                                          "maxReferences",
                                          "maxReferenceDimension",
                                          "maxReferenceBytes",
                                          "maxDescriptionBytes",
                                          "maxTokens"}) {
                const size_t limit = entry.value(key, size_t{0});
                const size_t existing = format.value(key, size_t{0});
                if (limit && (!existing || limit < existing)) {
                    format[key] = limit;
                }
            }
        }
        if (supported) {
            formats.push_back(std::move(format));
        }
    }
    return formats;
}

// GObject owns this opaque identifier for the lifetime of this element. A graph edit may
// recreate another element with the same name before a browser command reaches the worker.
const char *elementIdentity(GstElement *const element) {
    static const GQuark key = g_quark_from_static_string("opk-debugui-prompt-binding");
    if (const auto *const id =
            static_cast<const char *>(g_object_get_qdata(G_OBJECT(element), key))) {
        return id;
    }
    gchar *const id = g_uuid_string_random();
    if (g_object_replace_qdata(G_OBJECT(element), key, nullptr, id, g_free, nullptr)) {
        return id;
    }
    g_free(id);
    return static_cast<const char *>(g_object_get_qdata(G_OBJECT(element), key));
}

std::string bindingIdentity(const PromptTarget &target) {
    const auto ingress = elementIdentity(target.ingress.get());
    const auto destination = elementIdentity(target.destination.get());
    const json identity = {ingress,
                           destination,
                           target.generation,
                           target.inferenceInstance,
                           target.sourceName,
                           target.inferId};
    const auto encoded = identity.dump();
    g_autofree gchar *digest =
        g_compute_checksum_for_string(G_CHECKSUM_SHA256, encoded.c_str(), encoded.size());
    return digest;
}

void resolveTarget(PromptTarget &target,
                   const std::map<std::string, std::vector<Element>> &byName,
                   GstElement *const sink) {
    const auto found = byName.find(target.destinationName);
    if (found == byName.end() || found->second.size() != 1 ||
        factoryName(found->second.front().get()) != "opkinfer") {
        target.reason = "Missing or ambiguous inference destination";
        return;
    }
    target.destination = found->second.front();
    target.inferId = property(target.destination.get(), "infer-id");
    g_object_get(target.destination.get(), "prompt-generation", &target.generation, nullptr);
    target.binding = bindingIdentity(target);
    gboolean linked = FALSE;
    g_object_get(target.ingress.get(), "destination-linked", &linked, nullptr);
    if (!linked || !displayRoute(target.destination.get(), sink)) {
        target.reason = "Display route is not a verified full-frame linear path";
        return;
    }
    g_autofree gchar *consumer = nullptr;
    g_signal_emit_by_name(target.destination.get(),
                          "prompt-capabilities",
                          target.inferenceInstance.c_str(),
                          target.sourceName.c_str(),
                          &consumer);
    const auto ingress = property(target.ingress.get(), "capabilities");
    if (consumer) {
        const auto ingressFormats = json::parse(ingress, nullptr, false);
        const auto consumerFormats = json::parse(consumer, nullptr, false);
        target.formats = intersectFormats(ingressFormats, consumerFormats);
    }
    target.routeSupported = !target.formats.empty();
    if (!target.routeSupported) {
        target.reason = "No enabled prompt format is accepted by the current inference chain";
    }
}
} // namespace

bool validPromptName(const std::string_view value) {
    return !value.empty() && value.size() <= opk::PromptController::MaxNameBytes &&
           value.find('\0') == value.npos && g_utf8_validate(value.data(), value.size(), nullptr);
}

std::optional<std::map<std::string, PromptTarget>> discoverPromptTargets(GstElement *const sink) {
    std::map<std::string, PromptTarget> result;
    g_autoptr(GstElement) pipeline = gst::Tools::topPipeline(sink);
    if (!pipeline) {
        return std::nullopt;
    }
    const auto all = elements(pipeline);
    if (!all) {
        return std::nullopt;
    }
    std::map<std::string, std::vector<Element>> byName;
    for (const auto &element : *all) {
        byName[elementName(element.get())].push_back(element);
    }
    std::map<std::string, size_t> destinationCounts;
    for (const auto &element : *all) {
        if (factoryName(element.get()) != "opkprompt") {
            continue;
        }
        const auto name = elementName(element.get());
        PromptTarget target;
        target.ingress = element;
        target.destinationName = property(element.get(), "destination-element");
        target.inferenceInstance = property(element.get(), "inference-instance");
        target.sourceName = property(element.get(), "source-name");
        if (!validPromptName(name) || !validPromptName(target.destinationName) ||
            !validPromptName(target.inferenceInstance) || !validPromptName(target.sourceName)) {
            continue;
        }
        ++destinationCounts[target.destinationName];
        if (byName.at(name).size() == 1) {
            result.emplace(name, std::move(target));
        }
    }
    for (auto &[name, target] : result) {
        if (destinationCounts.at(target.destinationName) == 1) {
            resolveTarget(target, byName, sink);
        } else {
            target.reason = "Multiple prompt ingress elements address this model";
        }
    }
    return result;
}
