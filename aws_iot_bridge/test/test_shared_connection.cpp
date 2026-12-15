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

// All nodes in one process share ONE transport (one MQTT connection),
// owned by the connection node and handed out by the registry. The
// transport factory is overridden with a mock so no AWS SDK is involved.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "aws_iot_bridge/actions_bridge_node.hpp"
#include "aws_iot_bridge/parameters_bridge_node.hpp"
#include "aws_iot_bridge/services_bridge_node.hpp"
#include "aws_iot_bridge/topics_bridge_node.hpp"
#include "aws_iot_bridge/diagnostics_reporter_node.hpp"
#include "aws_iot_bridge/connection_node.hpp"
#include "aws_iot_bridge/rosbag_uploader_node.hpp"
#include "aws_iot_bridge/transport/connection_registry.hpp"
#include "aws_iot_bridge/transport/transport_error.hpp"
#include "aws_iot_bridge/transport/transport_factory.hpp"
#include "mock_transport.hpp"

using aws_iot_bridge::ConnectionNode;
using aws_iot_bridge::transport::ConnectionRegistry;
using aws_iot_bridge::transport::MockTransport;
using aws_iot_bridge::transport::Qos;
using ::testing::_;
using ::testing::Invoke;
using ::testing::NiceMock;
using namespace std::chrono_literals;

namespace
{
std::string shadow_topic(const std::string & shadow, const std::string & suffix)
{
  return "$aws/things/robot-7/shadow/name/" + shadow + "/" + suffix;
}
}  // namespace

class SharedConnectionTest : public ::testing::Test
{
protected:
  void SetUp() override
  {
    mock_ = std::make_shared<NiceMock<MockTransport>>();
    ON_CALL(*mock_, publish(_, _, _)).WillByDefault(
      Invoke([this](const std::string & t, const std::string & p, Qos) {
        std::lock_guard<std::mutex> lock(pubs_mutex_);
        pubs_.emplace_back(t, p);
      }));
  }

  // A connection node whose connection is the mock.
  std::shared_ptr<ConnectionNode> make_connection()
  {
    return std::make_shared<ConnectionNode>(
      rclcpp::NodeOptions(), [this](rclcpp::Node *) {
        ++factory_calls_;
        return aws_iot_bridge::transport::Connection{mock_, "robot-7"};
      });
  }

  std::vector<std::pair<std::string, std::string>> publishes_to(const std::string & topic)
  {
    std::lock_guard<std::mutex> lock(pubs_mutex_);
    std::vector<std::pair<std::string, std::string>> out;
    for (const auto & p : pubs_) {
      if (p.first == topic) {
        out.push_back(p);
      }
    }
    return out;
  }

  std::shared_ptr<NiceMock<MockTransport>> mock_;
  int factory_calls_ = 0;
  std::mutex pubs_mutex_;
  std::vector<std::pair<std::string, std::string>> pubs_;
};

// Connection node + all six components in one process -> the transport is created ONCE
// and every component wires itself to that same instance.
TEST_F(SharedConnectionTest, AllComponentsShareOneTransport)
{
  auto connection = make_connection();
  ASSERT_EQ(ConnectionRegistry::get().transport, mock_);
  EXPECT_EQ(ConnectionRegistry::get().thing_name, "robot-7");

  auto topics = std::make_shared<aws_iot_bridge::TopicsBridgeNode>();
  auto params = std::make_shared<aws_iot_bridge::ParametersBridgeNode>();
  auto services = std::make_shared<aws_iot_bridge::ServicesBridgeNode>();
  auto actions = std::make_shared<aws_iot_bridge::ActionsBridgeNode>();
  auto uploader = std::make_shared<aws_iot_bridge::RosbagUploaderNode>();
  auto diagnostics = std::make_shared<aws_iot_bridge::DiagnosticsReporterNode>();

  EXPECT_EQ(factory_calls_, 1);
  // Without an allowlists file only the diagnostics reporter has a shadow
  // client: it subscribes to the five `+` reply filters on the shared transport.
  for (const char * suffix : {"get/accepted", "get/rejected", "update/accepted",
      "update/delta", "update/rejected"})
  {
    EXPECT_EQ(mock_->subscription_count(shadow_topic("+", suffix)), 1u) << suffix;
  }
  // The actions bridge subscribes to Jobs at start.
  EXPECT_TRUE(mock_->has_subscription("$aws/things/robot-7/jobs/notify-next"));
  // Services bridge + uploader share ONE Commands request subscription.
  EXPECT_EQ(
    mock_->subscription_count("$aws/commands/things/robot-7/executions/+/request/json"), 1u);
  // Every node runs in the aws_iot_bridge namespace, so names and log tags all
  // carry the package prefix (and --log-level aws_iot_bridge:=... covers them).
  const std::vector<std::pair<rclcpp::Node *, std::string>> expected = {
    {connection.get(), "connection"},
    {topics.get(), "topics_bridge"},
    {params.get(), "parameters_bridge"},
    {services.get(), "services_bridge"},
    {actions.get(), "actions_bridge"},
    {uploader.get(), "rosbag_uploader"},
    {diagnostics.get(), "diagnostics_reporter"},
  };
  for (const auto & [node, name] : expected) {
    EXPECT_EQ(std::string(node->get_fully_qualified_name()), "/aws_iot_bridge/" + name);
    EXPECT_EQ(std::string(node->get_logger().get_name()), "aws_iot_bridge." + name);
  }

  // Tear down: every node removes its subscriptions; the registry empties.
  topics.reset();
  params.reset();
  services.reset();
  actions.reset();
  uploader.reset();
  diagnostics.reset();
  EXPECT_EQ(mock_->total_subscriptions(), 0u);
  connection.reset();
  mock_.reset();
  EXPECT_FALSE(ConnectionRegistry::get());
}

