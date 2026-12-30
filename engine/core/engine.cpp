#include "engine.hpp"
#include "hash.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <stdexcept>

namespace civitas::core {

using world::kNoParcel;

namespace {

constexpr int kPriorityEnvironment = 10;
constexpr int kPriorityServices = 20;
constexpr int kPriorityEconomy = 30;
constexpr int kPriorityMobility = 40;
constexpr int kPriorityPolicies = 50;
constexpr int kPriorityPopulation = 60;
// Metrics are recorded before the checkpoint marker of the same time, so a
// checkpoint always contains the sample captured at its time. Both handlers
// stay kernel-neutral (markers are scheduled upfront), so the metric sample's
// state hash, the checkpoint state and the post-batch state hash agree.
constexpr int kPriorityMetrics = 900;
constexpr int kPrioritySnapshot = 1000;

struct PopulationAggregate {
  double population = 0.0;
  double households = 0.0;
  double labor_force = 0.0;
  double employed = 0.0;
  double unemployed = 0.0;
  double unemployment_rate = 0.0;
  double avg_monthly_income = 0.0;
  double avg_happiness = 0.0;
  double avg_household_savings = 0.0;
  double car_ownership = 0.0;
};

PopulationAggregate computePopulationAggregate(const Simulation& sim) {
  PopulationAggregate a;
  a.population = static_cast<double>(sim.population.residents.size());
  a.households = static_cast<double>(sim.population.households.size());
  double income = 0.0, happiness = 0.0, savings = 0.0;
  std::size_t carHouseholds = 0;
  for (const auto& [hid, hh] : sim.population.households) {
    income += hh.income;
    savings += hh.savings;
    if (hh.car_owned) ++carHouseholds;
  }
  for (const auto& [rid, r] : sim.population.residents) {
    happiness += r.happiness;
    if (r.age >= 18 && r.age <= 67 && !r.student) {
      a.labor_force += 1.0;
      if (r.employed) a.employed += 1.0;
      else a.unemployed += 1.0;
    }
  }
  if (a.population > 0.0) a.avg_happiness = happiness / a.population;
  if (a.households > 0.0) {
    a.avg_monthly_income = income / a.households;
    a.avg_household_savings = savings / a.households;
    a.car_ownership = static_cast<double>(carHouseholds) / a.households;
  }
  a.unemployment_rate = a.labor_force > 0.0 ? a.unemployed / a.labor_force : 0.0;
  return a;
}

double averageServiceCoverage(const services::Services& s) {
  double sum = 0.0;
  int n = 0;
  for (const auto& [type, m] : s.by_type) {
    if (m.demand <= 1e-9 && type != "housing") continue;
    sum += m.coverage;
    ++n;
  }
  return n > 0 ? sum / static_cast<double>(n) : 1.0;
}

double averageServiceUnmet(const services::Services& s) {
  double sum = 0.0;
  for (const auto& [type, m] : s.by_type) sum += m.unmet;
  return sum;
}

Json perTypeCoverage(const services::Services& s) {
  Json o = Json::object();
  for (const auto& [type, m] : s.by_type) {
    o[type] = Json{{"coverage", m.coverage}, {"demand", m.demand}, {"served", m.served}, {"unmet", m.unmet}};
  }
  return o;
}

Json buildMetricSample(const Simulation& sim) {
  const PopulationAggregate pop = computePopulationAggregate(sim);
  Json sample = Json::object();
  sample["sim_time"] = sim.now();
  sample["day"] = sim.now() / 1440;
  sample["minute_of_day"] = sim.world.minuteOfDay(sim.now());
  sample["population"] = pop.population;
  sample["households"] = pop.households;
  sample["labor_force"] = pop.labor_force;
  sample["employed"] = pop.employed;
  sample["unemployed"] = pop.unemployed;
  sample["unemployment_rate"] = pop.unemployment_rate;
  sample["employment_rate"] = 1.0 - pop.unemployment_rate;
  sample["avg_monthly_income"] = pop.avg_monthly_income;
  sample["avg_household_savings"] = pop.avg_household_savings;
  sample["avg_happiness"] = pop.avg_happiness;
  sample["car_ownership_rate"] = pop.car_ownership;
  sample["births"] = static_cast<std::int64_t>(sim.population.births);
  sample["deaths"] = static_cast<std::int64_t>(sim.population.deaths);
  sample["relocations"] = static_cast<std::int64_t>(sim.population.relocations);
  sample["businesses"] = static_cast<std::int64_t>(sim.population.businesses.size());
  sample["business_formations"] = static_cast<std::int64_t>(sim.population.business_formations);
  sample["business_closures"] = static_cast<std::int64_t>(sim.population.business_closures);

  sample["gdp_annualized"] = sim.economy.gdp_last_hour * 8760.0;
  sample["gdp_today"] = sim.economy.gdp_today;
  sample["municipal_budget"] = sim.economy.municipal_budget;
  sample["tax_revenue_today"] = sim.economy.tax_revenue_today;
  sample["service_spending_today"] = sim.economy.service_spending_today;
  sample["wages_paid_today"] = sim.economy.wages_paid_today;
  sample["consumption_today"] = sim.economy.consumption_today;
  sample["rent_paid_today"] = sim.economy.rent_paid_today;
  sample["demand_shock"] = sim.economy.demand_shock;

  sample["active_trips"] = sim.mobility.active_trips;
  sample["completed_trips"] = static_cast<std::int64_t>(sim.mobility.stats.completed_trips);
  sample["car_trips"] = static_cast<std::int64_t>(sim.mobility.stats.car_trips);
  sample["transit_trips"] = static_cast<std::int64_t>(sim.mobility.stats.transit_trips);
  sample["walk_trips"] = static_cast<std::int64_t>(sim.mobility.stats.walk_trips);
  sample["freight_trips"] = static_cast<std::int64_t>(sim.mobility.stats.freight_trips);
  sample["mode_share_car"] = sim.mobility.car_share;
  sample["mode_share_transit"] = sim.mobility.transit_share;
  sample["mode_share_walk"] = sim.mobility.walk_share;
  sample["mode_share"] =
      Json{{"car", sim.mobility.car_share}, {"transit", sim.mobility.transit_share}, {"walk", sim.mobility.walk_share}};
  sample["avg_trip_time_min"] = sim.mobility.avg_trip_time_min;
  sample["avg_commute_time_min"] = sim.mobility.avg_commute_time_min;
  sample["congestion_ratio"] = sim.mobility.congestion_ratio;
  sample["transit_coverage"] = sim.mobility.transit_coverage;
  sample["accessibility_index"] = sim.mobility.accessibility_index;
  sample["reroutes"] = static_cast<std::int64_t>(sim.mobility.stats.reroutes);
  sample["denied_boardings"] = static_cast<std::int64_t>(sim.mobility.stats.denied_boardings);
  sample["vehicle_km"] = sim.mobility.stats.vehicle_km;
  sample["passenger_km"] = sim.mobility.stats.passenger_km;

  sample["service_coverage"] = averageServiceCoverage(sim.services);
  sample["service_unmet"] = averageServiceUnmet(sim.services);
  sample["service_by_type"] = perTypeCoverage(sim.services);
  sample["housing_vacancy_rate"] = sim.services.housing_vacancy_rate;
  sample["service_operating_cost_hourly"] = sim.services.total_operating_cost_hourly;
  sample["service_failures_total"] = static_cast<std::int64_t>(sim.services.failures_total);
  sample["waste_uncollected_today"] = sim.services.waste_uncollected_today;

  const auto& env = sim.environment.state;
  sample["temperature_c"] = env.temperature_c;
  sample["avg_temperature_c"] = env.avg_temperature_c;
  sample["aqi"] = env.aqi;
  sample["avg_pollution"] = env.avg_pollution;
  sample["avg_noise_db"] = env.avg_noise_db;
  sample["avg_flood_risk"] = env.avg_flood_risk;
  sample["avg_green_cover"] = env.avg_green_cover;
  sample["rainfall_mm_h"] = env.rainfall_mm_h;
  sample["humidity"] = env.humidity;
  sample["wind_mps"] = env.wind_mps;
  sample["energy_demand_mw"] = env.energy_demand_mw;
  sample["emissions_today_tco2e"] = env.emissions_today_tco2e;
  sample["total_emissions_tco2e"] = env.total_emissions_tco2e;
  sample["flooded_parcels"] = env.flooded_parcels;
  sample["environment_alert_level"] = env.alert_level;

  Json pol = Json::object();
  for (const auto& [k, v] : sim.policies.values()) pol[k] = v;
  sample["policies"] = std::move(pol);

  if (sim.plugins) {
    Json pm = Json::object();
    const auto vals = sim.plugins->computeMetrics(const_cast<Simulation&>(sim));
    for (const auto& [k, v] : vals) pm[k] = v;
    sample["plugin_metrics"] = std::move(pm);
  } else {
    sample["plugin_metrics"] = Json::object();
  }
  return sample;
}

// Hash the logical simulation state. Host planning fields that are recorded
// in the manifest (planned horizon, requested compute device) are excluded so
// that checkpoint/resume and CPU-vs-distributed-CPU runs yield identical
// state hashes for identical logical state. Kernel bookkeeping (counters and
// opaque event ids/sequence numbers) is excluded as well: two runs whose
// pending schedules are logically identical hash the same even when their
// counters or id numbering differ (e.g. a run resumed from a checkpoint
// cancels and reschedules markers, or extends its horizon).
// Kernel-generated scheduler events (kernel.tick.*, kernel.metrics_due,
// kernel.snapshot_due) are excluded too: they are a deterministic function of
// the hashed settings (cadence, metric/snapshot intervals), and their
// presence in the pending list would otherwise make a metric sample's hash
// depend on how far the batch has consumed them. Domain events are kept.
std::string stateHashFor(const Json& body) {
  Json canonical = body;
  if (canonical.isObject() && canonical.contains("settings")) {
    Json& settings = canonical["settings"];
    if (settings.isObject()) {
      settings.asObject().erase("end_minute");
      settings.asObject().erase("backend");
    }
  }
  if (canonical.isObject() && canonical.contains("kernel")) {
    Json& kernel = canonical["kernel"];
    if (kernel.isObject()) {
      kernel.asObject().erase("next_seq");
      kernel.asObject().erase("next_id");
      kernel.asObject().erase("processed");
      kernel.asObject().erase("cancelled");
      if (kernel.contains("events") && kernel["events"].isArray()) {
        Json kept = Json::array();
        for (Json& ev : kernel["events"].asArray()) {
          if (ev.isObject()) {
            ev.asObject().erase("seq");
            ev.asObject().erase("id");
            if (ev.getString("type").rfind("kernel.", 0) == 0) continue; // scheduler-generated
          }
          kept.push_back(std::move(ev));
        }
        kernel["events"] = std::move(kept);
      }
    }
  }
  return sha256(canonical.dump());
}

} // namespace

Simulation::Simulation() = default;

void Simulation::scheduleRepeating(const std::string& type, SimTime first, SimTime period, int priority) {
  if (period <= 0) return;
  kernel.schedule(std::max<SimTime>(first, now_), priority, type, Json{{"period", period}}, "kernel");
}

void Simulation::initialize(const world::World& initialWorld, const std::vector<events::ScheduledEventDef>& scheduled,
                            const RunSettings& settings, compute::IComputeBackend& backend,
                            plugins::PluginManager* pluginManager) {
  settings_ = settings;
  world = initialWorld;
  now_ = 0;
  kernel = EventKernel{};
  metricsMarkerThrough_ = 0;
  snapshotMarkerThrough_ = 0;
  rng.reset(settings_.seed);
  computeBackend = &backend;
  plugins = pluginManager;
  initialized_ = false;
  finalized_ = false;
  finalizedAt_ = -1;
  history.clear();
  logs.clear();
  domainEventSeq = 1;
  if (plugins) plugins->bind(this);

  // The compiled world is static configuration; dynamic entities are created by
  // the simulation. Reset the registry deterministically for every run.
  world.entities.clear();

  policies.initialize(world);
  population.initialize(*this);
  mobility.initialize(*this);
  services.initialize(*this);
  environment.initialize(*this);
  economy.initialize(*this);
  metrics.configure(std::max<std::int64_t>(1, settings_.metric_every_minutes));

  // Cadence configuration. Zero/negative cadence disables a subsystem.
  auto cadenceOf = [&](const std::string& name, SimTime fallback) -> SimTime {
    auto it = settings_.cadence.find(name);
    return it == settings_.cadence.end() ? fallback : it->second;
  };
  scheduleRepeating("kernel.tick.environment", cadenceOf("environment", 60), cadenceOf("environment", 60), kPriorityEnvironment);
  scheduleRepeating("kernel.tick.services", cadenceOf("services", 30), cadenceOf("services", 30), kPriorityServices);
  scheduleRepeating("kernel.tick.economy", cadenceOf("economy", 60), cadenceOf("economy", 60), kPriorityEconomy);
  scheduleRepeating("kernel.tick.mobility", cadenceOf("mobility", 15), cadenceOf("mobility", 15), kPriorityMobility);
  scheduleRepeating("kernel.tick.policies", cadenceOf("policies", 1440), cadenceOf("policies", 1440), kPriorityPolicies);
  scheduleRepeating("kernel.tick.population", cadenceOf("population", 1440), cadenceOf("population", 1440),
                    kPriorityPopulation);

  for (const auto& ev : scheduled) {
    if (ev.at_minute < 0) continue;
    kernel.schedule(ev.at_minute, ev.priority, ev.type, ev.data, ev.source);
  }

  // Initial metrics and run-start record are emitted after all initial events
  // are scheduled so the state hash includes the full schedule.
  recordDomainEvent("run.started",
                    Json{{"project", settings_.project_name}, {"scenario", settings_.scenario_name},
                         {"seed", settings_.seed},
                         {"engine_version", std::string(kEngineVersion)}},
                    "kernel");
  // Apply plugin policy hooks once at initialization so plugin influence is
  // part of the initial state and t=0 metrics, even for runs shorter than the
  // policy cadence (hooks also re-run on every policies tick).
  if (plugins) plugins->applyPolicyHooks(*this);
  scheduleMetricsAndCheckpoints();
  initialized_ = true;
  recordMetrics();
  log("info", "kernel", "Simulation initialized",
      Json{{"seed", settings_.seed}, {"end_minute", settings_.end_minute}, {"backend", backend.name()},
           {"scheduled_events", static_cast<std::int64_t>(scheduled.size())}});
  verifyInvariants();
  if (settings_.end_minute <= 0) finalize();
}

void Simulation::verifyInvariants() {
  if (!initialized_) return;
  InvariantReport report = checkInvariants(*this);
  invariants_.checks += report.checks;
  for (const auto& v : report.violations) {
    if (invariants_.violations.size() < 100) invariants_.violations.push_back(v);
  }
  if (!report.violations.empty()) {
    const std::size_t shown = std::min<std::size_t>(report.violations.size(), 5);
    for (std::size_t i = 0; i < shown; ++i) {
      log("error", "invariants", "Invariant violated: " + report.violations[i].check,
          Json{{"detail", report.violations[i].detail}});
    }
  }
}

void Simulation::scheduleMetricsAndCheckpoints() {
  // Metrics and checkpoint markers are scheduled once, upfront on their grids
  // (the handlers do not reschedule themselves). That keeps the handlers
  // kernel-neutral, so the metric sample and the checkpoint captured at a
  // marker reflect the complete state at that time and match the state hash
  // after the batch. Extending a run schedules only the markers beyond the
  // current coverage, so markers are never duplicated.
  if (settings_.metric_every_minutes > 0) {
    const SimTime period = settings_.metric_every_minutes;
    for (SimTime t = metricsMarkerThrough_ + period; t <= settings_.end_minute; t += period) {
      kernel.schedule(t, kPriorityMetrics, "kernel.metrics_due", Json::object(), "kernel");
      metricsMarkerThrough_ = t;
    }
  }
  if (settings_.snapshot_every_minutes > 0) {
    const SimTime period = settings_.snapshot_every_minutes;
    for (SimTime t = snapshotMarkerThrough_ + period; t <= settings_.end_minute; t += period) {
      kernel.schedule(t, kPrioritySnapshot, "kernel.snapshot_due", Json::object(), "kernel");
      snapshotMarkerThrough_ = t;
    }
  }
}

void Simulation::tickSubsystem(const std::string& name) {
  if (name == "environment") {
    if (computeBackend) environment.tick(*this);
  } else if (name == "services") {
    services.tick(*this);
  } else if (name == "economy") {
    economy.tick(*this);
  } else if (name == "mobility") {
    mobility.tick(*this);
  } else if (name == "policies") {
    policies.noteTick(now_);
    if (plugins) plugins->applyPolicyHooks(*this);
  } else if (name == "population") {
    population.dailyTick(*this);
  }
}

void Simulation::handleEvent(const Event& event) {
  const std::string& type = event.type;
  if (type.rfind("kernel.tick.", 0) == 0) {
    const std::string name = type.substr(std::string("kernel.tick.").length());
    const SimTime period = event.data.getInt("period", 0);
    if (period > 0) {
      kernel.schedule(event.time + period, event.priority, event.type, event.data, "kernel");
    }
    tickSubsystem(name);
    return;
  }
  if (type == "kernel.metrics_due") {
    // Markers are scheduled upfront on their grids; the handler stays
    // kernel-neutral so the sample reflects the complete state at this time.
    recordMetrics();
    return;
  }
  if (type == "kernel.snapshot_due") {
    if (!sink_) return;
    const Json snap = snapshot();
    sink_->onCheckpoint(snap);
    return;
  }
  if (type == "kernel.run_end") {
    // Legacy checkpoints could carry a run-end marker; the horizon is a host
    // setting now and is enforced by runTo()/stepNextBatch().
    finalize();
    return;
  }
  handleDomainEvent(event);
}

void Simulation::handleDomainEvent(const Event& event) {
  const std::string& type = event.type;
  const Json& data = event.data;
  bool applied = false;
  std::string reason;

  auto reject = [&](const std::string& why) { reason = why; };

  if (type == "policy.change") {
    const std::string name = data.getString("name");
    const double value = data.getDouble("value", 0.0);
    const double before = policies.get(name, 0.0);
    std::string err;
    if (name.empty()) reject("missing policy name");
    else if (!policies.set(name, value, &err)) reject(err);
    else {
      applied = true;
      recordDomainEvent("policy.changed",
                        Json{{"policy", name}, {"before", before}, {"after", policies.get(name, 0.0)}}, "policies");
    }
  } else if (type == "infrastructure.closure") {
    const std::string edgeKey = data.getString("edge_id");
    const int edgeId = world.findEdge(edgeKey);
    const bool permanent = data.getBool("permanent", false);
    const SimTime duration = std::max<std::int64_t>(1, data.getInt("duration_minutes", 60));
    if (edgeId < 0) reject("unknown edge_id '" + edgeKey + "'");
    else {
      applied = mobility.applyClosure(*this, edgeId, now_ + duration, permanent) > 0;
      recordDomainEvent("infrastructure.closed",
                        Json{{"edge_id", edgeKey}, {"permanent", permanent},
                             {"until", permanent ? Json(0) : Json(now_ + duration)},
                             {"reason", data.getString("reason", "")}},
                        "mobility");
    }
  } else if (type == "infrastructure.reopen") {
    const std::string edgeKey = data.getString("edge_id");
    const int edgeId = world.findEdge(edgeKey);
    if (edgeId < 0) reject("unknown edge_id '" + edgeKey + "'");
    else {
      applied = mobility.applyReopen(*this, edgeId) > 0;
      recordDomainEvent("infrastructure.reopened", Json{{"edge_id", edgeKey}}, "mobility");
    }
  } else if (type == "infrastructure.incident") {
    const std::string edgeKey = data.getString("edge_id");
    const int edgeId = world.findEdge(edgeKey);
    const double factor = data.getDouble("factor", 0.5);
    const SimTime duration = std::max<std::int64_t>(1, data.getInt("duration_minutes", 60));
    if (edgeId < 0) reject("unknown edge_id '" + edgeKey + "'");
    else {
      applied = mobility.applyIncident(*this, edgeId, factor, now_ + duration) > 0;
      recordDomainEvent("infrastructure.incident_started",
                        Json{{"edge_id", edgeKey}, {"factor", factor}, {"until", now_ + duration}},
                        "mobility");
    }
  } else if (type == "transit.disruption") {
    const std::string lineId = data.getString("line_id");
    const SimTime duration = std::max<std::int64_t>(1, data.getInt("duration_minutes", 60));
    if (world.findTransitLine(lineId) < 0) reject("unknown line_id '" + lineId + "'");
    else {
      applied = mobility.applyTransitDisruption(*this, lineId, now_ + duration) > 0;
      recordDomainEvent("transit.disrupted",
                        Json{{"line_id", lineId}, {"until", now_ + duration}, {"reason", data.getString("reason", "")}},
                        "mobility");
    }
  } else if (type == "environment.weather_alert") {
    const int level = static_cast<int>(std::clamp<std::int64_t>(data.getInt("level", 1), 0, 3));
    const SimTime duration = std::max<std::int64_t>(1, data.getInt("duration_minutes", 120));
    const std::string message = data.getString("message", "Weather advisory");
    environment.applyWeatherAlert(*this, message, level, now_ + duration);
    applied = true;
    recordDomainEvent("environment.weather_alert_active",
                      Json{{"message", message}, {"level", level}, {"until", now_ + duration}}, "environment");
  } else if (type == "environment.flood") {
    const SimTime duration = std::max<std::int64_t>(1, data.getInt("duration_minutes", 180));
    const double severity = data.getDouble("severity", 0.6);
    environment.applyFlood(*this, now_ + duration, severity);
    applied = true;
    recordDomainEvent("environment.flood_started",
                      Json{{"severity", environment.flood_severity}, {"until", now_ + duration}}, "environment");
  } else if (type == "environment.heatwave") {
    const SimTime duration = std::max<std::int64_t>(1, data.getInt("duration_minutes", 180));
    const double extra = data.getDouble("extra_c", 5.0);
    environment.applyHeatwave(*this, now_ + duration, extra);
    applied = true;
    recordDomainEvent("environment.heatwave_started",
                      Json{{"extra_c", environment.heatwave_extra_c}, {"until", now_ + duration}}, "environment");
  } else if (type == "economy.shock") {
    const double multiplier = data.getDouble("demand_multiplier", 0.8);
    const SimTime duration = std::max<std::int64_t>(1, data.getInt("duration_minutes", 240));
    economy.applyShock(*this, multiplier, now_ + duration);
    applied = true;
  } else if (type == "landuse.rezone") {
    const std::string key = data.getString("parcel");
    const std::string zone = data.getString("zone");
    static const std::set<std::string> zones = {"residential", "commercial", "industrial", "mixed", "civic", "park"};
    auto* p = world.findParcelByKey(key);
    if (!p) reject("unknown parcel '" + key + "'");
    else if (!zones.count(zone)) reject("unknown zone '" + zone + "'");
    else {
      const std::string previous = p->zone;
      world.setZone(p->id, zone);
      applied = true;
      recordDomainEvent("landuse.rezoned",
                        Json{{"parcel", key}, {"before", previous}, {"after", zone}}, "world");
    }
  } else if (type == "service.failure") {
    const std::string fid = data.getString("facility_id");
    const SimTime duration = std::max<std::int64_t>(1, data.getInt("duration_minutes", 120));
    const int n = services.failFacility(*this, fid, now_ + duration);
    if (n == 0) reject("unknown facility_id '" + fid + "'");
    else applied = true;
  } else if (type == "service.restore") {
    const std::string fid = data.getString("facility_id");
    const int n = services.restoreFacility(*this, fid);
    if (n == 0) reject("unknown facility_id '" + fid + "'");
    else applied = true;
  } else if (events::isPluginEventType(type)) {
    if (!plugins) reject("no plugin manager attached");
    else if (!plugins->hasEventHandler(type)) reject("no plugin event handler registered for '" + type + "'");
    else {
      applied = plugins->dispatchEvent(*this, type, data);
      if (!applied) reject("plugin handler reported not handled");
    }
  } else {
    reject("unsupported event type '" + type + "'");
  }

  Json record = Json{{"event_id", static_cast<std::uint64_t>(event.id)},
                     {"priority", event.priority},
                     {"source", event.source},
                     {"request", data},
                     {"applied", applied}};
  if (!reason.empty()) record["reason"] = reason;
  if (!applied) {
    log("warn", "kernel", "Domain event rejected: " + type, Json{{"reason", reason}, {"event_id", static_cast<std::uint64_t>(event.id)}});
  }
  recordDomainEvent("event." + type, std::move(record), event.source);
}

bool Simulation::stepNextBatch(SimTime* batchTime) {
  if (!initialized_) return false;
  if (finalized_ || now_ >= settings_.end_minute) {
    finalize();
    return false;
  }
  if (kernel.empty()) {
    finalize();
    return false;
  }
  SimTime bt = now_;
  const std::size_t processed = kernel.processNextBatch(
      [&](const Event& e) {
        now_ = e.time;
        kernel.setCurrentTime(e.time);
        handleEvent(e);
      },
      &bt);
  if (processed == 0) {
    finalize();
    return false;
  }
  now_ = bt;
  kernel.setCurrentTime(now_);
  verifyInvariants();
  if (batchTime) *batchTime = bt;
  if (now_ >= settings_.end_minute) {
    finalize();
    return false;
  }
  return true;
}

std::int64_t Simulation::runTo(SimTime target) {
  if (!initialized_) return 0;
  const SimTime limit = std::min(target, settings_.end_minute);
  std::int64_t batches = 0;
  while (!finalized_ && now_ < settings_.end_minute) {
    if (kernel.empty()) break;
    if (kernel.nextTime() > limit) break;
    SimTime bt = now_;
    const std::size_t processed = kernel.processNextBatch(
        [&](const Event& e) {
          now_ = e.time;
          kernel.setCurrentTime(e.time);
          handleEvent(e);
        },
        &bt);
    if (processed == 0) break;
    now_ = bt;
    kernel.setCurrentTime(now_);
    verifyInvariants();
    ++batches;
    if (now_ >= settings_.end_minute) {
      finalize();
      break;
    }
  }
  if (now_ >= settings_.end_minute) finalize();
  return batches;
}

void Simulation::finalize() {
  if (!initialized_) return;
  if (finalized_ && finalizedAt_ == now_) return;
  const auto* latest = metrics.latest();
  if (!latest || latest->at("sim_time").asInt() != now_) {
    recordMetrics();
  }
  finalized_ = true;
  finalizedAt_ = now_;
}

Json Simulation::stateBody() const {
  Json body = Json::object();
  body["format"] = "civitas.state/v1";
  body["state_format_version"] = kStateFormatVersion;
  body["engine_version"] = std::string(kEngineVersion);
  body["sim_time"] = now_;
  Json s = Json::object();
  s["seed"] = settings_.seed;
  // NOTE: the planned horizon (end_minute) is intentionally not part of the
  // hashed state. Extending/resuming a run must produce the same state hash
  // and observable trajectory as a straight run to the final horizon.
  s["backend"] = settings_.backend;
  s["scenario_name"] = settings_.scenario_name;
  s["project_name"] = settings_.project_name;
  s["metric_every_minutes"] = settings_.metric_every_minutes;
  s["snapshot_every_minutes"] = settings_.snapshot_every_minutes;
  s["record_events"] = settings_.record_events;
  Json cad = Json::object();
  for (const auto& [k, v] : settings_.cadence) cad[k] = v;
  s["cadence"] = std::move(cad);
  body["settings"] = std::move(s);
  body["domain_event_seq"] = static_cast<std::uint64_t>(domainEventSeq);
  body["kernel"] = kernel.toJson();
  body["rng"] = rng.toJson();
  body["world"] = world.toJson();
  body["population"] = population.toJson();
  body["mobility"] = mobility.toJson();
  body["economy"] = economy.toJson();
  body["services"] = services.toJson();
  body["environment"] = environment.toJson();
  body["policies"] = policies.toJson();
  return body;
}

std::string Simulation::stateHash() const {
  return stateHashFor(stateBody());
}

Json Simulation::snapshotWithState(const Json& body) const {
  Json snap = Json::object();
  snap["format"] = std::string(kCheckpointSchemaV1);
  snap["engine_version"] = std::string(kEngineVersion);
  snap["state_format_version"] = kStateFormatVersion;
  snap["sim_time"] = now_;
  snap["state_hash"] = stateHashFor(body);
  snap["state"] = body;
  snap["horizon"] = Json{{"end_minute", settings_.end_minute}};
  Json outputs = Json::object();
  outputs["metrics"] = metrics.toJson();
  Json hist = Json::array();
  for (const auto& h : history) hist.push_back(h);
  outputs["history"] = std::move(hist);
  Json lg = Json::array();
  for (const auto& l : logs) lg.push_back(l);
  outputs["logs"] = std::move(lg);
  snap["outputs"] = std::move(outputs);
  snap["plugins"] = plugins ? plugins->metadataJson() : Json::array();
  snap["compute"] = Json{{"backend", settings_.backend},
                         {"active_backend", computeBackend ? computeBackend->name() : std::string("none")}};
  return snap;
}

Json Simulation::snapshot() const { return snapshotWithState(stateBody()); }

bool Simulation::restore(const Json& snapshot, compute::IComputeBackend& backend, plugins::PluginManager* pluginManager,
                         std::string* error) {
  auto fail = [&](const std::string& msg) {
    if (error) *error = msg;
    return false;
  };
  if (!snapshot.isObject()) return fail("checkpoint is not a JSON object");
  const Json* statePtr = &snapshot;
  if (snapshot.contains("state")) {
    const std::string fmt = snapshot.getString("format");
    if (!fmt.empty() && fmt != std::string(kCheckpointSchemaV1)) {
      return fail("unsupported checkpoint format '" + fmt + "' (expected " + std::string(kCheckpointSchemaV1) + ")");
    }
    if (snapshot.contains("state_hash")) {
      const std::string expected = snapshot.getString("state_hash");
      const std::string actual = stateHashFor(snapshot.at("state"));
      if (expected != actual) {
        return fail("checkpoint state hash mismatch: header " + expected + " but body hashes to " + actual);
      }
    }
    statePtr = &snapshot.at("state");
  }
  const Json& st = *statePtr;
  if (!st.isObject()) return fail("checkpoint state is not an object");
  if (!st.contains("settings") || !st.contains("kernel") || !st.contains("world") || !st.contains("population") ||
      !st.contains("mobility") || !st.contains("economy") || !st.contains("services") || !st.contains("environment") ||
      !st.contains("policies") || !st.contains("rng") || !st.contains("sim_time")) {
    return fail("checkpoint state is missing required sections");
  }
  const std::string ver = st.getString("engine_version");
  if (!ver.empty()) {
    auto major = [](const std::string& v) { return v.substr(0, v.find('.')); };
    if (major(ver) != major(std::string(kEngineVersion))) {
      return fail("checkpoint engine version " + ver + " is incompatible with engine " + std::string(kEngineVersion));
    }
  }
  try {
    RunSettings ns;
    const Json& s = st.at("settings");
    ns.seed = static_cast<std::uint64_t>(s.at("seed").asInt());
    ns.end_minute = s.getInt("end_minute", 0);
    ns.backend = s.getString("backend", "cpu");
    ns.scenario_name = s.getString("scenario_name", "");
    ns.project_name = s.getString("project_name", "");
    ns.metric_every_minutes = s.getInt("metric_every_minutes", 30);
    ns.snapshot_every_minutes = s.getInt("snapshot_every_minutes", 60);
    ns.record_events = s.getBool("record_events", true);
    if (s.contains("cadence")) {
      for (const auto& [k, v] : s.at("cadence").asObject()) ns.cadence[k] = v.asInt();
    }
    if (snapshot.contains("horizon") && snapshot.at("horizon").isObject() &&
        snapshot.at("horizon").contains("end_minute")) {
      ns.end_minute = snapshot.at("horizon").at("end_minute").asInt();
    }
    settings_ = std::move(ns);
    now_ = st.at("sim_time").asInt();
    domainEventSeq = static_cast<std::uint64_t>(st.getInt("domain_event_seq", 1));
    rng.fromJson(st.at("rng"));
    kernel.fromJson(st.at("kernel"));
    {
      // Strip legacy run_end markers so restore+extend has the same kernel
      // queue as a straight run to the new horizon.
      std::vector<std::uint64_t> legacyRunEnds;
      Json kj = kernel.toJson();
      for (const auto& e : kj.at("events").asArray()) {
        if (e.getString("type") == "kernel.run_end")
          legacyRunEnds.push_back(static_cast<std::uint64_t>(e.at("id").asInt()));
      }
      for (auto id : legacyRunEnds) kernel.cancel(id);
    }
    // Rebuild the metrics/checkpoint marker grid for the restored horizon:
    // cancel the markers carried by the checkpoint and reschedule from the
    // restored time, aligned to each marker's grid.
    {
      std::vector<std::uint64_t> markers;
      Json kj = kernel.toJson();
      for (const auto& e : kj.at("events").asArray()) {
        const std::string ty = e.getString("type");
        if (ty == "kernel.metrics_due" || ty == "kernel.snapshot_due")
          markers.push_back(static_cast<std::uint64_t>(e.at("id").asInt()));
      }
      for (auto id : markers) kernel.cancel(id);
    }
    metricsMarkerThrough_ = settings_.metric_every_minutes > 0
                                ? (now_ / settings_.metric_every_minutes) * settings_.metric_every_minutes
                                : 0;
    snapshotMarkerThrough_ = settings_.snapshot_every_minutes > 0
                                 ? (now_ / settings_.snapshot_every_minutes) * settings_.snapshot_every_minutes
                                 : 0;
    scheduleMetricsAndCheckpoints();
    world.fromJson(st.at("world"));
    // Rebuild policy defaults/bounds from the restored world's policy
    // definitions before overlaying the checkpointed values, so validation
    // (ranges, known names) works identically after restore.
    policies.initialize(world);
    population.fromJson(st.at("population"));
    mobility.fromJson(st.at("mobility"));
    economy.fromJson(st.at("economy"));
    services.fromJson(st.at("services"));
    environment.fromJson(st.at("environment"));
    policies.fromJson(st.at("policies"));
    // Rebuild non-serialized transit vehicle entity lists from vehicle state.
    for (auto& line : world.transit_lines) line.vehicle_entities.clear();
    for (const auto& [vid, v] : mobility.vehicles) {
      if (v.kind != "transit" || v.line_id.empty()) continue;
      const int li = world.findTransitLine(v.line_id);
      if (li >= 0) world.transit_lines[static_cast<std::size_t>(li)].vehicle_entities.push_back(std::to_string(vid));
    }
    computeBackend = &backend;
    plugins = pluginManager;
    if (plugins) plugins->bind(this);
    metrics.configure(std::max<std::int64_t>(1, settings_.metric_every_minutes));
    history.clear();
    logs.clear();
    if (snapshot.contains("outputs") && snapshot.at("outputs").isObject()) {
      const Json& out = snapshot.at("outputs");
      if (out.contains("metrics")) metrics.fromJson(out.at("metrics"));
      if (out.contains("history")) for (const auto& h : out.at("history").asArray()) history.push_back(h);
      if (out.contains("logs")) for (const auto& l : out.at("logs").asArray()) logs.push_back(l);
    }
    initialized_ = true;
    finalized_ = false;
    finalizedAt_ = -1;
    sink_ = nullptr;
    invariants_ = InvariantReport{};
    verifyInvariants();
  } catch (const std::exception& ex) {
    initialized_ = false;
    return fail(std::string("failed to restore checkpoint: ") + ex.what());
  }
  return true;
}

void Simulation::extendRun(SimTime newEndMinute) {
  if (!initialized_) return;
  if (newEndMinute <= settings_.end_minute) return;
  settings_.end_minute = newEndMinute;
  if (finalized_) {
    finalized_ = false;
    finalizedAt_ = -1;
  }
  // Remove any legacy run_end markers; the horizon is enforced by the run loop.
  std::vector<std::uint64_t> legacyRunEnds;
  Json kj = kernel.toJson();
  for (const auto& e : kj.at("events").asArray()) {
    if (e.getString("type") == "kernel.run_end")
      legacyRunEnds.push_back(static_cast<std::uint64_t>(e.at("id").asInt()));
  }
  for (auto id : legacyRunEnds) kernel.cancel(id);
  // Schedule markers for the extended horizon (incremental: only times beyond
  // the current marker coverage).
  scheduleMetricsAndCheckpoints();
  log("info", "kernel", "Run extended", Json{{"end_minute", newEndMinute}});
}

void Simulation::recordDomainEvent(const std::string& type, Json data, const std::string& source) {
  Json rec = Json::object();
  rec["seq"] = static_cast<std::uint64_t>(domainEventSeq++);
  rec["time"] = now_;
  rec["type"] = type;
  rec["source"] = source;
  rec["data"] = std::move(data);
  history.push_back(rec);
  if (settings_.record_events && sink_) sink_->onDomainEvent(rec);
}

void Simulation::log(const std::string& level, const std::string& subsystem, const std::string& message, Json fields) {
  Json rec = Json::object();
  rec["time"] = now_;
  rec["level"] = level;
  rec["subsystem"] = subsystem;
  rec["message"] = message;
  rec["fields"] = std::move(fields);
  logs.push_back(rec);
  if (sink_) sink_->onLog(rec);
}

void Simulation::recordMetrics() {
  Json sample = buildMetricSample(*this);
  sample["state_hash"] = stateHash();
  const Json copy = sample;
  metrics.add(now_, std::move(sample));
  if (sink_) sink_->onMetric(copy);
}

Json Simulation::runMetadata() const {
  Json o = Json::object();
  o["format"] = std::string(kResultSchemaV1);
  o["engine"] = Json{{"name", std::string(kEngineName)},
                     {"version", std::string(kEngineVersion)},
                     {"state_format_version", kStateFormatVersion}};
  o["project"] = settings_.project_name;
  o["scenario"] = settings_.scenario_name;
  o["seed"] = settings_.seed;
  o["started_at_sim_time"] = 0;
  o["sim_time"] = now_;
  o["end_minute"] = settings_.end_minute;
  o["finalized"] = finalized_;
  Json s = Json::object();
  s["metric_every_minutes"] = settings_.metric_every_minutes;
  s["snapshot_every_minutes"] = settings_.snapshot_every_minutes;
  s["record_events"] = settings_.record_events;
  Json cad = Json::object();
  for (const auto& [k, v] : settings_.cadence) cad[k] = v;
  s["cadence"] = std::move(cad);
  o["settings"] = std::move(s);
  o["state_hash"] = stateHash();
  if (computeBackend) {
    const auto d = computeBackend->deviceInfo();
    o["compute"] = Json{{"requested_backend", d.requested_backend},
                        {"active_backend", d.active_backend},
                        {"backend_name", computeBackend->name()},
                        {"device_name", d.device_name},
                        {"device_index", d.device_index},
                        {"compute_capability", d.compute_capability},
                        {"total_memory_bytes", d.total_memory_bytes},
                        {"free_memory_bytes", d.free_memory_bytes},
                        {"cuda_compiled", d.cuda_compiled},
                        {"fallback_used", d.fallback_used},
                        {"fallback_reason", d.fallback_reason},
                        {"environment_abs_tolerance", d.environment_abs_tolerance},
                        {"agent_scores_exact", d.agent_scores_exact}};
  } else {
    o["compute"] = Json{{"active_backend", "none"}};
  }
  o["plugins"] = plugins ? plugins->metadataJson() : Json::array();
  o["declarations"] = plugins ? plugins->declarationsJson() : Json::object();
  o["kernel"] = Json{{"events_scheduled", static_cast<std::uint64_t>(kernel.totalScheduled())},
                     {"events_processed", static_cast<std::uint64_t>(kernel.totalProcessed())},
                     {"events_cancelled", static_cast<std::uint64_t>(kernel.totalCancelled())},
                     {"events_pending", static_cast<std::uint64_t>(kernel.pending())}};
  o["domain_events"] = static_cast<std::uint64_t>(domainEventSeq - 1);
  o["metric_samples"] = static_cast<std::uint64_t>(metrics.samples().size());
  o["log_records"] = static_cast<std::uint64_t>(logs.size());
  return o;
}

Json Simulation::subsystemCatalog() const {
  auto infoJson = [](const SubsystemInfo& i) {
    Json o = Json::object();
    o["name"] = i.name;
    o["description"] = i.description;
    Json sa = Json::array();
    for (const auto& x : i.state_fields) sa.push_back(x);
    o["state_fields"] = std::move(sa);
    Json ia = Json::array();
    for (const auto& x : i.inputs) ia.push_back(x);
    o["inputs"] = std::move(ia);
    Json oa = Json::array();
    for (const auto& x : i.outputs) oa.push_back(x);
    o["outputs"] = std::move(oa);
    Json da = Json::array();
    for (const auto& x : i.dependencies) da.push_back(x);
    o["dependencies"] = std::move(da);
    o["cadence_minutes"] = i.cadence_minutes;
    Json rl = Json::object();
    for (const auto& [k, v] : i.resource_limits) rl[k] = v;
    o["resource_limits"] = std::move(rl);
    Json ma = Json::array();
    for (const auto& x : i.metrics) ma.push_back(x);
    o["metrics"] = std::move(ma);
    return o;
  };
  Json arr = Json::array();
  arr.push_back(infoJson(environment.describe()));
  arr.push_back(infoJson(services.describe()));
  arr.push_back(infoJson(economy.describe()));
  arr.push_back(infoJson(mobility.describe()));
  arr.push_back(infoJson(policies.describe()));
  arr.push_back(infoJson(population.describe()));
  arr.push_back(infoJson(metrics.describe()));
  if (plugins) arr.push_back(infoJson(plugins->describe()));
  SubsystemInfo kernelInfo;
  kernelInfo.name = "kernel";
  kernelInfo.description = "Deterministic discrete-event scheduler with virtual time, priority and stable sequence tie-breaking.";
  kernelInfo.state_fields = {"active events", "sequence counters", "cursors"};
  kernelInfo.inputs = {"scheduled project events", "subsystem cadence ticks", "metrics/snapshot/run-end markers"};
  kernelInfo.outputs = {"ordered event dispatch", "history records", "checkpoints and metrics"};
  kernelInfo.dependencies = {};
  kernelInfo.cadence_minutes = 0;
  kernelInfo.resource_limits = {{"max_events_per_batch", static_cast<double>(EventKernel::kMaxBatchEvents)}};
  kernelInfo.metrics = {"events_scheduled", "events_processed", "events_cancelled"};
  arr.push_back(infoJson(kernelInfo));
  Json out = Json::object();
  out["format"] = "civitas.subsystems/v1";
  out["subsystems"] = std::move(arr);
  out["builtin_event_types"] = Json::array();
  for (const auto& t : events::builtinEventTypes()) out["builtin_event_types"].push_back(t);
  out["event_descriptions"] = Json::object();
  for (const auto& t : events::builtinEventTypes())
    out["event_descriptions"][t] = events::eventTypeDescription(t);
  return out;
}

Json Simulation::inspectEntity(world::EntityId id) const {
  const auto* e = world.findEntity(id);
  if (!e) {
    return Json{{"found", false}, {"id", static_cast<std::uint64_t>(id)}};
  }
  Json o = Json::object();
  o["found"] = true;
  o["id"] = static_cast<std::uint64_t>(id);
  o["kind"] = world::entityKindName(e->kind);
  o["name"] = e->name;
  o["x"] = e->x;
  o["y"] = e->y;
  o["parcel"] = e->parcel == kNoParcel ? Json(nullptr) : Json(static_cast<std::int64_t>(e->parcel));
  o["active"] = e->active;
  switch (e->kind) {
    case world::EntityKind::Household: {
      if (const auto* hh = population.household(id)) {
        Json members = Json::array();
        for (auto m : hh->members) members.push_back(static_cast<std::uint64_t>(m));
        o["household"] = Json{{"parcel", static_cast<std::int64_t>(hh->parcel)}, {"members", std::move(members)},
                              {"income", hh->income}, {"savings", hh->savings}, {"rent", hh->rent},
                              {"satisfaction", hh->satisfaction}, {"car_owned", hh->car_owned},
                              {"vehicle_id", static_cast<std::uint64_t>(hh->vehicle_id)}};
      }
      break;
    }
    case world::EntityKind::Resident: {
      if (const auto* r = population.resident(id)) {
        o["resident"] =
            Json{{"household", static_cast<std::uint64_t>(r->household)},
                 {"age", r->age}, {"occupation", r->occupation}, {"employed", r->employed},
                 {"student", r->student}, {"wage", r->wage}, {"education", r->education},
                 {"health", r->health}, {"happiness", r->happiness},
                 {"activity", r->activity}, {"in_transit", r->in_transit}, {"trip_mode", r->trip_mode},
                 {"trip_purpose", r->trip_purpose}, {"trips_today", r->trips_today},
                 {"home_parcel", r->home_parcel == kNoParcel ? Json(nullptr) : Json(static_cast<std::int64_t>(r->home_parcel))},
                 {"work_parcel", r->work_parcel == kNoParcel ? Json(nullptr) : Json(static_cast<std::int64_t>(r->work_parcel))},
                 {"location_parcel", r->location_parcel == kNoParcel ? Json(nullptr) : Json(static_cast<std::int64_t>(r->location_parcel))},
                 {"needs", Json{{"energy", r->need_energy}, {"food", r->need_food}, {"social", r->need_social}, {"health", r->need_health}}},
                 {"route_steps", static_cast<std::int64_t>(r->active_route.steps.size())}};
      }
      break;
    }
    case world::EntityKind::Business:
    case world::EntityKind::Institution: {
      if (const auto* b = population.business(id)) {
        o["business"] = Json{{"sector", b->sector}, {"institution", b->institution}, {"job_slots", b->job_slots},
                             {"employees", static_cast<std::int64_t>(b->employees.size())},
                             {"capital", b->capital}, {"wage", b->wage}, {"revenue_ytd", b->revenue_ytd},
                             {"profit_ytd", b->profit_ytd}, {"inventory", b->inventory}, {"demand", b->demand},
                             {"productivity", b->productivity}, {"active", b->active},
                             {"freight_vehicle", static_cast<std::uint64_t>(b->freight_vehicle)}};
      }
      break;
    }
    case world::EntityKind::Vehicle:
    case world::EntityKind::TransitVehicle:
    case world::EntityKind::FreightVehicle: {
      if (const auto* v = mobility.vehicle(id)) {
        o["vehicle"] = Json{{"kind", v->kind}, {"active", v->active}, {"line_id", v->line_id},
                            {"purpose", v->purpose}, {"household", static_cast<std::uint64_t>(v->household)},
                            {"business", static_cast<std::uint64_t>(v->business)},
                            {"driver", static_cast<std::uint64_t>(v->driver)},
                            {"depart_minute", v->depart_minute}, {"eta_minute", v->eta_minute},
                            {"load", v->load}, {"route_steps", static_cast<std::int64_t>(v->route.steps.size())},
                            {"route_index", v->route_index}, {"progress_m", v->progress_m}};
      }
      break;
    }
    case world::EntityKind::Facility: {
      for (const auto& f : services.facilities) {
        if (f.entity_id != id) continue;
        o["facility"] = Json{{"id", f.id}, {"type", f.type}, {"capacity", f.capacity},
                             {"operational", f.operational}, {"failed_until", f.failed_until},
                             {"load", f.load}, {"demand", f.demand}, {"unmet", f.unmet},
                             {"utilization", f.utilization}};
        break;
      }
      break;
    }
    default:
      break;
  }
  if (const auto* p = world.parcel(e->parcel)) {
    o["parcel_info"] = Json{{"key", p->key}, {"zone", p->zone}, {"name", p->name},
                            {"neighborhood", p->neighborhood}, {"density", p->density},
                            {"land_value", p->land_value}, {"rent", p->rent}};
  }
  return o;
}

Json Simulation::inspectLocation(double x, double y) const {
  Json o = Json::object();
  o["x"] = x;
  o["y"] = y;
  const auto& t = world.terrain;
  const int cell = t.cellIndexAt(x, y);
  o["in_bounds"] = cell >= 0;
  if (cell >= 0) {
    const std::size_t i = static_cast<std::size_t>(cell);
    const int c = cell % std::max(1, t.cols);
    const int r = cell / std::max(1, t.cols);
    auto at = [i](const std::vector<float>& v) { return i < v.size() ? static_cast<double>(v[i]) : 0.0; };
    o["cell"] = Json{{"index", cell}, {"col", c}, {"row", r},
                     {"elevation_m", at(t.elevation_m)}, {"water", i < t.water.size() ? t.water[i] != 0 : false},
                     {"land_cover", i < t.land_cover.size() ? t.land_cover[i] : ""},
                     {"temperature_c", at(t.temperature_c)}, {"heat_index", at(t.heat_index)},
                     {"pollution", at(t.pollution)}, {"noise_db", at(t.noise_db)},
                     {"flood_risk", at(t.flood_risk)}, {"soil_moisture", at(t.soil_moisture)},
                     {"green_cover", at(t.green_cover)}, {"built_density", at(t.built_density)}};
  }
  const world::Parcel* nearest = world.nearestParcel(x, y, {});
  if (nearest) {
    const double dx = nearest->centerX() - x, dy = nearest->centerY() - y;
    o["nearest_parcel"] = Json{{"key", nearest->key}, {"id", static_cast<std::int64_t>(nearest->id)},
                               {"name", nearest->name}, {"zone", nearest->zone},
                               {"distance_m", std::hypot(dx, dy)}, {"density", nearest->density},
                               {"floors", nearest->floors}, {"units", nearest->units},
                               {"occupied_units", nearest->occupied_units}, {"land_value", nearest->land_value},
                               {"rent", nearest->rent}, {"jobs_total", nearest->jobsTotal()}};
  }
  struct Near { double d; world::EntityId id; };
  std::vector<Near> near;
  for (const auto& [id, e] : world.entities) {
    const double d = std::hypot(e.x - x, e.y - y);
    if (d <= 400.0) near.push_back(Near{d, id});
  }
  std::sort(near.begin(), near.end(), [](const Near& a, const Near& b) {
    if (a.d != b.d) return a.d < b.d;
    return a.id < b.id;
  });
  Json ents = Json::array();
  for (std::size_t i = 0; i < near.size() && i < 25; ++i) {
    const auto* e = world.findEntity(near[i].id);
    if (!e) continue;
    ents.push_back(Json{{"id", static_cast<std::uint64_t>(e->id)}, {"kind", world::entityKindName(e->kind)},
                        {"name", e->name}, {"distance_m", near[i].d}, {"x", e->x}, {"y", e->y}});
  }
  o["nearby_entities"] = std::move(ents);
  Json fs = Json::array();
  for (const auto& f : services.facilities) {
    const double d = std::hypot(f.x - x, f.y - y);
    if (d <= 1000.0)
      fs.push_back(Json{{"id", f.id}, {"type", f.type}, {"name", f.name}, {"operational", f.operational},
                        {"distance_m", d}});
  }
  o["nearby_services"] = std::move(fs);
  return o;
}

Json Simulation::inspectEntityAt(world::EntityId id, SimTime atTime) const {
  Json o = inspectEntity(id);
  o["requested_time"] = atTime;
  if (const Json* s = metrics.atOrBefore(atTime)) {
    o["metrics_at_time"] = *s;
  } else {
    o["metrics_at_time"] = Json(nullptr);
  }
  return o;
}

Json Simulation::latestMetrics() const {
  const auto* l = metrics.latest();
  return l ? *l : Json(nullptr);
}

Json Simulation::historyJson() const {
  Json arr = Json::array();
  for (const auto& h : history) arr.push_back(h);
  return arr;
}

Json Simulation::logsJson() const {
  Json arr = Json::array();
  for (const auto& l : logs) arr.push_back(l);
  return arr;
}

plugins::MetricContext Simulation::metricContextBase() const {
  plugins::MetricContext ctx;
  ctx.sim_time = now_;
  const PopulationAggregate pop = computePopulationAggregate(*this);
  ctx.population = pop.population;
  ctx.households = pop.households;
  ctx.employed = pop.employed;
  ctx.unemployed = pop.unemployed;
  ctx.unemployment_rate = pop.unemployment_rate;
  ctx.gdp_annualized = economy.gdp_last_hour * 8760.0;
  ctx.avg_monthly_income = pop.avg_monthly_income;
  ctx.municipal_budget = economy.municipal_budget;
  ctx.congestion_ratio = mobility.congestion_ratio;
  ctx.transit_mode_share = mobility.transit_share;
  ctx.aqi = environment.state.aqi;
  ctx.temperature_c = environment.state.temperature_c;
  ctx.energy_demand_mw = environment.state.energy_demand_mw;
  ctx.emissions_today_tco2e = environment.state.emissions_today_tco2e;
  ctx.average_happiness = pop.avg_happiness;
  return ctx;
}

std::string Simulation::nextEventType() const {
  Event e;
  if (!kernel.peekNext(e)) return "";
  return e.type;
}

} // namespace civitas::core
