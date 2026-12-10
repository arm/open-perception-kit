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

#include "glib.h"
#include "gst/gstelement.h"
#include <chrono>
#include <cmath>
#include <cstring>
#include <functional>
#include <nlohmann/json_fwd.hpp>
#include <stdexcept>

#include <mutex>
#include <optional>
#include <ranges>
#include <unordered_map>
#include <utility>
#include <vector>

// WebRTC in GST is unstable: this macro disables the warning
#define GST_USE_UNSTABLE_API

#include "Log.h"
#include "ctrl_ws.h"
#include "detection_filter_editor.h"
#include "gst/PipelineControl.h"
#include "gst/Tools.h"
#include "model_manager.h"
#include "opksink.h"
#include "prompt_control.h"
#include "utils.h"

using namespace nlohmann;

struct CtrlPromptState {
    std::weak_ptr<ws_server> server;
    std::weak_ptr<PromptControl> control;
    std::map<BrowserSessionId, std::string, std::owner_less<BrowserSessionId>> sessions;
    std::set<std::string> pending;
    bool accepting = true;
};

static void send_prompt(const std::shared_ptr<CtrlPromptState> &state,
                        const std::string &session,
                        const json &message,
                        const bool overflow) {
    const auto server = state->server.lock();
    if (!server || !state->accepting) {
        return;
    }
    for (const auto &[hdl, id] : state->sessions) {
        if (id != session) {
            continue;
        }
        websocketpp::lib::error_code ec;
        const auto connection = server->get_con_from_hdl(hdl, ec);
        if (ec || connection->get_state() != websocketpp::session::state::open) {
            return;
        }
        if (overflow || connection->get_buffered_amount() > PromptControl::MaxSocketBacklogBytes) {
            if (const auto control = state->control.lock()) {
                control->close(session);
            }
            server->close(hdl,
                          websocketpp::close::status::policy_violation,
                          "Prompt notification backlog exceeded",
                          ec);
            return;
        }
        const std::string payload = message.dump();
        server->send(hdl, payload, websocketpp::frame::opcode::text, ec);
        return;
    }
}

static void renew_prompt_sessions(const std::shared_ptr<ws_server> &server,
                                  const std::shared_ptr<CtrlPromptState> &promptState,
                                  std::vector<std::string> stale) {
    if (stale.empty()) {
        return;
    }
    const std::weak_ptr<CtrlPromptState> weakState = promptState;
    server->get_io_service().post([weakState, stale = std::move(stale)] {
        const auto state = weakState.lock();
        if (!state || !state->accepting) {
            return;
        }
        const auto control = state->control.lock();
        if (!control) {
            return;
        }
        for (auto &[hdl, sessionId] : state->sessions) {
            if (std::ranges::find(stale, sessionId) == stale.end()) {
                continue;
            }
            // Native end-session retires the UUID on its ingress. Keep the model edit
            // socket open and give this connection a fresh prompt session after cleanup.
            control->close(sessionId);
            state->pending.erase(sessionId);
            const auto caps = control->open();
            sessionId = caps.at("session_id").get<std::string>();
            send_prompt(state, sessionId, caps, false);
        }
    });
}

static void run_prompt_work(gpointer data, gpointer) {
    const std::unique_ptr<std::function<void()>> work(static_cast<std::function<void()> *>(data));
    (*work)();
}

static void queue_prompt(const std::shared_ptr<GThreadPool> &queue, std::function<void()> work) {
    g_thread_pool_push(queue.get(), new std::function<void()>(std::move(work)), nullptr);
}

