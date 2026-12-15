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

#include <gtest/gtest.h>

#include <chrono>
#include <memory>
#include <thread>
#include <vector>

#include "aws_iot_bridge/transport/connection_status_publisher.hpp"
#include "rclcpp/rclcpp.hpp"
#include "std_msgs/msg/bool.hpp"

using aws_iot_bridge::transport::ConnectionStatusPublisher;
using namespace std::chrono_literals;

class ConnectionStatusPublisherTest : public ::testing::Test
{
protected:
  // Spin node briefly so pub/sub matching and delivery complete.
  static void spin_for(rclcpp::Node::SharedPtr node, std::chrono::milliseconds d)
  {
    rclcpp::executors::SingleThreadedExecutor exec;
    exec.add_node(node);
    auto end = std::chrono::steady_clock::now() + d;
    while (std::chrono::steady_clock::now() < end) {
      exec.spin_some();
      std::this_thread::sleep_for(5ms);
    }
  }
};

// A subscriber that joins AFTER the publisher has published must still receive
// the current value, because the topic is latched (transient_local).
TEST_F(ConnectionStatusPublisherTest, LatchedValueReachesLateSubscriber)
{
  auto node = std::make_shared<rclcpp::Node>("aws_iot_bridge");
  ConnectionStatusPublisher status(node.get(), /*initial=*/true);

  // Subscriber created after construction, with matching latched QoS.
  std::vector<bool> received;
  rclcpp::QoS qos(rclcpp::KeepLast(1));
  qos.transient_local().reliable();
  auto sub = node->create_subscription<std_msgs::msg::Bool>(
    ConnectionStatusPublisher::kTopic, qos,
    [&received](std_msgs::msg::Bool::ConstSharedPtr msg) {received.push_back(msg->data);});

  spin_for(node, 500ms);

  ASSERT_FALSE(received.empty()) << "late subscriber received nothing";
  EXPECT_TRUE(received.back()) << "latched initial value should be true";
}

// The topic is namespace-relative: it resolves next to the connection node,
// and follows a pushed robot namespace.
TEST_F(ConnectionStatusPublisherTest, TopicResolvesInNodeNamespace)
{
  EXPECT_STREQ(ConnectionStatusPublisher::kTopic, "connected");

  auto node = std::make_shared<rclcpp::Node>("connection", "aws_iot_bridge");
  ConnectionStatusPublisher status(node.get());
  EXPECT_EQ(node->count_publishers("/aws_iot_bridge/connected"), 1u);

  auto nested = std::make_shared<rclcpp::Node>("connection", "/robot1/aws_iot_bridge");
  ConnectionStatusPublisher nested_status(nested.get());
  EXPECT_EQ(nested->count_publishers("/robot1/aws_iot_bridge/connected"), 1u);
}

// set() with an unchanged value does not publish; a changed value does.
TEST_F(ConnectionStatusPublisherTest, PublishesOnlyOnTransition)
{
  auto node = std::make_shared<rclcpp::Node>("aws_iot_bridge");
  ConnectionStatusPublisher status(node.get(), /*initial=*/false);

  std::vector<bool> received;
  // Volatile: only live publishes are counted, never a latched redelivery.
  rclcpp::QoS qos(rclcpp::KeepLast(10));
  qos.durability_volatile().reliable();
  auto sub = node->create_subscription<std_msgs::msg::Bool>(
    ConnectionStatusPublisher::kTopic, qos,
    [&received](std_msgs::msg::Bool::ConstSharedPtr msg) {received.push_back(msg->data);});

  // Let the volatile subscriber finish matching BEFORE any transition, so we
  // don't miss the first live publish and don't pick up a latched sample.
  spin_for(node, 300ms);
  const size_t before = received.size();

  status.set(false);      // unchanged -> no publish
  spin_for(node, 100ms);
  status.set(true);       // transition -> publish
  spin_for(node, 150ms);
  status.set(true);       // unchanged -> no publish
  spin_for(node, 100ms);
  status.set(false);      // transition -> publish
  spin_for(node, 300ms);

  // The two no-op set() calls must contribute nothing, so exactly the two real
  // transitions (true, then false) are published live after matching.
  size_t after_count = received.size() - before;
  ASSERT_GE(received.size(), 2u);
  EXPECT_TRUE(received[received.size() - 2]) <<
    "second-to-last live publish is the true transition";
  EXPECT_FALSE(received[received.size() - 1]) << "last live publish is the false transition";
  EXPECT_EQ(after_count, 2u) << "exactly two transitions published; no-op sets must not publish";
  EXPECT_FALSE(status.connected());
}
