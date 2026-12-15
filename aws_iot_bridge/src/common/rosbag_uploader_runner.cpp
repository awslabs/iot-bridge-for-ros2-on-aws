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

#include "aws_iot_bridge/common/rosbag_uploader_runner.hpp"

#include <algorithm>
#include <set>
#include <string>
#include <utility>

#include "aws_iot_bridge/common/json_util.hpp"
#include "aws_iot_bridge/common/ros_names.hpp"
#include "aws_iot_bridge/common/s3_presigned_url.hpp"
#include "json/json.h"

namespace aws_iot_bridge
{
namespace common
{

std::set<std::string> RosbagUploaderRunner::service_names(const std::string & node_name)
{
  return {node_name + "/upload", node_name + "/snapshot_and_upload", node_name + "/list"};
}

RosbagUploaderRunner::Request RosbagUploaderRunner::parse_request(
  const std::string & node_name, const std::string & payload)
{
  Request r;
  Json::Value doc;
  std::string error;
  if (!parse_json(payload, doc, error) || !doc.isObject()) {
    r.parse_error = "invalid JSON payload";
    return r;
  }
  std::string unexpected = unexpected_key(doc, {"ros_service", "request"});
  if (!unexpected.empty()) {
    r.parse_error = "unexpected key '" + unexpected + "'";
    return r;
  }
  const std::string service = doc["ros_service"].isString() ? doc["ros_service"].asString() : "";
  if (service == node_name + "/upload") {
    r.operation = Operation::Upload;
  } else if (service == node_name + "/snapshot_and_upload") {
    r.operation = Operation::SnapshotAndUpload;
  } else if (service == node_name + "/list") {
    r.operation = Operation::List;
  } else {
    r.parse_error = "'ros_service' must be " + node_name + "/upload, " + node_name +
      "/snapshot_and_upload or " + node_name + "/list";
    return r;
  }
  if (doc.isMember("request") && !doc["request"].isObject()) {
    r.parse_error = "'request' must be an object";
    return r;
  }
  const Json::Value & root = doc["request"];
  switch (r.operation) {
    case Operation::Upload:
      unexpected = unexpected_key(root, {"s3_presigned_url", "bag_path", "delete_after_upload"});
      break;
    case Operation::SnapshotAndUpload:
      unexpected =
        unexpected_key(root, {"s3_presigned_url", "recorder_node", "delete_after_upload"});
      break;
    case Operation::List:
      unexpected = unexpected_key(root, {"max_bags", "response_s3_presigned_url"});
      break;
  }
  if (!unexpected.empty()) {
    r.parse_error = "unexpected request field '" + unexpected + "'";
    return r;
  }
  for (const char * field :
    {"s3_presigned_url", "bag_path", "recorder_node", "response_s3_presigned_url"})
  {
    if (root.isMember(field) && !root[field].isString()) {
      r.parse_error = std::string("'") + field + "' must be a string";
      return r;
    }
  }
  if (root.isMember("delete_after_upload") && !root["delete_after_upload"].isBool()) {
    r.parse_error = "'delete_after_upload' must be a boolean";
    return r;
  }
  if (root.isMember("max_bags") &&
    (!root["max_bags"].isInt64() || root["max_bags"].asInt64() <= 0))
  {
    r.parse_error = "'max_bags' must be a positive integer";
    return r;
  }

  if (r.operation == Operation::List) {
    r.max_bags = root.isMember("max_bags") ?
      static_cast<size_t>(root["max_bags"].asInt64()) : 0;
    if (root.isMember("response_s3_presigned_url")) {
      r.response_s3_presigned_url = root["response_s3_presigned_url"].asString();
      const std::string url_error = check_s3_presigned_url(r.response_s3_presigned_url);
      if (!url_error.empty()) {
        r.parse_error = "'response_s3_presigned_url': " + url_error;
        return r;
      }
    }
    r.valid = true;
    return r;
  }

  r.s3_presigned_url = root.get("s3_presigned_url", "").asString();
  r.bag_path = root.get("bag_path", "").asString();
  r.recorder_node = root.get("recorder_node", kDefaultRecorder).asString();
  r.delete_after_upload = root.get("delete_after_upload", false).asBool();

  if (r.s3_presigned_url.empty()) {
    r.parse_error = "missing s3_presigned_url";
    return r;
  }
  const std::string url_error = check_s3_presigned_url(r.s3_presigned_url);
  if (!url_error.empty()) {
    r.parse_error = "'s3_presigned_url': " + url_error;
    return r;
  }
  if (!is_absolute_ros_name(r.recorder_node)) {
    r.parse_error = "'recorder_node' must be an absolute ROS node name, like /rosbag2_recorder";
    return r;
  }
  if (r.operation == Operation::Upload && r.bag_path.empty()) {
    r.parse_error = "upload requires bag_path";
    return r;
  }
  r.valid = true;
  return r;
}

RosbagUploaderRunner::RosbagUploaderRunner(Effects effects, std::string node_name)
: effects_(std::move(effects)), node_name_(std::move(node_name))
{
}

void RosbagUploaderRunner::received(
  const std::string & execution_id, const std::string & payload, Clock::time_point now)
{
  const Request req = parse_request(node_name_, payload);
  if (!req.valid) {
    effects_.fail(execution_id, "INVALID_REQUEST", req.parse_error);
    return;
  }
  if (!effects_.has_bag_directories()) {
    effects_.fail(execution_id, "INVALID_REQUEST", kNoBagDirectories);
    return;
  }
  if (req.operation == Operation::Upload) {
    start_upload(execution_id, req.bag_path, req, true);
    return;
  }
  if (req.operation == Operation::List) {
    listings_[execution_id] = req;
    effects_.list_bags(execution_id);
    return;
  }
  if (snapshot_) {
    effects_.fail(execution_id, "SNAPSHOT_BUSY", "another snapshot_and_upload is in progress");
    return;
  }
  const std::string error = effects_.prepare_recorder(req.recorder_node);
  if (!error.empty()) {
    effects_.fail(execution_id, "SNAPSHOT_FAILED", error);
    return;
  }
  snapshot_ = Snapshot{execution_id, req, false, false, "", now + kRecorderTimeout};
  try_send_snapshot(now);
}

void RosbagUploaderRunner::recorder_changed(Clock::time_point now)
{
  try_send_snapshot(now);
}

void RosbagUploaderRunner::try_send_snapshot(Clock::time_point now)
{
  if (!snapshot_ || snapshot_->sent || !effects_.recorder_ready(snapshot_->req.recorder_node)) {
    return;
  }
  snapshot_->sent = true;
  snapshot_->deadline = now + kSplitEventTimeout;
  effects_.send_snapshot(snapshot_->execution_id, snapshot_->req.recorder_node);
}

void RosbagUploaderRunner::snapshot_done(
  const std::string & execution_id, bool success, Clock::time_point now)
{
  if (!snapshot_ || snapshot_->execution_id != execution_id) {
    return;  // already timed out
  }
  if (!success) {
    snapshot_.reset();
    effects_.fail(execution_id, "SNAPSHOT_FAILED", "recorder reported snapshot failure");
    return;
  }
  snapshot_->response_ok = true;
  snapshot_->deadline = now + kSplitEventTimeout;
  try_finish_snapshot();
}

void RosbagUploaderRunner::write_split(
  const std::string & node_name, const std::string & closed_file)
{
  if (!snapshot_ || !snapshot_->sent || node_name != snapshot_->req.recorder_node ||
    closed_file.empty())
  {
    return;
  }
  snapshot_->closed_file = closed_file;
  try_finish_snapshot();
}

void RosbagUploaderRunner::try_finish_snapshot()
{
  if (!snapshot_->response_ok || snapshot_->closed_file.empty()) {
    return;
  }
  const Snapshot done = std::move(*snapshot_);
  snapshot_.reset();
  start_upload(done.execution_id, done.closed_file, done.req, false);
}

std::optional<RosbagUploaderRunner::Clock::time_point> RosbagUploaderRunner::next_deadline() const
{
  if (!snapshot_) {
    return std::nullopt;
  }
  return snapshot_->deadline;
}

void RosbagUploaderRunner::tick(Clock::time_point now)
{
  if (!snapshot_ || now < snapshot_->deadline) {
    return;
  }
  const std::string id = snapshot_->execution_id;
  const std::string recorder = snapshot_->req.recorder_node;
  const bool sent = snapshot_->sent;
  const bool got_response = snapshot_->response_ok;
  snapshot_.reset();
  effects_.fail(
    id, "SNAPSHOT_FAILED",
    !sent ?
    "recorder " + recorder + " is not ready: its snapshot service or its write_split events "
    "were not found" :
    got_response ?
    "snapshot succeeded but the recorder published no write_split event naming the bag" :
    "no response from " + recorder + "/snapshot");
}

void RosbagUploaderRunner::start_upload(
  const std::string & execution_id, const std::string & bag_path, const Request & req,
  bool from_request)
{
  std::string resolved;
  int64_t size = 0;
  bool not_a_bag = false;
  const std::string error = effects_.resolve_bag(bag_path, resolved, size, not_a_bag);
  if (!error.empty()) {
    if (from_request) {
      effects_.fail(execution_id, "INVALID_REQUEST", kNotAnAllowedBag);
    } else {
      effects_.fail(execution_id, not_a_bag ? "INVALID_REQUEST" : "UPLOAD_FAILED", error);
    }
    return;
  }
  if (size > kMaxUploadBytes) {
    effects_.fail(
      execution_id, "UPLOAD_FAILED",
      "bag exceeds 5 GB single-PUT limit (" + std::to_string(size) + " bytes)");
    return;
  }
  uploads_[execution_id] = Upload{bag_path, resolved, req.delete_after_upload};
  effects_.upload(execution_id, req.s3_presigned_url, resolved);
}

void RosbagUploaderRunner::upload_done(
  const std::string & execution_id, const HttpPutResult & result)
{
  const std::string failure = result.error.empty() ?
    ("upload failed with HTTP status " + std::to_string(result.http_status)) : result.error;
  const auto listing = listing_uploads_.find(execution_id);
  if (listing != listing_uploads_.end()) {
    const ListingUpload done = listing->second;
    listing_uploads_.erase(listing);
    if (!result.ok) {
      effects_.fail(execution_id, "UPLOAD_FAILED", failure);
      return;
    }
    effects_.respond(
      execution_id, "{\"uploaded\":true,\"bytes\":" + std::to_string(done.bytes) + "}");
    effects_.info(
      "command execution " + execution_id + " SUCCEEDED: uploaded a listing of " +
      std::to_string(done.bags) + " bags (" + std::to_string(done.bytes) + " bytes)");
    return;
  }
  const auto it = uploads_.find(execution_id);
  if (it == uploads_.end()) {
    return;
  }
  const Upload upload = std::move(it->second);
  uploads_.erase(it);
  if (!result.ok) {
    effects_.fail(execution_id, "UPLOAD_FAILED", failure);
    return;
  }
  if (upload.delete_after_upload) {
    effects_.remove_file(upload.resolved);
  }
  Json::Value reply(Json::objectValue);
  reply["bag_path"] = upload.bag_path;
  reply["uploaded"] = true;
  const std::string json = dump_json(reply);
  effects_.respond(execution_id, json);
  effects_.info("command execution " + execution_id + " SUCCEEDED: " + json);
}

void RosbagUploaderRunner::list_done(const std::string & execution_id, const BagListing & listing)
{
  const auto it = listings_.find(execution_id);
  if (it == listings_.end()) {
    return;
  }
  const Request req = std::move(it->second);
  listings_.erase(it);
  if (!listing.error.empty()) {
    effects_.fail(execution_id, "BRIDGE_ERROR", "cannot list the bags: " + listing.error);
    return;
  }
  // Bags left out, by the walk's cap or by max_bags, make the listing truncated.
  const size_t count = req.max_bags == 0 ?
    listing.bags.size() : std::min(listing.bags.size(), req.max_bags);
  Json::Value bags(Json::arrayValue);
  for (size_t i = 0; i < count; ++i) {
    Json::Value bag(Json::objectValue);
    bag["bag_path"] = listing.bags[i].bag_path;
    bag["bytes"] = static_cast<Json::Int64>(listing.bags[i].bytes);
    bag["modified"] = listing.bags[i].modified;
    bags.append(bag);
  }
  const bool truncated = listing.truncated || count < listing.bags.size();
  Json::Value reply(Json::objectValue);
  reply["bags"] = bags;
  reply["truncated"] = truncated;
  const std::string json = dump_json(reply);
  const std::string listed =
    std::to_string(count) + " bags" + (truncated ? " (truncated)" : "");
  if (!req.response_s3_presigned_url.empty()) {
    listing_uploads_[execution_id] = ListingUpload{count, json.size()};
    effects_.upload_json(execution_id, req.response_s3_presigned_url, json);
    return;
  }
  if (!effects_.respond(execution_id, json)) {
    effects_.fail(
      execution_id, "RESPONSE_TOO_LARGE", "the listing of " + listed + " is " +
      std::to_string(json.size()) + " bytes of JSON, too large for the execution result; "
      "ask for fewer with max_bags, or supply response_s3_presigned_url for the S3 return path");
    return;
  }
  effects_.info("command execution " + execution_id + " SUCCEEDED: listed " + listed);
}

}  // namespace common
}  // namespace aws_iot_bridge
