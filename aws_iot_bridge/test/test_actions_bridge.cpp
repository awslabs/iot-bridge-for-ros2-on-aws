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
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "aws_iot_bridge/actions_bridge_node.hpp"
#include "aws_iot_bridge/common/json_util.hpp"
#include "aws_iot_bridge/transport/transport_error.hpp"
#include "example_interfaces/action/fibonacci.hpp"
#include "json/json.h"
#include "jobs_test_helpers.hpp"
#include "config_test_helpers.hpp"
#include "log_capture.hpp"
#include "mock_transport.hpp"
#include "rclcpp/rclcpp.hpp"
#include "rclcpp_action/rclcpp_action.hpp"

using aws_iot_bridge::ActionsBridgeNode;
using aws_iot_bridge::transport::MockTransport;
using aws_iot_bridge::transport::Qos;
using ::testing::_;
using ::testing::Invoke;
using ::testing::NiceMock;
using namespace std::chrono_literals;

namespace
{
constexpr const char * kFibonacci =
  R"([{"ros_action":"/fibonacci","ros_type":"example_interfaces/action/Fibonacci"}])";

// Node options that give the bridge \p entries (a JSON array, as text) as its
// actions allowlist.
rclcpp::NodeOptions allowlist(const std::string & entries)
{
  return config_test::allowlists("actions", R"({"allowlist":)" + entries + "}");
}
}  // namespace
using namespace jobs_test;  // NOLINT(build/namespaces)

class ActionsBridgeTest : public ::testing::Test
{
protected:
  using Publishes = std::vector<std::pair<std::string, std::string>>;

  // A bridge whose actions allowlist is \p entries (by default /fibonacci).
  std::shared_ptr<ActionsBridgeNode> make_node(
    const std::shared_ptr<NiceMock<MockTransport>> & mock, Publishes * publishes,
    const std::string & entries = kFibonacci,
    ActionsBridgeNode::Seams seams = ActionsBridgeNode::Seams())
  {
    ON_CALL(*mock, publish(_, _, _)).WillByDefault(
      Invoke([publishes](const std::string & t, const std::string & p, Qos) {
        publishes->emplace_back(t, p);
      }));
    return std::make_shared<ActionsBridgeNode>(
      mock, "robot-7", allowlist(entries), std::move(seams));
  }

  // Seams that report every feedback message, not at most one a second.
  static ActionsBridgeNode::Seams feedback_every_time()
  {
    ActionsBridgeNode::Seams seams;
    seams.feedback_min_period = 0ms;
    return seams;
  }

  // After a job's final update: AWS accepts it, and the node, free again, asks for the next job.
  void expect_asks_for_the_next_job(
    const std::shared_ptr<NiceMock<MockTransport>> & mock, Publishes & publishes,
    const std::shared_ptr<ActionsBridgeNode> & node, const std::string & job_id = "J1")
  {
    const int gets = count(publishes, kNextGet);
    accept_claim(mock, publishes, job_id);
    spin_until(node, [&] {return count(publishes, kNextGet) > gets;});
    EXPECT_GT(count(publishes, kNextGet), gets) << "did not ask for the next job";
  }

  // Runs what the transport thread has handed to \p node, as its executor does once spinning.
  static void run_queued(const std::shared_ptr<ActionsBridgeNode> & node)
  {
    rclcpp::executors::SingleThreadedExecutor exec;
    exec.add_node(node);
    exec.spin_some();
  }

  static void spin_for(
    const std::shared_ptr<ActionsBridgeNode> & node,
    std::chrono::milliseconds d)
  {
    rclcpp::executors::SingleThreadedExecutor exec;
    exec.add_node(node);
    const auto end = std::chrono::steady_clock::now() + d;
    while (std::chrono::steady_clock::now() < end) {
      exec.spin_some();
      std::this_thread::sleep_for(5ms);
    }
  }

  // Spins \p node until \p done (or \p budget runs out).
  static void spin_until(
    const std::shared_ptr<ActionsBridgeNode> & node, const std::function<bool()> & done,
    std::chrono::milliseconds budget = 3s)
  {
    rclcpp::executors::SingleThreadedExecutor exec;
    exec.add_node(node);
    const auto end = std::chrono::steady_clock::now() + budget;
    while (!done() && std::chrono::steady_clock::now() < end) {
      exec.spin_some();
      std::this_thread::sleep_for(5ms);
    }
  }