namespace {
using json = nlohmann::json;

constexpr auto kConfigurationId = "configurationId";
constexpr auto kPosition = "position";
constexpr auto kProducerId = "producerId";
constexpr auto kName = "name";
constexpr auto kModelAdaptiveInference = "model_adaptive_inference";
constexpr auto kModelAdaptiveInferenceResult = "model_adaptive_inference_result";

template <typename Entry> json serializeInterfaceEntries(const std::vector<Entry> &outputs) {
    auto result = json::array();
    for (const auto &output : outputs) {
        json entry{{"payloadType", output.payloadType}, {kProducerId, output.producerId}};
        if constexpr (requires { output.consumerId; }) {
            entry["consumerId"] = output.consumerId;
            entry["inputId"] = output.inputId;
        }
        result.push_back(std::move(entry));
    }
    return result;
}

json serializeMetadata(const OpChainMetadata &metadata) {
    json result{{kName, metadata.m_name}};
    if (!metadata.m_displayName.empty()) {
        result["displayName"] = metadata.m_displayName;
    }
    if (!metadata.m_task.empty()) {
        result["task"] = metadata.m_task;
    }
    if (!metadata.m_runtime.empty()) {
        result["runtime"] = metadata.m_runtime;
    }
    return result;
}

json serializeModel(const Model &model,
                    const std::string &groupId,
                    const bool connected,
                    const bool adaptiveEligible) {
    auto result = serializeMetadata(model.getMetadata());
    const auto &modelInterface = model.getInterface();
    result["element_name"] = model.getElementName();
    result["active"] = model.isActive();
    result["providedOutputs"] = serializeInterfaceEntries(modelInterface.m_providedOutputs);
    result["requiredInputs"] = serializeInterfaceEntries(model.getRequiredInputs());
    result["availableInputs"] = serializeInterfaceEntries(modelInterface.m_upstreamInputProviders);
    result["adaptiveInference"] = {{"eligible", adaptiveEligible}};
    if (model.isConfigured()) {
        result["modelRevision"] = model.getRevision();
        g_autofree gchar *stageId = nullptr;
        gboolean enabled = FALSE;
        double targetFps = 0.0;
        guint n = 0;
        guint maxN = 0;
        guint currentN = 1;
        g_object_get(model.getElement().get(),
                     "infer-id",
                     &stageId,
                     "adaptive-enabled",
                     &enabled,
                     "target-fps",
                     &targetFps,
                     "manual-inference-n",
                     &n,
                     "max-inference-n",
                     &maxN,
                     "current-inference-n",
                     &currentN,
                     nullptr);
        result["adaptiveInference"].update({{"enabled", enabled != FALSE},
                                            {"targetFps", targetFps},
                                            {"n", n},
                                            {"maxN", maxN},
                                            {"currentN", currentN}});
        if (stageId && *stageId) {
            result["stageId"] = stageId;
        }
        g_autofree gchar *path = gst_object_get_path_string(GST_OBJECT(model.getElement().get()));
        result["elementPath"] = path;
        result["opchainPath"] = model.getOpChainPath();
        result["modelGroup"] = groupId;
        result["connected"] = connected;
    }
    return result;
}

ChangeAction readChangeAction(const std::string &action) {
    if (action == "add") {
        return ChangeAction::Add;
    }
    if (action == "replace") {
        return ChangeAction::Replace;
    }
    if (action == "remove") {
        return ChangeAction::Remove;
    }
    if (action == "move") {
        return ChangeAction::Move;
    }
    throw std::runtime_error("Unknown model edit");
}

ChangeRequest readChangeRequest(const json &message) {
    if (!message.at(kConfigurationId).is_number_unsigned()) {
        throw std::runtime_error("Invalid configuration ID");
    }
    const auto action = readChangeAction(message.at("action").get<std::string>());
    const bool needsPath = action == ChangeAction::Add || action == ChangeAction::Replace;
    std::optional<std::size_t> position;
    if (action == ChangeAction::Move ||
        (action == ChangeAction::Add && message.contains(kPosition))) {
        if (!message.at(kPosition).is_number_unsigned()) {
            throw std::runtime_error("Model position must be a non-negative integer");
        }
        position = message.at(kPosition).get<std::size_t>();
    }
    return {action,
            message.at(kConfigurationId).get<std::uint64_t>(),
            message.at("modelGroup").get<std::string>(),
            message.value(kName, std::string{}),
            needsPath ? message.at("path").get<std::string>() : "",
            position};
}

json serializeModels(const ModelGroupsSnapshot &snapshot) {
    auto result = json::array();
    for (const auto &group : snapshot.m_modelGroups) {
        const bool connected = group.isConnected();
        for (const auto &model : group.getModels()) {
            result.push_back(
                serializeModel(model,
                               group.getId(),
                               connected,
                               snapshot.m_adaptiveModels.contains(model.getElement().get())));
        }
    }
    return result;
}

json serializeModelConfiguration(const ModelGroupsSnapshot &snapshot,
                                 const std::map<std::string, OpChainMetadata> &availableModels) {
    auto groups = json::array();
    for (const auto &group : snapshot.m_modelGroups) {
        if (group.isEditable()) {
            groups.push_back({{"id", group.getId()}, {"connected", group.isConnected()}});
        }
    }
    auto choices = json::array();
    for (const auto &[path, metadata] : availableModels) {
        auto choice = serializeMetadata(metadata);
        choice["path"] = path;
        choices.push_back(std::move(choice));
    }
    return {{"modelGroups", groups},
            {"availableOpChains", choices},
            {kConfigurationId, snapshot.m_configurationId}};
}

} // namespace

static constexpr auto kChangePipelineStateRequestType = "change_pipeline_state";
static constexpr auto kModelEditSession = "model_edit_session";
static constexpr auto kControlError = "control_error";
static constexpr auto kPipelineAlreadyEditing = "This pipeline is being edited in another session.";

CtrlWebSocket::CtrlWebSocket(_GstOpkSink *self) : self_(self) {
    command_handlers = {
        {kChangePipelineStateRequestType,
         std::bind_front(&CtrlWebSocket::set_pipeline_state, this)},
        {"refresh_available_opchains",
         std::bind_front(&CtrlWebSocket::refresh_available_models, this)},
        {"model_edit", std::bind_front(&CtrlWebSocket::edit_models, this)},
        {"model_toggle", std::bind_front(&CtrlWebSocket::model_toggle, this)},
        {"model_inputs", std::bind_front(&CtrlWebSocket::model_inputs, this)},
        {kModelAdaptiveInference, std::bind_front(&CtrlWebSocket::model_adaptive_inference, this)},
    };
}

namespace {

constexpr auto kReportInterval = std::chrono::milliseconds(250);
constexpr std::size_t kMaxControlMessageBytes = std::size_t{1024} * 1024;
constexpr std::size_t kMaxElementNameBytes = 1024;
constexpr std::size_t kMaxInputBindings = 128;
constexpr std::size_t kMaxInputBindingsBytes = 65536;

struct ControlRequest {
    GstOpkSink *m_sink;
    std::weak_ptr<ws_server> m_server;
    BrowserSessionId m_browserSessionId;
    json m_message;

