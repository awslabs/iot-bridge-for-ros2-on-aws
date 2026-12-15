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

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "aws_iot_bridge/common/json_util.hpp"
#include "log_capture.hpp"
#include "aws_iot_bridge/common/param_json.hpp"
#include "aws_iot_bridge/common/parameter_shadow_runner.hpp"
#include "json/json.h"
#include "rclcpp/logger.hpp"
#include "rclcpp/parameter_value.hpp"

using aws_iot_bridge::common::parse_parameters_allowlist;
using aws_iot_bridge::common::ParameterShadowRunner;
using NodeBinding = ParameterShadowRunner::NodeBinding;
using Lines = std::vector<std::string>;

namespace
{
std::string join(const std::vector<std::string> & names)
{
  std::string out;
  for (const auto & name : names) {
    out += (out.empty() ? "" : ",") + name;
  }
  return out;
}

Json::Value parse(const std::string & text)
{
  Json::Value doc;
  std::string error;
  EXPECT_TRUE(aws_iot_bridge::common::parse_json(text, doc, error)) << error;
  return doc;
}

// The targets of \p allowlist (a JSON array, as text), for a bridge in
// /aws_iot_bridge.
std::vector<NodeBinding> bindings_of(const std::string & allowlist, Lines & warnings)
{
  return parse_parameters_allowlist(parse(allowlist), "/aws_iot_bridge", warnings);
}
}  // namespace

// ---- Shadow names ----
TEST(ParameterShadowNameTest, DropsLeadingSlashAndReplacesInterior)
{
  EXPECT_EQ(ParameterShadowRunner::sanitize_node_name("/controller_server"), "controller_server");
  EXPECT_EQ(
    ParameterShadowRunner::sanitize_node_name("/local_costmap/local_costmap"),
    "local_costmap_local_costmap");
  EXPECT_EQ(ParameterShadowRunner::sanitize_node_name("/amcl"), "amcl");
  EXPECT_EQ(ParameterShadowRunner::sanitize_node_name("no_slash"), "no_slash");
}

// ---- The allowlist ----
TEST(ParseParametersAllowlistTest, AnEmptyOrNonArrayAllowlistHasNoTargets)
{
  for (const char * allowlist : {"[]", "{}", "null"}) {
    Lines warnings;
    EXPECT_TRUE(bindings_of(allowlist, warnings).empty()) << allowlist;
    EXPECT_TRUE(warnings.empty());
  }
}

TEST(ParseParametersAllowlistTest, EntriesBecomeBindings)
{
  Lines warnings;
  const auto bindings = bindings_of(
    R"([
      {"ros_node":"/controller_server"},
      {"ros_node":"/local_costmap/local_costmap","parameters":["robot_radius","a.b"]},
      {"ros_node":"/amcl","parameters":[]}
    ])",
    warnings);
  EXPECT_TRUE(warnings.empty());
  ASSERT_EQ(bindings.size(), 3u);
  EXPECT_EQ(bindings[0].ros_node, "/controller_server");
  EXPECT_TRUE(bindings[0].parameters.empty());  // all of its parameters
  EXPECT_EQ(bindings[1].ros_node, "/local_costmap/local_costmap");
  EXPECT_EQ(bindings[1].parameters, (Lines{"robot_radius", "a.b"}));
  EXPECT_EQ(bindings[2].ros_node, "/amcl");
  EXPECT_TRUE(bindings[2].parameters.empty());
}

// Self-lockout: the cloud must not reconfigure the bridge's own nodes (e.g. the
// connection's parameters). A relative name resolves into the bridge's namespace.
TEST(ParseParametersAllowlistTest, TheBridgesOwnNodesAndRelativeNamesAreRefused)
{
  Lines warnings;
  const auto bindings = bindings_of(
    R"([{"ros_node":"/aws_iot_bridge/connection"}, {"ros_node":"/aws_iot_bridge"},
        {"ros_node":"amcl"}, {"ros_node":"/aws_iot_bridge_other"}])",
    warnings);
  ASSERT_EQ(bindings.size(), 1u);
  EXPECT_EQ(bindings[0].ros_node, "/aws_iot_bridge_other") << "only a name inside is refused";
  const std::string why =
    ": a node in the bridge's namespace /aws_iot_bridge (or a relative name, which resolves "
    "into it) could disable the bridge";
  EXPECT_EQ(
    warnings, (Lines{
    "refusing ros_node /aws_iot_bridge/connection" + why,
    "refusing ros_node /aws_iot_bridge" + why, "refusing ros_node amcl" + why}));
}

TEST(ParseParametersAllowlistTest, UnderAPushedNamespaceTheBridgesNamespaceIsRefused)
{
  Lines warnings;
  const auto bindings = parse_parameters_allowlist(
    parse(R"([{"ros_node":"/robot1/aws_iot_bridge/connection"}, {"ros_node":"/robot1/amcl"}])"),
    "/robot1/aws_iot_bridge", warnings);
  ASSERT_EQ(bindings.size(), 1u);
  EXPECT_EQ(bindings[0].ros_node, "/robot1/amcl");
  EXPECT_EQ(warnings.size(), 1u);
}

