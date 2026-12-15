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

#include "aws_iot_bridge/transport/greengrass_ipc_client.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "aws/common/error.h"
#include "aws/crt/Api.h"
#include "aws/greengrass/GreengrassCoreIpcClient.h"
#include "aws/greengrass/GreengrassCoreIpcModel.h"
#include "aws_iot_bridge/transport/transport_error.hpp"
#include "rclcpp/rclcpp.hpp"

namespace aws_iot_bridge
{
namespace transport
{

namespace
{

namespace gg = Aws::Greengrass;
namespace rpc = Aws::Eventstreamrpc;

rclcpp::Logger logger()
{
  return rclcpp::get_logger("aws_iot_bridge.transport");
}

std::string describe(const rpc::RpcError & error)
{
  std::string s = error.StatusToString().c_str();
  if (error.crtError != 0) {
    s += std::string(" (") + aws_error_debug_str(error.crtError) + ")";
  }
  return s;
}

// "" for a response, else why there is none.
template<typename Result>
std::string describe_result(const Result & result)
{
  if (result) {
    return "";
  }
  if (const auto * error = result.GetOperationError()) {
    const auto message = error->GetMessage();
    std::string s = error->GetModelName().c_str();
    if (message.has_value()) {
      s += std::string(": ") + message->c_str();
    }
    return s;
  }
  return describe(result.GetRpcError());
}

gg::QOS to_ipc_qos(Qos qos)
{
  return qos == Qos::AtLeastOnce ? gg::QOS_AT_LEAST_ONCE : gg::QOS_AT_MOST_ONCE;
}

constexpr char kNotConnected[] = "the Greengrass IPC connection is down";

}  // namespace

class GreengrassIpcClient::Impl
{
public:
  using MessageFn = std::function<void (const std::string &, const std::string &)>;

  ~Impl() {stop();}

  void start(Events events);
  void stop();
  void publish(
    const std::string & topic, const std::string & payload, Qos qos, PublishCallback on_done);
  void subscribe(const std::string & filter, Qos qos, SubAckCallback on_suback);
  void unsubscribe(const std::string & filter);

private:
  // One IPC connection. The lifecycle handler must outlive the client.
  struct Link;
  class Lifecycle : public rpc::ConnectionLifecycleHandler
  {
public:
    Lifecycle(Impl * impl, uint64_t generation)
    : impl_(impl), generation_(generation) {}
    void OnDisconnectCallback(rpc::RpcError status) override
    {
      impl_->link_lost(generation_, describe(status));
    }
    bool OnErrorCallback(rpc::RpcError status) override
    {
      RCLCPP_WARN(logger(), "Greengrass IPC error: %s", describe(status).c_str());
      return true;  // close the connection; it is reopened
    }

private:
    Impl * impl_;
    uint64_t generation_;
  };
  struct Link
  {
    Link(Impl * impl, uint64_t generation)
    : generation(generation), lifecycle(impl, generation),
      client(std::make_unique<gg::GreengrassCoreIpcClient>(
          *Aws::Crt::ApiHandle::GetOrCreateStaticDefaultClientBootstrap())) {}
    ~Link()
    {
      client->Close();
    }
    uint64_t generation;
    Lifecycle lifecycle;
    std::unique_ptr<gg::GreengrassCoreIpcClient> client;  // destroyed before lifecycle
  };

  class StatusHandler : public gg::SubscribeToIoTCoreConnectionStatusStreamHandler
  {
public:
    StatusHandler(Impl * impl, uint64_t generation)
    : impl_(impl), generation_(generation) {}
    void OnStreamEvent(gg::IoTCoreConnectionStatusEvent * event) override
    {
      const auto inner = event->GetConnectionStatusEvent();
      const auto status =
        inner.has_value() ? inner->GetStatus() : Aws::Crt::Optional<gg::ConnectionStatus>();
      if (status.has_value()) {
        impl_->status_changed(generation_, *status == gg::CONNECTION_STATUS_CONNECTED);
      }
    }
    void OnStreamClosed() override
    {
      // Without the status nothing says when to resubscribe: start again.
      impl_->link_lost(generation_, "the connection status stream closed");
    }

private:
    Impl * impl_;
    uint64_t generation_;
  };

