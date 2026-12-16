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
#include <atomic>
#include <gst/gst.h>
#include <gtest/gtest.h>
#include <thread>

namespace {
constexpr const char *Roi = R"({"x":0.25,"y":0.25,"width":0.5,"height":0.5})";

class InputRequestTest : public ::testing::Test {
  protected:
    void SetUp() override {
        gst_init(nullptr, nullptr);
        g_autoptr(GError) error = nullptr;
        g_autoptr(GstPlugin) plugin = gst_plugin_load_file(OPKINFER_PLUGIN_PATH, &error);
        ASSERT_NE(plugin, nullptr) << (error ? error->message : "plugin load failed");
        infer = gst_element_factory_make("opkinfer", "local-name");
        ASSERT_NE(infer, nullptr);
        g_object_set(infer, "infer-id", "result-stage", nullptr);
    }
    void TearDown() override {
        gst_element_set_state(infer, GST_STATE_NULL);
        gst_clear_object(&infer);
    }
    GstStructure *emit(const GstStructure *const request) {
        GstStructure *response = nullptr;
        g_signal_emit_by_name(infer, "input-request", request, &response);
        return response;
    }
    static GstStructure *request(const char *const operation = "get") {
        return gst_structure_new("opk-input-request",
                                 "operation",
                                 G_TYPE_STRING,
                                 operation,
                                 "port",
                                 G_TYPE_STRING,
                                 "roi",
                                 nullptr);
    }
    void rejected(const GstStructure *const input, const char *const code) {
        g_autoptr(GstStructure) response = emit(input);
        ASSERT_NE(response, nullptr);
        EXPECT_STREQ(gst_structure_get_string(response, "status"), "rejected");
        EXPECT_STREQ(gst_structure_get_string(response, "error-code"), code);
        EXPECT_NE(gst_structure_get_string(response, "message"), nullptr);
    }
    GstElement *infer = nullptr;
};

TEST_F(InputRequestTest, OwnedSnapshotInNullAndReadyPreservesConfiguredProperty) {
    GSignalQuery query{
        .signal_id = 0,
        .signal_name = nullptr,
        .itype = G_TYPE_INVALID,
        .signal_flags = G_SIGNAL_RUN_LAST,
        .return_type = G_TYPE_INVALID,
        .n_params = 0,
        .param_types = nullptr,
    };
    g_signal_query(g_signal_lookup("input-request", G_OBJECT_TYPE(infer)), &query);
    ASSERT_NE(query.signal_id, 0U);
    EXPECT_TRUE(query.signal_flags & G_SIGNAL_ACTION);
    ASSERT_EQ(query.n_params, 1U);
    EXPECT_EQ(query.param_types[0], GST_TYPE_STRUCTURE);
    EXPECT_EQ(query.return_type, GST_TYPE_STRUCTURE);
    g_object_set(infer, "roi", Roi, nullptr);
    g_autofree gchar *before = nullptr;
    g_object_get(infer, "roi", &before, nullptr);
    for (const auto state : {GST_STATE_NULL, GST_STATE_READY}) {
        ASSERT_NE(gst_element_set_state(infer, state), GST_STATE_CHANGE_FAILURE);
        g_autoptr(GstStructure) input = request();
        g_autoptr(GstStructure) response = emit(input);
        g_clear_pointer(&input, gst_structure_free);
        ASSERT_NE(response, nullptr);
        EXPECT_STREQ(gst_structure_get_string(response, "status"), "snapshot");
        EXPECT_STREQ(gst_structure_get_string(response, "value-json"), before);
        EXPECT_STREQ(gst_structure_get_string(response, "producer-id"), "local-name/@region");
        EXPECT_STREQ(gst_structure_get_string(response, "infer-id"), "result-stage");
        gboolean known = TRUE;
        guint width = 1, height = 1;
        ASSERT_TRUE(gst_structure_get_boolean(response, "source-known", &known));
        ASSERT_TRUE(gst_structure_get_uint(response, "source-width", &width));
        ASSERT_TRUE(gst_structure_get_uint(response, "source-height", &height));
        EXPECT_FALSE(known);
        EXPECT_EQ(width, 0U);
        EXPECT_EQ(height, 0U);
    }
}

TEST_F(InputRequestTest, RejectsMalformedNativeRequestsAndRequiresKnownVideo) {
    rejected(nullptr, "invalid-request");
    g_autoptr(GstStructure) input = request();
    gst_structure_set_name(input, "other");
    rejected(input, "invalid-request");
    gst_structure_set_name(input, "opk-input-request");
    gst_structure_set(input, "port", G_TYPE_STRING, "active", nullptr);
    rejected(input, "unsupported-port");
    gst_structure_set(input, "port", G_TYPE_UINT, 1U, nullptr);
    rejected(input, "unsupported-port");
    gst_structure_set(input, "port", G_TYPE_STRING, "roi", "operation", G_TYPE_UINT, 1U, nullptr);
    rejected(input, "invalid-operation");
    gst_structure_set(input, "operation", G_TYPE_STRING, "set", nullptr);
    rejected(input, "missing-value");
    gst_structure_set(input, "value-json", G_TYPE_BOOLEAN, TRUE, nullptr);
    rejected(input, "missing-value");
    for (const auto *const value :
         {"[]",
          "{}",
          "{",
          R"({"x":0,"x":0,"y":0,"width":1,"height":1})",
          R"({"x":0,"y":0,"width":4294967296,"height":1,"units":"pixels"})"}) {
        gst_structure_set(input, "value-json", G_TYPE_STRING, value, nullptr);
        rejected(input, "invalid-value");
    }
    const std::string huge(4097, ' ');
    gst_structure_set(input, "value-json", G_TYPE_STRING, huge.c_str(), nullptr);
    rejected(input, "invalid-value");
    gst_structure_set(input, "value-json", G_TYPE_STRING, Roi, nullptr);
    rejected(input, "source-unavailable");
    gst_structure_set(input, "expected-source-width", G_TYPE_UINT, 65U, nullptr);
    rejected(input, "invalid-source");
    gst_structure_set(input, "expected-source-height", G_TYPE_UINT, 0U, nullptr);
    rejected(input, "invalid-source");
    gst_structure_set(input, "expected-source-height", G_TYPE_UINT64, guint64{4294967296}, nullptr);
    rejected(input, "invalid-source");
    gst_structure_set(input, "expected-source-height", G_TYPE_INT, 47, nullptr);
    rejected(input, "invalid-source");
    gst_structure_set(input, "expected-source-height", G_TYPE_UINT, 47U, nullptr);
    rejected(input, "source-unavailable");
    gst_structure_set(input, "operation", G_TYPE_STRING, "get", nullptr);
    rejected(input, "invalid-request");
    gst_structure_remove_field(input, "value-json");
    rejected(input, "invalid-source");
    gst_structure_remove_fields(input, "expected-source-width", "expected-source-height", nullptr);
    gst_structure_set(input, "signal", G_TYPE_STRING, "active", nullptr);
    rejected(input, "invalid-request");
}

TEST_F(InputRequestTest, LaunchConfiguredRoiIsReadWithoutAnInitialActionWrite) {
    g_autoptr(GError) error = nullptr;
    g_autoptr(GstElement) configured = gst_parse_launch(
        R"(opkinfer roi="{\"x\":0.25,\"y\":0.25,\"width\":0.5,\"height\":0.5}")", &error);
    ASSERT_NE(configured, nullptr) << (error ? error->message : "parse failed");
    ASSERT_EQ(error, nullptr);
    g_autofree gchar *before = nullptr;
    g_object_get(configured, "roi", &before, nullptr);
    ASSERT_STRNE(before, "null");
    g_autoptr(GstStructure) input = request();
    g_autoptr(GstStructure) response = nullptr;
    g_signal_emit_by_name(configured, "input-request", input, &response);
    ASSERT_NE(response, nullptr);
    EXPECT_STREQ(gst_structure_get_string(response, "value-json"), before);
    EXPECT_STREQ(gst_structure_get_string(response, "status"), "snapshot");
}

TEST_F(InputRequestTest, ResetAcknowledgementIsCapturedBeforeConcurrentPropertyWrites) {
    g_autoptr(GstStructure) input = request("set");
    gst_structure_set(input, "value-json", G_TYPE_STRING, "null", nullptr);
    std::atomic_bool stop{false};
    std::atomic_uint writes{0};
    std::thread writer([&] {
        while (!stop.load()) {
            g_object_set(infer, "roi", Roi, nullptr);
            ++writes;
        }
    });
    while (!writes.load())
        std::this_thread::yield();
    for (int index = 0; index < 2000; ++index) {
        g_autoptr(GstStructure) response = emit(input);
        EXPECT_NE(response, nullptr);
        if (response) {
            EXPECT_STREQ(gst_structure_get_string(response, "status"), "accepted");
            EXPECT_STREQ(gst_structure_get_string(response, "value-json"), "null");
        }
    }
    stop = true;
    writer.join();
    EXPECT_GT(writes.load(), 1U);
}

TEST_F(InputRequestTest, ActionNotifiesOnlyValueChangesAfterUnlocking) {
    // Resetting an explicit full frame changes the property, not its effective geometry.
    g_object_set(infer, "roi", R"({"x":0,"y":0,"width":1,"height":1})", nullptr);
    guint notifications = 0;
    const auto handler =
        g_signal_connect(infer,
                         "notify::roi",
                         G_CALLBACK(+[](GObject *const object, GParamSpec *, gpointer data) {
                             g_autofree gchar *value = nullptr;
                             g_object_get(object, "roi", &value, nullptr);
                             EXPECT_STREQ(value, "null");
                             ++*static_cast<guint *>(data);
                         }),
                         &notifications);
    g_autoptr(GstStructure) input = request();
    g_autoptr(GstStructure) snapshot = emit(input);
    ASSERT_NE(snapshot, nullptr);
    EXPECT_EQ(notifications, 0U);
    gst_structure_set(
        input, "operation", G_TYPE_STRING, "set", "value-json", G_TYPE_STRING, Roi, nullptr);
    rejected(input, "source-unavailable");
    EXPECT_EQ(notifications, 0U);
    gst_structure_set(input, "value-json", G_TYPE_STRING, "null", nullptr);
    for (int index = 0; index < 2; ++index) {
        g_autoptr(GstStructure) response = emit(input);
        ASSERT_NE(response, nullptr);
        EXPECT_STREQ(gst_structure_get_string(response, "status"), "accepted");
        EXPECT_STREQ(gst_structure_get_string(response, "value-json"), "null");
        EXPECT_EQ(notifications, 1U);
    }
    g_signal_handler_disconnect(infer, handler);
}
} // namespace