TEST(ParseParametersAllowlistTest, ANameThatIsNotAnAbsoluteRosNameIsSkipped)
{
  Lines warnings;
  EXPECT_TRUE(bindings_of(R"([{"ros_node":"/a-b"}, {"ros_node":"/a//b"}])", warnings).empty());
  EXPECT_EQ(
    warnings, (Lines{
    "ros_node /a-b: skipped; must be an absolute name of letters, digits, underscores and /",
    "ros_node /a//b: skipped; must be an absolute name of letters, digits, underscores and /"}));
}

// A bad entry must not widen what is mirrored: `parameters` that cannot be
// read as a list of names would otherwise mean all of the node's parameters.
TEST(ParseParametersAllowlistTest, BadEntriesAreSkippedWithAWarning)
{
  Lines warnings;
  const auto bindings = bindings_of(
    R"([
      "/a",
      5,
      {},
      {"ros_node":{}},
      {"ros_node":5},
      {"ros_node":""},
      {"ros_node":"/b","parameters":"p"},
      {"ros_node":"/c","parameters":["p",1]},
      {"ros_node":"/d","parameters":{}},
      {"ros_node":"/e","param":["p"]},
      {"ros_node":"/ok"}
    ])",
    warnings);
  ASSERT_EQ(bindings.size(), 1u);
  EXPECT_EQ(bindings[0].ros_node, "/ok");
  const std::string no_node = "skipping a parameters_bridge entry without a \"ros_node\" string";
  const std::string bad_names = ": skipped; \"parameters\" must be an array of strings";
  EXPECT_EQ(
    warnings, (Lines{
    no_node, no_node, no_node, no_node, no_node, no_node,
    "ros_node /b" + bad_names, "ros_node /c" + bad_names, "ros_node /d" + bad_names,
    "ros_node /e: skipped; unexpected key \"param\""}));
}

// bindings() and the targets must agree: the first entry for a node applies.
TEST(ParseParametersAllowlistTest, RepeatedNodeIsSkippedWithAWarning)
{
  Lines warnings;
  const auto bindings = bindings_of(
    R"([
      {"ros_node":"/a","parameters":["x"]},
      {"ros_node":"/b"},
      {"ros_node":"/a","parameters":["y"]}
    ])",
    warnings);
  ASSERT_EQ(bindings.size(), 2u);
  EXPECT_EQ(bindings[0].parameters, (Lines{"x"}));
  EXPECT_EQ(bindings[1].ros_node, "/b");
  EXPECT_EQ(warnings, (Lines{"ros_node /a: skipped; listed twice, the earlier entry applies"}));
}

// AWS IoT refuses a shadow name over 64 characters, so the node is not mirrored at all.
TEST(ParseParametersAllowlistTest, NodeWithTooLongAShadowNameIsSkippedWithAWarning)
{
  const std::string longest = "/" + std::string(30, 'a') + "/" + std::string(33, 'b');  // 64
  const std::string too_long = "/" + std::string(65, 'c');
  Lines warnings;
  const auto bindings = bindings_of(
    R"([{"ros_node":")" + longest + R"("},{"ros_node":")" + too_long + R"("}])",
    warnings);
  ASSERT_EQ(bindings.size(), 1u);
  EXPECT_EQ(bindings[0].ros_node, longest);
  EXPECT_EQ(
    warnings, (Lines{"ros_node " + too_long + ": skipped; its shadow name '" +
      too_long.substr(1) + "' is 65 characters; AWS IoT allows 64"}));
}

// Records every request the runner makes, in order, as one line each, and holds
// the node's answer to it until the test delivers it (run()). The query
// node_instances answers from the fixture's state and is not recorded.
class ParameterShadowRunnerTest : public ::testing::Test
{
protected:
  ParameterShadowRunnerTest()
  {
    ParameterShadowRunner::Effects & effects = effects_;
    effects.node_instances = [this](const std::string & node) {
        const auto it = instances_.find(node);
        return it == instances_.end() ? Lines{} : it->second;
      };
    effects.fetch = [this](const std::string & node) {record("fetch " + node);};
    effects.list_parameters = [this](
      const std::string & node, std::function<void(const Lines &)> done) {
        record("list " + node);
        answers_.push_back([this, done]() {done(declared_);});
      };
    effects.get_parameter_types = [this](
      const std::string & node, const Lines & names,
      std::function<void(const std::vector<rclcpp::ParameterType> &)> done) {
        record("types " + node + " " + join(names));
        answers_.push_back(
          [this, names, done]() {
            std::vector<rclcpp::ParameterType> types;
            for (const auto & name : names) {
              types.push_back(types_.at(name));
            }
            done(types);
          });
      };
    effects.get_parameters = [this](
      const std::string & node, const Lines & names,
      std::function<void(const std::vector<rclcpp::Parameter> &)> done) {
        record("get " + node + " " + join(names));
        answers_.push_back(
          [this, names, done]() {
            std::vector<rclcpp::Parameter> values;
            for (const auto & name : names) {
              if (values_.count(name) != 0) {
                values.emplace_back(name, values_.at(name));
              }
            }
            done(values);
          });
      };
    effects.set_parameters = [this](
      const std::string & node, const std::vector<rclcpp::Parameter> & parameters,
      std::function<void(const std::vector<rcl_interfaces::msg::SetParametersResult> &)> done) {
        std::string line = "set " + node;
        for (const auto & p : parameters) {
          line += " " + p.get_name() + ":" + rclcpp::to_string(p.get_type()) + "=" +
            aws_iot_bridge::common::dump_json(
            aws_iot_bridge::common::parameter_value_to_json(p.get_parameter_value()));
        }
        record(line);
        answers_.push_back(
          [this, parameters, done]() {
            std::vector<rcl_interfaces::msg::SetParametersResult> results;
            for (const auto & p : parameters) {
              rcl_interfaces::msg::SetParametersResult result;
              const auto rejected = rejected_.find(p.get_name());
              result.successful = rejected == rejected_.end();
              result.reason = result.successful ? "" : rejected->second;
              results.push_back(result);
            }
            done(results);
          });
      };
    effects.report = [this](const std::string & node, const std::string & json) {
        record("report " + node + " " + json);
      };
    effects.wake_at = [this](ParameterShadowRunner::Clock::time_point when) {
        wakes_.push_back(when);
      };
    make({});
  }

