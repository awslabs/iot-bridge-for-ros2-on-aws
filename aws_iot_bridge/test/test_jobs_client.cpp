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
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "aws_iot_bridge/common/jobs_client.hpp"
#include "aws_iot_bridge/transport/transport_error.hpp"
#include "jobs_test_helpers.hpp"
#include "json/json.h"
#include "log_capture.hpp"
#include "mock_transport.hpp"
#include "rclcpp/logger.hpp"

using aws_iot_bridge::common::JobsClient;
using aws_iot_bridge::transport::MockTransport;
using aws_iot_bridge::transport::Qos;
using ::testing::_;
using ::testing::Invoke;
using ::testing::NiceMock;
using namespace std::chrono_literals;
using namespace jobs_test;  // NOLINT(build/namespaces)

// ---- JobsClient topic + payload mechanics ----
// An ordinary <jobId>/update/rejected is logged; the destructor unsubscribes all.
TEST(JobsClientTest, SubscribesRepliesAndUnsubscribesOnDestroy)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  {
    JobsClient c(mock, "robot-7");
    c.subscribe();
    c.subscribe();  // idempotent
    EXPECT_EQ(mock->total_subscriptions(), 5u);
    EXPECT_TRUE(mock->has_subscription(kNotify));
    EXPECT_TRUE(mock->has_subscription(kNextAccepted));
    EXPECT_TRUE(mock->has_subscription(kNextRejected));
    EXPECT_TRUE(mock->has_subscription("$aws/things/robot-7/jobs/+/update/accepted"));
    EXPECT_TRUE(mock->has_subscription("$aws/things/robot-7/jobs/+/update/rejected"));
    EXPECT_EQ(
      mock->deliver(
        update_topic("J1", "/rejected"),
        R"({"code":"InvalidRequest","message":"statusDetails invalid"})"),
      1u);
  }
  EXPECT_EQ(mock->total_subscriptions(), 0u);
}

namespace
{
// Publishes one update through a JobsClient and returns the parsed payload.
Json::Value published_update(
  const std::function<void(JobsClient &)> & update, std::string * topic = nullptr)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  std::string t, payload;
  ON_CALL(*mock, publish(_, _, _)).WillByDefault(
    Invoke([&](const std::string & to, const std::string & p, Qos) {t = to; payload = p;}));
  JobsClient c(mock, "robot-7");
  update(c);
  if (topic) {
    *topic = t;
  }
  Json::Value doc;
  std::string error;
  EXPECT_TRUE(aws_iot_bridge::common::parse_json(payload, doc, error)) << payload;
  return doc;
}
}  // namespace

TEST(JobsClientTest, UpdatePublishesStatus)
{
  std::string topic;
  const Json::Value doc = published_update(
    [](JobsClient & c) {c.update_succeeded("022", {{"result", "done"}});}, &topic);
  EXPECT_EQ(topic, "$aws/things/robot-7/jobs/022/update");
  EXPECT_EQ(doc["status"].asString(), "SUCCEEDED");
  EXPECT_EQ(doc["statusDetails"]["result"].asString(), "done");
}

TEST(JobsClientTest, FailedAndInProgressStatusStrings)
{
  EXPECT_EQ(
    published_update([](JobsClient & c) {c.update_failed("022", {{"error", "x"}});})["status"]
    .asString(), "FAILED");
  EXPECT_EQ(
    published_update([](JobsClient & c) {c.update_in_progress("022", {{"state", "accepted"}});})
    ["status"].asString(), "IN_PROGRESS");
}

// statusDetails is a string -> string map. A JSON document (feedback,
// result) travels as a string value, never as a nested object.
TEST(JobsClientTest, StatusDetailsValuesAreStrings)
{
  const std::string feedback = R"({"partial_sequence":[0,1,1,2]})";
  const Json::Value doc = published_update(
    [&](JobsClient & c) {c.update_in_progress("022", {{"feedback", feedback}});});
  ASSERT_TRUE(doc["statusDetails"]["feedback"].isString());
  EXPECT_EQ(doc["statusDetails"]["feedback"].asString(), feedback);
}