  // The node starts its Jobs client at once: it subscribes, then asks AWS for
  // the next job. Spins \p node until it has asked.
  static void spin_until_jobs_start(
    const std::shared_ptr<ActionsBridgeNode> & node, const Publishes & publishes)
  {
    rclcpp::executors::SingleThreadedExecutor exec;
    exec.add_node(node);
    const auto end = std::chrono::steady_clock::now() + 3s;
    while (count(publishes, kNextGet) == 0 && std::chrono::steady_clock::now() < end) {
      exec.spin_some();
      std::this_thread::sleep_for(5ms);
    }
  }

  static int count(const Publishes & pubs, const std::string & topic)
  {
    int n = 0;
    for (const auto & [t, p] : pubs) {
      n += t == topic ? 1 : 0;
    }
    return n;
  }

  // AWS accepts the latest update of \p job_id: the claim (which delivers the job
  // to the node) or a final update.
  static void accept_claim(
    const std::shared_ptr<NiceMock<MockTransport>> & mock, const Publishes & pubs,
    const std::string & job_id)
  {
    std::string token;
    for (const auto & [t, p] : pubs) {
      if (t == update_topic(job_id)) {
        token = parse(p)["clientToken"].asString();
      }
    }
    mock->deliver(
      update_topic(job_id, "/accepted"), R"({"clientToken":")" + token + R"(","timestamp":1})");
  }
};

TEST_F(ActionsBridgeTest, NothingIsAllowlistedWithoutAnAllowlistsFile)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  Publishes publishes;
  ON_CALL(*mock, publish(_, _, _)).WillByDefault(
    Invoke([&](const std::string & t, const std::string & p, Qos) {
      publishes.emplace_back(t, p);
    }));
  auto node = std::make_shared<ActionsBridgeNode>(mock, "robot-7");
  spin_until_jobs_start(node, publishes);

  mock->deliver(kNextAccepted, execution("J1", 1, R"({"ros_action":"/fibonacci","goal":{}})"));
  accept_claim(mock, publishes, "J1");
  run_queued(node);
  bool refused = false;
  for (const auto & [t, p] : publishes) {
    refused = refused || (t == update_topic("J1") &&
      p.find("not allowlisted") != std::string::npos);
  }
  EXPECT_TRUE(refused);
}

// An entry that cannot be used is skipped with a warning; the others apply.
TEST_F(ActionsBridgeTest, MalformedAllowlistEntriesAreWarnedAboutAndSkipped)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  Publishes publishes;
  log_capture::LogCapture logs;
  auto node = make_node(
    mock, &publishes,
    R"(["/oops",{"ros_action":"/fibonacci","ros_type":"example_interfaces/action/Fibonacci"}])");
  EXPECT_EQ(logs.count("WARN", "skipping an allowlist entry that is not an object"), 1u);
  spin_until_jobs_start(node, publishes);

  mock->deliver(kNextAccepted, execution("J1", 1, R"({"ros_action":"/oops","goal":{}})"));
  accept_claim(mock, publishes, "J1");
  run_queued(node);
  bool refused = false;
  for (const auto & [t, p] : publishes) {
    refused = refused || (t == update_topic("J1") &&
      p.find("not allowlisted") != std::string::npos);
  }
  EXPECT_TRUE(refused);
}

TEST_F(ActionsBridgeTest, JobsAreFetchedAtStart)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  Publishes publishes;
  auto node = make_node(mock, &publishes);
  spin_until_jobs_start(node, publishes);

  EXPECT_TRUE(mock->has_subscription(kNotify));
  EXPECT_EQ(count(publishes, kNextGet), 1);
}