  // The runner, for \p bindings.
  void make(std::vector<NodeBinding> bindings)
  {
    runner_ = std::make_unique<ParameterShadowRunner>(
      effects_, std::move(bindings), rclcpp::get_logger("test"), [this]() {return now_;});
  }

  void record(const std::string & line) {lines_.push_back(line);}

  // The requests since the last call.
  Lines take()
  {
    Lines out;
    out.swap(lines_);
    return out;
  }

  // The node answers its oldest request.
  void run()
  {
    ASSERT_FALSE(answers_.empty());
    const auto answer = answers_.front();
    answers_.pop_front();
    answer();
  }
  void run_all()
  {
    while (!answers_.empty()) {
      run();
    }
  }

  // Mirror \p node (an instance running), all requests answered and cleared.
  void mirror(const std::string & node, const Lines & parameters = {})
  {
    instances_[node] = {"i1"};
    make({NodeBinding{node, parameters}});
    run_all();
    take();
  }

  ParameterShadowRunner::Effects effects_;
  std::unique_ptr<ParameterShadowRunner> runner_;
  Lines lines_;
  ParameterShadowRunner::Clock::time_point now_{};  // the runner's clock
  std::vector<ParameterShadowRunner::Clock::time_point> wakes_;  // asked of wake_at
  std::deque<std::function<void()>> answers_;
  std::map<std::string, Lines> instances_;  // node -> instance ids in the graph
  Lines declared_;
  std::map<std::string, rclcpp::ParameterType> types_;
  std::map<std::string, rclcpp::ParameterValue> values_;
  std::map<std::string, std::string> rejected_;  // name -> reason
};

// ---- Node instances ----
TEST_F(ParameterShadowRunnerTest, ATargetNodeThatIsRunningIsFetchedAtOnce)
{
  instances_["/a"] = {"i1"};
  make({NodeBinding{"/a", {}}, NodeBinding{"/b", {}}});
  EXPECT_EQ(take(), (Lines{"fetch /a"}));
}

TEST_F(ParameterShadowRunnerTest, ANodeIsFetchedEachTimeAnInstanceOfItStarts)
{
  make({NodeBinding{"/a", {}}});
  EXPECT_TRUE(take().empty());

  instances_["/a"] = {"i1"};
  runner_->graph_changed();
  EXPECT_EQ(take(), (Lines{"fetch /a"}));
  runner_->graph_changed();
  EXPECT_TRUE(take().empty()) << "fetched again for the same instance";

  // It crashed and restarted: the dead instance is still listed for a while.
  instances_["/a"] = {"i1", "i2"};
  runner_->graph_changed();
  EXPECT_EQ(take(), (Lines{"fetch /a"}));
  instances_["/a"] = {"i2"};
  runner_->graph_changed();
  EXPECT_TRUE(take().empty());

  // It stopped, then started again.
  instances_["/a"] = {};
  runner_->graph_changed();
  instances_["/a"] = {"i3"};
  runner_->graph_changed();
  EXPECT_EQ(take(), (Lines{"fetch /a"}));
}

TEST_F(ParameterShadowRunnerTest, EachNodeIsFetchedWhenItsOwnInstanceStarts)
{
  instances_["/b"] = {"b1"};
  make({NodeBinding{"/a", {}}, NodeBinding{"/b", {}}});
  EXPECT_EQ(take(), (Lines{"fetch /b"}));
  instances_["/a"] = {"a1"};
  runner_->graph_changed();
  EXPECT_EQ(take(), (Lines{"fetch /a"}));
}

// Deltas published while the connection was down are lost; a node that is not
// running is fetched when it starts instead.
TEST_F(ParameterShadowRunnerTest, ReconnectFetchesTheNodesThatAreRunning)
{
  instances_["/a"] = {"a1"};
  make({NodeBinding{"/a", {}}, NodeBinding{"/b", {}}});
  take();
  runner_->reconnected();
  EXPECT_EQ(take(), (Lines{"fetch /a"}));
}

// ---- A missing shadow ----
TEST_F(ParameterShadowRunnerTest, MissingShadowIsCreatedFromAllTheNodesValues)
{
  declared_ = {"x", "y"};
  values_ = {{"x", rclcpp::ParameterValue(1)}, {"y", rclcpp::ParameterValue(0.5)}};
  mirror("/a");
  runner_->shadow_not_found("/a");
  EXPECT_EQ(take(), (Lines{"list /a"}));
  run();
  EXPECT_EQ(take(), (Lines{"get /a x,y"}));
  run();
  EXPECT_EQ(take(), (Lines{R"(report /a {"x":1,"y":0.5})"}));
}

TEST_F(ParameterShadowRunnerTest, MissingShadowIsCreatedFromTheAllowlistedValues)
{
  values_ = {{"y", rclcpp::ParameterValue(0.5)}};
  mirror("/a", {"y"});
  runner_->shadow_not_found("/a");
  run_all();
  EXPECT_EQ(take(), (Lines{"get /a y", R"(report /a {"y":0.5})"}));
}

TEST_F(ParameterShadowRunnerTest, NodeWithoutParametersReportsNothing)
{
  mirror("/a");
  runner_->shadow_not_found("/a");
  run_all();
  EXPECT_EQ(take(), (Lines{"list /a"}));
}

