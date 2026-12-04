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

#include "runtime_log_ws.h"

#include "LogReplay.h"

#include <array>
#include <chrono>
#include <nlohmann/json.hpp>
#include <utility>

namespace {

using json = nlohmann::json;

constexpr auto kReportInterval = std::chrono::milliseconds(250);
constexpr std::size_t kRuntimeLogBatchSize = 64;
constexpr std::size_t kRuntimeLogMessageBytes = 1024;
constexpr std::size_t kRuntimeLogQueueBytes = std::size_t{512} * 1024;
constexpr std::size_t kMaxRequestBytes = std::size_t{1024} * 1024;
constexpr std::array kLogSeverityNames{"Off", "Error", "Warn", "Notice", "Info", "Debug"};

} // namespace

void RuntimeLogWebSocket::start(const std::uint16_t port, const std::uint64_t pipelineId) {
    m_pipelineId = pipelineId;
    auto server = std::make_unique<Server>();
    server->init_asio();
    server->clear_access_channels(websocketpp::log::alevel::all);
    server->clear_error_channels(websocketpp::log::elevel::all);
    server->set_error_channels(websocketpp::log::elevel::fatal);
    server->set_reuse_addr(true);
    server->set_max_message_size(kMaxRequestBytes);
    server->set_validate_handler([this](const ConnectionId &id) {
        return m_server->get_con_from_hdl(id)->get_resource() == "/ws";
    });
    server->set_open_handler([this](const ConnectionId &id) { on_open(id); });
    server->set_close_handler([this](const ConnectionId &id) { m_sessions.erase(id); });
    server->set_message_handler([this](const ConnectionId &id, const Server::message_ptr &message) {
        on_message(id, message);
    });
    server->listen(port);
    m_server = std::move(server);
    m_server->start_accept();
    m_timer = std::make_unique<asio::steady_timer>(m_server->get_io_service());
    schedule_report();
    m_thread = std::thread([this] { m_server->run(); });
}

void RuntimeLogWebSocket::stop() {
    if (!m_server) {
        return;
    }
    m_server->get_io_service().post([this] {
        if (m_timer) {
            m_timer->cancel();
        }
        websocketpp::lib::error_code error;
        m_server->stop_listening(error);
        for (const auto &[id, session] : m_sessions) {
            m_server->close(id, websocketpp::close::status::going_away, "", error);
        }
    });
    if (m_thread.joinable()) {
        m_thread.join();
    } else {
        m_server->run(); // Finish cleanup if startup failed before creating the thread.
    }
    m_sessions.clear();
    m_timer.reset();
    m_server.reset();
}

void RuntimeLogWebSocket::on_open(const ConnectionId &id) {
    // A handshake accepted before stop_listening() can complete during shutdown.
    if (!m_server->is_listening()) {
        websocketpp::lib::error_code error;
        m_server->close(id, websocketpp::close::status::going_away, "", error);
        return;
    }
    m_sessions.try_emplace(id);
}

void RuntimeLogWebSocket::on_message(const ConnectionId &id, const Server::message_ptr &message) {
    const auto request = json::parse(message->get_payload(), nullptr, false);
    const auto type = request.find("type");
    if (type == request.end() || *type != "subscribe_runtime_logs") {
        return;
    }
    if (const auto session = m_sessions.find(id); session != m_sessions.end()) {
        session->second = {
            .subscribed = true, .nextSequence = std::nullopt, .replayEnd = std::nullopt};
    }
}

void RuntimeLogWebSocket::schedule_report() {
    m_timer->expires_after(kReportInterval);
    m_timer->async_wait([this](const asio::error_code &error) {
        if (!error && m_server->is_listening()) {
            report();
            schedule_report();
        }
    });
}

void RuntimeLogWebSocket::report() {
    for (auto &[id, session] : m_sessions) {
        if (!session.subscribed) {
            continue;
        }
        auto batch = opk::log::readReplay(
            session.nextSequence, kRuntimeLogBatchSize, kRuntimeLogMessageBytes);
        if (batch.reset && !session.replayEnd) {
            session.replayEnd = batch.endSequence;
        }
        if (!batch.reset && batch.records.empty()) {
            continue;
        }

        auto records = json::array();
        for (auto &record : batch.records) {
            // The logger's debug prefix contains terminal colors around the source location.
            if (record.level == opk::log::Level::Debug &&
                record.message.starts_with(opk::log::color::BrightCyan)) {
                record.message.erase(0, opk::log::color::BrightCyan.size());
                const auto colorEnd = record.message.find(opk::log::color::ResetColor);
                if (colorEnd != std::string::npos) {
                    record.message.erase(colorEnd, opk::log::color::ResetColor.size());
                }
            }
            json entry{{"sequence", std::to_string(record.sequence)},
                       {"timestampMs", record.timestampMs},
                       {"severity", kLogSeverityNames.at(static_cast<int>(record.level))},
                       {"message", std::move(record.message)}};
            if (m_pipelineId != 0 && record.stage && record.stage->pipelineId == m_pipelineId) {
                entry["stageId"] = record.stage->stageId;
            }
            records.push_back(std::move(entry));
        }
        json report{
            {"type", "runtime_logs"}, {"reset", batch.reset}, {"records", std::move(records)}};
        if (batch.droppedRecords > 0) {
            report["droppedRecords"] = batch.droppedRecords;
        }
        auto &wireRecords = report["records"];
        const auto encode = [&] {
            const auto nextSequence =
                batch.nextSequence - (batch.records.size() - wireRecords.size());
            if (session.replayEnd && nextSequence >= *session.replayEnd) {
                report["replayComplete"] = true;
            } else {
                report.erase("replayComplete");
            }
            return report.dump(-1, ' ', false, json::error_handler_t::replace);
        };
        auto encoded = encode();
        // A long stage ID can make a full batch exceed the existing queue budget.
        while (encoded.size() > kRuntimeLogQueueBytes) {
            if (wireRecords.size() > 1) {
                wireRecords.erase(wireRecords.begin() + wireRecords.size() / 2, wireRecords.end());
            } else {
                wireRecords.front().erase("stageId");
            }
            encoded = encode();
        }

        websocketpp::lib::error_code error;
        const auto connection = m_server->get_con_from_hdl(id, error);
        if (error || connection->get_buffered_amount() + encoded.size() > kRuntimeLogQueueBytes) {
            continue;
        }
        m_server->send(id, encoded, websocketpp::frame::opcode::text, error);
        if (!error) {
            session.nextSequence = batch.nextSequence - (batch.records.size() - wireRecords.size());
            if (session.replayEnd && *session.nextSequence >= *session.replayEnd) {
                session.replayEnd.reset();
            }
        }
    }
}
