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

#ifndef AWS_IOT_BRIDGE__COMMON__PARAMETER_SHADOW_RUNNER_HPP_
#define AWS_IOT_BRIDGE__COMMON__PARAMETER_SHADOW_RUNNER_HPP_

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "json/json.h"
#include "rcl_interfaces/msg/set_parameters_result.hpp"
#include "rclcpp/logger.hpp"
#include "rclcpp/parameter.hpp"

namespace aws_iot_bridge
{
namespace common
{

/// Mirrors the parameters of ROS nodes to named shadows: decides what to ask a
/// node, what to set on it and what to report. It does not touch ROS clients or
/// the transport itself (only rclcpp's plain Parameter types): the node feeds it
/// events, and it acts through Effects. Each Effect that talks to a node takes
/// a completion callback, which the node calls with the answer, so several
/// requests may overlap.
///
/// Each target (a ROS node, with its allowlisted parameters) has a shadow named
/// after it (sanitize_node_name()), with the parameters' exact names as keys.
///
/// Each time an instance of a target node starts (an instance id not seen
/// before), and on each reconnect, its shadow is fetched, and the node is
/// synced from it: the desired values that differ from the node's are set, then
/// all of the node's actual values are reported (if the shadow does not exist
/// yet, they create it). A delta is applied only while the node has a running
/// instance; otherwise it is dropped, as the fetch when the node starts carries
/// it; the values it sets are then reported. A value is set as the type the
/// node declared for the parameter (a JSON 1 for a double parameter is 1.0);
/// one that does not fit that type is not sent. Whatever the node rejects, or
/// does not fit, is reported under `_status.<parameter>` as
/// { "successful": false, "reason": ... }, in the same report. `_status` holds
/// only current failures: an entry is removed (reported as null) once its
/// parameter is set, or a sync finds it no longer failing.
///
/// A change made on the robot (`ros2 param set`, another node, the node
/// itself) is reported as it happens. The cloud wins: if the parameter has a
/// desired value, AWS sends a delta and the desired value is set again. The
/// bridge's own sets also come back as parameter events; those are not
/// reported again.
///
/// Each report holds only the values it is about (a shadow update changes
/// only the keys it names).
///
/// A request to a node that is not answered within kRequestTimeout is logged
/// as a warning, once: the node may be busy or gone, or something between the
/// bridge and the node (access control of the middleware, which may drop a
/// request without any error) blocks it. Nothing else is done about it.
class ParameterShadowRunner
{
public:
  using Clock = std::chrono::steady_clock;
  using NowFn = std::function<Clock::time_point()>;

  /// How long a request to a node may go unanswered before a warning.
  static constexpr std::chrono::seconds kRequestTimeout{10};

  /// One allowlist entry; empty `parameters` => mirror all of the node's.
  struct NodeBinding
  {
    std::string ros_node;
    std::vector<std::string> parameters;
  };

  /// How the runner acts on the world (the node supplies these). Those that
  /// talk to \p node call \p done with the answer, later.
  struct Effects
  {
    /// Ask for tick() at \p when (or later). Optional: without it nothing
    /// watches the requests.
    std::function<void(Clock::time_point when)> wake_at;
    /// Ids of the node's instances in the ROS graph; a new id is a new
    /// instance. A crashed instance may stay listed for a while.
    std::function<std::vector<std::string>(const std::string & node)> node_instances;
    /// Fetch the node's shadow: the answer is shadow_reply() or
    /// shadow_not_found().
    std::function<void(const std::string & node)> fetch;
    std::function<void(
        const std::string & node,
        std::function<void(const std::vector<std::string> & names)> done)> list_parameters;
    /// The types of the declared parameters \p names, in order.
    std::function<void(
        const std::string & node, const std::vector<std::string> & names,
        std::function<void(const std::vector<rclcpp::ParameterType> & types)> done)>
    get_parameter_types;
    std::function<void(
        const std::string & node, const std::vector<std::string> & names,
        std::function<void(const std::vector<rclcpp::Parameter> & values)> done)> get_parameters;
    /// One result per parameter, in order.
    std::function<void(
        const std::string & node, const std::vector<rclcpp::Parameter> & parameters,
        std::function<void(const std::vector<rcl_interfaces::msg::SetParametersResult> & results)>
        done)> set_parameters;
    /// Report \p json (a JSON object of keys) to the node's shadow.
    std::function<void(const std::string & node, const std::string & json)> report;
  };

  /// "/local_costmap/local_costmap" -> "local_costmap_local_costmap": the
  /// shadow name for a node (leading '/' dropped, interior '/' -> '_').
  static std::string sanitize_node_name(const std::string & node_name);

  /// \p bindings are the targets (see parse_parameters_allowlist()). Target
  /// nodes already running are synced at once, as if they had just started.
  ParameterShadowRunner(
    Effects effects, std::vector<NodeBinding> bindings, rclcpp::Logger logger,
    NowFn now = & Clock::now);

  const std::vector<NodeBinding> & bindings() const {return bindings_;}

