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

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "aws_iot_bridge/parameters_bridge_node.hpp"
#include "aws_iot_bridge/common/json_util.hpp"
#include "aws_iot_bridge/transport/transport_error.hpp"
#include "config_test_helpers.hpp"
#include "log_capture.hpp"
#include "mock_transport.hpp"

using aws_iot_bridge::ParametersBridgeNode;
using aws_iot_bridge::transport::MockTransport;
using ::testing::NiceMock;

// What is asked of a node, set on it and reported is tested in
// test_parameter_shadow_runner; these test the node's wiring.

// ---- The allowlist ----
class ParamsNodeTest : public ::testing::Test {};

namespace
{
// Node options that give the bridge \p entries (a JSON array, as text) as its
// parameters allowlist.
rclcpp::NodeOptions allowlist(const std::string & entries)
{
  return config_test::allowlists("parameters", R"({"allowlist":)" + entries + "}");
}
}  // namespace

// The parser's tests (test_parameter_shadow_runner) say what each entry means; here, that the
// node makes a parameter client for each node it lists.
TEST_F(ParamsNodeTest, EachListedNodeGetsAParameterClient)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  auto node = std::make_shared<ParametersBridgeNode>(
    mock, "robot-7", allowlist(
      R"([
      {"ros_node":"/controller_server"},
      {"ros_node":"/local_costmap/local_costmap",
       "parameters":["robot_radius","inflation_layer.inflation_radius"]},
      {"ros_node":"/amcl"}
    ])"));

  EXPECT_EQ(node->count_clients("/controller_server/get_parameters"), 1u);
  EXPECT_EQ(node->count_clients("/local_costmap/local_costmap/get_parameters"), 1u);
  EXPECT_EQ(node->count_clients("/amcl/get_parameters"), 1u);
}

TEST_F(ParamsNodeTest, NothingIsMirroredWithoutAnAllowlistsFile)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  auto node = std::make_shared<ParametersBridgeNode>(mock, "robot-7");
  EXPECT_EQ(mock->total_subscriptions(), 0u);
}

// A malformed entry is skipped; the rest of the allowlist applies.
TEST_F(ParamsNodeTest, MalformedEntriesDoNotStopTheAllowlist)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  auto node = std::make_shared<ParametersBridgeNode>(
    mock, "robot-7", allowlist(R"(["/a",{"ros_node":{}},{"ros_node":"/b"}])"));
  EXPECT_EQ(node->count_clients("/b/get_parameters"), 1u);
  EXPECT_EQ(node->count_clients("/a/get_parameters"), 0u);
}

// A target whose parameter client cannot be made (here a name that passes the
// bridge's check but ROS refuses, as a segment starts with a digit; the
// same happens when DDS security denies the client) is skipped, with a warning,
// and the other targets still apply.
TEST_F(ParamsNodeTest, ATargetWithoutAParameterClientIsSkipped)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  log_capture::LogCapture logs;
  auto node = std::make_shared<ParametersBridgeNode>(
    mock, "robot-7",
    allowlist(R"([{"ros_node":"/a"},{"ros_node":"/1bad"},{"ros_node":"/b"}])"));
  EXPECT_EQ(node->count_clients("/a/get_parameters"), 1u);
  EXPECT_EQ(node->count_clients("/b/get_parameters"), 1u);
  EXPECT_EQ(
    logs.count("WARN", "ros_node /1bad: skipped; cannot create its parameter client"), 1u);
}

// Each target has a ShadowClient, whose transport subscriptions go with the
// node (else a callback reaches a destroyed client): a delta for the target
// then reaches nothing.
TEST_F(ParamsNodeTest, TheDestructorRemovesTheTargetsSubscriptions)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  const std::string filter = "$aws/things/r1/shadow/name/+/update/delta";
  const std::string delta = "$aws/things/r1/shadow/name/a/update/delta";
  auto node = std::make_shared<ParametersBridgeNode>(
    mock, "r1", allowlist(R"([{"ros_node":"/a"}])"));
  EXPECT_EQ(mock->subscription_count(filter), 1u) << "one client per target";

  node.reset();
  EXPECT_EQ(mock->total_subscriptions(), 0u);
  EXPECT_EQ(mock->deliver(delta, R"({"state":{"p":1}})"), 0u);
}

