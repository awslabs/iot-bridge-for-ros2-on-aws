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

#ifndef AWS_IOT_BRIDGE__COMMON__TOPICS_ALLOWLIST_HPP_
#define AWS_IOT_BRIDGE__COMMON__TOPICS_ALLOWLIST_HPP_

#include <string>
#include <vector>

#include "aws_iot_bridge/transport/transport.hpp"
#include "json/json.h"

namespace aws_iot_bridge
{
namespace common
{

enum class TopicDirection
{
  FromRos,  ///< ROS -> IoT Core (`from_ros_topic` rows)
  ToRos,    ///< IoT Core -> ROS (`to_ros_topic` rows)
};

/// One topics_bridge allowlist row, {thing} substituted.
struct TopicMapping
{
  std::string ros_topic;
  /// FromRos: the IoT topic published to. ToRos: the IoT topic filter subscribed
  /// to (may hold `+` and `#`). {thing} already substituted.
  std::string iot_topic;
  TopicDirection direction = TopicDirection::FromRos;
  transport::Qos qos = transport::Qos::AtMostOnce;  ///< MQTT QoS
  double throttle_hz = 1.0;  ///< FromRos only; 0 means no throttle
};

/// The mappings in a topics `allowlist` array, with every
/// `{thing}` in an IoT topic replaced by \p thing_name. A row has exactly one
/// of:
/// - `from_ros_topic` (ROS -> IoT Core) with `iot_topic` (no `+`/`#`), `qos`
///   0 (default) or 1, `throttle_hz` a number >= 0 (default 1.0; 0 = no
///   throttle);
/// - `to_ros_topic` (IoT Core -> ROS) with `iot_topic_filter` (an MQTT topic
///   filter), `qos` 0 or 1 (default 1).
/// The ROS topic must be a valid ROS topic name. A row that breaks any of these,
/// or has another key, is skipped, with a warning in \p warnings. So is a row
/// whose ROS topic an earlier row already bridges, or whose IoT topic overlaps
/// an earlier row's (equal topics, a topic its filter matches, or filters that
/// overlap): a ROS topic is bridged in one direction only, an MQTT topic never
/// carries two ROS topics, and the bridge never receives its own publications.
/// A `to_ros_topic` row is skipped too if its topic is in \p bridge_namespace
/// (the bridge's own topics), is relative (it resolves there), or is one the
/// bridge reads (`/parameter_events`, `/diagnostics`). A relative
/// `from_ros_topic` is kept, with a warning; a non-array gives no mappings.
std::vector<TopicMapping> parse_topics_allowlist(
  const Json::Value & allowlist, const std::string & thing_name,
  const std::string & bridge_namespace, std::vector<std::string> & warnings);

/// True if some MQTT topic matches both topic filters \p a and \p b (`+` one
/// level, `#` the rest including the parent level; a wildcard first level
/// matches no `$` topic). Topics without wildcards are filters that match
/// themselves.
bool topic_filters_overlap(const std::string & a, const std::string & b);

}  // namespace common
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__COMMON__TOPICS_ALLOWLIST_HPP_