TEST(JobsClientTest, QuotesAndBackslashesAreEscaped)
{
  const std::string tricky = R"(say "hi" \ bye)";
  const Json::Value doc = published_update(
    [&](JobsClient & c) {c.update_failed("022", {{"error", tricky}});});
  EXPECT_EQ(doc["statusDetails"]["error"].asString(), tricky);
}

TEST(JobsClientTest, NoStatusDetailsWhenNoneOrAllEmpty)
{
  EXPECT_FALSE(
    published_update([](JobsClient & c) {c.update_succeeded("022");}).isMember("statusDetails"));
  EXPECT_FALSE(
    published_update([](JobsClient & c) {c.update_succeeded("022", {{"result", ""}});})
    .isMember("statusDetails"));
}

TEST(JobsClientTest, EmptyValueDroppedOthersKept)
{
  const Json::Value doc = published_update(
    [](JobsClient & c) {c.update_failed("022", {{"error", "boom"}, {"code", ""}});});
  EXPECT_EQ(doc["statusDetails"]["error"].asString(), "boom");
  EXPECT_FALSE(doc["statusDetails"].isMember("code"));
}

TEST(JobsClientTest, StatusDetailValueReplacesControlCharacters)
{
  EXPECT_EQ(JobsClient::status_detail_value("line1\nline2\tx\r\x7f!"), "line1 line2 x  !");
}

TEST(JobsClientTest, StatusDetailValueKeepsShortValuesUnchanged)
{
  const std::string fits(JobsClient::kMaxStatusDetailBytes, 'a');
  EXPECT_EQ(JobsClient::status_detail_value(fits), fits);
}

TEST(JobsClientTest, StatusDetailValueTruncatesLongValuesWithMarker)
{
  const std::string marker = JobsClient::kTruncatedMarker;
  const std::string out = JobsClient::status_detail_value(std::string(5000, 'a'));
  EXPECT_EQ(out.size(), JobsClient::kMaxStatusDetailBytes);
  EXPECT_EQ(out.substr(out.size() - marker.size()), marker);
  EXPECT_EQ(out.substr(0, out.size() - marker.size()),
    std::string(out.size() - marker.size(), 'a'));
}

TEST(JobsClientTest, StatusDetailValueTruncatesAtUtf8CharacterBoundary)
{
  std::string accents;
  for (int i = 0; i < 1000; ++i) {
    accents += "\xc3\xa9";  // "é": 2 bytes each, 2000 bytes in all
  }
  const std::string marker = JobsClient::kTruncatedMarker;
  const std::string out = JobsClient::status_detail_value(accents);
  ASSERT_LE(out.size(), JobsClient::kMaxStatusDetailBytes);
  const std::string kept = out.substr(0, out.size() - marker.size());
  EXPECT_EQ(kept.size() % 2, 0u) << "cut inside a 2-byte character";
  EXPECT_EQ(kept, accents.substr(0, kept.size()));
}

// A cut that falls inside a multi-byte character backs up to its start.
TEST(JobsClientTest, StatusDetailValueTruncatesInsideAThreeByteCharacter)
{
  std::string euros;
  for (int i = 0; i < 700; ++i) {
    euros += "\xe2\x82\xac";  // "€": 3 bytes each
  }
  const std::string marker = JobsClient::kTruncatedMarker;
  for (const std::string & prefix : {std::string(), std::string("a"), std::string("ab")}) {
    const std::string value = prefix + euros;
    const std::string out = JobsClient::status_detail_value(value);
    ASSERT_LE(out.size(), JobsClient::kMaxStatusDetailBytes);
    const std::string kept = out.substr(0, out.size() - marker.size());
    EXPECT_EQ((kept.size() - prefix.size()) % 3, 0u) << "cut inside a character";
    EXPECT_EQ(kept, value.substr(0, kept.size()));
  }
}

TEST(JobsClientTest, UpdateWithLongResultStaysWithinLimit)
{
  const Json::Value doc = published_update(
    [](JobsClient & c) {c.update_succeeded("022", {{"result", std::string(4000, 'r')}});});
  EXPECT_LE(doc["statusDetails"]["result"].asString().size(), JobsClient::kMaxStatusDetailBytes);
}

// ---- Fetching and claiming the next job ----
class JobsClientFlowTest : public ::testing::Test
{
protected:
  using Publishes = std::vector<std::pair<std::string, std::string>>;

