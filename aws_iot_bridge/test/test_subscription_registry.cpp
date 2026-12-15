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

#include <atomic>
#include <chrono>
#include <stdexcept>
#include <string>
#include <thread>

#include "aws_iot_bridge/transport/subscription_registry.hpp"

using aws_iot_bridge::transport::Qos;
using aws_iot_bridge::transport::SubscriptionId;
using aws_iot_bridge::transport::SubscriptionRegistry;
using namespace std::chrono_literals;

namespace
{
auto noop()
{
  return [](const std::string &, const std::string &) {};
}
}  // namespace

TEST(TopicMatchTest, ExactAndWildcards)
{
  EXPECT_TRUE(SubscriptionRegistry::topic_matches("a/b/c", "a/b/c"));
  EXPECT_FALSE(SubscriptionRegistry::topic_matches("a/b/c", "a/b"));
  EXPECT_FALSE(SubscriptionRegistry::topic_matches("a/b", "a/b/c"));
  EXPECT_TRUE(SubscriptionRegistry::topic_matches("a/+/c", "a/x/c"));
  EXPECT_FALSE(SubscriptionRegistry::topic_matches("a/+/c", "a/x/y/c"));
  EXPECT_TRUE(SubscriptionRegistry::topic_matches("a/#", "a/b/c"));
  EXPECT_TRUE(SubscriptionRegistry::topic_matches("a/#", "a"));  // parent level (MQTT spec)
  EXPECT_TRUE(SubscriptionRegistry::topic_matches(
      "$aws/commands/things/T/executions/+/request/json",
      "$aws/commands/things/T/executions/e1/request/json"));
  // First-level wildcards never match $-topics.
  EXPECT_FALSE(SubscriptionRegistry::topic_matches("#", "$aws/things/T/shadow"));
  EXPECT_FALSE(SubscriptionRegistry::topic_matches("+/things/T", "$aws/things/T"));
  EXPECT_FALSE(SubscriptionRegistry::topic_matches("", "a"));
  EXPECT_FALSE(SubscriptionRegistry::topic_matches("a", ""));
}

// Same filter registered twice -> one broker SUBSCRIBE, one UNSUBSCRIBE (on the
// last removal), and both callbacks get each message (no duplicate delivery
// from the broker since there is only one broker subscription).
TEST(SubscriptionRegistryTest, RefcountsSharedFilters)
{
  SubscriptionRegistry r;
  r.connection_up(false);
  const auto a = r.add("x/y", Qos::AtMostOnce, noop());
  const auto b = r.add("x/y", Qos::AtMostOnce, noop());
  EXPECT_TRUE(a.send_subscribe);
  EXPECT_FALSE(b.send_subscribe);
  EXPECT_EQ(r.count("x/y"), 2u);

  const auto ra = r.remove(a.id);
  EXPECT_TRUE(ra.found);
  EXPECT_FALSE(ra.send_unsubscribe);
  const auto rb = r.remove(b.id);
  EXPECT_TRUE(rb.send_unsubscribe);
  EXPECT_EQ(rb.filter, "x/y");
  EXPECT_EQ(r.count("x/y"), 0u);
  EXPECT_FALSE(r.remove(b.id).found);  // unknown id ignored
}

TEST(SubscriptionRegistryTest, QosUpgradeResubscribes)
{
  SubscriptionRegistry r;
  r.connection_up(false);
  r.add("x", Qos::AtMostOnce, noop());
  const auto up = r.add("x", Qos::AtLeastOnce, noop());
  EXPECT_TRUE(up.send_subscribe);
  EXPECT_EQ(up.broker_qos, Qos::AtLeastOnce);
  const auto same = r.add("x", Qos::AtMostOnce, noop());
  EXPECT_FALSE(same.send_subscribe);
  EXPECT_EQ(same.broker_qos, Qos::AtLeastOnce);
}

TEST(SubscriptionRegistryTest, DispatchFansOutToEveryMatch)
{
  SubscriptionRegistry r;
  int a = 0, b = 0, c = 0;
  r.add("t/1", Qos::AtMostOnce, [&](const std::string &, const std::string &) {++a;});
  r.add("t/+", Qos::AtMostOnce, [&](const std::string &, const std::string &) {++b;});
  r.add("u/1", Qos::AtMostOnce, [&](const std::string &, const std::string &) {++c;});
  EXPECT_EQ(r.dispatch("t/1", "p"), 2u);
  EXPECT_EQ(a, 1);
  EXPECT_EQ(b, 1);
  EXPECT_EQ(c, 0);
}

