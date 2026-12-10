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

#include "prompt_control.h"

#include <algorithm>
#include <charconv>
#include <cstring>
#include <set>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

#include "Log.h"
#include "gst/Tools.h"
#include "opk/PromptCodecs.h"
#include "prompt_targets.h"

namespace {

using json = nlohmann::json;
using Element = std::shared_ptr<GstElement>;
constexpr size_t MaxNameBytes = PromptControl::MaxNameBytes;
constexpr size_t MaxReasonBytes = 1024;

// Bound the diagnostic without losing the failure identity at the browser.
std::string boundedFailureReason(const char *const reason) {
    const size_t size = strnlen(reason, MaxReasonBytes + 1);
    const auto limit = static_cast<gssize>(std::min(size, MaxReasonBytes));
    const char *end = nullptr;
    if (g_utf8_validate(reason, limit, &end)) {
        return std::string(reason, end);
    }
    if (size > MaxReasonBytes &&
        g_utf8_get_char_validated(end, limit - (end - reason)) == static_cast<gunichar>(-2)) {
        return std::string(reason, end);
    }
    return "Invalid UTF-8 failure reason";
}

bool validName(const char *const value) {
    return value && *value && strnlen(value, MaxNameBytes + 1) <= MaxNameBytes &&
           g_utf8_validate(value, -1, nullptr);
}

std::string field(const json &message, const char *const name) {
    const auto value = message.at(name).get<std::string>();
    if (!validPromptName(value)) {
        throw std::invalid_argument(std::string("Invalid ") + name);
    }
    return value;
}

uint64_t integer(const json &message, const char *const name) {
    const std::string value = field(message, name);
    uint64_t result = 0;
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || result == 0) {
        throw std::invalid_argument(std::string("Invalid uint64 ") + name);
    }
    return result;
}

GstStructure *commandStructure(const std::string &session, const std::string &operation) {
    return gst_structure_new("opk-prompt-command-v1",
                             "command",
                             G_TYPE_STRING,
                             operation.c_str(),
                             "session-id",
                             G_TYPE_STRING,
                             session.c_str(),
                             nullptr);
}

void endSession(GstElement *const ingress, const std::string &session) {
    GstStructure *const structure = commandStructure(session, "end-session");
    GstEvent *const event = gst_event_new_custom(GST_EVENT_CUSTOM_DOWNSTREAM_OOB, structure);
    if (!gst_element_send_event(ingress, event)) {
        opk::log::warning("Unable to end prompt session {}", session);
    }
}

GBytes *submissionPayload(const PromptTarget &target,
                          const json &message,
                          const std::span<const uint8_t> binary) {
    std::span<const uint8_t> packet = binary;
    g_autofree guchar *decoded = nullptr;
    if (binary.empty()) {
        const auto &encoded = message.at("payload_b64").get_ref<const std::string &>();
        if (encoded.empty() || encoded.size() > ((opk::MaxTextPromptRequestBytes + 2) / 3) * 4 ||
            encoded.size() % 4 != 0) {
            throw std::invalid_argument("Invalid or oversized prompt packet");
        }
        gsize size = 0;
        decoded = g_base64_decode(encoded.c_str(), &size);
        g_autofree gchar *canonical = g_base64_encode(decoded, size);
        if (encoded != canonical) {
            throw std::invalid_argument("Invalid base64 prompt packet");
        }
        packet = {decoded, size};
    }
    const bool withinLimit = std::ranges::any_of(target.formats, [&](const json &entry) {
        return packet.size() <= entry.at("maxSerializedBytes").get<size_t>();
    });
    if (!withinLimit) {
        throw std::invalid_argument("Oversized prompt packet");
    }
    const auto *const codec = opk::findPromptCodec(packet);
    const bool visual = codec && codec->format == opk::VisualPromptFormat;
    if (visual != !binary.empty()) {
        throw std::invalid_argument("Visual prompts require binary VPRM transport");
    }
    if (codec) {
        const bool supported = std::ranges::any_of(target.formats, [&](const json &entry) {
            return entry.at("format") == codec->format.id;
        });
        if (!supported || packet.size() > codec->maxSerializedBytes) {
            throw std::invalid_argument("Unsupported or oversized prompt format for this target");
        }
    }
    if (decoded) {
        return g_bytes_new_take(std::exchange(decoded, nullptr), packet.size());
    }
    return g_bytes_new(packet.data(), packet.size());
}