  void SetUp() override
  {
    mock_ = std::make_shared<NiceMock<MockTransport>>();
    ON_CALL(*mock_, publish(_, _, _)).WillByDefault(
      Invoke([this](const std::string & t, const std::string & p, Qos) {
        std::lock_guard<std::mutex> lock(mutex_);
        publishes_.emplace_back(t, p);
      }));
  }
  void TearDown() override {client_.reset();}

  // Retries every 50 ms; a claim is abandoned after 250 ms.
  void start_client()
  {
    client_ = std::make_unique<JobsClient>(
      mock_, "robot-7", rclcpp::get_logger("jobs_client_test"),
      [this](std::chrono::steady_clock::time_point when) {
        std::lock_guard<std::mutex> lock(mutex_);
        wakes_.push_back(when);
      },
      50ms, [this]() {return now_;});
    client_->on_job(
      [this](const std::string & id, const std::string & doc) {jobs_.emplace_back(id, doc);});
    client_->on_cancelled([this](const std::string & id) {cancelled_.push_back(id);});
    client_->start();
  }

  // Time passes, with the client ticked every 10 ms as its owner's timer would.
  void advance(std::chrono::milliseconds d)
  {
    for (auto t = 0ms; t < d; t += 10ms) {
      now_ += 10ms;
      client_->tick();
    }
  }

  int count(const std::string & topic)
  {
    std::lock_guard<std::mutex> lock(mutex_);
    int n = 0;
    for (const auto & pub : publishes_) {
      n += pub.first == topic ? 1 : 0;
    }
    return n;
  }

  std::string last_payload(const std::string & topic)
  {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto it = publishes_.rbegin(); it != publishes_.rend(); ++it) {
      if (it->first == topic) {
        return it->second;
      }
    }
    return "";
  }

  // The accepted/rejected reply AWS sends for the latest update of \p job_id
  // (the claim, or a final update).
  void reply_to_claim(const std::string & job_id, const std::string & outcome)
  {
    const std::string token = parse(last_payload(update_topic(job_id)))["clientToken"].asString();
    mock_->deliver(
      update_topic(job_id, "/" + outcome), R"({"clientToken":")" + token + R"(","timestamp":1})");
  }

  // The client has asked and been told nothing is pending.
  void want_and_hear_nothing_pending()
  {
    client_->want_job();
    advance(100ms);
    mock_->deliver(kNextAccepted, R"({"timestamp":1})");
  }

  std::shared_ptr<NiceMock<MockTransport>> mock_;
  std::chrono::steady_clock::time_point now_ = std::chrono::steady_clock::time_point{} + 1h;
  std::unique_ptr<JobsClient> client_;
  std::mutex mutex_;
  Publishes publishes_;
  std::vector<std::pair<std::string, std::string>> jobs_;
  std::vector<std::string> cancelled_;
  std::vector<std::chrono::steady_clock::time_point> wakes_;  // each tick the client asked for

  bool asked_for_tick_at(std::chrono::steady_clock::time_point when)
  {
    std::lock_guard<std::mutex> lock(mutex_);
    return std::find(wakes_.begin(), wakes_.end(), when) != wakes_.end();
  }

  // J1 is claimed and running.
  void run_j1()
  {
    start_client();
    client_->want_job();
    advance(100ms);
    mock_->deliver(kNextAccepted, execution("J1", 3));
    reply_to_claim("J1", "accepted");
    ASSERT_EQ(jobs_.size(), 1u);
  }
};

// Not started: nothing is subscribed, so nothing can be requested.
TEST_F(JobsClientFlowTest, NothingIsRequestedBeforeItIsStarted)
{
  JobsClient client(
    mock_, "robot-7", rclcpp::get_logger("jobs_client_test"), {}, 50ms, [this]() {return now_;});
  client.want_job();
  for (int i = 0; i < 10; ++i) {
    now_ += 10ms;
    client.tick();
  }
  EXPECT_EQ(count(kNextGet), 0);
}

