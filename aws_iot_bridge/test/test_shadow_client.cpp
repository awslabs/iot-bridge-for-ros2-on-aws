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

#include <chrono>
#include <memory>
#include <string>
#include <vector>

#include "aws_iot_bridge/common/shadow_client.hpp"
#include "log_capture.hpp"
#include "mock_transport.hpp"

using aws_iot_bridge::common::ShadowClient;
using aws_iot_bridge::transport::MockTransport;
using aws_iot_bridge::transport::Qos;
using ::testing::_;
using ::testing::Invoke;
using ::testing::NiceMock;

namespace
{
constexpr const char * kThing = "robot-7";
constexpr const char * kShadow = "example";
constexpr const char * kGet = "$aws/things/robot-7/shadow/name/example/get";
constexpr const char * kGetAccepted = "$aws/things/robot-7/shadow/name/example/get/accepted";
constexpr const char * kGetRejected = "$aws/things/robot-7/shadow/name/example/get/rejected";
constexpr const char * kUpdate = "$aws/things/robot-7/shadow/name/example/update";
constexpr const char * kUpdateAccepted = "$aws/things/robot-7/shadow/name/example/update/accepted";
constexpr const char * kUpdateDelta = "$aws/things/robot-7/shadow/name/example/update/delta";
constexpr const char * kUpdateRejected = "$aws/things/robot-7/shadow/name/example/update/rejected";

std::string delta_topic(const std::string & shadow)
{
  return "$aws/things/robot-7/shadow/name/" + shadow + "/update/delta";
}
}  // namespace

TEST(ShadowClientTest, SubscribesTheReservedReplyFilters)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  ShadowClient sc(mock, kThing, kShadow);
  sc.subscribe();
  const std::string base = "$aws/things/robot-7/shadow/name/+";
  EXPECT_EQ(mock->total_subscriptions(), 5u);
  for (const char * suffix : {"/get/accepted", "/get/rejected", "/update/delta",
      "/update/accepted", "/update/rejected"})
  {
    EXPECT_TRUE(mock->has_subscription(base + suffix)) << suffix;
  }
}

TEST(ShadowClientTest, NotFoundIsOnlyA404Reply)
{
  EXPECT_TRUE(ShadowClient::is_not_found(R"({"code":404,"message":"No shadow exists"})"));
  for (const char * other : {R"({"code":500})", R"({"code":"404"})", R"({"message":"x"})",
      "[404]", "404", "not json", ""})
  {
    EXPECT_NO_THROW(EXPECT_FALSE(ShadowClient::is_not_found(other)) << other);
  }
}

// Nothing is acknowledged before anything is subscribed.
TEST(ShadowClientTest, NotAckedBeforeSubscribing)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  ShadowClient sc(mock, kThing, kShadow);
  EXPECT_FALSE(sc.acked());
}

// subscribe() registers the five response filters (incl. update/accepted), with
// `+` for the shadow's name; a second subscribe() is a no-op.
TEST(ShadowClientTest, SubscribesToResponseTopics)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  ShadowClient sc(mock, kThing, kShadow);
  sc.subscribe();
  sc.subscribe();

  const std::string base = std::string("$aws/things/") + kThing + "/shadow/name/+";
  for (const char * suffix : {"/get/accepted", "/get/rejected", "/update/accepted",
      "/update/delta", "/update/rejected"})
  {
    EXPECT_EQ(mock->subscription_count(base + suffix), 1u) << suffix;
  }
}

