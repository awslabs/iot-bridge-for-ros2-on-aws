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

#include "aws_iot_bridge/parameters_bridge_node.hpp"

#include <chrono>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "aws_iot_bridge/common/allowlists_file.hpp"
#include "aws_iot_bridge/common/parameter_descriptors.hpp"
#include "aws_iot_bridge/common/guarded.hpp"
#include "aws_iot_bridge/common/shadow_client.hpp"
#include "aws_iot_bridge/node_names.hpp"

namespace aws_iot_bridge
{

using common::ParameterShadowRunner;

ParametersBridgeNode::ParametersBridgeNode(const rclcpp::NodeOptions & options)
: ParametersBridgeNode(transport::ConnectionRegistry::require(), options)
{
}

ParametersBridgeNode::ParametersBridgeNode(
  transport::Transport::SharedPtr transport,
  const std::string & thing_name,
  const rclcpp::NodeOptions & options)
: ParametersBridgeNode(transport::Connection{std::move(transport), thing_name}, options)
{
}

ParametersBridgeNode::ParametersBridgeNode(
  const transport::Connection & connection, const rclcpp::NodeOptions & options)
: rclcpp::Node("parameters_bridge", kNodeNamespace, options)
{
  allowlists_file_ = declare_parameter<std::string>(
    "allowlists_file", "", common::read_at_start("the allowlists file, read at start"));
  queue_ = std::make_shared<common::ExecutorQueue>(this);
  init(connection);
}

ParametersBridgeNode::~ParametersBridgeNode()
{
  graph_watcher_.reset();
  parameter_events_.reset();
  if (connect_cb_ != 0) {
    transport_->remove_on_connect(connect_cb_);
  }
  targets_.clear();  // ShadowClient dtors unsubscribe
}

void ParametersBridgeNode::init(const transport::Connection & connection)
{
  transport_ = connection.transport;
  thing_name_ = connection.thing_name;

  ParameterShadowRunner::Effects effects;
  effects.wake_at = [this](ParameterShadowRunner::Clock::time_point when) {
      request_timer_->run_at(when);
    };
  effects.node_instances = [this](const std::string & node) {return node_instances(node);};
  effects.fetch = [this](const std::string & node) {
      targets_.at(node).shadow->fetch();
    };
  effects.list_parameters = [this](
    const std::string & node, std::function<void(const std::vector<std::string> &)> done) {
      targets_.at(node).param_client->list_parameters(
        {}, 0,
        [logger = get_logger(),
        done](std::shared_future<rcl_interfaces::msg::ListParametersResult> result) {
          common::guarded(
            logger, "a list_parameters answer", [&] {done(result.get().names);});
        });
    };
  effects.get_parameter_types = [this](
    const std::string & node, const std::vector<std::string> & names,
    std::function<void(const std::vector<rclcpp::ParameterType> &)> done) {
      targets_.at(node).param_client->get_parameter_types(
        names,
        [logger = get_logger(),
        done](std::shared_future<std::vector<rclcpp::ParameterType>> result) {
          common::guarded(
            logger, "a get_parameter_types answer", [&] {done(result.get());});
        });
    };
  effects.get_parameters = [this](
    const std::string & node, const std::vector<std::string> & names,
    std::function<void(const std::vector<rclcpp::Parameter> &)> done) {
      targets_.at(node).param_client->get_parameters(
        names,
        [logger = get_logger(), done](std::shared_future<std::vector<rclcpp::Parameter>> result) {
          common::guarded(logger, "a get_parameters answer", [&] {done(result.get());});
        });
    };
  effects.set_parameters = [this](
    const std::string & node, const std::vector<rclcpp::Parameter> & parameters,
    std::function<void(const std::vector<rcl_interfaces::msg::SetParametersResult> &)> done) {
      targets_.at(node).param_client->set_parameters(
        parameters,
        [logger = get_logger(), done](
          std::shared_future<std::vector<rcl_interfaces::msg::SetParametersResult>> result) {
          common::guarded(logger, "a set_parameters answer", [&] {done(result.get());});
        });
    };
  effects.report = [this](const std::string & node, const std::string & json) {
      targets_.at(node).shadow->report(json);
    };
  request_timer_ = std::make_unique<common::OneShotTimer>(
    this, [this]() {runner_->tick(ParameterShadowRunner::Clock::now());});

  std::vector<std::string> warnings;
  auto bindings = common::parse_parameters_allowlist(
    common::load_allowlist(get_logger(), allowlists_file_, "parameters"), get_namespace(),
    warnings);
  for (const auto & warning : warnings) {
    RCLCPP_WARN(get_logger(), "%s", warning.c_str());
  }
  std::vector<NodeBinding> kept;
  for (auto & binding : bindings) {
    try {
      setup_target(binding);
    } catch (const std::exception & e) {
      RCLCPP_WARN(
        get_logger(), "ros_node %s: skipped; cannot create its parameter client: %s",
        binding.ros_node.c_str(), e.what());
      continue;
    }
    kept.push_back(std::move(binding));
  }
  // Fetches the shadows of the target nodes already running.
  runner_ = std::make_unique<ParameterShadowRunner>(
    std::move(effects), std::move(kept), get_logger());
  RCLCPP_INFO(
    get_logger(), "parameters_bridge mirroring %zu node(s)", runner_->bindings().size());

  std::weak_ptr<common::ExecutorQueue> weak_queue = queue_;
  connect_cb_ = transport_->on_connect(
    [this, weak_queue]() {
      if (auto q = weak_queue.lock()) {
        q->post([this]() {runner_->reconnected();});
      }
    });
  parameter_events_ = create_subscription<rcl_interfaces::msg::ParameterEvent>(
    "/parameter_events", rclcpp::ParameterEventsQoS(),
    [this](const rcl_interfaces::msg::ParameterEvent & event) {
      common::guarded(get_logger(), "a /parameter_events message", [&] {
        on_parameter_event(event);
        });
    });
  graph_watcher_ = std::make_unique<common::GraphWatcher>(
    this, queue_, [this]() {runner_->graph_changed();});
}

std::vector<std::string> ParametersBridgeNode::node_instances(const std::string & node_name)
{
  std::vector<std::string> ids;
  for (const auto & info : get_publishers_info_by_topic("/parameter_events")) {
    const std::string ns = info.node_namespace();
    const std::string name = ns == "/" ? "/" + info.node_name() : ns + "/" + info.node_name();
    if (name == node_name) {
      ids.emplace_back(info.endpoint_gid().begin(), info.endpoint_gid().end());
    }
  }
  return ids;
}

void ParametersBridgeNode::on_parameter_event(
  const rcl_interfaces::msg::ParameterEvent & event)
{
  for (const auto & binding : runner_->bindings()) {
    if (binding.ros_node != event.node) {
      continue;
    }
    std::vector<rclcpp::Parameter> changed;
    for (const auto * list : {&event.new_parameters, &event.changed_parameters}) {
      for (const auto & parameter : *list) {
        changed.push_back(rclcpp::Parameter::from_parameter_msg(parameter));
      }
    }
    std::vector<std::string> deleted;
    for (const auto & parameter : event.deleted_parameters) {
      deleted.push_back(parameter.name);
    }
    runner_->parameters_changed(binding.ros_node, changed, deleted);
    return;
  }
}

void ParametersBridgeNode::setup_target(const NodeBinding & binding)
{
  // Shadow callbacks run on the transport thread: hand off to the executor.
  const std::string node_name = binding.ros_node;
  std::weak_ptr<common::ExecutorQueue> weak_queue = queue_;

  Target t;
  t.param_client = std::make_shared<rclcpp::AsyncParametersClient>(this, binding.ros_node);
  // Sends the requested shadow's get, and its repeats until AWS answers.
  t.wake_timer = std::make_shared<common::OneShotTimer>(
    this, [this, node_name]() {targets_.at(node_name).shadow->tick();});
  t.shadow = std::make_shared<common::ShadowClient>(
    transport_, thing_name_, ParameterShadowRunner::sanitize_node_name(binding.ros_node),
    get_logger(), common::OneShotTimer::waker(queue_, t.wake_timer));

  t.shadow->on_delta(
    [this, weak_queue, node_name](const std::string & payload) {
      if (auto q = weak_queue.lock()) {
        q->post([this, node_name, payload]() {runner_->delta(node_name, payload);});
      }
    });
  t.shadow->on_get_accepted(
    [this, weak_queue, node_name](const std::string & payload) {
      if (auto q = weak_queue.lock()) {
        q->post([this, node_name, payload]() {runner_->shadow_reply(node_name, payload);});
      }
    });
  t.shadow->on_get_rejected(
    [this, weak_queue, node_name](const std::string & payload) {
      if (!common::ShadowClient::is_not_found(payload)) {
        return;  // logged and retried by the ShadowClient
      }
      if (auto q = weak_queue.lock()) {
        q->post([this, node_name]() {runner_->shadow_not_found(node_name);});
      }
    });
  // Fetched by the runner when the node starts.
  t.shadow->subscribe();

  targets_.emplace(binding.ros_node, std::move(t));
}

}  // namespace aws_iot_bridge

#include "rclcpp_components/register_node_macro.hpp"
RCLCPP_COMPONENTS_REGISTER_NODE(aws_iot_bridge::ParametersBridgeNode)