// AWS sends JSON; anything else (or an execution without a job ID) is not a job.
TEST_F(JobsClientFlowTest, RepliesThatCannotBeReadAreIgnored)
{
  start_client();
  client_->want_job();
  advance(100ms);
  mock_->deliver(kNextAccepted, "not json");
  mock_->deliver(kNotify, "not json");
  mock_->deliver(kNextAccepted, R"({"execution":"J1"})");
  mock_->deliver(kNextAccepted, R"({"execution":{"versionNumber":1}})");
  EXPECT_TRUE(jobs_.empty());
  EXPECT_EQ(count(update_topic("")), 0);

  // A claim's and a final update's reply that cannot be read are not theirs.
  mock_->deliver(kNextAccepted, execution("J1", 3));
  mock_->deliver(update_topic("J1", "/accepted"), "not json");
  EXPECT_TRUE(jobs_.empty());
  reply_to_claim("J1", "accepted");
  ASSERT_EQ(jobs_.size(), 1u);
  client_->update_succeeded("J1");
  client_->want_job();
  const int gets = count(kNextGet);
  mock_->deliver(update_topic("J1", "/accepted"), "not json");
  advance(200ms);
  EXPECT_EQ(count(kNextGet), gets) << "an unreadable reply released the fetch";
}

TEST_F(JobsClientFlowTest, NothingIsRequestedUntilAJobIsWanted)
{
  start_client();
  advance(300ms);
  EXPECT_EQ(count(kNextGet), 0);
}

TEST_F(JobsClientFlowTest, RequestWaitsForTheSubscriptionsToBeAcknowledged)
{
  mock_->set_auto_ack(false);
  start_client();
  client_->want_job();
  advance(200ms);
  EXPECT_EQ(count(kNextGet), 0);

  for (const auto & filter : {kNotify, kNextAccepted, kNextRejected,
      "$aws/things/robot-7/jobs/+/update/accepted", "$aws/things/robot-7/jobs/+/update/rejected"})
  {
    mock_->ack(filter);
  }
  advance(100ms);
  EXPECT_GE(count(kNextGet), 1);
}

TEST_F(JobsClientFlowTest, RequestIsRepeatedUntilAnswered)
{
  start_client();
  client_->want_job();
  advance(450ms);  // no reply: asked again after 50, 100, 200 ms ...
  EXPECT_GE(count(kNextGet), 3);

  mock_->deliver(kNextAccepted, R"({"timestamp":1})");  // nothing pending
  const int after = count(kNextGet);
  advance(300ms);
  EXPECT_EQ(count(kNextGet), after);
}

TEST_F(JobsClientFlowTest, ResourceNotFoundMeansNothingIsPending)
{
  start_client();
  client_->want_job();
  advance(100ms);
  mock_->deliver(kNextRejected, R"({"code":"ResourceNotFound","message":"No pending job"})");
  const int after = count(kNextGet);
  advance(300ms);
  EXPECT_EQ(count(kNextGet), after);
}

TEST_F(JobsClientFlowTest, OtherRejectionsAreRetried)
{
  start_client();
  client_->want_job();
  advance(100ms);
  mock_->deliver(kNextRejected, R"({"code":"RequestThrottled","message":"slow down"})");
  const int after = count(kNextGet);
  advance(400ms);
  EXPECT_GT(count(kNextGet), after);
}

// The claim is an UpdateJobExecution to IN_PROGRESS that only succeeds if the
// execution is still at the version we saw.
TEST_F(JobsClientFlowTest, ClaimsTheNextExecutionAtItsVersion)
{
  start_client();
  client_->want_job();
  advance(100ms);
  mock_->deliver(kNextAccepted, execution("J1", 3));

  ASSERT_EQ(count(update_topic("J1")), 1);
  const Json::Value claim = parse(last_payload(update_topic("J1")));
  EXPECT_EQ(claim["status"].asString(), "IN_PROGRESS");
  EXPECT_EQ(claim["expectedVersion"].asInt64(), 3);
  EXPECT_FALSE(claim["clientToken"].asString().empty());
  EXPECT_TRUE(jobs_.empty()) << "run before AWS accepted the claim";
}

