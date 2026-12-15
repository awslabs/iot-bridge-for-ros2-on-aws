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

#ifndef AWS_IOT_BRIDGE__ROSBAG_UPLOADER_NODE_HPP_
#define AWS_IOT_BRIDGE__ROSBAG_UPLOADER_NODE_HPP_

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "aws_iot_bridge/common/bag_file.hpp"
#include "aws_iot_bridge/common/commands_client.hpp"
#include "aws_iot_bridge/common/executor_queue.hpp"
#include "aws_iot_bridge/common/graph_watcher.hpp"
#include "aws_iot_bridge/common/http_put.hpp"
#include "aws_iot_bridge/common/one_shot_timer.hpp"
#include "aws_iot_bridge/common/rosbag_uploader_runner.hpp"
#include "aws_iot_bridge/common/serial_worker.hpp"
#include "aws_iot_bridge/common/upload_worker.hpp"
#include "aws_iot_bridge/transport/connection_registry.hpp"
#include "aws_iot_bridge/transport/transport.hpp"
#include "rclcpp/rclcpp.hpp"
#include "rosbag2_interfaces/msg/write_split_event.hpp"
#include "rosbag2_interfaces/srv/snapshot.hpp"

namespace aws_iot_bridge
{

/// Utility node: list, snapshot and/or upload rosbag data to S3 via a presigned
/// URL, triggered by an AWS IoT Command. Offers three operations, named like
/// services of this node (`/aws_iot_bridge/rosbag_uploader/...` by default;
/// they follow a namespace remap), although they are not ROS services: they are
/// reached only from IoT Commands.
///
///   list -- lists the bag files in the bag directories, newest first, with
///     the `bag_path` that `upload` takes, their size and modification time.
///
///   snapshot_and_upload -- calls a rosbag2 recorder's ~/snapshot service and
///     uploads the bag it closed (named in the recorder's `events/write_split`).
///
///   upload -- uploads a pre-existing bag named by `bag_path`.
///
/// Command payloads:
///   { "ros_service": "/aws_iot_bridge/rosbag_uploader/list",
///     "request": { "max_bags": 100, "response_s3_presigned_url": "..." } }
///   { "ros_service": "/aws_iot_bridge/rosbag_uploader/snapshot_and_upload",
///     "request": { "s3_presigned_url": "...", "delete_after_upload": bool,
///                  "recorder_node": "/rosbag2_recorder" } }
///   { "ros_service": "/aws_iot_bridge/rosbag_uploader/upload",
///     "request": { "s3_presigned_url": "...", "bag_path": "...",
///                  "delete_after_upload": bool } }
/// `max_bags` and `response_s3_presigned_url` are optional: a listing too large
/// for the execution result fails with RESPONSE_TOO_LARGE unless it is uploaded
/// to the S3 URL. `recorder_node` is optional (default /rosbag2_recorder, the
/// name of `ros2 bag record`): a robot with another recorder, or several, names
/// the one it wants. Its client and event subscription are made when first
/// asked for, and only for a node that exists and has the snapshot service.
///
/// Upload design (shared with the services-bridge large-response path): a
/// single HTTP PUT to a presigned S3 URL, no multipart, no credential provider
/// (so it works identically standalone and under Greengrass). The URL must be an S3 one
/// (common::check_s3_presigned_url()) and the file a rosbag2 bag file in one of
/// the directories the allowlists file names (parameter `allowlists_file`, its
/// `rosbag_uploader` section's `bag_directories`; common::resolve_bag_file()),
/// so a Command cannot send other files of the robot, or send a bag elsewhere.
/// Without bag directories every operation is refused. Bags over 5 GB fail
/// cleanly (single-PUT limit). After a successful upload the local bag is
/// deleted when delete_after_upload is true (temp-file hygiene for fleets).
///
/// Threading: commands arrive on the transport thread and are handed to the
/// executor thread (ExecutorQueue, FIFO — a second command never overwrites a
/// pending one); the ~/snapshot call is async with a response callback. Uploads
/// run one at a time on a worker thread, streamed from the file, so the executor
/// (shared by every node in the process) never waits on the network; listings
/// run one at a time on a thread of their own, together with the upload of a
/// listing to S3, so a walk of a slow disk holds neither the executor nor a bag
/// upload, and a listing never waits behind one. Their results are handed back
/// to the executor, which answers the Command. Destroying the node cancels an
/// upload or listing in progress.
///
/// Routing: claims its three `ros_service` names (`<node>/list`,
/// `<node>/snapshot_and_upload`, `<node>/upload`) on the shared Commands
/// router, so it co-exists with the services bridge on one connection.
/// Component `aws_iot_bridge::RosbagUploaderNode`, node `/aws_iot_bridge/rosbag_uploader`.
///
/// What each execution uploads and how it is answered is decided by
/// common::RosbagUploaderRunner; this node connects it to the recorder's
/// snapshot service and write_split events, the CommandsClient and the upload
/// and listing workers.
class RosbagUploaderNode : public rclcpp::Node
{
public:
  /// The upload mechanism, so tests can substitute a fake uploader without a
  /// network. Runs on the worker thread; must give up when \p cancel becomes
  /// true.
  using UploadFn = std::function<common::HttpPutResult(
        const std::string & url, const std::string & path, const std::string & content_type,
        const std::atomic<bool> * cancel)>;