  class MessageHandler : public gg::SubscribeToIoTCoreStreamHandler
  {
public:
    explicit MessageHandler(MessageFn message)
    : message_(std::move(message)) {}
    void OnStreamEvent(gg::IoTCoreMessage * event) override
    {
      const auto message = event->GetMessage();
      if (!message.has_value()) {
        return;
      }
      const auto topic = message->GetTopicName();
      const auto payload = message->GetPayload();
      if (!topic.has_value()) {
        return;
      }
      message_(
        std::string(topic->c_str(), topic->size()),
        payload.has_value() ? std::string(payload->begin(), payload->end()) : std::string());
    }

private:
    MessageFn message_;
  };

  // A request in flight: destroyed future, operation, then the link it runs on.
  template<typename Op>
  struct Call
  {
    std::shared_ptr<Link> link;
    std::shared_ptr<Op> op;
    std::future<rpc::RpcError> activated;
  };

  // A subscription's stream. On a QoS upgrade the new stream replaces the old
  // one only once it is active, so no message is missed meanwhile.
  struct Stream
  {
    std::shared_ptr<Link> link;  // destroyed after the operations on it
    std::shared_ptr<gg::SubscribeToIoTCoreOperation> op;
    std::shared_ptr<gg::SubscribeToIoTCoreOperation> replaced;
  };

  std::string open_link();
  void link_lost(uint64_t generation, const std::string & reason);
  void status_changed(uint64_t generation, bool connected);
  void supervise();
  void work();
  void enqueue(std::function<void()> task);
  // Takes everything on the current link out of this object, to be destroyed
  // (outside the lock: destroying an operation waits for its callbacks).
  std::vector<std::shared_ptr<void>> take_link();

  Aws::Crt::ApiHandle api_;  // first: outlives the SDK objects below
  Events events_;
  std::recursive_mutex events_mutex_;  // one connection event at a time, in order

  std::mutex mutex_;  // guards everything below
  std::condition_variable cv_;
  bool started_ = false;
  bool stopping_ = false;
  bool link_lost_ = false;  // the supervisor reopens the link
  bool iot_connected_ = false;  // last reported to events_
  bool new_link_ = true;  // no CONNECTED reported since the link opened
  uint64_t generation_ = 0;  // the current link's; callbacks of older ones are ignored
  std::shared_ptr<Link> link_;
  std::shared_ptr<gg::SubscribeToIoTCoreConnectionStatusOperation> status_op_;
  std::map<std::string, Stream> streams_;
  std::deque<std::function<void()>> tasks_;
  std::thread supervisor_;
  std::thread worker_;
};

void GreengrassIpcClient::Impl::start(Events events)
{
  events_ = std::move(events);
  {
    std::lock_guard<std::mutex> lock(mutex_);
    started_ = true;
  }
  worker_ = std::thread([this]() {work();});
  const std::string error = open_link();
  if (!error.empty()) {
    stop();
    throw TransportError("Greengrass transport: " + error);
  }
  supervisor_ = std::thread([this]() {supervise();});
}

std::string GreengrassIpcClient::Impl::open_link()
{
  uint64_t generation;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    generation = generation_;
  }
  auto link = std::make_shared<Link>(this, generation);
  const auto connected = link->client->Connect(link->lifecycle).get();
  if (!connected) {
    return "cannot connect to Greengrass IPC: " + describe(connected);
  }
  {
    // Stored before the status subscription, whose first event may come at
    // once and lead to subscribe() calls.
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopping_ || generation != generation_) {
      return "the Greengrass IPC connection closed while opening";
    }
    link_ = link;
    link_lost_ = false;
    new_link_ = true;
  }
  auto status_op = link->client->NewSubscribeToIoTCoreConnectionStatus(
    std::make_shared<StatusHandler>(this, generation));
  {
    std::lock_guard<std::mutex> lock(mutex_);
    status_op_ = status_op;
  }
  const auto activated = status_op->Activate(gg::SubscribeToIoTCoreConnectionStatusRequest()).get();
  std::string error = activated ? describe_result(status_op->GetResult().get()) :
    describe(activated);
  if (!error.empty()) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (generation == generation_) {
        ++generation_;
        link_lost_ = true;
      }
    }
    return "SubscribeToIoTCoreConnectionStatus failed (" + error + "). The bridge needs a "
           "Greengrass runtime with this IPC operation: Greengrass Lite 2.7.0 or later, or a "
           "Greengrass Nucleus release that has it";
  }
  RCLCPP_INFO(logger(), "connected to Greengrass IPC");
  return "";
}