std::optional<json> acknowledgement(const GstStructure *const structure) {
    const char *const boundary = gst_structure_get_string(structure, "boundary");
    const char *const session = gst_structure_get_string(structure, "session-id");
    const char *const command = gst_structure_get_string(structure, "command");
    const char *const reason = gst_structure_get_string(structure, "reason");
    guint64 id = 0;
    guint64 revision = 0;
    gboolean accepted = FALSE;
    if (!boundary || std::string_view(boundary) != "opkprompt" || !session || !command || !reason ||
        !validName(session) || !validName(command) ||
        strnlen(reason, MaxReasonBytes + 1) > MaxReasonBytes ||
        !g_utf8_validate(reason, -1, nullptr) ||
        !gst_structure_get_uint64(structure, "request-id", &id) ||
        !gst_structure_get_uint64(structure, "revision", &revision) ||
        !gst_structure_get_boolean(structure, "accepted", &accepted)) {
        return std::nullopt;
    }
    return json{{"session_id", session},
                {"command", command},
                {"reason", reason},
                {"request_id", std::to_string(id)},
                {"revision", std::to_string(revision)},
                {"accepted", accepted != FALSE}};
}

json fallbackAcknowledgement(const std::string &sessionId,
                             const std::string &operation,
                             const PromptTarget &target,
                             const bool accepted,
                             GBytes *const payload,
                             guint64 requestId,
                             guint64 revision) {
    if (payload) {
        // A host may drop bus replies. Only then decode the packet to recover its identity.
        gsize size = 0;
        const auto *const bytes = static_cast<const uint8_t *>(g_bytes_get_data(payload, &size));
        const std::span<const uint8_t> packet(bytes, size);
        if (const auto *const capability = opk::findPromptCodec(packet)) {
            (void)capability->codec->decode(packet,
                                            sessionId,
                                            target.inferenceInstance,
                                            target.sourceName,
                                            requestId,
                                            revision);
        }
    }
    return json{{"session_id", sessionId},
                {"command", operation},
                {"request_id", std::to_string(requestId)},
                {"revision", std::to_string(revision)},
                {"accepted", accepted},
                {"reason", "Bus acknowledgement unavailable"}};
}

} // namespace

json PromptControl::error(const json &message, const std::string &reason) {
    json result{{"type", "prompt_error"}, {"version", 1}, {"reason", reason}};
    for (const char *const name : {"command_id", "target", "session_id"}) {
        const auto value = message.find(name);
        if (value != message.end() && value->is_string()) {
            const auto &text = value->get_ref<const std::string &>();
            if (validPromptName(text)) {
                result[name] = text;
            }
        }
    }
    return result;
}

struct PromptControl::Session {
    std::string id;
    std::map<std::string, PromptTarget> touched;
    // An ingress can attach a revision to a frame before send_event returns to its caller.
    std::multimap<GstObject *, std::string> submitting;
    std::set<std::string> ended;
    std::set<std::string> cleaning;
    std::set<std::string> ending;
    bool closed = false;
    bool renewing = false;
    std::atomic<size_t> pending{0};
    std::atomic<bool> overflow{false};
};

struct PromptControl::Capture {
    PromptControl *const owner;
    GstObject *const source;
    const guint32 sequence;
    Capture *const previous = capture_;
    std::optional<json> reply;

    Capture(PromptControl *const control, GstElement *const ingress, GstEvent *const event)
        : owner(control), source(GST_OBJECT(ingress)), sequence(gst_event_get_seqnum(event)) {
        capture_ = this;
    }

    ~Capture() {
        capture_ = previous;
    }
};

thread_local PromptControl::Capture *PromptControl::capture_ = nullptr;

PromptControl::PromptControl(GstElement *const sink, Post post, Notify notify, Post cleanup)
    : post_(std::move(post)), notify_(std::move(notify)), cleanup_(std::move(cleanup)) {
    if (!cleanup_) {
        cleanup_ = [](const std::function<void()> &callback) { callback(); };
    }
    g_weak_ref_init(&sink_, G_OBJECT(sink));
}

PromptControl::~PromptControl() {
    stop();
    g_weak_ref_clear(&sink_);
}

