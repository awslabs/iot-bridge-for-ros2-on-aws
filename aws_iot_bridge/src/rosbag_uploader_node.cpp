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

#include "aws_iot_bridge/rosbag_uploader_node.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "aws_iot_bridge/common/allowlists_file.hpp"
#include "aws_iot_bridge/common/parameter_descriptors.hpp"
#include "aws_iot_bridge/common/bag_file.hpp"
#include "aws_iot_bridge/common/guarded.hpp"
#include "aws_iot_bridge/node_names.hpp"

namespace aws_iot_bridge
{

using common::RosbagUploaderRunner;

namespace
{
// rosbag2 publishes events/write_split relative to the recorder's namespace.
std::string split_event_topic(const std::string & recorder_fqn)
{
  const auto slash = recorder_fqn.rfind('/');
  return recorder_fqn.substr(0, slash == 0 ? 0 : slash) + "/events/write_split";
}

common::BagListing list_all_bag_files(
  const std::vector<std::string> & bag_directories, const std::atomic<bool> * cancel)
{
  return common::list_bag_files(bag_directories, common::kMaxListedBags, cancel);
}
}  // namespace

// A job that throws gives the reason, as a walk's error or an upload's.
std::unique_ptr<common::SerialWorker<RosbagUploaderNode::ListingWork>>
RosbagUploaderNode::make_listing_worker(common::ExecutorQueue::SharedPtr queue)
{
  return std::make_unique<common::SerialWorker<ListingWork>>(
    std::move(queue), [](const std::string & what) {
      ListingWork work;
      work.listing.error = what;
      work.put.error = "upload failed: " + what;
      return work;
    });
}

RosbagUploaderNode::RosbagUploaderNode(const rclcpp::NodeOptions & options)
: RosbagUploaderNode(transport::ConnectionRegistry::require(), options, Seams())
{
}

RosbagUploaderNode::RosbagUploaderNode(
  transport::Transport::SharedPtr transport,
  const std::string & thing_name,
  const rclcpp::NodeOptions & options, Seams seams)
: RosbagUploaderNode(
    transport::Connection{std::move(transport), thing_name}, options, std::move(seams))
{
}

RosbagUploaderNode::RosbagUploaderNode(
  const transport::Connection & connection, const rclcpp::NodeOptions & options, Seams seams)
: rclcpp::Node("rosbag_uploader", kNodeNamespace, options),
  upload_fn_(seams.upload ? std::move(seams.upload) : UploadFn(common::http_put_file)),
  put_fn_(seams.put ? std::move(seams.put) : PutFn(common::http_put)),
  list_fn_(seams.list ? std::move(seams.list) : ListFn(list_all_bag_files))
{
  queue_ = std::make_shared<common::ExecutorQueue>(this);
  uploads_ = std::make_unique<common::UploadWorker>(queue_);
  listings_ = make_listing_worker(queue_);
  init(connection);
}

RosbagUploaderNode::~RosbagUploaderNode()
{
  commands_.reset();  // deregister from the router before members go away
  listings_.reset();  // stops a listing in progress
  uploads_.reset();   // cancels an upload in progress
}

void RosbagUploaderNode::init(const transport::Connection & connection)
{
  transport_ = connection.transport;
  thing_name_ = connection.thing_name;
  read_bag_directories();
  commands_ = std::make_unique<common::CommandsClient>(transport_, thing_name_, get_logger());

  RosbagUploaderRunner::Effects effects;
  effects.prepare_recorder = [this](const std::string & recorder) {
      return prepare_recorder(recorder);
    };
  effects.recorder_ready = [this](const std::string & recorder) {
      const auto it = recorders_.find(recorder);
      // The event publisher must be matched too: events are not kept for a late
      // subscriber.
      return it != recorders_.end() && it->second.client->service_is_ready() &&
             it->second.split_sub->get_publisher_count() > 0;
    };
  effects.send_snapshot = [this](const std::string & id, const std::string & recorder) {
      send_snapshot(id, recorder);
    };
  effects.has_bag_directories = [this]() {return !bag_directories_.empty();};
  effects.resolve_bag = [this](const std::string & path, std::string & resolved, int64_t & size,
    bool & not_a_bag) {
      const std::string error =
        common::resolve_bag_file(path, bag_directories_, resolved, size, not_a_bag);
      if (!error.empty()) {
        // The whole reason stays on the robot; a refused bag_path is answered
        // without it.
        RCLCPP_WARN(get_logger(), "bag file refused: %s", error.c_str());
      }
      return error;
    };
  effects.upload = [this](const std::string & id, const std::string & url,
    const std::string & path) {
      RCLCPP_INFO(
        get_logger(), "command execution %s: uploading %s to S3", id.c_str(), path.c_str());
      upload(id, url, path);
    };
  effects.list_bags = [this](const std::string & id) {
      RCLCPP_INFO(
        get_logger(), "command execution %s: listing the bags in bag_directories", id.c_str());
      list_bags(id);
    };
  effects.upload_json = [this](const std::string & id, const std::string & url,
    const std::string & json) {
      upload_json(id, url, json);
    };
  effects.remove_file = [](const std::string & path) {std::remove(path.c_str());};
  effects.respond = [this](const std::string & id, const std::string & json) {
      return commands_->respond(id, json);
    };
  effects.fail = [this](const std::string & id, const std::string & code, const std::string & why) {
      commands_->fail(id, code, why);
    };
  effects.info = [this](const std::string & message) {
      RCLCPP_INFO(get_logger(), "%s", message.c_str());
    };
  runner_ = std::make_unique<RosbagUploaderRunner>(std::move(effects), get_fully_qualified_name());

  // The default recorder is set up now, so that it is discovered by the time of
  // the first snapshot; others when a request names them.
  const std::string error = add_recorder(RosbagUploaderRunner::kDefaultRecorder);
  if (!error.empty()) {
    RCLCPP_WARN(get_logger(), "%s", error.c_str());
  }
  snapshot_timer_ = std::make_unique<common::OneShotTimer>(
    this, [this]() {
      runner_->tick(std::chrono::steady_clock::now());
      schedule();
    });

  commands_->claim(RosbagUploaderRunner::service_names(get_fully_qualified_name()));
  // Commands arrive on the transport thread; run them on the executor.
  std::weak_ptr<common::ExecutorQueue> weak_queue = queue_;
  commands_->on_command(
    [this, weak_queue](const std::string & id, const std::string & payload) {
      if (auto q = weak_queue.lock()) {
        q->post(
          [this, id, payload]() {
            runner_->received(id, payload, std::chrono::steady_clock::now());
            schedule();
          });
      }
    });
  commands_->subscribe();
  // A recorder that is not ready yet is waited for until the graph shows it.
  graph_watcher_ = std::make_unique<common::GraphWatcher>(
    this, queue_, [this]() {
      runner_->recorder_changed(std::chrono::steady_clock::now());
      schedule();
    });
}

void RosbagUploaderNode::read_bag_directories()
{
  const std::string allowlists_file = declare_parameter<std::string>(
    "allowlists_file", "", common::read_at_start("the allowlists file, read at start"));
  std::string error;
  if (!allowlists_file.empty()) {
    bag_directories_ = common::read_bag_directories(allowlists_file, &error);
  }
  if (!error.empty()) {
    RCLCPP_ERROR(
      get_logger(), "%s; no bag_directories, so list, upload and snapshot_and_upload are "
      "refused", error.c_str());
  } else if (bag_directories_.empty()) {
    RCLCPP_INFO(
      get_logger(), "no bag_directories in the allowlists file, so list, upload and "
      "snapshot_and_upload are refused");
  } else {
    std::string list;
    for (const std::string & directory : bag_directories_) {
      list += (list.empty() ? "" : ", ") + directory;
    }
    RCLCPP_INFO(get_logger(), "bag_directories: %s", list.c_str());
  }
}

std::string RosbagUploaderNode::add_recorder(const std::string & recorder)
{
  Recorder entry;
  try {
    entry.client = create_client<rosbag2_interfaces::srv::Snapshot>(recorder + "/snapshot");
    // A snapshot closes the current bag and opens a new (empty) one; the recorder
    // names the closed file in its write_split event. That is the file to upload.
    entry.split_sub = create_subscription<rosbag2_interfaces::msg::WriteSplitEvent>(
      split_event_topic(recorder), rclcpp::QoS(10),
      [this](const rosbag2_interfaces::msg::WriteSplitEvent & e) {
        common::guarded(
          get_logger(), "a write_split event", [&] {
            runner_->write_split(e.node_name, e.closed_file);
            schedule();
          });
      });
  } catch (const std::exception & e) {
    // E.g. the DDS security permissions deny them. Tried again when a Command
    // names the recorder.
    return "cannot create the snapshot client of " + recorder + ": " + e.what();
  }
  recorders_[recorder] = std::move(entry);
  return "";
}

std::string RosbagUploaderNode::prepare_recorder(const std::string & recorder)
{
  if (recorders_.count(recorder) != 0) {
    return "";
  }
  // The name comes from a Command: only a node that is there, with a snapshot
  // service, gets a client and a subscription, so what the bridge holds is
  // bounded by the nodes that exist.
  const size_t slash = recorder.rfind('/');
  const std::string node_namespace = slash == 0 ? "/" : recorder.substr(0, slash);
  try {
    const auto services = get_service_names_and_types_by_node(
      recorder.substr(slash + 1), node_namespace);
    const auto snapshot = services.find(recorder + "/snapshot");
    if (snapshot == services.end() ||
      std::find(
        snapshot->second.begin(), snapshot->second.end(),
        "rosbag2_interfaces/srv/Snapshot") == snapshot->second.end())
    {
      return "node " + recorder + " has no rosbag2_interfaces/srv/Snapshot service " +
             recorder + "/snapshot";
    }
  } catch (const std::exception &) {
    return "there is no ROS node " + recorder;
  }
  return add_recorder(recorder);
}

void RosbagUploaderNode::send_snapshot(
  const std::string & execution_id, const std::string & recorder)
{
  auto request = std::make_shared<rosbag2_interfaces::srv::Snapshot::Request>();
  recorders_.at(recorder).client->async_send_request(
    request,
    [this, execution_id](rclcpp::Client<rosbag2_interfaces::srv::Snapshot>::SharedFuture future) {
      common::guarded(
        get_logger(), "a snapshot response", [&] {
          runner_->snapshot_done(
            execution_id, future.get()->success, std::chrono::steady_clock::now());
          schedule();
        });
    });
}

void RosbagUploaderNode::schedule()
{
  if (const auto due = runner_->next_deadline()) {
    snapshot_timer_->run_at(*due);
  } else {
    snapshot_timer_->cancel();
  }
}

void RosbagUploaderNode::upload(
  const std::string & execution_id, const std::string & url, const std::string & path)
{
  uploads_->submit(
    [this, url, path](const std::atomic<bool> & cancel) {
      return upload_fn_(url, path, "application/octet-stream", &cancel);
    },
    [this, execution_id](const common::HttpPutResult & result) {
      runner_->upload_done(execution_id, result);
    });
}

void RosbagUploaderNode::list_bags(const std::string & execution_id)
{
  listings_->submit(
    [fn = list_fn_, directories = bag_directories_](const std::atomic<bool> & cancel) {
      ListingWork work;
      work.listing = fn(directories, &cancel);
      return work;
    },
    [this, execution_id](const ListingWork & work) {
      runner_->list_done(execution_id, work.listing);
    });
}

void RosbagUploaderNode::upload_json(
  const std::string & execution_id, const std::string & url, const std::string & json)
{
  // On the listing thread, after the walk: a listing never waits behind a bag
  // upload.
  listings_->submit(
    [fn = put_fn_, url, json](const std::atomic<bool> & cancel) {
      ListingWork work;
      work.put = fn(url, json, "application/json", &cancel);
      return work;
    },
    [this, execution_id](const ListingWork & work) {
      runner_->upload_done(execution_id, work.put);
    });
}

}  // namespace aws_iot_bridge

#include "rclcpp_components/register_node_macro.hpp"
RCLCPP_COMPONENTS_REGISTER_NODE(aws_iot_bridge::RosbagUploaderNode)
