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

#include "aws_iot_bridge/services_bridge_node.hpp"

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "aws_iot_bridge/common/allowlists_file.hpp"
#include "aws_iot_bridge/common/parameter_descriptors.hpp"
#include "aws_iot_bridge/common/http_put.hpp"
#include "aws_iot_bridge/common/introspection_json.hpp"
#include "aws_iot_bridge/common/json_util.hpp"
#include "aws_iot_bridge/common/notifying_generic_client.hpp"
#include "aws_iot_bridge/node_names.hpp"
#include "json/json.h"
#include "rclcpp/typesupport_helpers.hpp"
#include "rosidl_typesupport_introspection_cpp/field_types.hpp"
#include "rosidl_typesupport_introspection_cpp/identifier.hpp"
#include "rosidl_typesupport_introspection_cpp/service_introspection.hpp"

namespace aws_iot_bridge
{

using common::dump_json;
using common::json_to_message;
using common::message_to_json;
using common::ScopedMessage;
using common::ServiceCommandRunner;
using namespace std::chrono_literals;

ServicesBridgeNode::ServicesBridgeNode(const rclcpp::NodeOptions & options)
: ServicesBridgeNode(transport::ConnectionRegistry::require(), options, Seams())
{
}

ServicesBridgeNode::ServicesBridgeNode(
  transport::Transport::SharedPtr transport,
  const std::string & thing_name,
  const rclcpp::NodeOptions & options, Seams seams)
: ServicesBridgeNode(
    transport::Connection{std::move(transport), thing_name}, options, std::move(seams))
{
}

ServicesBridgeNode::ServicesBridgeNode(
  const transport::Connection & connection, const rclcpp::NodeOptions & options, Seams seams)
: rclcpp::Node("services_bridge", kNodeNamespace, options)
{
  allowlists_file_ = declare_parameter<std::string>(
    "allowlists_file", "", common::read_at_start("the allowlists file, read at start"));
  queue_ = std::make_shared<common::ExecutorQueue>(this);
  uploads_ = std::make_unique<common::UploadWorker>(queue_);
  if (seams.upload) {
    upload_fn_ = std::move(seams.upload);
  }
  init(connection);
}

ServicesBridgeNode::~ServicesBridgeNode()
{
  commands_.reset();
  uploads_.reset();  // cancels an upload in progress
}

void ServicesBridgeNode::init(const transport::Connection & connection)
{
  transport_ = connection.transport;
  thing_name_ = connection.thing_name;
  commands_ = std::make_unique<common::CommandsClient>(transport_, thing_name_, get_logger());

  ServiceCommandRunner::Effects effects;
  effects.prepare = [this](const ServiceCommandRunner::Call & call, bool & bad_payload) {
      return prepare(call, bad_payload);
    };
  effects.service_ready_since = [this](const std::string & id) {
      note_readiness();
      return calls_.at(id).service->ready_since;
    };
  effects.send = [this](const std::string & id) {return send(id);};
  effects.response_ready = [this](const std::string & id) {
      const Call & call = calls_.at(id);
      return call.response ||
             call.future->future.wait_for(0s) == std::future_status::ready;
    };
  effects.service_failed = [this](const std::string & id, std::string & message) {
      return service_failed(id, message);
    };
  effects.response_json = [this](const std::string & id, std::string & json) {
      return response_json(id, json);
    };
  effects.upload = [this](const std::string & id, const std::string & url) {upload(id, url);};
  effects.abandon = [this](const std::string & id) {
      auto it = calls_.find(id);
      if (it != calls_.end() && it->second.future) {
        it->second.service->client->remove_pending_request(it->second.future->request_id);
      }
      calls_.erase(id);
    };
  effects.respond = [this](const std::string & id, const std::string & json) {
      return commands_->respond(id, json);
    };
  effects.fail = [this](const std::string & id, const std::string & code, const std::string & why) {
      commands_->fail(id, code, why);
    };
  effects.fail_with_result = [this](const std::string & id, const std::string & code,
    const std::string & why, const std::string & json) {
      return commands_->fail(id, code, why, json);
    };
  std::vector<std::string> warnings;
  auto allowlist = common::parse_services_allowlist(
    common::load_allowlist(get_logger(), allowlists_file_, "services"), get_namespace(),
    warnings);
  for (const auto & warning : warnings) {
    RCLCPP_WARN(get_logger(), "%s", warning.c_str());
  }
  runner_ = std::make_unique<ServiceCommandRunner>(
    std::move(effects), std::move(allowlist), get_logger());
  for (const auto & m : runner_->allowlist()) {
    try {
      client_for(m.ros_service, m.ros_type);
    } catch (const std::exception & e) {
      // A call to it fails, saying why (prepare() tries again).
      RCLCPP_WARN(
        get_logger(), "no client for %s (%s): %s", m.ros_service.c_str(), m.ros_type.c_str(),
        e.what());
    }
  }
  note_readiness();
  RCLCPP_INFO(get_logger(), "services_bridge effective: %zu service(s)",
      runner_->allowlist().size());

  // The runner is ticked when something may have changed for a call in
  // flight: its deadline, a response (NotifyingGenericClient), a service
  // appearing (graph_watcher_).
  deadline_timer_ = std::make_unique<common::OneShotTimer>(this, [this]() {step();});

  // Commands arrive on the transport thread; run them on the executor.
  std::weak_ptr<common::ExecutorQueue> weak_queue = queue_;
  commands_->on_command(
    [this, weak_queue](const std::string & id, const std::string & payload) {
      if (auto q = weak_queue.lock()) {
        q->post([this, id, payload]() {handle_command(id, payload);});
      }
    });

  commands_->subscribe();
  graph_watcher_ = std::make_unique<common::GraphWatcher>(
    this, queue_, [this]() {
      note_readiness();  // a service may have appeared or gone
      if (runner_->in_flight() > 0) {
        step();
      }
    });
}

std::shared_ptr<ServicesBridgeNode::ServiceClient> ServicesBridgeNode::client_for(
  const std::string & service, const std::string & ros_type)
{
  auto it = clients_.find(service);
  if (it != clients_.end()) {
    return it->second;
  }
  auto entry = std::make_shared<ServiceClient>();
  entry->ts_lib = rclcpp::get_typesupport_library(ros_type, "rosidl_typesupport_introspection_cpp");
  const auto * handle = rclcpp::get_service_typesupport_handle(
    ros_type, "rosidl_typesupport_introspection_cpp", *entry->ts_lib);
  entry->members =
    static_cast<const rosidl_typesupport_introspection_cpp::ServiceMembers *>(handle->data);
  // A response is handled from the queue: step() may end the call inside the
  // client's own callback otherwise.
  std::weak_ptr<common::ExecutorQueue> weak_queue = queue_;
  entry->client = common::NotifyingGenericClient::create(
    this, service, ros_type, [this, weak_queue]() {
      if (auto q = weak_queue.lock()) {
        q->post([this]() {step();});
      }
    });
  clients_[service] = entry;
  return entry;
}

void ServicesBridgeNode::note_readiness()
{
  const auto now = std::chrono::steady_clock::now();
  for (auto & [service, entry] : clients_) {
    if (!entry->client->service_is_ready()) {
      entry->ready_since.reset();
    } else if (!entry->ready_since) {
      entry->ready_since = now;
    }
  }
}

void ServicesBridgeNode::handle_command(
  const std::string & execution_id, const std::string & payload)
{
  // Executor thread. Payload is not logged: it may carry a presigned URL.
  RCLCPP_DEBUG(get_logger(), "command execution %s received", execution_id.c_str());
  runner_->received(execution_id, payload, std::chrono::steady_clock::now());
  step();  // send at once if the service is already up
}

void ServicesBridgeNode::step()
{
  runner_->tick(std::chrono::steady_clock::now());
  if (const auto due = runner_->next_deadline()) {
    deadline_timer_->run_at(*due);
  } else {
    deadline_timer_->cancel();
  }
}

std::string ServicesBridgeNode::prepare(
  const ServiceCommandRunner::Call & request, bool & bad_payload)
{
  try {
    Call call;
    call.service = client_for(request.service_path, request.ros_type);
    auto message = std::make_shared<ScopedMessage>(call.service->members->request_members_);
    try {
      json_to_message(call.service->members->request_members_, request.request, message->get());
    } catch (const std::exception & e) {
      bad_payload = true;  // the request does not fit the type
      return e.what();
    }
    call.request = message;
    calls_[request.execution_id] = std::move(call);
    return "";
  } catch (const std::exception & e) {
    return e.what();
  }
}

std::string ServicesBridgeNode::send(const std::string & execution_id)
{
  Call & call = calls_.at(execution_id);
  try {
    auto request = std::static_pointer_cast<ScopedMessage>(call.request);
    call.future = std::make_unique<rclcpp::GenericClient::FutureAndRequestId>(
      call.service->client->async_send_request(request->get()));
    call.request.reset();
    return "";
  } catch (const std::exception & e) {
    return e.what();
  }
}

const std::shared_ptr<void> & ServicesBridgeNode::response_of(Call & call)
{
  if (!call.response) {
    call.response = call.future->future.get();
  }
  return call.response;
}

bool ServicesBridgeNode::service_failed(
  const std::string & execution_id, std::string & message)
{
  namespace introspection = rosidl_typesupport_introspection_cpp;
  Call & call = calls_.at(execution_id);
  const void * response = response_of(call).get();
  const auto * members = call.service->members->response_members_;
  bool failed = false;
  std::string text;
  for (uint32_t i = 0; i < members->member_count_; ++i) {
    const auto & member = members->members_[i];
    if (member.is_array_) {
      continue;
    }
    const auto * field = static_cast<const uint8_t *>(response) + member.offset_;
    const std::string name = member.name_;
    if (name == "success" && member.type_id_ == introspection::ROS_TYPE_BOOLEAN) {
      failed = !*reinterpret_cast<const bool *>(field);
    } else if (name == "message" && member.type_id_ == introspection::ROS_TYPE_STRING) {
      text = *reinterpret_cast<const std::string *>(field);
    }
  }
  if (failed) {
    message = text;
  }
  return failed;
}

std::string ServicesBridgeNode::response_json(
  const std::string & execution_id, std::string & json)
{
  Call & call = calls_.at(execution_id);
  try {
    json = dump_json(
      message_to_json(call.service->members->response_members_, response_of(call).get()));
    return "";
  } catch (const std::exception & e) {
    return e.what();
  }
}

void ServicesBridgeNode::upload(const std::string & execution_id, const std::string & url)
{
  // The response can be large: convert and upload it on the worker thread. The
  // closure keeps the message, its type support and its client alive. The
  // client frees the message (in Jazzy its deleter uses the client), so the
  // message must go first.
  struct Response
  {
    std::shared_ptr<rcpputils::SharedLibrary> ts_lib;
    rclcpp::GenericClient::SharedPtr client;
    std::shared_ptr<void> message;  // destroyed first
  };
  Call & call = calls_.at(execution_id);
  auto response = std::make_shared<Response>();
  response->ts_lib = call.service->ts_lib;
  response->client = call.service->client;
  try {
    response->message = response_of(call);
  } catch (const std::exception & e) {
    runner_->upload_done(execution_id, false, e.what(), 0);
    return;
  }
  auto bytes = std::make_shared<std::atomic<size_t>>(0);
  uploads_->submit(
    [this, url, members = call.service->members->response_members_, response, bytes](
      const std::atomic<bool> & cancel) {
      common::HttpPutResult result;
      try {
        const std::string json = dump_json(message_to_json(members, response->message.get()));
        bytes->store(json.size());
        return upload_fn_(url, json, "application/json", &cancel);
      } catch (const std::exception & e) {
        result.error = e.what();
        return result;
      }
    },
    [this, execution_id, bytes](const common::HttpPutResult & put) {
      runner_->upload_done(execution_id, put.ok, put.error, bytes->load());
    });
}

}  // namespace aws_iot_bridge

#include "rclcpp_components/register_node_macro.hpp"
RCLCPP_COMPONENTS_REGISTER_NODE(aws_iot_bridge::ServicesBridgeNode)
