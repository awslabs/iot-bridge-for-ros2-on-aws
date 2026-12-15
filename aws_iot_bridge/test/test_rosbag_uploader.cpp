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

#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "aws_iot_bridge/common/http_put.hpp"
#include "aws_iot_bridge/rosbag_uploader_node.hpp"
#include "aws_iot_bridge/transport/transport_error.hpp"
#include "log_capture.hpp"
#include "mock_transport.hpp"
#include "rosbag2_interfaces/msg/write_split_event.hpp"
#include "rosbag2_interfaces/srv/snapshot.hpp"

using aws_iot_bridge::RosbagUploaderNode;
using aws_iot_bridge::common::HttpPutResult;

namespace
{
// What an uploader handed `path` would send.
std::string read_all(const std::string & path)
{
  std::ifstream f(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

// The start of an MCAP file, which is what makes a file a bag file.
std::string mcap() {return std::string("\x89MCAP0\r\n", 8);}
constexpr const char * kPutUrl = "https://bucket.s3.us-east-1.amazonaws.com/put?X-Amz-Signature=a";

// A payload for the uploader's \p operation with \p request (a JSON object).
std::string payload(const std::string & operation, const std::string & request)
{
  return R"({"ros_service":"/aws_iot_bridge/rosbag_uploader/)" + operation +
         R"(","request":)" + request + "}";
}

// An upload of \p bag_path to \p url, with \p more request fields (",..." or "").
std::string upload(
  const std::string & bag_path, const std::string & more = "",
  const std::string & url = kPutUrl)
{
  return payload(
    "upload",
    R"({"s3_presigned_url":")" + url + R"(","bag_path":")" + bag_path + "\"" + more + "}");
}
}  // namespace
using aws_iot_bridge::transport::MockTransport;
using aws_iot_bridge::transport::Qos;
using ::testing::_;
using ::testing::Invoke;
using ::testing::NiceMock;

namespace
{
class Responses
{
public:
  explicit Responses(const std::shared_ptr<NiceMock<MockTransport>> & mock)
  {
    ON_CALL(*mock, publish(_, _, _)).WillByDefault(
      Invoke([this](const std::string & t, const std::string & p, Qos) {
        if (t.find("/response/json") != std::string::npos) {
          std::lock_guard<std::mutex> lock(m_);
          by_topic_.emplace_back(t, p);
        }
      }));
  }
  // The response to execution `id` ("" if none yet).
  std::string of(const std::string & id)
  {
    std::lock_guard<std::mutex> lock(m_);
    for (const auto & [t, p] : by_topic_) {
      if (t.find("/executions/" + id + "/") != std::string::npos) {return p;}
    }
    return "";
  }
  std::vector<std::string> order()
  {
    std::lock_guard<std::mutex> lock(m_);
    std::vector<std::string> ids;
    for (const auto & entry : by_topic_) {
      const auto & t = entry.first;
      const auto a = t.find("/executions/") + 12;
      ids.push_back(t.substr(a, t.find('/', a) - a));
    }
    return ids;
  }

private:
  std::mutex m_;
  std::vector<std::pair<std::string, std::string>> by_topic_;
};

std::string temp_bag(const std::string & name)
{
  const std::string path =
    "/tmp/aws_iot_bridge_test_" + name + "_" + std::to_string(::getpid()) + ".mcap";
  std::ofstream(path, std::ios::binary) << mcap() << "MCAP";
  return path;
}

// Node options whose allowlists file gives the uploader \p directories as its
// bag_directories.
rclcpp::NodeOptions bags_in(const std::vector<std::string> & directories)
{
  static int files = 0;
  const std::string path = "/tmp/aws_iot_bridge_test_allowlists_" +
    std::to_string(::getpid()) + "_" + std::to_string(files++) + ".json";
  std::string list;
  for (const std::string & directory : directories) {
    list += (list.empty() ? "\"" : ",\"") + directory + "\"";
  }
  std::ofstream(path) << R"({"rosbag_uploader": {"bag_directories": [)" << list << "]}}";
  return rclcpp::NodeOptions().parameter_overrides({{"allowlists_file", path}});
}

// /tmp, where these tests' bags are.
rclcpp::NodeOptions bags_in_tmp() {return bags_in({"/tmp"});}
}  // namespace

// What each execution uploads and how it is answered is tested in
// test_rosbag_uploader_runner; these test the node's wiring.

// ---------- Node-level: a command is queued for the executor thread ----------
class RosbagUploaderNodeTest : public ::testing::Test
{
protected:
  // The Commands request topic the uploader subscribes to.
  static std::string request_topic()
  {
    return "$aws/commands/things/robot-7/executions/+/request/json";
  }
};

// An allowlists file that cannot be read leaves no bag_directories, and says so.
TEST_F(RosbagUploaderNodeTest, AnUnreadableAllowlistsFileIsReported)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  log_capture::LogCapture logs;
  auto node = std::make_shared<RosbagUploaderNode>(
    mock, "robot-7",
    rclcpp::NodeOptions().parameter_overrides(
      {{"allowlists_file", "/nonexistent/allowlists.json"}}));
  EXPECT_EQ(
    logs.count("ERROR", "no bag_directories, so list, upload and snapshot_and_upload"), 1u);
}

TEST_F(RosbagUploaderNodeTest, OnCommandStashesWithoutInlineWork)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  auto node = std::make_shared<RosbagUploaderNode>(mock, "robot-7", bags_in_tmp());
  ASSERT_TRUE(mock->has_subscription(request_topic()));

  Responses responses(mock);
  // Deliver on the "transport thread": it must only queue, not act inline.
  mock->deliver(
    "$aws/commands/things/robot-7/executions/e1/request/json", upload("/tmp/none.mcap"));
  EXPECT_TRUE(responses.of("e1").empty()) << "the command was answered inline";

  rclcpp::executors::SingleThreadedExecutor exec;
  exec.add_node(node);
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (responses.of("e1").empty() && std::chrono::steady_clock::now() < end) {
    exec.spin_some();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT_FALSE(responses.of("e1").empty()) << "the command was not handed to the executor";
}

