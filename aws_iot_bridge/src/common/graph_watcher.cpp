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

#include "aws_iot_bridge/common/graph_watcher.hpp"

#include <chrono>
#include <exception>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace aws_iot_bridge
{
namespace common
{

/// The thread that waits for graph changes for every watcher of a context.
class GraphWatcher::Hub
{
public:
  /// The hub of \p node's context, made if there is none.
  static std::shared_ptr<Hub> of(rclcpp::Node * node)
  {
    static std::mutex mutex;
    static std::map<
      std::weak_ptr<rclcpp::Context>, std::weak_ptr<Hub>,
      std::owner_less<std::weak_ptr<rclcpp::Context>>> hubs;
    const auto context = node->get_node_base_interface()->get_context();
    std::lock_guard<std::mutex> lock(mutex);
    for (auto it = hubs.begin(); it != hubs.end(); ) {
      it = it->second.expired() ? hubs.erase(it) : std::next(it);
    }
    auto & slot = hubs[context];
    auto hub = slot.lock();
    if (!hub) {
      hub = std::shared_ptr<Hub>(new Hub(context, node->get_namespace()));
      slot = hub;
    }
    return hub;
  }

  ~Hub()
  {
    stopped_ = true;
    graph_->notify_graph_change();  // wakes the thread
    thread_.join();
  }

  Hub(const Hub &) = delete;
  Hub & operator=(const Hub &) = delete;

  /// \p notify is called on the hub's thread on every graph change: it must
  /// only hand the change on.
  std::uint64_t add(std::function<void()> notify)
  {
    std::lock_guard<std::mutex> lock(mutex_);
    watchers_[++last_id_] = std::move(notify);
    return last_id_;
  }

  void remove(std::uint64_t id)
  {
    std::lock_guard<std::mutex> lock(mutex_);
    watchers_.erase(id);
  }

private:
  Hub(const rclcpp::Context::SharedPtr & context, const std::string & ns)
  : node_(std::make_shared<rclcpp::Node>(
        "graph_watcher", ns,
        rclcpp::NodeOptions()
        .context(context)
        .use_global_arguments(false)
        .start_parameter_services(false)
        .start_parameter_event_publisher(false)
        .enable_rosout(false))),
    graph_(node_->get_node_graph_interface())
  {
    // The event exists before the thread runs, so no change after this is missed.
    event_ = graph_->get_graph_event();
    thread_ = std::thread([this, context]() {run(context);});
  }

  void run(const rclcpp::Context::SharedPtr & context)
  {
    while (!stopped_ && rclcpp::ok(context)) {
      // An exception leaving this thread would end the process (std::terminate).
      try {
        wait_and_notify();
      } catch (const std::exception & e) {
        RCLCPP_ERROR(node_->get_logger(), "watching the ROS graph: %s", e.what());
        std::this_thread::sleep_for(std::chrono::seconds(1));
      } catch (...) {
        RCLCPP_ERROR(node_->get_logger(), "watching the ROS graph: non-std exception");
        std::this_thread::sleep_for(std::chrono::seconds(1));
      }
    }
  }

  void wait_and_notify()
  {
    // Returns on a graph change, at shutdown, or after the (long) timeout.
    graph_->wait_for_graph_change(event_, std::chrono::hours(1));
    if (stopped_ || !event_->check_and_clear()) {
      return;
    }
    std::vector<std::function<void()>> notifies;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      for (const auto & watcher : watchers_) {
        notifies.push_back(watcher.second);
      }
    }
    for (const auto & notify : notifies) {
      notify();
    }
  }

  rclcpp::Node::SharedPtr node_;
  rclcpp::node_interfaces::NodeGraphInterface::SharedPtr graph_;
  rclcpp::Event::SharedPtr event_;
  std::atomic<bool> stopped_{false};
  std::mutex mutex_;
  std::map<std::uint64_t, std::function<void()>> watchers_;
  std::uint64_t last_id_ = 0;
  std::thread thread_;
};

GraphWatcher::GraphWatcher(
  rclcpp::Node * node, std::weak_ptr<ExecutorQueue> queue, std::function<void()> on_change)
: hub_(Hub::of(node)), state_(std::make_shared<State>())
{
  state_->on_change = std::move(on_change);
  // Captures the state, not this: the hub may call it while this is destroyed.
  id_ = hub_->add(
    [state = state_, queue = std::move(queue)]() {
      if (state->stopped || state->posted.exchange(true)) {
        return;  // stopped, or the queued call will see this change too
      }
      if (auto q = queue.lock()) {
        q->post(
          [state]() {
            state->posted = false;
            if (!state->stopped) {
              state->on_change();
            }
          });
      }
    });
}

GraphWatcher::~GraphWatcher()
{
  state_->stopped = true;
  hub_->remove(id_);
}

}  // namespace common
}  // namespace aws_iot_bridge
