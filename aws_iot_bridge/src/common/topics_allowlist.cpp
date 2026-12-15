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

#include "aws_iot_bridge/common/topics_allowlist.hpp"

#include <string>
#include <vector>

#include "aws_iot_bridge/common/json_util.hpp"
#include "aws_iot_bridge/common/ros_names.hpp"
#include "rclcpp/exceptions.hpp"
#include "rclcpp/expand_topic_or_service_name.hpp"

namespace aws_iot_bridge
{
namespace common
{

namespace
{
constexpr const char * kFromRos = "from_ros_topic";
constexpr const char * kToRos = "to_ros_topic";

// "telemetry/{thing}/odom" -> "telemetry/robot-3/odom"
std::string substitute_thing(std::string s, const std::string & thing_name)
{
  const std::string token = "{thing}";
  for (size_t pos = s.find(token); pos != std::string::npos;
    pos = s.find(token, pos + thing_name.size()))
  {
    s.replace(pos, token.size(), thing_name);
  }
  return s;
}

// Why the cloud must not publish on the to_ros_topic \p ros_topic, or "" if it
// may: the bridge's own topics, and the topics the bridge itself reads.
std::string to_ros_refusal(const std::string & ros_topic, const std::string & bridge_namespace)
{
  if (in_bridge_namespace(bridge_namespace, ros_topic)) {
    return "a topic in the bridge's namespace " + bridge_namespace +
           " (or a relative name, which resolves into it): the cloud would publish as the bridge";
  }
  if (ros_topic == "/parameter_events") {
    return "the parameters bridge reads it: the cloud would forge parameter changes";
  }
  if (ros_topic == "/diagnostics") {
    return "the diagnostics reporter reads it: the cloud would forge the robot's diagnostics, "
           "and they would return to the cloud";
  }
  return "";
}

bool non_empty_string(const Json::Value & v)
{
  return v.isString() && !v.asString().empty();
}

std::vector<std::string> levels(const std::string & s)
{
  std::vector<std::string> out;
  size_t start = 0;
  for (size_t slash = s.find('/'); slash != std::string::npos; slash = s.find('/', start)) {
    out.push_back(s.substr(start, slash - start));
    start = slash + 1;
  }
  out.push_back(s.substr(start));
  return out;
}

// "" if \p name is a valid ROS topic name (the check creating the endpoint makes), else why not.
std::string topic_name_problem(const std::string & name)
{
  try {
    rclcpp::expand_topic_or_service_name(name, "bridge", "/", false);
    return "";
  } catch (const rclcpp::exceptions::InvalidTopicNameError & e) {
    // "Invalid topic name: <reason>:\n  '<name>'\n   ^"
    std::string why = std::string(e.what()).substr(0, std::string(e.what()).find('\n'));
    const std::string prefix = "Invalid topic name: ";
    if (why.compare(0, prefix.size(), prefix) == 0) {
      why.erase(0, prefix.size());
    }
    if (!why.empty() && why.back() == ':') {
      why.pop_back();
    }
    return why;
  }
}

// "" if \p filter is a valid MQTT topic filter: `+` and `#` only as a whole
// level, `#` only as the last one.
std::string filter_problem(const std::string & filter)
{
  const auto l = levels(filter);
  for (size_t i = 0; i < l.size(); ++i) {
    const bool wildcard = l[i] == "+" || l[i] == "#";
    if (!wildcard && l[i].find_first_of("+#") != std::string::npos) {
      return "'+' and '#' must each be a whole level";
    }
    if (l[i] == "#" && i + 1 != l.size()) {
      return "'#' must be the last level";
    }
  }
  return "";
}

// Fills \p m from \p e (its ROS topic and direction already set). \returns ""
// or why the row is unusable.
std::string parse_entry(const Json::Value & e, const std::string & thing_name, TopicMapping & m)
{
  const bool from_ros = m.direction == TopicDirection::FromRos;
  const char * iot_key = from_ros ? "iot_topic" : "iot_topic_filter";
  const std::string unexpected = from_ros ?
    unexpected_key(e, {kFromRos, "iot_topic", "qos", "throttle_hz"}) :
    unexpected_key(e, {kToRos, "iot_topic_filter", "qos"});
  if (!unexpected.empty()) {
    return "unexpected key \"" + unexpected + "\"";
  }
  const std::string name_problem = topic_name_problem(m.ros_topic);
  if (!name_problem.empty()) {
    return "not a valid ROS topic name: " + name_problem;
  }

  if (!non_empty_string(e[iot_key])) {
    return std::string("needs an \"") + iot_key + "\" string";
  }
  m.iot_topic = substitute_thing(e[iot_key].asString(), thing_name);
  if (from_ros) {
    if (m.iot_topic.find_first_of("+#") != std::string::npos) {
      return "\"iot_topic\" must not contain '+' or '#' (AWS IoT refuses a publish to it)";
    }
  } else {
    const std::string problem = filter_problem(m.iot_topic);
    if (!problem.empty()) {
      return "\"iot_topic_filter\" is not a valid MQTT topic filter: " + problem;
    }
  }

  const Json::Value & qos = e["qos"];
  if (qos.isNull()) {
    m.qos = from_ros ? transport::Qos::AtMostOnce : transport::Qos::AtLeastOnce;
  } else if (qos.isInt() && qos.asInt() == 0) {
    m.qos = transport::Qos::AtMostOnce;
  } else if (qos.isInt() && qos.asInt() == 1) {
    m.qos = transport::Qos::AtLeastOnce;
  } else {
    return "\"qos\" must be 0 or 1";
  }

  if (from_ros) {
    const Json::Value & hz = e["throttle_hz"];
    if (!hz.isNull() && (!hz.isDouble() || hz.asDouble() < 0.0)) {
      return "\"throttle_hz\" must be a number >= 0";
    }
    m.throttle_hz = hz.isNull() ? 1.0 : hz.asDouble();
  } else {
    m.throttle_hz = 0.0;
  }
  return "";
}

// Why \p m cannot be bridged next to \p earlier (rows already accepted), or "".
std::string conflict(const TopicMapping & m, const std::vector<TopicMapping> & earlier)
{
  for (const auto & other : earlier) {
    if (other.ros_topic == m.ros_topic) {
      return "an earlier row already bridges this ROS topic";
    }
    // A topic is a filter that matches only itself, so one test covers
    // topic/topic, topic/filter and filter/filter.
    if (topic_filters_overlap(m.iot_topic, other.iot_topic)) {
      return "its IoT topic overlaps that of the row for " + other.ros_topic;
    }
  }
  return "";
}
}  // namespace

bool topic_filters_overlap(const std::string & a, const std::string & b)
{
  if (a.empty() || b.empty()) {
    return false;
  }
  // A wildcard first level matches no $ topic, so it cannot meet a filter
  // whose first level is a literal starting with '$'.
  const auto first_is_wildcard = [](const std::string & f) {return f[0] == '+' || f[0] == '#';};
  if ((a[0] == '$' && first_is_wildcard(b)) || (b[0] == '$' && first_is_wildcard(a))) {
    return false;
  }
  const auto la = levels(a);
  const auto lb = levels(b);
  size_t i = 0;
  for (; i < la.size() && i < lb.size(); ++i) {
    if (la[i] == "#" || lb[i] == "#") {
      return true;
    }
    if (la[i] != "+" && lb[i] != "+" && la[i] != lb[i]) {
      return false;
    }
  }
  if (la.size() == lb.size()) {
    return true;
  }
  // One is longer: the overlap needs it to end in '#' right here, since
  // "a/#" also matches "a".
  const auto & longer = la.size() > lb.size() ? la : lb;
  return longer.size() == i + 1 && longer[i] == "#";
}

std::vector<TopicMapping> parse_topics_allowlist(
  const Json::Value & allowlist, const std::string & thing_name,
  const std::string & bridge_namespace, std::vector<std::string> & warnings)
{
  std::vector<TopicMapping> mappings;
  if (!allowlist.isArray()) {
    return mappings;
  }
  for (const auto & e : allowlist) {
    const bool from = e.isObject() && e.isMember(kFromRos);
    const bool to = e.isObject() && e.isMember(kToRos);
    const char * key = from ? kFromRos : kToRos;
    if (from == to || !non_empty_string(e[key])) {
      warnings.push_back(
        "skipping a topics_bridge row without exactly one of \"from_ros_topic\" and "
        "\"to_ros_topic\" (a string)");
      continue;
    }
    TopicMapping m;
    m.ros_topic = e[key].asString();
    m.direction = from ? TopicDirection::FromRos : TopicDirection::ToRos;
    std::string error = parse_entry(e, thing_name, m);
    if (error.empty() && m.direction == TopicDirection::ToRos) {
      error = to_ros_refusal(m.ros_topic, bridge_namespace);
    }
    if (error.empty()) {
      error = conflict(m, mappings);
    }
    if (!error.empty()) {
      warnings.push_back(std::string(key) + " " + m.ros_topic + ": skipped; " + error);
      continue;
    }
    if (m.ros_topic[0] != '/') {
      warnings.push_back(
        std::string("relative ") + key + " '" + m.ros_topic +
        "' resolves inside this node's namespace; use an absolute name");
    }
    mappings.push_back(m);
  }
  return mappings;
}

}  // namespace common
}  // namespace aws_iot_bridge