// A callback that removes a LATER registration in the same dispatch: the
// removed callback must not run (and removal must not deadlock).
TEST(SubscriptionRegistryTest, RemoveFromInsideCallbackIsSafe)
{
  SubscriptionRegistry r;
  SubscriptionId second = 0;
  int second_calls = 0;
  r.add(
    "t", Qos::AtMostOnce, [&](const std::string &, const std::string &) {r.remove(second);});
  second = r.add("t", Qos::AtMostOnce,
      [&](const std::string &, const std::string &) {++second_calls;}).id;
  EXPECT_EQ(r.dispatch("t", "p"), 1u);
  EXPECT_EQ(second_calls, 0);
}

// remove() from another thread waits for an in-flight callback to finish, so
// the caller may then destroy what the callback captured.
TEST(SubscriptionRegistryTest, RemoveWaitsForInFlightCallback)
{
  SubscriptionRegistry r;
  std::atomic<bool> entered{false}, finished{false};
  const auto id = r.add(
    "t", Qos::AtMostOnce, [&](const std::string &, const std::string &) {
      entered = true;
      std::this_thread::sleep_for(150ms);
      finished = true;
    }).id;

  std::thread transport_thread([&]() {r.dispatch("t", "p");});
  while (!entered) {
    std::this_thread::sleep_for(1ms);
  }
  r.remove(id);  // must block until the callback returns
  EXPECT_TRUE(finished);
  transport_thread.join();
}

TEST(SubscriptionRegistryTest, CallbackExceptionsAreContained)
{
  SubscriptionRegistry r;
  int after = 0;
  r.add(
    "t", Qos::AtMostOnce,
    [](const std::string &, const std::string &) {throw std::runtime_error("boom");});
  r.add(
    "t", Qos::AtMostOnce, [](const std::string &, const std::string &) {throw 42;});
  r.add("t", Qos::AtMostOnce, [&](const std::string &, const std::string &) {++after;});
  EXPECT_NO_THROW(r.dispatch("t", "p"));
  EXPECT_EQ(after, 1);
}

// The transport thread runs every connect callback, whatever one of them does.
TEST(SubscriptionRegistryTest, ConnectCallbackExceptionsAreContained)
{
  SubscriptionRegistry r;
  int after = 0;
  r.add_connect([]() {throw std::runtime_error("boom");});
  r.add_connect([]() {throw 42;});
  r.add_connect([&]() {++after;});
  EXPECT_NO_THROW(r.fire_connect());
  EXPECT_EQ(after, 1);
}

// A connect callback removed by an earlier one in the same round is not run.
TEST(SubscriptionRegistryTest, ConnectCallbackRemovedDuringTheRoundIsNotRun)
{
  SubscriptionRegistry r;
  int second = 0;
  aws_iot_bridge::transport::SubscriptionId id = 0;
  r.add_connect([&]() {r.remove_connect(id);});
  id = r.add_connect([&]() {++second;});
  r.fire_connect();
  EXPECT_EQ(second, 0);
}

TEST(SubscriptionRegistryTest, ConnectCallbacksAddFireRemove)
{
  SubscriptionRegistry r;
  int n = 0;
  const auto id = r.add_connect([&]() {++n;});
  r.fire_connect();
  r.fire_connect();
  EXPECT_EQ(n, 2);
  r.remove_connect(id);
  r.fire_connect();
  EXPECT_EQ(n, 2);
}

// Subscribing while offline must NOT send a SUBSCRIBE; the first connect then
// sends each filter exactly once. A duplicate SUBSCRIBE replaces the broker's
// subscription, and replies routed meanwhile can be lost.
TEST(SubscriptionRegistryTest, OfflineSubscribesAreSentOnceOnConnect)
{
  SubscriptionRegistry r;
  const auto a = r.add("a", Qos::AtLeastOnce, noop());
  const auto b = r.add("b", Qos::AtMostOnce, noop());
  r.add("a", Qos::AtLeastOnce, noop());  // second registration, same filter
  EXPECT_FALSE(a.send_subscribe);
  EXPECT_FALSE(b.send_subscribe);

  const auto first = r.connection_up(/*session_present=*/false);
  ASSERT_EQ(first.size(), 2u);  // each distinct filter once
  EXPECT_EQ(first[0], std::make_pair(std::string("a"), Qos::AtLeastOnce));
  EXPECT_EQ(first[1], std::make_pair(std::string("b"), Qos::AtMostOnce));

  // Connected now: a new filter is sent by add() itself, not deferred.
  EXPECT_TRUE(r.add("c", Qos::AtMostOnce, noop()).send_subscribe);
}

