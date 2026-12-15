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
#include <initializer_list>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "aws_iot_bridge/common/diagnostics_reporter_runner.hpp"
#include "aws_iot_bridge/common/json_util.hpp"
#include "diagnostic_msgs/msg/diagnostic_array.hpp"
#include "diagnostic_msgs/msg/diagnostic_status.hpp"
#include "diagnostic_msgs/msg/key_value.hpp"
#include "json/json.h"
#include "rclcpp/logger.hpp"

using aws_iot_bridge::common::DiagnosticsReporterRunner;
using diagnostic_msgs::msg::DiagnosticArray;
using diagnostic_msgs::msg::DiagnosticStatus;
using diagnostic_msgs::msg::KeyValue;
using namespace std::chrono_literals;

namespace
{
DiagnosticStatus status(
  const std::string & name, uint8_t level, const std::string & message = "",
  std::initializer_list<std::pair<std::string, std::string>> values = {})
{
  DiagnosticStatus s;
  s.name = name;
  s.level = level;
  s.message = message;
  s.hardware_id = "robot-1";
  for (const auto & [key, value] : values) {
    KeyValue kv;
    kv.key = key;
    kv.value = value;
    s.values.push_back(kv);
  }
  return s;
}

DiagnosticArray array(std::initializer_list<DiagnosticStatus> statuses)
{
  DiagnosticArray a;
  a.status.assign(statuses.begin(), statuses.end());
  return a;
}

Json::Value parse(const std::string & text)
{
  Json::Value doc;
  std::string error;
  EXPECT_TRUE(aws_iot_bridge::common::parse_json(text, doc, error)) << error << ": " << text;
  return doc;
}
}  // namespace

class DiagnosticsReporterRunnerTest : public ::testing::Test
{
protected:
  DiagnosticsReporterRunnerTest()
  {
    DiagnosticsReporterRunner::Effects effects;
    effects.report = [this](const std::string & json, const std::string & client_token) {
        if (ok_before_failing_ > 0) {
          --ok_before_failing_;
        } else if (failures_ > 0) {
          --failures_;
          throw std::runtime_error("cannot submit");
        }
        reports_.push_back(json);
        if (!client_token.empty()) {
          tokens_.push_back(client_token);
        }
      };
    runner_ = std::make_unique<DiagnosticsReporterRunner>(effects, rclcpp::get_logger("test"));
  }

  void ingest(const DiagnosticArray & msg, std::chrono::milliseconds at = 0ms)
  {
    runner_->ingest(msg, t0_ + at);
  }
  // As the node does: when AWS accepts the delete of the components, the
  // runner is ticked again. With auto_accept_, AWS accepts each update at once.
  void tick(std::chrono::milliseconds at)
  {
    const size_t before = tokens_.size();
    runner_->tick(t0_ + at);
    if (auto_accept_ && tokens_.size() > before) {
      runner_->accepted(tokens_.back());
      runner_->tick(t0_ + at);
    }
  }

  // The reports since the last call (the reset of the components not included).
  std::vector<Json::Value> take()
  {
    std::vector<Json::Value> out;
    for (const auto & json : reports_) {
      if (json != R"({"components":null})") {
        out.push_back(parse(json));
      }
    }
    reports_.clear();
    return out;
  }

  // Reported at 10 s, as the first report is, so the next changes are not the
  // first.
  void report_first(const DiagnosticArray & msg)
  {
    ingest(msg);
    tick(10s);
    take();
  }

  // When the runner next wants to be ticked, as an offset from the start.
  std::optional<std::chrono::milliseconds> deadline()
  {
    const auto due = runner_->next_deadline();
    if (!due) {
      return std::nullopt;
    }
    return std::chrono::duration_cast<std::chrono::milliseconds>(*due - t0_);
  }

  std::unique_ptr<DiagnosticsReporterRunner> runner_;
  std::vector<std::string> reports_;
  std::vector<std::string> tokens_;  // client tokens of the updates sent
  bool auto_accept_ = true;
  int ok_before_failing_ = 0;  // this many reports succeed first
  int failures_ = 0;           // then this many throw
  const DiagnosticsReporterRunner::Clock::time_point t0_ =
    DiagnosticsReporterRunner::Clock::time_point{} + 1h;
};

