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

#ifndef AWS_IOT_BRIDGE__COMMON__ROSBAG_UPLOADER_RUNNER_HPP_
#define AWS_IOT_BRIDGE__COMMON__ROSBAG_UPLOADER_RUNNER_HPP_

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>

#include "aws_iot_bridge/common/bag_file.hpp"
#include "aws_iot_bridge/common/http_put.hpp"

namespace aws_iot_bridge
{
namespace common
{

/// Runs the rosbag uploader's IoT Commands: decides what each execution
/// uploads, when, and how it is answered. It does not touch ROS, files or the
/// network itself: the node feeds it events, and it acts through Effects.
/// Times are passed in, never read.
///
/// An execution's payload is `{"ros_service": ..., "request": {...}}`, like a
/// ROS service call's, although no such ROS service exists: `ros_service` is
/// `<node>/upload`, `<node>/snapshot_and_upload` or `<node>/list`
/// (service_names()), where `<node>` is the uploader's own node name. `list`
/// lists the bag files in the uploader's bag_directories (the node walks them,
/// in Effects::list_bags), newest first, with the paths `upload` takes; the
/// request's `max_bags` keeps only the newest that many. The listing is the
/// result, or, if the request gives `response_s3_presigned_url`, it is uploaded
/// there and the result says so (`{"uploaded": true, "bytes": n}`). `upload`
/// uploads the bag named by the request's `bag_path`. `snapshot_and_upload`
/// asks the recorder (`recorder_node`, default kDefaultRecorder) for a
/// snapshot, which closes the current bag; the recorder names the closed file
/// in a write_split event, and that file is uploaded. The recorder's snapshot
/// service must be up, and its events receivable, within kRecorderTimeout
/// before the request is sent. The snapshot response and the event may come in
/// either order; both must come within kSplitEventTimeout (the event counted
/// from the response). One snapshot at a time.
///
/// `upload` and `snapshot_and_upload` upload only to a presigned S3 URL
/// (`s3_presigned_url`, see check_s3_presigned_url()), and only a rosbag2 bag
/// file in the uploader's bag_directories (the node decides what that is, in
/// Effects::resolve_bag). With no bag_directories, every operation is refused
/// before anything is done. A `bag_path` that is refused, for any reason (not
/// there, outside the directories, not a bag), gets one answer,
/// kNotAnAllowedBag, so a Command cannot learn what other files the robot has.
/// A bag over kMaxUploadBytes is not uploaded; after a successful upload the
/// bag is removed if the request asked for it (`delete_after_upload`). Failures
/// are reported with a code: INVALID_REQUEST, SNAPSHOT_BUSY, SNAPSHOT_FAILED,
/// UPLOAD_FAILED, RESPONSE_TOO_LARGE (a listing too large for the execution
/// result), BRIDGE_ERROR (a listing that could not be made).
class RosbagUploaderRunner
{
public:
  /// Single-PUT ceiling for S3 PutObject (5 GiB).
  static constexpr int64_t kMaxUploadBytes = 5LL * 1024 * 1024 * 1024;
  static constexpr std::chrono::seconds kSplitEventTimeout{10};
  static constexpr std::chrono::seconds kRecorderTimeout{10};
  /// The node name of `ros2 bag record`, used when a request names no recorder.
  static constexpr const char * kDefaultRecorder = "/rosbag2_recorder";
  /// The reason given for every `bag_path` that is refused (INVALID_REQUEST).
  static constexpr const char * kNotAnAllowedBag = "bag_path is not an allowed bag file";
  /// The reason given when the uploader has no bag_directories (INVALID_REQUEST).
  static constexpr const char * kNoBagDirectories =
    "the rosbag uploader has no bag_directories, so it uploads nothing";

  enum class Operation {Upload, SnapshotAndUpload, List};

  /// A parsed command payload.
  struct Request
  {
    Operation operation = Operation::Upload;
    std::string s3_presigned_url;  ///< upload and snapshot_and_upload
    std::string bag_path;       ///< upload only
    std::string recorder_node = kDefaultRecorder;  ///< snapshot_and_upload only
    bool delete_after_upload = false;
    size_t max_bags = 0;        ///< list only; 0: all
    std::string response_s3_presigned_url;  ///< list only; "": the listing is the result
    bool valid = false;
    std::string parse_error;    ///< populated when !valid
  };

  /// The `ros_service` names that reach the uploader whose node name is
  /// \p node_name: `<node_name>/upload`, `<node_name>/snapshot_and_upload` and
  /// `<node_name>/list`.
  static std::set<std::string> service_names(const std::string & node_name);

  /// Parse a command payload into a Request, for the uploader whose node name
  /// is \p node_name.
  static Request parse_request(const std::string & node_name, const std::string & payload);