void PromptControl::start() {
    g_autoptr(GstElement) sink = GST_ELEMENT(g_weak_ref_get(&sink_));
    g_autoptr(GstElement) pipeline = gst::Tools::topPipeline(sink);
    if (!pipeline) {
        active_.store(true);
        return;
    }
    bus_ = gst_element_get_bus(pipeline);
    if (!bus_) {
        throw std::runtime_error("Prompt control requires the pipeline bus");
    }
    active_.store(true);
    auto *const weak = new std::weak_ptr<PromptControl>(weak_from_this());
    observer_ = g_signal_connect_data(
        bus_,
        "sync-message::element",
        G_CALLBACK(PromptControl::busMessage),
        weak,
        [](gpointer data, GClosure *) { delete static_cast<std::weak_ptr<PromptControl> *>(data); },
        G_CONNECT_DEFAULT);
    gst_bus_enable_sync_message_emission(bus_);
}

void PromptControl::stop() {
    if (!active_.exchange(false)) {
        return;
    }
    std::vector<std::string> sessions;
    {
        const std::scoped_lock lock(sessionsMutex_);
        for (const auto &[id, session] : sessions_) {
            sessions.push_back(id);
        }
    }
    for (const auto &id : sessions) {
        close(id);
    }
    if (observer_) {
        g_signal_handler_disconnect(bus_, observer_);
        observer_ = 0;
        gst_bus_disable_sync_message_emission(bus_);
    }
    gst_clear_object(&bus_);
}

nlohmann::json PromptControl::open() {
    g_autofree gchar *uuid = g_uuid_string_random();
    const auto session = std::make_shared<Session>();
    session->id = uuid;
    {
        const std::scoped_lock lock(sessionsMutex_);
        sessions_.emplace(session->id, session);
    }
    return {{"type", "prompt_capabilities"},
            {"version", 1},
            {"session_id", session->id},
            {"targets", inventory().value_or(json::array())}};
}

std::optional<nlohmann::json> PromptControl::inventory() const {
    g_autoptr(GstElement) sink = GST_ELEMENT(g_weak_ref_get(&sink_));
    const auto targets = discoverPromptTargets(sink);
    if (!targets) {
        return std::nullopt;
    }
    json discovered = json::array();
    for (const auto &[name, target] : *targets) {
        discovered.push_back({{"target", name},
                              {"destination_element", target.destinationName},
                              {"inference_instance", target.inferenceInstance},
                              {"source_name", target.sourceName},
                              {"formats", target.formats},
                              {"infer_id", target.inferId},
                              {"target_binding", target.binding},
                              {"route_supported", target.routeSupported},
                              {"reason", target.reason}});
    }
    return discovered;
}

std::vector<std::string> PromptControl::staleSessions(const json &inventory) {
    std::vector<std::string> stale;
    const std::scoped_lock lock(sessionsMutex_);
    for (const auto &[id, session] : sessions_) {
        if (session->renewing) {
            continue;
        }
        for (const auto &[name, previous] : session->touched) {
            const bool present = std::ranges::any_of(inventory, [&](const json &target) {
                return target.at("target") == name &&
                       target.at("target_binding") == previous.binding;
            });
            if (!present) {
                session->renewing = true;
                stale.push_back(id);
                break;
            }
        }
    }
    return stale;
}

void PromptControl::close(const std::string &id) {
    std::shared_ptr<Session> session;
    {
        const std::scoped_lock lock(sessionsMutex_);
        const auto found = sessions_.find(id);
        if (found == sessions_.end()) {
            return;
        }
        session = std::move(found->second);
        session->closed = true;
        sessions_.erase(found);
    }
    std::map<std::string, Element> touched;
    {
        const std::scoped_lock lock(sessionsMutex_);
        for (const auto &[name, target] : session->touched) {
            if (!session->ended.contains(name) && !session->ending.contains(name) &&
                session->cleaning.insert(name).second) {
                touched.emplace(name, target.ingress);
            }
        }
    }
    if (touched.empty()) {
        return;
    }
    // This owns only ingress references, never a sink/server or adapter pointer.
    cleanup_([id, touched = std::move(touched)] {
        for (const auto &[name, target] : touched) {
            endSession(target.get(), id);
        }
    });
}