// The connection node must be loaded first: every other node fails fast, with a message
// that says what to do, when no connection has been registered.
TEST_F(SharedConnectionTest, ComponentWithoutConnectionNodeThrowsClearError)
{
  EXPECT_FALSE(ConnectionRegistry::get());
  try {
    auto topics = std::make_shared<aws_iot_bridge::TopicsBridgeNode>();
    FAIL() << "expected the node to refuse to start without a connection node";
  } catch (const std::runtime_error & e) {
    EXPECT_NE(std::string(e.what()).find("ConnectionNode"), std::string::npos) << e.what();
  }
  EXPECT_EQ(factory_calls_, 0);

  // Once the connection node is up, the same node constructs fine.
  auto connection = make_connection();
  EXPECT_NO_THROW(std::make_shared<aws_iot_bridge::TopicsBridgeNode>());
  EXPECT_EQ(factory_calls_, 1);
}

// One connection per process: a second connection node is refused while the
// first connection is in use, even by nodes that outlive the connection node,
// and allowed once nothing uses it.
TEST_F(SharedConnectionTest, SecondConnectionIsRefusedWhileTheFirstIsInUse)
{
  auto first = make_connection();
  try {
    make_connection();
    FAIL() << "a second connection node started";
  } catch (const aws_iot_bridge::transport::TransportError & e) {
    EXPECT_THAT(e.what(), ::testing::HasSubstr("already has an AWS IoT connection"));
  }
  EXPECT_EQ(factory_calls_, 1);
  EXPECT_EQ(ConnectionRegistry::get().transport, mock_) << "the first connection was replaced";

  first.reset();
  EXPECT_THROW(
    make_connection(), aws_iot_bridge::transport::TransportError) <<
    "refused while the first transport is still held (here by the test)";

  mock_ = std::make_shared<NiceMock<MockTransport>>();  // the first one is gone
  EXPECT_NO_THROW(make_connection());
  EXPECT_EQ(factory_calls_, 2);
}

// Co-located services bridge + uploader on one connection: each execution is
// answered exactly once, by the node that owns that command.
TEST_F(SharedConnectionTest, CoLocatedCommandNodesAnswerEachExecutionOnce)
{
  auto connection = make_connection();
  auto services = std::make_shared<aws_iot_bridge::ServicesBridgeNode>();
  auto uploader = std::make_shared<aws_iot_bridge::RosbagUploaderNode>();

  const std::string base = "$aws/commands/things/robot-7/executions/";
  // Without an allowlists file the services bridge allowlists nothing.
  mock_->deliver(
    base + "up-1/request/json",
    R"({"ros_service":"/aws_iot_bridge/rosbag_uploader/snapshot_and_upload",
        "request":{"recorder_node":"/nobody",
                   "s3_presigned_url":"https://b.s3.amazonaws.com/x?X-Amz-Signature=a"}})");
  mock_->deliver(base + "svc-1/request/json", R"({"ros_service":"/not_allowlisted"})");

  rclcpp::executors::SingleThreadedExecutor exec;
  exec.add_node(connection);
  exec.add_node(services);
  exec.add_node(uploader);
  auto deadline = std::chrono::steady_clock::now() + 2s;
  while (std::chrono::steady_clock::now() < deadline &&
    (publishes_to(base + "up-1/response/json").empty() ||
    publishes_to(base + "svc-1/response/json").empty()))
  {
    exec.spin_some();
    std::this_thread::sleep_for(5ms);
  }
  exec.spin_some();

  const auto up = publishes_to(base + "up-1/response/json");
  const auto svc = publishes_to(base + "svc-1/response/json");
  ASSERT_EQ(up.size(), 1u);
  ASSERT_EQ(svc.size(), 1u);
  // Uploader handled its command (it has no bag directories -> INVALID_REQUEST)...
  EXPECT_NE(up[0].second.find("INVALID_REQUEST"), std::string::npos) << up[0].second;
  EXPECT_NE(up[0].second.find("has no bag_directories"), std::string::npos) << up[0].second;
  // ...and the services bridge handled the other one.
  EXPECT_NE(svc[0].second.find("NOT_ALLOWLISTED"), std::string::npos) << svc[0].second;
}
