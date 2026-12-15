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

#include "aws_iot_bridge/common/executor_queue.hpp"

#include <deque>
#include <exception>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace aws_iot_bridge
{
namespace common
{

/// A waitable that is ready once triggered: wakes the executor, which then
/// runs on_ready on its own thread.
class ExecutorQueue::Waker : public rclcpp::Waitable
{
public:
  Waker(rclcpp::Context::SharedPtr context, std::function<void()> on_ready)
  : guard_(std::make_shared<rclcpp::GuardCondition>(std::move(context))),
    on_ready_(std::move(on_ready))
  {
  }

  /// Thread-safe.
  void trigger() {guard_->trigger();}

  size_t get_number_of_ready_guard_conditions() override {return 1;}

  // Added as an rcl guard condition: rclcpp::GuardCondition::add_to_wait_set()
  // binds it to the first wait set it joins, so the node could never move to
  // another executor.
  void add_to_wait_set(rcl_wait_set_t & wait_set) override
  {
    const rcl_ret_t ret =
      rcl_wait_set_add_guard_condition(&wait_set, &guard_->get_rcl_guard_condition(), nullptr);
    if (ret != RCL_RET_OK) {
      rclcpp::exceptions::throw_from_rcl_error(ret, "failed to add the queue's guard condition");
    }
  }

  bool is_ready(const rcl_wait_set_t & wait_set) override
  {
    for (size_t i = 0; i < wait_set.size_of_guard_conditions; ++i) {
      if (wait_set.guard_conditions[i] == &guard_->get_rcl_guard_condition()) {
        return true;
      }
    }
    return false;
  }

  std::shared_ptr<void> take_data() override {return nullptr;}
  std::shared_ptr<void> take_data_by_entity_id(size_t) override {return nullptr;}

  void execute(const std::shared_ptr<void> &) override {on_ready_();}

  // For executors that are told an entity is ready instead of waiting on it
  // (e.g. the events executor).
  void set_on_ready_callback(std::function<void(size_t, int)> callback) override
  {
    guard_->set_on_trigger_callback(
      [callback](size_t count) {callback(count, 0);});
  }
  void clear_on_ready_callback() override {guard_->set_on_trigger_callback(nullptr);}

  // No timers. Pure virtual in Lyrical's Waitable, absent from Jazzy's, so
  // not marked override.
  std::vector<std::shared_ptr<rclcpp::TimerBase>> get_timers() const {return {};}

private:
  std::shared_ptr<rclcpp::GuardCondition> guard_;
  std::function<void()> on_ready_;
};

ExecutorQueue::ExecutorQueue(rclcpp::Node * node)
: logger_(node->get_logger()),
  waitables_(node->get_node_waitables_interface()),
  waker_(std::make_shared<Waker>(
      node->get_node_base_interface()->get_context(), [this]() {drain();}))
{
  waitables_->add_waitable(waker_, nullptr);  // the node's default callback group
}

ExecutorQueue::~ExecutorQueue()
{
  waitables_->remove_waitable(waker_, nullptr);
}

void ExecutorQueue::post(Work work)
{
  {
    std::lock_guard<std::mutex> lock(mutex_);
    queue_.push_back(std::move(work));
  }
  waker_->trigger();
}

void ExecutorQueue::drain()
{
  std::deque<Work> batch;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    batch.swap(queue_);
  }
  for (auto & work : batch) {
    try {
      work();
    } catch (const std::exception & e) {
      RCLCPP_ERROR(logger_, "unhandled exception in deferred work: %s", e.what());
    } catch (...) {
      RCLCPP_ERROR(logger_, "unhandled non-std exception in deferred work");
    }
  }
}

}  // namespace common
}  // namespace aws_iot_bridge