// ---- The first report ----
// It waits one level interval, so that the components of the first messages
// (each publishing node sends only its own) are in it.
TEST_F(DiagnosticsReporterRunnerTest, TheFirstReportWaitsForTheFirstMessagesToComeIn)
{
  ingest(array({status("motor", DiagnosticStatus::OK)}));
  ingest(array({status("lidar", DiagnosticStatus::ERROR)}), 6s);
  tick(9999ms);
  EXPECT_TRUE(reports_.empty());
  tick(10s);
  const auto reports = take();
  ASSERT_EQ(reports.size(), 1u);
  EXPECT_EQ(reports[0]["summary"]["OK"].asInt(), 1);
  EXPECT_EQ(reports[0]["overall"].asString(), "ERROR");
  tick(1h);
  EXPECT_TRUE(reports_.empty()) << "reported again with nothing changed";
}

TEST_F(DiagnosticsReporterRunnerTest, NothingIsReportedWithoutAChange)
{
  tick(1h);
  EXPECT_TRUE(reports_.empty());
  EXPECT_FALSE(deadline());
}

// ---- Level changes: at once, then at most every level interval ----
TEST_F(DiagnosticsReporterRunnerTest, ALevelChangeAfterAQuietTimeIsReportedAtOnce)
{
  report_first(array({status("motor", DiagnosticStatus::OK),
      status("lidar", DiagnosticStatus::OK)}));
  ingest(array({status("motor", DiagnosticStatus::WARN)}), 100s);
  EXPECT_LE(deadline(), 100s) << "the report is already due";
  tick(100s);
  auto reports = take();
  ASSERT_EQ(reports.size(), 1u);
  EXPECT_EQ(reports[0]["components"]["motor"]["level"].asString(), "WARN");

  // A component going silent is marked STALE by the aggregator.
  ingest(array({status("lidar", DiagnosticStatus::STALE)}), 200s);
  tick(200s);
  reports = take();
  ASSERT_EQ(reports.size(), 1u);
  EXPECT_EQ(reports[0]["components"]["lidar"]["level"].asString(), "STALE");
}

TEST_F(DiagnosticsReporterRunnerTest, ANewComponentIsALevelChange)
{
  report_first(array({status("a", DiagnosticStatus::OK)}));
  ingest(array({status("b", DiagnosticStatus::OK)}), 100s);
  tick(100s);
  EXPECT_EQ(take().size(), 1u);
}

// The state at the end of the interval is what is reported.
TEST_F(DiagnosticsReporterRunnerTest, LevelChangesAreReportedAtMostEveryLevelInterval)
{
  report_first(array({status("a", DiagnosticStatus::OK), status("b", DiagnosticStatus::OK)}));
  ingest(array({status("a", DiagnosticStatus::WARN)}), 12s);
  EXPECT_EQ(deadline(), 20s);
  ingest(array({status("a", DiagnosticStatus::ERROR), status("b", DiagnosticStatus::WARN)}), 15s);
  tick(19999ms);
  EXPECT_TRUE(reports_.empty());
  tick(20s);
  const auto reports = take();
  ASSERT_EQ(reports.size(), 1u);
  EXPECT_EQ(reports[0]["components"]["a"]["level"].asString(), "ERROR");
  EXPECT_EQ(reports[0]["components"]["b"]["level"].asString(), "WARN");

  // The interval starts again from that report.
  ingest(array({status("b", DiagnosticStatus::OK)}), 21s);
  EXPECT_EQ(deadline(), 30s);
  tick(29999ms);
  EXPECT_TRUE(reports_.empty());
  tick(30s);
  EXPECT_EQ(take().size(), 1u);
}

// Messages and hardware IDs are states ("active" -> "inactive"), like levels.
TEST_F(DiagnosticsReporterRunnerTest, MessageChangesAreReportedAtMostEveryLevelInterval)
{
  report_first(array({status("nav", DiagnosticStatus::OK, "active")}));
  ingest(array({status("nav", DiagnosticStatus::OK, "inactive")}), 15s);
  EXPECT_EQ(deadline(), 20s);  // 10 s after the report at 10 s
  tick(19999ms);
  EXPECT_TRUE(reports_.empty());
  tick(20s);
  const auto reports = take();
  ASSERT_EQ(reports.size(), 1u);
  EXPECT_EQ(reports[0]["components"]["nav"]["message"].asString(), "inactive");
}

