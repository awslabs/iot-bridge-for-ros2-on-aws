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

#ifndef AWS_IOT_BRIDGE__SERVICES_BRIDGE_NODE_HPP_
#define AWS_IOT_BRIDGE__SERVICES_BRIDGE_NODE_HPP_

#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "aws_iot_bridge/common/commands_client.hpp"
#include "aws_iot_bridge/common/service_command_runner.hpp"
#include "aws_iot_bridge/common/executor_queue.hpp"
#include "aws_iot_bridge/common/graph_watcher.hpp"
#include "aws_iot_bridge/common/http_put.hpp"
#include "aws_iot_bridge/common/one_shot_timer.hpp"
#include "aws_iot_bridge/common/upload_worker.hpp"
#include "aws_iot_bridge/transport/connection_registry.hpp"
#include "aws_iot_bridge/transport/transport.hpp"
#include "rclcpp/rclcpp.hpp"
#include "rcpputils/shared_library.hpp"
#include "rosidl_typesupport_introspection_cpp/message_introspection.hpp"
#include "rosidl_typesupport_introspection_cpp/service_introspection.hpp"

namespace aws_iot_bridge
{

/// ROS 2 services <-> AWS IoT Commands bridge. Component
/// `aws_iot_bridge::ServicesBridgeNode`, node name
/// `/aws_iot_bridge/services_bridge`.
///
/// Each allowlisted ROS service can be called by an IoT Command whose payload
/// names it (`ros_service`) and carries its request (`request`); the response
/// becomes the execution result. The allowlist is the `services` section of
/// the `allowlists_file` parameter, read at start (a new file applies when the
/// bridge restarts). What each execution calls and how it is answered is decided by
/// common::ServiceCommandRunner; this node connects it to rclcpp's generic
/// service client, the CommandsClient and the upload worker.
///
/// This node is the Commands catch-all: it receives every execution whose
/// `ros_service` no other node in the process claims (the rosbag uploader
/// claims its own).
///
/// Each allowlisted service has a client from the start: a client made just
/// before a call can lose its request (see ServiceCommandRunner::kServiceSettle).
/// A service whose client cannot be made (its type is not installed, or the DDS
/// security permissions deny it) is warned about; a Command for it fails with
/// the reason, and the client is tried again then.
///
/// Threading: commands are handed to the executor thread; service calls are
/// fully asynchronous (driven by graph changes, responses and deadlines), so
/// neither the MQTT thread nor the executor blocks on a ROS service, and several
/// may be in flight. A response sent to S3 (`response_s3_presigned_url`) is
/// converted to JSON and uploaded on a worker thread, one at a time, so it never
/// holds the executor (shared by every node in the process); the Command is
/// answered from the executor when the upload ends.
class ServicesBridgeNode : public rclcpp::Node
{
public:
  using Mapping = common::ServiceCommandRunner::Mapping;

  /// Component constructor: waits for the process's shared connection.
  explicit ServicesBridgeNode(
    const rclcpp::NodeOptions & options = rclcpp::NodeOptions());

  /// The S3 return path, so tests can substitute a fake uploader without a
  /// network. Runs on the upload worker thread; must give up when \p cancel
  /// becomes true.
  using UploadFn = std::function<common::HttpPutResult(
        const std::string & url, const std::string & body, const std::string & content_type,
        const std::atomic<bool> * cancel)>;

  /// What a test replaces; what is left empty is the production behaviour.
  struct Seams
  {
    UploadFn upload;  ///< default: common::http_put
  };

  /// Constructor that takes the transport and thing name directly, with
  /// \p seams; the component constructor takes them from the process's shared
  /// connection.
  ServicesBridgeNode(
    transport::Transport::SharedPtr transport,
    const std::string & thing_name,
    const rclcpp::NodeOptions & options = rclcpp::NodeOptions(),
    Seams seams = Seams());

  ~ServicesBridgeNode() override;

private:
  /// What the public constructors delegate to.
  ServicesBridgeNode(
    const transport::Connection & connection, const rclcpp::NodeOptions & options,
    Seams seams);

  // A service's client, made once and kept.
  struct ServiceClient
  {
    std::shared_ptr<rcpputils::SharedLibrary> ts_lib;  // keeps the members valid
    const rosidl_typesupport_introspection_cpp::ServiceMembers * members = nullptr;
    rclcpp::GenericClient::SharedPtr client;
    std::optional<std::chrono::steady_clock::time_point> ready_since;
  };

  // The ROS side of a call in flight.
  struct Call
  {
    std::shared_ptr<ServiceClient> service;
    std::shared_ptr<void> request;  // ScopedMessage, held until sent
    std::unique_ptr<rclcpp::GenericClient::FutureAndRequestId> future;
    std::shared_ptr<void> response;  // taken from the future (once: it is a std::future)
  };

  // The call's response, taken from its future on first use.
  static const std::shared_ptr<void> & response_of(Call & call);

  void init(const transport::Connection & connection);
  void handle_command(const std::string & execution_id, const std::string & payload);
  // The client for \p service of \p ros_type, made if there is none (throws if
  // the type cannot be loaded).
  std::shared_ptr<ServiceClient> client_for(
    const std::string & service, const std::string & ros_type);
  // Records, for each client, since when its service has been ready.
  void note_readiness();
  // Runner effects.
  std::string prepare(const common::ServiceCommandRunner::Call & call, bool & bad_payload);
  std::string send(const std::string & execution_id);
  bool service_failed(const std::string & execution_id, std::string & message);
  std::string response_json(const std::string & execution_id, std::string & json);
  void upload(const std::string & execution_id, const std::string & url);
  // Ticks the runner, then schedules its next deadline.
  void step();

  transport::Transport::SharedPtr transport_;
  std::string thing_name_;
  std::string allowlists_file_;

  common::ExecutorQueue::SharedPtr queue_;
  std::unique_ptr<common::UploadWorker> uploads_;  // S3 return path, off the executor
  UploadFn upload_fn_ = [](const std::string & url, const std::string & body,
    const std::string & content_type, const std::atomic<bool> * cancel) {
      return common::http_put(url, body, content_type, cancel);
    };
  std::unique_ptr<common::CommandsClient> commands_;
  std::unique_ptr<common::ServiceCommandRunner> runner_;

  std::map<std::string, std::shared_ptr<ServiceClient>> clients_;  // by service name
  std::map<std::string, Call> calls_;  // by execution id
  std::unique_ptr<common::OneShotTimer> deadline_timer_;  // the runner's deadlines
  std::unique_ptr<common::GraphWatcher> graph_watcher_;  // last: stopped first
};

}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__SERVICES_BRIDGE_NODE_HPP_
