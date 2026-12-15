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

#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "aws_iot_bridge/services_bridge_node.hpp"
#include "aws_iot_bridge/common/commands_client.hpp"
#include "aws_iot_bridge/common/commands_router.hpp"
#include "aws_iot_bridge/common/json_util.hpp"
#include "json/json.h"
#include "config_test_helpers.hpp"
#include "log_capture.hpp"
#include "mock_transport.hpp"
#include "std_srvs/srv/set_bool.hpp"

using aws_iot_bridge::ServicesBridgeNode;
using aws_iot_bridge::common::CommandsClient;
using aws_iot_bridge::transport::MockTransport;
using aws_iot_bridge::transport::Qos;
using ::testing::_;
using ::testing::Invoke;
using ::testing::NiceMock;

namespace
{
constexpr const char * kS3Url =
  "https://bucket.s3.us-east-1.amazonaws.com/response.json?X-Amz-Signature=abc";
constexpr const char * kRequestFilter =
  "$aws/commands/things/robot-7/executions/+/request/json";
}  // namespace

// ---------- CommandsClient topic mechanics ----------
TEST(CommandsClientTest, ParsesExecutionIdFromRequestTopic)
{
  EXPECT_EQ(
    CommandsClient::execution_id_from_request_topic(
      "$aws/commands/things/robot-7/executions/abc-123/request/json"),
    "abc-123");
  EXPECT_EQ(CommandsClient::execution_id_from_request_topic("garbage"), "");
}

TEST(CommandsClientTest, RespondPublishesSucceededToResponseTopic)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  std::string topic, payload;
  ON_CALL(*mock, publish(_, _, _)).WillByDefault(
    Invoke([&](const std::string & t, const std::string & p, Qos) {topic = t; payload = p;}));

  CommandsClient c(mock, "robot-7");
  c.respond("abc-123", R"({"success":true})");
  EXPECT_EQ(topic, "$aws/commands/things/robot-7/executions/abc-123/response/json");
  EXPECT_NE(payload.find("\"status\":\"SUCCEEDED\""), std::string::npos);
  // Result carries the response JSON as a single string-typed entry.
  EXPECT_NE(payload.find("\"response\""), std::string::npos);
  EXPECT_NE(payload.find("\"S\""), std::string::npos);
}

// AWS IoT Commands rejects result values over 32768 bytes (counted unescaped);
// the execution would then time out. Such a response is refused, unsent.
TEST(CommandsClientTest, RespondRefusesAResultOverTheCommandsLimit)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  int published = 0;
  ON_CALL(*mock, publish(_, _, _)).WillByDefault(
    Invoke([&](const std::string &, const std::string &, Qos) {++published;}));
  CommandsClient c(mock, "robot-7");

  // Quotes are escaped in the message; the limit counts the value.
  EXPECT_TRUE(c.respond("e1", std::string(CommandsClient::kMaxResultBytes, '"')));
  EXPECT_EQ(published, 1);
  EXPECT_FALSE(c.respond("e2", std::string(CommandsClient::kMaxResultBytes + 1, 'x')));
  EXPECT_EQ(published, 1);
}

// A control character is escaped to \u00XX (6 bytes), so a value under the
// Commands limit can still make a message over the 128 KB publish limit.
TEST(CommandsClientTest, RespondRefusesAMessageOverThePublishLimit)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  int published = 0;
  ON_CALL(*mock, publish(_, _, _)).WillByDefault(
    Invoke([&](const std::string &, const std::string &, Qos) {++published;}));
  CommandsClient c(mock, "robot-7");

  const std::string control(30000, '\x01');  // ~180 KB once escaped
  ASSERT_LE(control.size(), CommandsClient::kMaxResultBytes);
  EXPECT_FALSE(c.respond("e1", control));
  EXPECT_EQ(published, 0);
}

TEST(CommandsClientTest, FailPublishesFailedWithReason)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  std::string payload;
  ON_CALL(*mock, publish(_, _, _)).WillByDefault(
    Invoke([&](const std::string &, const std::string & p, Qos) {payload = p;}));

  CommandsClient c(mock, "robot-7");
  c.fail("e1", "TIMEOUT", "took too long");
  EXPECT_NE(payload.find("\"status\":\"FAILED\""), std::string::npos);
  EXPECT_NE(payload.find("TIMEOUT"), std::string::npos);
  EXPECT_NE(payload.find("took too long"), std::string::npos);
}

// Reason strings are JSON-escaped (exception messages can contain quotes).
TEST(CommandsClientTest, FailEscapesReason)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  std::string payload;
  ON_CALL(*mock, publish(_, _, _)).WillByDefault(
    Invoke([&](const std::string &, const std::string & p, Qos) {payload = p;}));
  CommandsClient c(mock, "robot-7");
  c.fail("e1", "BRIDGE_ERROR", "bad \"field\"");
  Json::Value doc;
  std::string err;
  ASSERT_TRUE(aws_iot_bridge::common::parse_json(payload, doc, err)) << err;
  EXPECT_EQ(doc["statusReason"]["reasonDescription"].asString(), "bad \"field\"");
}