// ---------- End-to-end upload via injected upload_fn (no network) ----------
TEST_F(RosbagUploaderNodeTest, UploadRosbagUploadsFileAndReportsSuccess)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  std::mutex pubs_mutex;
  std::vector<std::pair<std::string, std::string>> pubs;
  ON_CALL(*mock, publish(_, _, _)).WillByDefault(
    Invoke([&](const std::string & t, const std::string & p, Qos) {
      std::lock_guard<std::mutex> lock(pubs_mutex);
      pubs.emplace_back(t, p);
    }));

  // A small temp file standing in for the bag.
  const std::string path =
    "/tmp/aws_iot_bridge_test_bag_" + std::to_string(::getpid()) + ".mcap";
  {
    std::ofstream f(path, std::ios::binary);
    f << mcap() << "MCAP-CONTENT";
  }

  // Injected uploader: capture what it receives and report success.
  std::string got_url, got_body, got_ct;
  RosbagUploaderNode::Seams seams;
  seams.upload = [&](
    const std::string & url, const std::string & path, const std::string & ct,
    const std::atomic<bool> *) {
      got_url = url;
      got_body = read_all(path);
      got_ct = ct;
      HttpPutResult r;
      r.ok = true;
      r.http_status = 200;
      return r;
    };
  auto node = std::make_shared<RosbagUploaderNode>(mock, "robot-7", bags_in_tmp(), seams);
  ASSERT_TRUE(mock->has_subscription(request_topic()));

  rclcpp::executors::SingleThreadedExecutor exec;
  exec.add_node(node);
  std::thread spin_thread([&exec]() {exec.spin();});

  mock->deliver(
    "$aws/commands/things/robot-7/executions/e2/request/json",
    upload(path, R"(,"delete_after_upload":true)"));

  bool ok = false;
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < deadline) {
    {
      std::lock_guard<std::mutex> lock(pubs_mutex);
      for (const auto & pr : pubs) {
        if (pr.first.find("executions/e2/response/json") != std::string::npos &&
          pr.second.find("\"status\":\"SUCCEEDED\"") != std::string::npos)
        {
          ok = true;
        }
      }
    }
    if (ok) {break;}
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }

  exec.cancel();
  spin_thread.join();

  EXPECT_TRUE(ok) << "expected SUCCEEDED response";
  EXPECT_EQ(got_url, kPutUrl);
  EXPECT_EQ(got_body, mcap() + "MCAP-CONTENT");
  EXPECT_EQ(got_ct, "application/octet-stream");
  // delete_after_upload=true should have removed the file.
  std::ifstream still(path);
  EXPECT_FALSE(still.good());
  std::remove(path.c_str());
}

TEST_F(RosbagUploaderNodeTest, UploadRosbagMissingFileFailsExecution)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  std::mutex pubs_mutex;
  std::vector<std::pair<std::string, std::string>> pubs;
  ON_CALL(*mock, publish(_, _, _)).WillByDefault(
    Invoke([&](const std::string & t, const std::string & p, Qos) {
      std::lock_guard<std::mutex> lock(pubs_mutex);
      pubs.emplace_back(t, p);
    }));

  bool upload_called = false;
  RosbagUploaderNode::Seams seams;
  seams.upload = [&](
    const std::string &, const std::string &, const std::string &,
    const std::atomic<bool> *) {
      upload_called = true;
      HttpPutResult r;
      r.ok = true;
      return r;
    };
  auto node = std::make_shared<RosbagUploaderNode>(mock, "robot-7", bags_in_tmp(), seams);
  ASSERT_TRUE(mock->has_subscription(request_topic()));

  rclcpp::executors::SingleThreadedExecutor exec;
  exec.add_node(node);
  std::thread spin_thread([&exec]() {exec.spin();});

  mock->deliver(
    "$aws/commands/things/robot-7/executions/e3/request/json", upload("/no/such/bag.mcap"));

  bool failed = false;
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < deadline) {
    {
      std::lock_guard<std::mutex> lock(pubs_mutex);
      for (const auto & pr : pubs) {
        if (pr.first.find("executions/e3/response/json") != std::string::npos &&
          pr.second.find("\"status\":\"FAILED\"") != std::string::npos &&
          pr.second.find("INVALID_REQUEST") != std::string::npos &&
          pr.second.find("bag_path is not an allowed bag file") != std::string::npos)
        {
          failed = true;
        }
      }
    }
    if (failed) {break;}
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }

  exec.cancel();
  spin_thread.join();

  EXPECT_TRUE(failed) << "expected FAILED/INVALID_REQUEST for a missing file";
  EXPECT_FALSE(upload_called) << "upload_fn must not run when the file cannot be opened";
}

// A directory is not a bag.
TEST_F(RosbagUploaderNodeTest, UploadRosbagOfADirectoryFailsExecution)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  std::vector<std::string> responses;
  ON_CALL(*mock, publish(_, _, _)).WillByDefault(
    Invoke([&](const std::string & t, const std::string & p, Qos) {
      if (t.find("/response/json") != std::string::npos) {responses.push_back(p);}
    }));
  auto node = std::make_shared<RosbagUploaderNode>(mock, "robot-7", bags_in_tmp());
  rclcpp::executors::SingleThreadedExecutor exec;
  exec.add_node(node);

  mock->deliver(
    "$aws/commands/things/robot-7/executions/d1/request/json", upload("/tmp"));
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (responses.empty() && std::chrono::steady_clock::now() < end) {
    exec.spin_some();
  }
  ASSERT_EQ(responses.size(), 1u);
  EXPECT_NE(responses[0].find("INVALID_REQUEST"), std::string::npos) << responses[0];
  EXPECT_NE(responses[0].find("bag_path is not an allowed bag file"), std::string::npos)
    << responses[0];
}

TEST_F(RosbagUploaderNodeTest, InvalidRequestFailsExecution)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  std::mutex pubs_mutex;
  std::vector<std::pair<std::string, std::string>> pubs;
  ON_CALL(*mock, publish(_, _, _)).WillByDefault(
    Invoke([&](const std::string & t, const std::string & p, Qos) {
      std::lock_guard<std::mutex> lock(pubs_mutex);
      pubs.emplace_back(t, p);
    }));

  auto node = std::make_shared<RosbagUploaderNode>(mock, "robot-7", bags_in_tmp());
  ASSERT_TRUE(mock->has_subscription(request_topic()));

  rclcpp::executors::SingleThreadedExecutor exec;
  exec.add_node(node);
  std::thread spin_thread([&exec]() {exec.spin();});

  // A claimed command with a bad body (missing s3_presigned_url) reaches the
  // uploader, which rejects it.
  mock->deliver(
    "$aws/commands/things/robot-7/executions/e4/request/json",
    payload("upload", R"({"bag_path":"/tmp/x.mcap"})"));

  bool failed = false;
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < deadline) {
    {
      std::lock_guard<std::mutex> lock(pubs_mutex);
      for (const auto & pr : pubs) {
        if (pr.first.find("executions/e4/response/json") != std::string::npos &&
          pr.second.find("INVALID_REQUEST") != std::string::npos)
        {
          failed = true;
        }
      }
    }
    if (failed) {break;}
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }

  exec.cancel();
  spin_thread.join();

  EXPECT_TRUE(failed) << "expected FAILED/INVALID_REQUEST";
}