    ~ControlRequest() {
        gst_object_unref(m_sink);
    }
};

// Never wait for a state lock while shutdown may be joining the WebSocket thread.
class PipelineStateLock {
  public:
    explicit PipelineStateLock(GstElement *const sink) {
        m_elements.push_back(GST_ELEMENT(gst_object_ref(sink)));
        while (GstElement *const parent = GST_ELEMENT(gst_element_get_parent(m_elements.back()))) {
            m_elements.push_back(parent);
        }
        for (GstElement *const element : std::views::reverse(m_elements)) {
            if (!g_rec_mutex_trylock(GST_STATE_GET_LOCK(element))) {
                return;
            }
            ++m_lockedCount;
        }
    }

    PipelineStateLock(const PipelineStateLock &) = delete;
    PipelineStateLock &operator=(const PipelineStateLock &) = delete;

    ~PipelineStateLock() {
        for (std::size_t index = m_elements.size() - m_lockedCount; index < m_elements.size();
             ++index) {
            GST_STATE_UNLOCK(m_elements[index]);
        }
        for (GstElement *const element : m_elements) {
            gst_object_unref(element);
        }
    }

    bool acquired() const {
        return m_lockedCount == m_elements.size();
    }

  private:
    std::vector<GstElement *> m_elements;
    std::size_t m_lockedCount = 0;
};

} // namespace

void CtrlWebSocket::process_command(gpointer data, gpointer) {
    const std::unique_ptr<ControlRequest> request(static_cast<ControlRequest *>(data));
    auto *const control = request->m_sink->private_data->ctrl_websocket.get();
    if (request->m_server.expired() || !control->available()) {
        return;
    }
    const auto &requestType = request->m_message.at("type");
    const auto requestId = request->m_message.find("requestId");
    const bool acknowledgeAdaptiveUpdate =
        requestType == kModelAdaptiveInference && requestId != request->m_message.end();
    std::string adaptiveError;
    try {
        const bool requiresStablePipeline =
            requestType == kChangePipelineStateRequestType || requestType == "model_edit" ||
            requestType == kModelAdaptiveInference ||
            (requestType == kModelEditSession && request->m_message.value("active", false));
        std::optional<PipelineStateLock> stateLock;
        if (requiresStablePipeline) {
            stateLock.emplace(GST_ELEMENT(request->m_sink));
            if (!stateLock->acquired()) {
                throw std::runtime_error("Pipeline is changing state; retry when it finishes");
            }
            if (request->m_server.expired() || !control->available()) {
                return;
            }
        }
        const auto rejection =
            control->execute_command(request->m_browserSessionId, request->m_message);
        if (acknowledgeAdaptiveUpdate) {
            adaptiveError = rejection;
        } else if (!rejection.empty()) {
            control->send_to(request->m_browserSessionId,
                             {{"type", kControlError}, {"error", rejection}});
        }
    } catch (const std::exception &error) {
        if (acknowledgeAdaptiveUpdate) {
            adaptiveError = error.what();
        } else if (requestType == kModelEditSession) {
            control->send_to(
                request->m_browserSessionId,
                {{"type", kModelEditSession}, {"active", false}, {"error", error.what()}});
        } else {
            control->record_error(error.what());
        }
    }
    {
        std::scoped_lock lock(control->browserSessionsMutex);
        if (request->m_server.lock() != control->ws) {
            return;
        }
        --control->pending_commands;
    }
    control->report(true);
    if (acknowledgeAdaptiveUpdate) {
        json result{{"type", kModelAdaptiveInferenceResult}, {"requestId", *requestId}};
        if (!adaptiveError.empty()) {
            result["error"] = adaptiveError;
        }
        control->send_to(request->m_browserSessionId, result);
    }
}

void CtrlWebSocket::enqueue_command(const BrowserSessionId &browserSessionId, const json &message) {
    std::scoped_lock lock(browserSessionsMutex);
    if (!accepting_commands || !command_queue) {
        return;
    }
    ++pending_commands;
    auto request = std::make_unique<ControlRequest>(
        reinterpret_cast<GstOpkSink *>(gst_object_ref(self_)), ws, browserSessionId, message);
    g_thread_pool_push(command_queue.get(), request.release(), nullptr);
}