TEST_F(ParameterShadowRunnerTest, MissingShadowOfANodeThatIsNotRunningIsIgnored)
{
  mirror("/a");
  instances_["/a"] = {};
  runner_->graph_changed();
  runner_->shadow_not_found("/a");
  runner_->shadow_not_found("/nobody");
  EXPECT_TRUE(take().empty());
}

// ---- A fetched shadow: the node is synced from desired ----
// After a restart the node holds its defaults while reported still shows the
// values set before, so the shadow has no delta: desired is what is applied.
TEST_F(ParameterShadowRunnerTest, DesiredValuesThatDifferFromTheNodesAreSet)
{
  declared_ = {"x", "y"};
  types_ = {
    {"x", rclcpp::ParameterType::PARAMETER_INTEGER},
    {"y", rclcpp::ParameterType::PARAMETER_DOUBLE}};
  values_ = {{"x", rclcpp::ParameterValue(1)}, {"y", rclcpp::ParameterValue(0.5)}};
  mirror("/a", {"x", "y"});

  runner_->shadow_reply(
    "/a", R"({"state":{"desired":{"x":2,"y":0.5},"reported":{"x":2,"y":0.5}}})");
  run_all();
  EXPECT_EQ(
    take(), (Lines{
    "list /a", "types /a x,y", "get /a x,y", "set /a x:integer=2", "get /a x,y",
    R"(report /a {"x":1,"y":0.5})"}));

  // A sync reports its rejections with the node's values, in one report.
  rejected_ = {{"y", "read-only"}};
  runner_->shadow_reply("/a", R"({"state":{"desired":{"y":0.75}}})");
  run_all();
  EXPECT_EQ(
    take(), (Lines{
    "list /a", "types /a y", "get /a y", "set /a y:double=0.75", "get /a x,y",
    R"(report /a {"_status":{"y":{"reason":"read-only","successful":false}},"x":1,"y":0.5})"}));
}

TEST_F(ParameterShadowRunnerTest, DesiredValuesTheNodeHoldsAreNotSetAgain)
{
  declared_ = {"x"};
  types_ = {{"x", rclcpp::ParameterType::PARAMETER_DOUBLE}};
  values_ = {{"x", rclcpp::ParameterValue(2.0)}};
  mirror("/a", {"x"});

  runner_->shadow_reply("/a", R"({"state":{"desired":{"x":2}}})");
  run_all();
  EXPECT_EQ(
    take(), (Lines{"list /a", "types /a x", "get /a x", "get /a x", R"(report /a {"x":2.0})"}));
}

TEST_F(ParameterShadowRunnerTest, ShadowWithoutDesiredValuesReportsTheCurrentOnes)
{
  values_ = {{"x", rclcpp::ParameterValue(1)}};
  mirror("/a", {"x"});
  for (const char * reply : {
    R"({"state":{"reported":{"x":1}}})", R"({"state":{"desired":{}}})",
    R"({"state":{"desired":{"y":1}}})", R"({"state":{"desired":5}})", R"({"state":5})", "[1]",
    "not json"})
  {
    runner_->shadow_reply("/a", reply);
    run_all();
    EXPECT_EQ(take(), (Lines{"get /a x", R"(report /a {"x":1})"})) << reply;
  }
}

TEST_F(ParameterShadowRunnerTest, ShadowOfANodeThatIsNotRunningIsIgnored)
{
  mirror("/a", {"x"});
  instances_["/a"] = {};
  runner_->graph_changed();
  runner_->shadow_reply("/a", R"({"state":{"desired":{"x":2}}})");
  runner_->shadow_reply("/nobody", R"({"state":{"desired":{"x":2}}})");
  EXPECT_TRUE(take().empty());
}

// AWS republishes a delta while desired differs from reported; acting on each
// one would loop whenever a value cannot be applied as asked. A delta's
// metadata is that of the desired values, so a repeat carries the same
// timestamps and a new desired write new ones.
TEST_F(ParameterShadowRunnerTest, ARepeatedDeltaIsIgnored)
{
  declared_ = {"x"};
  types_ = {{"x", rclcpp::ParameterType::PARAMETER_INTEGER}};
  values_ = {{"x", rclcpp::ParameterValue(1)}};
  rejected_ = {{"x", "too big"}};
  mirror("/a", {"x"});

  const std::string delta = R"({"state":{"x":9},"metadata":{"x":{"timestamp":100}}})";
  runner_->delta("/a", delta);
  run_all();
  EXPECT_FALSE(take().empty());

  runner_->delta("/a", delta);
  run_all();
  EXPECT_TRUE(take().empty()) << "acted on the same delta again";

  runner_->delta("/a", R"({"state":{"x":9},"metadata":{"x":{"timestamp":101}}})");
  run_all();
  EXPECT_FALSE(take().empty()) << "a new desired write of the same value was ignored";

  runner_->delta("/a", R"({"state":{"x":8},"metadata":{"x":{"timestamp":101}}})");
  run_all();
  EXPECT_FALSE(take().empty()) << "a different value was ignored";
}

TEST_F(ParameterShadowRunnerTest, OnlyTheNewValuesOfADeltaAreSet)
{
  declared_ = {"x", "y"};
  types_ = {
    {"x", rclcpp::ParameterType::PARAMETER_INTEGER},
    {"y", rclcpp::ParameterType::PARAMETER_INTEGER}};
  rejected_ = {{"x", "too big"}};
  mirror("/a");

  runner_->delta("/a", R"({"state":{"x":9},"metadata":{"x":{"timestamp":100}}})");
  run_all();
  take();
  runner_->delta(
    "/a",
    R"({"state":{"x":9,"y":2},"metadata":{"x":{"timestamp":100},"y":{"timestamp":102}}})");
  run_all();
  EXPECT_EQ(take().at(2), "set /a y:integer=2");
}