nlohmann::json PromptControl::command(const std::string &id,
                                      const json &message,
                                      const std::span<const uint8_t> binaryPayload) {
    try {
        if (!active_.load()) {
            return error(message, "Prompt control is stopped");
        }
        if (!message.at("version").is_number_integer() || message.at("version") != 1) {
            return error(message, "Unsupported prompt protocol version");
        }
        const std::string commandId = field(message, "command_id");
        const std::string targetName = field(message, "target");
        const std::string operation = field(message, "command");
        std::shared_ptr<Session> session;
        {
            const std::scoped_lock lock(sessionsMutex_);
            const auto found = sessions_.find(id);
            if (found == sessions_.end()) {
                return error(message, "Prompt session is closed");
            }
            session = found->second;
        }
        if (!binaryPayload.empty() && (operation != "submit" || message.contains("payload_b64"))) {
            return error(message, "Binary packets require submit without payload_b64");
        }
        return dispatch(session, commandId, targetName, operation, message, binaryPayload);
    } catch (const std::exception &exception) {
        return error(message, std::string("Invalid prompt command: ") + exception.what());
    }
}

std::optional<std::string> PromptControl::targetError(const Session &session,
                                                      const std::string &targetName,
                                                      const PromptTarget &target,
                                                      const std::string &operation,
                                                      const json &message) {
    const std::scoped_lock lock(sessionsMutex_);
    if (session.closed || session.renewing || !active_.load()) {
        return "Prompt session is closed";
    }
    if (session.ended.contains(targetName)) {
        return "Session has ended on this target; reconnect before submitting";
    }
    const auto previous = session.touched.find(targetName);
    const auto binding = field(message, "target_binding");
    const bool touched = previous != session.touched.end();
    const bool replaced = touched && (previous->second.ingress != target.ingress ||
                                      previous->second.binding != binding);
    // Cancel and end-session can use the owned ingress after its destination disappears.
    const bool requiresCurrentBinding = !touched || operation == "submit";
    if (replaced || (requiresCurrentBinding && binding != target.binding)) {
        return "The prompt target changed; refresh the model controls";
    }
    if (operation == "submit" && !target.routeSupported) {
        return target.reason;
    }
    return std::nullopt;
}

bool PromptControl::sendCommand(Session &session,
                                const std::string &targetName,
                                const PromptTarget &target,
                                const std::string &operation,
                                GstEvent *const event) {
    g_autoptr(GstEvent) pendingEvent = event;
    std::optional<decltype(session.submitting)::iterator> submitting;
    {
        const std::scoped_lock lock(sessionsMutex_);
        if (operation == "submit") {
            submitting =
                session.submitting.emplace(GST_OBJECT(target.destination.get()), targetName);
        } else if (operation == "end-session") {
            session.ending.insert(targetName);
        }
    }

    const bool accepted =
        gst_element_send_event(target.ingress.get(), std::exchange(pendingEvent, nullptr));

    bool cleanup = false;
    {
        const std::scoped_lock lock(sessionsMutex_);
        if (submitting) {
            session.submitting.erase(*submitting);
        }
        if (accepted && operation == "submit") {
            const bool closed = session.closed || !active_.load();
            cleanup = closed && session.cleaning.insert(targetName).second;
            if (!closed) {
                session.touched.insert_or_assign(targetName, target);
            }
        }
        if (operation == "end-session") {
            session.ending.erase(targetName);
            if (accepted) {
                session.ended.insert(targetName);
            } else if (session.closed && session.touched.contains(targetName)) {
                cleanup = session.cleaning.insert(targetName).second;
            }
        }
    }
    // A host bus callback can stop the server while this submission is accepted.
    if (cleanup) {
        endSession(target.ingress.get(), session.id);
    }
    return accepted;
}

nlohmann::json PromptControl::dispatch(const std::shared_ptr<Session> &session,
                                       const std::string &commandId,
                                       const std::string &targetName,
                                       const std::string &operation,
                                       const json &message,
                                       const std::span<const uint8_t> binaryPayload) {
    g_autoptr(GstElement) sink = GST_ELEMENT(g_weak_ref_get(&sink_));
    const auto available = discoverPromptTargets(sink);
    if (!available) {
        return error(message, "Prompt targets are changing; retry the command");
    }
    const auto found = available->find(targetName);
    if (found == available->end() || (operation == "submit" && !found->second.destination)) {
        return error(message, "Unknown or invalid prompt target");
    }
    const PromptTarget &target = found->second;
    if (const auto reason = targetError(*session, targetName, target, operation, message)) {
        return error(message, *reason);
    }

    guint64 requestId = 0;
    guint64 revision = 0;
    g_autoptr(GstStructure) structure = commandStructure(session->id, operation);
    g_autoptr(GBytes) payload = nullptr;
    if (operation == "submit") {
        payload = submissionPayload(target, message, binaryPayload);
        gst_structure_set(structure,
                          "payload",
                          G_TYPE_BYTES,
                          payload,
                          "destination-generation",
                          G_TYPE_UINT64,
                          target.generation,
                          nullptr);
    } else if (operation == "cancel") {
        requestId = integer(message, "request_id");
        revision = integer(message, "revision");
        gst_structure_set(structure,
                          "request-id",
                          G_TYPE_UINT64,
                          requestId,
                          "revision",
                          G_TYPE_UINT64,
                          revision,
                          nullptr);
    } else if (operation != "end-session") {
        return error(message, "Unknown prompt command");
    }

    GstEvent *const event =
        gst_event_new_custom(GST_EVENT_CUSTOM_DOWNSTREAM_OOB, std::exchange(structure, nullptr));
    Capture capture(this, target.ingress.get(), event);
    const bool accepted = sendCommand(*session, targetName, target, operation, event);

    const bool captured = capture.reply && capture.reply->at("accepted") == accepted;
    json reply = captured
                     ? std::move(*capture.reply)
                     : fallbackAcknowledgement(
                           session->id, operation, target, accepted, payload, requestId, revision);
    reply["type"] = "prompt_ack";
    reply["version"] = 1;
    reply["command_id"] = commandId;
    reply["target"] = targetName;
    reply["basis"] = captured ? "bus" : "event-return";
    return reply;
}