// An execution the uploader doesn't claim is never routed to it; with no
// catch-all node in the process the router fails it (synchronously).
TEST_F(RosbagUploaderNodeTest, UnclaimedCommandFailsNotAllowlisted)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  std::vector<std::pair<std::string, std::string>> pubs;
  ON_CALL(*mock, publish(_, _, _)).WillByDefault(
    Invoke([&](const std::string & t, const std::string & p, Qos) {pubs.emplace_back(t, p);}));
  auto node = std::make_shared<RosbagUploaderNode>(mock, "robot-7", bags_in_tmp());

  mock->deliver(
    "$aws/commands/things/robot-7/executions/e5/request/json",
    R"({"ros_service":"/aws_iot_bridge/rosbag_uploader/frobnicate"})");
  ASSERT_EQ(pubs.size(), 1u);
  EXPECT_NE(pubs[0].first.find("executions/e5/response/json"), std::string::npos);
  EXPECT_NE(pubs[0].second.find("NOT_ALLOWLISTED"), std::string::npos);

  // Had it reached the uploader too, that would answer it when it runs.
  rclcpp::executors::SingleThreadedExecutor exec;
  exec.add_node(node);
  const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
  while (std::chrono::steady_clock::now() < end) {
    exec.spin_some();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT_EQ(pubs.size(), 1u) << "an unclaimed command also reached the uploader";
}

// ---------- snapshot_and_upload uploads the bag named by write_split ----------
// rosbag2's ~/snapshot closes the current bag (the data) and opens a new, empty
// one a few ms apart, so the newest file in the directory is often the empty
// one. The fake recorder below makes the EMPTY file the newest and names the
// closed file in write_split; the uploader must upload the closed file.
namespace
{
class FakeRecorder
{
public:
  // event_after_response: publish write_split after the service has replied
  // (otherwise before), so both orderings are covered. The node is \p name in
  // namespace \p ns; its service and events are where rosbag2 puts them.
  FakeRecorder(
    const std::string & dir, bool event_after_response,
    const std::string & name = "rosbag2_recorder", const std::string & ns = "/")
  : node_(std::make_shared<rclcpp::Node>(name, ns)), dir_(dir),
    event_after_response_(event_after_response)
  {
    pub_ = node_->create_publisher<rosbag2_interfaces::msg::WriteSplitEvent>(
      "events/write_split", 10);
    srv_ = node_->create_service<rosbag2_interfaces::srv::Snapshot>(
      "~/snapshot",
      [this](const std::shared_ptr<rosbag2_interfaces::srv::Snapshot::Request>,
      std::shared_ptr<rosbag2_interfaces::srv::Snapshot::Response> resp) {
        {
          std::ofstream(closed(), std::ios::binary) << mcap() << "SNAPSHOT-DATA";
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        std::ofstream{opened()};  // newer, empty: the newest file in the directory
        resp->success = true;
        if (event_after_response_) {
          timer_ = node_->create_wall_timer(
            std::chrono::milliseconds(300), [this]() {publish(); timer_->cancel();});
        } else {
          publish();
        }
      });
  }
  std::string closed() const {return dir_ + "/bag_0.mcap";}
  std::string opened() const {return dir_ + "/bag_1.mcap";}
  rclcpp::Node::SharedPtr node() const {return node_;}
  std::string fqn() const {return node_->get_fully_qualified_name();}
  // \p client's node sees the snapshot service and the event reaches it.
  bool discovered_by(const rclcpp::Node & client) const
  {
    return pub_->get_subscription_count() > 0 &&
           client.get_service_names_and_types().count(fqn() + "/snapshot") > 0;
  }

private:
  void publish()
  {
    rosbag2_interfaces::msg::WriteSplitEvent e;
    e.closed_file = closed();
    e.opened_file = opened();
    e.node_name = fqn();
    pub_->publish(e);
  }

  rclcpp::Node::SharedPtr node_;
  std::string dir_;
  bool event_after_response_;
  rclcpp::Publisher<rosbag2_interfaces::msg::WriteSplitEvent>::SharedPtr pub_;
  rclcpp::Service<rosbag2_interfaces::srv::Snapshot>::SharedPtr srv_;
  rclcpp::TimerBase::SharedPtr timer_;
};

// A node with a snapshot-less recorder name, to ask for.
std::string snapshot_command(const std::string & recorder = "")
{
  return payload(
    "snapshot_and_upload",
    std::string(R"({"s3_presigned_url":")") + kPutUrl + R"(","delete_after_upload":true)" +
    (recorder.empty() ? "" : R"(,"recorder_node":")" + recorder + "\"") + "}");
}

void run_snapshot_and_upload(
  bool event_after_response, const std::string & recorder_name = "rosbag2_recorder",
  const std::string & recorder_namespace = "/", const std::string & asked_for = "")
{
  const std::string dir =
    "/tmp/aws_iot_bridge_test_snap_" + std::to_string(::getpid()) +
    (event_after_response ? "_after" : "_before") + (asked_for.empty() ? "" : "_named");
  std::filesystem::create_directories(dir);
  FakeRecorder recorder(dir, event_after_response, recorder_name, recorder_namespace);

  auto mock = std::make_shared<NiceMock<MockTransport>>();
  std::mutex m;
  std::vector<std::string> responses;
  ON_CALL(*mock, publish(_, _, _)).WillByDefault(
    Invoke([&](const std::string & t, const std::string & p, Qos) {
      std::lock_guard<std::mutex> lock(m);
      if (t.find("/response/json") != std::string::npos) {responses.push_back(p);}
    }));
  std::string uploaded;
  RosbagUploaderNode::Seams seams;
  seams.upload = [&](
    const std::string &, const std::string & path, const std::string &,
    const std::atomic<bool> *) {
      uploaded = read_all(path);
      HttpPutResult r;
      r.ok = true;
      r.http_status = 200;
      return r;
    };
  auto node = std::make_shared<RosbagUploaderNode>(mock, "robot-7", bags_in_tmp(), seams);

  rclcpp::executors::SingleThreadedExecutor exec;
  exec.add_node(node);
  exec.add_node(recorder.node());
  std::thread spin([&exec]() {exec.spin();});
  const auto discovered = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!recorder.discovered_by(*node) && std::chrono::steady_clock::now() < discovered) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }

  mock->deliver(
    "$aws/commands/things/robot-7/executions/s1/request/json", snapshot_command(asked_for));

  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
  while (std::chrono::steady_clock::now() < deadline) {
    {
      std::lock_guard<std::mutex> lock(m);
      if (!responses.empty()) {break;}
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  exec.cancel();
  spin.join();

  ASSERT_EQ(responses.size(), 1u);
  EXPECT_NE(responses[0].find("SUCCEEDED"), std::string::npos) << responses[0];
  EXPECT_EQ(uploaded, mcap() + "SNAPSHOT-DATA") << "uploaded the wrong file (the new, empty bag?)";
  EXPECT_FALSE(std::filesystem::exists(recorder.closed())) << "uploaded bag not deleted";
  EXPECT_TRUE(std::filesystem::exists(recorder.opened())) << "the recorder's open bag was touched";
  std::filesystem::remove_all(dir);
}
}  // namespace

TEST_F(RosbagUploaderNodeTest, SnapshotUploadsClosedBagEventBeforeResponse)
{
  run_snapshot_and_upload(/*event_after_response=*/false);
}

TEST_F(RosbagUploaderNodeTest, SnapshotUploadsClosedBagEventAfterResponse)
{
  run_snapshot_and_upload(/*event_after_response=*/true);
}

// ---------- The recorder is chosen by the request ----------
TEST_F(RosbagUploaderNodeTest, SnapshotAsksTheRecorderTheRequestNames)
{
  run_snapshot_and_upload(false, "front_recorder", "/front", "/front/front_recorder");
}

TEST_F(RosbagUploaderNodeTest, SnapshotAsksARecorderInTheRootNamespaceByName)
{
  run_snapshot_and_upload(false, "my_recorder", "/", "/my_recorder");
}

namespace
{
// The responses to a snapshot command naming \p recorder, with no recorder
// node at all, and how many clients of its snapshot service there are then.
struct NoRecorderResult
{
  std::string response;
  size_t clients = 0;
};

NoRecorderResult snapshot_with_no_recorder(
  const std::shared_ptr<rclcpp::Node> & other, const std::string & recorder)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  Responses responses(mock);
  auto node = std::make_shared<RosbagUploaderNode>(mock, "robot-7", bags_in_tmp());
  rclcpp::executors::SingleThreadedExecutor exec;
  exec.add_node(node);
  if (other) {
    exec.add_node(other);
  }
  mock->deliver(
    "$aws/commands/things/robot-7/executions/n1/request/json", snapshot_command(recorder));
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (responses.of("n1").empty() && std::chrono::steady_clock::now() < end) {
    exec.spin_some();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return {responses.of("n1"), node->count_clients(std::string(recorder) + "/snapshot")};
}
}  // namespace

// The name comes from a Command: a node that is not there gets nothing made
// for it, so the node cannot be made to grow by sending names.
TEST_F(RosbagUploaderNodeTest, SnapshotNamingANodeThatIsNotThereFailsAndMakesNothing)
{
  for (const char * name : {"/nobody", "/some/where/else", "/rosbag2_recorder_2"}) {
    const auto result = snapshot_with_no_recorder(nullptr, name);
    EXPECT_NE(result.response.find("SNAPSHOT_FAILED"), std::string::npos) << result.response;
    EXPECT_NE(result.response.find(std::string("no ROS node ") + name), std::string::npos)
      << result.response;
    EXPECT_EQ(result.clients, 0u) << name << ": no client was made for it";
  }
}

TEST_F(RosbagUploaderNodeTest, SnapshotNamingANodeWithoutASnapshotServiceFailsAndMakesNothing)
{
  auto other = std::make_shared<rclcpp::Node>("not_a_recorder");
  // Let the node see it.
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < end) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  const auto result = snapshot_with_no_recorder(other, "/not_a_recorder");
  EXPECT_NE(result.response.find("SNAPSHOT_FAILED"), std::string::npos) << result.response;
  EXPECT_EQ(result.clients, 0u);
}

