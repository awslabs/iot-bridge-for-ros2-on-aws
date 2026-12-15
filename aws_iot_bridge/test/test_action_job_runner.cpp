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

#include <chrono>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "aws_iot_bridge/common/action_job_runner.hpp"
#include "aws_iot_bridge/common/json_util.hpp"
#include "log_capture.hpp"
#include "rclcpp/logger.hpp"

using aws_iot_bridge::common::ActionJobRunner;
using aws_iot_bridge::common::parse_actions_allowlist;
using namespace std::chrono_literals;
using Outcome = ActionJobRunner::Outcome;
using Details = ActionJobRunner::StatusDetails;

namespace
{
const char * kFibJob = R"({"ros_action":"/fibonacci","goal":{"order":5}})";
const char * kUploadUrl =
  "https://bucket.s3.us-east-1.amazonaws.com/result.json?X-Amz-Signature=abc";
const char * kFibJobWithUpload =
  R"({"ros_action":"/fibonacci","goal":{"order":5},)"
  R"("result_s3_presigned_url":"https://bucket.s3.us-east-1.amazonaws.com/result.json?X-Amz-Signature=abc"})";
}  // namespace

// Records every effect, in order, as one line each.
class ActionJobRunnerTest : public ::testing::Test
{
protected:
  ActionJobRunnerTest()
  {
    fx_.prepare = [this](const ActionJobRunner::Mapping & m, const Json::Value & goal) {
        record("prepare " + m.ros_action + " " + m.ros_type + " " +
          aws_iot_bridge::common::dump_json(goal));
        return prepare_error_;
      };
    fx_.send_goal = [this]() {record("send_goal");};
    fx_.cancel_goal = [this]() {record("cancel_goal");};
    fx_.in_progress = [this](const std::string & id, const Details & d) {
        record("in_progress " + id + describe(d));
      };
    fx_.succeeded = [this](const std::string & id, const Details & d) {
        record("succeeded " + id + describe(d));
      };
    fx_.failed = [this](const std::string & id, const Details & d) {
        record("failed " + id + describe(d));
      };
    fx_.upload = [this](const std::string & id, const std::string & url,
      const std::string & body) {record("upload " + id + " " + url + " " + body);};
    fx_.done = [this]() {record("done");};
    rebuild(1000ms, 30000ms);
  }

  // A runner with these timings, over the same effects.
  void rebuild(std::chrono::milliseconds feedback_period, std::chrono::milliseconds cancel_timeout)
  {
    runner_ = std::make_unique<ActionJobRunner>(
      fx_, std::map<std::string, ActionJobRunner::Mapping>{
      {"/fibonacci", {"/fibonacci", "example_interfaces/action/Fibonacci"}}},
      rclcpp::get_logger("test"), feedback_period, cancel_timeout);
  }

  static std::string describe(const Details & details)
  {
    std::string out;
    for (const auto & [k, v] : details) {
      out += " " + k + "=" + v;
    }
    return out;
  }
  void record(const std::string & line) {effects_.push_back(line);}

  // The effects since the last call.
  std::vector<std::string> take()
  {
    std::vector<std::string> out;
    out.swap(effects_);
    return out;
  }

  // A job started, its server ready and the goal sent; effects cleared.
  void sent(const std::string & job = "J1", const char * document = kFibJob)
  {
    runner_->start(job, document, t0_);
    runner_->tick(t0_, true);
    take();
  }
  // ... and accepted.
  void running(const std::string & job = "J1", const char * document = kFibJob)
  {
    sent(job, document);
    runner_->goal_response(job, true);
    take();
  }

  std::unique_ptr<ActionJobRunner> runner_;
  ActionJobRunner::Effects fx_;
  std::vector<std::string> effects_;
  std::string prepare_error_;
  const ActionJobRunner::Clock::time_point t0_ = ActionJobRunner::Clock::time_point{} + 1h;
};