std::string CtrlWebSocket::execute_command(const BrowserSessionId &browserSessionId,
                                           const json &message) {
    const auto type = message.at("type").get<std::string>();
    if (type == kModelEditSession) {
        handle_edit_session(browserSessionId, message.at("active").get<bool>());
        return {};
    }
    std::string rejection;
    {
        std::scoped_lock lock(browserSessionsMutex);
        if (!browserSessionIds.contains(browserSessionId)) {
            // An unrecognized browser session tries to edit
            return {};
        }
        const bool ownsEdit = !edit_owner.owner_before(browserSessionId) &&
                              !browserSessionId.owner_before(edit_owner);
        const bool editingInProgress = !edit_owner.expired();
        const bool pipelineIsEditedByAnotherSession = editingInProgress && !ownsEdit;
        const bool modelToggleOrInputSelectionCommandArrived =
            (type != "model_edit") && (type != "refresh_available_opchains");
        if (pipelineIsEditedByAnotherSession) {
            rejection = kPipelineAlreadyEditing;
        } else if (type == "model_edit" && !editingInProgress) {
            rejection = "Choose Edit Pipeline before changing models.";
        } else if (editingInProgress && modelToggleOrInputSelectionCommandArrived) {
            rejection = "Save or discard pipeline edits first.";
        }
    }
    if (type == detection_filter_editor::listCommand ||
        type == detection_filter_editor::describeCommand ||
        type == detection_filter_editor::setDetectionFilterCommand) {
        json reply{{"type", type}};
        try {
            if (!rejection.empty()) {
                throw std::runtime_error(rejection);
            }
            g_autoptr(GstElement) pipeline = gst::Tools::topPipeline(GST_ELEMENT(self_));
            if (!pipeline) {
                throw std::runtime_error("Pipeline unavailable");
            }
            if (type == detection_filter_editor::listCommand) {
                reply.update(detection_filter_editor::scriptChoices());
            } else if (type == detection_filter_editor::describeCommand) {
                reply.update(detection_filter_editor::describeParameters(message));
            } else {
                reply.update(detection_filter_editor::setDetectionFilter(pipeline, message));
            }
        } catch (const std::exception &error) {
            reply["error"] = error.what();
        }
        send_to(browserSessionId, reply);
        return {};
    }
    if (!rejection.empty()) {
        return rejection;
    }
    clear_command_error();
    command_handlers.at(type)(message);
    return {};
}

void CtrlWebSocket::handle_edit_session(const BrowserSessionId &browserSessionId,
                                        const bool active) {
    if (active) {
        g_autoptr(GstElement) pipeline = gst::Tools::topPipeline(GST_ELEMENT(self_));
        GstState current = GST_STATE_NULL;
        GstState pending = GST_STATE_VOID_PENDING;
        if (pipeline) {
            gst_element_get_state(pipeline, &current, &pending, 0);
        }
        if (current != GST_STATE_READY || pending != GST_STATE_VOID_PENDING) {
            throw std::runtime_error("Stop the pipeline before editing models");
        }
    }
    {
        std::scoped_lock lock(browserSessionsMutex);
        if (!browserSessionIds.contains(browserSessionId)) {
            return;
        }
        const bool ownsEdit = !edit_owner.owner_before(browserSessionId) &&
                              !browserSessionId.owner_before(edit_owner);
        if (!active) {
            if (ownsEdit) {
                edit_owner.reset();
            }
            return;
        }
        if (!edit_owner.expired() && !ownsEdit) {
            throw std::runtime_error(kPipelineAlreadyEditing);
        }
        edit_owner = browserSessionId;
    }
    clear_command_error();
    send_to(browserSessionId, {{"type", kModelEditSession}, {"active", true}, {"error", ""}});
}

bool CtrlWebSocket::available() const {
    return accepting_commands;
}

void CtrlWebSocket::record_error(const std::string &message) {
    std::scoped_lock lock(command_status_mutex);
    command_error = message;
}

void CtrlWebSocket::clear_command_error() {
    std::scoped_lock lock(command_status_mutex);
    command_error.clear();
}

void CtrlWebSocket::schedule_report() {
    report_timer->expires_after(kReportInterval);
    report_timer->async_wait([this](const asio::error_code &error) {
        if (!error && accepting_commands) {
            report();
            schedule_report();
        }
    });
}

void CtrlWebSocket::setup_prompt_control() {
    prompt_state = std::make_shared<CtrlPromptState>();
    prompt_state->server = ws;
    const std::weak_ptr<ws_server> weakServer = ws;
    const std::weak_ptr<CtrlPromptState> weakState = prompt_state;
    auto *const commands = g_thread_pool_new_full(
        run_prompt_work,
        nullptr,
        [](gpointer data) { delete static_cast<std::function<void()> *>(data); },
        1,
        FALSE,
        nullptr);
    prompt_queue.reset(commands, [](GThreadPool *const queue) {
        // Required end-session work owns ingress references and must drain even at shutdown.
        g_thread_pool_free(queue, FALSE, FALSE);
    });
    prompt_control = std::make_shared<PromptControl>(
        GST_ELEMENT(self_),
        [weakServer](std::function<void()> callback) {
            if (const auto server = weakServer.lock()) {
                server->get_io_service().post(std::move(callback));
            }
        },
        [weakState](const std::string &session, const json &message, const bool overflow) {
            if (const auto state = weakState.lock()) {
                send_prompt(state, session, message, overflow);
            }
        },
        [queue = prompt_queue](std::function<void()> work) {
            queue_prompt(queue, std::move(work));
        });
    prompt_state->control = prompt_control;
    prompt_control->start();
}