// A claimed job arriving on the transport thread is only queued; ROS entities
// are created when the executor drains it.
TEST_F(ActionsBridgeTest, ClaimedJobIsHandedToTheExecutorThread)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  Publishes publishes;
  auto node = make_node(mock, &publishes);
  spin_until_jobs_start(node, publishes);

  run_queued(node);
  mock->deliver(kNextAccepted,
    execution("J9", 2, R"({"ros_action":"/fibonacci","goal":{"order":3}})"));
  run_queued(node);  // the client asked to be woken at the claim's timeout
  accept_claim(mock, publishes, "J9");
  EXPECT_EQ(node->count_clients("/fibonacci/_action/send_goal"), 0u);  // nothing made yet

  run_queued(node);
  // Now preparing: the action client is created on the executor.
  EXPECT_EQ(node->count_clients("/fibonacci/_action/send_goal"), 1u);
}

// A job for an action that isn't allowlisted fails, and the next job is asked for.
TEST_F(ActionsBridgeTest, UnknownActionFailsJobAndAsksForTheNext)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  Publishes publishes;
  auto node = make_node(mock, &publishes);
  spin_until_jobs_start(node, publishes);

  mock->deliver(kNextAccepted, execution("J1", 1, R"({"ros_action":"/nope","goal":{}})"));
  accept_claim(mock, publishes, "J1");
  run_queued(node);

  bool failed = false;
  for (const auto & [t, p] : publishes) {
    if (t == update_topic("J1") && p.find("FAILED") != std::string::npos) {
      failed = true;
    }
  }
  EXPECT_TRUE(failed);

  const int gets = count(publishes, kNextGet);
  accept_claim(mock, publishes, "J1");  // AWS applies the FAILED update
  spin_until(node, [&] {return count(publishes, kNextGet) > gets;});
  EXPECT_GT(count(publishes, kNextGet), gets);
}

// A goal the node cannot build (here: the allowlisted type does not exist)
// fails its job with the reason.
TEST_F(ActionsBridgeTest, GoalThatCannotBeBuiltFailsTheJob)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  Publishes publishes;
  auto node = make_node(
    mock, &publishes, R"([{"ros_action":"/ghost","ros_type":"no_such_pkg/action/Ghost"}])");
  spin_until_jobs_start(node, publishes);

  mock->deliver(kNextAccepted, execution("J1", 1, R"({"ros_action":"/ghost","goal":{}})"));
  accept_claim(mock, publishes, "J1");
  run_queued(node);

  std::string error;
  for (const auto & [t, p] : publishes) {
    if (t == update_topic("J1") && p.find("FAILED") != std::string::npos) {
      error = parse(p)["statusDetails"]["error"].asString();
    }
  }
  EXPECT_NE(error.find("no_such_pkg"), std::string::npos) << error;
  expect_asks_for_the_next_job(mock, publishes, node);
}

// A goal that does not fit the action's goal type is not sent with its values
// altered: the job fails, and says which field.
TEST_F(ActionsBridgeTest, GoalThatDoesNotFitItsTypeFailsTheJob)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  Publishes publishes;
  auto node = make_node(mock, &publishes);
  spin_until_jobs_start(node, publishes);

  mock->deliver(kNextAccepted,
    execution("J1", 1, R"({"ros_action":"/fibonacci","goal":{"order":"five"}})"));
  accept_claim(mock, publishes, "J1");
  run_queued(node);

  std::string error;
  for (const auto & [t, p] : publishes) {
    if (t == update_topic("J1") && p.find("FAILED") != std::string::npos) {
      error = parse(p)["statusDetails"]["error"].asString();
    }
  }
  EXPECT_EQ(error.find("order: expected an integer"), 0u) << error;
  expect_asks_for_the_next_job(mock, publishes, node);
}

// Jobs queued while the connection was down are found again after it returns.
TEST_F(ActionsBridgeTest, IdleNodeFetchesAgainAfterReconnect)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  Publishes publishes;
  auto node = make_node(mock, &publishes);
  spin_until_jobs_start(node, publishes);
  mock->deliver(kNextAccepted, R"({"timestamp":1})");  // nothing pending
  const int gets = count(publishes, kNextGet);

  mock->disconnect();
  mock->reconnect(false);
  spin_until(node, [&] {return count(publishes, kNextGet) > gets;});
  EXPECT_GT(count(publishes, kNextGet), gets);
}