TEST_F(JobsClientFlowTest, JobIsHandedOverOnceTheClaimIsAccepted)
{
  start_client();
  client_->want_job();
  advance(100ms);
  mock_->deliver(kNextAccepted, execution("J1", 3));
  reply_to_claim("J1", "accepted");

  ASSERT_EQ(jobs_.size(), 1u);
  EXPECT_EQ(jobs_[0].first, "J1");
  EXPECT_NE(jobs_[0].second.find("\"ros_action\":\"/fibonacci\""), std::string::npos);
  EXPECT_FALSE(client_->wanted());

  // Running: later offers are not claimed, and nothing is fetched.
  const int gets = count(kNextGet);
  advance(300ms);
  EXPECT_EQ(count(kNextGet), gets);
  mock_->deliver(kNotify, execution("J2", 1));
  EXPECT_EQ(count(update_topic("J2")), 0);
  EXPECT_EQ(jobs_.size(), 1u);
}

// Another update's accepted reply (e.g. the end of an earlier run of the same
// job) is not the claim's.
TEST_F(JobsClientFlowTest, AcceptedReplyThatIsNotTheClaimsIsIgnored)
{
  start_client();
  client_->want_job();
  advance(100ms);
  mock_->deliver(kNextAccepted, execution("J1", 3));
  mock_->deliver(update_topic("J1", "/accepted"), R"({"timestamp":1})");
  mock_->deliver(
    update_topic("J1", "/accepted"), R"({"clientToken":"someone-else","timestamp":1})");
  EXPECT_TRUE(jobs_.empty());

  reply_to_claim("J1", "accepted");
  EXPECT_EQ(jobs_.size(), 1u);
}

TEST_F(JobsClientFlowTest, RejectedClaimFetchesTheNextJobAgainAfterADelay)
{
  start_client();
  want_and_hear_nothing_pending();
  mock_->deliver(kNotify, execution("J1", 3));
  const int gets = count(kNextGet);
  reply_to_claim("J1", "rejected");

  EXPECT_TRUE(jobs_.empty());
  EXPECT_TRUE(client_->wanted());
  EXPECT_EQ(count(kNextGet), gets);  // not at once
  advance(200ms);
  EXPECT_GT(count(kNextGet), gets);

  mock_->deliver(kNextAccepted, execution("J1", 4));  // the fresh view is claimed
  EXPECT_EQ(count(update_topic("J1")), 2);
  EXPECT_EQ(parse(last_payload(update_topic("J1")))["expectedVersion"].asInt64(), 4);
}

TEST_F(JobsClientFlowTest, NotifyNextIsClaimedWhileAJobIsWanted)
{
  start_client();
  want_and_hear_nothing_pending();
  mock_->deliver(kNotify, execution("J5", 1));

  EXPECT_EQ(count(update_topic("J5")), 1);
  reply_to_claim("J5", "accepted");
  ASSERT_EQ(jobs_.size(), 1u);
  EXPECT_EQ(jobs_[0].first, "J5");
}

TEST_F(JobsClientFlowTest, NotifyNextIsIgnoredWhenNoJobIsWanted)
{
  start_client();
  mock_->deliver(kNotify, execution("J5", 1));
  mock_->deliver(kNotify, R"({"timestamp":1})");  // nothing pending now
  EXPECT_EQ(count(update_topic("J5")), 0);
}

// The same execution arrives from the fetch and from notify-next: claimed once.
TEST_F(JobsClientFlowTest, ExecutionOfferedTwiceIsClaimedOnce)
{
  start_client();
  client_->want_job();
  advance(100ms);
  mock_->deliver(kNotify, execution("J1", 3));
  mock_->deliver(kNextAccepted, execution("J1", 3));
  EXPECT_EQ(count(update_topic("J1")), 1);
}

TEST_F(JobsClientFlowTest, ClaimWithNoReplyIsAbandonedAndFetchedAgain)
{
  start_client();
  want_and_hear_nothing_pending();
  mock_->deliver(kNotify, execution("J1", 3));
  const int gets = count(kNextGet);

  advance(500ms);  // the claim times out after 250 ms
  EXPECT_GT(count(kNextGet), gets);
  mock_->deliver(kNextAccepted, execution("J1", 4));
  EXPECT_EQ(count(update_topic("J1")), 2);
}

TEST_F(JobsClientFlowTest, ReconnectFetchesAgainWhileAJobIsWanted)
{
  start_client();
  want_and_hear_nothing_pending();
  const int gets = count(kNextGet);

  mock_->disconnect();
  mock_->reconnect(false);
  advance(100ms);
  EXPECT_GT(count(kNextGet), gets);
}

