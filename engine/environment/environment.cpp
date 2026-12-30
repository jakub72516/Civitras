#include "environment.hpp"
#include "../core/engine.hpp"

#include <algorithm>
#include <cmath>

namespace civitas::environment {

using core::Simulation;
using compute::EnvironmentBatch;

namespace {
constexpr double kPi = 3.14159265358979323846;
inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline double clampd(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }
} // namespace

core::SubsystemInfo Environment::describe() const {
  core::SubsystemInfo i;
  i.name = "environment";
  i.description = "Weather, per-cell temperature, pollution, noise, heat index, flood risk, energy demand and emissions.";
  i.state_fields = {"weather state", "per-cell temperature/pollution/noise/flood fields", "heat/flood alerts", "energy and emissions"};
  i.inputs = {"terrain and land use", "traffic flows from mobility", "waste from services", "green_infrastructure policy", "environment.* events", "compute backend grid kernel"};
  i.outputs = {"environment fields and AQI", "heat/flood exposure to services and agents", "energy demand and emissions metrics"};
  i.dependencies = {"world", "mobility", "services", "policies", "compute"};
  i.cadence_minutes = 60;
  i.resource_limits = {{"fields_clamped_temperature_-60_65", 1}, {"fields_clamped_pollution_0_1000", 1}, {"fields_clamped_flood_0_1", 1}};
  i.metrics = {"temperature_c", "aqi", "avg_pollution", "avg_noise_db", "avg_flood_risk", "energy_demand_mw", "emissions_today_tco2e", "flooded_parcels"};
  return i;
}

void Environment::recomputeLandFields(Simulation& sim) {
  auto& t = sim.world.terrain;
  const std::size_t n = t.cellCount();
  std::vector<float> built(n, 0.0f), green(n, 0.0f);
  for (std::size_t i = 0; i < n; ++i) {
    if (i < t.water.size() && t.water[i]) { green[i] = 0.0f; continue; }
    const std::string lc = i < t.land_cover.size() ? t.land_cover[i] : "grass";
    float base = 0.25f;
    if (lc == "forest") base = 0.72f;
    else if (lc == "farmland") base = 0.42f;
    else if (lc == "wetland") base = 0.62f;
    else if (lc == "urban") base = 0.10f;
    else if (lc == "barren") base = 0.05f;
    green[i] = base;
  }
  const double cellArea = t.cell_size_m * t.cell_size_m;
  std::vector<float> builtAdd(n, 0.0f), greenAdd(n, 0.0f);
  for (const auto& p : sim.world.parcels) {
    const int c = t.cellIndexAt(p.centerX(), p.centerY());
    if (c < 0) continue;
    if (p.zone == "park") {
      greenAdd[c] += 0.55f;
    } else if (p.developed) {
      const double footprint = p.width_m * p.height_m * 0.42;
      const double b = std::min(1.0, footprint * std::max(1, p.floors) * 0.55 / std::max(1.0, cellArea));
      builtAdd[c] += static_cast<float>(b);
      greenAdd[c] += static_cast<float>(p.green_ratio * (1.0 - b));
    }
  }
  for (std::size_t i = 0; i < n; ++i) {
    const bool water = i < t.water.size() && t.water[i];
    built[i] = water ? 0.0f : clampf(builtAdd[i], 0.0f, 0.98f);
    green[i] = water ? 0.0f : clampf(green[i] + greenAdd[i], 0.0f, 0.98f);
  }
  t.built_density = std::move(built);
  t.green_cover = std::move(green);
}

void Environment::initialize(Simulation& sim) {
  state = EnvironmentState{};
  state.base_temperature_c = sim.world.base_temperature_c;
  state.base_rainfall_mm_per_day = sim.world.base_rainfall_mm_per_day;
  state.base_wind_mps = sim.world.base_wind_mps;
  state.base_cloud_cover = sim.world.base_cloud_cover;
  state.seasonal_offset_c = sim.world.seasonal_offset_c;
  state.weather_day = -1;
  state.alert_level = 0;
  flood_severity = 0.0;
  heatwave_extra_c = 0.0;
  auto& t = sim.world.terrain;
  const std::size_t n = t.cellCount();
  auto resize = [n](std::vector<float>& v, float fallback) {
    if (v.size() != n) v.assign(n, fallback);
  };
  resize(t.elevation_m, 10.0f);
  if (t.water.size() != n) t.water.assign(n, 0);
  if (t.land_cover.size() != n) t.land_cover.assign(n, "grass");
  resize(t.temperature_c, static_cast<float>(state.base_temperature_c + state.seasonal_offset_c));
  resize(t.pollution, 18.0f);
  resize(t.noise_db, 38.0f);
  resize(t.heat_index, static_cast<float>(state.base_temperature_c));
  resize(t.flood_risk, 0.1f);
  resize(t.soil_moisture, 0.5f);
  recomputeLandFields(sim);
  auto& rng = sim.rng.stream("environment.initial");
  for (int r = 0; r < t.rows; ++r) {
    for (int c = 0; c < t.cols; ++c) {
      const std::size_t i = static_cast<std::size_t>(r * t.cols + c);
      const float elev = t.elevation_m[i];
      t.temperature_c[i] = static_cast<float>(state.base_temperature_c + state.seasonal_offset_c - 0.004 * static_cast<double>(elev - t.water_level_m) + rng.normal(0.0, 0.25));
      t.pollution[i] = static_cast<float>(std::max(4.0, 16.0 + 8.0 * t.built_density[i] + rng.normal(0.0, 2.0)));
      t.noise_db[i] = static_cast<float>(std::clamp(36.0 + 14.0 * t.built_density[i] + rng.normal(0.0, 1.5), 30.0, 80.0));
      const float low = static_cast<float>(clampd(1.0 - (static_cast<double>(elev) - t.water_level_m) / 8.0, 0.0, 1.0));
      t.flood_risk[i] = clampf(t.water[i] ? 0.9f : 0.08f + 0.35f * low, 0.0f, 1.0f);
      t.heat_index[i] = static_cast<float>(static_cast<double>(t.temperature_c[i]) + 0.5);
    }
  }
  // Run the first environment tick at t=0 to establish weather and fields.
  state.last_tick = -1;
  state.weather_day = -1;
  state.last_day_tick = -1;
  tick(sim);
}

void Environment::applyFlood(Simulation& sim, SimTime until, double severity) {
  state.flood_until = std::max(until, sim.now_ + 1);
  flood_severity = clampd(severity, 0.1, 1.0);
  state.alert_level = 3;
  state.alert_message = "Flood warning: low-lying districts at risk";
  state.alert_until = state.flood_until;
}

void Environment::applyHeatwave(Simulation& sim, SimTime until, double extraC) {
  state.heatwave_until = std::max(until, sim.now_ + 1);
  heatwave_extra_c = clampd(extraC, 1.0, 15.0);
  state.alert_level = std::max(state.alert_level, 2);
  state.alert_message = "Heatwave advisory: heat stress and health demand elevated";
  state.alert_until = std::max(state.alert_until, state.heatwave_until);
}

void Environment::applyWeatherAlert(Simulation& sim, const std::string& message, int level, SimTime until) {
  state.alert_level = std::clamp(level, 0, 3);
  state.alert_message = message;
  state.alert_until = until > sim.now_ ? until : 0;
  if (!message.empty()) {
    state.weather_front_until = std::max(state.weather_front_until, until > sim.now_ ? until : sim.now_ + 60);
  }
}

void Environment::tick(Simulation& sim) {
  auto& t = sim.world.terrain;
  const std::size_t n = t.cellCount();
  if (n == 0) return;
  const SimTime now = sim.now_;
  const SimTime prevTick = state.last_tick;
  const int cadence = static_cast<int>(std::max<std::int64_t>(1, sim.settings_.cadence.count("environment") ? sim.settings_.cadence.at("environment") : 60));
  const double dtMin = prevTick < 0 || now <= prevTick ? static_cast<double>(cadence) : static_cast<double>(now - prevTick);
  state.last_tick = now;
  const double dtHours = dtMin / 60.0;
  const double dtDays = dtMin / 1440.0;
  const std::int64_t day = now / 1440;
  auto& rng = sim.rng.stream("environment.weather");
  state.weather_day = day;
  const bool newDay = prevTick < 0 || (prevTick / 1440) != day;
  if (newDay) {
    state.day_rain_mm = std::max(0.0, state.base_rainfall_mm_per_day * std::exp(rng.normal(0.0, 0.75)));
    if (rng.bernoulli(std::clamp(0.08 + 0.015 * state.base_rainfall_mm_per_day, 0.0, 0.35)))
      state.day_rain_mm += rng.uniform(6.0, 22.0);
    state.day_cloud = clampd(state.base_cloud_cover + state.day_rain_mm * 0.035 + rng.normal(0.0, 0.10), 0.0, 1.0);
    state.day_wind_mps = std::max(0.3, state.base_wind_mps + rng.normal(0.0, 0.9) + state.day_rain_mm * 0.05);
    state.last_day_tick = now;
    if (state.weather_day != -1) {
      state.emissions_today_tco2e = 0.0;
      state.traffic_emissions_today = 0.0;
      state.last_vehicle_km = sim.mobility.stats.vehicle_km;
    }
  }
  const double tod = static_cast<double>(sim.world.minuteOfDay(now));
  const double hour = tod / 60.0;
  const double diurnal = 6.0 * std::sin((hour - 9.0) / 24.0 * 2.0 * kPi);
  const double rainProfile = state.day_rain_mm > 0.01 ? (0.55 + 0.45 * std::sin((hour - 3.0) / 24.0 * 2.0 * kPi)) : 0.0;
  state.rainfall_mm_h = std::max(0.0, state.day_rain_mm / 24.0 * rainProfile);
  state.day_cloud = clampd(state.day_cloud, 0.0, 1.0);
  state.wind_mps = std::max(0.2, state.day_wind_mps + 0.4 * std::sin(hour / 24.0 * 2.0 * kPi));
  state.humidity = clampd(0.45 + 0.35 * state.day_cloud + state.rainfall_mm_h * 0.025, 0.2, 0.98);
  const bool heatwave = state.heatwave_until > now;
  const bool flooding = state.flood_until > now;
  const double ambient = state.base_temperature_c + state.seasonal_offset_c + diurnal + (1.0 - state.day_cloud) * 2.0 -
                         state.day_cloud * 1.5 - (state.rainfall_mm_h > 0.05 ? 1.0 : 0.0) + (heatwave ? heatwave_extra_c : 0.0);
  state.temperature_c = ambient;
  if (state.alert_until > 0 && now >= state.alert_until) {
    state.alert_level = 0;
    state.alert_message.clear();
    state.alert_until = 0;
  }
  if (state.flood_until > 0 && now >= state.flood_until) {
    state.flood_until = 0;
    flood_severity = 0.0;
  }
  if (state.heatwave_until > 0 && now >= state.heatwave_until) {
    state.heatwave_until = 0;
    heatwave_extra_c = 0.0;
  }

  recomputeLandFields(sim);
  const double greenInfra = clampd(sim.policies.get("green_infrastructure", 0.05), 0.0, 1.0);

  std::vector<float> pSource(n, 0.0f), nTarget(n, 34.0f), fSource(n, 0.0f), effGreen(n, 0.0f);
  for (std::size_t i = 0; i < n; ++i) effGreen[i] = clampf(t.green_cover[i] + static_cast<float>(greenInfra * 0.25), 0.0f, 1.0f);

  // Parcel-based industrial/commercial sources and flood exposure.
  std::vector<float> industrial(n, 0.0f), commercial(n, 0.0f);
  for (const auto& p : sim.world.parcels) {
    const int c = t.cellIndexAt(p.centerX(), p.centerY());
    if (c < 0) continue;
    industrial[static_cast<std::size_t>(c)] += static_cast<float>(p.jobs_industrial);
    commercial[static_cast<std::size_t>(c)] += static_cast<float>(p.jobs_retail + p.jobs_office + p.jobs_civic);
    if (p.zone == "park") nTarget[static_cast<std::size_t>(c)] -= 2.0f;
  }
  for (std::size_t i = 0; i < n; ++i) {
    const double low = clampd(1.0 - (static_cast<double>(t.elevation_m[i]) - t.water_level_m) / 7.0, 0.0, 1.0);
    pSource[i] += industrial[i] * 0.00014f + clampf(commercial[i] * 0.000012f, 0.0f, 0.006f);
    nTarget[i] += std::min(7.0f, industrial[i] * 0.02f + commercial[i] * 0.006f);
    fSource[i] += static_cast<float>(state.rainfall_mm_h * 0.000035 * (0.35 + low));
    if (t.water[i] && static_cast<std::size_t>(i) < t.water.size()) fSource[i] += 0.0008f;
    if (flooding && (low > 0.35 || industrial[i] > 0.0f)) fSource[i] += static_cast<float>(flood_severity * 0.006 * (0.4 + low));
    if (state.rainfall_mm_h > 25.0) fSource[i] += static_cast<float>((state.rainfall_mm_h - 25.0) * 0.00008 * (0.3 + low));
  }
  // Traffic sources per network edge (attributed to the edge midpoint cell).
  for (const auto& e : sim.world.edges) {
    if (e.flow_vph <= 0.0 || e.from < 0 || e.to < 0) continue;
    const auto& a = sim.world.nodes[static_cast<std::size_t>(e.from)];
    const auto& b = sim.world.nodes[static_cast<std::size_t>(e.to)];
    const int c = t.cellIndexAt(0.5 * (a.x + b.x), 0.5 * (a.y + b.y));
    if (c < 0) continue;
    const double ratio = clampd(e.flow_vph / std::max(1.0, e.capacity_vph), 0.0, 4.0);
    pSource[static_cast<std::size_t>(c)] += static_cast<float>(ratio * 0.0022);
    nTarget[static_cast<std::size_t>(c)] += static_cast<float>(ratio * 14.0);
  }
  const double wasteFactor = std::min(0.004, sim.services.waste_uncollected_today * 0.00006);
  for (std::size_t i = 0; i < n; ++i) {
    pSource[i] += static_cast<float>(wasteFactor * (0.2 + t.built_density[i]));
    nTarget[i] = std::clamp(nTarget[i], 28.0f, 95.0f);
  }

  EnvironmentBatch batch;
  batch.cols = t.cols;
  batch.rows = t.rows;
  batch.dt_minutes = static_cast<float>(dtMin);
  batch.temperature_c = t.temperature_c;
  batch.pollution = t.pollution;
  batch.noise_db = t.noise_db;
  batch.flood_risk = t.flood_risk;
  batch.built_density = t.built_density;
  batch.green_cover = effGreen;
  batch.pollution_source = std::move(pSource);
  batch.noise_target_db = std::move(nTarget);
  batch.flood_source = std::move(fSource);
  // Anchor the large-scale thermal field toward the current ambient weather.
  for (std::size_t i = 0; i < n; ++i) {
    batch.temperature_c[i] = clampf(t.temperature_c[i] + static_cast<float>(0.04 * (ambient - t.temperature_c[i])), -59.0f, 64.0f);
  }
  if (!sim.computeBackend) throw std::runtime_error("environment tick requires a compute backend");
  sim.computeBackend->environmentUpdate(batch);
  t.temperature_c = std::move(batch.temperature_c);
  t.pollution = std::move(batch.pollution);
  t.noise_db = std::move(batch.noise_db);
  t.flood_risk = std::move(batch.flood_risk);

  double sumT = 0.0, sumP = 0.0, sumN = 0.0, sumF = 0.0, sumG = 0.0;
  for (std::size_t i = 0; i < n; ++i) {
    const double hi = static_cast<double>(t.temperature_c[i]) + 0.055 * state.humidity * (static_cast<double>(t.temperature_c[i]) - 10.0) +
                      static_cast<double>(t.pollution[i]) * 0.0015;
    t.heat_index[i] = static_cast<float>(hi);
    t.soil_moisture[i] = clampf(t.soil_moisture[i] + static_cast<float>(dtMin * (state.rainfall_mm_h * 0.000012 - 0.00003 * (1.0 - state.humidity))), 0.0f, 1.0f);
    sumT += t.temperature_c[i]; sumP += t.pollution[i]; sumN += t.noise_db[i]; sumF += t.flood_risk[i]; sumG += t.green_cover[i];
  }
  state.avg_temperature_c = sumT / static_cast<double>(n);
  state.avg_pollution = sumP / static_cast<double>(n);
  state.avg_noise_db = sumN / static_cast<double>(n);
  state.avg_flood_risk = sumF / static_cast<double>(n);
  state.avg_green_cover = sumG / static_cast<double>(n);
  state.aqi = clampd(state.avg_pollution * 1.15 + std::max(0.0, state.temperature_c - 28.0) * 2.5, 0.0, 500.0);

  // Flooded parcels: high cell risk, or active flood event on low-lying cells.
  int flooded = 0;
  for (const auto& p : sim.world.parcels) {
    const int c = t.cellIndexAt(p.centerX(), p.centerY());
    if (c < 0) continue;
    const std::size_t i = static_cast<std::size_t>(c);
    const double low = clampd(1.0 - (static_cast<double>(t.elevation_m[i]) - t.water_level_m) / 7.0, 0.0, 1.0);
    if (t.flood_risk[i] > 0.62 || (flooding && low > 0.3 && t.flood_risk[i] > 0.32)) ++flooded;
  }
  state.flooded_parcels = flooded;

  // Energy demand and emissions.
  const std::size_t residents = sim.population.residents.size();
  double jobs = 0.0;
  for (const auto& p : sim.world.parcels) jobs += p.jobsTotal();
  const double cooling = std::max(0.0, state.temperature_c - 20.0) * 0.055 + std::max(0.0, 5.0 - state.temperature_c) * 0.04;
  state.energy_demand_mw = std::max(0.05, 0.6 + 0.00075 * static_cast<double>(residents) + 0.0010 * jobs + cooling);
  const double energyEmis = state.energy_demand_mw * 0.24 * dtHours;
  const double vkm = std::max(0.0, sim.mobility.stats.vehicle_km - state.last_vehicle_km);
  state.last_vehicle_km = sim.mobility.stats.vehicle_km;
  const double trafficEmis = vkm * 0.00018;
  state.emissions_today_tco2e += energyEmis + trafficEmis;
  state.traffic_emissions_today += trafficEmis;
  state.total_emissions_tco2e += energyEmis + trafficEmis;
  state.last_day_tick = now;
  sim.log("debug", "environment", "Environmental fields updated",
          Json{{"temperature_c", state.temperature_c}, {"aqi", state.aqi}, {"energy_demand_mw", state.energy_demand_mw},
               {"flooded_parcels", flooded}, {"rainfall_mm_h", state.rainfall_mm_h}});
}

Json Environment::toJson() const {
  const auto& s = state;
  return Json{{"base_temperature_c", s.base_temperature_c}, {"base_rainfall_mm_per_day", s.base_rainfall_mm_per_day},
              {"base_wind_mps", s.base_wind_mps}, {"base_cloud_cover", s.base_cloud_cover}, {"seasonal_offset_c", s.seasonal_offset_c},
              {"day_rain_mm", s.day_rain_mm}, {"day_cloud", s.day_cloud}, {"day_wind_mps", s.day_wind_mps},
              {"temperature_c", s.temperature_c}, {"rainfall_mm_h", s.rainfall_mm_h}, {"wind_mps", s.wind_mps}, {"humidity", s.humidity},
              {"weather_day", s.weather_day}, {"aqi", s.aqi}, {"avg_temperature_c", s.avg_temperature_c},
              {"avg_pollution", s.avg_pollution}, {"avg_noise_db", s.avg_noise_db}, {"avg_flood_risk", s.avg_flood_risk},
              {"avg_green_cover", s.avg_green_cover}, {"energy_demand_mw", s.energy_demand_mw},
              {"emissions_today_tco2e", s.emissions_today_tco2e}, {"total_emissions_tco2e", s.total_emissions_tco2e},
              {"traffic_emissions_today", s.traffic_emissions_today}, {"flooded_parcels", s.flooded_parcels},
              {"alert_level", s.alert_level}, {"alert_message", s.alert_message}, {"flood_until", s.flood_until},
              {"heatwave_until", s.heatwave_until}, {"weather_front_until", s.weather_front_until}, {"alert_until", s.alert_until},
              {"last_tick", s.last_tick}, {"last_day_tick", s.last_day_tick}, {"last_vehicle_km", s.last_vehicle_km},
              {"flood_severity", flood_severity}, {"heatwave_extra_c", heatwave_extra_c}};
}

void Environment::fromJson(const Json& j) {
  auto& s = state;
  s.base_temperature_c = j.at("base_temperature_c").asDouble(); s.base_rainfall_mm_per_day = j.at("base_rainfall_mm_per_day").asDouble();
  s.base_wind_mps = j.at("base_wind_mps").asDouble(); s.base_cloud_cover = j.at("base_cloud_cover").asDouble();
  s.seasonal_offset_c = j.at("seasonal_offset_c").asDouble();
  s.day_rain_mm = j.at("day_rain_mm").asDouble(); s.day_cloud = j.at("day_cloud").asDouble(); s.day_wind_mps = j.at("day_wind_mps").asDouble();
  s.temperature_c = j.at("temperature_c").asDouble(); s.rainfall_mm_h = j.at("rainfall_mm_h").asDouble();
  s.wind_mps = j.at("wind_mps").asDouble(); s.humidity = j.at("humidity").asDouble(); s.weather_day = j.at("weather_day").asInt();
  s.aqi = j.at("aqi").asDouble(); s.avg_temperature_c = j.at("avg_temperature_c").asDouble();
  s.avg_pollution = j.at("avg_pollution").asDouble(); s.avg_noise_db = j.at("avg_noise_db").asDouble();
  s.avg_flood_risk = j.at("avg_flood_risk").asDouble(); s.avg_green_cover = j.at("avg_green_cover").asDouble();
  s.energy_demand_mw = j.at("energy_demand_mw").asDouble(); s.emissions_today_tco2e = j.at("emissions_today_tco2e").asDouble();
  s.total_emissions_tco2e = j.at("total_emissions_tco2e").asDouble(); s.traffic_emissions_today = j.at("traffic_emissions_today").asDouble();
  s.flooded_parcels = static_cast<int>(j.at("flooded_parcels").asInt()); s.alert_level = static_cast<int>(j.at("alert_level").asInt());
  s.alert_message = j.at("alert_message").asString(); s.flood_until = j.at("flood_until").asInt();
  s.heatwave_until = j.at("heatwave_until").asInt(); s.weather_front_until = j.at("weather_front_until").asInt();
  s.alert_until = j.at("alert_until").asInt(); s.last_tick = j.at("last_tick").asInt(); s.last_day_tick = j.at("last_day_tick").asInt();
  s.last_vehicle_km = j.at("last_vehicle_km").asDouble();
  flood_severity = j.at("flood_severity").asDouble(); heatwave_extra_c = j.at("heatwave_extra_c").asDouble();
}

Json Environment::inspect() const {
  const auto& s = state;
  return Json{{"weather", Json{{"temperature_c", s.temperature_c}, {"rainfall_mm_h", s.rainfall_mm_h}, {"wind_mps", s.wind_mps},
                                {"humidity", s.humidity}, {"day_rain_mm", s.day_rain_mm}, {"cloud_cover", s.day_cloud}}},
              {"air", Json{{"aqi", s.aqi}, {"avg_pollution", s.avg_pollution}, {"avg_noise_db", s.avg_noise_db}}},
              {"climate", Json{{"avg_temperature_c", s.avg_temperature_c}, {"avg_flood_risk", s.avg_flood_risk},
                                {"avg_green_cover", s.avg_green_cover}, {"flooded_parcels", s.flooded_parcels}}},
              {"energy", Json{{"demand_mw", s.energy_demand_mw}, {"emissions_today_tco2e", s.emissions_today_tco2e},
                               {"total_emissions_tco2e", s.total_emissions_tco2e}}},
              {"alert", Json{{"level", s.alert_level}, {"message", s.alert_message}, {"until", s.alert_until},
                              {"flood_until", s.flood_until}, {"heatwave_until", s.heatwave_until}}}};
}

} // namespace civitas::environment