// AWS rejects a longer description and leaves the execution unanswered: it is
// cut to fit, never inside a UTF-8 character.
TEST(CommandsClientTest, FailCutsALongReasonToTheCommandsLimit)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  std::string payload;
  ON_CALL(*mock, publish(_, _, _)).WillByDefault(
    Invoke([&](const std::string &, const std::string & p, Qos) {payload = p;}));
  CommandsClient c(mock, "robot-7");
  const auto description = [&]() {
      Json::Value doc;
      std::string err;
      EXPECT_TRUE(aws_iot_bridge::common::parse_json(payload, doc, err)) << err;
      return doc["statusReason"]["reasonDescription"].asString();
    };

  c.fail("e1", "X", std::string(CommandsClient::kMaxReasonBytes, 'a'));
  EXPECT_EQ(description().size(), CommandsClient::kMaxReasonBytes);
  c.fail("e2", "X", std::string(CommandsClient::kMaxReasonBytes + 500, 'a'));
  EXPECT_EQ(description().size(), CommandsClient::kMaxReasonBytes);
  // A 2-byte character across the limit is left out whole.
  c.fail("e3", "X", std::string(CommandsClient::kMaxReasonBytes - 1, 'a') + "\xc3\xa9");
  EXPECT_EQ(description(), std::string(CommandsClient::kMaxReasonBytes - 1, 'a'));
}

// A failure may carry the service's response, as a success does.
TEST(CommandsClientTest, FailWithAResultCarriesItAsTheResponse)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  std::string topic, payload;
  int published = 0;
  ON_CALL(*mock, publish(_, _, _)).WillByDefault(
    Invoke([&](const std::string & t, const std::string & p, Qos) {
      topic = t;
      payload = p;
      ++published;
    }));
  CommandsClient c(mock, "robot-7");
  EXPECT_TRUE(c.fail("e1", "SERVICE_REPORTED_FAILURE", "no", R"({"success":false})"));
  EXPECT_EQ(topic, "$aws/commands/things/robot-7/executions/e1/response/json");
  Json::Value doc;
  std::string err;
  ASSERT_TRUE(aws_iot_bridge::common::parse_json(payload, doc, err)) << err;
  EXPECT_EQ(doc["status"].asString(), "FAILED");
  EXPECT_EQ(doc["statusReason"]["reasonCode"].asString(), "SERVICE_REPORTED_FAILURE");
  EXPECT_EQ(doc["statusReason"]["reasonDescription"].asString(), "no");
  EXPECT_EQ(doc["result"]["response"]["S"].asString(), R"({"success":false})");

  EXPECT_FALSE(
    c.fail("e2", "X", "no", std::string(CommandsClient::kMaxResultBytes + 1, 'x')));
  EXPECT_EQ(published, 1);
}

// What a command calls and how it is answered is tested in
// test_service_command_runner; these test the node's wiring.
// ---------- The allowlist ----------
class ServicesBridgeTest : public ::testing::Test {};

namespace
{
// Runs what the transport thread has handed to \p node, as its executor does once spinning.
void run_queued(const std::shared_ptr<ServicesBridgeNode> & node)
{
  rclcpp::executors::SingleThreadedExecutor exec;
  exec.add_node(node);
  exec.spin_some();
}

// Spins \p exec until \p done, for at most \p timeout. \returns done().
template<typename Pred>
bool spin_until(
  rclcpp::executors::SingleThreadedExecutor & exec, Pred done,
  std::chrono::milliseconds timeout = std::chrono::seconds(5))
{
  const auto end = std::chrono::steady_clock::now() + timeout;
  while (!done() && std::chrono::steady_clock::now() < end) {
    exec.spin_some();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return done();
}

// Node options that give the bridge \p entries (a JSON array, as text) as its
// services allowlist.
rclcpp::NodeOptions allowlist(const std::string & entries)
{
  return config_test::allowlists("services", R"({"allowlist":)" + entries + "}");
}

}  // namespace

TEST_F(ServicesBridgeTest, NothingIsAllowlistedWithoutAnAllowlistsFile)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  std::vector<std::string> pubs;
  ON_CALL(*mock, publish(_, _, _)).WillByDefault(
    Invoke([&](const std::string &, const std::string & p, Qos) {pubs.push_back(p);}));
  auto node = std::make_shared<ServicesBridgeNode>(mock, "robot-7");

  mock->deliver(
    "$aws/commands/things/robot-7/executions/n1/request/json", R"({"ros_service":"/toggle"})");
  run_queued(node);
  ASSERT_FALSE(pubs.empty());
  EXPECT_NE(pubs.back().find("NOT_ALLOWLISTED"), std::string::npos) << pubs.back();
}

