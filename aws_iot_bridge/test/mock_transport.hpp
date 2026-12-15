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

#ifndef MOCK_TRANSPORT_HPP_
#define MOCK_TRANSPORT_HPP_

#include <gmock/gmock.h>

#include <atomic>
#include <string>
#include <utility>

#include "aws_iot_bridge/transport/subscription_registry.hpp"
#include "aws_iot_bridge/transport/transport.hpp"
#include "aws_iot_bridge/transport/transport_error.hpp"

namespace aws_iot_bridge
{
namespace transport
{

/// Test double for Transport: gmock'd publish() plus a REAL in-memory
/// subscription registry (the same SubscriptionRegistry MqttTransport uses),
/// so tests drive inbound messages with deliver() and get
/// genuine MQTT filter matching, fan-out and unsubscribe semantics — no
/// connection, no cloud, no AWS SDK.
class MockTransport : public Transport
{
public:
  MOCK_METHOD(
    void, publish,
    (const std::string & aws_topic, const std::string & payload, Qos qos),
    (override));

  SubscriptionId subscribe(
    const std::string & aws_topic_filter, Qos qos, MessageCallback cb) override
  {
    ++subscribe_calls;
    if (fail_subscribes_) {
      throw TransportError("cannot subscribe");
    }
    const auto added = registry_.add(aws_topic_filter, qos, std::move(cb));
    if (auto_ack_) {
      registry_.subscribe_acked(aws_topic_filter);
      registry_.fire_acked();
    }
    return added.id;
  }

  void unsubscribe(SubscriptionId id) override
  {
    ++unsubscribe_calls;
    registry_.remove(id);
  }

  bool is_acked(SubscriptionId id) const override {return registry_.is_acked(id);}

  SubscriptionId on_connect(ConnectCallback cb) override
  {
    return registry_.add_connect(std::move(cb));
  }

  void remove_on_connect(SubscriptionId id) override {registry_.remove_connect(id);}

  SubscriptionId on_acked(AckedCallback cb) override {return registry_.add_acked(std::move(cb));}

  void remove_on_acked(SubscriptionId id) override {registry_.remove_acked(id);}

  /// Simulate an inbound message. \returns callbacks invoked.
  size_t deliver(const std::string & topic, const std::string & payload)
  {
    return registry_.dispatch(topic, payload);
  }

  /// Simulate a connection-UP event (callbacks only; subscription state is
  /// untouched, so every subscription stays acked).
  void fire_connect() {registry_.fire_connect();}

  /// By default every subscription is acknowledged as soon as it is made. A
  /// test of SUBACK-dependent behaviour turns that off and calls ack().
  void set_auto_ack(bool on) {auto_ack_ = on;}
  /// While on, subscribe() throws, as the real transport does when it cannot submit.
  void fail_subscribes(bool on) {fail_subscribes_ = on;}
  /// The broker acknowledges \p filter's SUBSCRIBE.
  void ack(const std::string & filter)
  {
    registry_.subscribe_acked(filter);
    registry_.fire_acked();
  }
  /// The connection drops: nothing is acked until it is back.
  void disconnect() {registry_.connection_down();}
  /// The connection comes back. With \p session_present the broker still holds
  /// the subscriptions; without, each is un-acked until ack()ed (auto-ack acks
  /// them now). Then the connect callbacks fire, as in the real transport.
  void reconnect(bool session_present)
  {
    const auto resubscribed = registry_.connection_up(session_present);
    registry_.fire_connect();
    if (session_present) {
      registry_.fire_acked();
    }
    if (auto_ack_) {
      for (const auto & entry : resubscribed) {
        registry_.subscribe_acked(entry.first);
      }
      if (!resubscribed.empty()) {
        registry_.fire_acked();
      }
    }
  }

  /// Live registrations for an exact filter string.
  size_t subscription_count(const std::string & filter) const {return registry_.count(filter);}
  bool has_subscription(const std::string & filter) const {return registry_.count(filter) > 0;}
  size_t total_subscriptions() const {return registry_.size();}

  std::atomic<int> subscribe_calls{0};
  std::atomic<int> unsubscribe_calls{0};

private:
  SubscriptionRegistry registry_;
  bool auto_ack_ = true;
  std::atomic<bool> fail_subscribes_{false};
};

}  // namespace transport
}  // namespace aws_iot_bridge

#endif  // MOCK_TRANSPORT_HPP_