CtrlSockerError CtrlWebSocket::setup() {
    std::scoped_lock lock(browserSessionsMutex);
    ws = std::make_shared<ws_server>();
    constexpr int commandWorkerCount = 1;
    auto *const queue = g_thread_pool_new_full(
        process_command,
        nullptr,
        [](gpointer data) { delete static_cast<ControlRequest *>(data); },
        commandWorkerCount,
        FALSE,
        nullptr);
    command_queue.reset(queue, [](GThreadPool *const pool) {
        // A property callback may stop this server from the command worker.
        g_thread_pool_free(pool, TRUE, FALSE);
    });
    pending_commands = 0;
    edit_owner.reset();

    ws->init_asio();
    setup_prompt_control();
    ws->clear_access_channels(websocketpp::log::alevel::all);
    ws->clear_error_channels(websocketpp::log::elevel::all);
    ws->set_error_channels(websocketpp::log::elevel::fatal);

    ws->set_open_handler(
        [this](const BrowserSessionId &browserSessionId) { on_open(browserSessionId); });
    ws->set_close_handler(
        [this](const BrowserSessionId &browserSessionId) { on_close(browserSessionId); });
    ws->set_message_handler(
        [this](const BrowserSessionId &browserSessionId, const ws_server::message_ptr &msg) {
            on_message(browserSessionId, msg);
        });

    // Binary references have a larger ceiling; text commands retain their own bound.
    ws->set_max_message_size(PromptControl::MaxBinaryMessageBytes);
    ws->set_reuse_addr(true);
    ws->listen(self_->ctrl_port);
    ws->start_accept();
    accepting_commands = true;
    report_timer = std::make_shared<asio::steady_timer>(ws->get_io_service());
    schedule_report();

    opk::log::debug("WebSocket server started");

    return CtrlSockerError::OK;
}

namespace {
void invalidateFilterTargets(GstOpkSink *sink) {
    sink->private_data->filterTargetsChanged = true;
}
} // namespace

CtrlSockerError CtrlWebSocket::start() {
    using namespace std::chrono_literals;

    if (auto error = setup(); error != CtrlSockerError::OK) {
        return error;
    }
    g_autoptr(GstElement) pipeline = gst::Tools::topPipeline(GST_ELEMENT(self_));
    if (pipeline) {
        graphSignals = {g_signal_group_new(GST_TYPE_BIN), g_object_unref};
        for (const auto *signal : {"deep-element-added",
                                   "deep-element-removed",
                                   "deep-notify::members-supporting-detection-filter"}) {
            g_signal_group_connect_object(graphSignals.get(),
                                          signal,
                                          G_CALLBACK(invalidateFilterTargets),
                                          self_,
                                          G_CONNECT_SWAPPED);
        }
        g_signal_group_set_target(graphSignals.get(), pipeline);
    }
    self_->private_data->filterTargetsChanged = true;
    opk::log::debug("WebSocket++ server listening on port {}", self_->ctrl_port);

    ws_server_thread = std::thread(&ws_server::run, ws);
    while (!ws->is_listening()) {
        std::this_thread::sleep_for(1ms);
    }

    return CtrlSockerError::OK;
}

CtrlSockerError CtrlWebSocket::stop() {
    accepting_commands = false;
    if (ws) {
        ws->get_io_service().post([this] {
            if (report_timer) {
                report_timer->cancel();
            }
            websocketpp::lib::error_code ec;
            ws->stop_listening(ec);
            prompt_state->accepting = false;
            prompt_control->stop();
            std::scoped_lock lock(browserSessionsMutex);
            for (const auto &browserSessionId : browserSessionIds) {
                ws->close(browserSessionId, websocketpp::close::status::going_away, "", ec);
            }
        });
    }

    if (ws_server_thread.joinable()) {
        ws_server_thread.join();
    } else if (ws) {
        ws->run(); // Startup may have failed before the worker was created.
    }

    prompt_queue.reset();
    graphSignals.reset();
    command_queue.reset();
    report_timer.reset();
    std::scoped_lock lock(browserSessionsMutex);
    browserSessionIds.clear();
    edit_owner.reset();
    prompt_control.reset();
    prompt_state.reset();
    ws.reset();

    return CtrlSockerError::OK;
}

namespace {

// Serialize sends and WebSocket++ queue-size reads on the socket thread.
void post_control_message(const std::shared_ptr<ws_server> &server,
                          std::vector<BrowserSessionId> recipients,
                          std::string payload) {
    const std::weak_ptr<ws_server> weakServer = server;
    // A timer report must queue behind any report already posted by the worker.
    server->get_io_service().post(
        [weakServer, recipients = std::move(recipients), payload = std::move(payload)] {
            const auto current = weakServer.lock();
            if (!current) {
                return;
            }
            for (const auto &recipient : recipients) {
                websocketpp::lib::error_code error;
                const auto connection = current->get_con_from_hdl(recipient, error);
                if (!error && connection->get_state() == websocketpp::session::state::open) {
                    current->send(recipient, payload, websocketpp::frame::opcode::text, error);
                }
            }
        });
}

} // namespace

void CtrlWebSocket::send_to_all(const std::string &text) {
    std::scoped_lock lock(browserSessionsMutex);
    if (ws) {
        std::vector<BrowserSessionId> recipients(browserSessionIds.begin(),
                                                 browserSessionIds.end());
        post_control_message(ws, std::move(recipients), text);
    }
}

void CtrlWebSocket::send_to(const BrowserSessionId &browserSessionId, const json &message) {
    std::scoped_lock lock(browserSessionsMutex);
    if (ws && browserSessionIds.contains(browserSessionId)) {
        auto payload = message.dump();
        post_control_message(ws, {browserSessionId}, std::move(payload));
    }
}

