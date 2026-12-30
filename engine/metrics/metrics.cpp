#include "metrics.hpp"

#include <algorithm>

namespace civitas::metrics {

using core::Json;
using core::SimTime;

void MetricsRecorder::configure(std::int64_t interval_minutes, std::size_t max_samples) {
  interval_ = std::max<std::int64_t>(1, interval_minutes);
  maxSamples_ = std::max<std::size_t>(2, max_samples);
}

void MetricsRecorder::add(SimTime time, Json sample) {
  // Keep samples ordered; the engine calls this with non-decreasing time.
  if (!samples_.empty() && samples_.back().at("sim_time").asInt() == time) {
    samples_.back() = std::move(sample);
    return;
  }
  if (!samples_.empty() && samples_.back().at("sim_time").asInt() > time) {
    auto it = std::lower_bound(samples_.begin(), samples_.end(), time,
                               [](const Json& s, SimTime t) { return s.at("sim_time").asInt() < t; });
    samples_.insert(it, std::move(sample));
  } else {
    samples_.push_back(std::move(sample));
  }
  if (samples_.size() > maxSamples_) {
    // Downsample by 2 to bound memory while preserving the full time range.
    std::vector<Json> reduced;
    reduced.reserve(samples_.size() / 2 + 1);
    for (std::size_t i = 0; i < samples_.size(); i += 2) reduced.push_back(std::move(samples_[i]));
    if ((samples_.size() - 1) % 2 != 0) reduced.push_back(std::move(samples_.back()));
    samples_ = std::move(reduced);
  }
}

const Json* MetricsRecorder::latest() const { return samples_.empty() ? nullptr : &samples_.back(); }

const Json* MetricsRecorder::atOrBefore(SimTime time) const {
  const Json* best = nullptr;
  for (const auto& s : samples_) {
    if (s.at("sim_time").asInt() <= time) best = &s;
    else break;
  }
  return best;
}

core::SubsystemInfo MetricsRecorder::describe() const {
  core::SubsystemInfo i;
  i.name = "metrics";
  i.description = "Derived KPI time series, state hashes and observer output. Not an input to simulation state.";
  i.state_fields = {"samples"};
  i.inputs = {"all subsystem states", "plugin metric hooks"};
  i.outputs = {"metrics.ndjson", "result.json", "viewer timeline"};
  i.dependencies = {"world", "agents", "mobility", "economy", "services", "environment", "policies"};
  i.cadence_minutes = interval_;
  i.metrics = {"population", "employment_rate", "gdp_annualized", "municipal_budget", "avg_commute_minutes",
               "mode_share", "congestion_ratio", "service_coverage", "aqi", "temperature_c", "state_hash"};
  return i;
}

Json MetricsRecorder::toJson() const {
  Json o = Json::object();
  o["interval_minutes"] = interval_;
  Json a = Json::array();
  for (const auto& s : samples_) a.push_back(s);
  o["samples"] = std::move(a);
  return o;
}

void MetricsRecorder::fromJson(const Json& j) {
  interval_ = j.at("interval_minutes").asInt();
  samples_.clear();
  for (const auto& s : j.at("samples").asArray()) samples_.push_back(s);
}

} // namespace civitas::metrics