// Clients of two shadows share the five filters (one broker subscription each,
// whatever the number of shadows), and each gets only its own shadow's messages.
TEST(ShadowClientTest, ClientsShareTheFiltersAndGetOnlyTheirOwnShadow)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  ShadowClient a(mock, kThing, "a");
  ShadowClient b(mock, kThing, "b");
  std::vector<std::string> a_deltas;
  std::vector<std::string> b_deltas;
  a.on_delta([&](const std::string & p) {a_deltas.push_back(p);});
  b.on_delta([&](const std::string & p) {b_deltas.push_back(p);});
  a.subscribe();
  b.subscribe();

  const std::string filter = std::string("$aws/things/") + kThing + "/shadow/name/+/update/delta";
  EXPECT_EQ(mock->subscription_count(filter), 2u);
  mock->deliver(delta_topic("a"), "for a");
  mock->deliver(delta_topic("b"), "for b");
  mock->deliver(std::string("$aws/things/") + kThing + "/shadow/name/other/update/delta", "x");
  EXPECT_EQ(a_deltas, (std::vector<std::string>{"for a"}));
  EXPECT_EQ(b_deltas, (std::vector<std::string>{"for b"}));
}

// Destroying the client removes every subscription it made, so no callback
// can reach a destroyed client.
TEST(ShadowClientTest, DestructorUnsubscribes)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  {
    ShadowClient sc(mock, kThing, kShadow);
    sc.on_delta([](const std::string &) {FAIL() << "delivered to a destroyed client";});
    sc.subscribe();
    EXPECT_EQ(mock->total_subscriptions(), 5u);
  }
  EXPECT_EQ(mock->total_subscriptions(), 0u);
  EXPECT_EQ(mock->deliver(kUpdateDelta, "{}"), 0u);
}

TEST(ShadowClientTest, GetPublishesEmptyToGetTopic)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  std::string topic = "unset";
  std::string payload = "unset";
  ON_CALL(*mock, publish(_, _, _)).WillByDefault(
    Invoke([&](const std::string & t, const std::string & p, Qos) {
      topic = t;
      payload = p;
    }));

  ShadowClient sc(mock, kThing, kShadow);
  sc.get();

  EXPECT_EQ(topic, kGet);
  EXPECT_EQ(payload, "");
}

TEST(ShadowClientTest, GetAcceptedDispatchesToCallback)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  ShadowClient sc(mock, kThing, kShadow);
  std::string got;
  sc.on_get_accepted([&](const std::string & p) {got = p;});
  sc.subscribe();

  const std::string doc = R"({"state":{"desired":{"allowlist":[]}}})";
  mock->deliver(kGetAccepted, doc);
  EXPECT_EQ(got, doc);
}

TEST(ShadowClientTest, DeltaDispatchesToCallback)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  ShadowClient sc(mock, kThing, kShadow);
  std::string got;
  sc.on_delta([&](const std::string & p) {got = p;});
  sc.subscribe();

  const std::string delta = R"({"state":{"allowlist":[{"ros_topic":"/x"}]}})";
  mock->deliver(kUpdateDelta, delta);
  EXPECT_EQ(got, delta);
}

// get/rejected (e.g. 404: shadow not created yet) still reaches the callback
// after being logged.
TEST(ShadowClientTest, GetRejectedDispatchesToCallback)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  ShadowClient sc(mock, kThing, kShadow);
  std::string got;
  sc.on_get_rejected([&](const std::string & p) {got = p;});
  sc.subscribe();

  const std::string err = R"({"code":404,"message":"No shadow exists"})";
  mock->deliver(kGetRejected, err);
  EXPECT_EQ(got, err);
  // update/rejected is handled (logged) without throwing.
  EXPECT_EQ(mock->deliver(kUpdateRejected, R"({"code":400})"), 1u);
}

TEST(ShadowClientTest, ReportWrapsAndPublishesToUpdate)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  std::string topic;
  std::string payload;
  ON_CALL(*mock, publish(_, _, _)).WillByDefault(
    Invoke([&](const std::string & t, const std::string & p, Qos) {
      topic = t;
      payload = p;
    }));

  ShadowClient sc(mock, kThing, kShadow);
  sc.report(R"({"status":"ok"})");

  EXPECT_EQ(topic, kUpdate);
  EXPECT_EQ(payload, R"({"state":{"reported":{"status":"ok"}}})");

  sc.report(R"({"status":"ok"})", "token-1");
  EXPECT_EQ(payload, R"({"state":{"reported":{"status":"ok"}},"clientToken":"token-1"})");
}