// A recorder that is not there yet is waited for, and the snapshot goes ahead
// as soon as it appears (its service and events are seen).
TEST_F(RosbagUploaderNodeTest, SnapshotWaitsForARecorderThatStartsLater)
{
  const std::string dir = "/tmp/aws_iot_bridge_test_snap_late_" + std::to_string(::getpid());
  std::filesystem::create_directories(dir);
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  Responses responses(mock);
  std::string uploaded;
  RosbagUploaderNode::Seams seams;
  seams.upload = [&](const std::string &, const std::string & path, const std::string &,
    const std::atomic<bool> *) {
      uploaded = read_all(path);
      HttpPutResult r;
      r.ok = true;
      return r;
    };
  auto node = std::make_shared<RosbagUploaderNode>(mock, "robot-7", bags_in_tmp(), seams);
  rclcpp::executors::SingleThreadedExecutor exec;
  exec.add_node(node);
  const auto spin_for = [&](std::chrono::milliseconds budget, const std::function<bool()> & done) {
      const auto end = std::chrono::steady_clock::now() + budget;
      while (std::chrono::steady_clock::now() < end && !done()) {
        exec.spin_some();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
    };

  mock->deliver(
    "$aws/commands/things/robot-7/executions/l1/request/json", snapshot_command());
  spin_for(std::chrono::milliseconds(500), [] {return false;});
  EXPECT_TRUE(responses.of("l1").empty()) << "gave up before the recorder started";

  FakeRecorder recorder(dir, false);
  exec.add_node(recorder.node());
  spin_for(std::chrono::seconds(8), [&] {return !responses.of("l1").empty();});
  EXPECT_NE(responses.of("l1").find("SUCCEEDED"), std::string::npos) << responses.of("l1");
  EXPECT_EQ(uploaded, mcap() + "SNAPSHOT-DATA");
  std::filesystem::remove_all(dir);
}

// ---------- Only bag files, only to S3 ----------
namespace
{
// Runs one command (an upload of \p path, or with \p url) and returns the
// response, and whether anything was uploaded.
struct Attempt
{
  std::string response;
  bool uploaded = false;
};

Attempt attempt_upload(
  const std::string & path, const std::string & url, bool delete_after,
  const rclcpp::NodeOptions & options = bags_in_tmp())
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  Responses responses(mock);
  Attempt result;
  RosbagUploaderNode::Seams seams;
  seams.upload = [&](const std::string &, const std::string &, const std::string &,
    const std::atomic<bool> *) {
      result.uploaded = true;
      HttpPutResult r;
      r.ok = true;
      return r;
    };
  auto node = std::make_shared<RosbagUploaderNode>(mock, "robot-7", options, seams);
  rclcpp::executors::SingleThreadedExecutor exec;
  exec.add_node(node);
  mock->deliver(
    "$aws/commands/things/robot-7/executions/x1/request/json",
    upload(path, R"(,"delete_after_upload":)" + std::string(delete_after ? "true" : "false"), url));
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (responses.of("x1").empty() && std::chrono::steady_clock::now() < end) {
    exec.spin_some();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  result.response = responses.of("x1");
  return result;
}
}  // namespace

TEST_F(RosbagUploaderNodeTest, AFileThatIsNotABagIsNeitherUploadedNorDeleted)
{
  const std::string dir = "/tmp/aws_iot_bridge_test_notbag_" + std::to_string(::getpid());
  std::filesystem::create_directories(dir);
  // The header line of a key file, no key; written once so that a secrets scanner does not
  // take the file for a key.
  const std::string key_header = "-----BEGIN PRIVATE KEY-----\n";
  std::ofstream(dir + "/private.pem.key") << key_header;
  std::ofstream(dir + "/pretending.mcap") << key_header;
  std::filesystem::create_symlink(dir + "/private.pem.key", dir + "/link.mcap");
  for (const char * name : {"private.pem.key", "pretending.mcap", "link.mcap"}) {
    const auto result = attempt_upload(dir + "/" + name, kPutUrl, /*delete_after=*/true);
    EXPECT_NE(result.response.find("INVALID_REQUEST"), std::string::npos)
      << name << ": " << result.response;
    EXPECT_FALSE(result.uploaded) << name;
    EXPECT_TRUE(std::filesystem::exists(dir + "/private.pem.key")) << name << " was deleted";
  }
  std::filesystem::remove_all(dir);
}

// A Command cannot tell a missing file from one outside the bag directories
// (including one whose directory only starts with an allowed one's name), or
// from one that is not a bag: each gets the same answer.
TEST_F(RosbagUploaderNodeTest, EveryRefusedBagPathGetsTheSameAnswer)
{
  const std::string allowed = "/tmp/aws_iot_bridge_test_allowed_" + std::to_string(::getpid());
  const std::string sibling = allowed + "2";
  std::filesystem::create_directories(allowed);
  std::filesystem::create_directories(sibling);
  std::ofstream(allowed + "/key.pem") << "not a bag";
  std::ofstream(sibling + "/bag.mcap", std::ios::binary) << mcap() << "MCAP";
  const std::string outside = temp_bag("outside");
  const auto options = bags_in({allowed});

  const auto missing = attempt_upload(allowed + "/missing.mcap", kPutUrl, true, options);
  EXPECT_NE(missing.response.find("INVALID_REQUEST"), std::string::npos) << missing.response;
  EXPECT_NE(missing.response.find("bag_path is not an allowed bag file"), std::string::npos)
    << missing.response;
  for (const std::string & path : {outside, sibling + "/bag.mcap", allowed + "/key.pem",
      allowed + "/../" + std::filesystem::path(outside).filename().string(), allowed})
  {
    const auto result = attempt_upload(path, kPutUrl, true, options);
    EXPECT_EQ(result.response, missing.response) << path;
    EXPECT_FALSE(result.uploaded) << path;
  }
  EXPECT_TRUE(std::filesystem::exists(outside)) << "a refused bag was deleted";
  EXPECT_TRUE(std::filesystem::exists(sibling + "/bag.mcap")) << "a refused bag was deleted";
  std::filesystem::remove_all(allowed);
  std::filesystem::remove_all(sibling);
  std::remove(outside.c_str());
}

// Without bag directories (no allowlists file) the uploader uploads nothing.
TEST_F(RosbagUploaderNodeTest, WithoutBagDirectoriesNothingIsUploaded)
{
  const std::string bag = temp_bag("unconfigured");
  const auto result = attempt_upload(bag, kPutUrl, true, rclcpp::NodeOptions());
  EXPECT_NE(result.response.find("INVALID_REQUEST"), std::string::npos) << result.response;
  EXPECT_NE(result.response.find("has no bag_directories"), std::string::npos) << result.response;
  EXPECT_FALSE(result.uploaded);
  EXPECT_TRUE(std::filesystem::exists(bag));
  std::remove(bag.c_str());
}

TEST_F(RosbagUploaderNodeTest, ABagIsNotSentToAnythingButS3)
{
  const std::string bag = temp_bag("elsewhere");
  for (const char * url : {
    "https://example.com/x?X-Amz-Signature=a", "http://bucket.s3.amazonaws.com/x?X-Amz-Signature=a",
    "https://bucket.s3.amazonaws.com@evil.example/x?X-Amz-Signature=a"})
  {
    const auto result = attempt_upload(bag, url, /*delete_after=*/true);
    EXPECT_NE(result.response.find("INVALID_REQUEST"), std::string::npos)
      << url << ": " << result.response;
    EXPECT_FALSE(result.uploaded) << url;
    EXPECT_TRUE(std::filesystem::exists(bag)) << url << ": the bag was deleted";
  }
  std::remove(bag.c_str());
}

// ---- Uploads run on a worker thread ----
namespace
{
// An uploader that holds every upload until released (or cancelled).
struct HeldUploads
{
  std::mutex m;
  std::vector<std::string> started;  // bag paths, in order
  std::atomic<bool> release{false};
  std::atomic<bool> saw_cancel{false};

  RosbagUploaderNode::UploadFn fn()
  {
    return [this](
      const std::string &, const std::string & path, const std::string &,
      const std::atomic<bool> * cancel) {
             {
               std::lock_guard<std::mutex> lock(m);
               started.push_back(path);
             }
             const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
             while (!release && std::chrono::steady_clock::now() < end) {
               if (cancel != nullptr && cancel->load()) {
                 saw_cancel = true;
                 HttpPutResult r;
                 r.error = "upload cancelled";
                 return r;
               }
               std::this_thread::sleep_for(std::chrono::milliseconds(10));
             }
             HttpPutResult r;
             r.ok = true;
             r.http_status = 200;
             return r;
           };
  }
  size_t count()
  {
    std::lock_guard<std::mutex> lock(m);
    return started.size();
  }
};

void request_upload(
  const std::shared_ptr<NiceMock<MockTransport>> & mock, const std::string & id,
  const std::string & path)
{
  mock->deliver(
    "$aws/commands/things/robot-7/executions/" + id + "/request/json", upload(path));
}

bool wait_for(const std::function<bool()> & done, std::chrono::milliseconds budget)
{
  const auto end = std::chrono::steady_clock::now() + budget;
  while (!done() && std::chrono::steady_clock::now() < end) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return done();
}
}  // namespace

// While an upload is in progress, the node (and so its executor) keeps working.
TEST_F(RosbagUploaderNodeTest, UploadDoesNotBlockTheExecutor)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  Responses responses(mock);
  HeldUploads held;
  RosbagUploaderNode::Seams seams;
  seams.upload = held.fn();
  auto node = std::make_shared<RosbagUploaderNode>(mock, "robot-7", bags_in_tmp(), seams);
  rclcpp::executors::SingleThreadedExecutor exec;
  exec.add_node(node);
  std::thread spin([&exec]() {exec.spin();});
  const std::string bag = temp_bag("held");

  request_upload(mock, "e1", bag);
  ASSERT_TRUE(wait_for([&] {return held.count() == 1;}, std::chrono::seconds(5)));

  // A bad command, handled on the executor, is answered while e1 uploads.
  mock->deliver(
    "$aws/commands/things/robot-7/executions/e2/request/json", payload("upload", "{}"));
  EXPECT_TRUE(wait_for([&] {return !responses.of("e2").empty();}, std::chrono::seconds(5)));
  EXPECT_NE(responses.of("e2").find("INVALID_REQUEST"), std::string::npos);
  EXPECT_TRUE(responses.of("e1").empty());

  held.release = true;
  EXPECT_TRUE(wait_for([&] {return !responses.of("e1").empty();}, std::chrono::seconds(5)));
  EXPECT_NE(responses.of("e1").find("SUCCEEDED"), std::string::npos);

  exec.cancel();
  spin.join();
  std::remove(bag.c_str());
}