// ---- A job that runs to its end ----
TEST_F(ActionJobRunnerTest, JobRunsItsGoalAndReportsTheResult)
{
  runner_->start("J1", kFibJob, t0_);
  EXPECT_EQ(
    take(), (std::vector<std::string>{
    R"(prepare /fibonacci example_interfaces/action/Fibonacci {"order":5})"}));

  runner_->tick(t0_ + 100ms, true);
  EXPECT_EQ(take(), (std::vector<std::string>{"send_goal"}));
  runner_->tick(t0_ + 200ms, true);
  EXPECT_TRUE(take().empty()) << "the goal was sent twice";

  runner_->goal_response("J1", true);
  EXPECT_EQ(take(), (std::vector<std::string>{"in_progress J1 state=accepted"}));

  runner_->result("J1", {Outcome::Succeeded, R"({"sequence":[0,1,1,2,3,5]})", ""});
  EXPECT_EQ(
    take(), (std::vector<std::string>{
    R"(succeeded J1 result={"sequence":[0,1,1,2,3,5]})", "done"}));
}

TEST_F(ActionJobRunnerTest, GoalIsSentOnlyOnceTheServerIsReady)
{
  runner_->start("J1", kFibJob, t0_);
  take();
  runner_->tick(t0_ + 1s, false);
  runner_->tick(t0_ + 4s, false);
  EXPECT_TRUE(take().empty());
  runner_->tick(t0_ + 4900ms, true);
  EXPECT_EQ(take(), (std::vector<std::string>{"send_goal"}));
}

TEST_F(ActionJobRunnerTest, ServerThatNeverAppearsFailsTheJob)
{
  runner_->start("J1", kFibJob, t0_);
  take();
  runner_->tick(t0_ + 4999ms, false);
  EXPECT_TRUE(take().empty());
  runner_->tick(t0_ + 5s, false);
  EXPECT_EQ(
    take(), (std::vector<std::string>{"failed J1 error=action server unavailable", "done"}));
}

// The owner ticks the runner at next_deadline() (and on graph changes), so it
// must say when: the wait for the server, then the wait for a cancel.
TEST_F(ActionJobRunnerTest, NextDeadlineIsTheServerWaitThenTheCancelWait)
{
  EXPECT_FALSE(runner_->next_deadline());
  runner_->start("J1", kFibJob, t0_);
  EXPECT_EQ(runner_->next_deadline(), t0_ + ActionJobRunner::kServerTimeout);
  runner_->tick(t0_ + 1s, true);
  EXPECT_FALSE(runner_->next_deadline()) << "the goal is sent: nothing to time out";
  runner_->goal_response("J1", true);
  runner_->ended_in_cloud("J1", t0_ + 2s);
  EXPECT_EQ(runner_->next_deadline(), t0_ + 2s + std::chrono::seconds(30));
}

TEST_F(ActionJobRunnerTest, TicksWhileIdleOrRunningDoNothing)
{
  runner_->tick(t0_, true);
  running();
  runner_->tick(t0_ + 1h, true);
  EXPECT_TRUE(take().empty());
}

TEST_F(ActionJobRunnerTest, CanceledAndAbortedResultsFailTheJobWithTheirCode)
{
  running("J1");
  runner_->result("J1", {Outcome::Canceled, R"({"sequence":[]})", ""});
  EXPECT_EQ(
    take(), (std::vector<std::string>{
    R"(failed J1 code=CANCELED result={"sequence":[]})", "done"}));

  running("J2");
  runner_->result("J2", {Outcome::Aborted, R"({"sequence":[0]})", ""});
  EXPECT_EQ(
    take(),
    (std::vector<std::string>{R"(failed J2 code=ABORTED result={"sequence":[0]})", "done"}));
}

TEST_F(ActionJobRunnerTest, UnreadableResultIsReportedWithWhy)
{
  running();
  runner_->result("J1", {Outcome::Succeeded, "", "no type support"});
  EXPECT_EQ(
    take(), (std::vector<std::string>{"succeeded J1 result_error=no type support", "done"}));
}