void GreengrassIpcClient::Impl::link_lost(uint64_t generation, const std::string & reason)
{
  std::lock_guard<std::recursive_mutex> events_lock(events_mutex_);
  bool report = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopping_ || generation != generation_) {
      return;
    }
    ++generation_;
    link_lost_ = true;
    report = iot_connected_;
    iot_connected_ = false;
  }
  cv_.notify_all();
  RCLCPP_WARN(logger(), "Greengrass IPC connection lost: %s", reason.c_str());
  if (report) {
    events_.disconnected("Greengrass IPC connection lost: " + reason);
  }
}

void GreengrassIpcClient::Impl::status_changed(uint64_t generation, bool connected)
{
  std::lock_guard<std::recursive_mutex> events_lock(events_mutex_);
  bool session_present = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    // The runtime also repeats the status, e.g. when another component
    // subscribes to it: only changes are reported.
    if (stopping_ || generation != generation_ || connected == iot_connected_) {
      return;
    }
    iot_connected_ = connected;
    if (connected) {
      session_present = !new_link_;
      new_link_ = false;
    }
  }
  if (connected) {
    events_.connected(session_present);
  } else {
    events_.disconnected("the Greengrass runtime lost its connection to AWS IoT Core");
  }
}

std::vector<std::shared_ptr<void>> GreengrassIpcClient::Impl::take_link()
{
  // Operations first, then the link they run on.
  std::vector<std::shared_ptr<void>> out;
  for (auto & [filter, stream] : streams_) {
    out.push_back(std::move(stream.op));
    out.push_back(std::move(stream.replaced));
    out.push_back(std::move(stream.link));
  }
  streams_.clear();
  out.push_back(std::move(status_op_));
  out.push_back(std::move(link_));
  return out;
}

void GreengrassIpcClient::Impl::supervise()
{
  auto backoff = std::chrono::seconds(1);
  std::unique_lock<std::mutex> lock(mutex_);
  while (true) {
    cv_.wait(lock, [this]() {return stopping_ || link_lost_;});
    if (stopping_) {
      return;
    }
    auto old = take_link();
    lock.unlock();
    for (auto & p : old) {
      p.reset();  // in order
    }
    const std::string error = open_link();
    lock.lock();
    if (error.empty()) {
      backoff = std::chrono::seconds(1);
      continue;
    }
    RCLCPP_WARN(
      logger(), "%s; retrying in %d s", error.c_str(), static_cast<int>(backoff.count()));
    link_lost_ = true;
    if (cv_.wait_for(lock, backoff, [this]() {return stopping_;})) {
      return;
    }
    backoff = std::min(backoff * 2, std::chrono::seconds(30));
  }
}

void GreengrassIpcClient::Impl::work()
{
  std::unique_lock<std::mutex> lock(mutex_);
  while (true) {
    cv_.wait(lock, [this]() {return stopping_ || !tasks_.empty();});
    if (stopping_) {
      return;
    }
    auto task = std::move(tasks_.front());
    tasks_.pop_front();
    lock.unlock();
    task();
    task = nullptr;  // its operations are destroyed outside the lock
    lock.lock();
  }
}

void GreengrassIpcClient::Impl::enqueue(std::function<void()> task)
{
  {
    std::lock_guard<std::mutex> lock(mutex_);
    tasks_.push_back(std::move(task));
  }
  cv_.notify_all();
}

void GreengrassIpcClient::Impl::stop()
{
  std::vector<std::shared_ptr<void>> old;
  std::deque<std::function<void()>> abandoned;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!started_ || stopping_) {
      return;
    }
    stopping_ = true;
  }
  cv_.notify_all();
  if (supervisor_.joinable()) {
    supervisor_.join();
  }
  {
    std::lock_guard<std::mutex> lock(mutex_);
    old = take_link();
  }
  // Closing the link answers what the worker may be waiting for.
  for (auto & p : old) {
    p.reset();
  }
  if (worker_.joinable()) {
    worker_.join();
  }
  std::lock_guard<std::mutex> lock(mutex_);
  abandoned.swap(tasks_);
}

