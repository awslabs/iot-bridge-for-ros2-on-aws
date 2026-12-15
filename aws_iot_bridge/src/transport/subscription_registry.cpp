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

#include "aws_iot_bridge/transport/subscription_registry.hpp"

#include <algorithm>
#include <exception>
#include <string>
#include <utility>
#include <vector>

#include "rclcpp/rclcpp.hpp"

namespace aws_iot_bridge
{
namespace transport
{

namespace
{
std::vector<std::string> levels(const std::string & s)
{
  std::vector<std::string> out;
  size_t start = 0;
  while (true) {
    const size_t slash = s.find('/', start);
    if (slash == std::string::npos) {
      out.push_back(s.substr(start));
      return out;
    }
    out.push_back(s.substr(start, slash - start));
    start = slash + 1;
  }
}

rclcpp::Logger logger()
{
  return rclcpp::get_logger("aws_iot_bridge.transport");
}
}  // namespace

bool SubscriptionRegistry::topic_matches(const std::string & filter, const std::string & topic)
{
  if (filter.empty() || topic.empty()) {
    return false;
  }
  if (topic[0] == '$' && (filter[0] == '+' || filter[0] == '#')) {
    return false;  // MQTT: first-level wildcards don't match $-topics
  }
  const auto f = levels(filter);
  const auto t = levels(topic);
  for (size_t i = 0; i < f.size(); ++i) {
    if (f[i] == "#") {
      return true;  // matches the parent level and everything below
    }
    if (i >= t.size()) {
      return false;
    }
    if (f[i] != "+" && f[i] != t[i]) {
      return false;
    }
  }
  return f.size() == t.size();
}

SubscriptionRegistry::AddResult SubscriptionRegistry::add(
  const std::string & filter, Qos qos, MessageCallback cb)
{
  std::lock_guard<std::mutex> lock(mutex_);
  AddResult r;
  r.id = next_id_++;
  entries_.emplace(r.id, Entry{filter, qos, std::move(cb)});
  FilterState & fs = filters_[filter];
  const bool upgrade = fs.refs > 0 && static_cast<int>(qos) > static_cast<int>(fs.qos);
  if (fs.refs == 0 || upgrade) {
    fs.qos = (fs.refs == 0) ? qos : std::max(fs.qos, qos);
    if (connected_) {
      r.send_subscribe = true;
    } else {
      pending_.insert(filter);  // sent once by connection_up()
    }
  }
  fs.refs++;
  r.broker_qos = fs.qos;
  return r;
}

std::vector<std::pair<std::string, Qos>> SubscriptionRegistry::connection_up(bool session_present)
{
  std::lock_guard<std::mutex> lock(mutex_);
  connected_ = true;
  std::vector<std::pair<std::string, Qos>> out;
  for (auto & [filter, fs] : filters_) {
    if (!session_present || pending_.count(filter)) {
      fs.acked = false;  // acked again by its SUBACK
      out.emplace_back(filter, fs.qos);
    } else {
      fs.acked = true;  // the resumed session still holds it
    }
  }
  pending_.clear();
  return out;
}

void SubscriptionRegistry::connection_down()
{
  std::lock_guard<std::mutex> lock(mutex_);
  connected_ = false;
  for (auto & [filter, fs] : filters_) {
    fs.acked = false;
  }
}

void SubscriptionRegistry::subscribe_acked(const std::string & filter)
{
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = filters_.find(filter);
  if (it != filters_.end()) {
    it->second.acked = true;
  }
}

void SubscriptionRegistry::subscribe_failed(const std::string & filter)
{
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = filters_.find(filter);
  if (it != filters_.end()) {
    it->second.acked = false;
    pending_.insert(filter);
  }
}

bool SubscriptionRegistry::is_acked(SubscriptionId id) const
{
  std::lock_guard<std::mutex> lock(mutex_);
  const auto entry = entries_.find(id);
  if (entry == entries_.end()) {
    return false;
  }
  const auto fs = filters_.find(entry->second.filter);
  return fs != filters_.end() && fs->second.acked;
}

void SubscriptionRegistry::lock_dispatch_unless_reentrant(std::unique_lock<std::mutex> & lock)
{
  if (dispatch_thread_.load() != std::this_thread::get_id()) {
    lock.lock();  // wait for any in-flight callback to complete
  }
}

SubscriptionRegistry::RemoveResult SubscriptionRegistry::remove(SubscriptionId id)
{
  std::unique_lock<std::mutex> dispatch_lock(dispatch_mutex_, std::defer_lock);
  lock_dispatch_unless_reentrant(dispatch_lock);

  std::lock_guard<std::mutex> lock(mutex_);
  RemoveResult r;
  auto it = entries_.find(id);
  if (it == entries_.end()) {
    return r;
  }
  r.found = true;
  r.filter = it->second.filter;
  entries_.erase(it);
  auto fit = filters_.find(r.filter);
  if (fit != filters_.end() && --fit->second.refs == 0) {
    filters_.erase(fit);
    pending_.erase(r.filter);
    r.send_unsubscribe = connected_;
  }
  return r;
}

bool SubscriptionRegistry::alive(SubscriptionId id) const
{
  std::lock_guard<std::mutex> lock(mutex_);
  return entries_.count(id) > 0;
}

size_t SubscriptionRegistry::dispatch(const std::string & topic, const std::string & payload)
{
  std::lock_guard<std::mutex> dispatch_lock(dispatch_mutex_);
  dispatch_thread_.store(std::this_thread::get_id());

  std::vector<std::pair<SubscriptionId, MessageCallback>> matched;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto & [id, e] : entries_) {
      if (topic_matches(e.filter, topic)) {
        matched.emplace_back(id, e.cb);
      }
    }
  }
  size_t invoked = 0;
  for (auto & [id, cb] : matched) {
    if (!alive(id)) {
      continue;  // removed by an earlier callback in this dispatch
    }
    ++invoked;
    try {
      cb(topic, payload);
    } catch (const std::exception & e) {
      RCLCPP_ERROR(logger(), "callback for %s threw: %s", topic.c_str(), e.what());
    } catch (...) {
      RCLCPP_ERROR(logger(), "callback for %s threw a non-std exception", topic.c_str());
    }
  }
  RCLCPP_DEBUG(
    logger(), "rx %s (%zu bytes) -> %zu handler(s)", topic.c_str(), payload.size(), invoked);
  dispatch_thread_.store(std::thread::id{});
  return invoked;
}

