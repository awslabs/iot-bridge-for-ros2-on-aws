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

#include "aws_iot_bridge/common/shadow_client.hpp"

#include <algorithm>
#include <chrono>
#include <string>
#include <utility>

#include "aws_iot_bridge/common/json_util.hpp"
#include "json/json.h"
#include "rclcpp/logging.hpp"

namespace aws_iot_bridge
{
namespace common
{

using transport::Qos;

namespace
{
constexpr std::chrono::milliseconds kMaxRetryDelay(60000);
}  // namespace

ShadowClient::ShadowClient(
  transport::Transport::SharedPtr transport,
  const std::string & thing_name,
  const std::string & shadow_name,
  const rclcpp::Logger & logger,
  RetryingRequest::WakeAtFn wake_at,
  std::chrono::milliseconds first_retry_delay,
  RetryingRequest::NowFn now)
: transport_(std::move(transport)),
  thing_name_(thing_name),
  shadow_name_(shadow_name),
  logger_(logger),
  request_(
    [this]() {return acked();},
    [this](unsigned attempt) {
      if (attempt > 0) {
        RCLCPP_INFO(
          logger_, "no reply yet from shadow '%s'; requesting it again", shadow_name_.c_str());
      }
      get();
    },
    std::move(wake_at), first_retry_delay, kMaxRetryDelay, std::move(now))
{
  request_.stop();  // nothing is fetched until fetch()
  base_ = "$aws/things/" + thing_name_ + "/shadow/name/" + shadow_name_;
  get_topic_ = base_ + "/get";
  get_accepted_topic_ = base_ + "/get/accepted";
  get_rejected_topic_ = base_ + "/get/rejected";
  update_topic_ = base_ + "/update";
  update_accepted_topic_ = base_ + "/update/accepted";
  update_delta_topic_ = base_ + "/update/delta";
  update_rejected_topic_ = base_ + "/update/rejected";
  filter_base_ = "$aws/things/" + thing_name_ + "/shadow/name/+";
}

ShadowClient::~ShadowClient()
{
  if (acked_cb_ != 0) {
    transport_->remove_on_acked(acked_cb_);
  }
  for (const auto id : subscriptions_) {
    transport_->unsubscribe(id);
  }
}

void ShadowClient::fetch()
{
  subscribe();
  request_.restart();
}

void ShadowClient::tick()
{
  request_.tick();
}

bool ShadowClient::acked() const
{
  if (subscriptions_.empty()) {
    return false;
  }
  for (const auto id : subscriptions_) {
    if (!transport_->is_acked(id)) {
      return false;
    }
  }
  return true;
}

bool ShadowClient::is_not_found(const std::string & get_rejected_payload)
{
  Json::Value doc;
  std::string err;
  return parse_json(get_rejected_payload, doc, err) && doc.isObject() &&
         doc["code"].isInt() && doc["code"].asInt() == 404;
}

void ShadowClient::subscribe()
{
  if (!subscriptions_.empty()) {
    return;
  }
  // Registered first, so no SUBACK of ours is missed: a pending request is sent
  // once all five are acked.
  acked_cb_ = transport_->on_acked([this]() {request_.notify_ready();});
  // One filter per reply kind for all of the thing's named shadows (`+` for the
  // shadow's name), so every ShadowClient of the process shares the same five
  // broker subscriptions: AWS IoT allows 50 per connection, and five per
  // shadow would run out with a few parameters targets. Each client keeps only
  // its own shadow's messages. QoS 1 so a reconnect replays responses reliably.
  auto own = [this](const std::string & topic, const std::string & expected,
    const std::function<void()> & handle) {
      if (topic == expected) {
        handle();
      }
    };
  subscriptions_.push_back(
    transport_->subscribe(
      filter_base_ + "/get/accepted", Qos::AtLeastOnce,
      [this, own](const std::string & topic, const std::string & payload) {
        own(
          topic, get_accepted_topic_, [&] {
            request_.stop();
            if (on_get_accepted_) {
              on_get_accepted_(payload);
            }
          });
      }));
  subscriptions_.push_back(
    transport_->subscribe(
      filter_base_ + "/get/rejected", Qos::AtLeastOnce,
      [this, own](const std::string & topic, const std::string & payload) {
        own(topic, get_rejected_topic_, [&] {handle_get_rejected(payload);});
      }));
  subscriptions_.push_back(
    transport_->subscribe(
      filter_base_ + "/update/accepted", Qos::AtLeastOnce,
      [this, own](const std::string & topic, const std::string & payload) {
        own(
          topic, update_accepted_topic_, [&] {
            if (on_update_accepted_) {
              on_update_accepted_(payload);
            }
          });
      }));
  subscriptions_.push_back(
    transport_->subscribe(
      filter_base_ + "/update/delta", Qos::AtLeastOnce,
      [this, own](const std::string & topic, const std::string & payload) {
        own(
          topic, update_delta_topic_, [&] {
            if (on_delta_) {
              on_delta_(payload);
            }
          });
      }));
  subscriptions_.push_back(
    transport_->subscribe(
      filter_base_ + "/update/rejected", Qos::AtLeastOnce,
      [this, own](const std::string & topic, const std::string & payload) {
        own(topic, update_rejected_topic_, [&] {handle_update_rejected(payload);});
      }));
}

void ShadowClient::handle_get_rejected(const std::string & payload)
{
  if (is_not_found(payload)) {
    request_.stop();  // any other rejection is logged and retried
    // Its owner says what it does about it (creates it, mostly).
    RCLCPP_DEBUG(logger_, "shadow '%s' does not exist yet", shadow_name_.c_str());
  } else {
    RCLCPP_WARN(logger_, "shadow '%s' get rejected: %s", shadow_name_.c_str(), payload.c_str());
  }
  if (on_get_rejected_) {
    on_get_rejected_(payload);
  }
}

void ShadowClient::handle_update_rejected(const std::string & payload)
{
  RCLCPP_WARN(
    logger_, "shadow '%s' update rejected: %s", shadow_name_.c_str(), payload.c_str());
}

void ShadowClient::get()
{
  // An empty payload on the get topic requests the current shadow document.
  transport_->publish(get_topic_, "", Qos::AtLeastOnce);
}

void ShadowClient::report(const std::string & reported_state_json, const std::string & client_token)
{
  std::string doc = "{\"state\":{\"reported\":" + reported_state_json + "}";
  if (!client_token.empty()) {
    doc += ",\"clientToken\":" + dump_json(Json::Value(client_token));
  }
  doc += "}";
  transport_->publish(update_topic_, doc, Qos::AtLeastOnce);
}

std::string ShadowClient::client_token_of(const std::string & reply_payload)
{
  Json::Value doc;
  std::string err;
  if (parse_json(reply_payload, doc, err) && doc.isObject() && doc["clientToken"].isString()) {
    return doc["clientToken"].asString();
  }
  return "";
}

}  // namespace common
}  // namespace aws_iot_bridge
