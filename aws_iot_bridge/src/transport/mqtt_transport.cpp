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

#include "aws_iot_bridge/transport/mqtt_transport.hpp"

#include <memory>
#include <string>
#include <utility>

#include "aws_iot_bridge/transport/mqtt_client.hpp"
#include "aws_iot_bridge/transport/transport_error.hpp"

namespace aws_iot_bridge
{
namespace transport
{

namespace
{

rclcpp::Logger logger()
{
  return rclcpp::get_logger("aws_iot_bridge.transport");
}

}  // namespace

MqttTransport::MqttTransport(rclcpp::Node * node, std::unique_ptr<MqttClient> client)
: status_(node, /*initial=*/false), client_(std::move(client))
{
  MqttClient::Events events;
  events.connected = [this](bool session_present) {
      // SUBSCRIBE each filter exactly once per need: all of them if the broker
      // did not resume our session (the SDK never replays subscriptions), else
      // only those registered offline or whose SUBSCRIBE failed. subscribe()
      // sends nothing while disconnected, so a filter is never subscribed twice
      // in a row — a duplicate SUBSCRIBE replaces the broker's subscription and
      // can drop messages arriving meanwhile (e.g. shadow get/accepted replies).
      const auto filters = registry_.connection_up(session_present);
      RCLCPP_INFO(
        logger(), "connected to AWS IoT (session %s); subscribing %zu filter(s)",
        session_present ? "resumed" : "new", filters.size());
      for (const auto & [filter, qos] : filters) {
        try {
          send_subscribe(filter, qos);
        } catch (const TransportError & ex) {
          registry_.subscribe_failed(filter);
          RCLCPP_ERROR(logger(), "%s", ex.what());
        }
      }
      online_ = true;
      status_.set(true);
      registry_.fire_connect();
      if (session_present) {
        registry_.fire_acked();  // the filters the session still holds are acked
      }
    };
  events.disconnected = [this](const std::string & reason) {
      registry_.connection_down();
      online_ = false;
      status_.set(false);
      RCLCPP_WARN(logger(), "disconnected from AWS IoT: %s", reason.c_str());
    };
  events.message = [this](const std::string & topic, const std::string & payload) {
      registry_.dispatch(topic, payload);
    };
  if (!client_->start(std::move(events))) {
    throw TransportError("MQTT client failed to start");
  }
}

MqttTransport::~MqttTransport()
{
  client_.reset();  // stopped before the registry and status it reports into
}

void MqttTransport::publish(
  const std::string & aws_topic, const std::string & payload, Qos qos)
{
  if (payload.size() > kMaxPayloadBytes) {
    throw TransportError(
            "payload of " + std::to_string(payload.size()) + " bytes for " + aws_topic +
            " exceeds the " + std::to_string(kMaxPayloadBytes) + "-byte limit of AWS IoT Core");
  }
  // The result arrives on the client's thread, after publish() has returned.
  // Logged at most every 10 s: offline, or refused by a policy, every message
  // of a fast topic would end this way. One sent while offline is only DEBUG:
  // the disconnect is already a warning (and at start, a topic can be active
  // before the first connect).
  const bool offline = !online_;
  auto on_done = [aws_topic, offline](const MqttClient::PublishResult & result) {
      static rclcpp::Clock clock(RCL_STEADY_TIME);
      if (!result.error.empty() && offline) {
        RCLCPP_DEBUG(
          logger(), "PUBLISH %s while offline: %s", aws_topic.c_str(), result.error.c_str());
      } else if (!result.error.empty()) {
        RCLCPP_WARN_THROTTLE(
          logger(), clock, 10000, "PUBLISH %s did not complete: %s", aws_topic.c_str(),
          result.error.c_str());
      } else if (result.reason_code >= 0x80) {
        RCLCPP_WARN_THROTTLE(
          logger(), clock, 10000, "PUBLISH %s REJECTED by AWS IoT: reason code 0x%02x%s%s",
          aws_topic.c_str(), result.reason_code, result.reason.empty() ? "" : " — ",
          result.reason.c_str());
      }
    };
  if (!client_->publish(aws_topic, payload, qos, on_done)) {
    throw TransportError("Publish() submit failed for " + aws_topic);
  }
}

SubscriptionId MqttTransport::subscribe(
  const std::string & aws_topic_filter, Qos qos, MessageCallback cb)
{
  const auto added = registry_.add(aws_topic_filter, qos, std::move(cb));
  if (added.send_subscribe) {
    // Connected: send now. (Offline: the registry defers it to connection_up.)
    try {
      send_subscribe(aws_topic_filter, added.broker_qos);
    } catch (...) {
      registry_.remove(added.id);
      throw;
    }
  }
  return added.id;
}

void MqttTransport::unsubscribe(SubscriptionId id)
{
  const auto removed = registry_.remove(id);
  if (removed.send_unsubscribe) {
    send_unsubscribe(removed.filter);
  }
}

bool MqttTransport::is_acked(SubscriptionId id) const
{
  return registry_.is_acked(id);
}

SubscriptionId MqttTransport::on_connect(ConnectCallback cb)
{
  return registry_.add_connect(std::move(cb));
}

void MqttTransport::remove_on_connect(SubscriptionId id)
{
  registry_.remove_connect(id);
}

SubscriptionId MqttTransport::on_acked(AckedCallback cb)
{
  return registry_.add_acked(std::move(cb));
}

void MqttTransport::remove_on_acked(SubscriptionId id)
{
  registry_.remove_acked(id);
}

void MqttTransport::send_subscribe(const std::string & filter, Qos qos)
{
  RCLCPP_DEBUG(logger(), "SUBSCRIBE %s (qos %d)", filter.c_str(), static_cast<int>(qos));
  // AWS IoT can refuse a subscription in the SUBACK (quota, policy, malformed
  // filter) and its docs say to check — otherwise it fails silently.
  auto on_suback = [this, filter](const MqttClient::SubAck & suback) {
      if (!suback.error.empty()) {
        // e.g. the connection dropped first; the next connection_up() resends.
        registry_.subscribe_failed(filter);
        RCLCPP_WARN(
          logger(), "SUBSCRIBE %s did not complete: %s", filter.c_str(), suback.error.c_str());
        return;
      }
      for (const int code : suback.reason_codes) {
        if (code >= 0x80) {
          registry_.subscribe_failed(filter);
          RCLCPP_WARN(
            logger(), "SUBSCRIBE %s REJECTED by AWS IoT: reason code 0x%02x%s%s",
            filter.c_str(), code, suback.reason.empty() ? "" : " — ", suback.reason.c_str());
          return;
        }
      }
      registry_.subscribe_acked(filter);
      RCLCPP_DEBUG(logger(), "SUBACK %s granted", filter.c_str());
      registry_.fire_acked();
    };
  if (!client_->subscribe(filter, qos, on_suback)) {
    throw TransportError("Subscribe() submit failed for " + filter);
  }
}

void MqttTransport::send_unsubscribe(const std::string & filter)
{
  // Best effort: if this can't be submitted (e.g. offline) a stale broker
  // subscription only delivers messages that no longer match a registration,
  // which dispatch drops.
  RCLCPP_DEBUG(logger(), "UNSUBSCRIBE %s", filter.c_str());
  if (!client_->unsubscribe(filter)) {
    RCLCPP_WARN(logger(), "Unsubscribe() submit failed for %s", filter.c_str());
  }
}

}  // namespace transport
}  // namespace aws_iot_bridge