SubscriptionId SubscriptionRegistry::add_callback(Callbacks & callbacks, std::function<void()> cb)
{
  std::lock_guard<std::mutex> lock(mutex_);
  const SubscriptionId id = next_id_++;
  callbacks.emplace(id, std::move(cb));
  return id;
}

void SubscriptionRegistry::remove_callback(Callbacks & callbacks, SubscriptionId id)
{
  std::unique_lock<std::mutex> dispatch_lock(dispatch_mutex_, std::defer_lock);
  lock_dispatch_unless_reentrant(dispatch_lock);
  std::lock_guard<std::mutex> lock(mutex_);
  callbacks.erase(id);
}

void SubscriptionRegistry::fire(Callbacks & callbacks, const char * what)
{
  std::lock_guard<std::mutex> dispatch_lock(dispatch_mutex_);
  dispatch_thread_.store(std::this_thread::get_id());
  std::vector<std::pair<SubscriptionId, std::function<void()>>> snapshot;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    snapshot.assign(callbacks.begin(), callbacks.end());
  }
  for (auto & [id, cb] : snapshot) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (!callbacks.count(id)) {
        continue;
      }
    }
    try {
      cb();
    } catch (const std::exception & e) {
      RCLCPP_ERROR(logger(), "%s callback threw: %s", what, e.what());
    } catch (...) {
      RCLCPP_ERROR(logger(), "%s callback threw a non-std exception", what);
    }
  }
  dispatch_thread_.store(std::thread::id{});
}

SubscriptionId SubscriptionRegistry::add_connect(ConnectCallback cb)
{
  return add_callback(connect_cbs_, std::move(cb));
}

void SubscriptionRegistry::remove_connect(SubscriptionId id)
{
  remove_callback(connect_cbs_, id);
}

void SubscriptionRegistry::fire_connect()
{
  fire(connect_cbs_, "on_connect");
}

SubscriptionId SubscriptionRegistry::add_acked(AckedCallback cb)
{
  return add_callback(acked_cbs_, std::move(cb));
}

void SubscriptionRegistry::remove_acked(SubscriptionId id)
{
  remove_callback(acked_cbs_, id);
}

void SubscriptionRegistry::fire_acked()
{
  fire(acked_cbs_, "on_acked");
}

size_t SubscriptionRegistry::count(const std::string & filter) const
{
  std::lock_guard<std::mutex> lock(mutex_);
  size_t n = 0;
  for (const auto & [id, e] : entries_) {
    if (e.filter == filter) {
      ++n;
    }
  }
  return n;
}

size_t SubscriptionRegistry::size() const
{
  std::lock_guard<std::mutex> lock(mutex_);
  return entries_.size();
}

}  // namespace transport
}  // namespace aws_iot_bridge