TEST_F(RosbagUploaderNodeTest, UploadsRunOneAtATimeInOrder)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  Responses responses(mock);
  HeldUploads held;
  RosbagUploaderNode::Seams seams;
  seams.upload = held.fn();
  auto node = std::make_shared<RosbagUploaderNode>(mock, "robot-7", bags_in_tmp(), seams);
  rclcpp::executors::SingleThreadedExecutor exec;
  exec.add_node(node);
  std::thread spin([&exec]() {exec.spin();});
  const std::string first = temp_bag("first");
  const std::string second = temp_bag("second");

  request_upload(mock, "e1", first);
  request_upload(mock, "e2", second);
  ASSERT_TRUE(wait_for([&] {return held.count() == 1;}, std::chrono::seconds(5)));
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  EXPECT_EQ(held.count(), 1u) << "a second upload started while the first was running";

  held.release = true;
  EXPECT_TRUE(wait_for([&] {return responses.order().size() == 2;}, std::chrono::seconds(5)));
  EXPECT_EQ(responses.order(), (std::vector<std::string>{"e1", "e2"}));
  EXPECT_EQ(held.started, (std::vector<std::string>{first, second}));

  exec.cancel();
  spin.join();
  std::remove(first.c_str());
  std::remove(second.c_str());
}

TEST_F(RosbagUploaderNodeTest, DestroyingTheNodeCancelsTheUpload)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  Responses responses(mock);
  HeldUploads held;
  RosbagUploaderNode::Seams seams;
  seams.upload = held.fn();
  auto node = std::make_shared<RosbagUploaderNode>(mock, "robot-7", bags_in_tmp(), seams);
  const std::string bag = temp_bag("cancel");
  {
    rclcpp::executors::SingleThreadedExecutor exec;
    exec.add_node(node);
    std::thread spin([&exec]() {exec.spin();});
    request_upload(mock, "e1", bag);
    ASSERT_TRUE(wait_for([&] {return held.count() == 1;}, std::chrono::seconds(5)));
    exec.cancel();
    spin.join();
  }
  const auto start = std::chrono::steady_clock::now();
  node.reset();
  EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(2));
  EXPECT_TRUE(held.saw_cancel);
  std::remove(bag.c_str());
}

