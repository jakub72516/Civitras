// Metric time-series storage and subsystem declaration. The engine produces
// logical metrics only; wall-clock profiling belongs to the host application.
#pragma once

#include "../core/json.hpp"
#include "../core/event_kernel.hpp"
#include "../core/subsystem.hpp"

#include <vector>

namespace civitas::metrics {

class MetricsRecorder {
public:
  void configure(std::int64_t interval_minutes, std::size_t max_samples = 200000);
  void add(core::SimTime time, core::Json sample);
  const std::vector<core::Json>& samples() const { return samples_; }
  const core::Json* latest() const;
  const core::Json* atOrBefore(core::SimTime time) const;
  std::int64_t intervalMinutes() const { return interval_; }
  core::SubsystemInfo describe() const;
  core::Json toJson() const;
  void fromJson(const core::Json& j);

private:
  std::int64_t interval_ = 30;
  std::size_t maxSamples_ = 200000;
  std::vector<core::Json> samples_;
};

} // namespace civitas::metrics