TEST_F(ServicesBridgeTest, TheAllowlistsFileSetsTheAllowlist)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  auto node = std::make_shared<ServicesBridgeNode>(
    mock, "robot-7", allowlist(
      R"([
      {"ros_service":"/global_costmap/clear","ros_type":"std_srvs/srv/Trigger","timeout_sec":10},
      {"ros_service":"/rosbag2_recorder/snapshot","ros_type":"rosbag2_interfaces/srv/Snapshot"},
      {"ros_service":"/t"}
    ])"));
  // A client for each valid entry; the entry without a type is skipped.
  EXPECT_EQ(node->count_clients("/global_costmap/clear"), 1u);
  EXPECT_EQ(node->count_clients("/rosbag2_recorder/snapshot"), 1u);
  EXPECT_EQ(node->count_clients("/t"), 0u);
}

// A client made just before a call can lose its request, so each allowlisted
// service has one from the start.
TEST_F(ServicesBridgeTest, EachAllowlistedServiceHasAClientFromTheStart)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  auto node = std::make_shared<ServicesBridgeNode>(
    mock, "robot-7", allowlist(
      R"([
      {"ros_service":"/a","ros_type":"std_srvs/srv/Trigger"},
      {"ros_service":"/b","ros_type":"std_srvs/srv/SetBool"}
    ])"));
  EXPECT_EQ(node->count_clients("/a"), 1u);
  EXPECT_EQ(node->count_clients("/b"), 1u);
}

// The bridge's namespace is the one protected from self-lockout.
TEST_F(ServicesBridgeTest, SelfTargetingServiceRefused)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  auto node = std::make_shared<ServicesBridgeNode>(
    mock, "robot-7", allowlist(
      R"([
      {"ros_service":"/aws_iot_bridge/container/_container/unload_node",
       "ros_type":"composition_interfaces/srv/UnloadNode"},
      {"ros_service":"/aws_iot_bridge/services_bridge/set_parameters",
       "ros_type":"rcl_interfaces/srv/SetParameters"},
      {"ros_service":"/toggle","ros_type":"std_srvs/srv/SetBool"}])"));
  EXPECT_EQ(std::string(node->get_namespace()), "/aws_iot_bridge");
  // The others are dropped: no client is made for them.
  EXPECT_EQ(node->count_clients("/toggle"), 1u);
  EXPECT_EQ(node->count_clients("/aws_iot_bridge/container/_container/unload_node"), 0u);
  EXPECT_EQ(node->count_clients("/aws_iot_bridge/services_bridge/set_parameters"), 0u);
}

// ---------- End-to-end: a command invokes a real service and reports result ----------
TEST_F(ServicesBridgeTest, CommandInvokesServiceAndReportsResult)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  std::mutex pubs_mutex;
  std::vector<std::pair<std::string, std::string>> pubs;
  ON_CALL(*mock, publish(_, _, _)).WillByDefault(
    Invoke([&](const std::string & t, const std::string & p, Qos) {
      std::lock_guard<std::mutex> lock(pubs_mutex);
      pubs.emplace_back(t, p);
    }));

  // A real SetBool service that echoes success=request.data.
  auto svc_node = std::make_shared<rclcpp::Node>("svc_target");
  auto service = svc_node->create_service<std_srvs::srv::SetBool>(
    "/toggle",
    [](const std::shared_ptr<std_srvs::srv::SetBool::Request> req,
    std::shared_ptr<std_srvs::srv::SetBool::Response> resp) {
      resp->success = req->data;
      resp->message = req->data ? "on" : "off";
    });

  auto bridge = std::make_shared<ServicesBridgeNode>(
    mock, "robot-7",
    allowlist(
    R"([
      {"ros_service":"/toggle","ros_type":"std_srvs/srv/SetBool","timeout_sec":5}
    ])"));
  ASSERT_TRUE(mock->has_subscription(kRequestFilter));

  rclcpp::executors::SingleThreadedExecutor exec;
  exec.add_node(bridge);
  exec.add_node(svc_node);
  std::thread spin_thread([&exec]() {exec.spin();});

  // Deliver on the "transport thread": toggle with data=true.
  mock->deliver(
    "$aws/commands/things/robot-7/executions/exec-1/request/json",
    R"({"ros_service":"/toggle","request":{"data":true}})");

  bool ok = false;
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
  while (!ok && std::chrono::steady_clock::now() < deadline) {
    {
      std::lock_guard<std::mutex> lock(pubs_mutex);
      for (const auto & pr : pubs) {
        if (pr.first.find("executions/exec-1/response/json") != std::string::npos &&
          pr.second.find("\"status\":\"SUCCEEDED\"") != std::string::npos &&
          pr.second.find("\"response\"") != std::string::npos &&
          pr.second.find("success") != std::string::npos)
        {
          ok = true;
        }
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }

  exec.cancel();
  spin_thread.join();
  EXPECT_TRUE(ok) << "expected SUCCEEDED response with success:true";
}

// The transport-thread callback must return immediately: blocking it would
// freeze every bridge sharing the connection. Here the service never exists;
// delivery must still return at once, and the execution must later FAIL with
// SERVICE_UNAVAILABLE without anything blocking.
TEST_F(ServicesBridgeTest, CommandDeliveryNeverBlocksTransportThread)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  std::mutex pubs_mutex;
  std::vector<std::string> pubs;
  ON_CALL(*mock, publish(_, _, _)).WillByDefault(
    Invoke([&](const std::string &, const std::string & p, Qos) {
      std::lock_guard<std::mutex> lock(pubs_mutex);
      pubs.push_back(p);
    }));

  auto bridge = std::make_shared<ServicesBridgeNode>(
    mock, "robot-7", allowlist(
      R"([{"ros_service":"/no_such_service","ros_type":"std_srvs/srv/SetBool","timeout_sec":1}])"));

  const auto t0 = std::chrono::steady_clock::now();
  mock->deliver(
    "$aws/commands/things/robot-7/executions/e9/request/json",
    R"({"ros_service":"/no_such_service","request":{"data":true}})");
  EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::milliseconds(50));
  {
    std::lock_guard<std::mutex> lock(pubs_mutex);
    EXPECT_TRUE(pubs.empty());  // handed off, not executed inline
  }

  rclcpp::executors::SingleThreadedExecutor exec;
  exec.add_node(bridge);
  const auto failed = [&]() {
      std::lock_guard<std::mutex> lock(pubs_mutex);
      for (const auto & p : pubs) {
        if (p.find("SERVICE_UNAVAILABLE") != std::string::npos) {
          return true;
        }
      }
      return false;
    };
  EXPECT_TRUE(spin_until(exec, failed));
}

