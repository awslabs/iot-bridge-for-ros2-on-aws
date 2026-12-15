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

#ifndef AWS_IOT_BRIDGE__COMMON__EXECUTOR_QUEUE_HPP_
#define AWS_IOT_BRIDGE__COMMON__EXECUTOR_QUEUE_HPP_

#include <deque>
#include <functional>
#include <memory>
#include <mutex>

#include "rclcpp/rclcpp.hpp"

namespace aws_iot_bridge
{
namespace common
{

/// Hands work from the transport thread to a node's ROS executor thread.
///
/// Transport callbacks must not block or touch node state (they share one
/// connection thread across every node in the process). They post() a closure
/// here, which wakes the node's executor at once: the queue is drained FIFO on
/// the executor thread (in the node's default callback group), so all
/// ROS-entity creation and bridge-state mutation is single-threaded.
/// Exceptions from a closure are logged, not propagated, so one bad message
/// cannot end the executor's spin for every co-located node.
class ExecutorQueue
{
public:
  using SharedPtr = std::shared_ptr<ExecutorQueue>;
  using Work = std::function<void()>;

  explicit ExecutorQueue(rclcpp::Node * node);
  ~ExecutorQueue();

  ExecutorQueue(const ExecutorQueue &) = delete;
  ExecutorQueue & operator=(const ExecutorQueue &) = delete;

  /// Thread-safe. Enqueue \p work to run on the executor thread.
  void post(Work work);

  /// Run everything currently queued. The node's executor calls it when woken by
  /// post(); it is public so tests can run the queue without spinning.
  void drain();

private:
  class Waker;

  rclcpp::Logger logger_;
  rclcpp::node_interfaces::NodeWaitablesInterface::SharedPtr waitables_;
  std::shared_ptr<Waker> waker_;
  mutable std::mutex mutex_;
  std::deque<Work> queue_;
};

}  // namespace common
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__COMMON__EXECUTOR_QUEUE_HPP_