TEST_F(DiagnosticsReporterRunnerTest, HardwareIdChangesAreReportedAtMostEveryLevelInterval)
{
  report_first(array({status("motor", DiagnosticStatus::OK)}));
  auto changed = status("motor", DiagnosticStatus::OK);
  changed.hardware_id = "robot-2";
  ingest(array({changed}), 15s);
  EXPECT_EQ(deadline(), 20s);
}

// ---- Value changes: at most every detail interval ----
// Values are measurements, which may change at every message.
TEST_F(DiagnosticsReporterRunnerTest, ValueChangesAreReportedAtMostEveryDetailInterval)
{
  report_first(array({status("motor", DiagnosticStatus::OK, "running", {{"rpm", "100"}})}));
  ingest(array({status("motor", DiagnosticStatus::OK, "running", {{"rpm", "120"}})}), 20s);
  EXPECT_EQ(deadline(), 310s);  // 300 s after the report at 10 s
  tick(309999ms);
  EXPECT_TRUE(reports_.empty());
  tick(310s);
  const auto reports = take();
  ASSERT_EQ(reports.size(), 1u);
  EXPECT_EQ(reports[0]["components"]["motor"]["values"]["rpm"].asString(), "120");
}

// A level change shortens the wait of a change that was waiting for longer.
TEST_F(DiagnosticsReporterRunnerTest, ALevelChangeShortensTheWaitForADetailChange)
{
  report_first(
    array({status("a", DiagnosticStatus::OK, "", {{"k", "1"}}),
      status("b", DiagnosticStatus::OK)}));
  ingest(array({status("a", DiagnosticStatus::OK, "", {{"k", "2"}})}), 15s);
  EXPECT_EQ(deadline(), 310s);
  ingest(array({status("b", DiagnosticStatus::WARN)}), 50s);
  EXPECT_EQ(deadline(), 20s) << "10 s after the last report, which is past";
  tick(50s);
  const auto reports = take();
  ASSERT_EQ(reports.size(), 1u);
  EXPECT_EQ(reports[0]["components"]["a"]["values"]["k"].asString(), "2") << "rides along";
  EXPECT_EQ(reports[0]["components"]["b"]["level"].asString(), "WARN");
}

// What is reported is what changed since the last report, not what happened.
TEST_F(DiagnosticsReporterRunnerTest, AChangeThatIsUndoneIsNotReported)
{
  report_first(array({status("a", DiagnosticStatus::OK, "x", {{"k", "1"}})}));
  ingest(array({status("a", DiagnosticStatus::OK, "y", {{"k", "2"}})}), 20s);
  EXPECT_TRUE(deadline());
  ingest(array({status("a", DiagnosticStatus::OK, "x", {{"k", "1"}})}), 30s);
  tick(1h);
  EXPECT_TRUE(reports_.empty());
  EXPECT_FALSE(deadline());

  ingest(array({status("a", DiagnosticStatus::WARN)}), 2h);
  ingest(array({status("a", DiagnosticStatus::OK, "x", {{"k", "1"}})}), 2h + 1s);
  tick(3h);
  EXPECT_TRUE(reports_.empty()) << "a level that came and went";
}

// ---- The report ----
TEST_F(DiagnosticsReporterRunnerTest, ReportHasTheRollupTheSummaryAndTheComponents)
{
  ingest(
    array({
    status("nav", DiagnosticStatus::OK, "active"),
    status("battery", DiagnosticStatus::WARN, "below 30%", {{"percentage", "28"}}),
    status("imu", DiagnosticStatus::OK),
    }));
  tick(10s);
  const auto reports = take();
  ASSERT_EQ(reports.size(), 1u);
  const Json::Value & r = reports[0];
  EXPECT_EQ(r["overall"].asString(), "WARN");
  EXPECT_EQ(r["summary"]["OK"].asInt(), 2);
  EXPECT_EQ(r["summary"]["WARN"].asInt(), 1);
  EXPECT_EQ(r["summary"]["ERROR"].asInt(), 0);
  EXPECT_EQ(r["summary"]["STALE"].asInt(), 0);
  EXPECT_EQ(r["components"]["nav"]["message"].asString(), "active");
  EXPECT_EQ(r["components"]["nav"]["hardware_id"].asString(), "robot-1");
  EXPECT_EQ(r["components"]["battery"]["level"].asString(), "WARN");
}