// The sync reports; AWS then sends a delta for any value the node did not take.
TEST_F(ParameterShadowRunnerTest, ADeltaRepeatingTheFetchedDesiredValuesIsIgnored)
{
  declared_ = {"x"};
  types_ = {{"x", rclcpp::ParameterType::PARAMETER_INTEGER}};
  values_ = {{"x", rclcpp::ParameterValue(1)}};
  rejected_ = {{"x", "too big"}};
  mirror("/a", {"x"});

  runner_->shadow_reply(
    "/a", R"({"state":{"desired":{"x":9}},"metadata":{"desired":{"x":{"timestamp":100}}}})");
  run_all();
  take();
  runner_->delta("/a", R"({"state":{"x":9},"metadata":{"x":{"timestamp":100}}})");
  run_all();
  EXPECT_TRUE(take().empty());
}

// ---- Delta: desired values to set ----
TEST_F(ParameterShadowRunnerTest, DeltaValuesTakeTheParametersDeclaredType)
{
  declared_ = {"max_vel", "count"};
  types_ = {
    {"max_vel", rclcpp::ParameterType::PARAMETER_DOUBLE},
    {"count", rclcpp::ParameterType::PARAMETER_INTEGER}};
  values_ = {{"max_vel", rclcpp::ParameterValue(1.0)}, {"count", rclcpp::ParameterValue(3)}};
  mirror("/a");

  runner_->delta("/a", R"({"state":{"max_vel":1,"count":3}})");
  run_all();
  EXPECT_EQ(
    take(), (Lines{
    "list /a", "types /a count,max_vel", "set /a count:integer=3 max_vel:double=1.0",
    R"(report /a {"count":3,"max_vel":1.0})"}));
}

TEST_F(ParameterShadowRunnerTest, DeltaMayBeNestedInStateAndDesiredOrBare)
{
  declared_ = {"x"};
  types_ = {{"x", rclcpp::ParameterType::PARAMETER_INTEGER}};
  values_ = {{"x", rclcpp::ParameterValue(1)}};
  mirror("/a", {"x"});
  for (const char * delta : {
    R"({"state":{"x":1}})", R"({"state":{"desired":{"x":2}}})", R"({"x":3})"})
  {
    runner_->delta("/a", delta);
    run_all();
    EXPECT_EQ(take().at(2).substr(0, 17), "set /a x:integer=") << delta;
  }
}

// The node refuses to type a request that names an undeclared parameter, so
// only the declared ones are asked about; the rest go to the node untyped.
TEST_F(ParameterShadowRunnerTest, UndeclaredParameterIsLeftToTheNodeToReject)
{
  declared_ = {"max_vel"};
  types_ = {{"max_vel", rclcpp::ParameterType::PARAMETER_DOUBLE}};
  values_ = {{"max_vel", rclcpp::ParameterValue(3.0)}};
  rejected_ = {{"no_such", "parameter not declared"}};
  mirror("/a", {"max_vel", "no_such"});

  runner_->delta("/a", R"({"state":{"no_such":1,"max_vel":3}})");
  run_all();
  EXPECT_EQ(
    take(), (Lines{
    "list /a", "types /a max_vel", "set /a max_vel:double=3.0 no_such:integer=1",
    R"(report /a {"_status":{"no_such":{"reason":"parameter not declared","successful":false}},"max_vel":3.0})"}));
}

TEST_F(ParameterShadowRunnerTest, NodeWithNoDeclaredNamesIsNotAskedForTypes)
{
  mirror("/a", {"x"});
  runner_->delta("/a", R"({"state":{"x":1}})");
  run();
  EXPECT_EQ(take(), (Lines{"list /a", "set /a x:integer=1"}));
}

// A value that does not fit is not sent (nothing is truncated); the rest of the
// delta is.
TEST_F(ParameterShadowRunnerTest, ValueThatDoesNotFitItsTypeIsReportedAndNotSet)
{
  declared_ = {"count", "max_vel"};
  types_ = {
    {"count", rclcpp::ParameterType::PARAMETER_INTEGER},
    {"max_vel", rclcpp::ParameterType::PARAMETER_DOUBLE}};
  mirror("/a", {"count", "max_vel"});

  runner_->delta("/a", R"({"state":{"count":1.5,"max_vel":2}})");
  run();
  run();
  EXPECT_EQ(
    take(), (Lines{
    "list /a", "types /a count,max_vel", "set /a max_vel:double=2.0"}));
  values_ = {{"count", rclcpp::ParameterValue(1)}, {"max_vel", rclcpp::ParameterValue(2.0)}};
  run_all();
  EXPECT_EQ(
    take(), (Lines{
    R"(report /a {"_status":{"count":{"reason":"expected an integer, got 1.5","successful":false}},"max_vel":2.0})"}));
}

TEST_F(ParameterShadowRunnerTest, NothingIsSetWhenNoValueFits)
{
  declared_ = {"count"};
  types_ = {{"count", rclcpp::ParameterType::PARAMETER_INTEGER}};
  values_ = {{"count", rclcpp::ParameterValue(1)}};
  mirror("/a", {"count"});

  runner_->delta("/a", R"({"state":{"count":"many"}})");
  run_all();
  EXPECT_EQ(
    take(), (Lines{
    "list /a", "types /a count",
    R"(report /a {"_status":{"count":{"reason":"expected an integer, got \"many\"","successful":false}}})"}));
}

