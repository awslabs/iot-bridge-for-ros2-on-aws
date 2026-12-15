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
#include <future>
#include <memory>
#include <stdexcept>
#include <thread>
#include <vector>

#include "aws_iot_bridge/common/executor_queue.hpp"
#include "rclcpp/rclcpp.hpp"

using aws_iot_bridge::common::ExecutorQueue;
using namespace std::chrono_literals;

class ExecutorQueueTest : public ::testing::Test
{
protected:
  std::shared_ptr<rclcpp::Node> node_ = std::make_shared<rclcpp::Node>("executor_queue_test");
};

TEST_F(ExecutorQueueTest, WorkRunsInTheOrderPostedWhenDrained)
{
  ExecutorQueue queue(node_.get());
  std::vector<int> ran;
  queue.post([&]() {ran.push_back(1);});
  queue.post([&]() {ran.push_back(2);});
  EXPECT_TRUE(ran.empty());
  queue.drain();
  EXPECT_EQ(ran, (std::vector<int>{1, 2}));
}

// Work posted while draining runs at the next drain, not in this one.
TEST_F(ExecutorQueueTest, WorkPostedWhileDrainingWaitsForTheNextDrain)
{
  ExecutorQueue queue(node_.get());
  int later = 0;
  queue.post([&]() {queue.post([&]() {++later;});});
  queue.drain();
  EXPECT_EQ(later, 0);
  queue.drain();
  EXPECT_EQ(later, 1);
}

// An exception in one item must not reach the executor (it would end spin()
// for every node in the process) nor stop the items after it.
TEST_F(ExecutorQueueTest, ExceptionsInWorkAreContained)
{
  ExecutorQueue queue(node_.get());
  int after = 0;
  queue.post([]() {throw std::runtime_error("boom");});
  queue.post([]() {throw 42;});
  queue.post([&]() {++after;});
  EXPECT_NO_THROW(queue.drain());
  EXPECT_EQ(after, 1);
}

// Posting wakes the node's executor: the work runs at its next spin, without
// waiting for a timer.
TEST_F(ExecutorQueueTest, PostWakesTheExecutor)
{
  ExecutorQueue queue(node_.get());
  rclcpp::executors::SingleThreadedExecutor exec;
  exec.add_node(node_);
  exec.spin_some();
  bool ran = false;
  queue.post([&]() {ran = true;});
  exec.spin_some();
  EXPECT_TRUE(ran);
}

// The transport posts from its own thread while the executor is blocked
// waiting for work.
TEST_F(ExecutorQueueTest, WorkPostedFromAnotherThreadWakesAWaitingExecutor)
{
  ExecutorQueue queue(node_.get());
  for (const bool multi_threaded : {false, true}) {
    std::shared_ptr<rclcpp::Executor> exec;
    if (multi_threaded) {
      exec = std::make_shared<rclcpp::executors::MultiThreadedExecutor>();
    } else {
      exec = std::make_shared<rclcpp::executors::SingleThreadedExecutor>();
    }
    exec->add_node(node_);
    std::thread spinner([&]() {exec->spin();});

    for (int i = 0; i < 3; ++i) {
      std::promise<std::thread::id> ran;
      std::thread([&]() {
          queue.post([&]() {ran.set_value(std::this_thread::get_id());});
        }).join();
      auto done = ran.get_future();
      ASSERT_EQ(done.wait_for(5s), std::future_status::ready)
        << (multi_threaded ? "multi" : "single") << "-threaded, post " << i;
    }
    exec->cancel();
    spinner.join();
    exec->remove_node(node_);
  }
}

// Once the queue is gone, the executor no longer runs it.
TEST_F(ExecutorQueueTest, DestroyedQueueIsNoLongerRun)
{
  rclcpp::executors::SingleThreadedExecutor exec;
  exec.add_node(node_);
  int ran = 0;
  {
    ExecutorQueue queue(node_.get());
    queue.post([&]() {++ran;});
  }
  EXPECT_NO_THROW(exec.spin_some());
  EXPECT_EQ(ran, 0);
}
