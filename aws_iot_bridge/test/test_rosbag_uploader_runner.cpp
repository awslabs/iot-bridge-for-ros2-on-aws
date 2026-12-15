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
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "aws_iot_bridge/common/rosbag_uploader_runner.hpp"

using aws_iot_bridge::common::HttpPutResult;
using aws_iot_bridge::common::RosbagUploaderRunner;
using namespace std::chrono_literals;
using Lines = std::vector<std::string>;

namespace
{
constexpr const char * kSnapUrl = "https://b.s3.amazonaws.com/snap?X-Amz-Signature=a";
constexpr const char * kPutUrl = "https://b.s3.amazonaws.com/put?X-Amz-Signature=a";
constexpr const char * kRecorder = "/rosbag2_recorder";
constexpr const char * kNode = "/aws_iot_bridge/rosbag_uploader";

// A payload for the uploader's \p operation with \p request (a JSON object).
std::string payload(const std::string & operation, const std::string & request)
{
  return std::string(R"({"ros_service":")") + kNode + "/" + operation + R"(","request":)" +
         request + "}";
}

std::string snapshot_request(const std::string & recorder = "")
{
  return payload(
    "snapshot_and_upload", std::string(R"({"s3_presigned_url":")") + kSnapUrl + "\"" +
    (recorder.empty() ? "" : R"(,"recorder_node":")" + recorder + "\"") + "}");
}

std::string upload_request(const std::string & bag_path, bool delete_after_upload = false)
{
  return payload(
    "upload", std::string(R"({"s3_presigned_url":")") + kPutUrl + R"(","bag_path":")" +
    bag_path + R"(","delete_after_upload":)" + (delete_after_upload ? "true" : "false") + "}");
}

RosbagUploaderRunner::Request parse(const std::string & text)
{
  return RosbagUploaderRunner::parse_request(kNode, text);
}

HttpPutResult put_ok()
{
  HttpPutResult r;
  r.ok = true;
  r.http_status = 200;
  return r;
}
}  // namespace

// ---- parse_request ----
TEST(RosbagUploaderParseTest, ServiceNamesFollowTheNodeName)
{
  EXPECT_EQ(
    RosbagUploaderRunner::service_names("/robot1/aws_iot_bridge/rosbag_uploader"),
    (std::set<std::string>{
    "/robot1/aws_iot_bridge/rosbag_uploader/upload",
    "/robot1/aws_iot_bridge/rosbag_uploader/snapshot_and_upload",
    "/robot1/aws_iot_bridge/rosbag_uploader/list"}));
}

