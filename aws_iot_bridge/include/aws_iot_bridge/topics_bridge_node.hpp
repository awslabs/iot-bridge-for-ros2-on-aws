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

#ifndef AWS_IOT_BRIDGE__TOPICS_BRIDGE_NODE_HPP_
#define AWS_IOT_BRIDGE__TOPICS_BRIDGE_NODE_HPP_

#include <memory>
#include <string>
#include <vector>

#include "aws_iot_bridge/common/executor_queue.hpp"
#include "aws_iot_bridge/common/graph_watcher.hpp"
#include "aws_iot_bridge/common/message_codec.hpp"
#include "aws_iot_bridge/common/rate_limiter.hpp"
#include "aws_iot_bridge/common/topics_allowlist.hpp"
#include "aws_iot_bridge/transport/connection_registry.hpp"
#include "aws_iot_bridge/transport/transport.hpp"
#include "rclcpp/rclcpp.hpp"

namespace aws_iot_bridge
{

/// ROS 2 topics <-> AWS IoT Core (MQTT) bridge. Component
/// `aws_iot_bridge::TopicsBridgeNode`, node `/aws_iot_bridge/topics_bridge`.
///
/// Mirrors ROS topics to/from IoT Core per the allowlist (the `topics` section
/// of the `allowlists_file` parameter, read at start; a new file applies when
/// the bridge restarts): direction, MQTT QoS, optional throttle of messages to
/// the cloud. Type-agnostic: generic (serialized) pub/sub plus an injected
/// MessageCodec (JSON on the wire by default).
///
/// A mapping's ROS type is the one its ROS peers use: its publishers (from ROS)
/// or subscribers (to ROS). A mapping is active once its topic has peers, all
/// of one type; until then it is retried whenever the ROS graph changes. The
/// ROS QoS is chosen to match any peer (see activate()).
///
/// Threading: routes are set up on the executor thread. to-ROS messages are
/// decoded + published directly on the transport thread (low latency; rclcpp
/// publish is thread-safe) using only their Route, whose type is set before
/// its cloud subscription is made.
class TopicsBridgeNode : public rclcpp::Node
{
public:
  using Direction = common::TopicDirection;
  using Mapping = common::TopicMapping;

  /// Component constructor: waits for the process's shared connection.
  explicit TopicsBridgeNode(const rclcpp::NodeOptions & options = rclcpp::NodeOptions());

  /// Constructor that takes the transport and thing name directly, with the
  /// codec (null means JSON); the component constructor takes them from the
  /// process's shared connection.
  TopicsBridgeNode(
    transport::Transport::SharedPtr transport,
    common::MessageCodec::SharedPtr codec,
    const std::string & thing_name,
    const rclcpp::NodeOptions & options = rclcpp::NodeOptions());

  ~TopicsBridgeNode() override;

private:
  /// What the public constructors delegate to.
  TopicsBridgeNode(
    const transport::Connection & connection, common::MessageCodec::SharedPtr codec,
    const rclcpp::NodeOptions & options);

  struct Route
  {
    Mapping mapping;
    std::string type;        ///< the ROS type of the topic's peers; "" until found
    std::string problem;     ///< why there is no type yet, as last logged
    common::RateLimiter<> throttle;
    rclcpp::GenericSubscription::SharedPtr ros_sub;
    rclcpp::GenericPublisher::SharedPtr ros_pub;
    transport::SubscriptionId cloud_sub = 0;
  };

  void init(const transport::Connection & connection);
  // Takes the type from the topic's peers and sets up the route's endpoints.
  // \returns true if the route is active.
  bool activate(const std::shared_ptr<Route> & route);
  // Logs \p problem for \p route unless it was the last one logged.
  void note_problem(Route & route, const std::string & problem, bool warn);
  // On a graph change: retries the routes whose peers were not found.
  void retry_inactive();
  void handle_ros_message(Route * route, std::shared_ptr<const rclcpp::SerializedMessage> msg);

  transport::Transport::SharedPtr transport_;
  common::MessageCodec::SharedPtr codec_;
  std::string thing_name_;
  std::string allowlists_file_;

  common::ExecutorQueue::SharedPtr queue_;
  std::vector<std::shared_ptr<Route>> routes_;
  std::unique_ptr<common::GraphWatcher> graph_watcher_;  // last: stopped first
};

}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__TOPICS_BRIDGE_NODE_HPP_