// ---- The result to S3 ----
TEST_F(ActionJobRunnerTest, ResultIsUploadedWhenTheDocumentHasAnUploadUrl)
{
  running("J1", kFibJobWithUpload);
  const std::string result = R"({"sequence":[0,1,1,2,3,5]})";
  runner_->result("J1", {Outcome::Succeeded, result, ""});
  EXPECT_EQ(
    take(), (std::vector<std::string>{"upload J1 " + std::string(kUploadUrl) + " " + result}));

  runner_->upload_done("J1", true, "", result.size());
  EXPECT_EQ(
    take(), (std::vector<std::string>{
    R"(succeeded J1 result={"uploaded":true,"bytes":26})", "done"}));
}

TEST_F(ActionJobRunnerTest, ResultOfAnAbortedGoalIsUploadedToo)
{
  running("J1", kFibJobWithUpload);
  runner_->result("J1", {Outcome::Aborted, R"({"sequence":[0]})", ""});
  ASSERT_EQ(take().size(), 1u);
  runner_->upload_done("J1", true, "", 16);
  EXPECT_EQ(
    take(), (std::vector<std::string>{
    R"(failed J1 code=ABORTED result={"uploaded":true,"bytes":16})", "done"}));
}

TEST_F(ActionJobRunnerTest, FailedUploadFailsTheJob)
{
  running("J1", kFibJobWithUpload);
  runner_->result("J1", {Outcome::Succeeded, R"({"sequence":[0]})", ""});
  take();
  runner_->upload_done("J1", false, "S3 PUT returned HTTP 403", 0);
  EXPECT_EQ(
    take(), (std::vector<std::string>{
    "failed J1 code=UPLOAD_FAILED upload_error=S3 PUT returned HTTP 403", "done"}));
}

TEST_F(ActionJobRunnerTest, FailedUploadOfAnAbortedGoalKeepsItsCode)
{
  running("J1", kFibJobWithUpload);
  runner_->result("J1", {Outcome::Canceled, R"({"sequence":[0]})", ""});
  take();
  runner_->upload_done("J1", false, "timed out", 0);
  EXPECT_EQ(
    take(), (std::vector<std::string>{"failed J1 code=CANCELED upload_error=timed out", "done"}));
}

TEST_F(ActionJobRunnerTest, UnreadableResultIsNotUploaded)
{
  running("J1", kFibJobWithUpload);
  runner_->result("J1", {Outcome::Succeeded, "", "no type support"});
  EXPECT_EQ(
    take(), (std::vector<std::string>{"succeeded J1 result_error=no type support", "done"}));
}

TEST_F(ActionJobRunnerTest, UploadUrlThatIsNotAPresignedS3UrlFailsTheJobBeforeItsGoal)
{
  runner_->start(
    "J1",
    R"({"ros_action":"/fibonacci","goal":{},"result_s3_presigned_url":"https://example.com/x"})",
    t0_);
  const auto effects = take();
  ASSERT_EQ(effects.size(), 2u);
  EXPECT_EQ(effects[0].rfind("failed J1 error='result_s3_presigned_url': ", 0), 0u) << effects[0];
  EXPECT_EQ(effects[1], "done");

  runner_->start("J2", R"({"ros_action":"/fibonacci","result_s3_presigned_url":5})", t0_);
  EXPECT_EQ(
    take(), (std::vector<std::string>{
    "failed J2 error='result_s3_presigned_url': must be a string", "done"}));
}

TEST_F(ActionJobRunnerTest, JobEndedInTheCloudWhileItsResultUploadsReportsNothingMore)
{
  running("J1", kFibJobWithUpload);
  runner_->result("J1", {Outcome::Succeeded, R"({"sequence":[0]})", ""});
  take();
  runner_->ended_in_cloud("J1", t0_);
  EXPECT_EQ(take(), (std::vector<std::string>{"done"})) << "no cancel of a finished goal";
  runner_->upload_done("J1", true, "", 16);
  EXPECT_TRUE(take().empty());
}

