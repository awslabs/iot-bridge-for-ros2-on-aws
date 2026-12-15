// Copyright 2026 Amazon.com, Inc. or its affiliates. All Rights Reserved.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "aws_iot_bridge/common/json_util.hpp"
#include "aws_iot_bridge/common/shadow_client.hpp"
#include "aws_iot_bridge/diagnostics_reporter_node.hpp"
#include "aws_iot_bridge/transport/transport_error.hpp"
#include "diagnostic_msgs/msg/diagnostic_array.hpp"
#include "diagnostic_msgs/msg/diagnostic_status.hpp"
#include "json/json.h"
#include "mock_transport.hpp"

using aws_iot_bridge::DiagnosticsReporterNode;
using aws_iot_bridge::transport::MockTransport;
using aws_iot_bridge::transport::Qos;
using aws_iot_bridge::transport::TransportError;
using diagnostic_msgs::msg::DiagnosticArray;
using diagnostic_msgs::msg::DiagnosticStatus;
using ::testing::_;
using ::testing::Invoke;
using ::testing::NiceMock;
using namespace std::chrono_literals;

// What is reported and when is tested in test_diagnostics_reporter_runner;
// these test the node's wiring: /diagnostics into the runner, the timer that
// ticks it at its deadlines, and the shadow it reports to.
class DiagnosticsReporterNodeTest : public ::testing::Test
{
protected:
  static constexpr const char * kUpdate =
    "$aws/things/robot-1/shadow/name/aws_iot_bridge_diagnostics/update";

  DiagnosticsReporterNodeTest()
  {
    ON_CALL(*mock_, publish(_, _, _)).WillByDefault(
      Invoke([this](const std::string & topic, const std::string & payload, Qos) {
        if (topic != kUpdate) {
          return;
        }
        if (failures_ > 0) {
          --failures_;
          throw TransportError("cannot submit");
        }
        {
          std::lock_guard<std::mutex> lock(mutex_);
          updates_.push_back(payload);
        }
        // As AWS does: an update with a client token is answered on
        // update/accepted with that token.
        const std::string token = aws_iot_bridge::common::ShadowClient::client_token_of(payload);
        if (auto_accept_ && !token.empty()) {
          mock_->deliver(
            std::string(kUpdate) + "/accepted", R"({"clientToken":")" + token + "\"}");
        }
      }));
    node_ = std::make_shared<DiagnosticsReporterNode>(mock_, "robot-1", rclcpp::NodeOptions(),
      50ms, 50ms);
    peer_ = std::make_shared<rclcpp::Node>("robot_diagnostics");
    pub_ = peer_->create_publisher<DiagnosticArray>("/diagnostics", 10);
    exec_.add_node(node_);
    exec_.add_node(peer_);
  }

  bool spin_until(const std::function<bool()> & done, std::chrono::milliseconds budget = 5s)
  {
    const auto end = std::chrono::steady_clock::now() + budget;
    while (!done() && std::chrono::steady_clock::now() < end) {
      exec_.spin_some();
      std::this_thread::sleep_for(2ms);
    }
    return done();
  }

  // Publishes a WARN on /diagnostics once the node's subscription has matched, so the
  // node receives it.
  bool publish_warning()
  {
    if (!spin_until([this]() {return pub_->get_subscription_count() > 0;})) {
      return false;
    }
    DiagnosticArray msg;
    DiagnosticStatus status;
    status.name = "battery";
    status.level = DiagnosticStatus::WARN;
    status.message = "low";
    msg.status.push_back(status);
    pub_->publish(msg);
    return true;
  }

  // True once an update to the shadow has mentioned \p text.
  bool reported(const std::string & text)
  {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto & update : updates_) {
      if (update.find(text) != std::string::npos) {
        return true;
      }
    }
    return false;
  }

  size_t updates()
  {
    std::lock_guard<std::mutex> lock(mutex_);
    return updates_.size();
  }

  std::shared_ptr<NiceMock<MockTransport>> mock_ = std::make_shared<NiceMock<MockTransport>>();
  std::mutex mutex_;
  std::vector<std::string> updates_;
  std::atomic<int> failures_{0};
  std::atomic<bool> auto_accept_{true};
  std::shared_ptr<DiagnosticsReporterNode> node_;
  std::shared_ptr<rclcpp::Node> peer_;
  rclcpp::Publisher<DiagnosticArray>::SharedPtr pub_;
  rclcpp::executors::SingleThreadedExecutor exec_;
};

// /diagnostics reaches the runner, and its report reaches the diagnostics
// shadow (in the form the shadow service takes) once the (here 50 ms) wait
// before the first report has passed and AWS has accepted the start-up delete
// (whose client token comes back on update/accepted).
TEST_F(DiagnosticsReporterNodeTest, ReportReachesTheShadowAfterTheDeleteIsAccepted)
{
  auto_accept_ = false;
  ASSERT_TRUE(publish_warning());
  ASSERT_TRUE(spin_until([this]() {return updates() >= 1;}));
  Json::Value doc;
  std::string error;
  std::string token;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    ASSERT_TRUE(aws_iot_bridge::common::parse_json(updates_[0], doc, error));
    EXPECT_TRUE(doc["state"]["reported"]["components"].isNull());  // the start-up delete
    token = doc["clientToken"].asString();
  }
  ASSERT_FALSE(token.empty());
  spin_until([]() {return false;}, 30ms);
  EXPECT_EQ(updates(), 1u) << "no report before the delete is accepted";

  mock_->deliver(
    "$aws/things/robot-1/shadow/name/aws_iot_bridge_diagnostics/update/accepted",
    R"({"state":{"reported":{"components":null}},"version":2,"clientToken":")" + token + "\"}");
  ASSERT_TRUE(spin_until([this]() {return updates() >= 2;}));
  std::lock_guard<std::mutex> lock(mutex_);
  ASSERT_TRUE(aws_iot_bridge::common::parse_json(updates_[1], doc, error));
  EXPECT_EQ(doc["state"]["reported"]["overall"].asString(), "WARN");
  EXPECT_EQ(doc["state"]["reported"]["components"]["battery"]["message"].asString(), "low");
}

// A publish that fails must not leave the timer callback, or it would end the
// executor (and so every bridge node in the process).
TEST_F(DiagnosticsReporterNodeTest, FailingPublishDoesNotEndTheExecutorAndIsRetried)
{
  failures_ = 1;
  ASSERT_TRUE(publish_warning());
  bool reported = false;
  EXPECT_NO_THROW(reported = spin_until([this]() {return updates() >= 2;}));
  EXPECT_TRUE(reported);
  EXPECT_EQ(failures_, 0);
}
