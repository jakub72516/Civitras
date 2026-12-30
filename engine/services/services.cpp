#include "services.hpp"
#include "../core/engine.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>

namespace civitas::services {

using core::Simulation;

namespace {
bool isServiceType(const std::string& t) {
  for (const auto& k : Services::knownTypes())
    if (k == t) return true;
  return false;
}
Json typeToJson(const TypeMetrics& m) {
  return Json{{"demand", m.demand}, {"served", m.served}, {"unmet", m.unmet},
              {"capacity_available", m.capacity_available}, {"coverage", m.coverage},
              {"operating_cost_per_tick", m.operating_cost_per_tick}, {"response_time_min", m.response_time_min}};
}
TypeMetrics typeFromJson(const Json& j) {
  TypeMetrics m;
  m.demand = j.at("demand").asDouble(); m.served = j.at("served").asDouble(); m.unmet = j.at("unmet").asDouble();
  m.capacity_available = j.at("capacity_available").asDouble();
  m.coverage = j.at("coverage").asDouble(); m.operating_cost_per_tick = j.at("operating_cost_per_tick").asDouble();
  m.response_time_min = j.at("response_time_min").asDouble();
  return m;
}
} // namespace

const std::vector<std::string>& Services::knownTypes() {
  static const std::vector<std::string> types = {"housing", "education", "health", "emergency", "waste",
                                                 "water", "energy", "communications"};
  return types;
}

core::SubsystemInfo Services::describe() const {
  core::SubsystemInfo i;
  i.name = "services";
  i.description = "Spatial allocation of public service capacity (housing, education, health, emergency, waste, water, energy, communications).";
  i.state_fields = {"facility runtime state", "per-type demand, served, unmet, coverage", "operating cost", "failures"};
  i.inputs = {"world service facility definitions", "population and jobs", "environment flood/heat alerts", "policy service_funding", "service failure events"};
  i.outputs = {"coverage and unmet demand metrics", "operating cost to economy", "service access signals for agent happiness"};
  i.dependencies = {"world", "agents", "environment", "policies", "economy"};
  i.cadence_minutes = 30;
  i.resource_limits = {{"facility_capacity_non_negative", 1}, {"parcel_demand_allocated_at_most_once", 1}};
  i.metrics = {"service_coverage", "service_unmet", "housing_vacancy_rate", "service_operating_cost_hourly"};
  return i;
}

void Services::initialize(Simulation& sim) {
  facilities.clear();
  by_type.clear();
  total_operating_cost_hourly = 0.0;
  housing_vacancy_rate = housing_units = housing_occupied = 0.0;
  waste_uncollected_today = 0.0;
  failures_total = 0;
  last_tick = sim.now_;
  for (const auto& d : sim.world.service_defs) {
    FacilityState f;
    f.id = d.id; f.type = d.type; f.name = d.name; f.x = d.x; f.y = d.y;
    f.capacity = d.capacity; f.radius_m = d.radius_m; f.operating_cost = d.operating_cost;
    f.entity_id = sim.world.addEntity(world::EntityKind::Facility, d.name, world::kNoParcel, d.x, d.y);
    facilities.push_back(std::move(f));
  }
  std::set<std::string> typesWithFacilities;
  for (const auto& f : facilities) typesWithFacilities.insert(f.type);
  for (const auto& t : typesWithFacilities)
    sim.world.addEntity(world::EntityKind::Agency, "Agency: " + t, world::kNoParcel, sim.world.width_m * 0.5, sim.world.height_m * 0.5);
  sim.world.addEntity(world::EntityKind::Agency, "City Government", world::kNoParcel, sim.world.width_m * 0.5, sim.world.height_m * 0.5);
  for (const auto& t : knownTypes()) by_type[t] = TypeMetrics{};
  tick(sim);
}

FacilityState* Services::facility(const std::string& id) {
  for (auto& f : facilities)
    if (f.id == id) return &f;
  return nullptr;
}
const FacilityState* Services::facility(const std::string& id) const {
  for (const auto& f : facilities)
    if (f.id == id) return &f;
  return nullptr;
}

int Services::failFacility(Simulation& sim, const std::string& facilityId, SimTime until) {
  auto* f = facility(facilityId);
  if (!f) return 0;
  f->operational = false;
  f->failed_until = std::max(until, sim.now_ + 1);
  ++failures_total;
  sim.recordDomainEvent("service.failed", Json{{"facility_id", facilityId}, {"until", f->failed_until}}, "services");
  return 1;
}

int Services::restoreFacility(Simulation& sim, const std::string& facilityId) {
  auto* f = facility(facilityId);
  if (!f) return 0;
  f->operational = true;
  f->failed_until = 0;
  sim.recordDomainEvent("service.restored", Json{{"facility_id", facilityId}}, "services");
  return 1;
}

void Services::tick(Simulation& sim) {
  const SimTime now = sim.now_;
  const int cadence = static_cast<int>(std::max<std::int64_t>(1, sim.settings_.cadence.count("services") ? sim.settings_.cadence.at("services") : 30));
  const SimTime prevTick = last_tick;
  const double dtMin = prevTick < 0 ? static_cast<double>(cadence) : static_cast<double>(std::max<std::int64_t>(1, now - prevTick));
  last_tick = now;
  const double dtDays = dtMin / 1440.0;
  const std::int64_t day = now / 1440;

  const double funding = std::clamp(sim.policies.get("service_funding", 1.0), 0.3, 2.0);
  const double capacityFactor = std::clamp(0.65 + 0.35 * funding, 0.4, 1.5);
  const double costFactor = 0.55 + 0.45 * funding;

  for (auto& f : facilities) {
    if (!f.operational && f.failed_until > 0 && now >= f.failed_until) {
      f.operational = true;
      f.failed_until = 0;
      sim.recordDomainEvent("service.restored", Json{{"facility_id", f.id}, {"reason", "scheduled_recovery"}}, "services");
    }
    f.load = 0.0; f.demand = 0.0; f.unmet = 0.0; f.utilization = 0.0;
  }

  // Population and job counts per parcel.
  const std::size_t np = sim.world.parcels.size();
  std::vector<double> parcelPop(np, 0.0), parcelStudents(np, 0.0);
  for (const auto& [rid, r] : sim.population.residents) {
    if (r.home_parcel < np) {
      parcelPop[r.home_parcel] += 1.0;
      if ((r.age >= 6 && r.age <= 17) || r.student) parcelStudents[r.home_parcel] += 1.0;
    }
  }
  std::vector<double> parcelJobs(np, 0.0);
  for (std::size_t i = 0; i < np; ++i) parcelJobs[i] = static_cast<double>(sim.world.parcels[i].jobsTotal());

  const double popTotal = [&] {
    double s = 0;
    for (double v : parcelPop) s += v;
    return s;
  }();
  const double jobsTotal = [&] {
    double s = 0;
    for (double v : parcelJobs) s += v;
    return s;
  }();
  const double studentsTotal = [&] {
    double s = 0;
    for (double v : parcelStudents) s += v;
    return s;
  }();
  const double alertHealth = (sim.environment.state.flooded_parcels > 0 || sim.environment.state.alert_level >= 2) ? 1.25 : 1.0;

  double totalCostHourly = 0.0;
  for (const auto& f : facilities) totalCostHourly += f.operating_cost * (f.operational ? costFactor : 0.3);
  total_operating_cost_hourly = totalCostHourly;

  std::map<std::string, TypeMetrics> metrics;
  for (const auto& t : knownTypes()) metrics[t] = TypeMetrics{};

  // Housing is derived directly from parcels.
  double units = 0.0, occupied = 0.0;
  for (const auto& p : sim.world.parcels) {
    units += p.units;
    occupied += p.occupied_units;
  }
  housing_units = units;
  housing_occupied = occupied;
  housing_vacancy_rate = units > 0.0 ? std::max(0.0, (units - occupied) / units) : 0.0;
  {
    TypeMetrics m;
    m.demand = static_cast<double>(sim.population.households.size());
    m.served = occupied;
    m.unmet = std::max(0.0, m.demand - units);
    m.capacity_available = units;
    m.coverage = units > 0.0 ? std::clamp(occupied / units, 0.0, 1.0) : 0.0;
    metrics["housing"] = m;
  }

  // Generic spatial allocation for every non-housing service type.
  for (const auto& type : knownTypes()) {
    if (type == "housing") continue;
    std::vector<std::size_t> fidx;
    for (std::size_t i = 0; i < facilities.size(); ++i)
      if (facilities[i].type == type) fidx.push_back(i);
    std::vector<double> capAvail(fidx.size(), 0.0);
    double capTotal = 0.0;
    double costTick = 0.0;
    for (std::size_t k = 0; k < fidx.size(); ++k) {
      const auto& f = facilities[fidx[k]];
      capAvail[k] = f.operational ? static_cast<double>(f.capacity) * dtDays * capacityFactor : 0.0;
      capTotal += capAvail[k];
      costTick += f.operating_cost * (f.operational ? costFactor : 0.3) * dtMin / 60.0;
    }
    TypeMetrics m;
    m.capacity_available = capTotal;
    m.operating_cost_per_tick = costTick;
    double responseWeighted = 0.0, responseDemand = 0.0;
    std::vector<double> facilityRequested(facilities.size(), 0.0);
    for (std::size_t pi = 0; pi < np; ++pi) {
      const auto& p = sim.world.parcels[pi];
      double demand = 0.0;
      const double pop = parcelPop[pi], jobs = parcelJobs[pi], students = parcelStudents[pi];
      if (type == "health") demand = pop * 0.012 * alertHealth * dtDays;
      else if (type == "education") demand = students * 0.95 * dtDays;
      else if (type == "emergency") demand = pop * 0.0018 * (alertHealth > 1.0 ? 1.5 : 1.0) * dtDays;
      else if (type == "waste") demand = (pop * 1.4 + jobs * 0.8) * dtDays;
      else if (type == "water") demand = (pop * 0.16 + jobs * 0.08) * dtDays;
      else if (type == "energy") demand = (pop * 0.011 + jobs * 0.020) * dtDays;
      else if (type == "communications") demand = (pop * 0.65 + jobs * 1.4) * dtDays;
      if (demand <= 0.0) continue;
      m.demand += demand;
      // Find operational facilities within the parcel's coverage radius.
      std::vector<std::size_t> cover;
      double coverCap = 0.0;
      double nearestDist = std::numeric_limits<double>::infinity();
      for (std::size_t k = 0; k < fidx.size(); ++k) {
        const auto& f = facilities[fidx[k]];
        const double dist = std::hypot(f.x - p.centerX(), f.y - p.centerY());
        if (f.operational && dist < nearestDist) nearestDist = dist;
        if (f.operational && dist <= f.radius_m) {
          cover.push_back(k);
          coverCap += capAvail[k];
        }
      }
      double served = std::min(demand, coverCap);
      m.served += served;
      m.unmet += demand - served;
      if (type == "emergency") {
        responseDemand += demand;
        responseWeighted += demand * (std::isfinite(nearestDist) ? 1.5 + nearestDist / 500.0 : 60.0);
      }
      if (coverCap > 0.0 && served > 0.0) {
        for (std::size_t k : cover) {
          const double share = served * capAvail[k] / coverCap;
          facilities[fidx[k]].load += share;
          facilityRequested[fidx[k]] += demand * capAvail[k] / coverCap;
        }
      }
    }
    m.coverage = m.demand > 0.0 ? std::clamp(m.served / m.demand, 0.0, 1.0) : 1.0;
    m.response_time_min = type == "emergency" && responseDemand > 0.0 ? responseWeighted / responseDemand : 0.0;
    for (std::size_t k = 0; k < fidx.size(); ++k) {
      auto& f = facilities[fidx[k]];
      f.demand = facilityRequested[fidx[k]];
      f.utilization = capAvail[k] > 0.0 ? f.load / capAvail[k] : 0.0;
      f.unmet = std::max(0.0, f.demand - f.load);
    }
    metrics[type] = m;
  }
  // Daily waste accumulation (reset at day boundary).
  if (prevTick >= 0 && (prevTick / 1440) != day) waste_uncollected_today = 0.0;
  waste_uncollected_today += metrics["waste"].unmet;
  by_type = std::move(metrics);
  (void)popTotal; (void)jobsTotal; (void)studentsTotal;

  for (const auto& [type, m] : by_type) {
    if (m.unmet > 1e-9 && (m.demand > 0.0 ? m.unmet / m.demand : 0.0) > kMaxUnmetAlert) {
      // Logged at most once per tick/type to keep logs bounded.
      sim.log("warn", "services", "Service demand exceeds covered capacity",
              Json{{"type", type}, {"coverage", m.coverage}, {"unmet", m.unmet}});
    }
  }
}

Json Services::toJson() const {
  Json o = Json::object();
  Json fs = Json::array();
  for (const auto& f : facilities) {
    Json j = Json::object();
    j["id"] = f.id; j["type"] = f.type; j["name"] = f.name; j["x"] = f.x; j["y"] = f.y;
    j["capacity"] = f.capacity; j["radius_m"] = f.radius_m; j["operating_cost"] = f.operating_cost;
    j["entity_id"] = static_cast<std::uint64_t>(f.entity_id); j["operational"] = f.operational;
    j["failed_until"] = f.failed_until; j["load"] = f.load; j["demand"] = f.demand; j["unmet"] = f.unmet;
    j["utilization"] = f.utilization;
    fs.push_back(std::move(j));
  }
  o["facilities"] = std::move(fs);
  Json bt = Json::object();
  for (const auto& [t, m] : by_type) bt[t] = typeToJson(m);
  o["by_type"] = std::move(bt);
  o["total_operating_cost_hourly"] = total_operating_cost_hourly;
  o["housing_vacancy_rate"] = housing_vacancy_rate; o["housing_units"] = housing_units; o["housing_occupied"] = housing_occupied;
  o["waste_uncollected_today"] = waste_uncollected_today; o["failures_total"] = failures_total; o["last_tick"] = last_tick;
  return o;
}

void Services::fromJson(const Json& o) {
  facilities.clear();
  for (const auto& j : o.at("facilities").asArray()) {
    FacilityState f;
    f.id = j.at("id").asString(); f.type = j.at("type").asString(); f.name = j.at("name").asString();
    f.x = j.at("x").asDouble(); f.y = j.at("y").asDouble(); f.capacity = static_cast<int>(j.at("capacity").asInt());
    f.radius_m = j.at("radius_m").asDouble(); f.operating_cost = j.at("operating_cost").asDouble();
    f.entity_id = static_cast<world::EntityId>(j.at("entity_id").asInt()); f.operational = j.at("operational").asBool();
    f.failed_until = j.at("failed_until").asInt(); f.load = j.at("load").asDouble(); f.demand = j.at("demand").asDouble();
    f.unmet = j.at("unmet").asDouble(); f.utilization = j.at("utilization").asDouble();
    facilities.push_back(std::move(f));
  }
  by_type.clear();
  for (const auto& [k, v] : o.at("by_type").asObject()) by_type[k] = typeFromJson(v);
  total_operating_cost_hourly = o.at("total_operating_cost_hourly").asDouble();
  housing_vacancy_rate = o.at("housing_vacancy_rate").asDouble();
  housing_units = o.at("housing_units").asDouble(); housing_occupied = o.at("housing_occupied").asDouble();
  waste_uncollected_today = o.at("waste_uncollected_today").asDouble();
  failures_total = o.at("failures_total").asInt(); last_tick = o.at("last_tick").asInt();
}

Json Services::inspect() const {
  Json bt = Json::object();
  for (const auto& [t, m] : by_type) bt[t] = typeToJson(m);
  Json fs = Json::array();
  for (const auto& f : facilities) {
    fs.push_back(Json{{"id", f.id}, {"type", f.type}, {"name", f.name}, {"operational", f.operational},
                      {"capacity", f.capacity}, {"load", f.load}, {"utilization", f.utilization}, {"failed_until", f.failed_until}});
  }
  return Json{{"by_type", std::move(bt)}, {"facilities", std::move(fs)},
              {"total_operating_cost_hourly", total_operating_cost_hourly},
              {"housing_vacancy_rate", housing_vacancy_rate}, {"failures_total", failures_total}};
}

} // namespace civitas::services
