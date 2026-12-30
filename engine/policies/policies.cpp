#include "policies.hpp"

#include <cmath>
#include <stdexcept>

namespace civitas::policies {

core::SubsystemInfo Policies::describe() const {
  core::SubsystemInfo i;
  i.name = "policies";
  i.description = "City policy levers with validated ranges. Effects are read explicitly by other subsystems and plugin hooks.";
  i.state_fields = {"policy values", "plugin-hook adjustments"};
  i.inputs = {"project policy definitions", "policy.change events", "plugin policy hooks"};
  i.outputs = {"policy values consumed by mobility, economy, services, environment, agents"};
  i.dependencies = {"plugins (optional)"};
  i.cadence_minutes = 1440;
  i.resource_limits = {{"values_clamped_to_definition", 1}};
  i.metrics = {"policy_count"};
  return i;
}

void Policies::initialize(const world::World& world) {
  values_.clear();
  defaults_.clear();
  bounds_.clear();
  for (const auto& d : world.policy_defs) {
    values_[d.name] = d.value;
    defaults_[d.name] = d.value;
    bounds_[d.name] = {d.min_value, d.max_value};
  }
  last_tick_ = 0;
}

bool Policies::set(const std::string& name, double value, std::string* error) {
  auto it = values_.find(name);
  if (it == values_.end()) {
    if (error) *error = "unknown policy '" + name + "'";
    return false;
  }
  if (!std::isfinite(value)) {
    if (error) *error = "policy '" + name + "' value is not finite";
    return false;
  }
  auto bit = bounds_.find(name);
  if (bit != bounds_.end()) {
    if (value < bit->second.first - 1e-12 || value > bit->second.second + 1e-12) {
      if (error)
        *error = "policy '" + name + "' value " + std::to_string(value) + " outside [" +
                 std::to_string(bit->second.first) + ", " + std::to_string(bit->second.second) + "]";
      return false;
    }
  }
  it->second = value;
  return true;
}

double Policies::get(const std::string& name, double fallback) const {
  auto it = values_.find(name);
  return it == values_.end() ? fallback : it->second;
}

double* Policies::mutableValue(const std::string& name) {
  auto it = values_.find(name);
  return it == values_.end() ? nullptr : &it->second;
}

core::Json Policies::toJson() const {
  Json o = Json::object();
  Json v = Json::object();
  for (const auto& [k, val] : values_) v[k] = val;
  o["values"] = std::move(v);
  o["last_tick"] = last_tick_;
  return o;
}

void Policies::fromJson(const Json& j) {
  values_.clear();
  for (const auto& [k, v] : j.at("values").asObject()) values_[k] = v.asDouble();
  last_tick_ = j.at("last_tick").asInt();
}

core::Json Policies::inspect() const {
  Json a = Json::array();
  for (const auto& [k, v] : values_) {
    Json o = Json::object();
    o["name"] = k;
    o["value"] = v;
    auto b = bounds_.find(k);
    if (b != bounds_.end()) {
      o["min"] = b->second.first;
      o["max"] = b->second.second;
    }
    a.push_back(std::move(o));
  }
  return a;
}

} // namespace civitas::policies