TEST_F(ActionJobRunnerTest, UploadUrlDoesNotCarryOverToTheNextJob)
{
  running("J1", kFibJobWithUpload);
  runner_->result("J1", {Outcome::Succeeded, R"({"sequence":[0]})", ""});
  runner_->upload_done("J1", true, "", 16);
  take();
  running("J2");
  runner_->result("J2", {Outcome::Succeeded, R"({"sequence":[0]})", ""});
  EXPECT_EQ(
    take(), (std::vector<std::string>{R"(succeeded J2 result={"sequence":[0]})", "done"}));
}

// ---- Jobs that cannot run ----
TEST_F(ActionJobRunnerTest, JobDocumentThatIsNotJsonFailsTheJob)
{
  runner_->start("J1", "{not json", t0_);
  EXPECT_EQ(take(), (std::vector<std::string>{"failed J1 error=bad job document json", "done"}));
}

// A document that cannot name an action fails the job, and the runner is free
// for the next one.
TEST_F(ActionJobRunnerTest, JobDocumentThatNamesNoActionFailsTheJob)
{
  for (const char * document : {"[1]", "5", "{}", R"({"ros_action":{"name":"/fibonacci"}})",
      R"({"ros_action":7})", R"({"action":"/fibonacci"})"})
  {
    runner_->start("J1", document, t0_);
    EXPECT_EQ(
      take(), (std::vector<std::string>{
      "failed J1 error=bad job document: expected an object with a \"ros_action\" string",
      "done"})) << document;
  }
}

TEST_F(ActionJobRunnerTest, ActionNotAllowlistedFailsTheJob)
{
  runner_->start("J1", R"({"ros_action":"/dance","goal":{}})", t0_);
  EXPECT_EQ(
    take(),
    (std::vector<std::string>{"failed J1 error=ros_action not allowlisted: /dance", "done"}));
}

TEST_F(ActionJobRunnerTest, GoalThatCannotBePreparedFailsTheJob)
{
  prepare_error_ = "unknown field 'speed'";
  runner_->start("J1", kFibJob, t0_);
  const auto effects = take();
  ASSERT_EQ(effects.size(), 3u);
  EXPECT_EQ(effects[1], "failed J1 error=unknown field 'speed'");
  EXPECT_EQ(effects[2], "done");
  runner_->tick(t0_, true);
  EXPECT_TRUE(take().empty()) << "a goal was sent for a job that failed";
}

TEST_F(ActionJobRunnerTest, RejectedGoalFailsTheJob)
{
  sent();
  runner_->goal_response("J1", false);
  EXPECT_EQ(take(), (std::vector<std::string>{"failed J1 error=goal rejected", "done"}));
}

// ---- Feedback ----
TEST_F(ActionJobRunnerTest, FeedbackIsReportedWhenItChangesAtMostOncePerPeriod)
{
  running();
  runner_->feedback("J1", R"({"partial":[0]})", t0_);
  EXPECT_EQ(take(), (std::vector<std::string>{R"(in_progress J1 feedback={"partial":[0]})"}));

  runner_->feedback("J1", R"({"partial":[0,1]})", t0_ + 999ms);
  EXPECT_TRUE(take().empty()) << "reported within the period";

  runner_->feedback("J1", R"({"partial":[0]})", t0_ + 1s);
  EXPECT_TRUE(take().empty()) << "reported unchanged feedback";

  runner_->feedback("J1", R"({"partial":[0,1,1]})", t0_ + 1s);
  EXPECT_EQ(take(), (std::vector<std::string>{R"(in_progress J1 feedback={"partial":[0,1,1]})"}));
}

TEST_F(ActionJobRunnerTest, FeedbackPeriodCanBeChanged)
{
  rebuild(10ms, 30000ms);
  running();
  runner_->feedback("J1", "{\"a\":1}", t0_);
  runner_->feedback("J1", "{\"a\":2}", t0_ + 10ms);
  EXPECT_EQ(take().size(), 2u);
}

TEST_F(ActionJobRunnerTest, FeedbackStateDoesNotCarryOverToTheNextJob)
{
  running("J1");
  runner_->feedback("J1", "{\"a\":1}", t0_);
  runner_->result("J1", {Outcome::Succeeded, "{}", ""});
  running("J2");
  runner_->feedback("J2", "{\"a\":1}", t0_ + 1ms);
  EXPECT_EQ(take(), (std::vector<std::string>{"in_progress J2 feedback={\"a\":1}"}));
}