TEST_F(ParameterShadowRunnerTest, ValueTheNodeRejectsIsReportedWithItsReason)
{
  declared_ = {"locked", "free"};
  types_ = {
    {"locked", rclcpp::ParameterType::PARAMETER_DOUBLE},
    {"free", rclcpp::ParameterType::PARAMETER_DOUBLE}};
  values_ = {{"locked", rclcpp::ParameterValue(1.0)}, {"free", rclcpp::ParameterValue(2.0)}};
  rejected_ = {{"locked", "read-only"}};
  mirror("/a", {"locked", "free"});

  runner_->delta("/a", R"({"state":{"locked":5.0,"free":2.0}})");
  run_all();
  const Lines out = take();
  ASSERT_EQ(out.size(), 4u);
  EXPECT_EQ(out[2], "set /a free:double=2.0 locked:double=5.0");
  EXPECT_EQ(
    out[3],
    R"(report /a {"_status":{"locked":{"reason":"read-only","successful":false}},"free":2.0})");
}

// `_status` holds only current failures: a value set after it failed has its
// entry removed (null), in the same report; later reports name no _status.
TEST_F(ParameterShadowRunnerTest, ASetAfterAFailureRemovesItsStatus)
{
  declared_ = {"locked"};
  types_ = {{"locked", rclcpp::ParameterType::PARAMETER_DOUBLE}};
  rejected_ = {{"locked", "read-only"}};
  mirror("/a", {"locked"});
  runner_->delta("/a", R"({"state":{"locked":5.0}})");
  run_all();
  EXPECT_EQ(
    take().back(),
    R"(report /a {"_status":{"locked":{"reason":"read-only","successful":false}}})");

  rejected_.clear();
  runner_->delta("/a", R"({"state":{"locked":6.0}})");
  run_all();
  EXPECT_EQ(take().back(), R"(report /a {"_status":{"locked":null},"locked":6.0})");

  runner_->delta("/a", R"({"state":{"locked":7.0}})");
  run_all();
  EXPECT_EQ(take().back(), R"(report /a {"locked":7.0})");
}

// A sync reports all the node's values, so it removes every entry the shadow
// has (as fetched, e.g. left by an earlier run) that is not failing now, and
// keeps those that still fail.
TEST_F(ParameterShadowRunnerTest, ASyncRemovesTheStatusesThatNoLongerFail)
{
  declared_ = {"x", "y"};
  types_ = {
    {"x", rclcpp::ParameterType::PARAMETER_DOUBLE},
    {"y", rclcpp::ParameterType::PARAMETER_DOUBLE}};
  values_ = {{"x", rclcpp::ParameterValue(1.0)}, {"y", rclcpp::ParameterValue(2.0)}};
  rejected_ = {{"y", "read-only"}};
  mirror("/a", {"x", "y"});

  runner_->shadow_reply(
    "/a", R"({"state":{"desired":{"x":1.0,"y":3.0},"reported":{"x":1.0,"y":2.0,"_status":{)"
    R"("x":{"reason":"not declared","successful":false},)"
    R"("y":{"reason":"not declared","successful":false},)"
    R"("gone":{"reason":"not declared","successful":false}}}}})");
  run_all();
  EXPECT_EQ(
    take().back(),
    R"(report /a {"_status":{"gone":null,"x":null,)"
    R"("y":{"reason":"read-only","successful":false}},"x":1.0,"y":2.0})");

  // Fixed on the node: the next sync (its shadow holds y's entry) removes it.
  rejected_.clear();
  runner_->shadow_reply(
    "/a", R"({"state":{"desired":{"y":3.0},"reported":{"_status":{)"
    R"("y":{"reason":"read-only","successful":false}}}}})");
  run_all();
  EXPECT_EQ(take().back(), R"(report /a {"_status":{"y":null},"x":1.0,"y":2.0})");
}

TEST_F(ParameterShadowRunnerTest, OnlyAllowlistedParametersAreSet)
{
  declared_ = {"x", "y"};
  types_ = {
    {"x", rclcpp::ParameterType::PARAMETER_INTEGER},
    {"y", rclcpp::ParameterType::PARAMETER_INTEGER}};
  mirror("/a", {"x"});

  runner_->delta("/a", R"({"state":{"x":1,"y":2}})");
  run();
  run();
  EXPECT_EQ(take(), (Lines{"list /a", "types /a x", "set /a x:integer=1"}));

  run_all();
  take();
  runner_->delta("/a", R"({"state":{"y":2}})");
  run_all();
  EXPECT_TRUE(take().empty());
}

// A delta for a node that is not running is dropped, not held: the fetch when
// it starts carries it.
TEST_F(ParameterShadowRunnerTest, DeltaForANodeThatIsNotRunningIsDropped)
{
  mirror("/a", {"x"});
  instances_["/a"] = {};
  runner_->graph_changed();
  runner_->delta("/a", R"({"state":{"x":1}})");
  run_all();
  EXPECT_TRUE(take().empty());
}

TEST_F(ParameterShadowRunnerTest, UnusableDeltasAreIgnored)
{
  mirror("/a", {"x"});
  for (const char * delta : {
    "not json", "[1]", "5", R"({"state":5})", R"({"state":{"desired":5}})", "{}",
    R"({"state":{}})"})
  {
    EXPECT_NO_THROW(runner_->delta("/a", delta)) << delta;
    run_all();
    EXPECT_TRUE(take().empty()) << delta;
  }
  runner_->delta("/nobody", R"({"state":{"x":1}})");
  EXPECT_TRUE(take().empty());
}