TEST_F(JobsClientFlowTest, ReconnectDoesNotFetchBeforeAJobIsWanted)
{
  start_client();
  mock_->disconnect();
  mock_->reconnect(false);
  advance(300ms);
  EXPECT_EQ(count(kNextGet), 0);
}

// ---- A running job ending in the cloud ----
TEST_F(JobsClientFlowTest, NotifyNextNamingTheRunningJobChangesNothing)
{
  run_j1();
  const int gets = count(kNextGet);
  mock_->deliver(kNotify, execution("J1", 4));
  advance(200ms);
  EXPECT_EQ(count(kNextGet), gets);
  EXPECT_TRUE(cancelled_.empty());
}

TEST_F(JobsClientFlowTest, NotifyNextNamingAnotherJobMeansTheRunningJobEnded)
{
  run_j1();
  mock_->deliver(kNotify, execution("J2", 1));
  EXPECT_EQ(cancelled_, (std::vector<std::string>{"J1"}));
  EXPECT_EQ(count(update_topic("J2")), 0) << "claimed a job before the owner asked for one";
}

TEST_F(JobsClientFlowTest, NotifyNextWithNothingPendingMeansTheRunningJobEnded)
{
  run_j1();
  mock_->deliver(kNotify, R"({"timestamp":1})");
  EXPECT_EQ(cancelled_, (std::vector<std::string>{"J1"}));
}

TEST_F(JobsClientFlowTest, ReconnectCheckThatFindsTheRunningJobChangesNothing)
{
  run_j1();
  mock_->disconnect();
  mock_->reconnect(false);
  advance(100ms);
  mock_->deliver(kNextAccepted, execution("J1", 4));
  EXPECT_TRUE(cancelled_.empty());

  const int gets = count(kNextGet);
  advance(300ms);
  EXPECT_EQ(count(kNextGet), gets) << "kept checking after the reply";
}

TEST_F(JobsClientFlowTest, ReconnectCheckFindingNothingPendingMeansTheRunningJobEnded)
{
  run_j1();
  mock_->disconnect();
  mock_->reconnect(false);
  advance(100ms);
  mock_->deliver(kNextRejected, R"({"code":"ResourceNotFound","message":"No pending job"})");
  EXPECT_EQ(cancelled_, (std::vector<std::string>{"J1"}));
}

// A notification sent while offline is lost: the reconnect checks instead.
TEST_F(JobsClientFlowTest, ReconnectWhileRunningChecksTheJob)
{
  run_j1();
  const int gets = count(kNextGet);
  mock_->disconnect();
  mock_->reconnect(false);
  advance(100ms);
  EXPECT_GT(count(kNextGet), gets);

  mock_->deliver(kNextAccepted, R"({"timestamp":1})");
  EXPECT_EQ(cancelled_, (std::vector<std::string>{"J1"}));
}

// An update rejected because AWS ended the execution is expected (it can cross
// the notify-next): it is logged, and changes nothing.
TEST_F(JobsClientFlowTest, UpdateRejectedBecauseTheJobWasCancelledChangesNothing)
{
  run_j1();
  const int gets = count(kNextGet);
  mock_->deliver(
    update_topic("J1", "/rejected"),
    R"({"code":"InvalidStateTransition","message":"terminal",)"
    R"("executionState":{"status":"CANCELED","versionNumber":4}})");
  advance(200ms);
  EXPECT_EQ(count(kNextGet), gets);
  EXPECT_TRUE(cancelled_.empty());
}

// An update AWS rejects because AWS itself ended the execution (cancelled,
// removed, timed out or deleted) is expected, not a fault: no warning. Any
// other rejection is one.
TEST_F(JobsClientFlowTest, UpdateRejectedBecauseAwsEndedTheJobIsNotAWarning)
{
  run_j1();
  log_capture::LogCapture logs;
  for (const char * status : {"CANCELED", "REMOVED", "TIMED_OUT"}) {
    mock_->deliver(
      update_topic("J1", "/rejected"),
      std::string(R"({"code":"InvalidStateTransition","executionState":{"status":")") + status +
      R"(","versionNumber":4}})");
  }
  mock_->deliver(update_topic("J1", "/rejected"), R"({"code":"ResourceNotFound"})");
  EXPECT_EQ(logs.count("WARN", "update rejected"), 0u);
  EXPECT_EQ(logs.count("INFO", "update not applied"), 4u);
  EXPECT_EQ(logs.count("INFO", "the execution was deleted"), 1u);

  mock_->deliver(update_topic("J1", "/rejected"), R"({"code":"VersionMismatch"})");
  mock_->deliver(update_topic("J1", "/rejected"), "not json");
  EXPECT_EQ(logs.count("WARN", "job execution update rejected"), 2u);
  EXPECT_TRUE(cancelled_.empty());
}