// ---- A job that ends in the cloud ----
TEST_F(ActionJobRunnerTest, JobEndedBeforeItsGoalIsSentIsDropped)
{
  runner_->start("J1", kFibJob, t0_);
  take();
  runner_->ended_in_cloud("J1", t0_);
  EXPECT_EQ(take(), (std::vector<std::string>{"done"}));
  runner_->tick(t0_, true);
  EXPECT_TRUE(take().empty()) << "the goal was sent after the job ended";
}

TEST_F(ActionJobRunnerTest, RunningGoalIsCancelledAndNothingMoreIsReported)
{
  running();
  runner_->ended_in_cloud("J1", t0_);
  EXPECT_EQ(take(), (std::vector<std::string>{"cancel_goal"}));

  runner_->feedback("J1", "{\"a\":1}", t0_ + 1s);
  runner_->ended_in_cloud("J1", t0_ + 2s);
  EXPECT_TRUE(take().empty());

  runner_->result("J1", {Outcome::Canceled, "{}", ""});
  EXPECT_EQ(take(), (std::vector<std::string>{"done"}));
}

// The goal is cancelled as soon as it is accepted, and never reported.
TEST_F(ActionJobRunnerTest, GoalAwaitingAcceptanceIsCancelledOnceAccepted)
{
  sent();
  runner_->ended_in_cloud("J1", t0_);
  EXPECT_TRUE(take().empty()) << "cancelled before there was a goal to cancel";

  runner_->goal_response("J1", true);
  EXPECT_EQ(take(), (std::vector<std::string>{"cancel_goal"}));
  runner_->result("J1", {Outcome::Canceled, "{}", ""});
  EXPECT_EQ(take(), (std::vector<std::string>{"done"}));
}

TEST_F(ActionJobRunnerTest, GoalRejectedAfterItsJobEndedIsNotReported)
{
  sent();
  runner_->ended_in_cloud("J1", t0_);
  runner_->goal_response("J1", false);
  EXPECT_EQ(take(), (std::vector<std::string>{"done"}));
}

TEST_F(ActionJobRunnerTest, GoalThatIgnoresTheCancelIsGivenUpOn)
{
  running();
  runner_->ended_in_cloud("J1", t0_);
  take();
  runner_->tick(t0_ + 29999ms, false);
  EXPECT_TRUE(take().empty());
  runner_->tick(t0_ + 30s, false);
  EXPECT_EQ(take(), (std::vector<std::string>{"done"}));

  runner_->result("J1", {Outcome::Succeeded, "{}", ""});
  EXPECT_TRUE(take().empty()) << "the given-up job's late result was reported";
}

TEST_F(ActionJobRunnerTest, CancelTimeoutCanBeChanged)
{
  rebuild(1000ms, 400ms);
  running();
  runner_->ended_in_cloud("J1", t0_);
  take();
  runner_->tick(t0_ + 400ms, false);
  EXPECT_EQ(take(), (std::vector<std::string>{"done"}));
}

// Whichever way a job ends, the runner is free to start the next one.
TEST_F(ActionJobRunnerTest, WhicheverWayAJobEndsTheRunnerIsFreeForTheNext)
{
  const std::vector<std::pair<std::string, std::function<void()>>> endings = {
    {"result", [this]() {
        running();
        runner_->result("J1", {Outcome::Succeeded, "{}", ""});
      }},
    {"aborted", [this]() {
        running();
        runner_->result("J1", {Outcome::Aborted, "{}", ""});
      }},
    {"bad document", [this]() {runner_->start("J1", "{not json", t0_);}},
    {"not allowlisted", [this]() {
        runner_->start("J1", R"({"ros_action":{"name":"/dance"}})", t0_);
      }},
    {"prepare error", [this]() {
        prepare_error_ = "bad";
        runner_->start("J1", kFibJob, t0_);
      }},
    {"goal rejected", [this]() {
        sent();
        runner_->goal_response("J1", false);
      }},
    {"server never appears", [this]() {
        runner_->start("J1", kFibJob, t0_);
        runner_->tick(t0_ + 5s, false);
      }},
    {"ended in the cloud", [this]() {
        running();
        runner_->ended_in_cloud("J1", t0_);
        runner_->tick(t0_ + 30s, false);
      }},
  };
  for (const auto & [name, end] : endings) {
    rebuild(1000ms, 30000ms);
    prepare_error_.clear();
    take();
    end();
    take();
    runner_->start("J2", kFibJob, t0_ + 1min);
    const auto effects = take();
    ASSERT_FALSE(effects.empty()) << name;
    EXPECT_EQ(effects.front().rfind("prepare ", 0), 0u) << name;
  }
}