TEST_F(DiagnosticsReporterRunnerTest, OverallIsTheWorstLevel)
{
  const std::vector<std::pair<std::vector<uint8_t>, std::string>> cases = {
    {{DiagnosticStatus::OK, DiagnosticStatus::OK}, "OK"},
    {{DiagnosticStatus::OK, DiagnosticStatus::STALE}, "STALE"},
    {{DiagnosticStatus::STALE, DiagnosticStatus::WARN}, "WARN"},
    {{DiagnosticStatus::WARN, DiagnosticStatus::ERROR, DiagnosticStatus::STALE}, "ERROR"},
  };
  for (const auto & [levels, overall] : cases) {
    std::string token;
    DiagnosticsReporterRunner runner(
      {[this, &token](const std::string & json, const std::string & client_token) {
          reports_.push_back(json);
          token = client_token;
        }}, rclcpp::get_logger("test"));
    DiagnosticArray msg;
    for (size_t i = 0; i < levels.size(); ++i) {
      msg.status.push_back(status("c" + std::to_string(i), levels[i]));
    }
    runner.ingest(msg, t0_);
    runner.tick(t0_ + 10s);  // the delete at the start
    runner.accepted(token);
    runner.tick(t0_ + 10s);
    const auto report = parse(reports_.back());
    EXPECT_EQ(report["overall"].asString(), overall);
    reports_.clear();
  }
}

TEST_F(DiagnosticsReporterRunnerTest, ValuesAreReportedForEveryComponent)
{
  ingest(
    array({
    status("nav", DiagnosticStatus::OK, "", {{"x", "1"}}),
    status("motor", DiagnosticStatus::ERROR, "overheat", {{"temp", "95"}}),
    status("lidar", DiagnosticStatus::STALE),
    }));
  tick(10s);
  const auto r = take().at(0);
  EXPECT_EQ(r["components"]["nav"]["values"]["x"].asString(), "1");
  EXPECT_EQ(r["components"]["motor"]["values"]["temp"].asString(), "95");
  EXPECT_FALSE(r["components"]["lidar"].isMember("values"));
  EXPECT_EQ(r["components"]["lidar"]["level"].asString(), "STALE");
}

// ---- The delete at the start is accepted before the first report ----
// AWS may apply two updates in either order: a report sent with the delete in
// flight could be applied first, and then lose its components.
TEST_F(DiagnosticsReporterRunnerTest, TheFirstReportWaitsUntilTheDeleteIsAccepted)
{
  auto_accept_ = false;
  ingest(array({status("a", DiagnosticStatus::WARN)}));
  tick(10s);
  ASSERT_EQ(reports_.size(), 1u);
  EXPECT_EQ(reports_[0], R"({"components":null})");
  ASSERT_EQ(tokens_.size(), 1u);

  tick(10500ms);
  EXPECT_EQ(reports_.size(), 1u) << "nothing before the acceptance";
  runner_->accepted("another-update");
  tick(10600ms);
  EXPECT_EQ(reports_.size(), 1u) << "another update's acceptance";

  runner_->accepted(tokens_[0]);
  tick(10700ms);
  ASSERT_EQ(reports_.size(), 2u);
  EXPECT_EQ(parse(reports_[1])["components"]["a"]["level"].asString(), "WARN");
}