// ---- An answer that cannot be sent ----
// The recorder answers that the snapshot failed; the Command's answer, sent from
// that response, cannot be sent (the publish throws): it is logged, and the
// executor keeps running.
TEST_F(RosbagUploaderNodeTest, AnAnswerThatCannotBeSentFromTheSnapshotResponseIsLogged)
{
  auto recorder = std::make_shared<rclcpp::Node>("rosbag2_recorder");
  auto events = recorder->create_publisher<rosbag2_interfaces::msg::WriteSplitEvent>(
    "events/write_split", 10);
  auto service = recorder->create_service<rosbag2_interfaces::srv::Snapshot>(
    "~/snapshot",
    [](const std::shared_ptr<rosbag2_interfaces::srv::Snapshot::Request>,
    std::shared_ptr<rosbag2_interfaces::srv::Snapshot::Response> response) {
      response->success = false;
    });
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  ON_CALL(*mock, publish(_, _, _)).WillByDefault(
    Invoke([](const std::string & t, const std::string &, Qos) {
      if (t.find("/response/json") != std::string::npos) {
        throw aws_iot_bridge::transport::TransportError("cannot submit");
      }
    }));
  auto node = std::make_shared<RosbagUploaderNode>(mock, "robot-7", bags_in_tmp());
  log_capture::LogCapture logs;
  rclcpp::executors::SingleThreadedExecutor exec;
  exec.add_node(node);
  exec.add_node(recorder);
  auto spin_until = [&exec](const std::function<bool()> & done) {
      const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(8);
      while (!done() && std::chrono::steady_clock::now() < end) {
        exec.spin_some();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      return done();
    };
  ASSERT_TRUE(
    spin_until(
      [&] {
        return events->get_subscription_count() > 0 &&
               node->get_service_names_and_types().count("/rosbag2_recorder/snapshot") > 0;
      })) << "the recorder was not discovered";

  mock->deliver("$aws/commands/things/robot-7/executions/s1/request/json", snapshot_command());
  bool logged = false;
  EXPECT_NO_THROW(logged = spin_until([&] {return logs.count("ERROR", "cannot submit") > 0;}));
  EXPECT_TRUE(logged) << "the failed answer was not logged";
}

// ---- list: the bag directories are walked on a thread of their own ----
namespace
{
using aws_iot_bridge::common::BagListing;

std::string list_command(const std::string & request = "{}")
{
  return payload("list", request);
}

void request_list(
  const std::shared_ptr<NiceMock<MockTransport>> & mock, const std::string & id,
  const std::string & request = "{}")
{
  mock->deliver(
    "$aws/commands/things/robot-7/executions/" + id + "/request/json", list_command(request));
}

// A walk that holds every listing until released (or cancelled).
struct HeldListings
{
  std::mutex m;
  std::vector<std::thread::id> threads;  // where each walk ran, in order
  std::atomic<bool> release{false};
  std::atomic<bool> saw_cancel{false};

  RosbagUploaderNode::ListFn fn()
  {
    return [this](const std::vector<std::string> &, const std::atomic<bool> * cancel) {
             {
               std::lock_guard<std::mutex> lock(m);
               threads.push_back(std::this_thread::get_id());
             }
             const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
             while (!release && std::chrono::steady_clock::now() < end) {
               if (cancel != nullptr && cancel->load()) {
                 saw_cancel = true;
                 break;
               }
               std::this_thread::sleep_for(std::chrono::milliseconds(10));
             }
             BagListing listing;
             listing.bags.push_back({"/bags/held.mcap", 7, "2026-11-19T14:15:51Z"});
             return listing;
           };
  }
  size_t count()
  {
    std::lock_guard<std::mutex> lock(m);
    return threads.size();
  }
};
}  // namespace

// The real walk: every bag below the directories, by the path upload takes.
TEST_F(RosbagUploaderNodeTest, ListAnswersWithTheBagsInTheBagDirectories)
{
  const std::string dir = "/tmp/aws_iot_bridge_test_list_" + std::to_string(::getpid());
  std::filesystem::create_directories(dir + "/run_1");
  std::ofstream(dir + "/run_1/bag_0.mcap", std::ios::binary) << mcap() << "DATA";
  std::ofstream(dir + "/notes.txt") << "not a bag";
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  Responses responses(mock);
  auto node = std::make_shared<RosbagUploaderNode>(mock, "robot-7", bags_in({dir}));
  rclcpp::executors::SingleThreadedExecutor exec;
  exec.add_node(node);
  std::thread spin([&exec]() {exec.spin();});

  request_list(mock, "l1");
  EXPECT_TRUE(wait_for([&] {return !responses.of("l1").empty();}, std::chrono::seconds(5)));
  exec.cancel();
  spin.join();
  const std::string response = responses.of("l1");
  EXPECT_NE(response.find("SUCCEEDED"), std::string::npos) << response;
  EXPECT_NE(response.find(dir + "/run_1/bag_0.mcap"), std::string::npos) << response;
  EXPECT_NE(response.find(R"(\"bytes\":12)"), std::string::npos) << response;
  EXPECT_EQ(response.find("notes.txt"), std::string::npos) << response;
  std::filesystem::remove_all(dir);
}

// While a walk is in progress, the executor keeps working; the walk is not on it.
TEST_F(RosbagUploaderNodeTest, ListDoesNotBlockTheExecutor)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  Responses responses(mock);
  HeldListings held;
  RosbagUploaderNode::Seams seams;
  seams.list = held.fn();
  auto node = std::make_shared<RosbagUploaderNode>(mock, "robot-7", bags_in_tmp(), seams);
  rclcpp::executors::SingleThreadedExecutor exec;
  exec.add_node(node);
  std::thread::id executor_thread;
  std::thread spin([&exec, &executor_thread]() {
      executor_thread = std::this_thread::get_id();
      exec.spin();
    });

  request_list(mock, "l1");
  ASSERT_TRUE(wait_for([&] {return held.count() == 1;}, std::chrono::seconds(5)));
  mock->deliver(
    "$aws/commands/things/robot-7/executions/e2/request/json", payload("upload", "{}"));
  EXPECT_TRUE(wait_for([&] {return !responses.of("e2").empty();}, std::chrono::seconds(5)));
  EXPECT_TRUE(responses.of("l1").empty());

  held.release = true;
  EXPECT_TRUE(wait_for([&] {return !responses.of("l1").empty();}, std::chrono::seconds(5)));
  EXPECT_NE(responses.of("l1").find("SUCCEEDED"), std::string::npos) << responses.of("l1");
  EXPECT_NE(responses.of("l1").find("/bags/held.mcap"), std::string::npos);
  exec.cancel();
  spin.join();
  EXPECT_NE(held.threads[0], executor_thread);
}

// A listing does not wait behind an upload in progress.
TEST_F(RosbagUploaderNodeTest, ListIsNotQueuedBehindAnUpload)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  Responses responses(mock);
  HeldUploads held;
  RosbagUploaderNode::Seams seams;
  seams.upload = held.fn();
  auto node = std::make_shared<RosbagUploaderNode>(mock, "robot-7", bags_in_tmp(), seams);
  rclcpp::executors::SingleThreadedExecutor exec;
  exec.add_node(node);
  std::thread spin([&exec]() {exec.spin();});
  const std::string bag = temp_bag("behind");

  request_upload(mock, "e1", bag);
  ASSERT_TRUE(wait_for([&] {return held.count() == 1;}, std::chrono::seconds(5)));
  request_list(mock, "l1");
  EXPECT_TRUE(wait_for([&] {return !responses.of("l1").empty();}, std::chrono::seconds(5)));
  EXPECT_NE(responses.of("l1").find("SUCCEEDED"), std::string::npos) << responses.of("l1");
  EXPECT_TRUE(responses.of("e1").empty());

  held.release = true;
  EXPECT_TRUE(wait_for([&] {return !responses.of("e1").empty();}, std::chrono::seconds(5)));
  exec.cancel();
  spin.join();
  std::remove(bag.c_str());
}