// The service starts after the command arrived. The command is sent when the
// bridge sees the service appear (a graph change), not when its timeout runs
// out: the timeout here is 20 s and the command must succeed well before it.
TEST_F(ServicesBridgeTest, CommandWaitsForAServiceThatAppearsLater)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  std::mutex pubs_mutex;
  std::vector<std::string> pubs;
  ON_CALL(*mock, publish(_, _, _)).WillByDefault(
    Invoke([&](const std::string &, const std::string & p, Qos) {
      std::lock_guard<std::mutex> lock(pubs_mutex);
      pubs.push_back(p);
    }));
  const auto answered = [&](const char * status) {
      std::lock_guard<std::mutex> lock(pubs_mutex);
      for (const auto & p : pubs) {
        if (p.find(status) != std::string::npos) {
          return true;
        }
      }
      return false;
    };

  auto bridge = std::make_shared<ServicesBridgeNode>(
    mock, "robot-7",
    allowlist(
    R"([
      {"ros_service":"/late_toggle","ros_type":"std_srvs/srv/SetBool","timeout_sec":20}
    ])"));
  rclcpp::executors::SingleThreadedExecutor exec;
  exec.add_node(bridge);

  mock->deliver(
    "$aws/commands/things/robot-7/executions/exec-late/request/json",
    R"({"ros_service":"/late_toggle","request":{"data":true}})");
  spin_until(exec, [] {return false;}, std::chrono::milliseconds(300));
  {
    std::lock_guard<std::mutex> lock(pubs_mutex);
    EXPECT_TRUE(pubs.empty()) << "gave up before the service appeared: " << pubs.front();
  }

  auto svc_node = std::make_shared<rclcpp::Node>("late_service_target");
  exec.add_node(svc_node);
  auto service = svc_node->create_service<std_srvs::srv::SetBool>(
    "/late_toggle",
    [](const std::shared_ptr<std_srvs::srv::SetBool::Request> req,
    std::shared_ptr<std_srvs::srv::SetBool::Response> resp) {resp->success = req->data;});
  EXPECT_TRUE(spin_until(exec, [&] {return answered("\"status\":\"SUCCEEDED\"");}))
    << "the command did not run once the service appeared";
}

// A request that does not fit the service's request type is the sender's fault,
// and the sender is told which field: it is not called with a wrong value.
TEST_F(ServicesBridgeTest, RequestThatDoesNotFitTheTypeIsABadPayload)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  std::vector<std::string> pubs;
  ON_CALL(*mock, publish(_, _, _)).WillByDefault(
    Invoke([&](const std::string &, const std::string & p, Qos) {pubs.push_back(p);}));
  auto bridge = std::make_shared<ServicesBridgeNode>(
    mock, "robot-7", allowlist(R"([{"ros_service":"/toggle","ros_type":"std_srvs/srv/SetBool"}])"));

  int n = 0;
  std::string reply;  // the last one published
  for (const char * payload : {R"({"ros_service":"/toggle","request":{"data":"yes"}})",
      R"({"ros_service":"/toggle","request":{"dta":true}})"})
  {
    pubs.clear();
    mock->deliver(
      "$aws/commands/things/robot-7/executions/b" + std::to_string(++n) + "/request/json",
      payload);
    run_queued(bridge);
    reply = pubs.empty() ? "" : pubs.back();
    EXPECT_NE(reply.find("BAD_PAYLOAD"), std::string::npos) << payload << ": " << reply;
  }
  EXPECT_NE(reply.find("dta: unknown field"), std::string::npos) << reply;
}

