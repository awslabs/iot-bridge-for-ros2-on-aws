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

#include "aws_iot_bridge/diagnostics_reporter_node.hpp"

#include <chrono>
#include <memory>
#include <string>
#include <utility>

#include "aws_iot_bridge/common/guarded.hpp"
#include "aws_iot_bridge/common/shadow_client.hpp"
#include "aws_iot_bridge/node_names.hpp"

namespace aws_iot_bridge
{


namespace
{
constexpr const char * kShadowName = "aws_iot_bridge_diagnostics";
}  // namespace

DiagnosticsReporterNode::DiagnosticsReporterNode(const rclcpp::NodeOptions & options)
: DiagnosticsReporterNode(
    transport::ConnectionRegistry::require(), options,
    common::DiagnosticsReporterRunner::kLevelInterval,
    common::DiagnosticsReporterRunner::kDetailInterval)
{
}

DiagnosticsReporterNode::DiagnosticsReporterNode(
  transport::Transport::SharedPtr transport,
  const std::string & thing_name,
  const rclcpp::NodeOptions & options,
  std::chrono::milliseconds level_interval,
  std::chrono::milliseconds detail_interval)
: DiagnosticsReporterNode(
    transport::Connection{std::move(transport), thing_name}, options, level_interval,
    detail_interval)
{
}

DiagnosticsReporterNode::DiagnosticsReporterNode(
  const transport::Connection & connection, const rclcpp::NodeOptions & options,
  std::chrono::milliseconds level_interval, std::chrono::milliseconds detail_interval)
: rclcpp::Node("diagnostics_reporter", kNodeNamespace, options)
{
  init(connection, level_interval, detail_interval);
}

void DiagnosticsReporterNode::init(
  const transport::Connection & connection, std::chrono::milliseconds level_interval,
  std::chrono::milliseconds detail_interval)
{
  transport_ = connection.transport;
  thing_name_ = connection.thing_name;
  queue_ = std::make_shared<common::ExecutorQueue>(this);
  shadow_ = std::make_shared<common::ShadowClient>(
    transport_, thing_name_, kShadowName, get_logger());
  // update/accepted arrives on the transport thread: hand it to the executor.
  std::weak_ptr<common::ExecutorQueue> weak_queue = queue_;
  shadow_->on_update_accepted(
    [this, weak_queue](const std::string & payload) {
      const std::string token = common::ShadowClient::client_token_of(payload);
      if (auto q = weak_queue.lock()) {
        q->post(
          [this, token]() {
            runner_->accepted(token);
            runner_->tick(common::DiagnosticsReporterRunner::Clock::now());
            schedule();
          });
      }
    });
  shadow_->subscribe();

  common::DiagnosticsReporterRunner::Effects effects;
  effects.report = [this](const std::string & json, const std::string & client_token) {
      shadow_->report(json, client_token);
    };
  runner_ = std::make_unique<common::DiagnosticsReporterRunner>(
    std::move(effects), get_logger(), level_interval, detail_interval);

  // /diagnostics and the timer both run on the executor thread.
  timer_ = std::make_unique<common::OneShotTimer>(
    this, [this]() {
      runner_->tick(common::DiagnosticsReporterRunner::Clock::now());
      schedule();
    });
  sub_ = create_subscription<diagnostic_msgs::msg::DiagnosticArray>(
    "/diagnostics", rclcpp::QoS(10),
    [this](const diagnostic_msgs::msg::DiagnosticArray & msg) {
      common::guarded(
        get_logger(), "a /diagnostics message", [&] {
          runner_->ingest(msg, common::DiagnosticsReporterRunner::Clock::now());
          schedule();
        });
    });
}

void DiagnosticsReporterNode::schedule()
{
  if (const auto due = runner_->next_deadline()) {
    timer_->run_at(*due);
  }
}

}  // namespace aws_iot_bridge

#include "rclcpp_components/register_node_macro.hpp"
RCLCPP_COMPONENTS_REGISTER_NODE(aws_iot_bridge::DiagnosticsReporterNode)
