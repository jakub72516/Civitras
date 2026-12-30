#pragma once
#include "../core/subsystem.hpp"
#include "../world/world.hpp"

#include <map>
#include <string>
#include <vector>

namespace civitas::core { class Simulation; }

namespace civitas::services {

using core::Json;
using core::SimTime;
using world::EntityId;

struct FacilityState {
  std::string id;
  std::string type;
  std::string name;
  double x = 0.0, y = 0.0;
  int capacity = 0;
  double radius_m = 1000.0;
  double operating_cost = 0.0;
  EntityId entity_id = 0;
  bool operational = true;
  SimTime failed_until = 0;
  double load = 0.0;
  double demand = 0.0;
  double unmet = 0.0;
  double utilization = 0.0;
};

struct TypeMetrics {
  double demand = 0.0;
  double served = 0.0;
  double unmet = 0.0;
  double capacity_available = 0.0;
  double coverage = 1.0;
  double operating_cost_per_tick = 0.0;
  double response_time_min = 0.0;
};

class Services {
public:
  static constexpr double kMaxUnmetAlert = 0.2;

  core::SubsystemInfo describe() const;
  void initialize(core::Simulation& sim);
  void tick(core::Simulation& sim);
  int failFacility(core::Simulation& sim, const std::string& facilityId, SimTime until);
  int restoreFacility(core::Simulation& sim, const std::string& facilityId);

  FacilityState* facility(const std::string& id);
  const FacilityState* facility(const std::string& id) const;

  Json toJson() const;
  void fromJson(const Json& j);
  Json inspect() const;

  std::vector<FacilityState> facilities;
  std::map<std::string, TypeMetrics> by_type;
  double total_operating_cost_hourly = 0.0;
  double housing_vacancy_rate = 0.0;
  double housing_units = 0.0;
  double housing_occupied = 0.0;
  double waste_uncollected_today = 0.0;
  std::int64_t failures_total = 0;
  SimTime last_tick = -1;

  static const std::vector<std::string>& knownTypes();
};

} // namespace civitas::services