TEST(RosbagUploaderParseTest, AcceptsSnapshotAndUpload)
{
  const auto r = parse(
    payload(
      "snapshot_and_upload",
      std::string(R"({"s3_presigned_url":")") + kSnapUrl + R"(","delete_after_upload":true})"));
  EXPECT_TRUE(r.valid) << r.parse_error;
  EXPECT_EQ(r.operation, RosbagUploaderRunner::Operation::SnapshotAndUpload);
  EXPECT_EQ(r.s3_presigned_url, kSnapUrl);
  EXPECT_TRUE(r.delete_after_upload);
  EXPECT_EQ(r.recorder_node, "/rosbag2_recorder") << "the default recorder";
}

TEST(RosbagUploaderParseTest, AcceptsUploadWithBagPath)
{
  const auto r = parse(upload_request("/tmp/a.mcap"));
  EXPECT_TRUE(r.valid) << r.parse_error;
  EXPECT_EQ(r.operation, RosbagUploaderRunner::Operation::Upload);
  EXPECT_EQ(r.bag_path, "/tmp/a.mcap");
  EXPECT_FALSE(r.delete_after_upload);  // default
}

TEST(RosbagUploaderParseTest, AcceptsARecorderNode)
{
  for (const char * name : {"/rosbag2_recorder", "/front/recorder", "/a/b/c_1", "/R2"}) {
    const auto r = parse(snapshot_request(name));
    EXPECT_TRUE(r.valid) << name << ": " << r.parse_error;
    EXPECT_EQ(r.recorder_node, name);
  }
}

TEST(RosbagUploaderParseTest, RejectsBadRequests)
{
  const std::string url = std::string(R"("s3_presigned_url":")") + kPutUrl + "\"";
  const std::string upload = std::string(kNode) + "/upload";
  const std::string must_be = "'ros_service' must be " + upload + ", " + kNode +
    "/snapshot_and_upload or " + kNode + "/list";
  const std::vector<std::pair<std::string, std::string>> cases = {
    {"not json", "invalid JSON payload"},
    {"[1]", "invalid JSON payload"},
    {R"({"ros_service":")" + upload + R"(","bag_path":"/b"})", "unexpected key 'bag_path'"},
    {R"({"request":{}})", must_be},
    {R"({"ros_service":"/rosbag_uploader/upload","request":{}})", must_be},
    {R"({"ros_service":")" + upload + R"(","request":[]})", "'request' must be an object"},
    {payload("upload", R"({"s3_presigned_url":[],"bag_path":"/b"})"),
      "'s3_presigned_url' must be a string"},
    {payload("upload", "{" + url + R"(,"bag_path":7})"), "'bag_path' must be a string"},
    {payload("upload", "{" + url + R"(,"bag_path":"/b","recorder_node":"/r"})"),
      "unexpected request field 'recorder_node'"},
    {payload("snapshot_and_upload", "{" + url + R"(,"recorder_node":7})"),
      "'recorder_node' must be a string"},
    {payload("snapshot_and_upload", "{" + url + R"(,"bag_path":"/b"})"),
      "unexpected request field 'bag_path'"},
    {payload("snapshot_and_upload", "{" + url + R"(,"delete_after_upload":"yes"})"),
      "'delete_after_upload' must be a boolean"},
    {payload("snapshot_and_upload", "{}"), "missing s3_presigned_url"},
    {R"({"ros_service":")" + std::string(kNode) + R"(/snapshot_and_upload"})",
      "missing s3_presigned_url"},
    {payload("snapshot_and_upload", R"({"s3_presigned_url":""})"), "missing s3_presigned_url"},
    {payload("upload", "{" + url + "}"), "upload requires bag_path"},
  };
  for (const auto & [text, error] : cases) {
    const auto r = parse(text);
    EXPECT_FALSE(r.valid) << text;
    EXPECT_EQ(r.parse_error, error) << text;
  }
}

// The destination is S3 and nowhere else.
TEST(RosbagUploaderParseTest, RejectsAUrlThatIsNotAPresignedS3Url)
{
  for (const char * bad : {
    "https://example.com/x?X-Amz-Signature=a", "http://b.s3.amazonaws.com/x?X-Amz-Signature=a",
    "https://b.s3.amazonaws.com/x", "https://b.s3.amazonaws.com@evil.com/x?X-Amz-Signature=a",
    "https://127.0.0.1/x?X-Amz-Signature=a", "file:///etc/passwd"})
  {
    const std::string url = std::string(R"("s3_presigned_url":")") + bad + "\"";
    for (const std::string & text : {
      payload("snapshot_and_upload", "{" + url + "}"),
      payload("upload", R"({"bag_path":"/b.mcap",)" + url + "}")})
    {
      const auto r = parse(text);
      EXPECT_FALSE(r.valid) << bad;
      EXPECT_EQ(r.parse_error.find("'s3_presigned_url': "), 0u) << r.parse_error;
    }
  }
}

TEST(RosbagUploaderParseTest, RejectsARecorderThatIsNotAnAbsoluteNodeName)
{
  const std::string reason =
    "'recorder_node' must be an absolute ROS node name, like /rosbag2_recorder";
  for (const char * name : {"rosbag2_recorder", "/", "//a", "/a/", "/a b", "/a/../b", "/a.b",
      "/a;b", "/a\\n", "/é"})
  {
    const auto r = parse(snapshot_request(name));
    EXPECT_FALSE(r.valid) << "'" << name << "'";
    EXPECT_EQ(r.parse_error, reason) << "'" << name << "'";
  }
  const auto empty = parse(
    payload(
      "snapshot_and_upload",
      std::string(R"({"recorder_node":"","s3_presigned_url":")") + kSnapUrl + "\"}"));
  EXPECT_FALSE(empty.valid);
  EXPECT_EQ(empty.parse_error, reason);
}

// Records every action the runner takes, in order, as one line each. Queries
// (recorder_ready, resolve_bag) answer from the fixture's state and are not
// recorded.
class RosbagUploaderRunnerTest : public ::testing::Test
{
protected:
  RosbagUploaderRunnerTest()
  {
    RosbagUploaderRunner::Effects effects;
    effects.prepare_recorder = [this](const std::string & recorder) {
        record("prepare " + recorder);
        return prepare_error_;
      };
    effects.recorder_ready = [this](const std::string & recorder) {
        return ready_.count(recorder) > 0;
      };
    effects.send_snapshot = [this](const std::string & id, const std::string & recorder) {
        record("send_snapshot " + id + " " + recorder);
      };
    effects.has_bag_directories = [this]() {return has_bag_directories_;};
    effects.resolve_bag = [this](
      const std::string & path, std::string & resolved, int64_t & size, bool & not_a_bag) {
        not_a_bag = false;
        if (not_bags_.count(path) != 0) {
          not_a_bag = true;
          return path + " is not a rosbag2 bag file";
        }
        const auto it = sizes_.find(path);
        if (it == sizes_.end()) {
          return "cannot open bag file: " + path;
        }
        const auto link = links_.find(path);
        resolved = link == links_.end() ? path : link->second;
        size = it->second;
        return std::string();
      };
    effects.upload = [this](const std::string & id, const std::string & url,
      const std::string & path) {
        record("upload " + id + " " + url + " " + path);
      };
    effects.remove_file = [this](const std::string & path) {record("remove_file " + path);};
    effects.list_bags = [this](const std::string & id) {record("list_bags " + id);};
    effects.upload_json = [this](const std::string & id, const std::string & url,
      const std::string & json) {
        record("upload_json " + id + " " + url + " " + json);
      };
    effects.respond = [this](const std::string & id, const std::string & json) {
        if (json.size() > max_result_bytes_) {
          return false;
        }
        record("respond " + id + " " + json);
        return true;
      };
    effects.fail = [this](const std::string & id, const std::string & code,
      const std::string & reason) {
        record("fail " + id + " " + code + " " + reason);
      };
    effects.info = [this](const std::string & message) {infos_.push_back(message);};
    runner_ = std::make_unique<RosbagUploaderRunner>(effects, kNode);
    ready_.insert(kRecorder);
    sizes_["/bags/a.mcap"] = 100;
    sizes_["/bags/closed.mcap"] = 200;
  }

  void record(const std::string & line) {effects_.push_back(line);}

  // The effects since the last call.
  Lines take()
  {
    Lines out;
    out.swap(effects_);
    return out;
  }

  // A snapshot_and_upload \p id received and its request sent; effects cleared.
  void snapshot_sent(const std::string & id = "s1")
  {
    runner_->received(id, snapshot_request(), t0_);
    take();
  }

  std::unique_ptr<RosbagUploaderRunner> runner_;
  Lines effects_;
  Lines infos_;                               // what was logged
  size_t max_result_bytes_ = 32768;           // the largest result respond() sends
  std::string prepare_error_;
  std::set<std::string> ready_;               // recorders whose service and events are up
  bool has_bag_directories_ = true;
  std::map<std::string, int64_t> sizes_;      // the bag files there are
  std::set<std::string> not_bags_;            // files that are not bags
  std::map<std::string, std::string> links_;  // path -> real path
  const RosbagUploaderRunner::Clock::time_point t0_ =
    RosbagUploaderRunner::Clock::time_point{} + 1h;
};

TEST_F(RosbagUploaderRunnerTest, InvalidRequestFails)
{
  runner_->received("e1", payload("upload", "{}"), t0_);
  EXPECT_EQ(take(), (Lines{"fail e1 INVALID_REQUEST missing s3_presigned_url"}));
}

TEST_F(RosbagUploaderRunnerTest, ARequestToAnotherHostFailsBeforeAnyFileIsLookedAt)
{
  runner_->received(
    "e1",
    payload(
      "upload",
      R"({"bag_path":"/bags/a.mcap","s3_presigned_url":"https://evil.example/x?X-Amz-Signature=a"})"),
    t0_);
  const Lines out = take();
  ASSERT_EQ(out.size(), 1u);
  EXPECT_EQ(out[0].find("fail e1 INVALID_REQUEST 's3_presigned_url': "), 0u) << out[0];
}

// ---- upload ----
TEST_F(RosbagUploaderRunnerTest, UploadRosbagUploadsTheBagAndReportsIt)
{
  runner_->received("e1", upload_request("/bags/a.mcap"), t0_);
  EXPECT_EQ(take(), (Lines{std::string("upload e1 ") + kPutUrl + " /bags/a.mcap"}));

  runner_->upload_done("e1", put_ok());
  EXPECT_EQ(take(), (Lines{R"(respond e1 {"bag_path":"/bags/a.mcap","uploaded":true})"}));
}

TEST_F(RosbagUploaderRunnerTest, UploadedBagIsRemovedWhenAskedTo)
{
  runner_->received("e1", upload_request("/bags/a.mcap", true), t0_);
  take();
  runner_->upload_done("e1", put_ok());
  EXPECT_EQ(
    take(), (Lines{
    "remove_file /bags/a.mcap", R"(respond e1 {"bag_path":"/bags/a.mcap","uploaded":true})"}));
}

// The file that was checked is the one uploaded and removed, whatever the
// request called it.
TEST_F(RosbagUploaderRunnerTest, TheRealPathIsWhatIsUploadedAndRemoved)
{
  sizes_["/bags/link.mcap"] = 100;
  links_["/bags/link.mcap"] = "/real/dir/a.mcap";
  runner_->received("e1", upload_request("/bags/link.mcap", true), t0_);
  EXPECT_EQ(take(), (Lines{std::string("upload e1 ") + kPutUrl + " /real/dir/a.mcap"}));
  runner_->upload_done("e1", put_ok());
  EXPECT_EQ(
    take(), (Lines{
    "remove_file /real/dir/a.mcap",
    R"(respond e1 {"bag_path":"/bags/link.mcap","uploaded":true})"}));
}

// A refused bag_path gets one answer whatever the reason, so a Command cannot
// learn what files the robot has.
TEST_F(RosbagUploaderRunnerTest, ABagPathThatCannotBeReadGetsTheOneRefusal)
{
  runner_->received("e1", upload_request("/no/such.mcap"), t0_);
  EXPECT_EQ(take(), (Lines{"fail e1 INVALID_REQUEST bag_path is not an allowed bag file"}));
}

TEST_F(RosbagUploaderRunnerTest, ABagPathThatIsNotABagGetsTheOneRefusalAndIsLeftAlone)
{
  not_bags_.insert("/etc/passwd");
  runner_->received("e1", upload_request("/etc/passwd", true), t0_);
  EXPECT_EQ(take(), (Lines{"fail e1 INVALID_REQUEST bag_path is not an allowed bag file"}));
}

TEST_F(RosbagUploaderRunnerTest, WithoutBagDirectoriesEveryOperationIsRefusedBeforeAnythingIsDone)
{
  has_bag_directories_ = false;
  runner_->received("e1", upload_request("/bags/a.mcap"), t0_);
  runner_->received("s1", snapshot_request(), t0_);
  runner_->received("l1", payload("list", "{}"), t0_);
  const std::string reason = RosbagUploaderRunner::kNoBagDirectories;
  EXPECT_EQ(
    take(), (Lines{
    "fail e1 INVALID_REQUEST " + reason, "fail s1 INVALID_REQUEST " + reason,
    "fail l1 INVALID_REQUEST " + reason}));
}

TEST_F(RosbagUploaderRunnerTest, BagOverTheSinglePutLimitFails)
{
  sizes_["/bags/max.mcap"] = RosbagUploaderRunner::kMaxUploadBytes;
  sizes_["/bags/big.mcap"] = RosbagUploaderRunner::kMaxUploadBytes + 1;
  runner_->received("e1", upload_request("/bags/max.mcap"), t0_);
  runner_->received("e2", upload_request("/bags/big.mcap"), t0_);
  EXPECT_EQ(
    take(), (Lines{
    std::string("upload e1 ") + kPutUrl + " /bags/max.mcap",
    "fail e2 UPLOAD_FAILED bag exceeds 5 GB single-PUT limit (5368709121 bytes)"}));
}

TEST_F(RosbagUploaderRunnerTest, FailedUploadFailsAndKeepsTheBag)
{
  runner_->received("e1", upload_request("/bags/a.mcap", true), t0_);
  runner_->received("e2", upload_request("/bags/a.mcap", true), t0_);
  take();
  HttpPutResult status;
  status.http_status = 403;
  runner_->upload_done("e1", status);
  HttpPutResult local;
  local.error = "connection refused";
  runner_->upload_done("e2", local);
  EXPECT_EQ(
    take(), (Lines{
    "fail e1 UPLOAD_FAILED upload failed with HTTP status 403",
    "fail e2 UPLOAD_FAILED connection refused"}));
}

TEST_F(RosbagUploaderRunnerTest, UploadEndForNoExecutionIsIgnored)
{
  runner_->upload_done("nobody", put_ok());
  EXPECT_TRUE(take().empty());
}

// ---- snapshot_and_upload ----
TEST_F(RosbagUploaderRunnerTest, SnapshotUploadsTheClosedBagResponseFirst)
{
  runner_->received("s1", snapshot_request(), t0_);
  EXPECT_EQ(take(), (Lines{"prepare /rosbag2_recorder", "send_snapshot s1 /rosbag2_recorder"}));
  runner_->snapshot_done("s1", true, t0_ + 1s);
  EXPECT_TRUE(take().empty()) << "uploaded before the recorder named the bag";
  runner_->write_split("/rosbag2_recorder", "/bags/closed.mcap");
  EXPECT_EQ(take(), (Lines{std::string("upload s1 ") + kSnapUrl + " /bags/closed.mcap"}));
  runner_->upload_done("s1", put_ok());
  EXPECT_EQ(take(), (Lines{R"(respond s1 {"bag_path":"/bags/closed.mcap","uploaded":true})"}));
}

TEST_F(RosbagUploaderRunnerTest, SnapshotUploadsTheClosedBagEventFirst)
{
  snapshot_sent();
  runner_->write_split("/rosbag2_recorder", "/bags/closed.mcap");
  EXPECT_TRUE(take().empty()) << "uploaded before the snapshot succeeded";
  runner_->snapshot_done("s1", true, t0_);
  EXPECT_EQ(take(), (Lines{std::string("upload s1 ") + kSnapUrl + " /bags/closed.mcap"}));
}

// Only the event of the recorder asked, naming a file, counts.
TEST_F(RosbagUploaderRunnerTest, OtherEventsAreIgnored)
{
  runner_->write_split("/rosbag2_recorder", "/bags/closed.mcap");  // no snapshot yet
  snapshot_sent();
  runner_->snapshot_done("s1", true, t0_);
  runner_->write_split("/other_recorder", "/bags/other.mcap");
  runner_->write_split("/rosbag2_recorder", "");
  EXPECT_TRUE(take().empty());
  runner_->write_split("/rosbag2_recorder", "/bags/closed.mcap");
  EXPECT_EQ(take(), (Lines{std::string("upload s1 ") + kSnapUrl + " /bags/closed.mcap"}));
}

// ---- Choosing the recorder ----
TEST_F(RosbagUploaderRunnerTest, TheRequestNamesTheRecorderToAsk)
{
  ready_.insert("/front/recorder");
  runner_->received("s1", snapshot_request("/front/recorder"), t0_);
  EXPECT_EQ(take(), (Lines{"prepare /front/recorder", "send_snapshot s1 /front/recorder"}));
  runner_->snapshot_done("s1", true, t0_);
  runner_->write_split("/rosbag2_recorder", "/bags/a.mcap");  // the default one: not asked
  EXPECT_TRUE(take().empty());
  runner_->write_split("/front/recorder", "/bags/closed.mcap");
  EXPECT_EQ(take(), (Lines{std::string("upload s1 ") + kSnapUrl + " /bags/closed.mcap"}));
}

TEST_F(RosbagUploaderRunnerTest, ARecorderThatCannotBePreparedFailsTheSnapshot)
{
  prepare_error_ = "there is no ROS node /nobody";
  runner_->received("s1", snapshot_request("/nobody"), t0_);
  EXPECT_EQ(
    take(), (Lines{"prepare /nobody", "fail s1 SNAPSHOT_FAILED there is no ROS node /nobody"}));
  EXPECT_FALSE(runner_->next_deadline());
  prepare_error_.clear();
  runner_->received("s2", snapshot_request(), t0_);
  EXPECT_EQ(take().size(), 2u) << "the failed request does not block the next";
}

// A recorder that is not up yet (or is just being discovered) is waited for.
TEST_F(RosbagUploaderRunnerTest, SnapshotWaitsForTheRecorderToBeReady)
{
  ready_.clear();
  runner_->received("s1", snapshot_request(), t0_);
  EXPECT_EQ(take(), (Lines{"prepare /rosbag2_recorder"}));
  runner_->recorder_changed(t0_ + 1s);
  EXPECT_TRUE(take().empty());

  ready_.insert(kRecorder);
  runner_->recorder_changed(t0_ + 2s);
  EXPECT_EQ(take(), (Lines{"send_snapshot s1 /rosbag2_recorder"}));
  runner_->recorder_changed(t0_ + 3s);
  EXPECT_TRUE(take().empty()) << "sent twice";
}

TEST_F(RosbagUploaderRunnerTest, RecorderThatNeverGetsReadyFailsTheSnapshot)
{
  ready_.clear();
  runner_->received("s1", snapshot_request(), t0_);
  take();
  EXPECT_EQ(runner_->next_deadline(), t0_ + RosbagUploaderRunner::kRecorderTimeout);
  runner_->tick(t0_ + 9999ms);
  EXPECT_TRUE(take().empty());
  runner_->tick(t0_ + 10s);
  EXPECT_EQ(
    take(), (Lines{
    "fail s1 SNAPSHOT_FAILED recorder /rosbag2_recorder is not ready: its snapshot service or "
    "its write_split events were not found"}));
  EXPECT_FALSE(runner_->next_deadline());
}

TEST_F(RosbagUploaderRunnerTest, TheSplitEventTimeoutRunsFromWhenTheRequestWasSent)
{
  ready_.clear();
  runner_->received("s1", snapshot_request(), t0_);
  ready_.insert(kRecorder);
  runner_->recorder_changed(t0_ + 6s);
  take();
  EXPECT_EQ(runner_->next_deadline(), t0_ + 6s + RosbagUploaderRunner::kSplitEventTimeout);
}

// The owner ticks the runner only at next_deadline(), so it must say when: the
// response's timeout, then the event's, counted from the response.
TEST_F(RosbagUploaderRunnerTest, NextDeadlineIsTheSnapshotsTimeout)
{
  EXPECT_FALSE(runner_->next_deadline());
  snapshot_sent();
  EXPECT_EQ(runner_->next_deadline(), t0_ + RosbagUploaderRunner::kSplitEventTimeout);
  runner_->snapshot_done("s1", true, t0_ + 3s);
  EXPECT_EQ(runner_->next_deadline(), t0_ + 3s + RosbagUploaderRunner::kSplitEventTimeout);
  runner_->write_split("/rosbag2_recorder", "/bags/a.mcap");
  EXPECT_FALSE(runner_->next_deadline());
}

TEST_F(RosbagUploaderRunnerTest, SnapshotTheRecorderRefusesFails)
{
  snapshot_sent();
  runner_->snapshot_done("s1", false, t0_);
  EXPECT_EQ(take(), (Lines{"fail s1 SNAPSHOT_FAILED recorder reported snapshot failure"}));
  runner_->received("s2", snapshot_request(), t0_);
  EXPECT_EQ(take(), (Lines{"prepare /rosbag2_recorder", "send_snapshot s2 /rosbag2_recorder"}))
    << "the failed snapshot still blocks";
}

// One snapshot at a time; uploads of named bags are not held up by it.
TEST_F(RosbagUploaderRunnerTest, SecondSnapshotWhileOneIsInProgressFails)
{
  snapshot_sent();
  runner_->received("s2", snapshot_request(), t0_);
  runner_->received("e1", upload_request("/bags/a.mcap"), t0_);
  EXPECT_EQ(
    take(), (Lines{
    "fail s2 SNAPSHOT_BUSY another snapshot_and_upload is in progress",
    std::string("upload e1 ") + kPutUrl + " /bags/a.mcap"}));

  runner_->snapshot_done("s1", true, t0_);
  runner_->write_split("/rosbag2_recorder", "/bags/closed.mcap");
  take();
  runner_->received("s3", snapshot_request(), t0_);
  EXPECT_EQ(take(), (Lines{"prepare /rosbag2_recorder", "send_snapshot s3 /rosbag2_recorder"}));
}

TEST_F(RosbagUploaderRunnerTest, SnapshotWithoutAResponseTimesOut)
{
  snapshot_sent();
  runner_->tick(t0_ + 9999ms);
  EXPECT_TRUE(take().empty());
  runner_->tick(t0_ + 10s);
  EXPECT_EQ(take(), (Lines{"fail s1 SNAPSHOT_FAILED no response from /rosbag2_recorder/snapshot"}));

  // A late response is ignored, even while the next snapshot runs.
  runner_->received("s2", snapshot_request(), t0_ + 11s);
  take();
  runner_->snapshot_done("s1", true, t0_ + 12s);
  runner_->write_split("/rosbag2_recorder", "/bags/closed.mcap");
  EXPECT_TRUE(take().empty()) << "the late response finished the next snapshot";
  runner_->tick(t0_ + 11s + 10s);
  EXPECT_EQ(take().size(), 1u);
}

// The event has kSplitEventTimeout from the response.
TEST_F(RosbagUploaderRunnerTest, SnapshotWithoutAnEventTimesOut)
{
  snapshot_sent();
  runner_->snapshot_done("s1", true, t0_ + 8s);
  runner_->tick(t0_ + 17999ms);
  EXPECT_TRUE(take().empty()) << "timed out from receipt, not from the response";
  runner_->tick(t0_ + 18s);
  EXPECT_EQ(
    take(), (Lines{
    "fail s1 SNAPSHOT_FAILED snapshot succeeded but the recorder published no write_split "
    "event naming the bag"}));
  runner_->tick(t0_ + 30s);
  EXPECT_TRUE(take().empty());
}

TEST_F(RosbagUploaderRunnerTest, SnapshotBagThatCannotBeReadFails)
{
  snapshot_sent();
  runner_->snapshot_done("s1", true, t0_);
  runner_->write_split("/rosbag2_recorder", "/bags/gone.mcap");
  EXPECT_EQ(take(), (Lines{"fail s1 UPLOAD_FAILED cannot open bag file: /bags/gone.mcap"}));
}

// Any node can publish a write_split event naming any file: the file is
// checked like one named in a request (in the bag directories, a bag), and the
// answer says why, since the recorder, not the request, named it.
TEST_F(RosbagUploaderRunnerTest, SnapshotFileThatIsNotABagIsRefused)
{
  not_bags_.insert("/etc/shadow");
  snapshot_sent();
  runner_->snapshot_done("s1", true, t0_);
  runner_->write_split("/rosbag2_recorder", "/etc/shadow");
  EXPECT_EQ(take(), (Lines{"fail s1 INVALID_REQUEST /etc/shadow is not a rosbag2 bag file"}));
}

// ---- list ----
namespace
{
using aws_iot_bridge::common::BagListing;
using aws_iot_bridge::common::ListedBag;

// A listing of \p count bags, /bags/0.mcap first.
BagListing listing_of(size_t count, bool truncated = false)
{
  BagListing listing;
  for (size_t i = 0; i < count; ++i) {
    listing.bags.push_back(
      ListedBag{"/bags/" + std::to_string(i) + ".mcap", static_cast<int64_t>(100 + i),
        "2026-11-19T14:15:5" + std::to_string(i % 10) + "Z"});
  }
  listing.truncated = truncated;
  return listing;
}
}  // namespace

TEST(RosbagUploaderParseTest, AcceptsList)
{
  const auto bare = parse(payload("list", "{}"));
  EXPECT_TRUE(bare.valid) << bare.parse_error;
  EXPECT_EQ(bare.operation, RosbagUploaderRunner::Operation::List);
  EXPECT_EQ(bare.max_bags, 0u) << "all";
  EXPECT_TRUE(bare.response_s3_presigned_url.empty());

  const auto no_request =
    parse(R"({"ros_service":")" + std::string(kNode) + R"(/list"})");
  EXPECT_TRUE(no_request.valid) << no_request.parse_error;

  const auto full = parse(
    payload(
      "list",
      std::string(R"({"max_bags":3,"response_s3_presigned_url":")") + kPutUrl + "\"}"));
  EXPECT_TRUE(full.valid) << full.parse_error;
  EXPECT_EQ(full.max_bags, 3u);
  EXPECT_EQ(full.response_s3_presigned_url, kPutUrl);
}

TEST(RosbagUploaderParseTest, RejectsBadListRequests)
{
  const std::string positive = "'max_bags' must be a positive integer";
  const std::vector<std::pair<std::string, std::string>> cases = {
    {payload("list", R"({"max_bags":0})"), positive},
    {payload("list", R"({"max_bags":-1})"), positive},
    {payload("list", R"({"max_bags":1.5})"), positive},
    {payload("list", R"({"max_bags":"10"})"), positive},
    {payload("list", R"({"max_bags":true})"), positive},
    {payload("list", R"({"max_bags":1e30})"), positive},
    {payload("list", R"({"response_s3_presigned_url":7})"),
      "'response_s3_presigned_url' must be a string"},
    {payload("list", std::string(R"({"s3_presigned_url":")") + kPutUrl + "\"}"),
      "unexpected request field 's3_presigned_url'"},
    {payload("list", R"({"bag_path":"/bags/a.mcap"})"), "unexpected request field 'bag_path'"},
    {payload("list", R"({"delete_after_upload":true})"),
      "unexpected request field 'delete_after_upload'"},
    {payload("upload", R"({"max_bags":1})"), "unexpected request field 'max_bags'"},
    {payload("snapshot_and_upload", R"({"response_s3_presigned_url":"x"})"),
      "unexpected request field 'response_s3_presigned_url'"},
  };
  for (const auto & [text, error] : cases) {
    const auto r = parse(text);
    EXPECT_FALSE(r.valid) << text;
    EXPECT_EQ(r.parse_error, error) << text;
  }
}

TEST(RosbagUploaderParseTest, ListRejectsAResponseUrlThatIsNotAPresignedS3Url)
{
  for (const char * bad : {
    "", "https://example.com/x?X-Amz-Signature=a", "http://b.s3.amazonaws.com/x?X-Amz-Signature=a",
    "https://b.s3.amazonaws.com/x"})
  {
    const auto r = parse(
      payload("list", std::string(R"({"response_s3_presigned_url":")") + bad + "\"}"));
    EXPECT_FALSE(r.valid) << bad;
    EXPECT_EQ(r.parse_error.find("'response_s3_presigned_url': "), 0u) << r.parse_error;
  }
}

TEST_F(RosbagUploaderRunnerTest, ListAnswersWithTheListing)
{
  runner_->received("l1", payload("list", "{}"), t0_);
  EXPECT_EQ(take(), (Lines{"list_bags l1"}));
  runner_->list_done("l1", listing_of(2));
  EXPECT_EQ(
    take(), (Lines{
    R"(respond l1 {"bags":[{"bag_path":"/bags/0.mcap","bytes":100,)"
    R"("modified":"2026-11-19T14:15:50Z"},{"bag_path":"/bags/1.mcap","bytes":101,)"
    R"("modified":"2026-11-19T14:15:51Z"}],"truncated":false})"}));
  EXPECT_EQ(infos_, (Lines{"command execution l1 SUCCEEDED: listed 2 bags"}));
}

TEST_F(RosbagUploaderRunnerTest, ListOfNoBagsIsAnEmptyListing)
{
  runner_->received("l1", payload("list", "{}"), t0_);
  take();
  runner_->list_done("l1", BagListing{});
  EXPECT_EQ(take(), (Lines{R"(respond l1 {"bags":[],"truncated":false})"}));
}

// max_bags keeps the newest (the first of the listing); leaving any out makes
// the listing truncated, as the walk's cap does.
TEST_F(RosbagUploaderRunnerTest, ListMaxBagsKeepsTheNewestAndMarksTheListingTruncated)
{
  runner_->received("l1", payload("list", R"({"max_bags":1})"), t0_);
  runner_->received("l2", payload("list", R"({"max_bags":2})"), t0_);
  runner_->received("l3", payload("list", "{}"), t0_);
  take();
  runner_->list_done("l1", listing_of(2));
  runner_->list_done("l2", listing_of(2));
  runner_->list_done("l3", listing_of(1, /*truncated=*/true));
  EXPECT_EQ(
    take(), (Lines{
    R"(respond l1 {"bags":[{"bag_path":"/bags/0.mcap","bytes":100,)"
    R"("modified":"2026-11-19T14:15:50Z"}],"truncated":true})",
    R"(respond l2 {"bags":[{"bag_path":"/bags/0.mcap","bytes":100,)"
    R"("modified":"2026-11-19T14:15:50Z"},{"bag_path":"/bags/1.mcap","bytes":101,)"
    R"("modified":"2026-11-19T14:15:51Z"}],"truncated":false})",
    R"(respond l3 {"bags":[{"bag_path":"/bags/0.mcap","bytes":100,)"
    R"("modified":"2026-11-19T14:15:50Z"}],"truncated":true})"}));
  EXPECT_EQ(infos_[0], "command execution l1 SUCCEEDED: listed 1 bags (truncated)");
}

TEST_F(RosbagUploaderRunnerTest, ListTooLargeForTheResultFailsWithResponseTooLarge)
{
  max_result_bytes_ = 100;
  runner_->received("l1", payload("list", "{}"), t0_);
  take();
  runner_->list_done("l1", listing_of(3));
  const Lines out = take();
  ASSERT_EQ(out.size(), 1u);
  EXPECT_EQ(out[0].find("fail l1 RESPONSE_TOO_LARGE the listing of 3 bags is "), 0u) << out[0];
  EXPECT_NE(out[0].find("max_bags"), std::string::npos) << out[0];
  EXPECT_NE(out[0].find("response_s3_presigned_url"), std::string::npos) << out[0];
  EXPECT_TRUE(infos_.empty());
}

TEST_F(RosbagUploaderRunnerTest, ListWithAResponseUrlUploadsTheListing)
{
  runner_->received(
    "l1", payload("list", std::string(R"({"response_s3_presigned_url":")") + kPutUrl + "\"}"),
    t0_);
  take();
  runner_->list_done("l1", listing_of(1));
  const std::string json =
    R"({"bags":[{"bag_path":"/bags/0.mcap","bytes":100,"modified":"2026-11-19T14:15:50Z"}],)"
    R"("truncated":false})";
  EXPECT_EQ(take(), (Lines{std::string("upload_json l1 ") + kPutUrl + " " + json}));

  runner_->upload_done("l1", put_ok());
  EXPECT_EQ(
    take(), (Lines{R"(respond l1 {"uploaded":true,"bytes":)" + std::to_string(json.size()) + "}"}));
  ASSERT_EQ(infos_.size(), 1u);
  EXPECT_EQ(
    infos_[0], "command execution l1 SUCCEEDED: uploaded a listing of 1 bags (" +
    std::to_string(json.size()) + " bytes)");
  EXPECT_EQ(infos_[0].find(kPutUrl), std::string::npos) << "a URL was logged";
}

TEST_F(RosbagUploaderRunnerTest, ListWhoseUploadFailsFailsWithUploadFailed)
{
  const std::string request =
    payload("list", std::string(R"({"response_s3_presigned_url":")") + kPutUrl + "\"}");
  runner_->received("l1", request, t0_);
  runner_->received("l2", request, t0_);
  runner_->list_done("l1", listing_of(1));
  runner_->list_done("l2", listing_of(1));
  take();
  HttpPutResult status;
  status.http_status = 403;
  runner_->upload_done("l1", status);
  HttpPutResult local;
  local.error = "connection refused";
  runner_->upload_done("l2", local);
  EXPECT_EQ(
    take(), (Lines{
    "fail l1 UPLOAD_FAILED upload failed with HTTP status 403",
    "fail l2 UPLOAD_FAILED connection refused"}));
}

TEST_F(RosbagUploaderRunnerTest, ListThatCouldNotBeMadeFails)
{
  runner_->received("l1", payload("list", "{}"), t0_);
  take();
  BagListing failed;
  failed.error = "out of memory";
  runner_->list_done("l1", failed);
  EXPECT_EQ(take(), (Lines{"fail l1 BRIDGE_ERROR cannot list the bags: out of memory"}));
}

TEST_F(RosbagUploaderRunnerTest, ListEndForNoExecutionIsIgnored)
{
  runner_->list_done("nobody", listing_of(1));
  EXPECT_TRUE(take().empty());
}
