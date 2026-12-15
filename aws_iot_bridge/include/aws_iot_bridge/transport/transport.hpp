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

#ifndef AWS_IOT_BRIDGE__TRANSPORT__TRANSPORT_HPP_
#define AWS_IOT_BRIDGE__TRANSPORT__TRANSPORT_HPP_

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace aws_iot_bridge
{
namespace transport
{

/// MQTT quality of service, mapped to the subset AWS IoT supports (no QoS 2).
enum class Qos : int
{
  AtMostOnce = 0,   ///< QoS 0 — fire and forget.
  AtLeastOnce = 1,  ///< QoS 1 — delivered at least once (PUBACK with direct MQTT).
};

/// Callback invoked for each message received on a subscribed topic filter.
/// Arguments are (aws_topic, payload).
using MessageCallback =
  std::function<void(const std::string & aws_topic, const std::string & payload)>;

/// Callback invoked each time the connection to AWS IoT comes UP.
using ConnectCallback = std::function<void()>;

/// Callback invoked after subscriptions become acknowledged (see on_acked()).
using AckedCallback = std::function<void()>;

/// Handle for a registered subscription or connect callback. 0 is invalid.
using SubscriptionId = std::uint64_t;

/// Abstract transport: the single shared connection to AWS IoT.
///
/// One instance per process is shared by every node (see connection_registry).
/// The interface is the lowest common denominator of the direct MQTT and
/// Greengrass IPC transports so bridge logic is identical across deployments and
/// unit-testable against a mock.
///
/// Callback threading contract: message and connect callbacks run on the
/// transport's own thread, never the ROS executor. They must be short and must
/// not block (hand work to the executor; see common::ExecutorQueue).
class Transport
{
public:
  using SharedPtr = std::shared_ptr<Transport>;

  virtual ~Transport() = default;

  /// Submit a message for delivery. Non-blocking; reports only LOCAL submit
  /// failure (TransportError), never end-to-end delivery (Greengrass cannot
  /// observe PUBACK, so the API does not promise it). A payload over
  /// kMaxPayloadBytes is such a failure: IoT Core would refuse it, and for
  /// QoS 0 would drop the connection.
  virtual void publish(
    const std::string & aws_topic,
    const std::string & payload,
    Qos qos) = 0;

  /// The largest payload IoT Core accepts in a publish (128 KB).
  static constexpr size_t kMaxPayloadBytes = 131072;

  /// Register \p cb for messages matching \p aws_topic_filter (+/# allowed).
  /// Several registrations may share a filter; each receives every match.
  /// \returns a handle for unsubscribe().
  /// \throws TransportError on local subscribe failure only.
  virtual SubscriptionId subscribe(
    const std::string & aws_topic_filter,
    Qos qos,
    MessageCallback cb) = 0;

  /// Remove a registration. When it returns, \p id's callback is not running
  /// and will not run again — so the caller may destroy whatever the callback
  /// captured. (If called from inside a transport callback it does not wait,
  /// but the removed callback is still never invoked again.) Unknown ids are
  /// ignored.
  virtual void unsubscribe(SubscriptionId id) = 0;

  /// True once the broker has acknowledged \p id's subscription (SUBACK) and
  /// the connection is up: false while offline, and after a reconnect that had
  /// to re-subscribe until the SUBACK arrives. Thread-safe. A request whose
  /// reply arrives on a filter must wait for this, or the broker has no live
  /// subscription to deliver the reply to. (A transport that cannot observe the
  /// SUBACK reports true once the SUBSCRIBE has been handed over, so such a
  /// request can still be lost: callers repeat it until answered.)
  virtual bool is_acked(SubscriptionId id) const = 0;

  /// Register a callback fired on every connection-UP (initial + reconnects).
  /// Subscriptions may not be live yet (see is_acked()). For application-level
  /// resync (e.g. shadows re-fetching).
  /// Default: unsupported, returns 0.
  virtual SubscriptionId on_connect(ConnectCallback /*cb*/) {return 0;}

  /// Remove an on_connect registration; same guarantee as unsubscribe().
  virtual void remove_on_connect(SubscriptionId /*id*/) {}

  /// Register a callback fired after subscriptions become acknowledged: on a
  /// SUBACK, and on a reconnect whose resumed session still holds them. It does
  /// not say which; callers re-check is_acked(). For requests that wait for
  /// their reply subscriptions. Default: unsupported, returns 0.
  virtual SubscriptionId on_acked(AckedCallback /*cb*/) {return 0;}

  /// Remove an on_acked registration; same guarantee as unsubscribe().
  virtual void remove_on_acked(SubscriptionId /*id*/) {}

protected:
  Transport() = default;

  // Non-copyable, non-movable: a Transport owns a connection resource.
  Transport(const Transport &) = delete;
  Transport & operator=(const Transport &) = delete;
};

}  // namespace transport
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__TRANSPORT__TRANSPORT_HPP_
