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

#ifndef AWS_IOT_BRIDGE__PARAMETERS_BRIDGE_NODE_HPP_
#define AWS_IOT_BRIDGE__PARAMETERS_BRIDGE_NODE_HPP_

#include <map>
#include <memory>
#include <string>
#include <vector>

#include "aws_iot_bridge/common/executor_queue.hpp"
#include "aws_iot_bridge/common/graph_watcher.hpp"
#include "aws_iot_bridge/common/one_shot_timer.hpp"
#include "aws_iot_bridge/common/parameter_shadow_runner.hpp"
#include "aws_iot_bridge/transport/connection_registry.hpp"
#include "aws_iot_bridge/transport/transport.hpp"
#include "rcl_interfaces/msg/parameter_event.hpp"
#include "rclcpp/rclcpp.hpp"

namespace aws_iot_bridge
{
namespace common
{
class ShadowClient;
}  // namespace common

/// ROS 2 node parameters <-> AWS IoT named Shadows bridge. Component
/// `aws_iot_bridge::ParametersBridgeNode`, node name
/// `/aws_iot_bridge/parameters_bridge`.
///
/// For each allowlisted ROS node (the `parameters` section of the
/// `allowlists_file` parameter, read at start; a new file applies when the
/// bridge restarts), mirrors its parameters to a named shadow: desired ->
/// set_parameters -> reported, and the node's own changes -> reported.
///   shadow name = sanitized node name (leading '/' dropped, interior '/'->'_')
///   shadow keys = exact ROS parameter names
/// A rejected set records the node's reason under `_status.<param>`. What is
/// asked of a node, set on it and reported is decided by
/// common::ParameterShadowRunner; this node connects it to rclcpp's
/// AsyncParametersClient and the ShadowClients.
///
/// A target node is synced from its shadow each time an instance of it starts:
/// a GraphWatcher hands each ROS graph change to the runner, which
/// compares the node's /parameter_events publishers with those it has seen.
/// The targets' parameter events (one /parameter_events subscription) report
/// changes made on the robot. A target whose parameter client cannot be made
/// (e.g. the DDS security permissions deny it) is skipped, with a warning.
///
/// Threading: the targets' shadow messages arrive on the transport thread and
/// are handed to the runner on the executor thread.
class ParametersBridgeNode : public rclcpp::Node
{
public:
  using NodeBinding = common::ParameterShadowRunner::NodeBinding;

  /// Component constructor: waits for the process's shared connection.
  explicit ParametersBridgeNode(
    const rclcpp::NodeOptions & options = rclcpp::NodeOptions());

  /// Constructor that takes the transport and thing name directly; the
  /// component constructor takes them from the process's shared connection.
  ParametersBridgeNode(
    transport::Transport::SharedPtr transport,
    const std::string & thing_name,
    const rclcpp::NodeOptions & options = rclcpp::NodeOptions());

  ~ParametersBridgeNode() override;

private:
  /// What the public constructors delegate to.
  ParametersBridgeNode(
    const transport::Connection & connection, const rclcpp::NodeOptions & options);

  // The ROS and transport side of a target.
  struct Target
  {
    std::shared_ptr<rclcpp::AsyncParametersClient> param_client;
    std::shared_ptr<common::ShadowClient> shadow;
    std::shared_ptr<common::OneShotTimer> wake_timer;  // ticks shadow when it asks
  };

  void init(const transport::Connection & connection);
  // Makes the target for \p binding (throws if its parameter client cannot be
  // made).
  void setup_target(const NodeBinding & binding);
  // Ids of the /parameter_events publishers of \p node_name (one per instance). Targets are
  // absolute names: the allowlist refuses any other.
  std::vector<std::string> node_instances(const std::string & node_name);
  // Hands a target's parameter event to the runner.
  void on_parameter_event(const rcl_interfaces::msg::ParameterEvent & event);

  transport::Transport::SharedPtr transport_;
  std::string thing_name_;
  std::string allowlists_file_;

  common::ExecutorQueue::SharedPtr queue_;
  std::unique_ptr<common::ParameterShadowRunner> runner_;
  // Ticks the runner when a request to a node has gone unanswered for long.
  std::unique_ptr<common::OneShotTimer> request_timer_;
  std::map<std::string, Target> targets_;  // keyed by ros_node
  transport::SubscriptionId connect_cb_ = 0;
  rclcpp::Subscription<rcl_interfaces::msg::ParameterEvent>::SharedPtr parameter_events_;
  std::unique_ptr<common::GraphWatcher> graph_watcher_;  // made last, once the rest exists
};

}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__PARAMETERS_BRIDGE_NODE_HPP_
