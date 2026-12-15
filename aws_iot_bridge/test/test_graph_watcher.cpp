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
#include <functional>
#include <algorithm>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "aws_iot_bridge/common/executor_queue.hpp"
#include "aws_iot_bridge/common/graph_watcher.hpp"
#include "rclcpp/rclcpp.hpp"
#include "std_msgs/msg/string.hpp"

using aws_iot_bridge::common::ExecutorQueue;
using aws_iot_bridge::common::GraphWatcher;
using namespace std::chrono_literals;

// The ROS graph is real, so these wait (bounded) for discovery.
class GraphWatcherTest : public ::testing::Test
{
protected:
  GraphWatcherTest()
  {
    exec_.add_node(node_);
  }

  bool spin_until(const std::function<bool()> & done, std::chrono::milliseconds budget = 5s)
  {
    const auto end = std::chrono::steady_clock::now() + budget;
    while (std::chrono::steady_clock::now() < end && !done()) {
      exec_.spin_some();
      std::this_thread::sleep_for(1ms);
    }
    return done();
  }

  std::shared_ptr<rclcpp::Node> node_ = std::make_shared<rclcpp::Node>("graph_watcher_test");
  std::shared_ptr<ExecutorQueue> queue_ = std::make_shared<ExecutorQueue>(node_.get());
  rclcpp::executors::SingleThreadedExecutor exec_;
};

TEST_F(GraphWatcherTest, ANewPublisherIsAChangeSeenOnTheExecutor)
{
  int changes = 0;
  std::thread::id ran_on;
  GraphWatcher watcher(
    node_.get(), queue_, [&]() {
      ++changes;
      ran_on = std::this_thread::get_id();
    });
  spin_until([] {return false;}, 100ms);
  changes = 0;

  auto other = std::make_shared<rclcpp::Node>("graph_watcher_peer");
  auto pub = other->create_publisher<std_msgs::msg::String>("graph_watcher_topic", 1);
  EXPECT_TRUE(spin_until([&] {return changes > 0;}));
  EXPECT_EQ(ran_on, std::this_thread::get_id());
}

// rclcpp's graph guard condition is shared by every node in a process, and only
// one node waiting on its graph event is woken by a change. The bridge nodes
// share a process, so each of their watchers must still hear every change.
TEST_F(GraphWatcherTest, EveryWatcherInTheProcessHearsAChange)
{
  constexpr int kWatchers = 4;
  std::vector<std::shared_ptr<rclcpp::Node>> nodes;
  std::vector<std::shared_ptr<ExecutorQueue>> queues;
  std::vector<std::unique_ptr<GraphWatcher>> watchers;
  std::vector<int> changes(kWatchers, 0);
  for (int i = 0; i < kWatchers; ++i) {
    nodes.push_back(std::make_shared<rclcpp::Node>("graph_watcher_many_" + std::to_string(i)));
    exec_.add_node(nodes.back());
    queues.push_back(std::make_shared<ExecutorQueue>(nodes.back().get()));
    watchers.push_back(
      std::make_unique<GraphWatcher>(nodes.back().get(), queues.back(), [&changes, i]() {
        ++changes[i];
        }));
  }
  spin_until([] {return false;}, 200ms);
  std::fill(changes.begin(), changes.end(), 0);

  auto other = std::make_shared<rclcpp::Node>("graph_watcher_many_peer");
  auto pub = other->create_publisher<std_msgs::msg::String>("graph_watcher_many_topic", 1);
  for (int i = 0; i < kWatchers; ++i) {
    EXPECT_TRUE(spin_until([&] {return changes[i] > 0;})) << "watcher " << i << " heard nothing";
  }
}

TEST_F(GraphWatcherTest, ChangesWhileACallIsQueuedAreCoveredByIt)
{
  int changes = 0;
  GraphWatcher watcher(node_.get(), queue_, [&]() {++changes;});
  std::this_thread::sleep_for(50ms);  // the thread is waiting
  auto other = std::make_shared<rclcpp::Node>("graph_watcher_burst");
  std::vector<rclcpp::Publisher<std_msgs::msg::String>::SharedPtr> pubs;
  for (int i = 0; i < 5; ++i) {
    pubs.push_back(
      other->create_publisher<std_msgs::msg::String>("burst_" + std::to_string(i), 1));
  }
  std::this_thread::sleep_for(200ms);  // all changes noticed, none run yet
  queue_->drain();
  EXPECT_EQ(changes, 1);
}

TEST_F(GraphWatcherTest, NothingIsCalledOnceDestroyed)
{
  int changes = 0;
  {
    GraphWatcher watcher(node_.get(), queue_, [&]() {++changes;});
    auto other = std::make_shared<rclcpp::Node>("graph_watcher_late");
    std::this_thread::sleep_for(100ms);
  }
  queue_->drain();
  EXPECT_EQ(changes, 0);
}