// A listing uploaded to S3 goes on the listing thread too, so it does not wait
// for a bag upload either.
TEST_F(RosbagUploaderNodeTest, AListingToS3IsNotQueuedBehindAnUpload)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  Responses responses(mock);
  HeldUploads held;
  RosbagUploaderNode::Seams seams;
  seams.upload = held.fn();
  seams.put = [](const std::string &, const std::string &, const std::string &,
    const std::atomic<bool> *) {
      HttpPutResult r;
      r.ok = true;
      r.http_status = 200;
      return r;
    };
  auto node = std::make_shared<RosbagUploaderNode>(mock, "robot-7", bags_in_tmp(), seams);
  rclcpp::executors::SingleThreadedExecutor exec;
  exec.add_node(node);
  std::thread spin([&exec]() {exec.spin();});
  const std::string bag = temp_bag("behind_s3");

  request_upload(mock, "e1", bag);
  ASSERT_TRUE(wait_for([&] {return held.count() == 1;}, std::chrono::seconds(5)));
  request_list(mock, "l1", std::string(R"({"response_s3_presigned_url":")") + kPutUrl + "\"}");
  EXPECT_TRUE(wait_for([&] {return !responses.of("l1").empty();}, std::chrono::seconds(5)));
  EXPECT_NE(responses.of("l1").find(R"(\"uploaded\":true)"), std::string::npos)
    << responses.of("l1");
  EXPECT_TRUE(responses.of("e1").empty());

  held.release = true;
  EXPECT_TRUE(wait_for([&] {return !responses.of("e1").empty();}, std::chrono::seconds(5)));
  exec.cancel();
  spin.join();
  std::remove(bag.c_str());
}

TEST_F(RosbagUploaderNodeTest, ListingsRunOneAtATimeInOrder)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  Responses responses(mock);
  HeldListings held;
  RosbagUploaderNode::Seams seams;
  seams.list = held.fn();
  auto node = std::make_shared<RosbagUploaderNode>(mock, "robot-7", bags_in_tmp(), seams);
  rclcpp::executors::SingleThreadedExecutor exec;
  exec.add_node(node);
  std::thread spin([&exec]() {exec.spin();});

  request_list(mock, "l1");
  request_list(mock, "l2");
  ASSERT_TRUE(wait_for([&] {return held.count() == 1;}, std::chrono::seconds(5)));
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  EXPECT_EQ(held.count(), 1u) << "a second listing started while the first was running";

  held.release = true;
  EXPECT_TRUE(wait_for([&] {return responses.order().size() == 2;}, std::chrono::seconds(5)));
  EXPECT_EQ(responses.order(), (std::vector<std::string>{"l1", "l2"}));
  exec.cancel();
  spin.join();
}

TEST_F(RosbagUploaderNodeTest, ListWithAResponseUrlUploadsTheListingAsJson)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  Responses responses(mock);
  HeldListings held;
  held.release = true;
  RosbagUploaderNode::Seams seams;
  seams.list = held.fn();
  std::mutex m;
  std::string got_url, got_body, got_ct;
  seams.put = [&](const std::string & url, const std::string & body, const std::string & ct,
    const std::atomic<bool> *) {
      std::lock_guard<std::mutex> lock(m);
      got_url = url;
      got_body = body;
      got_ct = ct;
      HttpPutResult r;
      r.ok = true;
      r.http_status = 200;
      return r;
    };
  auto node = std::make_shared<RosbagUploaderNode>(mock, "robot-7", bags_in_tmp(), seams);
  rclcpp::executors::SingleThreadedExecutor exec;
  exec.add_node(node);
  std::thread spin([&exec]() {exec.spin();});

  request_list(mock, "l1", std::string(R"({"response_s3_presigned_url":")") + kPutUrl + "\"}");
  EXPECT_TRUE(wait_for([&] {return !responses.of("l1").empty();}, std::chrono::seconds(5)));
  exec.cancel();
  spin.join();
  std::lock_guard<std::mutex> lock(m);
  EXPECT_EQ(got_url, kPutUrl);
  EXPECT_EQ(got_ct, "application/json");
  EXPECT_EQ(
    got_body,
    R"({"bags":[{"bag_path":"/bags/held.mcap","bytes":7,"modified":"2026-11-19T14:15:51Z"}],)"
    R"("truncated":false})");
  EXPECT_NE(
    responses.of("l1").find(R"(\"uploaded\":true,\"bytes\":)" + std::to_string(got_body.size())),
    std::string::npos) << responses.of("l1");
}

TEST_F(RosbagUploaderNodeTest, DestroyingTheNodeDuringAListingIsSafe)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  Responses responses(mock);
  HeldListings held;
  RosbagUploaderNode::Seams seams;
  seams.list = held.fn();
  auto node = std::make_shared<RosbagUploaderNode>(mock, "robot-7", bags_in_tmp(), seams);
  {
    rclcpp::executors::SingleThreadedExecutor exec;
    exec.add_node(node);
    std::thread spin([&exec]() {exec.spin();});
    request_list(mock, "l1");
    request_list(mock, "l2");
    ASSERT_TRUE(wait_for([&] {return held.count() == 1;}, std::chrono::seconds(5)));
    exec.cancel();
    spin.join();
  }
  const auto start = std::chrono::steady_clock::now();
  node.reset();
  EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(2));
  EXPECT_TRUE(held.saw_cancel);
  EXPECT_EQ(held.count(), 1u) << "the queued listing ran";
  EXPECT_TRUE(responses.of("l1").empty());
}

// The real execution-result limit: a listing over it is not sent but failed.
TEST_F(RosbagUploaderNodeTest, ListTooLargeForTheResultFailsWithResponseTooLarge)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  Responses responses(mock);
  RosbagUploaderNode::Seams seams;
  seams.list = [](const std::vector<std::string> &, const std::atomic<bool> *) {
      BagListing listing;
      for (int i = 0; i < 1000; ++i) {
        listing.bags.push_back(
          {"/bags/run_" + std::to_string(i) + "/bag_0.mcap", 1, "2026-11-19T14:15:51Z"});
      }
      return listing;
    };
  auto node = std::make_shared<RosbagUploaderNode>(mock, "robot-7", bags_in_tmp(), seams);
  rclcpp::executors::SingleThreadedExecutor exec;
  exec.add_node(node);
  std::thread spin([&exec]() {exec.spin();});
  request_list(mock, "l1");
  EXPECT_TRUE(wait_for([&] {return !responses.of("l1").empty();}, std::chrono::seconds(5)));
  exec.cancel();
  spin.join();
  EXPECT_NE(responses.of("l1").find("RESPONSE_TOO_LARGE"), std::string::npos)
    << responses.of("l1").substr(0, 300);
}