void PromptControl::busMessage(GstBus *const, GstMessage *const message, gpointer data) {
    const auto &weak = *static_cast<std::weak_ptr<PromptControl> *>(data);
    if (const auto owner = weak.lock()) {
        owner->observe(message);
    }
}

void PromptControl::observe(GstMessage *const message) {
    if (!active_.load()) {
        return;
    }
    const GstStructure *const structure = gst_message_get_structure(message);
    if (!structure) {
        return;
    }
    if (gst_structure_has_name(structure, "opk-prompt-ack-v1")) {
        Capture *const capture = capture_;
        if (capture && capture->owner == this && capture->source == GST_MESSAGE_SRC(message) &&
            capture->sequence == gst_message_get_seqnum(message) && !capture->reply) {
            capture->reply = acknowledgement(structure);
        }
        return;
    }
    if (!gst_structure_has_name(structure, "opk-prompt-failure-v1")) {
        return;
    }
    const char *const sessionId = gst_structure_get_string(structure, "session-id");
    const char *const reason = gst_structure_get_string(structure, "reason");
    const char *const boundary = gst_structure_get_string(structure, "boundary");
    guint64 requestId = 0;
    guint64 revision = 0;
    if (!sessionId || !validName(sessionId) || !reason || !boundary || !validName(boundary) ||
        std::string_view(boundary) != "opkinfer" ||
        !gst_structure_get_uint64(structure, "request-id", &requestId) ||
        !gst_structure_get_uint64(structure, "revision", &revision)) {
        return;
    }
    std::shared_ptr<Session> session;
    std::string targetName;
    {
        const std::scoped_lock lock(sessionsMutex_);
        const auto found = sessions_.find(sessionId);
        if (found == sessions_.end()) {
            return;
        }
        session = found->second;
        for (const auto &[name, target] : session->touched) {
            if (GST_OBJECT(target.destination.get()) == GST_MESSAGE_SRC(message)) {
                targetName = name;
                break;
            }
        }
        if (targetName.empty()) {
            const auto pending = session->submitting.find(GST_MESSAGE_SRC(message));
            if (pending != session->submitting.end()) {
                targetName = pending->second;
            }
        }
    }
    if (targetName.empty() || session->overflow.load()) {
        return;
    }
    const bool overflow = session->pending.fetch_add(1) >= MaxPendingNotifications;
    if (overflow && session->overflow.exchange(true)) {
        session->pending.fetch_sub(1);
        return;
    }
    const json notification{{"type", "prompt_failure"},
                            {"version", 1},
                            {"session_id", sessionId},
                            {"target", targetName},
                            {"request_id", std::to_string(requestId)},
                            {"revision", std::to_string(revision)},
                            {"reason", boundedFailureReason(reason)},
                            {"boundary", boundary}};
    const auto weak = weak_from_this();
    post_([weak, session, notification, overflow] {
        session->pending.fetch_sub(1);
        if (const auto owner = weak.lock(); owner && owner->active_.load()) {
            bool connected = false;
            {
                const std::scoped_lock lock(owner->sessionsMutex_);
                connected = owner->sessions_.contains(session->id);
            }
            if (connected) {
                owner->notify_(session->id, notification, overflow);
            }
        }
    });
}