// Replies that are JSON but not of the shape AWS documents (fields of the wrong
// type, not objects) are treated like unreadable ones, without throwing.
TEST_F(JobsClientFlowTest, RepliesOfTheWrongShapeAreIgnored)
{
  start_client();
  client_->want_job();
  advance(100ms);
  for (const char * reply : {
    R"({"execution":{"jobId":{"id":"J1"},"versionNumber":1}})",
    R"({"execution":{"jobId":"J1","versionNumber":"one"}})", "[1]", "5"})
  {
    EXPECT_NO_THROW(client_->tick());
    mock_->deliver(kNextAccepted, reply);
  }
  EXPECT_EQ(count(update_topic("J1")), 1) << "only the reply with a string jobId is claimed";
  mock_->deliver(update_topic("J1", "/accepted"), R"({"clientToken":{"x":1}})");
  mock_->deliver(update_topic("J1", "/rejected"), R"({"code":5,"executionState":"CANCELED"})");
  mock_->deliver(kNextRejected, R"({"code":["ResourceNotFound"]})");
  EXPECT_TRUE(jobs_.empty());
}

TEST_F(JobsClientFlowTest, UnreadableNextRejectionIsRetried)
{
  start_client();
  client_->want_job();
  advance(100ms);
  const int gets = count(kNextGet);
  mock_->deliver(kNextRejected, "not json");
  advance(200ms);
  EXPECT_GT(count(kNextGet), gets);
}

TEST_F(JobsClientFlowTest, EndedJobIsReportedOnce)
{
  run_j1();
  mock_->deliver(kNotify, R"({"timestamp":1})");
  mock_->deliver(kNotify, execution("J2", 1));
  EXPECT_EQ(cancelled_, (std::vector<std::string>{"J1"}));
}

// want_job() ends the running job: it is no longer watched.
TEST_F(JobsClientFlowTest, WantingTheNextJobStopsWatchingTheLastOne)
{
  run_j1();
  client_->want_job();
  mock_->deliver(kNotify, R"({"timestamp":1})");
  EXPECT_TRUE(cancelled_.empty());
}

// ---- After a job finishes ----
TEST_F(JobsClientFlowTest, FinalUpdateCarriesAClientToken)
{
  run_j1();
  client_->update_succeeded("J1");
  const Json::Value doc = parse(last_payload(update_topic("J1")));
  EXPECT_EQ(doc["status"].asString(), "SUCCEEDED");
  EXPECT_FALSE(doc["clientToken"].asString().empty());
}

// Until AWS has applied the final update, the finished job still looks
// IN_PROGRESS to a fetch: the next job is fetched only once it is answered.
TEST_F(JobsClientFlowTest, NextJobIsFetchedOnceTheFinalUpdateIsAccepted)
{
  run_j1();
  client_->update_succeeded("J1");
  client_->want_job();
  const int gets = count(kNextGet);
  advance(200ms);
  EXPECT_EQ(count(kNextGet), gets) << "fetched before the final update was applied";

  reply_to_claim("J1", "accepted");
  advance(100ms);
  EXPECT_GT(count(kNextGet), gets);
}

TEST_F(JobsClientFlowTest, RejectedFinalUpdateAlsoReleasesTheFetch)
{
  run_j1();
  client_->update_failed("J1", {{"error", "x"}});
  client_->want_job();
  const int gets = count(kNextGet);
  reply_to_claim("J1", "rejected");
  advance(100ms);
  EXPECT_GT(count(kNextGet), gets);
}

TEST_F(JobsClientFlowTest, UnansweredFinalUpdateStopsHoldingAfterATimeout)
{
  run_j1();
  client_->update_succeeded("J1");
  client_->want_job();
  const int gets = count(kNextGet);
  advance(500ms);  // the timeout is 250 ms here
  EXPECT_GT(count(kNextGet), gets);
}