TEST_F(ParameterShadowRunnerTest, SeveralDeltasMayBeInFlightAtOnce)
{
  declared_ = {"a", "b"};
  types_ = {
    {"a", rclcpp::ParameterType::PARAMETER_INTEGER},
    {"b", rclcpp::ParameterType::PARAMETER_INTEGER}};
  mirror("/n");
  runner_->delta("/n", R"({"state":{"a":1}})");
  runner_->delta("/n", R"({"state":{"b":2}})");
  values_ = {{"a", rclcpp::ParameterValue(1)}, {"b", rclcpp::ParameterValue(2)}};
  run_all();
  const Lines out = take();
  EXPECT_NE(std::find(out.begin(), out.end(), "set /n a:integer=1"), out.end());
  EXPECT_NE(std::find(out.begin(), out.end(), "set /n b:integer=2"), out.end());
}

// ---- Changes made on the robot ----
TEST_F(ParameterShadowRunnerTest, ARobotChangeIsReported)
{
  mirror("/a");
  runner_->parameters_changed(
    "/a", {rclcpp::Parameter("x", 5), rclcpp::Parameter("y", 0.5)}, {"z"});
  EXPECT_EQ(take(), (Lines{R"(report /a {"x":5,"y":0.5,"z":null})"}));
}

TEST_F(ParameterShadowRunnerTest, OnlyAllowlistedRobotChangesAreReported)
{
  mirror("/a", {"x"});
  runner_->parameters_changed("/a", {rclcpp::Parameter("y", 1)}, {"z"});
  EXPECT_TRUE(take().empty());
  runner_->parameters_changed("/a", {rclcpp::Parameter("x", 1), rclcpp::Parameter("y", 1)}, {});
  EXPECT_EQ(take(), (Lines{R"(report /a {"x":1})"}));
}

// A starting node is reported in full by its sync.
TEST_F(ParameterShadowRunnerTest, ChangesOfANodeThatIsNotRunningAreNotReported)
{
  make({NodeBinding{"/a", {}}});
  runner_->parameters_changed("/a", {rclcpp::Parameter("x", 1)}, {});
  runner_->parameters_changed("/nobody", {rclcpp::Parameter("x", 1)}, {});
  EXPECT_TRUE(take().empty());
}

// The bridge reports what it sets; the parameter event of that set is not
// reported again, but a later change to the same value is.
TEST_F(ParameterShadowRunnerTest, TheEventOfTheBridgesOwnSetIsNotReported)
{
  declared_ = {"x"};
  types_ = {{"x", rclcpp::ParameterType::PARAMETER_INTEGER}};
  mirror("/a");
  runner_->delta("/a", R"({"state":{"x":2}})");
  run_all();
  EXPECT_EQ(take().back(), R"(report /a {"x":2})");

  runner_->parameters_changed("/a", {rclcpp::Parameter("x", 2)}, {});
  EXPECT_TRUE(take().empty());
  runner_->parameters_changed("/a", {rclcpp::Parameter("x", 2)}, {});
  EXPECT_EQ(take(), (Lines{R"(report /a {"x":2})"}));
}

TEST_F(ParameterShadowRunnerTest, TheEventOfASyncSetIsNotReported)
{
  declared_ = {"x"};
  types_ = {{"x", rclcpp::ParameterType::PARAMETER_INTEGER}};
  values_ = {{"x", rclcpp::ParameterValue(1)}};
  mirror("/a");
  runner_->shadow_reply("/a", R"({"state":{"desired":{"x":2}}})");
  // The event may come before the set's answer.
  run();
  run();
  run();
  EXPECT_EQ(take().back(), "set /a x:integer=2");
  runner_->parameters_changed("/a", {rclcpp::Parameter("x", 2)}, {});
  EXPECT_TRUE(take().empty());
}

// A rejected set has no event: a change to that value later is the robot's.
TEST_F(ParameterShadowRunnerTest, ARejectedSetLeavesNoEchoBehind)
{
  declared_ = {"x"};
  types_ = {{"x", rclcpp::ParameterType::PARAMETER_INTEGER}};
  rejected_ = {{"x", "too big"}};
  mirror("/a");
  runner_->delta("/a", R"({"state":{"x":9}})");
  run_all();
  take();
  runner_->parameters_changed("/a", {rclcpp::Parameter("x", 9)}, {});
  EXPECT_EQ(take(), (Lines{R"(report /a {"x":9})"}));
}

// The cloud wins: a robot change to a parameter with a desired value makes AWS
// repeat the delta, which is set again.
TEST_F(ParameterShadowRunnerTest, ARobotChangeIsUndoneByTheRepeatedDelta)
{
  declared_ = {"x"};
  types_ = {{"x", rclcpp::ParameterType::PARAMETER_INTEGER}};
  mirror("/a");
  const std::string delta = R"({"state":{"x":2},"metadata":{"x":{"timestamp":100}}})";
  runner_->delta("/a", delta);
  run_all();
  runner_->parameters_changed("/a", {rclcpp::Parameter("x", 2)}, {});  // the echo
  take();

  runner_->parameters_changed("/a", {rclcpp::Parameter("x", 5)}, {});
  EXPECT_EQ(take(), (Lines{R"(report /a {"x":5})"}));
  runner_->delta("/a", delta);
  run_all();
  EXPECT_EQ(
    take(), (Lines{"list /a", "types /a x", "set /a x:integer=2", R"(report /a {"x":2})"}));

  // Deleting it on the robot is undone the same way.
  runner_->parameters_changed("/a", {rclcpp::Parameter("x", 2)}, {});  // the echo
  runner_->parameters_changed("/a", {}, {"x"});
  EXPECT_EQ(take(), (Lines{R"(report /a {"x":null})"}));
  runner_->delta("/a", delta);
  run_all();
  EXPECT_EQ(take().at(2), "set /a x:integer=2");
}