  /// Uploading a body held in memory (a listing's JSON), as UploadFn is for a
  /// file. Runs on the listing thread.
  using PutFn = std::function<common::HttpPutResult(
        const std::string & url, const std::string & body, const std::string & content_type,
        const std::atomic<bool> * cancel)>;

  /// The walk of the bag directories, so tests can hold it. Runs on the listing
  /// thread; may give up when \p cancel becomes true.
  using ListFn = std::function<common::BagListing(
        const std::vector<std::string> & bag_directories, const std::atomic<bool> * cancel)>;

  /// Component constructor: waits for the process's shared connection.
  explicit RosbagUploaderNode(const rclcpp::NodeOptions & options = rclcpp::NodeOptions());

  /// What a test replaces; what is left empty is the production behaviour.
  struct Seams
  {
    UploadFn upload;  ///< default: common::http_put_file
    PutFn put;  ///< default: common::http_put
    ListFn list;  ///< default: common::list_bag_files()
  };

  /// Constructor that takes the transport and thing name directly, with
  /// \p seams; the component constructor takes them from the process's shared
  /// connection.
  RosbagUploaderNode(
    transport::Transport::SharedPtr transport,
    const std::string & thing_name,
    const rclcpp::NodeOptions & options = rclcpp::NodeOptions(),
    Seams seams = Seams());

  ~RosbagUploaderNode() override;

private:
  /// What the public constructors delegate to.
  RosbagUploaderNode(
    const transport::Connection & connection, const rclcpp::NodeOptions & options,
    Seams seams);

  // What a job on the listing thread gives: a walk's listing, or the result of
  // uploading a listing.
  struct ListingWork
  {
    common::BagListing listing;
    common::HttpPutResult put;
  };
  static std::unique_ptr<common::SerialWorker<ListingWork>> make_listing_worker(
    common::ExecutorQueue::SharedPtr queue);

  void init(const transport::Connection & connection);
  // Reads bag_directories_ from the allowlists file and logs what it found.
  void read_bag_directories();
  // Runner effects.
  // A recorder's client and event subscription.
  struct Recorder
  {
    rclcpp::Client<rosbag2_interfaces::srv::Snapshot>::SharedPtr client;
    rclcpp::Subscription<rosbag2_interfaces::msg::WriteSplitEvent>::SharedPtr split_sub;
  };
  /// Makes the recorder's snapshot client and write_split subscription; returns
  /// why they could not be made, or "".
  std::string add_recorder(const std::string & recorder);
  std::string prepare_recorder(const std::string & recorder);
  void send_snapshot(const std::string & execution_id, const std::string & recorder);
  // Tick the runner at its next deadline.
  void schedule();
  void upload(const std::string & execution_id, const std::string & url, const std::string & path);
  void list_bags(const std::string & execution_id);
  void upload_json(
    const std::string & execution_id, const std::string & url, const std::string & json);

  transport::Transport::SharedPtr transport_;
  std::string thing_name_;
  UploadFn upload_fn_;
  PutFn put_fn_;
  ListFn list_fn_;
  std::vector<std::string> bag_directories_;  // where the files it may upload are

  common::ExecutorQueue::SharedPtr queue_;
  std::unique_ptr<common::CommandsClient> commands_;
  std::unique_ptr<common::RosbagUploaderRunner> runner_;
  std::map<std::string, Recorder> recorders_;  // by node name
  std::unique_ptr<common::OneShotTimer> snapshot_timer_;  // a snapshot's timeout

  std::unique_ptr<common::UploadWorker> uploads_;  // one at a time, off the executor
  // Walks and listing uploads, one at a time, off the executor, apart from the
  // bag uploads.
  std::unique_ptr<common::SerialWorker<ListingWork>> listings_;
  std::unique_ptr<common::GraphWatcher> graph_watcher_;  // last: stopped first
};

}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__ROSBAG_UPLOADER_NODE_HPP_
