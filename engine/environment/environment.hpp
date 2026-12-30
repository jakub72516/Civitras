#pragma once
#include "../core/subsystem.hpp"
#include "../world/world.hpp"

namespace civitas::core { class Simulation; }

namespace civitas::environment {

using core::Json;
using core::SimTime;

struct EnvironmentState {
  double base_temperature_c = 15.0;
  double base_rainfall_mm_per_day = 2.0;
  double base_wind_mps = 3.0;
  double base_cloud_cover = 0.25;
  double seasonal_offset_c = 0.0;
  // Dynamic weather.
  double day_rain_mm = 0.0;
  double day_cloud = 0.3;
  double day_wind_mps = 3.0;
  double temperature_c = 15.0;
  double rainfall_mm_h = 0.0;
  double wind_mps = 3.0;
  double humidity = 0.6;
  std::int64_t weather_day = -1;
  // Fields / aggregates.
  double aqi = 0.0;
  double avg_temperature_c = 0.0;
  double avg_pollution = 0.0;
  double avg_noise_db = 0.0;
  double avg_flood_risk = 0.0;
  double avg_green_cover = 0.0;
  double energy_demand_mw = 0.0;
  double emissions_today_tco2e = 0.0;
  double total_emissions_tco2e = 0.0;
  double traffic_emissions_today = 0.0;
  int flooded_parcels = 0;
  int alert_level = 0; // 0 none, 1 advisory, 2 warning, 3 emergency
  std::string alert_message;
  SimTime flood_until = 0;
  SimTime heatwave_until = 0;
  SimTime weather_front_until = 0;
  SimTime alert_until = 0;
  SimTime last_tick = -1;
  SimTime last_day_tick = -1;
  double last_vehicle_km = 0.0;
};

class Environment {
public:
  core::SubsystemInfo describe() const;
  void initialize(core::Simulation& sim);
  void tick(core::Simulation& sim);
  void applyFlood(core::Simulation& sim, SimTime until, double severity);
  void applyHeatwave(core::Simulation& sim, SimTime until, double extra_c);
  void applyWeatherAlert(core::Simulation& sim, const std::string& message, int level, SimTime until);
  Json toJson() const;
  void fromJson(const Json& j);
  Json inspect() const;

  EnvironmentState state;
  double flood_severity = 0.0;
  double heatwave_extra_c = 0.0;

private:
  void recomputeLandFields(core::Simulation& sim);
};

} // namespace civitas::environment
