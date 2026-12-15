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

#include "aws_iot_bridge/topics_bridge_node.hpp"

#include <chrono>
#include <exception>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "aws_iot_bridge/common/allowlists_file.hpp"
#include "aws_iot_bridge/common/parameter_descriptors.hpp"
#include "aws_iot_bridge/common/introspection_json_codec.hpp"
#include "aws_iot_bridge/node_names.hpp"
#include "json/json.h"

namespace aws_iot_bridge
{

using transport::Qos;
using namespace std::chrono_literals;

TopicsBridgeNode::TopicsBridgeNode(const rclcpp::NodeOptions & options)
: TopicsBridgeNode(transport::ConnectionRegistry::require(), nullptr, options)
{
}

TopicsBridgeNode::TopicsBridgeNode(
  transport::Transport::SharedPtr transport,
  common::MessageCodec::SharedPtr codec,
  const std::string & thing_name,
  const rclcpp::NodeOptions & options)
: TopicsBridgeNode(
    transport::Connection{std::move(transport), thing_name}, std::move(codec), options)
{
}

TopicsBridgeNode::TopicsBridgeNode(
  const transport::Connection & connection, common::MessageCodec::SharedPtr codec,
  const rclcpp::NodeOptions & options)
: rclcpp::Node("topics_bridge", kNodeNamespace, options),
  codec_(std::move(codec))
{
  allowlists_file_ = declare_parameter<std::string>(
    "allowlists_file", "", common::read_at_start("the allowlists file, read at start"));
  queue_ = std::make_shared<common::ExecutorQueue>(this);
  init(connection);
}

TopicsBridgeNode::~TopicsBridgeNode()
{
  // Unsubscribe first: when unsubscribe() returns no delivery for that route is
  // in flight, so dropping the route (and its ROS publisher) is safe.
  for (const auto & r : routes_) {
    if (r->cloud_sub != 0 && transport_) {
      transport_->unsubscribe(r->cloud_sub);
    }
  }
}

void TopicsBridgeNode::init(const transport::Connection & connection)
{
  transport_ = connection.transport;
  thing_name_ = connection.thing_name;
  if (!codec_) {
    codec_ = std::make_shared<common::IntrospectionJsonCodec>();
  }
  std::vector<std::string> warnings;
  const auto mappings = common::parse_topics_allowlist(
    common::load_allowlist(get_logger(), allowlists_file_, "topics"), thing_name_,
    get_namespace(), warnings);
  for (const auto & warning : warnings) {
    RCLCPP_WARN(get_logger(), "%s", warning.c_str());
  }
  for (const auto & mapping : mappings) {
    auto route = std::make_shared<Route>();
    route->mapping = mapping;
    route->throttle.set_rate(mapping.throttle_hz);
    routes_.push_back(route);
    activate(route);  // else retried when the graph changes
  }
  RCLCPP_INFO(get_logger(), "topics_bridge: %zu mapping(s) configured", routes_.size());

  // A route whose peers are not there yet is retried when the graph changes.
  graph_watcher_ = std::make_unique<common::GraphWatcher>(
    this, queue_, [this]() {retry_inactive();});
}

void TopicsBridgeNode::note_problem(
  Route & route, const std::string & problem, bool warn)
{
  if (problem == route.problem) {
    return;
  }
  route.problem = problem;
  const char * field = route.mapping.direction == Direction::FromRos ?
    "from_ros_topic" : "to_ros_topic";
  if (warn) {
    RCLCPP_WARN(
      get_logger(), "%s %s: %s", field, route.mapping.ros_topic.c_str(), problem.c_str());
  } else {
    RCLCPP_INFO(
      get_logger(), "%s %s: %s", field, route.mapping.ros_topic.c_str(), problem.c_str());
  }
}

bool TopicsBridgeNode::activate(const std::shared_ptr<Route> & route)
{
  const Mapping & m = route->mapping;
  const bool from_ros = m.direction == Direction::FromRos;
  const char * peer = from_ros ? "publisher" : "subscriber";

  // The topic's peers: its publishers if we subscribe to it, else its subscribers.
  std::set<std::string> types;
  bool all_latched = true;
  const auto peers = from_ros ? get_publishers_info_by_topic(m.ros_topic) :
    get_subscriptions_info_by_topic(m.ros_topic);
  for (const auto & info : peers) {
    types.insert(info.topic_type());
    all_latched = all_latched &&
      info.qos_profile().durability() == rclcpp::DurabilityPolicy::TransientLocal;
  }
  if (types.size() != 1) {
    if (types.empty()) {
      note_problem(*route, std::string("waiting for a ") + peer, false);
    } else {
      std::string all;
      for (const auto & type : types) {
        all += (all.empty() ? "" : ", ") + type;
      }
      note_problem(*route, std::string("the ") + peer + "s disagree on the type: " + all, true);
    }
    return false;
  }

  // The bridge's ROS QoS matches every peer, whatever the row's MQTT qos: a
  // best-effort subscription receives from reliable and best-effort publishers,
  // and a reliable publisher reaches reliable and best-effort subscribers. A
  // topic whose publishers are all latched (transient local) is subscribed
  // reliable and transient local, so the message they hold is received too; a
  // transient-local subscription would not connect to a volatile publisher. The
  // publisher stays volatile: a node that starts later must not get an old command.
  rclcpp::QoS ros_qos(rclcpp::KeepLast(10));
  if (!from_ros) {
    ros_qos.reliable();
  } else if (all_latched) {
    ros_qos.reliable().transient_local();
  } else {
    ros_qos.best_effort();
  }
  try {
    route->type = *types.begin();  // set before anything can use it
    if (from_ros) {
      Route * raw = route.get();  // the subscription is owned by (dies with) the route
      route->ros_sub = create_generic_subscription(
        m.ros_topic, route->type, ros_qos,
        [this, raw](std::shared_ptr<const rclcpp::SerializedMessage> msg) {
          handle_ros_message(raw, msg);
        });
    } else {
      route->ros_pub = create_generic_publisher(m.ros_topic, route->type, ros_qos);
      // Transport thread: everything used here is owned by the route / codec.
      auto codec = codec_;
      auto logger = get_logger();
      route->cloud_sub = transport_->subscribe(
        m.iot_topic, m.qos,
        [route, codec, logger](const std::string &, const std::string & payload) {
          try {
            route->ros_pub->publish(codec->decode(route->type, payload));
          } catch (const std::exception & e) {
            RCLCPP_WARN(
              logger, "dropping message for %s: %s", route->mapping.ros_topic.c_str(), e.what());
          }
        });
    }
  } catch (const std::exception & e) {
    route->type.clear();
    route->ros_sub.reset();
    route->ros_pub.reset();
    note_problem(*route, std::string("cannot use type ") + *types.begin() + ": " + e.what(), true);
    return false;
  }
  RCLCPP_DEBUG(
    get_logger(), "%s %s: %s, ROS QoS %s", from_ros ? "from_ros_topic" : "to_ros_topic",
    m.ros_topic.c_str(), route->type.c_str(),
    !from_ros ? "reliable volatile" : all_latched ? "reliable transient local" :
    "best effort volatile");
  if (!route->problem.empty()) {
    RCLCPP_INFO(
      get_logger(), "%s %s: now active (%s)", from_ros ? "from_ros_topic" : "to_ros_topic",
      m.ros_topic.c_str(), route->type.c_str());
    route->problem.clear();
  }
  return true;
}

void TopicsBridgeNode::retry_inactive()
{
  for (const auto & route : routes_) {
    if (route->type.empty()) {
      activate(route);
    }
  }
}

void TopicsBridgeNode::handle_ros_message(
  Route * route, std::shared_ptr<const rclcpp::SerializedMessage> msg)
{
  if (!route->throttle.allow()) {
    return;
  }
  try {
    transport_->publish(
      route->mapping.iot_topic, codec_->encode(route->type, *msg), route->mapping.qos);
  } catch (const std::exception & e) {
    RCLCPP_WARN_THROTTLE(
      get_logger(), *get_clock(), 10000, "dropping message from %s: %s",
      route->mapping.ros_topic.c_str(), e.what());
  }
}

}  // namespace aws_iot_bridge

#include "rclcpp_components/register_node_macro.hpp"
RCLCPP_COMPONENTS_REGISTER_NODE(aws_iot_bridge::TopicsBridgeNode)
