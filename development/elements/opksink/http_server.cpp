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

#include <charconv>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

// WebRTC in GST is unstable: this macro disables the warning
#define GST_USE_UNSTABLE_API

#include "Log.h"
#include "http_server.h"
#include "nlohmann/json_fwd.hpp"
#include "opksink.h"

using namespace httplib;
using namespace nlohmann;

static std::string without_webrtc_url_slashes(std::string url) {
    const auto scheme_end = url.find("://");
    if (scheme_end != std::string::npos) {
        url.erase(scheme_end + 1, 2);
    }
    return url;
}

static json browser_ice_urls(const std::string &url, const bool local_browser) {
    if (!local_browser) {
        return url;
    }

    const auto *const host = g_getenv("WEBRTC_HOST_IP");
    const auto *const port = g_getenv("OPK_WEBRTC_TURN_PORT");
    if (!host || !port) {
        return url;
    }

    // A local browser can reach Docker's loopback listener even on a multihomed host.
    const auto endpoint = std::string(host) + ":" + port;
    for (const auto scheme : {std::string_view{"turn:"}, std::string_view{"stun:"}}) {
        if (url.starts_with(scheme) && std::string_view(url).substr(scheme.size()) == endpoint) {
            return json::array({std::string(scheme) + "127.0.0.1:" + port, url});
        }
    }
    return url;
}

static json browser_ice_server_from_url(const char *server_url, const bool local_browser) {
    if (!server_url || server_url[0] == '\0') {
        return nullptr;
    }

    std::string url = without_webrtc_url_slashes(server_url);
    json ice_server;

    const auto scheme_end = url.find(':');
    const auto at = url.find('@');
    if (scheme_end != std::string::npos && at != std::string::npos && at > scheme_end + 1) {
        const auto credentials = url.substr(scheme_end + 1, at - scheme_end - 1);
        const auto colon = credentials.find(':');
        if (colon != std::string::npos) {
            const auto username_enc = credentials.substr(0, colon);
            const auto credential_enc = credentials.substr(colon + 1);

            gchar *username = g_uri_unescape_string(username_enc.c_str(), nullptr);
            gchar *credential = g_uri_unescape_string(credential_enc.c_str(), nullptr);

            ice_server["username"] = username ? username : username_enc;
            ice_server["credential"] = credential ? credential : credential_enc;

            g_free(username);
            g_free(credential);

            url.erase(scheme_end + 1, at - scheme_end);
        }
    }

    ice_server["urls"] = browser_ice_urls(url, local_browser);
    return ice_server;
}

static unsigned int published_port(const unsigned int port) {
    const auto key = "OPK_PUBLISHED_PORT_" + std::to_string(port);
    const auto *const value = g_getenv(key.c_str());
    if (!value) {
        return port;
    }
    std::uint16_t published{};
    const auto end = value + std::strlen(value);
    const auto result = std::from_chars(value, end, published);
    return result.ec == std::errc{} && result.ptr == end && published != 0 ? published : port;
}

static std::string browser_config_script(const GstOpkSink &sink, const bool local_browser) {
    constexpr unsigned int defaultMicrophonePort = 8003;
    json config = {
        {"micWsPort", published_port(defaultMicrophonePort)},
        {"wsPort", published_port(sink.ws_port)},
        {"ctrlPort", published_port(sink.ctrl_port)},
        {"runtimeLogPort", published_port(sink.runtime_log_port)},
        {"metadataPort", published_port(sink.private_data->resolved_metadata_port)},
        {"metadataEndpoint", sink.private_data->resolved_metadata_endpoint},
    };

    json ice_servers = json::array();
    if (auto stun_server = browser_ice_server_from_url(sink.webrtc_stun_server, local_browser);
        !stun_server.is_null()) {
        ice_servers.push_back(stun_server);
    }
    if (auto turn_server = browser_ice_server_from_url(sink.webrtc_turn_server, local_browser);
        !turn_server.is_null()) {
        ice_servers.push_back(turn_server);
    }
    if (!ice_servers.empty()) {
        config["webrtc"]["iceServers"] = ice_servers;
    }

    return "window.OPK_CONFIG = " + config.dump() + ";";
}

OpkSinkHttpServerError OpkSinkHttpServer::setup() {

    http_server = std::make_unique<Server>();
    // Override httplib's SO_REUSEPORT default to prevent sinks sharing an HTTP port.
    http_server->set_socket_options(
        [](socket_t sock) { set_socket_opt(sock, SOL_SOCKET, SO_REUSEADDR, 1); });

    http_server->set_pre_routing_handler([](const Request &req, Response &res) {
        const bool body_framed = req.has_header("Transfer-Encoding") ||
                                 (req.has_header("Content-Length") &&
                                  req.get_header_value_u64("Content-Length", 1) != 0);
        if ((req.method == "GET" || req.method == "HEAD") && body_framed) {
            res.status = StatusCode::BadRequest_400;
            return Server::HandlerResponse::Handled;
        }
        return Server::HandlerResponse::Unhandled;
    });

    http_server->Get(
        "/opk-config.js",
        [local = browser_config_script(*self_, true),
         remote = browser_config_script(*self_, false)](const Request &req, Response &res) {
            const auto authority = req.get_header_value("Host");
            const auto hostname = authority.substr(0, authority.find(':'));
            const bool local_browser = hostname == "localhost" || hostname == "127.0.0.1" ||
                                       authority == "[::1]" || authority.starts_with("[::1]:");
            res.set_content(local_browser ? local : remote, "application/javascript");
        });

    auto ret = http_server->set_mount_point("/", self_->static_files_location);
    if (!ret) {
        // TODO@ibori: error handling
        auto sfl = self_->static_files_location ? self_->static_files_location : "(null)";
        opk::log::error("Static file directory does not exist: {}\n", sfl);

        return OpkSinkHttpServerError::NO_STATIC_FILES_DIRECTORY;
    }

    return OpkSinkHttpServerError::OK;
}

OpkSinkHttpServerError OpkSinkHttpServer::start() {
    if (!self_->host) {
        opk::log::error("HTTP server host must not be null\n");
        return OpkSinkHttpServerError::CANNOT_BIND_SERVER_PORT;
    }

    if (auto error = setup(); error != OpkSinkHttpServerError::OK) {
        return error;
    }

    http_server_thread =
        std::thread(&OpkSinkHttpServer::listen, this, self_->host, self_->http_port);
    http_server->wait_until_ready();
    if (http_server->is_running()) {
        return OpkSinkHttpServerError::OK;
    } else {
        const auto host = std::string(self_->host ? self_->host : "<null>");
        opk::log::error("HTTP server failed to start on {}:{}\n", host, self_->http_port);

        return OpkSinkHttpServerError::CANNOT_BIND_SERVER_PORT;
    }
}

OpkSinkHttpServerError OpkSinkHttpServer::stop() {

    if (http_server) {
        http_server->stop();
    }

    if (http_server_thread.joinable()) {
        http_server_thread.join();
    }
    http_server.reset();

    return OpkSinkHttpServerError::OK;
}