// Destroying the node removes its subscriptions and connect callback.
TEST_F(ActionsBridgeTest, DestructorRemovesCallbacks)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  Publishes publishes;
  {
    auto node = make_node(mock, &publishes);
    spin_until_jobs_start(node, publishes);
    EXPECT_GT(mock->total_subscriptions(), 0u);
  }
  EXPECT_EQ(mock->total_subscriptions(), 0u);
  const int before = count(publishes, kNextGet);
  mock->fire_connect();  // must not touch the destroyed node
  EXPECT_EQ(count(publishes, kNextGet), before);
}

// ---- Jobs run against a real action server ----
namespace
{
using Fibonacci = example_interfaces::action::Fibonacci;
using FibonacciGoalHandle = rclcpp_action::ServerGoalHandle<Fibonacci>;

// A Fibonacci server on /fibonacci that runs each goal for \p steps steps of
// 50 ms (10 s by default), publishing feedback each step, then succeeds with
// the sequence; it honours cancel requests unless told not to.
class FibonacciServer
{
public:
  explicit FibonacciServer(bool honour_cancel, int steps = 200)
  : node_(std::make_shared<rclcpp::Node>("fibonacci_server")), honour_cancel_(honour_cancel),
    steps_(steps)
  {
    server_ = rclcpp_action::create_server<Fibonacci>(
      node_, "/fibonacci",
      [this](const rclcpp_action::GoalUUID &, std::shared_ptr<const Fibonacci::Goal>) {
        return reject_ ? rclcpp_action::GoalResponse::REJECT :
               rclcpp_action::GoalResponse::ACCEPT_AND_EXECUTE;
      },
      [this](std::shared_ptr<FibonacciGoalHandle>) {
        cancel_requests_++;
        return honour_cancel_ ? rclcpp_action::CancelResponse::ACCEPT :
               rclcpp_action::CancelResponse::REJECT;
      },
      [this](std::shared_ptr<FibonacciGoalHandle> gh) {
        worker_ = std::thread([this, gh]() {run(gh);});
      });
  }
  ~FibonacciServer()
  {
    stop_ = true;
    if (worker_.joinable()) {
      worker_.join();
    }
  }

  rclcpp::Node::SharedPtr node() const {return node_;}
  void reject_goals() {reject_ = true;}
  void abort_goals() {abort_ = true;}
  int cancel_requests() const {return cancel_requests_;}
  bool cancelled() const {return cancelled_;}

private:
  void run(std::shared_ptr<FibonacciGoalHandle> gh)
  {
    auto feedback = std::make_shared<Fibonacci::Feedback>();
    for (int i = 0; i < steps_ && !stop_; ++i) {
      if (gh->is_canceling()) {
        gh->canceled(std::make_shared<Fibonacci::Result>());
        cancelled_ = true;
        return;
      }
      feedback->sequence.push_back(i);
      gh->publish_feedback(feedback);
      std::this_thread::sleep_for(50ms);
    }
    if (!stop_) {
      auto result = std::make_shared<Fibonacci::Result>();
      result->sequence = feedback->sequence;
      if (abort_) {
        gh->abort(result);
      } else {
        gh->succeed(result);
      }
    }
  }

  rclcpp::Node::SharedPtr node_;
  rclcpp_action::Server<Fibonacci>::SharedPtr server_;
  bool honour_cancel_;
  int steps_;
  std::thread worker_;
  std::atomic<bool> stop_{false};
  std::atomic<bool> reject_{false};
  std::atomic<bool> abort_{false};
  std::atomic<int> cancel_requests_{0};
  std::atomic<bool> cancelled_{false};
};
}  // namespace

class ActionsBridgeServerTest : public ActionsBridgeTest
{
protected:
  // Spins the bridge and \p server until \p done (or \p budget runs out).
  void spin_until(
    const std::shared_ptr<ActionsBridgeNode> & bridge, const FibonacciServer & server,
    const std::function<bool()> & done, std::chrono::milliseconds budget)
  {
    rclcpp::executors::SingleThreadedExecutor exec;
    exec.add_node(bridge);
    exec.add_node(server.node());
    const auto end = std::chrono::steady_clock::now() + budget;
    while (std::chrono::steady_clock::now() < end && !done()) {
      exec.spin_some();
      std::this_thread::sleep_for(5ms);
    }
  }