// ---- Events that are not about the current job ----
TEST_F(ActionJobRunnerTest, EventsForAnotherJobAreIgnored)
{
  running("J2");
  runner_->goal_response("J1", true);
  runner_->feedback("J1", "{}", t0_);
  runner_->result("J1", {Outcome::Succeeded, "{}", ""});
  runner_->ended_in_cloud("J1", t0_);
  EXPECT_TRUE(take().empty());

  runner_->result("J2", {Outcome::Succeeded, "{}", ""});
  EXPECT_EQ(take(), (std::vector<std::string>{"succeeded J2 result={}", "done"}));
}

TEST_F(ActionJobRunnerTest, EventsWhileIdleAreIgnored)
{
  runner_->goal_response("J1", true);
  runner_->feedback("J1", "{}", t0_);
  runner_->result("J1", {Outcome::Succeeded, "{}", ""});
  runner_->ended_in_cloud("J1", t0_);
  EXPECT_TRUE(take().empty());
}

// ---- The allowlist ----
TEST(ParseActionsAllowlistTest, CompleteEntriesAreKeyedByRosAction)
{
  Json::Value entries;
  std::string err;
  ASSERT_TRUE(
    aws_iot_bridge::common::parse_json(
      R"([
        {"ros_action":"/navigate_to_pose","ros_type":"nav2_msgs/action/NavigateToPose"},
        {"ros_action":"/fibonacci","ros_type":"example_interfaces/action/Fibonacci"},
        {"ros_action":"/x"},
        {"ros_type":"t/action/T"}
      ])",
      entries, err)) << err;
  std::vector<std::string> warnings;

  const auto allowlist = parse_actions_allowlist(entries, warnings);

  ASSERT_EQ(allowlist.size(), 2u);
  EXPECT_EQ(allowlist.at("/navigate_to_pose").ros_action, "/navigate_to_pose");
  EXPECT_EQ(allowlist.at("/navigate_to_pose").ros_type, "nav2_msgs/action/NavigateToPose");
  EXPECT_EQ(allowlist.at("/fibonacci").ros_type, "example_interfaces/action/Fibonacci");
  const std::string missing =
    "skipping an allowlist entry without \"ros_action\" and \"ros_type\" strings";
  EXPECT_EQ(warnings, (std::vector<std::string>{missing, missing}));
}

TEST(ParseActionsAllowlistTest, RelativeActionNameIsRefused)
{
  Json::Value entries;
  std::string err;
  ASSERT_TRUE(
    aws_iot_bridge::common::parse_json(
      R"([{"ros_action":"fibonacci","ros_type":"a/action/B"},
          {"ros_action":"/fibonacci","ros_type":"a/action/B"}])",
      entries, err));
  std::vector<std::string> warnings;

  const auto allowlist = parse_actions_allowlist(entries, warnings);

  EXPECT_EQ(allowlist.count("fibonacci"), 0u);
  EXPECT_EQ(allowlist.count("/fibonacci"), 1u);
  ASSERT_EQ(warnings.size(), 1u);
  EXPECT_EQ(
    warnings[0], "ros_action fibonacci: skipped; a relative name resolves inside the bridge's "
    "namespace; use an absolute name");
}

