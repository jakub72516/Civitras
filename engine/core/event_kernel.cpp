#include "event_kernel.hpp"

#include <algorithm>
#include <stdexcept>

namespace civitas::core {

std::uint64_t EventKernel::schedule(SimTime time, int priority, std::string type, Json data, std::string source) {
  if (time < currentTime_)
    throw std::invalid_argument("cannot schedule event in the past (" + std::to_string(time) + " < " +
                                std::to_string(currentTime_) + ")");
  if (time > currentTime_ + 100LL * 365 * 24 * 60)
    throw std::invalid_argument("event time is outside the supported 100-year horizon");
  Event e;
  e.time = time;
  e.priority = priority;
  e.seq = nextSeq_++;
  e.id = nextId_++;
  e.type = std::move(type);
  e.data = std::move(data);
  e.source = std::move(source);
  active_.insert(e.id);
  heap_.push(std::move(e));
  return nextId_ - 1;
}

bool EventKernel::cancel(std::uint64_t eventId) {
  auto it = active_.find(eventId);
  if (it == active_.end()) return false;
  active_.erase(it);
  ++cancelled_;
  return true;
}

SimTime EventKernel::nextTime() const {
  if (active_.empty()) return currentTime_;
  // Heap can contain stale (cancelled) entries; find the earliest active event.
  auto copy = heap_;
  while (!copy.empty()) {
    const auto& e = copy.top();
    if (active_.count(e.id)) return e.time;
    copy.pop();
  }
  return currentTime_;
}

bool EventKernel::popNext(Event& out) {
  while (!heap_.empty()) {
    Event e = heap_.top();
    heap_.pop();
    if (!active_.erase(e.id)) continue;
    currentTime_ = e.time;
    ++processed_;
    out = std::move(e);
    return true;
  }
  return false;
}

bool EventKernel::peekNext(Event& out) const {
  auto copy = heap_;
  while (!copy.empty()) {
    if (active_.count(copy.top().id)) {
      out = copy.top();
      return true;
    }
    copy.pop();
  }
  return false;
}

std::size_t EventKernel::processNextBatch(const std::function<void(const Event&)>& handler, SimTime* outTime) {
  Event first;
  if (!popNext(first)) return 0;
  const SimTime batchTime = first.time;
  if (outTime) *outTime = batchTime;
  std::size_t count = 0;
  auto dispatch = [&](const Event& e) {
    ++count;
    handler(e);
  };
  dispatch(first);
  while (count < kMaxBatchEvents) {
    Event e;
    // Peek at earliest active event without advancing time beyond batchTime.
    auto copy = heap_;
    bool found = false;
    while (!copy.empty()) {
      if (active_.count(copy.top().id)) {
        found = true;
        break;
      }
      copy.pop();
    }
    if (!found || copy.top().time != batchTime) break;
    if (!popNext(e)) break;
    if (e.time != batchTime) {
      // Should not happen, but keep ordering safe by re-queueing.
      active_.insert(e.id);
      heap_.push(std::move(e));
      break;
    }
    dispatch(e);
  }
  if (count >= kMaxBatchEvents) throw std::runtime_error("event batch limit exceeded (possible zero-delay event cycle)");
  return count;
}

Json EventKernel::toJson() const {
  Json o = Json::object();
  o["next_seq"] = static_cast<std::uint64_t>(nextSeq_);
  o["next_id"] = static_cast<std::uint64_t>(nextId_);
  o["processed"] = static_cast<std::uint64_t>(processed_);
  o["cancelled"] = static_cast<std::uint64_t>(cancelled_);
  o["current_time"] = currentTime_;
  Json events = Json::array();
  // Serialize in a canonical order independent of heap layout.
  std::vector<Event> activeEvents;
  auto copy = heap_;
  while (!copy.empty()) {
    if (active_.count(copy.top().id)) activeEvents.push_back(copy.top());
    copy.pop();
  }
  std::sort(activeEvents.begin(), activeEvents.end(), [](const Event& a, const Event& b) {
    if (a.time != b.time) return a.time < b.time;
    if (a.priority != b.priority) return a.priority < b.priority;
    return a.seq < b.seq;
  });
  for (const auto& e : activeEvents) {
    Json ej = Json::object();
    ej["time"] = e.time;
    ej["priority"] = e.priority;
    ej["seq"] = static_cast<std::uint64_t>(e.seq);
    ej["id"] = static_cast<std::uint64_t>(e.id);
    ej["type"] = e.type;
    ej["data"] = e.data;
    ej["source"] = e.source;
    events.push_back(std::move(ej));
  }
  o["events"] = std::move(events);
  return o;
}

void EventKernel::fromJson(const Json& j) {
  nextSeq_ = static_cast<std::uint64_t>(j.at("next_seq").asInt());
  nextId_ = static_cast<std::uint64_t>(j.at("next_id").asInt());
  processed_ = static_cast<std::uint64_t>(j.at("processed").asInt());
  cancelled_ = static_cast<std::uint64_t>(j.at("cancelled").asInt());
  currentTime_ = j.at("current_time").asInt();
  heap_ = {};
  active_.clear();
  for (const auto& ej : j.at("events").asArray()) {
    Event e;
    e.time = ej.at("time").asInt();
    e.priority = static_cast<int>(ej.at("priority").asInt());
    e.seq = static_cast<std::uint64_t>(ej.at("seq").asInt());
    e.id = static_cast<std::uint64_t>(ej.at("id").asInt());
    e.type = ej.at("type").asString();
    e.data = ej.at("data");
    e.source = ej.at("source").asString();
    active_.insert(e.id);
    heap_.push(std::move(e));
  }
}

void EventKernel::rebuildHeap() {
  std::priority_queue<Event, std::vector<Event>, EventOrder> fresh;
  for (const auto& e : storage_) fresh.push(e);
  heap_ = std::move(fresh);
  storage_.clear();
}

} // namespace civitas::core