// An echo of a set to an old instance must not hide a change of the new one.
TEST_F(ParameterShadowRunnerTest, ANewInstanceDropsTheEchoesOfTheOldOne)
{
  declared_ = {"x"};
  types_ = {{"x", rclcpp::ParameterType::PARAMETER_INTEGER}};
  mirror("/a");
  runner_->delta("/a", R"({"state":{"x":2}})");
  run();
  run();  // the set is sent; the node dies before its event
  instances_["/a"] = {"i2"};
  runner_->graph_changed();
  take();
  runner_->parameters_changed("/a", {rclcpp::Parameter("x", 2)}, {});
  EXPECT_EQ(take(), (Lines{R"(report /a {"x":2})"}));
}

// What changes a node's parameters is logged: a value set from its shadow, one
// that was not set (and why), a change made on the robot.
TEST_F(ParameterShadowRunnerTest, ParameterChangesAreLogged)
{
  log_capture::LogCapture log;
  declared_ = {"locked", "free"};
  types_ = {
    {"locked", rclcpp::ParameterType::PARAMETER_DOUBLE},
    {"free", rclcpp::ParameterType::PARAMETER_DOUBLE}};
  values_ = {{"locked", rclcpp::ParameterValue(1.0)}, {"free", rclcpp::ParameterValue(2.0)}};
  rejected_ = {{"locked", "read-only"}};
  mirror("/a", {"locked", "free"});
  runner_->delta("/a", R"({"state":{"locked":5.0,"free":3.0}})");
  run_all();
  EXPECT_EQ(log.count("INFO", "/a: free set to 3.0 from its shadow"), 1u);
  EXPECT_EQ(log.count("WARN", "/a: locked not set from its shadow: read-only"), 1u);

  runner_->parameters_changed("/a", {rclcpp::Parameter("free", 0.5)}, {});
  EXPECT_EQ(log.count("INFO", "/a: free changed on the robot to 0.5"), 1u);
}

// ---- Requests a node does not answer ----
// A request that is never answered (the node is hung, or something between the
// bridge and the node drops it without an error) is warned about once.
class UnansweredRequestTest : public ParameterShadowRunnerTest
{
protected:
  UnansweredRequestTest()
  {
    declared_ = {"x"};
    types_ = {{"x", rclcpp::ParameterType::PARAMETER_INTEGER}};
    values_ = {{"x", rclcpp::ParameterValue(1)}};
    mirror("/a", {"x"});
  }
  static std::chrono::seconds seconds(int n) {return std::chrono::seconds(n);}
};

TEST_F(UnansweredRequestTest, ARequestThatGetsNoAnswerIsWarnedAboutOnce)
{
  log_capture::LogCapture log;
  wakes_.clear();
  runner_->delta("/a", R"({"state":{"x":2}})");  // asks the node which parameters it declares
  EXPECT_EQ(take(), (Lines{"list /a"}));
  ASSERT_EQ(wakes_.size(), 1u);
  EXPECT_EQ(wakes_.back(), now_ + ParameterShadowRunner::kRequestTimeout);

  now_ += ParameterShadowRunner::kRequestTimeout - seconds(1);
  runner_->tick(now_);
  EXPECT_EQ(log.count("WARN", "no answer"), 0u) << "not yet";

  now_ += seconds(1);
  runner_->tick(now_);
  EXPECT_EQ(log.count("WARN", "/a: no answer to list_parameters after 10 s"), 1u);
  runner_->tick(now_ + seconds(60));
  EXPECT_EQ(log.count("WARN", "no answer"), 1u) << "once";
}

TEST_F(UnansweredRequestTest, AnsweredRequestsAreNotWarnedAbout)
{
  log_capture::LogCapture log;
  runner_->delta("/a", R"({"state":{"x":2}})");
  run_all();  // list, types, set
  now_ += seconds(60);
  runner_->tick(now_);
  EXPECT_EQ(log.count("WARN", "no answer"), 0u);
}

// The timer keeps only the earliest wake-up asked of it, so after a tick the
// runner asks for the next one.
TEST_F(UnansweredRequestTest, EachRequestIsWatchedFromWhenItWasMade)
{
  log_capture::LogCapture log;
  runner_->delta("/a", R"({"state":{"x":2}})");
  const auto first_deadline = now_ + ParameterShadowRunner::kRequestTimeout;
  now_ += seconds(4);
  runner_->shadow_reply("/a", R"({"state":{"desired":{"x":3}}})");  // a second chain
  EXPECT_EQ(take(), (Lines{"list /a", "list /a"}));

  wakes_.clear();
  runner_->tick(first_deadline);
  EXPECT_EQ(log.count("WARN", "no answer"), 1u);
  ASSERT_EQ(wakes_.size(), 1u);
  EXPECT_EQ(wakes_.back(), first_deadline + seconds(4));

  runner_->tick(first_deadline + seconds(4));
  EXPECT_EQ(log.count("WARN", "no answer"), 2u);
}

// The warning changes nothing: a late answer carries on as usual.
TEST_F(UnansweredRequestTest, ALateAnswerIsStillHandled)
{
  log_capture::LogCapture log;
  runner_->delta("/a", R"({"state":{"x":2}})");
  now_ += seconds(11);
  runner_->tick(now_);
  EXPECT_EQ(log.count("WARN", "no answer"), 1u);
  take();
  run_all();
  EXPECT_EQ(
    take(), (Lines{"types /a x", "set /a x:integer=2", R"(report /a {"x":2})"}));
  EXPECT_EQ(log.count("WARN", "no answer"), 1u);
}
