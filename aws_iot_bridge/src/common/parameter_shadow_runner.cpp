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

#include "aws_iot_bridge/common/parameter_shadow_runner.hpp"

#include <algorithm>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "aws_iot_bridge/common/json_util.hpp"
#include "aws_iot_bridge/common/ros_names.hpp"
#include "aws_iot_bridge/common/param_json.hpp"
#include "rclcpp/logging.hpp"

namespace aws_iot_bridge
{
namespace common
{

namespace
{
// The desired parameters in a shadow delta: {"state": {<keys>}}, the same with
// a "desired" inside "state", or a bare object of keys.
Json::Value desired_params(const Json::Value & doc)
{
  if (!doc.isObject()) {
    return Json::Value();
  }
  if (!doc.isMember("state")) {
    return doc;
  }
  const Json::Value & state = doc["state"];
  if (!state.isObject()) {
    return Json::Value();
  }
  return state.isMember("desired") ? state["desired"] : state;
}
}  // namespace

std::string ParameterShadowRunner::sanitize_node_name(const std::string & node_name)
{
  std::string s = node_name;
  if (!s.empty() && s.front() == '/') {
    s.erase(s.begin());
  }
  std::replace(s.begin(), s.end(), '/', '_');
  return s;
}

ParameterShadowRunner::ParameterShadowRunner(
  Effects effects, std::vector<NodeBinding> bindings, rclcpp::Logger logger, NowFn now)
: effects_(std::move(effects)), logger_(std::move(logger)), now_(std::move(now)),
  bindings_(std::move(bindings))
{
  for (const auto & binding : bindings_) {
    targets_[binding.ros_node] = Target{binding, {}, {}, {}, {}};
  }
  check_instances();
}

template<typename Answer>
std::function<void(const Answer & )> ParameterShadowRunner::watched(
  const std::string & node, const char * what, std::function<void(const Answer &)> done)
{
  const uint64_t id = next_request_++;
  const auto deadline = now_() + kRequestTimeout;
  requests_[id] = Request{node, what, deadline};
  if (effects_.wake_at) {
    effects_.wake_at(deadline);
  }
  return [this, id, done = std::move(done)](const Answer & answer) {
           requests_.erase(id);
           done(answer);
         };
}

void ParameterShadowRunner::tick(Clock::time_point now)
{
  std::optional<Clock::time_point> next;
  for (auto it = requests_.begin(); it != requests_.end(); ) {
    if (it->second.deadline <= now) {
      RCLCPP_WARN(
        logger_,
        "%s: no answer to %s after %lld s; the node may be busy or gone, or something may block "
        "the request (access control of the middleware can drop it without an error)",
        it->second.node.c_str(), it->second.what.c_str(),
        static_cast<long long>(kRequestTimeout.count()));  // NOLINT(runtime/int)
      it = requests_.erase(it);
    } else {
      next = next ? std::min(*next, it->second.deadline) : it->second.deadline;
      ++it;
    }
  }
  // Only the earliest wake-up asked for is kept, so ask again for the next.
  if (next && effects_.wake_at) {
    effects_.wake_at(*next);
  }
}

void ParameterShadowRunner::graph_changed()
{
  check_instances();
}

void ParameterShadowRunner::check_instances()
{
  for (const auto & binding : bindings_) {
    const std::string & node = binding.ros_node;
    Target & target = targets_.at(node);
    const auto ids = effects_.node_instances(node);
    if (ids.empty()) {
      target.instances.clear();
      continue;
    }
    const bool started = std::any_of(
      ids.begin(), ids.end(),
      [&](const std::string & id) {return target.instances.count(id) == 0;});
    target.instances = std::set<std::string>(ids.begin(), ids.end());
    if (started) {
      RCLCPP_INFO(logger_, "%s started; fetching its shadow", node.c_str());
      target.echoes.clear();  // a set whose answer never came, to an old instance
      effects_.fetch(node);
    }
  }
}

bool ParameterShadowRunner::running(const std::string & node) const
{
  const auto target = targets_.find(node);
  return target != targets_.end() && !target->second.instances.empty();
}

void ParameterShadowRunner::reconnected()
{
  for (const auto & binding : bindings_) {
    if (running(binding.ros_node)) {
      effects_.fetch(binding.ros_node);
    }
  }
}

void ParameterShadowRunner::shadow_reply(const std::string & node, const std::string & payload)
{
  if (!running(node)) {
    return;  // fetched again when the node starts
  }
  Target & target = targets_.at(node);
  Json::Value doc;
  std::string error;
  if (!parse_json(payload, doc, error) || !doc.isObject() || !doc["state"].isObject()) {
    RCLCPP_ERROR(logger_, "unusable shadow document for %s", node.c_str());
    report_current(node, Json::Value(Json::objectValue));
    return;
  }
  const Json::Value & reported = doc["state"]["reported"];
  target.statuses.clear();
  if (reported.isObject() && reported["_status"].isObject()) {
    for (const auto & name : reported["_status"].getMemberNames()) {
      target.statuses.insert(name);
    }
  }
  const Json::Value & desired = doc["state"]["desired"];
  if (!desired.isObject()) {
    report_current(node, Json::Value(Json::objectValue));
    return;
  }
  // What a delta repeats after the sync reports is not set again.
  const Json::Value metadata = doc["metadata"].isObject() ?
    doc["metadata"]["desired"] : Json::Value();
  target.last_desired.clear();
  for (const auto & name : desired.getMemberNames()) {
    Json::Value entry(Json::objectValue);
    entry["value"] = desired[name];
    entry["metadata"] = metadata.isObject() ? metadata.get(name, Json::Value()) : Json::Value();
    target.last_desired[name] = entry;
  }
  apply(node, desired, /*sync=*/true);
}

void ParameterShadowRunner::shadow_not_found(const std::string & node)
{
  if (running(node)) {
    RCLCPP_INFO(
      logger_, "%s: its shadow does not exist; creating it with the node's values", node.c_str());
    report_current(node, Json::Value(Json::objectValue));
  }
}

void ParameterShadowRunner::delta(const std::string & node, const std::string & payload)
{
  const auto target = targets_.find(node);
  if (target == targets_.end()) {
    return;
  }
  Json::Value doc;
  std::string error;
  if (!parse_json(payload, doc, error)) {
    RCLCPP_ERROR(logger_, "param delta parse error for %s: %s", node.c_str(), error.c_str());
    return;
  }
  const Json::Value values = desired_params(doc);
  if (!values.isObject()) {
    return;
  }
  if (!running(node)) {
    RCLCPP_INFO(
      logger_, "%s is not running; its shadow is applied when it starts", node.c_str());
    return;
  }
  // A delta's metadata is that of the desired values: a report does not change
  // it, a new desired write (even of the same value) does.
  const Json::Value & metadata = doc["metadata"];
  Json::Value fresh(Json::objectValue);
  for (const auto & name : values.getMemberNames()) {
    Json::Value entry(Json::objectValue);
    entry["value"] = values[name];
    entry["metadata"] = metadata.isObject() ? metadata.get(name, Json::Value()) : Json::Value();
    auto & last = target->second.last_desired[name];
    if (last == entry) {
      continue;
    }
    last = entry;
    fresh[name] = values[name];
  }
  if (!fresh.empty()) {
    apply(node, fresh, /*sync=*/false);
  }
}

void ParameterShadowRunner::parameters_changed(
  const std::string & node, const std::vector<rclcpp::Parameter> & changed,
  const std::vector<std::string> & deleted)
{
  const auto found = targets_.find(node);
  if (found == targets_.end() || !running(node)) {
    return;  // a starting node is reported in full by its sync
  }
  Target & target = found->second;
  Json::Value reported(Json::objectValue);
  for (const auto & parameter : changed) {
    const std::string & name = parameter.get_name();
    if (!allowlisted(target, name) || take_echo(target, name, parameter.get_parameter_value())) {
      continue;
    }
    target.last_desired.erase(name);  // a delta for it is acted on again
    reported[name] = parameter_value_to_json(parameter.get_parameter_value());
    RCLCPP_INFO(
      logger_, "%s: %s changed on the robot to %s", node.c_str(), name.c_str(),
      dump_json(reported[name]).c_str());
  }
  for (const auto & name : deleted) {
    if (!allowlisted(target, name)) {
      continue;
    }
    target.last_desired.erase(name);
    reported[name] = Json::Value();  // removes the key from reported
    RCLCPP_INFO(logger_, "%s: %s deleted on the robot", node.c_str(), name.c_str());
  }
  if (!reported.empty()) {
    effects_.report(node, dump_json(reported));
  }
}

bool ParameterShadowRunner::allowlisted(const Target & target, const std::string & name) const
{
  const auto & subset = target.binding.parameters;
  return subset.empty() || std::find(subset.begin(), subset.end(), name) != subset.end();
}

bool ParameterShadowRunner::take_echo(
  Target & target, const std::string & name, const rclcpp::ParameterValue & value)
{
  const auto found = target.echoes.find(name);
  if (found == target.echoes.end()) {
    return false;
  }
  auto & values = found->second;
  const auto echo = std::find(values.begin(), values.end(), value);
  if (echo == values.end()) {
    return false;
  }
  values.erase(echo);
  if (values.empty()) {
    target.echoes.erase(found);
  }
  return true;
}

void ParameterShadowRunner::apply(
  const std::string & node, const Json::Value & values, bool sync)
{
  // The requested parameters, limited to the allowlisted subset if there is one.
  std::vector<std::string> names;
  const Target & target = targets_.at(node);
  for (const auto & name : values.getMemberNames()) {
    if (allowlisted(target, name)) {
      names.push_back(name);
    }
  }
  if (names.empty()) {
    if (sync) {
      report_current(node, Json::Value(Json::objectValue));
    }
    return;
  }

  // Each value is converted to the parameter's declared type. The node answers
  // a type request with nothing if any name in it is undeclared, so first find
  // which names it declares.
  effects_.list_parameters(
    node, watched<std::vector<std::string>>(
      node, "list_parameters",
      [this, node, names, values, sync](const std::vector<std::string> & listed) {
        const std::set<std::string> declared(listed.begin(), listed.end());
        std::vector<std::string> typed;
        for (const auto & name : names) {
          if (declared.count(name) != 0) {
            typed.push_back(name);
          }
        }
        if (typed.empty()) {
          set_parameters(node, names, values, {}, {}, sync);
          return;
        }
        effects_.get_parameter_types(
          node, typed, watched<std::vector<rclcpp::ParameterType>>(
            node, "get_parameter_types",
            [this, node, names, values, typed, sync](
              const std::vector<rclcpp::ParameterType> & types) {
              std::map<std::string, uint8_t> type_of;
              for (size_t i = 0; i < typed.size() && i < types.size(); ++i) {
                type_of[typed[i]] = static_cast<uint8_t>(types[i]);
              }
              if (!sync) {
                set_parameters(node, names, values, type_of, {}, false);
                return;
              }
              effects_.get_parameters(
                node, typed, watched<std::vector<rclcpp::Parameter>>(
                  node, "get_parameters",
                  [this, node, names, values, type_of](
                    const std::vector<rclcpp::Parameter> & held) {
                    std::map<std::string, rclcpp::ParameterValue> current;
                    for (const auto & parameter : held) {
                      current[parameter.get_name()] = parameter.get_parameter_value();
                    }
                    set_parameters(node, names, values, type_of, current, true);
                  }));
            }));
      }));
}

void ParameterShadowRunner::set_parameters(
  const std::string & node, const std::vector<std::string> & names,
  const Json::Value & values, const std::map<std::string, uint8_t> & type_of,
  const std::map<std::string, rclcpp::ParameterValue> & current, bool sync)
{
  Target & target = targets_.at(node);
  // A value that does not fit its parameter's type is not sent; it is reported
  // under _status like a value the node rejects.
  Json::Value status(Json::objectValue);
  std::vector<rclcpp::Parameter> to_set;
  for (const auto & name : names) {
    const auto type = type_of.find(name);
    rclcpp::ParameterValue value;
    std::string error;
    if (!json_to_parameter_value(
        values[name], type == type_of.end() ? 0 : type->second, value, error))
    {
      status[name]["successful"] = false;
      status[name]["reason"] = error;
      continue;
    }
    const auto held = current.find(name);
    if (held == current.end() || !(held->second == value)) {
      to_set.emplace_back(name, value);
    }
  }

  // A sync reports all of the node's values; a delta the values it set.
  const auto report = [this, node, sync](Json::Value reported, const Json::Value & status) {
      if (sync) {
        report_current(node, status);
        return;
      }
      // The parameters set have no failure any more.
      std::set<std::string> set;
      for (const auto & name : reported.getMemberNames()) {
        set.insert(name);
      }
      const Json::Value update = status_update(targets_.at(node), status, set);
      if (!update.empty()) {
        reported["_status"] = update;
      }
      if (!reported.empty()) {
        effects_.report(node, dump_json(reported));
      }
    };
  if (to_set.empty()) {
    log_not_set(node, status);
    report(Json::Value(Json::objectValue), status);
    return;
  }
  for (const auto & parameter : to_set) {
    target.echoes[parameter.get_name()].push_back(parameter.get_parameter_value());
  }
  effects_.set_parameters(
    node, to_set,
    watched<std::vector<rcl_interfaces::msg::SetParametersResult>>(
      node, "set_parameters",
      [this, node, to_set, status,
      report](const std::vector<rcl_interfaces::msg::SetParametersResult> & results) {
        Json::Value set(Json::objectValue);
        Json::Value all = status;
        for (size_t i = 0; i < to_set.size(); ++i) {
          const std::string & name = to_set[i].get_name();
          if (i < results.size() && results[i].successful) {
            set[name] = parameter_value_to_json(to_set[i].get_parameter_value());
            RCLCPP_INFO(
              logger_, "%s: %s set to %s from its shadow", node.c_str(), name.c_str(),
              dump_json(set[name]).c_str());
            continue;
          }
          take_echo(targets_.at(node), name, to_set[i].get_parameter_value());  // no event comes
          if (i < results.size()) {
            all[name]["successful"] = false;
            all[name]["reason"] = results[i].reason;
          }
        }
        log_not_set(node, all);
        report(set, all);
      }));
}

Json::Value ParameterShadowRunner::status_update(
  Target & target, const Json::Value & failures, const std::set<std::string> & cleared)
{
  Json::Value update = failures.isObject() ? failures : Json::Value(Json::objectValue);
  for (const auto & name : cleared) {
    if (target.statuses.count(name) != 0 && !update.isMember(name)) {
      update[name] = Json::Value();  // null removes the entry from the shadow
      target.statuses.erase(name);
    }
  }
  for (const auto & name : update.getMemberNames()) {
    if (!update[name].isNull()) {
      target.statuses.insert(name);
    }
  }
  return update;
}

void ParameterShadowRunner::log_not_set(const std::string & node, const Json::Value & status)
{
  for (const auto & name : status.getMemberNames()) {
    RCLCPP_WARN(
      logger_, "%s: %s not set from its shadow: %s", node.c_str(), name.c_str(),
      status[name]["reason"].asString().c_str());
  }
}

void ParameterShadowRunner::report_current(const std::string & node, const Json::Value & status)
{
  const auto report_values =
    [this, node, status](const std::vector<rclcpp::Parameter> & values) {
      Target & target = targets_.at(node);
      Json::Value reported(Json::objectValue);
      for (const auto & value : values) {
        reported[value.get_name()] = parameter_value_to_json(value.get_parameter_value());
      }
      // A full report: only \p status are failures now.
      const std::set<std::string> known = target.statuses;
      const Json::Value update = status_update(target, status, known);
      if (!update.empty()) {
        reported["_status"] = update;
      }
      if (!reported.empty()) {
        effects_.report(node, dump_json(reported));
      }
    };
  const auto & subset = targets_.at(node).binding.parameters;
  if (!subset.empty()) {
    effects_.get_parameters(
      node, subset,
      watched<std::vector<rclcpp::Parameter>>(node, "get_parameters", report_values));
    return;
  }
  effects_.list_parameters(
    node, watched<std::vector<std::string>>(
      node, "list_parameters",
      [this, node, report_values](const std::vector<std::string> & names) {
        if (names.empty()) {
          report_values({});
          return;
        }
        effects_.get_parameters(
          node, names,
          watched<std::vector<rclcpp::Parameter>>(node, "get_parameters", report_values));
      }));
}

std::vector<ParameterShadowRunner::NodeBinding> parse_parameters_allowlist(
  const Json::Value & allowlist, const std::string & bridge_namespace,
  std::vector<std::string> & warnings)
{
  std::vector<ParameterShadowRunner::NodeBinding> bindings;
  if (!allowlist.isArray()) {
    return bindings;
  }
  for (const auto & entry : allowlist) {
    if (!entry.isObject() || !entry["ros_node"].isString() ||
      entry["ros_node"].asString().empty())
    {
      warnings.push_back("skipping a parameters_bridge entry without a \"ros_node\" string");
      continue;
    }
    ParameterShadowRunner::NodeBinding binding;
    binding.ros_node = entry["ros_node"].asString();
    const std::string skipped = "ros_node " + binding.ros_node + ": skipped; ";
    const std::string unexpected = unexpected_key(entry, {"ros_node", "parameters"});
    if (!unexpected.empty()) {
      warnings.push_back(skipped + "unexpected key \"" + unexpected + "\"");
      continue;
    }
    if (std::any_of(
        bindings.begin(), bindings.end(),
        [&](const ParameterShadowRunner::NodeBinding & b) {return b.ros_node == binding.ros_node;}))
    {
      warnings.push_back(skipped + "listed twice, the earlier entry applies");
      continue;
    }
    const std::string shadow = ParameterShadowRunner::sanitize_node_name(binding.ros_node);
    if (shadow.size() > kMaxShadowNameLength) {
      warnings.push_back(
        skipped + "its shadow name '" + shadow + "' is " + std::to_string(shadow.size()) +
        " characters; AWS IoT allows " + std::to_string(kMaxShadowNameLength));
      continue;
    }
    if (entry.isMember("parameters")) {
      const Json::Value & names = entry["parameters"];
      const bool ok = names.isArray() &&
        std::all_of(names.begin(), names.end(), [](const Json::Value & n) {return n.isString();});
      if (!ok) {
        warnings.push_back(skipped + "\"parameters\" must be an array of strings");
        continue;
      }
      for (const auto & name : names) {
        binding.parameters.push_back(name.asString());
      }
    }
    if (in_bridge_namespace(bridge_namespace, binding.ros_node)) {
      warnings.push_back(
        "refusing ros_node " + binding.ros_node + ": a node in the bridge's namespace " +
        bridge_namespace + " (or a relative name, which resolves into it) could disable the "
        "bridge");
      continue;
    }
    if (!is_absolute_ros_name(binding.ros_node)) {
      warnings.push_back(
        skipped + "must be an absolute name of letters, digits, underscores and /");
      continue;
    }
    bindings.push_back(std::move(binding));
  }
  return bindings;
}

}  // namespace common
}  // namespace aws_iot_bridge
