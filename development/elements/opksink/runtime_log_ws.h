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

#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <thread>

#define ASIO_STANDALONE
#include <asio/steady_timer.hpp>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wtemplate-id-cdtor"
#include <websocketpp/config/asio.hpp>
#include <websocketpp/server.hpp>
#pragma GCC diagnostic pop

class RuntimeLogWebSocket {
  public:
    void start(const std::uint16_t port, const std::uint64_t pipelineId);
    void stop();

  private:
    using Server = websocketpp::server<websocketpp::config::asio>;
    using ConnectionId = websocketpp::connection_hdl;

    struct Session {
        bool subscribed{false};
        std::optional<std::uint64_t> nextSequence;
        std::optional<std::uint64_t> replayEnd;
    };

    void schedule_report();
    void report();
    void on_open(const ConnectionId &id);
    void on_message(const ConnectionId &id, const Server::message_ptr &message);

    std::unique_ptr<Server> m_server;
    std::unique_ptr<asio::steady_timer> m_timer;
    std::thread m_thread;
    std::uint64_t m_pipelineId{0};
    // All session access runs on the server thread until stop() joins it.
    std::map<ConnectionId, Session, std::owner_less<ConnectionId>> m_sessions;
};