void CtrlWebSocket::on_open(const BrowserSessionId &browserSessionId) {
    // A handshake accepted before stop_listening() can complete during shutdown.
    if (!ws->is_listening()) {
        websocketpp::lib::error_code ec;
        ws->close(browserSessionId, websocketpp::close::status::going_away, "", ec);
        return;
    }
    {
        std::scoped_lock lock(browserSessionsMutex);
        browserSessionIds.insert(browserSessionId);
    }

    report(true);
    const json capabilities = prompt_control->open();
    const std::string session = capabilities.at("session_id");
    prompt_state->sessions.emplace(browserSessionId, session);
    send_prompt(prompt_state, session, capabilities, false);
}

void CtrlWebSocket::on_close(const BrowserSessionId &browserSessionId) {
    opk::log::debug("on_close");

    const auto found = prompt_state->sessions.find(browserSessionId);
    if (found != prompt_state->sessions.end()) {
        prompt_control->close(found->second);
        prompt_state->pending.erase(found->second);
        prompt_state->sessions.erase(found);
    }
    std::scoped_lock lock(browserSessionsMutex);
    browserSessionIds.erase(browserSessionId);
    if (!edit_owner.owner_before(browserSessionId) && !browserSessionId.owner_before(edit_owner)) {
        edit_owner.reset();
    }
}

namespace {

size_t binary_header_end(const std::string &payload) {
    if (payload.size() < PromptControl::BinaryPrefixBytes ||
        payload.size() > PromptControl::MaxBinaryMessageBytes) {
        throw std::invalid_argument("Invalid binary prompt size");
    }
    guint32 headerSize = 0;
    std::memcpy(&headerSize, payload.data(), sizeof(headerSize));
    headerSize = GUINT32_FROM_LE(headerSize);
    if (!headerSize || headerSize > PromptControl::MaxBinaryHeaderBytes ||
        headerSize >= payload.size() - PromptControl::BinaryPrefixBytes) {
        throw std::invalid_argument("Invalid binary prompt header");
    }
    return PromptControl::BinaryPrefixBytes + headerSize;
}

void post_prompt_reply(const std::weak_ptr<CtrlPromptState> &weakState,
                       const std::string &id,
                       json reply) {
    const auto state = weakState.lock();
    const auto server = state ? state->server.lock() : nullptr;
    if (server) {
        server->get_io_service().post([weakState, id, reply = std::move(reply)] {
            if (const auto current = weakState.lock(); current && current->accepting) {
                current->pending.erase(id);
                send_prompt(current, id, reply, false);
            }
        });
    }
}

} // namespace

void CtrlWebSocket::enqueue_prompt(const std::string &id,
                                   json command,
                                   const ws_server::message_ptr &message,
                                   const size_t packetOffset) {
    if (!prompt_state->pending.insert(id).second) {
        const auto reply = PromptControl::error(command, "A prompt command is already pending");
        send_prompt(prompt_state, id, reply, false);
        return;
    }
    const std::weak_ptr<PromptControl> weakControl = prompt_control;
    const std::weak_ptr<CtrlPromptState> weakState = prompt_state;
    // A host bus handler may stop the socket during event dispatch. Keep only the message
    // and its socket-independent state alive while the worker delivers the prompt.
    queue_prompt(prompt_queue,
                 [weakControl, weakState, id, command = std::move(command), message, packetOffset] {
                     if (const auto control = weakControl.lock()) {
                         std::span<const uint8_t> packet;
                         if (packetOffset) {
                             const auto &storage = message->get_payload();
                             packet = {reinterpret_cast<const uint8_t *>(storage.data()) +
                                           packetOffset,
                                       storage.size() - packetOffset};
                         }
                         auto reply = control->command(id, command, packet);
                         post_prompt_reply(weakState, id, std::move(reply));
                     }
                 });
}

void CtrlWebSocket::on_message(const BrowserSessionId &browserSessionId,
                               const ws_server::message_ptr &msg) {
    const auto session = prompt_state->sessions.find(browserSessionId);
    if (!prompt_state->accepting || session == prompt_state->sessions.end()) {
        return;
    }
    const auto &payload = msg->get_payload();
    const bool binary = msg->get_opcode() == websocketpp::frame::opcode::binary;
    json command;
    try {
        if (!binary && payload.size() > kMaxControlMessageBytes) {
            throw std::invalid_argument("Control text message exceeds transport limit");
        }
        const size_t packetOffset = binary ? binary_header_end(payload) : 0;
        command = binary ? json::parse(payload.begin() + PromptControl::BinaryPrefixBytes,
                                       payload.begin() + packetOffset)
                         : json::parse(payload);
        const auto type = command.at("type").get<std::string>();
        if (binary && (type != "prompt_command" || command.value("command", "") != "submit" ||
                       command.contains("payload_b64"))) {
            throw std::invalid_argument("Binary frames require prompt submit");
        }
        if (type == "prompt_command") {
            if (!binary && payload.size() > PromptControl::MaxMessageBytes) {
                throw std::invalid_argument("Prompt message exceeds transport limit");
            }
            if (command.value("session_id", "") != session->second) {
                throw std::invalid_argument(
                    "The prompt session changed; refresh the model controls");
            }
            enqueue_prompt(session->second, std::move(command), msg, packetOffset);
        } else if (type == kModelEditSession || type == detection_filter_editor::listCommand ||
                   type == detection_filter_editor::describeCommand ||
                   type == detection_filter_editor::setDetectionFilterCommand ||
                   command_handlers.contains(type)) {
            enqueue_command(browserSessionId, command);
        }
    } catch (const json::exception &) {
        if (binary) {
            const auto reply = PromptControl::error(command, "Invalid binary prompt header");
            send_prompt(prompt_state, session->second, reply, false);
        } else {
            opk::log::debug("Dropping invalid control message");
        }
    } catch (const std::invalid_argument &error) {
        const auto reply = PromptControl::error(command, error.what());
        send_prompt(prompt_state, session->second, reply, false);
    }
}