TEST_F(DiagnosticsReporterRunnerTest, ADeleteThatIsNotAcceptedIsSentAgain)
{
  auto_accept_ = false;
  ingest(array({status("a", DiagnosticStatus::WARN)}));
  tick(10s);
  EXPECT_EQ(deadline(), 11s) << "the retry delay";
  tick(11s);
  ASSERT_EQ(tokens_.size(), 2u);
  EXPECT_NE(tokens_[0], tokens_[1]);
  EXPECT_EQ(reports_[1], R"({"components":null})");

  runner_->accepted(tokens_[0]);  // the first one, late
  tick(11100ms);
  EXPECT_EQ(reports_.size(), 2u) << "only the delete sent last counts";
  runner_->accepted(tokens_[1]);
  tick(11200ms);
  EXPECT_EQ(reports_.size(), 3u);
}

TEST_F(DiagnosticsReporterRunnerTest, LaterReportsDoNotWaitForAnAcceptance)
{
  report_first(array({status("a", DiagnosticStatus::OK)}));
  auto_accept_ = false;
  ingest(array({status("a", DiagnosticStatus::WARN)}), 20s);
  tick(20s);
  ASSERT_EQ(reports_.size(), 1u);
  EXPECT_EQ(parse(reports_[0])["components"]["a"]["level"].asString(), "WARN");
}

// ---- The shadow keeps what a report leaves out, so it is deleted ----
TEST_F(DiagnosticsReporterRunnerTest, TheFirstReportDeletesTheComponentsOfAnEarlierRun)
{
  ingest(array({status("a", DiagnosticStatus::OK)}));
  tick(10s);
  ASSERT_EQ(reports_.size(), 2u);
  EXPECT_EQ(reports_[0], R"({"components":null})");
  EXPECT_TRUE(parse(reports_[1]).isMember("components"));

  reports_.clear();
  ingest(array({status("a", DiagnosticStatus::WARN)}), 20s);
  tick(30s);
  ASSERT_EQ(reports_.size(), 1u);  // only the first report starts clean
}

TEST_F(DiagnosticsReporterRunnerTest, ValuesNoLongerTrueAreReportedAsNull)
{
  report_first(
    array({status("battery", DiagnosticStatus::WARN, "low",
      {{"percentage", "28"}, {"volts", "11"}})}));

  // Fewer values: the gone one is deleted, the other is reported.
  ingest(
    array({status("battery", DiagnosticStatus::ERROR, "empty", {{"percentage", "3"}})}), 20s);
  tick(30s);
  auto r = take().at(0);
  EXPECT_EQ(r["components"]["battery"]["values"]["percentage"].asString(), "3");
  EXPECT_TRUE(r["components"]["battery"]["values"].isMember("volts"));
  EXPECT_TRUE(r["components"]["battery"]["values"]["volts"].isNull());

  // Back to OK with no values: all of them are deleted.
  ingest(array({status("battery", DiagnosticStatus::OK, "charged")}), 40s);
  tick(50s);
  r = take().at(0);
  ASSERT_TRUE(r["components"]["battery"].isMember("values"));
  EXPECT_TRUE(r["components"]["battery"]["values"].isNull());

  // Nothing left to delete: values are not mentioned again.
  ingest(array({status("battery", DiagnosticStatus::WARN, "low again")}), 60s);
  tick(70s);
  r = take().at(0);
  EXPECT_FALSE(r["components"]["battery"].isMember("values"));
}

// A value that goes away while the level stays the same is a detail change.
TEST_F(DiagnosticsReporterRunnerTest, AValueThatGoesAwayAtTheSameLevelIsDeletedInTime)
{
  report_first(array({status("a", DiagnosticStatus::OK, "", {{"k", "1"}, {"j", "2"}})}));
  ingest(array({status("a", DiagnosticStatus::OK, "", {{"k", "1"}})}), 20s);
  EXPECT_EQ(deadline(), 310s);
  tick(310s);
  const auto r = take().at(0);
  EXPECT_EQ(r["components"]["a"]["values"]["k"].asString(), "1");
  EXPECT_TRUE(r["components"]["a"]["values"]["j"].isNull());
}