// One malformed entry does not stop the rest of the allowlist from applying.
TEST(ParseActionsAllowlistTest, EntriesWithFieldsThatAreNotStringsAreSkipped)
{
  Json::Value entries;
  std::string err;
  ASSERT_TRUE(
    aws_iot_bridge::common::parse_json(
      R"([
        {"ros_action":{"name":"/x"},"ros_type":"a/action/B"},
        {"ros_action":["/x"],"ros_type":"a/action/B"},
        {"ros_action":"/x","ros_type":5},
        "not an object",
        {"ros_action":"/fibonacci","ros_type":"a/action/B"}
      ])",
      entries, err)) << err;
  std::vector<std::string> warnings;

  const auto allowlist = parse_actions_allowlist(entries, warnings);

  ASSERT_EQ(allowlist.size(), 1u);
  EXPECT_EQ(allowlist.count("/fibonacci"), 1u);
  EXPECT_EQ(warnings.size(), 4u);
}

TEST(ParseActionsAllowlistTest, EntriesWithUnexpectedKeysOrRepeatedActionsAreSkipped)
{
  Json::Value entries;
  std::string err;
  ASSERT_TRUE(
    aws_iot_bridge::common::parse_json(
      R"([
        {"ros_action":"/fibonacci","ros_type":"a/action/B"},
        {"ros_action":"/x","ros_type":"a/action/B","timeout":5},
        {"job_action":"fib","ros_action":"/y","ros_type":"a/action/B"},
        {"ros_action":"/fibonacci","ros_type":"c/action/D"}
      ])",
      entries, err)) << err;
  std::vector<std::string> warnings;

  const auto allowlist = parse_actions_allowlist(entries, warnings);

  ASSERT_EQ(allowlist.size(), 1u);
  EXPECT_EQ(allowlist.at("/fibonacci").ros_type, "a/action/B");
  EXPECT_EQ(
    warnings, (std::vector<std::string>{
    "ros_action /x: skipped; unexpected key \"timeout\"",
    "ros_action /y: skipped; unexpected key \"job_action\"",
    "ros_action /fibonacci: skipped; listed twice, the earlier entry applies"}));
}

TEST(ParseActionsAllowlistTest, ANonArrayAllowlistIsEmpty)
{
  std::vector<std::string> warnings;
  EXPECT_TRUE(parse_actions_allowlist(Json::Value(Json::objectValue), warnings).empty());
  EXPECT_TRUE(parse_actions_allowlist(Json::Value("not a list"), warnings).empty());
  EXPECT_TRUE(warnings.empty());
}

// What a job does is logged: started, its end, a failure with its reason; a
// cancel from the cloud (a normal operation) at INFO, not as a warning.
TEST_F(ActionJobRunnerTest, JobsAreLogged)
{
  log_capture::LogCapture log;
  runner_->start("J1", kFibJob, t0_);
  runner_->tick(t0_ + 100ms, true);
  runner_->goal_response("J1", true);
  runner_->result("J1", {Outcome::Succeeded, "{}", ""});
  EXPECT_EQ(log.count("INFO", "job J1: running /fibonacci"), 1u);
  EXPECT_EQ(log.count("INFO", "job J1 (/fibonacci) SUCCEEDED"), 1u);

  runner_->start("J2", R"({"ros_action":"/nope"})", t0_);
  EXPECT_EQ(log.count("WARN", "job J2 FAILED: ros_action not allowlisted: /nope"), 1u);

  runner_->start("J3", kFibJob, t0_);
  runner_->tick(t0_ + 100ms, true);
  runner_->goal_response("J3", true);
  runner_->result("J3", {Outcome::Aborted, "{}", ""});
  EXPECT_EQ(log.count("WARN", "job J3 (/fibonacci) FAILED: the action was aborted"), 1u);

  runner_->start("J4", kFibJob, t0_);
  runner_->tick(t0_ + 100ms, true);
  runner_->goal_response("J4", true);
  runner_->ended_in_cloud("J4", t0_ + 1s);
  EXPECT_EQ(log.count("INFO", "job J4 ended in the cloud"), 1u);
  EXPECT_EQ(log.count("WARN", "J4"), 0u);
}