// A type that is not installed cannot be called: the execution fails at once.
TEST_F(ServicesBridgeTest, UnknownServiceTypeFailsTheExecution)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  std::vector<std::string> pubs;
  ON_CALL(*mock, publish(_, _, _)).WillByDefault(
    Invoke([&](const std::string &, const std::string & p, Qos) {pubs.push_back(p);}));
  auto bridge = std::make_shared<ServicesBridgeNode>(
    mock, "robot-7", allowlist(R"([{"ros_service":"/x","ros_type":"no_such_pkg/srv/Nope"}])"));

  mock->deliver("$aws/commands/things/robot-7/executions/e1/request/json",
    R"({"ros_service":"/x"})");
  run_queued(bridge);
  ASSERT_FALSE(pubs.empty());
  EXPECT_NE(pubs.back().find("BRIDGE_ERROR"), std::string::npos) << pubs.back();
}

// An entry whose client cannot be made (here its type is not installed; the same
// happens when DDS security denies the client) is warned about; the others get
// theirs. A command for it fails, saying why (see UnknownServiceTypeFailsTheExecution).
TEST_F(ServicesBridgeTest, AnEntryWhoseClientCannotBeMadeIsWarnedAbout)
{
  log_capture::LogCapture log;
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  auto node = std::make_shared<ServicesBridgeNode>(
    mock, "robot-7", allowlist(
      R"([
      {"ros_service":"/x","ros_type":"no_such_pkg/srv/Nope"},
      {"ros_service":"/a","ros_type":"std_srvs/srv/Trigger"}
    ])"));
  EXPECT_EQ(node->count_clients("/a"), 1u);
  EXPECT_EQ(node->count_clients("/x"), 0u);
  EXPECT_EQ(log.count("WARN", "no client for /x (no_such_pkg/srv/Nope)"), 1u);
}

// ---------- Commands router: one answer per execution on a shared connection ----------
namespace
{
constexpr const char * kUpload = "/aws_iot_bridge/rosbag_uploader/upload";
constexpr const char * kUploadPayload =
  R"({"ros_service":"/aws_iot_bridge/rosbag_uploader/upload"})";
}  // namespace

TEST(CommandsRouterTest, RoutesClaimedServicesAndTheRestToTheCatchAll)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  std::vector<std::string> claimed_got, catch_all_got;

  CommandsClient uploader(mock, "robot-7");
  uploader.claim({kUpload});
  uploader.on_command(
    [&](const std::string & id, const std::string &) {claimed_got.push_back(id);});
  uploader.subscribe();

  CommandsClient services(mock, "robot-7");
  services.on_command(
    [&](const std::string & id, const std::string &) {catch_all_got.push_back(id);});
  services.subscribe();

  // Both clients share ONE request subscription owned by the router.
  EXPECT_EQ(mock->subscription_count(kRequestFilter), 1u);

  mock->deliver("$aws/commands/things/robot-7/executions/a/request/json", kUploadPayload);
  mock->deliver(
    "$aws/commands/things/robot-7/executions/b/request/json", R"({"ros_service":"/toggle"})");
  mock->deliver("$aws/commands/things/robot-7/executions/c/request/json", "");

  EXPECT_EQ(claimed_got, std::vector<std::string>({"a"}));
  EXPECT_EQ(catch_all_got, std::vector<std::string>({"b", "c"}));
}

TEST(CommandsRouterTest, ReadsTheRosServiceOfAPayload)
{
  using aws_iot_bridge::common::CommandsRouter;
  EXPECT_EQ(CommandsRouter::ros_service_of(R"({"ros_service":"/a","request":{}})"), "/a");
  for (const char * payload : {"", "[1]", "not json", R"({"command":"/a"})",
      R"({"ros_service":1})", R"({"ros_service":{"name":"/a"}})"})
  {
    EXPECT_EQ(CommandsRouter::ros_service_of(payload), "") << payload;
  }
}

// Requests arrive at least once: a repeated execution runs only once. Only the
// latest executions are remembered.
TEST(CommandsRouterTest, RepeatedExecutionRunsOnce)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  CommandsClient client(mock, "robot-7");
  std::vector<std::string> ran;
  client.on_command([&](const std::string & id, const std::string &) {ran.push_back(id);});
  client.subscribe();
  const auto request = [&](const std::string & id) {
      mock->deliver(
        "$aws/commands/things/robot-7/executions/" + id + "/request/json",
        R"({"ros_service":"/x"})");
    };

  request("e0");
  request("e0");
  EXPECT_EQ(ran, (std::vector<std::string>{"e0"}));

  for (int i = 1; i <= 10; ++i) {
    request("e" + std::to_string(i));
  }
  request("e0");  // ten newer executions since: no longer remembered
  EXPECT_EQ(ran.size(), 12u);
  EXPECT_EQ(ran.back(), "e0");
}

