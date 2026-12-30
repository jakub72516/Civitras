#pragma once
#include "../core/subsystem.hpp"
#include "../world/world.hpp"

namespace civitas::core { class Simulation; }

namespace civitas::economy {

using core::Json;
using core::SimTime;

class Economy {
public:
  core::SubsystemInfo describe() const;
  void initialize(core::Simulation& sim);
  void tick(core::Simulation& sim);
  void applyShock(core::Simulation& sim, double demandMultiplier, SimTime until);
  Json toJson() const;
  void fromJson(const Json& j);
  Json inspect() const;

  double municipal_budget = 2000000.0;
  double gdp_today = 0.0, gdp_last_hour = 0.0, gdp_total = 0.0;
  double tax_revenue_today = 0.0, tax_revenue_total = 0.0;
  double service_spending_today = 0.0, service_spending_total = 0.0;
  double wages_paid_today = 0.0, wages_paid_total = 0.0;
  double consumption_today = 0.0, rent_paid_today = 0.0;
  double transfers_total = 0.0;
  double demand_shock = 1.0;
  SimTime shock_until = 0;
  SimTime last_hour_tick = -1;
  SimTime last_day_tick = -1;
  double last_hour_wage_bill = 0.0;
  double last_hour_consumption = 0.0;
  double last_hour_tax = 0.0;
  double last_hour_gdp = 0.0;
  std::int64_t last_car_trips_charged = 0;
  std::int64_t last_transit_trips_charged = 0;
};

} // namespace civitas::economy
