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

#ifndef AWS_IOT_BRIDGE__ACTIONS_BRIDGE_NODE_HPP_
#define AWS_IOT_BRIDGE__ACTIONS_BRIDGE_NODE_HPP_

#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "aws_iot_bridge/common/action_job_runner.hpp"
#include "aws_iot_bridge/common/executor_queue.hpp"
#include "aws_iot_bridge/common/graph_watcher.hpp"
#include "aws_iot_bridge/common/http_put.hpp"
#include "aws_iot_bridge/common/jobs_client.hpp"
#include "aws_iot_bridge/common/one_shot_timer.hpp"
#include "aws_iot_bridge/common/upload_worker.hpp"
#include "aws_iot_bridge/transport/connection_registry.hpp"
#include "aws_iot_bridge/transport/transport.hpp"
#include "json/json.h"
#include "rclcpp/rclcpp.hpp"
#include "rclcpp_action/generic_client.hpp"

namespace aws_iot_bridge
{

/// ROS 2 actions <-> AWS IoT Jobs bridge. Component
/// `aws_iot_bridge::ActionsBridgeNode`, node name
/// `/aws_iot_bridge/actions_bridge`.
///
/// A Job document names a `ros_action` that must be in the allowlist (the
/// `actions` section of the `allowlists_file` parameter, entries
/// `{ ros_action, ros_type }`, read at start; a new file applies when the
/// bridge restarts); its `goal` deserializes (pass-through) into the ROS goal.
/// The bridge drives the action, streams feedback to statusDetails (on-change +
/// 1 Hz ceiling), and reports SUCCEEDED / FAILED, with the result in the
/// statusDetails or, if the document has a `result_s3_presigned_url`, uploaded
/// there (off the executor, on an UploadWorker). ONE job at a time; what
/// happens to a job is decided by common::ActionJobRunner, and this node
/// connects it to rclcpp_action and the JobsClient.
///
/// The bridge asks for a job when it is idle (at startup, and each time a job
/// ends); see JobsClient for how it is fetched and claimed.
///
/// Threading: every claimed job is handed to the executor thread, so all job
/// state is single-threaded; the action server is polled for readiness, never
/// block-waited.
class ActionsBridgeNode : public rclcpp::Node
{
public:
  using Mapping = common::ActionJobRunner::Mapping;

  /// Component constructor: waits for the process's shared connection.
  explicit ActionsBridgeNode(const rclcpp::NodeOptions & options = rclcpp::NodeOptions());

  /// The S3 result path, so tests can substitute a fake uploader without a
  /// network. Runs on the upload worker thread; must give up when \p cancel
  /// becomes true.
  using UploadFn = std::function<common::HttpPutResult(
        const std::string & url, const std::string & body, const std::string & content_type,
        const std::atomic<bool> * cancel)>;

  /// What a test replaces: what the node does outside the ROS graph, and its
  /// timings. What is left empty is the production behaviour.
  struct Seams
  {
    UploadFn upload;  ///< default: common::http_put
    std::optional<std::chrono::milliseconds> feedback_min_period;  ///< default: 1 s
    std::optional<std::chrono::milliseconds> cancel_timeout;  ///< default: 30 s
  };

  /// Constructor that takes the transport and thing name directly, with
  /// \p seams; the component constructor takes them from the process's shared
  /// connection.
  ActionsBridgeNode(
    transport::Transport::SharedPtr transport,
    const std::string & thing_name,
    const rclcpp::NodeOptions & options = rclcpp::NodeOptions(),
    Seams seams = Seams());

  ~ActionsBridgeNode() override;

private:
  /// What the public constructors delegate to.
  ActionsBridgeNode(
    const transport::Connection & connection, const rclcpp::NodeOptions & options,
    Seams seams);

  void init(const transport::Connection & connection, const Seams & seams = Seams());

  // Ticks the runner with whether the action server is ready (checked, never
  // block-waited: wait_for_action_server() would starve discovery on a
  // single-threaded executor), then schedules its next deadline.
  void step();

  // Runner effects.
  std::string prepare(const Mapping & mapping, const Json::Value & goal);
  void send_goal();
  void upload(const std::string & job_id, const std::string & url, const std::string & body);
  void release();

  transport::Transport::SharedPtr transport_;
  std::string thing_name_;
  std::string allowlists_file_;

  common::ExecutorQueue::SharedPtr queue_;
  std::unique_ptr<common::UploadWorker> uploads_;  // S3 result path, off the executor
  UploadFn upload_fn_ = [](const std::string & url, const std::string & body,
    const std::string & content_type, const std::atomic<bool> * cancel) {
      return common::http_put(url, body, content_type, cancel);
    };
  std::shared_ptr<common::OneShotTimer> jobs_timer_;  // ticks jobs_ when it asks
  std::unique_ptr<common::JobsClient> jobs_;
  std::unique_ptr<common::ActionJobRunner> runner_;
  std::unique_ptr<common::OneShotTimer> deadline_timer_;  // the runner's deadlines

  // The current job's goal and action client.
  std::string job_id_;
  std::string ros_type_;
  std::shared_ptr<void> goal_;       // ScopedMessage of the prepared goal
  size_t goal_size_ = 0;             // _Goal message size_of_ (for async_send_goal)
  rclcpp_action::GenericClient::SharedPtr client_;
  rclcpp_action::GenericClientGoalHandle::SharedPtr goal_handle_;

  std::unique_ptr<common::GraphWatcher> graph_watcher_;  // last: stopped first
};

}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__ACTIONS_BRIDGE_NODE_HPP_