// A set the node rejects is reported with its reason under _status (a real
// in-process target node rejects any set of "locked_param").
TEST_F(ParamsNodeTest, RejectedSetReportsStatusReason)
{
  using aws_iot_bridge::transport::Qos;

  auto mock = std::make_shared<NiceMock<MockTransport>>();

  // Capture report() publishes.
  std::mutex reports_mutex;
  std::vector<std::pair<std::string, std::string>> reports;
  ON_CALL(*mock, publish(::testing::_, ::testing::_, ::testing::_)).WillByDefault(
    ::testing::Invoke([&](const std::string & t, const std::string & p, Qos) {
      std::lock_guard<std::mutex> lock(reports_mutex);
      reports.emplace_back(t, p);
    }));

  // A target node that rejects setting "locked_param".
  auto target = std::make_shared<rclcpp::Node>("reject_target");
  target->declare_parameter<double>("locked_param", 1.0);
  auto cb_handle = target->add_on_set_parameters_callback(
    [](const std::vector<rclcpp::Parameter> & params) {
      rcl_interfaces::msg::SetParametersResult r;
      r.successful = true;
      for (const auto & p : params) {
        if (p.get_name() == "locked_param") {
          r.successful = false;
          r.reason = "locked_param is read-only in this test";
        }
      }
      return r;
    });

  auto bridge = std::make_shared<ParametersBridgeNode>(
    mock, "robot-7",
    allowlist(R"([{"ros_node":"/reject_target","parameters":["locked_param"]}])"));

  // Spin both so the AsyncParametersClient can reach the target's services.
  rclcpp::executors::SingleThreadedExecutor exec;
  exec.add_node(bridge);
  exec.add_node(target);
  auto spin_until = [&](std::function<bool()> done, std::chrono::milliseconds budget) {
      auto end = std::chrono::steady_clock::now() + budget;
      while (std::chrono::steady_clock::now() < end && !done()) {
        exec.spin_some();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
    };

  // The delta subscription on the target shadow is registered synchronously.
  const std::string delta_topic =
    "$aws/things/robot-7/shadow/name/reject_target/update/delta";
  ASSERT_TRUE(mock->has_subscription("$aws/things/robot-7/shadow/name/+/update/delta"))
    << "bridge did not subscribe to target delta";

  // Wait until the bridge has seen the node start (it fetches the shadow), else
  // the delta is dropped as for a node that is not running.
  const auto fetched = [&] {
      std::lock_guard<std::mutex> lock(reports_mutex);
      for (const auto & r : reports) {
        if (r.first == "$aws/things/robot-7/shadow/name/reject_target/get") {return true;}
      }
      return false;
    };
  spin_until(fetched, std::chrono::seconds(5));
  ASSERT_TRUE(fetched()) << "the bridge did not see the target start";

  // Deliver a delta (transport thread path) setting the locked parameter. It is
  // handed to the executor via the bridge's queue, drained as we spin.
  mock->deliver(delta_topic, R"({"state":{"locked_param":2.0}})");

  // Spin until a report containing _status appears.
  auto has_status = [&] {
      std::lock_guard<std::mutex> lock(reports_mutex);
      for (const auto & r : reports) {
        if (r.second.find("_status") != std::string::npos) {return true;}
      }
      return false;
    };
  spin_until(has_status, std::chrono::seconds(5));

  bool found_status = false;
  std::lock_guard<std::mutex> lock(reports_mutex);
  for (const auto & r : reports) {
    const std::string & p = r.second;
    if (p.find("_status") != std::string::npos &&
      p.find("\"locked_param\"") != std::string::npos &&
      p.find("\"successful\":false") != std::string::npos &&
      p.find("\"reason\"") != std::string::npos)
    {
      found_status = true;
    }
  }
  EXPECT_TRUE(found_status)
    << "expected a reported _status.locked_param with successful:false and a reason";

  // And the live parameter must remain unchanged (reject).
  EXPECT_DOUBLE_EQ(target->get_parameter("locked_param").as_double(), 1.0);
}

// The bridge requests the shadow of each target node that is running, and the
// reply's desired values are applied to the node.
TEST_F(ParamsNodeTest, GetReplyAppliesDesired)
{
  using aws_iot_bridge::transport::Qos;

  auto mock = std::make_shared<NiceMock<MockTransport>>();
  const std::string base = "$aws/things/robot-7/shadow/name/pending_target";
  std::atomic<int> gets{0};
  ON_CALL(*mock, publish(::testing::_, ::testing::_, ::testing::_)).WillByDefault(
    ::testing::Invoke([&](const std::string & t, const std::string &, Qos) {
      if (t == base + "/get") {++gets;}
    }));

  auto target = std::make_shared<rclcpp::Node>("pending_target");
  target->declare_parameter<double>("gain", 1.0);

  auto bridge = std::make_shared<ParametersBridgeNode>(
    mock, "robot-7", allowlist(R"([{"ros_node":"/pending_target"}])"));

  rclcpp::executors::SingleThreadedExecutor exec;
  exec.add_node(bridge);
  exec.add_node(target);
  auto spin_until = [&](std::function<bool()> done, std::chrono::milliseconds budget) {
      auto end = std::chrono::steady_clock::now() + budget;
      while (std::chrono::steady_clock::now() < end && !done()) {
        exec.spin_some();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
    };

  spin_until([&] {return gets > 0;}, std::chrono::seconds(2));
  ASSERT_GT(gets, 0) << "bridge did not request the target shadow";

  auto param_client = std::make_shared<rclcpp::AsyncParametersClient>(
    bridge.get(), "/pending_target");
  spin_until([&] {return param_client->service_is_ready();}, std::chrono::seconds(5));
  ASSERT_TRUE(param_client->service_is_ready()) << "target param services not ready";

  mock->deliver(base + "/get/accepted", R"({"state":{"desired":{"gain":2.5}}})");
  spin_until(
    [&] {return target->get_parameter("gain").as_double() == 2.5;}, std::chrono::seconds(5));
  EXPECT_DOUBLE_EQ(target->get_parameter("gain").as_double(), 2.5);
}

// A node that restarts comes back with its defaults; the bridge sees the new
// instance, fetches the shadow again and re-applies desired.
TEST_F(ParamsNodeTest, RestartedNodeIsSyncedAgain)
{
  using aws_iot_bridge::transport::Qos;

  auto mock = std::make_shared<NiceMock<MockTransport>>();
  const std::string base = "$aws/things/robot-7/shadow/name/restart_target";
  std::atomic<int> gets{0};
  ON_CALL(*mock, publish(::testing::_, ::testing::_, ::testing::_)).WillByDefault(
    ::testing::Invoke([&](const std::string & t, const std::string &, Qos) {
      if (t == base + "/get") {++gets;}
    }));
  const std::string shadow = R"({"state":{"desired":{"gain":2.5},"reported":{"gain":2.5}}})";

  auto bridge = std::make_shared<ParametersBridgeNode>(
    mock, "robot-7", allowlist(R"([{"ros_node":"/restart_target"}])"));
  rclcpp::executors::SingleThreadedExecutor exec;
  exec.add_node(bridge);
  auto spin_until = [&](std::function<bool()> done, std::chrono::milliseconds budget) {
      const auto end = std::chrono::steady_clock::now() + budget;
      while (std::chrono::steady_clock::now() < end && !done()) {
        exec.spin_some();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      return done();
    };

  for (int instance = 1; instance <= 2; ++instance) {
    auto target = std::make_shared<rclcpp::Node>("restart_target");
    target->declare_parameter<double>("gain", 1.0);
    exec.add_node(target);
    ASSERT_TRUE(spin_until([&] {return gets == instance;}, std::chrono::seconds(10)))
      << "instance " << instance << " was not fetched";
    mock->deliver(base + "/get/accepted", shadow);
    EXPECT_TRUE(
      spin_until(
        [&] {return target->get_parameter("gain").as_double() == 2.5;},
        std::chrono::seconds(5))) << "instance " << instance << " was not synced";
    exec.remove_node(target);
  }
  spin_until([] {return false;}, std::chrono::milliseconds(200));
  EXPECT_EQ(gets, 2) << "fetched more than once per instance";
}

// A node that starts after the bridge has set up its target is fetched then;
// a shadow that does not exist yet is created from the node's values.
TEST_F(ParamsNodeTest, NodeThatStartsLaterCreatesItsShadow)
{
  using aws_iot_bridge::transport::Qos;

  auto mock = std::make_shared<NiceMock<MockTransport>>();
  const std::string update_topic = "$aws/things/robot-7/shadow/name/late_target/update";
  std::mutex mutex;
  std::vector<std::string> updates;
  std::atomic<int> gets{0};
  ON_CALL(*mock, publish(::testing::_, ::testing::_, ::testing::_)).WillByDefault(
    ::testing::Invoke([&](const std::string & t, const std::string & p, Qos) {
      if (t == "$aws/things/robot-7/shadow/name/late_target/get") {++gets;}
      if (t == update_topic) {
        std::lock_guard<std::mutex> lock(mutex);
        updates.push_back(p);
      }
    }));

  auto bridge = std::make_shared<ParametersBridgeNode>(
    mock, "robot-7", allowlist(R"([{"ros_node":"/late_target"}])"));

  rclcpp::executors::SingleThreadedExecutor exec;
  exec.add_node(bridge);
  auto spin_until = [&](std::function<bool()> done, std::chrono::milliseconds budget) {
      const auto end = std::chrono::steady_clock::now() + budget;
      while (std::chrono::steady_clock::now() < end && !done()) {
        exec.spin_some();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
    };
  auto reports = [&]() {
      std::lock_guard<std::mutex> lock(mutex);
      return updates.size();
    };

  spin_until([] {return false;}, std::chrono::milliseconds(300));
  EXPECT_EQ(reports(), 0u) << "reported a node that does not exist";

  auto target = std::make_shared<rclcpp::Node>("late_target");
  target->declare_parameter<int>("gain", 7);
  exec.add_node(target);
  spin_until([&] {return gets > 0;}, std::chrono::seconds(10));
  ASSERT_GT(gets, 0) << "the bridge did not see the node start";
  mock->deliver(
    "$aws/things/robot-7/shadow/name/late_target/get/rejected",
    R"({"code":404,"message":"No shadow exists with name: 'late_target'"})");
  spin_until(
    [&] {
      std::lock_guard<std::mutex> lock(mutex);
      return std::any_of(
        updates.begin(), updates.end(),
        [](const std::string & u) {return u.find("\"gain\":7") != std::string::npos;});
    }, std::chrono::seconds(10));

  // A parameter event of the starting node may be reported first.
  std::lock_guard<std::mutex> lock(mutex);
  EXPECT_TRUE(
    std::any_of(
      updates.begin(), updates.end(),
      [](const std::string & u) {return u.find("\"gain\":7") != std::string::npos;}))
    << "the shadow was never created";
}

// ---- Delta values take the parameter's declared type ----
namespace
{
// A bridge mirroring the "typed_target" node, spun in this thread, with every
// report to the target's shadow recorded.
struct TypedTargetRig
{
  std::shared_ptr<NiceMock<MockTransport>> mock = std::make_shared<NiceMock<MockTransport>>();
  std::mutex mutex;
  std::vector<std::string> reports;
  std::atomic<int> gets{0};
  std::atomic<bool> updates_fail{false};  // a report to the shadow cannot be sent
  std::shared_ptr<rclcpp::Node> target = std::make_shared<rclcpp::Node>("typed_target");
  std::shared_ptr<ParametersBridgeNode> bridge;
  rclcpp::executors::SingleThreadedExecutor exec;
  const std::string base = "$aws/things/robot-7/shadow/name/typed_target";

  TypedTargetRig()
  {
    ON_CALL(*mock, publish(::testing::_, ::testing::_, ::testing::_)).WillByDefault(
      ::testing::Invoke(
        [this](const std::string & t, const std::string & p, aws_iot_bridge::transport::Qos) {
          if (t == base + "/get") {
            ++gets;
          }
          if (t == base + "/update") {
            if (updates_fail) {
              throw aws_iot_bridge::transport::TransportError("cannot submit");
            }
            std::lock_guard<std::mutex> lock(mutex);
            reports.push_back(p);
          }
        }));
    target->declare_parameter<double>("max_vel", 0.5);
    target->declare_parameter<int>("count", 1);
    target->declare_parameter<std::vector<double>>("gains", {0.0, 0.0});
    bridge = std::make_shared<ParametersBridgeNode>(
      mock, "robot-7", allowlist(R"([{"ros_node":"/typed_target"}])"));
    exec.add_node(bridge);
    exec.add_node(target);
  }

  bool spin_until(const std::function<bool()> & done, std::chrono::milliseconds budget)
  {
    const auto end = std::chrono::steady_clock::now() + budget;
    while (std::chrono::steady_clock::now() < end) {
      if (done()) {
        return true;
      }
      exec.spin_some();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return done();
  }

  // Delivers \p delta once the bridge has seen the target start (it fetches the
  // shadow, which is left unanswered).
  void deliver_delta(const std::string & delta)
  {
    ASSERT_TRUE(spin_until([&] {return gets > 0;}, std::chrono::seconds(5)))
      << "the bridge did not see the target start";
    mock->deliver(base + "/update/delta", delta);
  }

  // How many reports hold \p text.
  size_t reports_with(const std::string & text)
  {
    std::lock_guard<std::mutex> lock(mutex);
    return static_cast<size_t>(
      std::count_if(
        reports.begin(), reports.end(),
        [&](const std::string & r) {return r.find(text) != std::string::npos;}));
  }

  // The `_status` of \p name in the reports, or null if none mentions it.
  Json::Value status_of(const std::string & name)
  {
    std::lock_guard<std::mutex> lock(mutex);
    for (const auto & r : reports) {
      Json::Value doc;
      std::string err;
      if (aws_iot_bridge::common::parse_json(r, doc, err)) {
        const Json::Value & s = doc["state"]["reported"]["_status"][name];
        if (!s.isNull()) {
          return s;
        }
      }
    }
    return Json::Value();
  }
};
}  // namespace

// A whole number for a double parameter is set as a double, and a double array
// whose first element is whole keeps its fractions.
TEST_F(ParamsNodeTest, DeltaValuesTakeTheParametersDeclaredType)
{
  TypedTargetRig rig;
  rig.deliver_delta(R"({"state":{"max_vel":1,"gains":[1.0,2.5],"count":3}})");

  EXPECT_TRUE(
    rig.spin_until(
      [&] {return rig.target->get_parameter("max_vel").as_double() == 1.0;},
      std::chrono::seconds(5)));
  EXPECT_EQ(rig.target->get_parameter("max_vel").get_type(), rclcpp::PARAMETER_DOUBLE);
  EXPECT_EQ(rig.target->get_parameter("gains").as_double_array(), (std::vector<double>{1.0, 2.5}));
  EXPECT_EQ(rig.target->get_parameter("count").as_int(), 3);
  EXPECT_TRUE(rig.status_of("max_vel").isNull());
}

// A value that does not fit its parameter is not sent to the node (nothing is
// truncated); it is reported under _status, and the rest of the delta applies.
TEST_F(ParamsNodeTest, DeltaValueThatDoesNotFitItsTypeIsReportedAndNotSet)
{
  TypedTargetRig rig;
  rig.deliver_delta(R"({"state":{"count":1.5,"max_vel":2.0}})");

  ASSERT_TRUE(
    rig.spin_until([&] {return !rig.status_of("count").isNull();}, std::chrono::seconds(5)))
    << "no _status reported for count";
  const Json::Value status = rig.status_of("count");
  EXPECT_FALSE(status["successful"].asBool());
  EXPECT_EQ(status["reason"].asString(), "expected an integer, got 1.5");
  EXPECT_EQ(rig.target->get_parameter("count").as_int(), 1);
  EXPECT_DOUBLE_EQ(rig.target->get_parameter("max_vel").as_double(), 2.0);
}

// The node refuses to type a request that names an undeclared parameter, so
// the bridge asks only for the declared ones: an undeclared name in the delta
// does not stop the others from taking their declared types.
TEST_F(ParamsNodeTest, UndeclaredParameterInADeltaIsRejectedByTheNodeAlone)
{
  TypedTargetRig rig;
  rig.deliver_delta(R"({"state":{"no_such_param":1,"max_vel":3}})");

  ASSERT_TRUE(
    rig.spin_until(
      [&] {return !rig.status_of("no_such_param").isNull();}, std::chrono::seconds(5)))
    << "no _status reported for no_such_param";
  EXPECT_FALSE(rig.status_of("no_such_param")["successful"].asBool());
  EXPECT_FALSE(rig.status_of("no_such_param")["reason"].asString().empty());
  EXPECT_DOUBLE_EQ(rig.target->get_parameter("max_vel").as_double(), 3.0);
  EXPECT_FALSE(rig.target->has_parameter("no_such_param"));
}

// ---- Changes made on the robot ----
TEST_F(ParamsNodeTest, ARobotChangeIsReported)
{
  TypedTargetRig rig;
  ASSERT_TRUE(rig.spin_until([&] {return rig.gets > 0;}, std::chrono::seconds(5)));
  rig.target->set_parameter(rclcpp::Parameter("max_vel", 0.75));
  EXPECT_TRUE(
    rig.spin_until(
      [&] {return rig.reports_with(R"({"state":{"reported":{"max_vel":0.75}}})") == 1;},
      std::chrono::seconds(5)));
}

// The values a delta sets are reported once: their parameter event is not
// reported again.
TEST_F(ParamsNodeTest, TheValuesADeltaSetsAreReportedOnce)
{
  TypedTargetRig rig;
  rig.deliver_delta(R"({"state":{"count":3}})");
  ASSERT_TRUE(
    rig.spin_until(
      [&] {return rig.reports_with("\"count\":3") > 0;}, std::chrono::seconds(5)));
  rig.spin_until([] {return false;}, std::chrono::milliseconds(300));
  EXPECT_EQ(rig.reports_with("\"count\":3"), 1u);
}

// ---- A report that cannot be sent ----
// A report sent from a parameter client's answer (here: the values a delta set)
// that throws is logged; the executor keeps running and later reports go out.
TEST_F(ParamsNodeTest, AReportThatCannotBeSentFromAnAnswerIsLogged)
{
  TypedTargetRig rig;
  log_capture::LogCapture logs;
  rig.updates_fail = true;
  rig.deliver_delta(R"({"state":{"count":3}})");
  bool logged = false;
  EXPECT_NO_THROW(
    logged = rig.spin_until(
      [&] {return logs.count("ERROR", "cannot submit") > 0;}, std::chrono::seconds(5)));
  EXPECT_TRUE(logged) << "the failed report was not logged";
  EXPECT_EQ(rig.target->get_parameter("count").as_int(), 3);

  rig.updates_fail = false;
  rig.target->set_parameter(rclcpp::Parameter("max_vel", 0.75));
  EXPECT_TRUE(
    rig.spin_until(
      [&] {return rig.reports_with("0.75") == 1;}, std::chrono::seconds(5)));
}

// The same for a report of a change made on the robot (from /parameter_events).
TEST_F(ParamsNodeTest, AReportThatCannotBeSentFromAParameterEventIsLogged)
{
  TypedTargetRig rig;
  log_capture::LogCapture logs;
  ASSERT_TRUE(rig.spin_until([&] {return rig.gets > 0;}, std::chrono::seconds(5)));
  rig.updates_fail = true;
  rig.target->set_parameter(rclcpp::Parameter("max_vel", 0.75));
  bool logged = false;
  EXPECT_NO_THROW(
    logged = rig.spin_until(
      [&] {return logs.count("ERROR", "cannot submit") > 0;}, std::chrono::seconds(5)));
  EXPECT_TRUE(logged) << "the failed report was not logged";

  rig.updates_fail = false;
  rig.target->set_parameter(rclcpp::Parameter("max_vel", 0.8));
  EXPECT_TRUE(
    rig.spin_until(
      [&] {return rig.reports_with("0.8") == 1;}, std::chrono::seconds(5)));
}

// ---- Events that are not about a mirrored change ----
// The connection coming back fetches the shadow of a running node again.
TEST_F(ParamsNodeTest, AReconnectFetchesTheShadowAgain)
{
  TypedTargetRig rig;
  ASSERT_TRUE(rig.spin_until([&] {return rig.gets == 1;}, std::chrono::seconds(5)));
  rig.mock->deliver(rig.base + "/get/accepted", R"({"state":{"reported":{"count":1}}})");
  rig.spin_until([] {return false;}, std::chrono::milliseconds(300));  // answered: no repeats
  ASSERT_EQ(rig.gets, 1);
  rig.mock->fire_connect();
  EXPECT_TRUE(rig.spin_until([&] {return rig.gets == 2;}, std::chrono::seconds(5)));
}

// A parameter deleted on the robot is removed from the reported state.
TEST_F(ParamsNodeTest, AParameterDeletedOnTheRobotIsReportedAsRemoved)
{
  TypedTargetRig rig;
  rcl_interfaces::msg::ParameterDescriptor dynamic;
  dynamic.dynamic_typing = true;  // only a dynamically typed parameter can be deleted
  rig.target->declare_parameter("extra", rclcpp::ParameterValue(1), dynamic);
  ASSERT_TRUE(rig.spin_until([&] {return rig.gets > 0;}, std::chrono::seconds(5)));
  rig.target->set_parameter(rclcpp::Parameter("extra"));  // not set: deleted
  EXPECT_TRUE(
    rig.spin_until(
      [&] {return rig.reports_with(R"({"state":{"reported":{"extra":null}}})") == 1;},
      std::chrono::seconds(5)));
}

// A change to another node's parameter is not this node's.
TEST_F(ParamsNodeTest, AChangeToAnotherNodeIsNotReported)
{
  TypedTargetRig rig;
  auto other = std::make_shared<rclcpp::Node>("other_node");
  other->declare_parameter<double>("max_vel", 1.0);
  rig.exec.add_node(other);
  ASSERT_TRUE(rig.spin_until([&] {return rig.gets > 0;}, std::chrono::seconds(5)));
  other->set_parameter(rclcpp::Parameter("max_vel", 9.0));
  rig.spin_until([] {return false;}, std::chrono::milliseconds(300));
  EXPECT_EQ(rig.reports_with("9.0"), 0u);
}

// A get that AWS rejects for another reason than "not found" does not create the
// shadow (the client retries the get).
TEST_F(ParamsNodeTest, AGetRejectedForAnotherReasonDoesNotCreateTheShadow)
{
  TypedTargetRig rig;
  ASSERT_TRUE(rig.spin_until([&] {return rig.gets > 0;}, std::chrono::seconds(5)));
  rig.mock->deliver(rig.base + "/get/rejected", R"({"code":500,"message":"busy"})");
  rig.spin_until([] {return false;}, std::chrono::milliseconds(300));
  EXPECT_EQ(rig.reports_with("max_vel"), 0u);

  rig.mock->deliver(rig.base + "/get/rejected", R"({"code":404,"message":"No shadow"})");
  EXPECT_TRUE(
    rig.spin_until([&] {return rig.reports_with("max_vel") == 1;}, std::chrono::seconds(5)));
}
