// Deterministic discrete-event kernel.
// Ordering: (simulation time, priority ascending, scheduling sequence ascending).
// Lower priority numbers are processed first. Sequence numbers are assigned
// monotonically by the kernel and are never reused, giving stable tie-breaking.
#pragma once

#include "json.hpp"

#include <cstdint>
#include <functional>
#include <queue>
#include <set>
#include <string>
#include <vector>

namespace civitas::core {

using SimTime = std::int64_t; // integer simulation minutes since run epoch

struct Event {
  SimTime time = 0;
  int priority = 0;
  std::uint64_t seq = 0;
  std::uint64_t id = 0;
  std::string type;
  Json data = Json::object();
  std::string source;
};

struct EventOrder {
  // Returns true when a is later than b.
  bool operator()(const Event& a, const Event& b) const {
    if (a.time != b.time) return a.time > b.time;
    if (a.priority != b.priority) return a.priority > b.priority;
    return a.seq > b.seq;
  }
};

class EventKernel {
public:
  static constexpr std::size_t kMaxBatchEvents = 1'000'000;

  std::uint64_t schedule(SimTime time, int priority, std::string type, Json data, std::string source);
  bool cancel(std::uint64_t eventId);
  bool isPending(std::uint64_t eventId) const { return active_.count(eventId) > 0; }
  bool empty() const { return active_.empty(); }
  std::size_t pending() const { return active_.size(); }
  SimTime nextTime() const;
  SimTime currentTime() const { return currentTime_; }
  void setCurrentTime(SimTime t) { currentTime_ = t; }

  // Processes all events at the earliest scheduled time, including events
  // scheduled at that same time by handlers, up to kMaxBatchEvents.
  // Returns the batch time via outTime and number of events processed.
  std::size_t processNextBatch(const std::function<void(const Event&)>& handler, SimTime* outTime = nullptr);

  // Pops one event (for diagnostics/tests); returns false if empty.
  bool popNext(Event& out);
  bool peekNext(Event& out) const;

  Json toJson() const;
  void fromJson(const Json& j);

  std::uint64_t totalScheduled() const { return nextSeq_ > 0 ? nextSeq_ - 1 : 0; }
  std::uint64_t totalProcessed() const { return processed_; }
  std::uint64_t totalCancelled() const { return cancelled_; }

private:
  void rebuildHeap();
  std::priority_queue<Event, std::vector<Event>, EventOrder> heap_;
  std::vector<Event> storage_; // serialization view only
  std::set<std::uint64_t> active_;
  std::uint64_t nextSeq_ = 1;
  std::uint64_t nextId_ = 1;
  std::uint64_t processed_ = 0;
  std::uint64_t cancelled_ = 0;
  SimTime currentTime_ = 0;
};

} // namespace civitas::core
