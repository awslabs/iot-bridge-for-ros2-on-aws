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

#ifndef AWS_IOT_BRIDGE__DIAGNOSTICS_REPORTER_NODE_HPP_
#define AWS_IOT_BRIDGE__DIAGNOSTICS_REPORTER_NODE_HPP_

#include <chrono>
#include <functional>
#include <memory>
#include <string>

#include "aws_iot_bridge/common/diagnostics_reporter_runner.hpp"
#include "aws_iot_bridge/common/executor_queue.hpp"
#include "aws_iot_bridge/common/one_shot_timer.hpp"
#include "aws_iot_bridge/transport/connection_registry.hpp"
#include "aws_iot_bridge/transport/transport.hpp"
#include "diagnostic_msgs/msg/diagnostic_array.hpp"
#include "rclcpp/rclcpp.hpp"

namespace aws_iot_bridge
{
namespace common
{
class ShadowClient;
}  // namespace common

/// Utility node: aggregate the ROS 2 `/diagnostics` topic
/// (diagnostic_msgs/DiagnosticArray) into a per-component snapshot and report
/// it to the named Device Shadow `aws_iot_bridge_diagnostics` whenever it changes
/// (change-driven, not continuous). What counts as a change, how often it is
/// reported, and what the report holds are decided by
/// common::DiagnosticsReporterRunner; this node connects it to the
/// `/diagnostics` subscription, the shadow and a timer for its deadlines.
///
/// Zero-config: no allowlist, no interval parameters. Transport injected
/// for unit-testing against a mock.
class DiagnosticsReporterNode : public rclcpp::Node
{
public:
  /// Component constructor: waits for the process's shared connection.
  /// Component `aws_iot_bridge::DiagnosticsReporterNode`, node
  /// `/aws_iot_bridge/diagnostics_reporter`.
  explicit DiagnosticsReporterNode(const rclcpp::NodeOptions & options = rclcpp::NodeOptions());

  /// Constructor that takes the transport and thing name directly, with,
  /// optionally, shorter report intervals; the component constructor takes
  /// them from the process's shared connection.
  DiagnosticsReporterNode(
    transport::Transport::SharedPtr transport,
    const std::string & thing_name,
    const rclcpp::NodeOptions & options = rclcpp::NodeOptions(),
    std::chrono::milliseconds level_interval = common::DiagnosticsReporterRunner::kLevelInterval,
    std::chrono::milliseconds detail_interval =
    common::DiagnosticsReporterRunner::kDetailInterval);

private:
  /// What the public constructors delegate to.
  DiagnosticsReporterNode(
    const transport::Connection & connection, const rclcpp::NodeOptions & options,
    std::chrono::milliseconds level_interval, std::chrono::milliseconds detail_interval);

  void init(
    const transport::Connection & connection, std::chrono::milliseconds level_interval,
    std::chrono::milliseconds detail_interval);
  // Tick the runner at its next deadline.
  void schedule();

  transport::Transport::SharedPtr transport_;
  std::string thing_name_;

  // Before shadow_: the transport-thread acceptances come here (shadow_, which
  // is destroyed first, delivers none after that).
  common::ExecutorQueue::SharedPtr queue_;
  std::shared_ptr<common::ShadowClient> shadow_;
  std::unique_ptr<common::DiagnosticsReporterRunner> runner_;
  rclcpp::Subscription<diagnostic_msgs::msg::DiagnosticArray>::SharedPtr sub_;
  std::unique_ptr<common::OneShotTimer> timer_;  // ticks runner_ at its deadline
};

}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__DIAGNOSTICS_REPORTER_NODE_HPP_
