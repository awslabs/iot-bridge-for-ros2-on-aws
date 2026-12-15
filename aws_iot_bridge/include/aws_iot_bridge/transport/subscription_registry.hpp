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

#ifndef AWS_IOT_BRIDGE__TRANSPORT__SUBSCRIPTION_REGISTRY_HPP_
#define AWS_IOT_BRIDGE__TRANSPORT__SUBSCRIPTION_REGISTRY_HPP_

#include <atomic>
#include <cstddef>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "aws_iot_bridge/transport/transport.hpp"

namespace aws_iot_bridge
{
namespace transport
{

/// SDK-independent bookkeeping shared by every concrete Transport (and the
/// test mock): local callback registrations, per-filter reference counts that
/// decide when to send SUBSCRIBE/UNSUBSCRIBE, message fan-out, and connect and
/// acked callbacks.
///
/// Fan-out: one broker subscription per distinct filter, however many local
/// registrations share it, so identical filters never cause duplicate
/// delivery. Distinct-but-overlapping filters (e.g. `a/+` and `a/b`) may still
/// be delivered twice by the broker, as with any MQTT client.
///
/// Removal safety: dispatch(), fire_connect() and fire_acked() run callbacks
/// while holding a dispatch lock; remove()/remove_connect()/remove_acked() take
/// the same lock, so they wait
/// for an in-flight callback to finish. Called re-entrantly from a callback
/// they skip the wait (no self-deadlock); dispatch re-checks liveness before
/// each callback, so a removed callback is never invoked again either way.
///
/// Acknowledgement: a filter is "acked" once the broker has acknowledged its
/// SUBSCRIBE (subscribe_acked()) or a resumed session still holds it. It stops being
/// acked when the connection drops, and after a reconnect a filter that has to
/// be re-subscribed stays un-acked until its SUBACK. A request whose reply
/// arrives on a filter must wait until the filter is acked, or the broker has
/// no live subscription to deliver the reply to.
///
/// Exceptions thrown by callbacks are caught and logged so one misbehaving
/// node cannot take down the shared connection thread.
class SubscriptionRegistry
{
public:
  struct AddResult
  {
    SubscriptionId id = 0;
    /// Send a SUBSCRIBE now: first registration for the filter (or a QoS
    /// upgrade) AND currently connected. While disconnected nothing is sent;
    /// the filter is remembered and returned by connection_up().
    bool send_subscribe = false;
    Qos broker_qos = Qos::AtMostOnce;  ///< QoS to (re)subscribe the filter with
  };

  struct RemoveResult
  {
    bool found = false;
    /// Send an UNSUBSCRIBE now: last registration for the filter removed AND
    /// connected. (Removed while disconnected: if a resumed session still holds
    /// it, matching messages just find no registration and are dropped.)
    bool send_unsubscribe = false;
    std::string filter;
  };

  AddResult add(const std::string & filter, Qos qos, MessageCallback cb);
  RemoveResult remove(SubscriptionId id);

  /// Connection came up. Returns the filters to SUBSCRIBE, exactly once each:
  /// every filter if the broker did not resume our session, otherwise only
  /// those registered (or QoS-upgraded) while we were disconnected, or whose
  /// SUBSCRIBE failed. Atomic with
  /// add(), so a filter registered concurrently is either in this list or sent
  /// by its own add() — never both, never neither.
  std::vector<std::pair<std::string, Qos>> connection_up(bool session_present);

  /// Connection went down: subsequent add()s are deferred to connection_up(),
  /// and no filter counts as acked until the connection is back.
  void connection_down();

  /// The broker acknowledged the SUBSCRIBE for \p filter (granted).
  void subscribe_acked(const std::string & filter);

  /// The SUBSCRIBE for \p filter got no answer or was refused: the broker may
  /// not hold it, even in a resumed session, so the next connection_up()
  /// returns it again. Ignored for a filter no longer registered.
  void subscribe_failed(const std::string & filter);

  /// True when \p id's filter is acked (see class comment); false for an
  /// unknown id.
  bool is_acked(SubscriptionId id) const;

  /// Invoke every registration whose filter matches \p topic.
  /// \returns the number of callbacks invoked.
  size_t dispatch(const std::string & topic, const std::string & payload);

  SubscriptionId add_connect(ConnectCallback cb);
  void remove_connect(SubscriptionId id);
  void fire_connect();

  /// Callbacks for Transport::on_acked(); same removal guarantee as remove().
  SubscriptionId add_acked(AckedCallback cb);
  void remove_acked(SubscriptionId id);
  /// Invoke the acked callbacks (after subscribe_acked() or connection_up()).
  void fire_acked();

  /// Number of live registrations for \p filter (exact string match).
  size_t count(const std::string & filter) const;
  /// Total live message registrations.
  size_t size() const;

  /// MQTT topic-filter match ('+' one level, '#' trailing multi-level incl.
  /// the parent level; wildcards in the first level never match `$` topics).
  static bool topic_matches(const std::string & filter, const std::string & topic);

private:
  struct Entry
  {
    std::string filter;
    Qos qos;
    MessageCallback cb;
  };
  struct FilterState
  {
    size_t refs = 0;
    Qos qos = Qos::AtMostOnce;
    bool acked = false;
  };

  using Callbacks = std::map<SubscriptionId, std::function<void()>>;

  bool alive(SubscriptionId id) const;
  void lock_dispatch_unless_reentrant(std::unique_lock<std::mutex> & lock);
  SubscriptionId add_callback(Callbacks & callbacks, std::function<void()> cb);
  void remove_callback(Callbacks & callbacks, SubscriptionId id);
  void fire(Callbacks & callbacks, const char * what);

  mutable std::mutex mutex_;  // guards everything below except dispatch state
  SubscriptionId next_id_ = 1;
  std::map<SubscriptionId, Entry> entries_;
  std::map<std::string, FilterState> filters_;
  Callbacks connect_cbs_;
  Callbacks acked_cbs_;
  bool connected_ = false;
  std::set<std::string> pending_;  // filters awaiting a SUBSCRIBE (registered offline)

  std::mutex dispatch_mutex_;
  std::atomic<std::thread::id> dispatch_thread_{};
};

}  // namespace transport
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__TRANSPORT__SUBSCRIPTION_REGISTRY_HPP_