  // ---- Events ----
  /// Time has come to look at the requests to nodes (see Effects::wake_at):
  /// each one unanswered for kRequestTimeout is warned about, once.
  void tick(Clock::time_point now);
  /// The ROS graph changed: a target node may have started.
  void graph_changed();
  /// The connection to AWS is back: deltas published meanwhile were lost, so
  /// the shadows of the nodes that are running are fetched.
  void reconnected();
  /// \p node's shadow has a delta: desired values to set. A value whose
  /// desired value and timestamp were already acted on is not set again,
  /// unless the parameter has changed on the robot since: AWS repeats the
  /// delta after each report while a value stays unapplied (the node rejected
  /// it, or it did not fit), and acting on it again would loop.
  void delta(const std::string & node, const std::string & payload);
  /// \p node's shadow was fetched (get/accepted): sync the node from its
  /// desired values.
  void shadow_reply(const std::string & node, const std::string & payload);
  /// \p node's shadow does not exist (get/rejected 404): report the node's
  /// values, which creates it.
  void shadow_not_found(const std::string & node);
  /// \p node's parameter event: \p changed holds its new and changed
  /// parameters, \p deleted the names of those it deleted.
  void parameters_changed(
    const std::string & node, const std::vector<rclcpp::Parameter> & changed,
    const std::vector<std::string> & deleted);

private:
  struct Target
  {
    NodeBinding binding;
    std::set<std::string> instances;  ///< the node's instance ids last seen
    /// By parameter, the desired value last acted on and its metadata, as
    /// {"value": ..., "metadata": ...}.
    std::map<std::string, Json::Value> last_desired;
    /// By parameter, the values set by the bridge whose parameter event has
    /// not come back yet.
    std::map<std::string, std::vector<rclcpp::ParameterValue>> echoes;
    /// The parameters the shadow has a `_status` entry for: from the fetched
    /// shadow's reported state and the bridge's own reports since.
    std::set<std::string> statuses;
  };

  // Fetches the shadow of each target node that has a new instance.
  void check_instances();
  bool running(const std::string & node) const;
  bool allowlisted(const Target & target, const std::string & name) const;
  // Logs each value of \p status (name -> {successful, reason}) that was not set.
  void log_not_set(const std::string & node, const Json::Value & status);
  // Reports all of the node's current values, with \p status as `_status`.
  void report_current(const std::string & node, const Json::Value & status);
  // The `_status` to report: \p failures, plus null for each of \p cleared
  // that has an entry and is not in \p failures. Updates target.statuses.
  static Json::Value status_update(
    Target & target, const Json::Value & failures, const std::set<std::string> & cleared);
  // Sets \p values (allowlisted keys only) on the node, then reports. With
  // \p sync (a fetched shadow), values the node already holds are not set
  // again and all of the node's values are reported; otherwise the values set
  // are.
  void apply(const std::string & node, const Json::Value & values, bool sync);
  // Sets \p names from \p values, each converted to its type in \p type_of
  // (absent = undeclared, type inferred), except those equal to \p current,
  // then reports as apply() says.
  void set_parameters(
    const std::string & node, const std::vector<std::string> & names,
    const Json::Value & values, const std::map<std::string, uint8_t> & type_of,
    const std::map<std::string, rclcpp::ParameterValue> & current, bool sync);
  // Removes one echo of \p value for \p name; false if there is none.
  static bool take_echo(
    Target & target, const std::string & name,
    const rclcpp::ParameterValue & value);

  // A request to \p node (named \p what in the warning) is outstanding until
  // the returned \p done, which wraps the given one, is called.
  template<typename Answer>
  std::function<void(const Answer & )> watched(
    const std::string & node, const char * what, std::function<void(const Answer &)> done);

  struct Request
  {
    std::string node;
    std::string what;
    Clock::time_point deadline;
  };

  Effects effects_;
  rclcpp::Logger logger_;
  NowFn now_;
  std::vector<NodeBinding> bindings_;
  std::map<std::string, Target> targets_;  // by ros_node
  std::map<uint64_t, Request> requests_;   // outstanding, by id
  uint64_t next_request_ = 0;
};

/// The longest named shadow name AWS IoT accepts.
constexpr size_t kMaxShadowNameLength = 64;

/// The targets in an `allowlist` array (`[{ ros_node, parameters }]`); a
/// non-array gives none. An entry is skipped, with a warning in
/// \p warnings, if it is not an object, has no `ros_node` string, has another
/// key, repeats an earlier entry's node, names a node whose shadow name would be
/// longer than AWS IoT allows (kMaxShadowNameLength), or has `parameters` that
/// are not an array of strings (it would otherwise mirror all of the node's), names a
/// node in \p bridge_namespace or a relative one (self-lockout: the bridge's own nodes
/// must not be reconfigured from the cloud), or a `ros_node` that is not an absolute
/// name of letters, digits, underscores and slashes.
std::vector<ParameterShadowRunner::NodeBinding> parse_parameters_allowlist(
  const Json::Value & allowlist, const std::string & bridge_namespace,
  std::vector<std::string> & warnings);

}  // namespace common
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__COMMON__PARAMETER_SHADOW_RUNNER_HPP_