  // J1 is claimed and its goal is running on \p server.
  void run_j1(
    const std::shared_ptr<NiceMock<MockTransport>> & mock,
    const std::shared_ptr<ActionsBridgeNode> & node, const FibonacciServer & server,
    Publishes * publishes)
  {
    spin_until_jobs_start(node, *publishes);
    mock->deliver(kNextAccepted,
      execution("J1", 1, R"({"ros_action":"/fibonacci","goal":{"order":5}})"));
    accept_claim(mock, *publishes, "J1");
    const auto accepted = [&] {
        for (const auto & [t, p] : *publishes) {
          if (t == update_topic("J1") && p.find("accepted") != std::string::npos) {return true;}
        }
        return false;
      };
    spin_until(node, server, accepted, 10s);
    ASSERT_TRUE(accepted()) << "the goal was not accepted";
  }

  // The statusDetails of J1's last FAILED update (null if none).
  static Json::Value failure_of_j1(const Publishes & publishes)
  {
    Json::Value details;
    for (const auto & [t, p] : publishes) {
      if (t == update_topic("J1") && p.find("\"FAILED\"") != std::string::npos) {
        details = parse(p)["statusDetails"];
      }
    }
    return details;
  }

  // AWS reports that J1 is no longer pending.
  static void end_j1_in_the_cloud(const std::shared_ptr<NiceMock<MockTransport>> & mock)
  {
    mock->deliver(kNotify, R"({"timestamp":1})");
  }
};

// The job's goal runs on the server; its acceptance, feedback and result are
// reported to the job, and the next job is asked for.
TEST_F(ActionsBridgeServerTest, JobRunsTheActionAndReportsItsResult)
{
  FibonacciServer server(true, 3);
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  Publishes publishes;
  auto node = make_node(mock, &publishes, kFibonacci, feedback_every_time());
  spin_until_jobs_start(node, publishes);
  mock->deliver(kNextAccepted,
    execution("J1", 1, R"({"ros_action":"/fibonacci","goal":{"order":3}})"));
  accept_claim(mock, publishes, "J1");
  const int gets = count(publishes, kNextGet);

  spin_until(
    node, server, [&] {
      for (const auto & [t, p] : publishes) {
        if (t == update_topic("J1") && p.find("SUCCEEDED") != std::string::npos) {return true;}
      }
      return false;
    }, 10s);

  std::vector<std::string> statuses;
  std::string result;
  bool feedback = false;
  for (const auto & [t, p] : publishes) {
    if (t != update_topic("J1")) {
      continue;
    }
    const Json::Value doc = parse(p);
    statuses.push_back(doc["status"].asString());
    feedback = feedback || doc["statusDetails"].isMember("feedback");
    if (doc["status"] == "SUCCEEDED") {
      result = doc["statusDetails"]["result"].asString();
    }
  }
  ASSERT_GE(statuses.size(), 3u);
  EXPECT_EQ(statuses[1], "IN_PROGRESS") << "goal acceptance";
  EXPECT_EQ(statuses.back(), "SUCCEEDED");
  EXPECT_TRUE(feedback) << "no feedback reported";
  EXPECT_EQ(result, R"({"sequence":[0,1,2]})");
  accept_claim(mock, publishes, "J1");  // AWS accepts the final update
  spin_until(node, server, [&] {return count(publishes, kNextGet) > gets;}, 3s);
  EXPECT_GT(count(publishes, kNextGet), gets) << "did not ask for the next job";
}

