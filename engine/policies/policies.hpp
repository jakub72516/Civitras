#pragma once
#include "../core/subsystem.hpp"
#include "../world/world.hpp"

#include <cmath>
#include <map>
#include <string>

namespace civitas::policies {

using core::Json;
using core::SimTime;

class Policies {
public:
  core::SubsystemInfo describe() const;
  void initialize(const world::World& world);
  bool set(const std::string& name, double value, std::string* error = nullptr);
  double get(const std::string& name, double fallback = 0.0) const;
  double* mutableValue(const std::string& name);
  bool has(const std::string& name) const { return values_.count(name) > 0; }
  bool inBounds(const std::string& name, double value) const {
    auto it = bounds_.find(name);
    if (it == bounds_.end()) return std::isfinite(value);
    return std::isfinite(value) && value >= it->second.first - 1e-9 && value <= it->second.second + 1e-9;
  }
  const std::map<std::string, double>& values() const { return values_; }
  Json toJson() const;
  void fromJson(const Json& j);
  Json inspect() const;

  void noteTick(SimTime now) { last_tick_ = now; }
  SimTime lastTick() const { return last_tick_; }

private:
  std::map<std::string, double> values_;
  std::map<std::string, double> defaults_;
  std::map<std::string, std::pair<double, double>> bounds_;
  SimTime last_tick_ = 0;
};

} // namespace civitas::policies