TEST(CommandsRouterTest, UnclaimedWithoutACatchAllFailsOnce)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  std::vector<std::pair<std::string, std::string>> pubs;
  ON_CALL(*mock, publish(_, _, _)).WillByDefault(
    Invoke([&](const std::string & t, const std::string & p, Qos) {pubs.emplace_back(t, p);}));

  CommandsClient uploader(mock, "robot-7");
  uploader.claim({kUpload});
  uploader.on_command([](const std::string &, const std::string &) {
      FAIL() << "unclaimed command routed to a claiming client";
    });
  uploader.subscribe();

  mock->deliver(
    "$aws/commands/things/robot-7/executions/z/request/json", R"({"ros_service":"/toggle"})");
  ASSERT_EQ(pubs.size(), 1u);
  EXPECT_EQ(pubs[0].first, "$aws/commands/things/robot-7/executions/z/response/json");
  EXPECT_NE(
    pubs[0].second.find("no node of the bridge handles ros_service '/toggle'"), std::string::npos)
    << pubs[0].second;
  EXPECT_NE(pubs[0].second.find("NOT_ALLOWLISTED"), std::string::npos);
}

// AWS's answers to responses are only logged; a second subscribe() is a no-op;
// a request topic without an execution ID is ignored.
TEST(CommandsRouterTest, OddDeliveriesAreHarmless)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  std::vector<std::string> got;
  CommandsClient client(mock, "robot-7");
  client.on_command([&](const std::string & id, const std::string &) {got.push_back(id);});
  client.subscribe();
  client.subscribe();
  EXPECT_EQ(mock->subscription_count(kRequestFilter), 1u);

  EXPECT_EQ(
    mock->deliver(
      "$aws/commands/things/robot-7/executions/e1/response/accepted/json", "{}"), 1u);
  EXPECT_EQ(
    mock->deliver(
      "$aws/commands/things/robot-7/executions/e1/response/rejected/json",
      R"({"error":"InvalidRequest"})"), 1u);
  mock->deliver("$aws/commands/things/robot-7/executions//request/json", "{}");
  EXPECT_TRUE(got.empty());
  EXPECT_EQ(
    CommandsClient::execution_id_from_request_topic("$aws/commands/things/T/x/e1/request/json"),
    "");
}

// A payload that names no service (not an object, no "ros_service", or one
// that is not a string) goes to the catch-all node, which judges it.
TEST(CommandsRouterTest, PayloadNamingNoServiceGoesToTheCatchAll)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  std::vector<std::string> claimed, catch_all;
  CommandsClient uploader(mock, "robot-7");
  uploader.claim({kUpload});
  uploader.on_command([&](const std::string & id, const std::string &) {claimed.push_back(id);});
  uploader.subscribe();
  CommandsClient services(mock, "robot-7");
  services.on_command(
    [&](const std::string & id, const std::string &) {catch_all.push_back(id);});
  services.subscribe();

  int n = 0;
  for (const char * payload : {"[1]", "not json", R"({"data":1})",
      R"({"ros_service":{"name":"/aws_iot_bridge/rosbag_uploader/upload"}})",
      R"({"ros_service":["/aws_iot_bridge/rosbag_uploader/upload"]})"})
  {
    EXPECT_NO_THROW(
      mock->deliver(
        "$aws/commands/things/robot-7/executions/p" + std::to_string(++n) + "/request/json",
        payload)) << payload;
  }
  EXPECT_TRUE(claimed.empty());
  EXPECT_EQ(catch_all, (std::vector<std::string>{"p1", "p2", "p3", "p4", "p5"}));
}

// A client that subscribed without a handler answers nothing itself: the
// execution fails rather than staying unanswered.
TEST(CommandsRouterTest, ClientWithoutAHandlerFailsTheExecution)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  std::vector<std::string> pubs;
  ON_CALL(*mock, publish(_, _, _)).WillByDefault(
    Invoke([&](const std::string &, const std::string & p, Qos) {pubs.push_back(p);}));
  CommandsClient client(mock, "robot-7");
  client.subscribe();
  mock->deliver(
    "$aws/commands/things/robot-7/executions/x1/request/json", R"({"ros_service":"/a"})");
  ASSERT_EQ(pubs.size(), 1u);
  EXPECT_NE(pubs[0].find("NOT_ALLOWLISTED"), std::string::npos);
}