  /// How the runner acts on the world (the node supplies these).
  struct Effects
  {
    /// Get ready to use the recorder \p recorder_node (a ROS node name).
    /// \returns "" or why not (e.g. there is no such node).
    std::function<std::string(const std::string & recorder_node)> prepare_recorder;
    /// The recorder's snapshot service is up and its write_split events can be
    /// received.
    std::function<bool(const std::string & recorder_node)> recorder_ready;
    /// Call the recorder's snapshot service; answer with snapshot_done().
    std::function<void(
        const std::string & execution_id, const std::string & recorder_node)> send_snapshot;
    /// The uploader has at least one bag directory.
    std::function<bool()> has_bag_directories;
    /// Checks that \p path is a rosbag2 bag file in the bag directories that
    /// can be read and gives its real path in \p resolved (symbolic links and
    /// `..` followed) and its size in \p size. \returns "" or why not;
    /// \p not_a_bag is set if the reason is that it is not an allowed bag file
    /// rather than an I/O error.
    std::function<std::string(
        const std::string & path, std::string & resolved, int64_t & size,
        bool & not_a_bag)> resolve_bag;
    /// Upload \p path to \p url off the executor; answer with upload_done().
    std::function<void(
        const std::string & execution_id, const std::string & url,
        const std::string & path)> upload;
    /// List the bag files in the bag directories (list_bag_files()) off the
    /// executor, one listing at a time in the order asked; answer with
    /// list_done().
    std::function<void(const std::string & execution_id)> list_bags;
    /// Upload \p json to \p url (content type application/json) off the
    /// executor; answer with upload_done().
    std::function<void(
        const std::string & execution_id, const std::string & url,
        const std::string & json)> upload_json;
    std::function<void(const std::string & path)> remove_file;
    /// Answer SUCCEEDED with \p result_json. \returns false, sending nothing,
    /// if it is too large for an execution result.
    std::function<bool(const std::string & execution_id, const std::string & result_json)> respond;
    std::function<void(
        const std::string & execution_id, const std::string & code,
        const std::string & reason)> fail;
    /// Log \p message (INFO). Never given a URL or a whole result.
    std::function<void(const std::string & message)> info;
  };

  using Clock = std::chrono::steady_clock;

  /// \p node_name: the uploader's own node name (see service_names()).
  RosbagUploaderRunner(Effects effects, std::string node_name);

  // ---- Events ----
  void received(
    const std::string & execution_id, const std::string & payload,
    Clock::time_point now);
  /// A recorder may have become ready (the ROS graph changed): sends a
  /// snapshot request that was waiting for it.
  void recorder_changed(Clock::time_point now);
  /// The recorder answered the snapshot request sent for \p execution_id.
  void snapshot_done(const std::string & execution_id, bool success, Clock::time_point now);
  /// A recorder's write_split event.
  void write_split(const std::string & node_name, const std::string & closed_file);
  /// Times out a snapshot whose deadline has passed.
  void tick(Clock::time_point now);
  /// When tick() next has something to do (the owner ticks it then), if anything.
  std::optional<Clock::time_point> next_deadline() const;
  /// An upload started by Effects::upload or Effects::upload_json ended.
  void upload_done(const std::string & execution_id, const HttpPutResult & result);
  /// The listing started by Effects::list_bags is ready.
  void list_done(const std::string & execution_id, const BagListing & listing);

private:
  struct Snapshot
  {
    std::string execution_id;
    Request req;
    bool sent = false;  ///< the request is with the recorder
    bool response_ok = false;
    std::string closed_file;
    Clock::time_point deadline;
  };
  struct Upload
  {
    std::string bag_path;  ///< as the request gave it
    std::string resolved;  ///< the real path, which is what is uploaded and removed
    bool delete_after_upload = false;
  };
  struct ListingUpload
  {
    size_t bags = 0;   ///< how many the listing holds
    size_t bytes = 0;  ///< the size of its JSON
  };

  void try_send_snapshot(Clock::time_point now);
  void try_finish_snapshot();
  /// \p from_request: \p bag_path is the request's (answered with
  /// kNotAnAllowedBag if refused), not the recorder's.
  void start_upload(
    const std::string & execution_id, const std::string & bag_path, const Request & req,
    bool from_request);

  Effects effects_;
  std::string node_name_;
  std::optional<Snapshot> snapshot_;       // the one in progress
  std::map<std::string, Upload> uploads_;  // by execution id
  std::map<std::string, Request> listings_;  // being made, by execution id
  std::map<std::string, ListingUpload> listing_uploads_;  // being uploaded, by execution id
};

}  // namespace common
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__COMMON__ROSBAG_UPLOADER_RUNNER_HPP_