// Reconnect with a resumed session: the broker still has our subscriptions, so
// only filters registered while offline are sent; a clean session resends all.
TEST(SubscriptionRegistryTest, ReconnectSendsOnlyWhatTheSessionLacks)
{
  SubscriptionRegistry r;
  r.add("old", Qos::AtMostOnce, noop());
  r.connection_up(false);
  r.connection_down();
  EXPECT_FALSE(r.add("new", Qos::AtMostOnce, noop()).send_subscribe);

  const auto resumed = r.connection_up(/*session_present=*/true);
  ASSERT_EQ(resumed.size(), 1u);
  EXPECT_EQ(resumed[0].first, "new");

  r.connection_down();
  const auto fresh = r.connection_up(/*session_present=*/false);
  EXPECT_EQ(fresh.size(), 2u);
}

// A SUBSCRIBE that failed is not in the resumed session: the next connect
// sends it again and does not count it as acked until its SUBACK.
TEST(SubscriptionRegistryTest, FailedSubscribeIsSentAgainOnResumedSession)
{
  SubscriptionRegistry r;
  r.connection_up(false);
  const auto failed = r.add("failed", Qos::AtLeastOnce, noop()).id;
  const auto held = r.add("held", Qos::AtLeastOnce, noop()).id;
  r.subscribe_acked("held");
  r.subscribe_failed("failed");
  r.subscribe_failed("not/registered");
  r.connection_down();

  const auto resumed = r.connection_up(/*session_present=*/true);

  ASSERT_EQ(resumed.size(), 1u);
  EXPECT_EQ(resumed[0], std::make_pair(std::string("failed"), Qos::AtLeastOnce));
  EXPECT_FALSE(r.is_acked(failed));
  EXPECT_TRUE(r.is_acked(held));
  EXPECT_TRUE(r.connection_up(true).empty()) << "resent on a later connect as well";
}

// Removed while offline: no UNSUBSCRIBE (can't send), and it is not subscribed
// on connect either.
TEST(SubscriptionRegistryTest, RemovedWhileOfflineIsForgotten)
{
  SubscriptionRegistry r;
  const auto id = r.add("gone", Qos::AtMostOnce, noop()).id;
  const auto rem = r.remove(id);
  EXPECT_TRUE(rem.found);
  EXPECT_FALSE(rem.send_unsubscribe);
  EXPECT_TRUE(r.connection_up(false).empty());
}

// A filter is acked by its SUBACK, and every registration sharing it sees that.
TEST(SubscriptionRegistryTest, AckedOnSuback)
{
  SubscriptionRegistry r;
  r.connection_up(false);
  const auto a = r.add("a", Qos::AtLeastOnce, noop()).id;
  const auto b = r.add("a", Qos::AtLeastOnce, noop()).id;
  EXPECT_FALSE(r.is_acked(a));
  r.subscribe_acked("other");
  EXPECT_FALSE(r.is_acked(a));
  r.subscribe_acked("a");
  EXPECT_TRUE(r.is_acked(a));
  EXPECT_TRUE(r.is_acked(b));
  EXPECT_FALSE(r.is_acked(9999));  // unknown id
}

// A disconnect un-acks everything. A resumed session acks what the broker still
// holds; anything re-subscribed waits for its SUBACK.
TEST(SubscriptionRegistryTest, AckFollowsTheConnection)
{
  SubscriptionRegistry r;
  r.connection_up(false);
  const auto held = r.add("held", Qos::AtLeastOnce, noop()).id;
  r.subscribe_acked("held");

  r.connection_down();
  EXPECT_FALSE(r.is_acked(held));
  const auto offline = r.add("offline", Qos::AtLeastOnce, noop()).id;

  r.connection_up(/*session_present=*/true);
  EXPECT_TRUE(r.is_acked(held));
  EXPECT_FALSE(r.is_acked(offline));
  r.subscribe_acked("offline");
  EXPECT_TRUE(r.is_acked(offline));

  r.connection_down();
  r.connection_up(/*session_present=*/false);
  EXPECT_FALSE(r.is_acked(held));
  EXPECT_FALSE(r.is_acked(offline));
}
