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

#ifndef AWS_IOT_BRIDGE__COMMON__GRAPH_WATCHER_HPP_
#define AWS_IOT_BRIDGE__COMMON__GRAPH_WATCHER_HPP_

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>

#include "aws_iot_bridge/common/executor_queue.hpp"
#include "rclcpp/rclcpp.hpp"

namespace aws_iot_bridge
{
namespace common
{

/// Calls a function on the node's executor thread after the ROS graph changes
/// (nodes, topics, services or actions appearing or going), so the node can
/// look again at what it waits for instead of polling. Changes that come while
/// a call is still queued are covered by it. Nothing is said about what
/// changed.
///
/// rclcpp wakes only one of the nodes of a process that wait for graph changes
/// (the graph guard condition is shared by all of them), so the watchers of a
/// process share one thread, which waits on the graph through a helper node of
/// its own (`graph_watcher`, in the namespace of the first node that watches;
/// it has no parameter services, parameter events or rosout publisher) and
/// notifies each watcher. The thread and node exist while any watcher does.
class GraphWatcher
{
public:
  GraphWatcher(
    rclcpp::Node * node, std::weak_ptr<ExecutorQueue> queue, std::function<void()> on_change);
  /// A call already queued does nothing.
  ~GraphWatcher();

  GraphWatcher(const GraphWatcher &) = delete;
  GraphWatcher & operator=(const GraphWatcher &) = delete;

private:
  class Hub;

  struct State
  {
    std::function<void()> on_change;
    std::atomic<bool> posted{false};  ///< a call is queued
    std::atomic<bool> stopped{false};
  };

  std::shared_ptr<Hub> hub_;
  std::uint64_t id_ = 0;
  std::shared_ptr<State> state_;
};

}  // namespace common
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__COMMON__GRAPH_WATCHER_HPP_