// Two nodes claiming one service: the first wins (and it is logged).
TEST(CommandsRouterTest, AServiceClaimedTwiceGoesToTheFirstClaimer)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  std::vector<std::string> first, second;
  CommandsClient a(mock, "robot-7");
  a.claim({kUpload});
  a.on_command([&](const std::string & id, const std::string &) {first.push_back(id);});
  a.subscribe();
  CommandsClient b(mock, "robot-7");
  b.claim({kUpload});
  b.on_command([&](const std::string & id, const std::string &) {second.push_back(id);});
  b.subscribe();

  mock->deliver("$aws/commands/things/robot-7/executions/u1/request/json", kUploadPayload);
  EXPECT_EQ(first, std::vector<std::string>({"u1"}));
  EXPECT_TRUE(second.empty());
}

TEST(CommandsRouterTest, LastClientGoneRemovesSubscriptions)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  {
    CommandsClient c(mock, "robot-7");
    c.subscribe();
    EXPECT_EQ(mock->total_subscriptions(), 3u);  // request + accepted + rejected
  }
  EXPECT_EQ(mock->total_subscriptions(), 0u);
}

// ---------- Large responses returned through S3 ----------
namespace
{
// A bridge with a /toggle SetBool service behind it, spinning on its own
// thread, and a recorder for what it publishes.
struct S3Rig
{
  std::shared_ptr<NiceMock<MockTransport>> mock = std::make_shared<NiceMock<MockTransport>>();
  std::mutex pubs_mutex;
  std::vector<std::pair<std::string, std::string>> pubs;
  std::shared_ptr<rclcpp::Node> svc_node = std::make_shared<rclcpp::Node>("svc_target");
  rclcpp::Service<std_srvs::srv::SetBool>::SharedPtr service;
  std::shared_ptr<ServicesBridgeNode> bridge;
  rclcpp::executors::SingleThreadedExecutor exec;
  std::thread spin_thread;

  explicit S3Rig(ServicesBridgeNode::UploadFn upload = nullptr)
  {
    ON_CALL(*mock, publish(_, _, _)).WillByDefault(
      Invoke([this](const std::string & t, const std::string & p, Qos) {
        std::lock_guard<std::mutex> lock(pubs_mutex);
        pubs.emplace_back(t, p);
      }));
    service = svc_node->create_service<std_srvs::srv::SetBool>(
      "/toggle",
      [](const std::shared_ptr<std_srvs::srv::SetBool::Request> req,
      std::shared_ptr<std_srvs::srv::SetBool::Response> resp) {
        resp->success = req->data;
        resp->message = "ok";
      });
    ServicesBridgeNode::Seams seams;
    seams.upload = std::move(upload);
    bridge = std::make_shared<ServicesBridgeNode>(
      mock, "robot-7",
      allowlist(
        R"([{"ros_service":"/toggle","ros_type":"std_srvs/srv/SetBool","timeout_sec":5}])"),
      std::move(seams));
  }

  void start()
  {
    exec.add_node(bridge);
    exec.add_node(svc_node);
    spin_thread = std::thread([this]() {exec.spin();});
  }

  void stop()
  {
    if (spin_thread.joinable()) {
      exec.cancel();
      spin_thread.join();
    }
  }
  ~S3Rig() {stop();}

  void request(const std::string & id, bool with_url)
  {
    mock->deliver(
      "$aws/commands/things/robot-7/executions/" + id + "/request/json",
      with_url ?
      R"({"ros_service":"/toggle","request":{"data":true},"response_s3_presigned_url":")" +
      std::string(kS3Url) + R"("})" :
      R"({"ros_service":"/toggle","request":{"data":true}})");
  }

  std::string response_of(const std::string & id)
  {
    std::lock_guard<std::mutex> lock(pubs_mutex);
    for (const auto & [t, p] : pubs) {
      if (t.find("executions/" + id + "/response/json") != std::string::npos) {
        return p;
      }
    }
    return "";
  }

  bool wait_response(const std::string & id)
  {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    while (std::chrono::steady_clock::now() < end) {
      if (!response_of(id).empty()) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
  }
};

using aws_iot_bridge::common::HttpPutResult;
}  // namespace

TEST_F(ServicesBridgeTest, LargeResponseIsUploadedAndAcknowledgedWithItsSize)
{
  std::mutex m;
  std::string url, body, content_type;
  S3Rig rig([&](const std::string & u, const std::string & b, const std::string & ct,
    const std::atomic<bool> *) {
      std::lock_guard<std::mutex> lock(m);
      url = u;
      body = b;
      content_type = ct;
      HttpPutResult r;
      r.ok = true;
      r.http_status = 200;
      return r;
    });
  rig.start();

  rig.request("s1", true);
  ASSERT_TRUE(rig.wait_response("s1"));

  const std::string reply = rig.response_of("s1");
  EXPECT_NE(reply.find("SUCCEEDED"), std::string::npos) << reply;
  std::lock_guard<std::mutex> lock(m);
  EXPECT_EQ(url, kS3Url);
  EXPECT_EQ(content_type, "application/json");
  EXPECT_NE(body.find("\"success\":true"), std::string::npos) << body;
  EXPECT_NE(reply.find("uploaded"), std::string::npos) << reply;
  EXPECT_NE(reply.find("bytes\\\":" + std::to_string(body.size())), std::string::npos) << reply;
}