// update/accepted reaches the callback; its clientToken says which update.
TEST(ShadowClientTest, UpdateAcceptedDispatchesToCallback)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  ShadowClient sc(mock, kThing, kShadow);
  std::string got;
  sc.on_update_accepted([&](const std::string & p) {got = p;});
  sc.subscribe();

  const std::string reply = R"({"state":{"reported":{"x":1}},"version":7,"clientToken":"token-1"})";
  mock->deliver(kUpdateAccepted, reply);
  EXPECT_EQ(got, reply);
  EXPECT_EQ(ShadowClient::client_token_of(reply), "token-1");
  EXPECT_EQ(ShadowClient::client_token_of(R"({"state":{},"version":8})"), "");
  EXPECT_EQ(ShadowClient::client_token_of("not json"), "");
}

// ---- When the shadow is requested ----
namespace
{
int gets_sent(MockTransport & mock, ShadowClient & sc, int ticks = 1)
{
  int gets = 0;
  ON_CALL(mock, publish(_, _, _)).WillByDefault(
    Invoke([&](const std::string & t, const std::string &, Qos) {
      gets += t == kGet;
    }));
  for (int i = 0; i < ticks; ++i) {
    sc.tick();
  }
  ::testing::Mock::VerifyAndClearExpectations(&mock);
  return gets;
}
}  // namespace

TEST(ShadowClientTest, NothingIsRequestedBeforeFetch)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  ShadowClient sc(mock, kThing, kShadow);
  sc.subscribe();
  EXPECT_EQ(gets_sent(*mock, sc), 0);
}

TEST(ShadowClientTest, FetchRequestsOnceAndNotAgainAfterAReconnect)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  ShadowClient sc(mock, kThing, kShadow);
  sc.fetch();
  EXPECT_EQ(gets_sent(*mock, sc), 1);
  mock->deliver(kGetAccepted, "{}");
  EXPECT_EQ(gets_sent(*mock, sc), 0);

  mock->reconnect(true);
  EXPECT_EQ(gets_sent(*mock, sc), 0);

  sc.fetch();
  EXPECT_EQ(gets_sent(*mock, sc), 1) << "a second fetch is a new request";
}

// Nothing is requested while the reply subscriptions are not acknowledged; it
// is, once they are.
TEST(ShadowClientTest, NothingIsRequestedWhileTheSubscriptionsAreNotAcked)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  ShadowClient sc(mock, kThing, kShadow);
  sc.subscribe();
  mock->disconnect();
  sc.fetch();
  EXPECT_EQ(gets_sent(*mock, sc), 0);

  mock->reconnect(true);
  EXPECT_EQ(gets_sent(*mock, sc), 1);
}

// An unanswered get is repeated, with a doubling wait, and says so.
TEST(ShadowClientTest, AnUnansweredGetIsRequestedAgainAndLogged)
{
  using std::chrono::seconds;
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  auto now = aws_iot_bridge::common::RetryingRequest::Clock::time_point{} + std::chrono::hours(1);
  log_capture::LogCapture logs;
  ShadowClient sc(
    mock, kThing, kShadow, rclcpp::get_logger("test"), {}, seconds(2), [&]() {return now;});
  sc.fetch();
  EXPECT_EQ(gets_sent(*mock, sc), 1);
  EXPECT_EQ(logs.count("INFO", "no reply yet"), 0u) << "the first get is not a repeat";

  now += seconds(1);
  EXPECT_EQ(gets_sent(*mock, sc), 0) << "not due yet";
  now += seconds(1);
  EXPECT_EQ(gets_sent(*mock, sc), 1);
  EXPECT_EQ(logs.count("INFO", "no reply yet from shadow 'example'"), 1u);

  now += seconds(3);
  EXPECT_EQ(gets_sent(*mock, sc), 0) << "the wait doubled to 4 s";
  now += seconds(1);
  EXPECT_EQ(gets_sent(*mock, sc), 1);
}