// ---- A report that cannot be submitted is kept ----
TEST_F(DiagnosticsReporterRunnerTest, ReportThatCannotBeSubmittedIsRetriedAfterTheDelay)
{
  failures_ = 1;  // the delete at the start
  ingest(array({status("a", DiagnosticStatus::WARN, "", {{"k", "v"}})}));
  EXPECT_NO_THROW(tick(10s));
  EXPECT_TRUE(reports_.empty());
  tick(10500ms);
  EXPECT_TRUE(reports_.empty()) << "retried before the retry delay";
  tick(11s);
  ASSERT_EQ(reports_.size(), 2u);
  EXPECT_EQ(reports_[0], R"({"components":null})");
  EXPECT_EQ(parse(reports_[1])["components"]["a"]["values"]["k"].asString(), "v");
  reports_.clear();
  tick(12s);
  EXPECT_TRUE(reports_.empty()) << "reported again after it succeeded";
}

// The owner ticks the runner only at next_deadline(), so it must say when.
TEST_F(DiagnosticsReporterRunnerTest, NextDeadlineIsTheEndOfTheWaitThenTheRetry)
{
  EXPECT_FALSE(deadline());
  failures_ = 1;
  ingest(array({status("a", DiagnosticStatus::WARN)}), 2s);
  ingest(array({status("a", DiagnosticStatus::ERROR)}), 5s);  // the wait does not restart
  EXPECT_EQ(deadline(), 12s);
  tick(12s);  // fails
  EXPECT_EQ(deadline(), 13s);
  tick(13s);
  EXPECT_FALSE(reports_.empty());
  EXPECT_FALSE(deadline());
}

// A failed report does not count as a report: the interval runs from the last
// one that went through.
TEST_F(DiagnosticsReporterRunnerTest, AFailedReportDoesNotRestartTheInterval)
{
  report_first(array({status("a", DiagnosticStatus::OK)}));  // at 10 s
  ingest(array({status("a", DiagnosticStatus::WARN)}), 12s);
  failures_ = 1;
  tick(20s);  // fails
  EXPECT_EQ(deadline(), 21s);
  tick(21s);
  EXPECT_EQ(take().size(), 1u);
  ingest(array({status("a", DiagnosticStatus::ERROR)}), 22s);
  EXPECT_EQ(deadline(), 31s) << "10 s after the report at 21 s";
}

// What was reported is what the next report is measured against, not what was
// attempted.
TEST_F(DiagnosticsReporterRunnerTest, FailedReportDoesNotChangeWhatIsDeleted)
{
  report_first(array({status("a", DiagnosticStatus::WARN, "", {{"k", "v"}})}));
  failures_ = 2;  // attempts 1 and 2 fail
  ingest(array({status("a", DiagnosticStatus::OK)}), 20s);
  tick(30s);
  tick(31s);
  EXPECT_TRUE(reports_.empty());
  failures_ = 0;
  tick(32s);
  const auto r = take().at(0);
  EXPECT_TRUE(r["components"]["a"]["values"].isNull());
}

// The delete went through but the report did not: only the report is retried.
TEST_F(DiagnosticsReporterRunnerTest, RetryAfterTheDeleteSucceededDoesNotDeleteAgain)
{
  ok_before_failing_ = 1;
  failures_ = 1;
  ingest(array({status("a", DiagnosticStatus::OK)}));
  tick(10s);
  ASSERT_EQ(reports_.size(), 1u);
  EXPECT_EQ(reports_[0], R"({"components":null})");
  tick(11s);
  ASSERT_EQ(reports_.size(), 2u);
  EXPECT_TRUE(parse(reports_[1]).isMember("overall"));
}

// ---- Statuses that cannot be understood ----
TEST_F(DiagnosticsReporterRunnerTest, StatusWithAnUnknownLevelIsIgnored)
{
  ingest(array({status("odd", 7), status("odd", 9)}));
  tick(10s);
  EXPECT_TRUE(reports_.empty());

  ingest(array({status("fine", DiagnosticStatus::OK), status("odd", 7)}), 20s);
  tick(30s);
  const auto r = take().at(0);
  EXPECT_EQ(r["summary"]["OK"].asInt(), 1);
  EXPECT_FALSE(r["components"].isMember("odd"));

  // An existing component keeps its state when it sends one.
  ingest(array({status("fine", 200)}), 40s);
  tick(60s);
  EXPECT_TRUE(reports_.empty());
}