TEST_F(ActionsBridgeServerTest, ResultIsUploadedToTheDocumentsUrl)
{
  FibonacciServer server(true, 3);
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  Publishes publishes;
  std::string url;
  std::string body;
  std::string content_type;
  ActionsBridgeNode::Seams seams;
  seams.upload = [&](const std::string & u, const std::string & b, const std::string & c,
    const std::atomic<bool> *) {
      url = u;
      body = b;
      content_type = c;
      aws_iot_bridge::common::HttpPutResult put;
      put.ok = true;
      return put;
    };
  auto node = make_node(mock, &publishes, kFibonacci, seams);
  spin_until_jobs_start(node, publishes);
  const std::string s3 = "https://bucket.s3.us-east-1.amazonaws.com/r.json?X-Amz-Signature=abc";
  mock->deliver(kNextAccepted,
    execution("J1", 1, R"({"ros_action":"/fibonacci","goal":{"order":3},)"
    R"("result_s3_presigned_url":")" + s3 + R"("})"));
  accept_claim(mock, publishes, "J1");

  std::string result;
  spin_until(
    node, server, [&] {
      for (const auto & [t, p] : publishes) {
        if (t == update_topic("J1") && p.find("SUCCEEDED") != std::string::npos) {
          result = parse(p)["statusDetails"]["result"].asString();
          return true;
        }
      }
      return false;
    }, 10s);

  EXPECT_EQ(url, s3);
  EXPECT_EQ(body, R"({"sequence":[0,1,2]})");
  EXPECT_EQ(content_type, "application/json");
  EXPECT_EQ(result, R"({"uploaded":true,"bytes":20})");
  expect_asks_for_the_next_job(mock, publishes, node);
}