TEST_F(ServicesBridgeTest, FailedUploadFailsTheExecution)
{
  S3Rig rig([](const std::string &, const std::string &, const std::string &,
    const std::atomic<bool> *) {
      HttpPutResult r;
      r.http_status = 403;
      r.error = "PUT failed with HTTP status 403";
      return r;
    });
  rig.start();

  rig.request("s2", true);
  ASSERT_TRUE(rig.wait_response("s2"));
  const std::string reply = rig.response_of("s2");
  EXPECT_NE(reply.find("FAILED"), std::string::npos) << reply;
  EXPECT_NE(reply.find("UPLOAD_FAILED"), std::string::npos) << reply;
  EXPECT_NE(reply.find("403"), std::string::npos) << reply;
}

// A slow upload runs on the worker thread: the executor keeps answering other
// commands meanwhile.
TEST_F(ServicesBridgeTest, UploadDoesNotBlockTheExecutor)
{
  std::atomic<bool> release{false};
  std::atomic<bool> started{false};
  S3Rig rig([&](const std::string &, const std::string &, const std::string &,
    const std::atomic<bool> * cancel) {
      started = true;
      const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
      while (!release && !cancel->load() && std::chrono::steady_clock::now() < end) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
      HttpPutResult r;
      r.ok = true;
      return r;
    });
  rig.start();

  rig.request("big", true);
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(8);
  while (!started && std::chrono::steady_clock::now() < end) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_TRUE(started);

  rig.request("small", false);
  EXPECT_TRUE(rig.wait_response("small"));
  EXPECT_TRUE(rig.response_of("big").empty());

  release = true;
  EXPECT_TRUE(rig.wait_response("big"));
}

TEST_F(ServicesBridgeTest, DestroyingTheNodeCancelsTheUpload)
{
  std::atomic<bool> started{false};
  std::atomic<bool> saw_cancel{false};
  {
    S3Rig rig([&](const std::string &, const std::string &, const std::string &,
      const std::atomic<bool> * cancel) {
        started = true;
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!cancel->load() && std::chrono::steady_clock::now() < end) {
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        saw_cancel = cancel->load();
        return HttpPutResult{};
      });
    rig.start();
    rig.request("hang", true);
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    while (!started && std::chrono::steady_clock::now() < end) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_TRUE(started);
    rig.stop();
    const auto t0 = std::chrono::steady_clock::now();
    rig.bridge.reset();
    EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::seconds(3));
  }
  EXPECT_TRUE(saw_cancel);
}

// ---------- A service that says it failed ----------
// SetBool answers success=false here: the execution FAILS, with the service's
// message as the reason and its response as the result, and nothing is
// uploaded although a URL was given.
TEST_F(ServicesBridgeTest, ResponseWithSuccessFalseFailsTheExecution)
{
  std::atomic<int> uploads{0};
  S3Rig rig([&](const std::string &, const std::string &, const std::string &,
    const std::atomic<bool> *) {
      ++uploads;
      HttpPutResult r;
      r.ok = true;
      return r;
    });
  rig.start();

  rig.mock->deliver(
    "$aws/commands/things/robot-7/executions/f1/request/json",
    R"({"ros_service":"/toggle","request":{"data":false},"response_s3_presigned_url":")" +
    std::string(kS3Url) + R"("})");
  ASSERT_TRUE(rig.wait_response("f1"));
  Json::Value doc;
  std::string err;
  ASSERT_TRUE(aws_iot_bridge::common::parse_json(rig.response_of("f1"), doc, err)) << err;
  EXPECT_EQ(doc["status"].asString(), "FAILED");
  EXPECT_EQ(doc["statusReason"]["reasonCode"].asString(), "SERVICE_REPORTED_FAILURE");
  EXPECT_EQ(doc["statusReason"]["reasonDescription"].asString(), "ok");  // the message
  EXPECT_EQ(doc["result"]["response"]["S"].asString(), R"({"message":"ok","success":false})");
  EXPECT_EQ(uploads.load(), 0);
}

// Calls to one service, one after another, all use the service's one client
// and are all answered.
TEST_F(ServicesBridgeTest, CallsToOneServiceOneAfterAnotherShareItsClient)
{
  S3Rig rig;
  rig.start();
  for (int i = 1; i <= 4; ++i) {
    const std::string id = "seq-" + std::to_string(i);
    rig.request(id, false);
    ASSERT_TRUE(rig.wait_response(id)) << id << " was not answered";
    EXPECT_NE(rig.response_of(id).find("SUCCEEDED"), std::string::npos) << rig.response_of(id);
  }
  EXPECT_EQ(rig.bridge->count_clients("/toggle"), 1u);
}
