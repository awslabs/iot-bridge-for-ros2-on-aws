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

#include "aws_iot_bridge/actions_bridge_node.hpp"

#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "aws_iot_bridge/common/allowlists_file.hpp"
#include "aws_iot_bridge/common/parameter_descriptors.hpp"
#include "aws_iot_bridge/common/guarded.hpp"
#include "aws_iot_bridge/common/introspection_json.hpp"
#include "aws_iot_bridge/common/json_util.hpp"
#include "aws_iot_bridge/node_names.hpp"
#include "rclcpp/typesupport_helpers.hpp"
#include "rclcpp_action/create_generic_client.hpp"
#include "rosidl_typesupport_introspection_cpp/identifier.hpp"

namespace aws_iot_bridge
{

using common::ActionJobRunner;
using common::as_members;
using common::dump_json;
using common::json_to_message;
using common::message_to_json;
using common::ScopedMessage;

namespace
{
// The introspection members of an action's component message, e.g.
// "<pkg>/action/<Action>" + "_Goal" / "_Feedback" / "_Result".
const rosidl_typesupport_introspection_cpp::MessageMembers * component_members(
  const std::string & action_type, const std::string & suffix,
  std::shared_ptr<rcpputils::SharedLibrary> & library)
{
  const std::string type = action_type + suffix;
  library = rclcpp::get_typesupport_library(type, "rosidl_typesupport_introspection_cpp");
  return as_members(
    rclcpp::get_message_typesupport_handle(type, "rosidl_typesupport_introspection_cpp", *library));
}

// \p message (of \p action_type + \p suffix) as JSON. \throws if the type is unknown.
std::string component_json(
  const std::string & action_type, const std::string & suffix, const void * message)
{
  std::shared_ptr<rcpputils::SharedLibrary> library;
  return dump_json(message_to_json(component_members(action_type, suffix, library), message));
}
}  // namespace

ActionsBridgeNode::ActionsBridgeNode(const rclcpp::NodeOptions & options)
: ActionsBridgeNode(transport::ConnectionRegistry::require(), options, Seams())
{
}

ActionsBridgeNode::ActionsBridgeNode(
  transport::Transport::SharedPtr transport,
  const std::string & thing_name,
  const rclcpp::NodeOptions & options, Seams seams)
: ActionsBridgeNode(
    transport::Connection{std::move(transport), thing_name}, options, std::move(seams))
{
}

ActionsBridgeNode::ActionsBridgeNode(
  const transport::Connection & connection, const rclcpp::NodeOptions & options, Seams seams)
: rclcpp::Node("actions_bridge", kNodeNamespace, options)
{
  allowlists_file_ = declare_parameter<std::string>(
    "allowlists_file", "", common::read_at_start("the allowlists file, read at start"));
  queue_ = std::make_shared<common::ExecutorQueue>(this);
  uploads_ = std::make_unique<common::UploadWorker>(queue_);
  if (seams.upload) {
    upload_fn_ = std::move(seams.upload);
  }
  init(connection, seams);
}

ActionsBridgeNode::~ActionsBridgeNode()
{
  uploads_.reset();  // cancels an upload in progress
  jobs_timer_->cancel();
  jobs_.reset();
}

void ActionsBridgeNode::init(const transport::Connection & connection, const Seams & seams)
{
  transport_ = connection.transport;
  thing_name_ = connection.thing_name;
  // Sends the fetch and its repeats, and ends unanswered claims and final
  // updates, when the client asks.
  jobs_timer_ = std::make_shared<common::OneShotTimer>(this, [this]() {jobs_->tick();});
  jobs_ = std::make_unique<common::JobsClient>(
    transport_, thing_name_, get_logger(), common::OneShotTimer::waker(queue_, jobs_timer_));

  ActionJobRunner::Effects effects;
  effects.prepare = [this](const Mapping & m, const Json::Value & goal) {return prepare(m, goal);};
  effects.send_goal = [this]() {send_goal();};
  effects.cancel_goal = [this]() {client_->async_cancel_goal(goal_handle_);};
  // An update that cannot be sent is lost (logged), and the job goes on: a
  // final one still ends it on the robot, so the bridge takes the next job.
  effects.in_progress = [this](const std::string & id, const ActionJobRunner::StatusDetails & d) {
      common::guarded(get_logger(), "a job update", [&] {jobs_->update_in_progress(id, d);});
    };
  effects.succeeded = [this](const std::string & id, const ActionJobRunner::StatusDetails & d) {
      common::guarded(get_logger(), "a job update", [&] {jobs_->update_succeeded(id, d);});
    };
  effects.failed = [this](const std::string & id, const ActionJobRunner::StatusDetails & d) {
      common::guarded(get_logger(), "a job update", [&] {jobs_->update_failed(id, d);});
    };
  effects.upload = [this](const std::string & id, const std::string & url,
    const std::string & body) {upload(id, url, body);};
  effects.done = [this]() {
      release();
      jobs_->want_job();
    };
  std::vector<std::string> warnings;
  auto allowlist = common::parse_actions_allowlist(
    common::load_allowlist(get_logger(), allowlists_file_, "actions"), warnings);
  for (const auto & warning : warnings) {
    RCLCPP_WARN(get_logger(), "%s", warning.c_str());
  }
  runner_ = std::make_unique<ActionJobRunner>(
    std::move(effects), std::move(allowlist), get_logger(),
    seams.feedback_min_period.value_or(std::chrono::milliseconds(1000)),
    seams.cancel_timeout.value_or(std::chrono::milliseconds(30000)));
  RCLCPP_INFO(get_logger(), "actions_bridge effective: %zu action(s)", runner_->allowlist().size());

  // The runner is ticked at its deadlines and when the ROS graph changes (the
  // action server of a goal being prepared may have appeared).
  deadline_timer_ = std::make_unique<common::OneShotTimer>(this, [this]() {step();});

  // A claimed job arrives on the transport thread; handle it on the executor.
  // The client only claims a job while the bridge is idle, so none is running.
  std::weak_ptr<common::ExecutorQueue> weak_queue = queue_;
  jobs_->on_job(
    [this, weak_queue](const std::string & id, const std::string & doc) {
      if (auto q = weak_queue.lock()) {
        q->post(
          [this, id, doc]() {
            job_id_ = id;
            runner_->start(id, doc, std::chrono::steady_clock::now());
            step();  // the action server may be up already
          });
      }
    });
  jobs_->on_cancelled(
    [this, weak_queue](const std::string & id) {
      if (auto q = weak_queue.lock()) {
        q->post(
          [this, id]() {
            runner_->ended_in_cloud(id, std::chrono::steady_clock::now());
            step();
          });
      }
    });
  jobs_->start();
  jobs_->want_job();
  graph_watcher_ = std::make_unique<common::GraphWatcher>(this, queue_, [this]() {step();});
}

void ActionsBridgeNode::step()
{
  runner_->tick(std::chrono::steady_clock::now(), client_ && client_->action_server_is_ready());
  if (const auto due = runner_->next_deadline()) {
    deadline_timer_->run_at(*due);
  } else {
    deadline_timer_->cancel();
  }
}

std::string ActionsBridgeNode::prepare(const Mapping & mapping, const Json::Value & goal)
{
  try {
    std::shared_ptr<rcpputils::SharedLibrary> library;
    const auto * members = component_members(mapping.ros_type, "_Goal", library);
    auto message = std::make_shared<ScopedMessage>(members);
    json_to_message(members, goal, message->get());
    client_ = rclcpp_action::create_generic_client(this, mapping.ros_action, mapping.ros_type);
    goal_ = message;
    goal_size_ = members->size_of_;
    ros_type_ = mapping.ros_type;
    return "";
  } catch (const std::exception & e) {
    return e.what();
  }
}

void ActionsBridgeNode::send_goal()
{
  // The callbacks report with the job they were sent for: the runner ignores
  // those of a job it has already given up on.
  const std::string job_id = job_id_;
  const std::string ros_type = ros_type_;
  rclcpp_action::GenericClient::SendGoalOptions opts;
  opts.goal_response_callback =
    [this, job_id](rclcpp_action::GenericClientGoalHandle::SharedPtr handle) {
      common::guarded(
        get_logger(), "a goal response", [&] {
          if (handle && job_id == job_id_) {
            goal_handle_ = handle;
          }
          runner_->goal_response(job_id, handle != nullptr);
        });
    };
  opts.feedback_callback =
    [this, job_id, ros_type](rclcpp_action::GenericClientGoalHandle::SharedPtr, const void * fb) {
      std::string json;
      try {
        json = component_json(ros_type, "_Feedback", fb);
      } catch (const std::exception &) {
        return;  // not reportable
      }
      common::guarded(
        get_logger(), "action feedback",
        [&] {runner_->feedback(job_id, json, std::chrono::steady_clock::now());});
    };
  opts.result_callback =
    [this, job_id, ros_type](const rclcpp_action::GenericClientGoalHandle::WrappedResult & wr) {
      using RC = rclcpp_action::GenericClientGoalHandle::ResultCode;
      ActionJobRunner::Result result;
      result.outcome = wr.code == RC::SUCCEEDED ? ActionJobRunner::Outcome::Succeeded :
        wr.code == RC::CANCELED ? ActionJobRunner::Outcome::Canceled :
        ActionJobRunner::Outcome::Aborted;
      try {
        result.json = component_json(ros_type, "_Result", wr.result);
      } catch (const std::exception & e) {
        result.error = e.what();
      }
      common::guarded(get_logger(), "an action result", [&] {runner_->result(job_id, result);});
    };

  // Use the (goal, goal_size, options) overload with the bare _Goal message.
  // The (goal_request, options) overload expects a uuid+goal GoalRequest; a bare
  // _Goal passed there is misread (its first 16 bytes taken as a UUID).
  auto goal = std::static_pointer_cast<ScopedMessage>(goal_);
  client_->async_send_goal(goal->get(), goal_size_, opts);
}

void ActionsBridgeNode::upload(
  const std::string & job_id, const std::string & url, const std::string & body)
{
  uploads_->submit(
    [this, url, body](const std::atomic<bool> & cancel) {
      return upload_fn_(url, body, "application/json", &cancel);
    },
    [this, job_id, bytes = body.size()](const common::HttpPutResult & put) {
      runner_->upload_done(job_id, put.ok, put.error, bytes);
    });
}

void ActionsBridgeNode::release()
{
  goal_.reset();
  goal_handle_.reset();
  client_.reset();
}

}  // namespace aws_iot_bridge

#include "rclcpp_components/register_node_macro.hpp"
RCLCPP_COMPONENTS_REGISTER_NODE(aws_iot_bridge::ActionsBridgeNode)