void CtrlWebSocket::report(const bool force) {
    std::shared_ptr<PromptControl> prompts;
    std::shared_ptr<CtrlPromptState> promptState;
    std::shared_ptr<ws_server> server;
    {
        std::scoped_lock lock(browserSessionsMutex);
        if (browserSessionIds.empty()) {
            return;
        }
        prompts = prompt_control;
        promptState = prompt_state;
        server = ws;
    }
    nlohmann::json rep;

    std::scoped_lock lock(reporter_lock);

    rep["pipeline_state"] = self_->private_data->pipeline_state_reporter->report();
    const auto &manager = self_->private_data->modelManager;
    const auto snapshot = manager->getModelGroups();
    const auto &state = rep["pipeline_state"]["state"];
    if (state == "PLAYING" || state == "PAUSED") {
        auto &targetsChanged = self_->private_data->filterTargetsChanged;
        if (targetsChanged.exchange(false)) {
            g_autoptr(GstElement) pipeline = gst::Tools::topPipeline(GST_ELEMENT(self_));
            try {
                cachedFilterTargets = pipeline
                                          ? detection_filter_editor::inputFilterTargets(pipeline)
                                          : json::array();
            } catch (const std::runtime_error &) {
                targetsChanged = true;
                return;
            }
        }
        rep["inputFilterTargets"] = cachedFilterTargets;
    }
    rep["models"] = serializeModels(snapshot);
    if (auto targets = prompts->inventory()) {
        auto stale = prompts->staleSessions(*targets);
        rep["prompt_targets"] = std::move(*targets);
        renew_prompt_sessions(server, promptState, std::move(stale));
    }
    rep["model_editor"] = serializeModelConfiguration(snapshot, manager->getAvailableModels());
    {
        std::scoped_lock lock(browserSessionsMutex);
        rep["model_editor"]["editing"] = !edit_owner.expired();
    }
    {
        std::scoped_lock lock(command_status_mutex);
        rep["pipeline_state"]["error"] = command_error;
    }
    rep["pipeline_state"]["busy"] = pending_commands.load() != 0;
    const auto encoded = rep.dump();
    if (force || encoded != last_report) {
        last_report = encoded;
        send_to_all(encoded);
    }
}

void CtrlWebSocket::refresh_available_models(const json & /*message*/) {
    self_->private_data->modelManager->refreshAvailableModels();
}

void CtrlWebSocket::edit_models(const json &message) {
    g_autoptr(GstElement) pipeline = gst::Tools::topPipeline(GST_ELEMENT(self_));
    if (!pipeline) {
        throw std::runtime_error("Pipeline is unavailable");
    }
    self_->private_data->modelManager->edit(pipeline, readChangeRequest(message));
}

void CtrlWebSocket::set_pipeline_state(const json &message) {
    const auto requested = message.at("state").get<std::string>();
    const std::unordered_map<std::string, GstState> states{
        {"PLAYING", GST_STATE_PLAYING}, {"PAUSED", GST_STATE_PAUSED}, {"READY", GST_STATE_READY}};
    const auto target = states.find(requested);
    if (target == states.end()) {
        throw std::runtime_error("Use Play, Pause or Stop to change pipeline state");
    }
    g_autoptr(GstElement) pipeline = gst::Tools::topPipeline(GST_ELEMENT(self_));
    if (!pipeline) {
        throw std::runtime_error("Pipeline is unavailable");
    }
    if (gst::pipeline_control::setState(pipeline, target->second) == GST_STATE_CHANGE_FAILURE) {
        gst::pipeline_control::setState(pipeline, GST_STATE_READY);
        throw std::runtime_error("Pipeline could not start; correct the configuration and retry");
    }
}

