#include "invariants.hpp"

#include "engine.hpp"

#include <algorithm>
#include <cmath>
#include <sstream>

namespace civitas::core {

Json InvariantReport::toJson(std::size_t maxViolations) const {
  Json o = Json::object();
  o["ok"] = violations.empty();
  o["checks"] = checks;
  o["violations"] = static_cast<std::int64_t>(violations.size());
  Json arr = Json::array();
  for (std::size_t i = 0; i < violations.size() && i < maxViolations; ++i) {
    arr.push_back(Json{{"check", violations[i].check}, {"detail", violations[i].detail}});
  }
  o["items"] = std::move(arr);
  o["truncated"] = violations.size() > maxViolations;
  return o;
}

namespace {

class Checker {
public:
  explicit Checker(InvariantReport& r) : r_(r) {}
  void ok() { ++r_.checks; }
  void fail(const char* check, const std::string& detail) {
    ++r_.checks;
    if (r_.violations.size() < 100) r_.violations.push_back(InvariantViolation{check, detail});
  }
  void finite(const char* check, double v, const std::string& what) {
    ++r_.checks;
    if (!std::isfinite(v)) fail(check, what + " is not finite");
  }
  void inRange(const char* check, double v, double lo, double hi, const std::string& what) {
    ++r_.checks;
    if (!(v >= lo - 1e-9 && v <= hi + 1e-9)) {
      std::ostringstream ss;
      ss << what << "=" << v << " outside [" << lo << ", " << hi << "]";
      if (r_.violations.size() < 100) r_.violations.push_back(InvariantViolation{check, ss.str()});
    }
  }

private:
  InvariantReport& r_;
};

} // namespace

InvariantReport checkInvariants(const Simulation& sim) {
  InvariantReport report;
  Checker c(report);

  // --- World: terrain arrays and static structure -------------------------
  const world::Terrain& t = sim.world.terrain;
  const std::size_t cells = t.cellCount();
  auto terrainArrayOk = [&](const char* name, std::size_t size) {
    if (size != cells) {
      c.fail("terrain.array_size", std::string(name) + " has " + std::to_string(size) + " values, expected " +
                                       std::to_string(cells));
    } else {
      c.ok();
    }
  };
  terrainArrayOk("elevation_m", t.elevation_m.size());
  terrainArrayOk("water", t.water.size());
  terrainArrayOk("land_cover", t.land_cover.size());
  terrainArrayOk("temperature_c", t.temperature_c.size());
  terrainArrayOk("pollution", t.pollution.size());
  terrainArrayOk("noise_db", t.noise_db.size());
  terrainArrayOk("heat_index", t.heat_index.size());
  terrainArrayOk("flood_risk", t.flood_risk.size());
  terrainArrayOk("soil_moisture", t.soil_moisture.size());
  terrainArrayOk("green_cover", t.green_cover.size());
  terrainArrayOk("built_density", t.built_density.size());
  const std::size_t denseCells = std::min({t.temperature_c.size(), t.pollution.size(), t.noise_db.size(),
                                           t.flood_risk.size(), t.soil_moisture.size(), t.green_cover.size(),
                                           t.built_density.size(), t.heat_index.size()});
  for (std::size_t i = 0; i < denseCells; ++i) {
    const std::string at = "cell[" + std::to_string(i) + "]";
    c.inRange("terrain.temperature", t.temperature_c[i], -60.0, 65.0, at + ".temperature_c");
    c.inRange("terrain.pollution", t.pollution[i], 0.0, 1001.0, at + ".pollution");
    c.inRange("terrain.noise", t.noise_db[i], 25.0, 120.0, at + ".noise_db");
    c.inRange("terrain.flood_risk", t.flood_risk[i], 0.0, 1.0, at + ".flood_risk");
    c.inRange("terrain.soil_moisture", t.soil_moisture[i], 0.0, 1.0, at + ".soil_moisture");
    c.inRange("terrain.green_cover", t.green_cover[i], 0.0, 1.0, at + ".green_cover");
    c.inRange("terrain.built_density", t.built_density[i], 0.0, 1.0, at + ".built_density");
    c.finite("terrain.heat_index", t.heat_index[i], at + ".heat_index");
  }

  const int nodeCount = static_cast<int>(sim.world.nodes.size());
  const int edgeCount = static_cast<int>(sim.world.edges.size());
  const int parcelCount = static_cast<int>(sim.world.parcels.size());
  for (int i = 0; i < edgeCount; ++i) {
    const auto& e = sim.world.edges[i];
    if (e.from < 0 || e.from >= nodeCount || e.to < 0 || e.to >= nodeCount) {
      c.fail("world.edge_endpoints", "edge " + e.key + " references a missing node");
    } else {
      c.ok();
    }
    c.finite("world.edge_length", e.length_m, "edge " + e.key + ".length_m");
    c.finite("world.edge_flow", e.flow_vph, "edge " + e.key + ".flow_vph");
    if (e.flow_vph < -1e-6) c.fail("mobility.flow_sign", "edge " + e.key + " has negative flow");
    else c.ok();
    c.finite("world.edge_incident", e.incident_factor, "edge " + e.key + ".incident_factor");
  }
  for (std::size_t i = 0; i < sim.world.parcels.size(); ++i) {
    const auto& p = sim.world.parcels[i];
    if (p.width_m <= 0.0 || p.height_m <= 0.0 || !std::isfinite(p.x) || !std::isfinite(p.y) ||
        !std::isfinite(p.width_m) || !std::isfinite(p.height_m)) {
      c.fail("world.parcel_geometry", "parcel " + p.key + " has invalid geometry");
    } else {
      c.ok();
    }
    if (p.occupied_units < 0 || p.occupied_units > p.units) {
      c.fail("world.parcel_occupancy", "parcel " + p.key + " occupied_units outside [0, units]");
    } else {
      c.ok();
    }
    c.inRange("world.parcel_green_ratio", p.green_ratio, 0.0, 1.0, "parcel " + p.key + ".green_ratio");
  }
  auto validParcel = [parcelCount](world::ParcelId id) {
    return id == world::kNoParcel || (id < static_cast<world::ParcelId>(parcelCount));
  };
  auto validNode = [nodeCount](int n) { return n >= -1 && n < nodeCount; };

  // --- Policies -----------------------------------------------------------
  for (const auto& [name, value] : sim.policies.values()) {
    c.finite("policies.finite", value, "policy " + name);
    if (!sim.policies.inBounds(name, value)) {
      c.fail("policies.bounds", "policy '" + name + "' has out-of-range value " + std::to_string(value));
    } else {
      c.ok();
    }
  }

  // --- Population ---------------------------------------------------------
  const auto& pop = sim.population;
  for (const auto& [id, hh] : pop.households) {
    if (hh.id != id) c.fail("households.id", "household map key does not match id");
    else c.ok();
    if (!validParcel(hh.parcel)) c.fail("households.parcel", "household " + std::to_string(id) + " has invalid parcel");
    else c.ok();
    c.finite("households.income", hh.income, "household income");
    c.finite("households.savings", hh.savings, "household savings");
    c.finite("households.rent", hh.rent, "household rent");
    c.inRange("households.satisfaction", hh.satisfaction, 0.0, 1.0, "household satisfaction");
    for (auto memberId : hh.members) {
      const auto it = pop.residents.find(memberId);
      if (it == pop.residents.end()) {
        c.fail("households.members", "household " + std::to_string(id) + " lists missing resident " +
                                         std::to_string(memberId));
      } else if (it->second.household != id) {
        c.fail("households.members", "resident " + std::to_string(memberId) + " belongs to another household");
      } else {
        c.ok();
      }
    }
  }
  for (const auto& [id, r] : pop.residents) {
    if (r.id != id) c.fail("residents.id", "resident map key does not match id");
    else c.ok();
    if (!pop.households.count(r.household)) {
      c.fail("residents.household", "resident " + std::to_string(id) + " references missing household");
    } else {
      c.ok();
    }
    if (!validParcel(r.home_parcel) || !validParcel(r.work_parcel) || !validParcel(r.location_parcel) ||
        !validParcel(r.destination_parcel)) {
      c.fail("residents.parcels", "resident " + std::to_string(id) + " references an invalid parcel");
    } else {
      c.ok();
    }
    if (!validNode(r.location_node) || !validNode(r.destination_node)) {
      c.fail("residents.nodes", "resident " + std::to_string(id) + " references an invalid network node");
    } else {
      c.ok();
    }
    c.inRange("residents.health", r.health, 0.0, 1.0, "resident health");
    c.inRange("residents.happiness", r.happiness, 0.0, 1.0, "resident happiness");
    c.inRange("residents.need_energy", r.need_energy, 0.0, 1.0, "resident need_energy");
    c.inRange("residents.need_food", r.need_food, 0.0, 1.0, "resident need_food");
    c.inRange("residents.need_social", r.need_social, 0.0, 1.0, "resident need_social");
    c.inRange("residents.need_health", r.need_health, 0.0, 1.0, "resident need_health");
    c.finite("residents.wage", r.wage, "resident wage");
    if (r.route_index < 0 ||
        (r.active_route.found && r.route_index > static_cast<int>(r.active_route.steps.size()))) {
      c.fail("residents.route_index", "resident " + std::to_string(id) + " has out-of-range route_index");
    } else {
      c.ok();
    }
  }
  for (const auto& [id, b] : pop.businesses) {
    if (b.id != id) c.fail("businesses.id", "business map key does not match id");
    else c.ok();
    if (!validParcel(b.parcel)) c.fail("businesses.parcel", "business " + std::to_string(id) + " has invalid parcel");
    else c.ok();
    if (b.job_slots < 0) c.fail("businesses.job_slots", "business " + std::to_string(id) + " has negative job slots");
    else c.ok();
  }

  // --- Mobility -----------------------------------------------------------
  for (const auto& [id, v] : sim.mobility.vehicles) {
    if (v.id != id) c.fail("vehicles.id", "vehicle map key does not match id");
    else c.ok();
    if (!sim.world.entities.count(id)) {
      c.fail("vehicles.entity", "vehicle " + std::to_string(id) + " has no world entity record");
    } else {
      c.ok();
    }
    if (!validNode(v.home_node) || !validNode(v.dest_node)) {
      c.fail("vehicles.nodes", "vehicle " + std::to_string(id) + " references an invalid node");
    } else {
      c.ok();
    }
    if (!validParcel(v.dest_parcel)) {
      c.fail("vehicles.parcel", "vehicle " + std::to_string(id) + " references an invalid parcel");
    } else {
      c.ok();
    }
    c.finite("vehicles.x", v.x, "vehicle x");
    c.finite("vehicles.y", v.y, "vehicle y");
    if (v.route_index < 0 || (v.route.found && v.route_index > static_cast<int>(v.route.steps.size()))) {
      c.fail("vehicles.route_index", "vehicle " + std::to_string(id) + " has out-of-range route_index");
    } else {
      c.ok();
    }
    if (!v.line_id.empty()) {
      bool found = false;
      for (const auto& line : sim.world.transit_lines)
        if (line.id == v.line_id) found = true;
      if (!found) c.fail("vehicles.line", "vehicle " + std::to_string(id) + " references unknown transit line");
      else c.ok();
    }
  }
  c.inRange("mobility.congestion_ratio", sim.mobility.congestion_ratio, 0.0, 100.0, "congestion_ratio");
  c.inRange("mobility.car_share", sim.mobility.car_share, 0.0, 1.0, "car_share");
  c.inRange("mobility.transit_share", sim.mobility.transit_share, 0.0, 1.0, "transit_share");
  c.inRange("mobility.walk_share", sim.mobility.walk_share, 0.0, 1.0, "walk_share");
  for (const auto& line : sim.world.transit_lines) {
    if (line.stop_nodes.empty()) c.fail("transit.stops", "line " + line.id + " has no stops");
    else c.ok();
    for (int n : line.stop_nodes) {
      if (!validNode(n)) c.fail("transit.stop_node", "line " + line.id + " references an invalid node");
      else c.ok();
    }
    c.finite("transit.ridership", line.ridership_today, "line ridership");
  }

  // --- Services -----------------------------------------------------------
  for (const auto& f : sim.services.facilities) {
    if (f.capacity < 0) c.fail("services.capacity", "facility " + f.id + " has negative capacity");
    else c.ok();
    c.finite("services.load", f.load, "facility " + f.id + " load");
    c.finite("services.demand", f.demand, "facility " + f.id + " demand");
    c.finite("services.unmet", f.unmet, "facility " + f.id + " unmet");
    if (f.unmet < -1e-6 || f.demand < -1e-6 || f.load < -1e-6) {
      c.fail("services.nonnegative", "facility " + f.id + " has negative load/demand/unmet");
    } else {
      c.ok();
    }
    if (!sim.world.entities.count(f.entity_id)) {
      c.fail("services.entity", "facility " + f.id + " has no world entity record");
    } else {
      c.ok();
    }
  }
  for (const auto& [type, m] : sim.services.by_type) {
    c.inRange("services.coverage", m.coverage, 0.0, 1.0, "service " + type + " coverage");
    c.finite("services.unmet_type", m.unmet, "service " + type + " unmet");
  }

  // --- Economy ------------------------------------------------------------
  c.finite("economy.budget", sim.economy.municipal_budget, "municipal_budget");
  c.finite("economy.gdp", sim.economy.gdp_total, "gdp_total");
  c.finite("economy.shock", sim.economy.demand_shock, "demand_shock");
  c.inRange("economy.shock_range", sim.economy.demand_shock, 0.2, 2.6, "demand_shock");
  c.finite("economy.tax_revenue", sim.economy.tax_revenue_total, "tax_revenue_total");

  // --- Environment aggregate state ----------------------------------------
  const auto& es = sim.environment.state;
  c.inRange("environment.aqi", es.aqi, 0.0, 500.0, "aqi");
  c.inRange("environment.alert_level", static_cast<double>(es.alert_level), 0.0, 3.0, "alert_level");
  c.finite("environment.temperature", es.temperature_c, "temperature_c");
  c.finite("environment.rainfall", es.rainfall_mm_h, "rainfall_mm_h");
  c.inRange("environment.flooded_parcels", static_cast<double>(es.flooded_parcels), 0.0,
            static_cast<double>(parcelCount), "flooded_parcels");
  c.finite("environment.emissions", es.total_emissions_tco2e, "total_emissions_tco2e");

  // --- Kernel and observation streams -------------------------------------
  if (!sim.kernel.empty() && sim.kernel.nextTime() < sim.now_) {
    c.fail("kernel.order", "pending event is scheduled before the current simulation time");
  } else {
    c.ok();
  }
  const auto& samples = sim.metrics.samples();
  SimTime prev = -1;
  for (std::size_t i = 0; i < samples.size(); ++i) {
    const SimTime ts = samples[i].getInt("sim_time", -1);
    if (ts < prev) {
      c.fail("metrics.order", "metric samples are not in nondecreasing time order at index " + std::to_string(i));
      break;
    }
    prev = ts;
    c.ok();
  }
  if (!samples.empty() && samples.back().getInt("sim_time", 0) > sim.now_) {
    c.fail("metrics.horizon", "latest metric sample is recorded after the current simulation time");
  } else {
    c.ok();
  }
  SimTime prevEvent = -1;
  for (std::size_t i = 0; i < sim.history.size(); ++i) {
    const SimTime ts = sim.history[i].getInt("time", -1);
    if (ts < prevEvent) {
      c.fail("history.order", "domain events are not in nondecreasing time order at index " + std::to_string(i));
      break;
    }
    prevEvent = ts;
    c.ok();
  }
  return report;
}

} // namespace civitas::core