void GreengrassIpcClient::Impl::publish(
  const std::string & topic, const std::string & payload, Qos qos, PublishCallback on_done)
{
  std::shared_ptr<Link> link;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    link = link_lost_ ? nullptr : link_;
  }
  if (!link) {
    enqueue(
      [on_done]() {
        if (on_done) {
          PublishResult result;
          result.error = kNotConnected;
          on_done(result);
        }
      });
    return;
  }
  gg::PublishToIoTCoreRequest request;
  request.SetTopicName(Aws::Crt::String(topic.c_str(), topic.size()));
  request.SetQos(to_ipc_qos(qos));
  request.SetPayload(Aws::Crt::Vector<uint8_t>(payload.begin(), payload.end()));
  auto call = std::make_shared<Call<gg::PublishToIoTCoreOperation>>();
  call->link = link;
  call->op = link->client->NewPublishToIoTCore();
  call->activated = call->op->Activate(request);
  enqueue(
    [call = std::move(call), on_done]() mutable {
      PublishResult result;
      const auto sent = call->activated.get();
      result.error = sent ? describe_result(call->op->GetResult().get()) : describe(sent);
      call.reset();
      if (on_done) {
        on_done(result);
      }
    });
}

void GreengrassIpcClient::Impl::subscribe(
  const std::string & filter, Qos qos, SubAckCallback on_suback)
{
  std::shared_ptr<Link> link;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    link = link_lost_ ? nullptr : link_;
  }
  if (!link) {
    enqueue(
      [on_suback]() {
        SubAck ack;
        ack.error = kNotConnected;
        on_suback(ack);
      });
    return;
  }
  auto call = std::make_shared<Call<gg::SubscribeToIoTCoreOperation>>();
  call->link = link;
  call->op = link->client->NewSubscribeToIoTCore(
    std::make_shared<MessageHandler>(events_.message));
  gg::SubscribeToIoTCoreRequest request;
  request.SetTopicName(Aws::Crt::String(filter.c_str(), filter.size()));
  request.SetQos(to_ipc_qos(qos));
  bool current = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    current = link == link_;
    if (current) {
      Stream & stream = streams_[filter];
      if (stream.op) {
        stream.replaced = std::move(stream.op);
      }
      stream.link = link;
      stream.op = call->op;
    }
  }
  if (!current) {
    enqueue(
      [on_suback]() {
        SubAck ack;
        ack.error = kNotConnected;
        on_suback(ack);
      });
    return;
  }
  call->activated = call->op->Activate(request);
  enqueue(
    [this, call = std::move(call), filter, qos, on_suback]() mutable {
      SubAck ack;
      const auto sent = call->activated.get();
      ack.error = sent ? describe_result(call->op->GetResult().get()) : describe(sent);
      std::shared_ptr<gg::SubscribeToIoTCoreOperation> done;  // the stream this one replaces
      {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = streams_.find(filter);
        if (it != streams_.end() && it->second.op == call->op) {
          if (ack.error.empty()) {
            done = std::move(it->second.replaced);
          } else if (it->second.replaced) {
            it->second.op = std::move(it->second.replaced);  // keep the old stream
          } else {
            streams_.erase(it);
          }
        }
      }
      if (done) {
        done->Close().get();
      }
      done.reset();  // before the link it runs on
      call.reset();
      if (ack.error.empty()) {
        ack.reason_codes = {static_cast<int>(qos)};
      }
      on_suback(ack);
    });
}

void GreengrassIpcClient::Impl::unsubscribe(const std::string & filter)
{
  auto stream = std::make_shared<Stream>();
  {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = streams_.find(filter);
    if (it == streams_.end()) {
      return;
    }
    *stream = std::move(it->second);
    streams_.erase(it);
  }
  // Closed on the worker: unsubscribe() may run inside the stream's own callback.
  enqueue(
    [stream]() {
      for (auto * op : {&stream->op, &stream->replaced}) {
        if (*op) {
          (*op)->Close().get();
          op->reset();
        }
      }
    });
}

GreengrassIpcClient::GreengrassIpcClient()
: impl_(std::make_unique<Impl>()) {}

GreengrassIpcClient::~GreengrassIpcClient()
{
  stop();
}

bool GreengrassIpcClient::start(Events events)
{
  impl_->start(std::move(events));
  return true;
}

void GreengrassIpcClient::stop()
{
  impl_->stop();
}

bool GreengrassIpcClient::publish(
  const std::string & topic, const std::string & payload, Qos qos, PublishCallback on_done)
{
  impl_->publish(topic, payload, qos, std::move(on_done));
  return true;
}

bool GreengrassIpcClient::subscribe(
  const std::string & filter, Qos qos, SubAckCallback on_suback)
{
  impl_->subscribe(filter, qos, std::move(on_suback));
  return true;
}

bool GreengrassIpcClient::unsubscribe(const std::string & filter)
{
  impl_->unsubscribe(filter);
  return true;
}

}  // namespace transport
}  // namespace aws_iot_bridge