void CtrlWebSocket::model_toggle(const json &jsn) {
    opk::log::debug("model_toggle: {}", jsn.dump());

    try {
        auto element_name = jsn.at("name").get<std::string>();

        // TODO(EXPKITS-1382): Revisit when control message schema validation is enabled.
        if (element_name.empty() || element_name.find('\0') != std::string::npos) {
            opk::log::debug("Dropping invalid model toggle name");
            return;
        }

        // Get the pipeline
        GstElement *pipeline = gst::Tools::topPipeline(GST_ELEMENT(self_));
        if (!pipeline) {
            GST_ERROR_OBJECT(self_, "Could not get pipeline");
            return;
        }

        // Find the element by name
        GstElement *target_element = get_element_by_name(GST_ELEMENT(pipeline), element_name);
        gst_object_unref(pipeline);

        if (!target_element) {
            GST_WARNING_OBJECT(
                self_, "Element not found: %s", opk::log::escape(element_name).c_str());
            return;
        }

        const auto *const property =
            g_object_class_find_property(G_OBJECT_GET_CLASS(target_element), "active");
        if (property && G_PARAM_SPEC_VALUE_TYPE(property) == G_TYPE_BOOLEAN) {
            gboolean active = FALSE;
            g_object_get(target_element, "active", &active, nullptr);
            g_object_set(target_element, "active", !active, nullptr);
            self_->private_data->modelManager->releaseInactiveAdaptiveOwner();
        }
        gst_object_unref(target_element);
    } catch (const json::exception &e) {
        opk::log::debug("Dropping invalid model toggle: {}", e.what());
    }
}

void CtrlWebSocket::model_inputs(const json &jsn) {
    try {
        const auto name = jsn.at("name").get<std::string>();
        const auto &bindings = jsn.at("bindings");
        if (name.empty() || name.size() > kMaxElementNameBytes ||
            name.find('\0') != std::string::npos || !bindings.is_array() ||
            bindings.size() > kMaxInputBindings)
            return;
        const auto encoded = bindings.dump();
        if (encoded.size() > kMaxInputBindingsBytes)
            return;
        GstElement *const pipeline = gst::Tools::topPipeline(GST_ELEMENT(self_));
        if (!pipeline)
            return;
        GstElement *const target = get_element_by_name(pipeline, name);
        gst_object_unref(pipeline);
        if (!target)
            return;
        const auto *const property =
            g_object_class_find_property(G_OBJECT_GET_CLASS(target), "input-bindings");
        if (property && G_PARAM_SPEC_VALUE_TYPE(property) == G_TYPE_STRING)
            g_object_set(target, "input-bindings", encoded.c_str(), nullptr);
        gst_object_unref(target);
    } catch (const json::exception &error) {
        opk::log::debug("Dropping invalid model input connections: {}", error.what());
    }
}

void CtrlWebSocket::model_adaptive_inference(const json &message) {
    const auto name = message.at(kName).get<std::string>();
    if (name.empty() || name.size() > kMaxElementNameBytes ||
        name.find('\0') != std::string::npos ||
        !message.at(kConfigurationId).is_number_unsigned()) {
        throw std::runtime_error("Invalid adaptive inference model");
    }
    const auto setting = message.at("setting").get<std::string>();
    const auto &value = message.at("value");
    const auto &manager = self_->private_data->modelManager;
    const auto element =
        manager->getAdaptiveModel(message.at("modelGroup").get<std::string>(),
                                  name,
                                  message.at(kConfigurationId).get<std::uint64_t>());
    g_autoptr(GstElement) pipeline = gst::Tools::topPipeline(GST_ELEMENT(self_));
    GstState current = GST_STATE_NULL;
    GstState pending = GST_STATE_VOID_PENDING;
    if (!pipeline ||
        gst_element_get_state(pipeline, &current, &pending, 0) == GST_STATE_CHANGE_FAILURE ||
        current < GST_STATE_READY || pending != GST_STATE_VOID_PENDING) {
        throw std::runtime_error("Wait for the current pipeline change to finish");
    }
    if ((setting == "targetFps" || setting == "maxN") && current != GST_STATE_READY) {
        throw std::runtime_error(
            "Stop the pipeline to edit Target FPS and Max automatic interval.");
    }

    if (setting == "enabled") {
        if (!value.is_boolean()) {
            throw std::runtime_error("Adaptive inference requires a boolean switch value");
        }
        manager->setAdaptiveEnabled(element, value.get<bool>());
    } else if (setting == "targetFps") {
        const auto *const property = G_PARAM_SPEC_DOUBLE(
            g_object_class_find_property(G_OBJECT_GET_CLASS(element.get()), "target-fps"));
        const auto fps = value.is_number() ? value.get<double>() : 0.0;
        if (!std::isfinite(fps) || fps <= 0.0 || fps < property->minimum ||
            fps > property->maximum) {
            throw std::runtime_error("Target FPS must be a positive finite number in range");
        }
        g_object_set(element.get(), "target-fps", fps, nullptr);
    } else if (setting == "n" || setting == "maxN") {
        const auto *const propertyName = setting == "n" ? "manual-inference-n" : "max-inference-n";
        const auto *const property = G_PARAM_SPEC_UINT(
            g_object_class_find_property(G_OBJECT_GET_CLASS(element.get()), propertyName));
        if (!value.is_number_integer() ||
            (!value.is_number_unsigned() && value.get<std::int64_t>() < 0)) {
            throw std::runtime_error("Inference intervals must be integers in range");
        }
        const auto stride = value.get<std::uint64_t>();
        if (stride < property->minimum || stride > property->maximum) {
            throw std::runtime_error("Inference interval is outside the supported range");
        }
        g_object_set(element.get(), propertyName, static_cast<guint>(stride), nullptr);
    } else {
        throw std::runtime_error("Unknown adaptive inference setting");
    }
}