TEST_F(ActionsBridgeServerTest, ResultThatCannotBeUploadedFailsTheJob)
{
  FibonacciServer server(true, 3);
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  Publishes publishes;
  ActionsBridgeNode::Seams seams;
  seams.upload = [](const std::string &, const std::string &, const std::string &,
    const std::atomic<bool> *) {
      aws_iot_bridge::common::HttpPutResult put;
      put.error = "S3 PUT returned HTTP 403";
      return put;
    };
  auto node = make_node(mock, &publishes, kFibonacci, seams);
  spin_until_jobs_start(node, publishes);
  mock->deliver(kNextAccepted,
    execution("J1", 1, R"({"ros_action":"/fibonacci","goal":{"order":3},)"
    R"("result_s3_presigned_url":"https://b.s3.amazonaws.com/r.json?X-Amz-Signature=abc"})"));
  accept_claim(mock, publishes, "J1");

  Json::Value details;
  spin_until(
    node, server, [&] {
      for (const auto & [t, p] : publishes) {
        if (t == update_topic("J1") && p.find("\"FAILED\"") != std::string::npos) {
          details = parse(p)["statusDetails"];
          return true;
        }
      }
      return false;
    }, 10s);

  EXPECT_EQ(details["code"].asString(), "UPLOAD_FAILED");
  EXPECT_EQ(details["upload_error"].asString(), "S3 PUT returned HTTP 403");
  expect_asks_for_the_next_job(mock, publishes, node);
}


// The action server starts after the job was claimed. The goal is sent when the
// bridge sees the server appear (a graph change), not when its 5 s wait runs
// out: the job must finish well before that.
TEST_F(ActionsBridgeServerTest, GoalWaitsForAnActionServerThatAppearsLater)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  Publishes publishes;
  auto node = make_node(mock, &publishes, kFibonacci, feedback_every_time());
  spin_until_jobs_start(node, publishes);
  mock->deliver(kNextAccepted,
    execution("J1", 1, R"({"ros_action":"/fibonacci","goal":{"order":3}})"));
  accept_claim(mock, publishes, "J1");
  const auto finished = [&] {
      for (const auto & [t, p] : publishes) {
        if (t == update_topic("J1") && p.find("SUCCEEDED") != std::string::npos) {return true;}
      }
      return false;
    };
  {
    rclcpp::executors::SingleThreadedExecutor exec;
    exec.add_node(node);
    const auto end = std::chrono::steady_clock::now() + 500ms;
    while (std::chrono::steady_clock::now() < end) {
      exec.spin_some();
      std::this_thread::sleep_for(5ms);
    }
    ASSERT_EQ(node->count_clients("/fibonacci/_action/send_goal"), 1u)
      << "gave up before the server appeared";
    ASSERT_TRUE(failure_of_j1(publishes).isNull());
  }

  FibonacciServer server(true, 3);
  spin_until(node, server, finished, 3s);
  EXPECT_TRUE(finished()) << "the goal was not sent once the server appeared";
}

// A goal the action server refuses fails its job, and the bridge is free.
TEST_F(ActionsBridgeServerTest, GoalTheServerRejectsFailsTheJob)
{
  FibonacciServer server(true, 3);
  server.reject_goals();
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  Publishes publishes;
  auto node = make_node(mock, &publishes);
  spin_until_jobs_start(node, publishes);
  mock->deliver(kNextAccepted,
    execution("J1", 1, R"({"ros_action":"/fibonacci","goal":{"order":3}})"));
  accept_claim(mock, publishes, "J1");

  spin_until(node, server, [&] {return !failure_of_j1(publishes).isNull();}, 10s);
  const Json::Value details = failure_of_j1(publishes);
  ASSERT_FALSE(details.isNull()) << "the job was not failed";
  EXPECT_NE(details.toStyledString().find("reject"), std::string::npos) << details;
  expect_asks_for_the_next_job(mock, publishes, node);
}

// A goal the server aborts fails its job with ABORTED and the result.
TEST_F(ActionsBridgeServerTest, GoalTheServerAbortsFailsTheJob)
{
  FibonacciServer server(true, 2);
  server.abort_goals();
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  Publishes publishes;
  auto node = make_node(mock, &publishes);
  spin_until_jobs_start(node, publishes);
  mock->deliver(kNextAccepted,
    execution("J1", 1, R"({"ros_action":"/fibonacci","goal":{"order":2}})"));
  accept_claim(mock, publishes, "J1");

  spin_until(node, server, [&] {return !failure_of_j1(publishes).isNull();}, 10s);
  const Json::Value details = failure_of_j1(publishes);
  ASSERT_FALSE(details.isNull()) << "the job was not failed";
  EXPECT_NE(details.toStyledString().find("ABORTED"), std::string::npos) << details;
  EXPECT_NE(details.toStyledString().find("sequence"), std::string::npos) << details;
  expect_asks_for_the_next_job(mock, publishes, node);
}

TEST_F(ActionsBridgeServerTest, RunningGoalIsCancelledAndNothingMoreIsReported)
{
  FibonacciServer server(true);
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  Publishes publishes;
  auto node = make_node(mock, &publishes);
  run_j1(mock, node, server, &publishes);

  end_j1_in_the_cloud(mock);
  const int updates = count(publishes, update_topic("J1"));
  const int gets = count(publishes, kNextGet);
  spin_until(node, server, [&] {return server.cancelled();}, 10s);

  EXPECT_TRUE(server.cancelled()) << "the goal was not cancelled";
  spin_until(node, server, [&] {return count(publishes, kNextGet) > gets;}, 3s);
  EXPECT_GT(count(publishes, kNextGet), gets) << "did not ask for the next job";
  EXPECT_EQ(count(publishes, update_topic("J1")), updates) << "updated a cancelled execution";
}

// Job updates that cannot be sent (the publish throws), from the goal's
// acceptance, feedback and result, are logged; the goal still runs to its end
// and the bridge is free for the next job.
TEST_F(ActionsBridgeServerTest, JobUpdatesThatCannotBeSentAreLoggedAndTheJobStillEnds)
{
  FibonacciServer server(true, 3);
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  Publishes publishes;
  auto node = make_node(mock, &publishes, kFibonacci, feedback_every_time());
  spin_until_jobs_start(node, publishes);
  mock->deliver(kNextAccepted,
    execution("J1", 1, R"({"ros_action":"/fibonacci","goal":{"order":3}})"));
  accept_claim(mock, publishes, "J1");

  log_capture::LogCapture logs;
  ON_CALL(*mock, publish(_, _, _)).WillByDefault(
    Invoke([&publishes](const std::string & t, const std::string & p, Qos) {
      if (t == update_topic("J1")) {
        throw aws_iot_bridge::transport::TransportError("cannot submit");
      }
      publishes.emplace_back(t, p);
    }));
  // Acceptance, at least one feedback, and the result.
  auto ended = [&] {return logs.count("ERROR", "cannot submit") >= 3;};
  EXPECT_NO_THROW(spin_until(node, server, ended, 10s));
  EXPECT_TRUE(ended()) << logs.count("ERROR", "cannot submit") << " failed update(s) logged";
}