// ---- When the client asks to be ticked ----
// Its owner ticks it only when asked, so each deadline must be asked for.
TEST_F(JobsClientFlowTest, AcknowledgedSubscriptionsAskForATick)
{
  mock_->set_auto_ack(false);
  start_client();
  client_->want_job();
  wakes_.clear();
  mock_->ack(kNotify);
  EXPECT_TRUE(asked_for_tick_at(now_));
}

TEST_F(JobsClientFlowTest, ClaimAsksForATickAtItsTimeout)
{
  start_client();
  client_->want_job();
  advance(100ms);
  wakes_.clear();
  mock_->deliver(kNextAccepted, execution("J1", 3));
  EXPECT_TRUE(asked_for_tick_at(now_ + 250ms));
  client_->tick();  // woken early for something else: still asks for the timeout
  EXPECT_EQ(std::count(wakes_.begin(), wakes_.end(), now_ + 250ms), 2);
}

TEST_F(JobsClientFlowTest, FinalUpdateAsksForATickAtItsTimeout)
{
  run_j1();
  wakes_.clear();
  client_->update_succeeded("J1");
  EXPECT_TRUE(asked_for_tick_at(now_ + 250ms));
}

// A final update that cannot be sent is never answered: its timeout still
// releases the fetch.
TEST_F(JobsClientFlowTest, AFinalUpdateThatCannotBeSentStillAsksForATickAtItsTimeout)
{
  run_j1();
  wakes_.clear();
  ON_CALL(*mock_, publish(_, _, _)).WillByDefault(
    Invoke([](const std::string &, const std::string &, Qos) {
      throw aws_iot_bridge::transport::TransportError("cannot submit");
    }));
  EXPECT_THROW(client_->update_succeeded("J1"), aws_iot_bridge::transport::TransportError);
  EXPECT_TRUE(asked_for_tick_at(now_ + 250ms));
}

// The same for a claim: it is abandoned at its timeout and the job fetched again.
TEST_F(JobsClientFlowTest, AClaimThatCannotBeSentStillAsksForATickAtItsTimeout)
{
  start_client();
  client_->want_job();
  advance(100ms);
  wakes_.clear();
  ON_CALL(*mock_, publish(_, _, _)).WillByDefault(
    Invoke([](const std::string &, const std::string &, Qos) {
      throw aws_iot_bridge::transport::TransportError("cannot submit");
    }));
  mock_->deliver(kNextAccepted, execution("J1", 3));
  EXPECT_TRUE(asked_for_tick_at(now_ + 250ms));
}

TEST_F(JobsClientFlowTest, ReplyToTheFinalUpdateAsksForATickForTheHeldFetch)
{
  for (const char * outcome : {"accepted", "rejected"}) {
    jobs_.clear();
    run_j1();
    client_->update_succeeded("J1");
    client_->want_job();
    advance(20ms);
    wakes_.clear();
    reply_to_claim("J1", outcome);
    EXPECT_TRUE(asked_for_tick_at(now_)) << outcome;
  }
}

// A notification naming the finished job, still IN_PROGRESS in it, is not claimed.
TEST_F(JobsClientFlowTest, StaleNotificationOfTheFinishedJobIsNotClaimed)
{
  run_j1();
  client_->update_succeeded("J1");
  client_->want_job();
  const int updates = count(update_topic("J1"));
  mock_->deliver(kNotify, execution("J1", 3));
  EXPECT_EQ(count(update_topic("J1")), updates);
}

TEST_F(JobsClientFlowTest, ProgressUpdatesDoNotHoldTheFetch)
{
  run_j1();
  client_->update_in_progress("J1", {{"feedback", "{}"}});
  client_->want_job();
  const int gets = count(kNextGet);
  advance(100ms);
  EXPECT_GT(count(kNextGet), gets);
}

TEST_F(JobsClientFlowTest, DestructorRemovesSubscriptionsAndConnectCallback)
{
  start_client();
  client_->want_job();
  advance(100ms);
  client_.reset();
  EXPECT_EQ(mock_->total_subscriptions(), 0u);
  const int gets = count(kNextGet);
  mock_->fire_connect();  // must not touch the destroyed client
  EXPECT_EQ(count(kNextGet), gets);
}
