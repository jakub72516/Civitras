#include "mobility.hpp"
#include "../core/engine.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace civitas::mobility {

using core::Simulation;
using world::kNoParcel;
using world::kNoEntity;

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr std::int32_t kInvalid = std::numeric_limits<std::int32_t>::min();
constexpr int kModes = 4; // car, transit, walk, (freight unused for residents)

struct ModeCandidate {
  bool valid = false;
  Route route;
  double cost = 0.0;
  std::int32_t pref = 0;
  std::uint8_t flags = 0;
};

// Advances along a route by at most budget minutes. For steps with distance,
// progress_m is metres along the step; for zero-distance steps (transit
// boarding waits) progress_m is a fraction in [0,1].
bool advanceAlongRoute(const Route& route, int& idx, double& progress, double budgetMin) {
  double budget = budgetMin;
  while (idx < static_cast<int>(route.steps.size())) {
    const auto& s = route.steps[static_cast<std::size_t>(idx)];
    if (s.time_min <= 1e-12) {
      ++idx;
      progress = 0.0;
      continue;
    }
    if (s.distance_m <= 1e-9) {
      const double p = std::clamp(progress, 0.0, 1.0);
      const double remaining = s.time_min * (1.0 - p);
      if (remaining <= budget + 1e-12) {
        budget -= remaining;
        ++idx;
        progress = 0.0;
      } else {
        progress = p + budget / s.time_min;
        budget = 0.0;
        break;
      }
    } else {
      const double remainingDist = std::max(0.0, s.distance_m - progress);
      const double remainingTime = s.time_min * (remainingDist / s.distance_m);
      if (remainingTime <= budget + 1e-12) {
        budget -= remainingTime;
        ++idx;
        progress = 0.0;
      } else {
        progress += s.distance_m * (budget / s.time_min);
        budget = 0.0;
        break;
      }
    }
  }
  return idx >= static_cast<int>(route.steps.size());
}

void routePosition(const world::World& w, const Route& route, int idx, double progress, double fallbackX, double fallbackY,
                   double& x, double& y) {
  if (route.steps.empty()) {
    x = fallbackX; y = fallbackY;
    return;
  }
  const int i = std::clamp(idx, 0, static_cast<int>(route.steps.size()) - 1);
  const auto& s = route.steps[static_cast<std::size_t>(i)];
  if (s.from < 0 || s.to < 0 || s.from >= static_cast<int>(w.nodes.size()) || s.to >= static_cast<int>(w.nodes.size())) {
    x = fallbackX; y = fallbackY;
    return;
  }
  const auto& a = w.nodes[static_cast<std::size_t>(s.from)];
  const auto& b = w.nodes[static_cast<std::size_t>(s.to)];
  double f = 0.0;
  if (s.distance_m > 1e-9) f = std::clamp(progress / s.distance_m, 0.0, 1.0);
  x = a.x + (b.x - a.x) * f;
  y = a.y + (b.y - a.y) * f;
}

double evalLinePosition(const world::TransitLine& line, double distance, double& x, double& y) {
  if (line.stop_x.size() < 2 || line.stop_x.size() != line.stop_y.size()) {
    x = line.stop_x.empty() ? 0.0 : line.stop_x[0];
    y = line.stop_y.empty() ? 0.0 : line.stop_y[0];
    return 0.0;
  }
  double total = 0.0;
  for (std::size_t i = 1; i < line.stop_x.size(); ++i)
    total += std::hypot(line.stop_x[i] - line.stop_x[i - 1], line.stop_y[i] - line.stop_y[i - 1]);
  if (total <= 1e-9) { x = line.stop_x[0]; y = line.stop_y[0]; return 0.0; }
  const double cycle = 2.0 * total;
  double s = std::fmod(distance, cycle);
  if (s < 0) s += cycle;
  double forward = s <= total ? s : cycle - s;
  for (std::size_t i = 1; i < line.stop_x.size(); ++i) {
    const double seg = std::hypot(line.stop_x[i] - line.stop_x[i - 1], line.stop_y[i] - line.stop_y[i - 1]);
    if (forward <= seg || i + 1 == line.stop_x.size()) {
      const double f = seg > 1e-9 ? std::clamp(forward / seg, 0.0, 1.0) : 0.0;
      x = line.stop_x[i - 1] + (line.stop_x[i] - line.stop_x[i - 1]) * f;
      y = line.stop_y[i - 1] + (line.stop_y[i] - line.stop_y[i - 1]) * f;
      return total;
    }
    forward -= seg;
  }
  x = line.stop_x.back(); y = line.stop_y.back();
  return total;
}

bool routeHasClosedEdge(const Simulation& sim, const Route& route, int fromIdx, SimTime now) {
  for (int i = std::max(0, fromIdx); i < static_cast<int>(route.steps.size()); ++i) {
    const auto& s = route.steps[static_cast<std::size_t>(i)];
    if (s.line_id.size() && s.edge_id.rfind("transit.", 0) == 0) continue;
    const int eid = sim.world.findEdge(s.edge_id);
    if (eid >= 0 && sim.world.edgeClosedAt(sim.world.edges[static_cast<std::size_t>(eid)], now)) return true;
  }
  return false;
}

bool routeTransitDisrupted(const Simulation& sim, const Route& route, int fromIdx, SimTime now) {
  for (int i = std::max(0, fromIdx); i < static_cast<int>(route.steps.size()); ++i) {
    const auto& s = route.steps[static_cast<std::size_t>(i)];
    if (s.line_id.empty()) continue;
    const int li = sim.world.findTransitLine(s.line_id);
    if (li < 0) continue;
    const auto& line = sim.world.transit_lines[static_cast<std::size_t>(li)];
    if (line.disrupted_until > now) return true;
  }
  return false;
}

world::Parcel* nearestParcelBy(Simulation& sim, double x, double y, const std::function<bool(const world::Parcel&)>& pred) {
  return sim.world.nearestParcel(x, y, pred);
}

double householdCarRate(const Simulation& sim, const agents::Household& hh) {
  double rate = sim.world.car_ownership_rate;
  if (hh.income > 6000.0) rate += 0.12;
  else if (hh.income < 2200.0) rate -= 0.25;
  if (const auto* p = sim.world.parcel(hh.parcel)) {
    if (p->zone == "mixed") rate *= 0.85;
    if (p->zone == "residential" && p->density >= 1.5) rate *= 0.8;
  }
  return std::clamp(rate, 0.02, 0.95);
}
} // namespace

core::SubsystemInfo Mobility::describe() const {
  core::SubsystemInfo i;
  i.name = "mobility";
  i.description = "Multimodal trips, route search, household/freight/transit vehicles, edge congestion, closures and rerouting.";
  i.state_fields = {"vehicles", "active resident routes", "edge flows", "transit runtime state", "trip counters"};
  i.inputs = {"resident schedules and locations", "network edges and transit lines", "policies: fares, congestion charge", "closure/incident/transit events", "compute backend mode scoring"};
  i.outputs = {"edge flows to environment", "trip and congestion metrics", "travel-time and mode-share metrics"};
  i.dependencies = {"world", "agents", "policies", "compute", "economy"};
  i.cadence_minutes = 15;
  i.resource_limits = {{"edge_flow_non_negative", 1}, {"vehicle_owned_by_at_most_one_agent", 1}, {"transit_boardings_within_capacity", 1}};
  i.metrics = {"active_trips", "completed_trips", "mode_share_car", "mode_share_transit", "mode_share_walk", "avg_trip_time_min",
               "avg_commute_time_min", "congestion_ratio", "transit_coverage", "reroutes", "denied_boardings"};
  return i;
}

void Mobility::rebuildLineEntities() {
  // Rebuilding requires the world's transit lines; Simulator::restore performs
  // it after both World and Mobility have been deserialized.
}

void Mobility::resetDaily(Simulation& sim, std::int64_t day) {
  if (stats.last_reset_day == day) return;
  stats.last_reset_day = day;
  for (auto& line : sim.world.transit_lines) line.ridership_today = 0.0;
}

EntityId Mobility::addVehicle(Simulation& sim, const std::string& kind, EntityId household, EntityId ownerBusiness, int node,
                              const std::string& name) {
  const double x = node >= 0 && node < static_cast<int>(sim.world.nodes.size()) ? sim.world.nodes[static_cast<std::size_t>(node)].x : 0.0;
  const double y = node >= 0 && node < static_cast<int>(sim.world.nodes.size()) ? sim.world.nodes[static_cast<std::size_t>(node)].y : 0.0;
  const world::EntityKind ek = kind == "transit" ? world::EntityKind::TransitVehicle
                              : kind == "freight" ? world::EntityKind::FreightVehicle
                                                  : world::EntityKind::Vehicle;
  EntityId id = sim.world.addEntity(ek, name, world::kNoParcel, x, y);
  VehicleState v;
  v.id = id;
  v.kind = kind;
  v.household = household;
  v.business = ownerBusiness;
  v.home_node = node;
  v.x = x; v.y = y;
  vehicles.emplace(id, std::move(v));
  return id;
}

bool Mobility::removeVehicle(Simulation& sim, EntityId id) {
  auto it = vehicles.find(id);
  if (it == vehicles.end()) return false;
  VehicleState v = it->second;
  if (v.household != 0) {
    if (auto* hh = sim.population.household(v.household); hh && hh->vehicle_id == id) hh->vehicle_id = 0;
  }
  if (v.business != 0) {
    if (auto* b = sim.population.business(v.business); b && b->freight_vehicle == id) b->freight_vehicle = 0;
  }
  if (!v.line_id.empty()) {
    const int li = sim.world.findTransitLine(v.line_id);
    if (li >= 0) {
      auto& ents = sim.world.transit_lines[static_cast<std::size_t>(li)].vehicle_entities;
      ents.erase(std::remove(ents.begin(), ents.end(), std::to_string(id)), ents.end());
    }
  }
  vehicles.erase(it);
  sim.world.removeEntity(id);
  return true;
}

VehicleState* Mobility::vehicle(EntityId id) {
  auto it = vehicles.find(id);
  return it == vehicles.end() ? nullptr : &it->second;
}
const VehicleState* Mobility::vehicle(EntityId id) const {
  auto it = vehicles.find(id);
  return it == vehicles.end() ? nullptr : &it->second;
}

void Mobility::initialize(Simulation& sim) {
  vehicles.clear();
  stats = MobilityStats{};
  line_boardings_tick.clear();
  congestion_ratio = transit_coverage = avg_trip_time_min = avg_commute_time_min = active_trips = 0.0;
  walk_share = transit_share = car_share = accessibility_index = 0.0;
  for (auto& line : sim.world.transit_lines) {
    line.vehicle_entities.clear();
    line.ridership_today = 0.0; line.total_boardings = 0.0; line.denied_boardings = 0; line.disrupted_until = 0;
  }
  auto& rng = sim.rng.stream("mobility.vehicle_ownership");
  // Household cars.
  for (auto& [hid, hh] : sim.population.households) {
    const double rate = householdCarRate(sim, hh);
    hh.car_owned = rng.bernoulli(rate);
    if (!hh.car_owned) { hh.vehicle_id = 0; continue; }
    const auto* p = sim.world.parcel(hh.parcel);
    const int node = p ? sim.world.nearestNode(p->centerX(), p->centerY()) : 0;
    EntityId vid = addVehicle(sim, "car", hid, 0, node, "Car of Household " + std::to_string(hid));
    hh.vehicle_id = vid;
    if (p) sim.world.moveEntity(vid, p->centerX(), p->centerY(), hh.parcel, true);
  }
  // Freight vehicles: one per industrial business with at least three workers.
  for (auto& [bid, b] : sim.population.businesses) {
    if (b.sector != "industrial" || b.employees.size() < 3) { b.freight_vehicle = 0; continue; }
    const auto* p = sim.world.parcel(b.parcel);
    const int node = p ? sim.world.nearestNode(p->centerX(), p->centerY()) : 0;
    EntityId vid = addVehicle(sim, "freight", 0, bid, node, "Freight " + b.name);
    b.freight_vehicle = vid;
    if (p) sim.world.moveEntity(vid, p->centerX(), p->centerY(), b.parcel, true);
  }
  // Transit vehicles.
  for (auto& line : sim.world.transit_lines) {
    const int nVeh = std::max(1, line.vehicles);
    line.vehicles = nVeh;
    for (int j = 0; j < nVeh; ++j) {
      EntityId vid = addVehicle(sim, "transit", 0, 0, line.stop_nodes.empty() ? 0 : line.stop_nodes[0],
                                line.name + " Vehicle " + std::to_string(j + 1));
      auto& v = vehicles.at(vid);
      v.line_id = line.id;
      v.load = 0.0;
      v.transit_direction = 1;
      line.vehicle_entities.push_back(std::to_string(vid));
    }
  }
  stats.last_tick = sim.now_;
  stats.last_reset_day = sim.now_ / 1440;
  stats.last_freight_dispatch_day = -1;
  updateTransitVehicles(sim);

  // Transit stop coverage of parcels.
  std::size_t covered = 0;
  for (const auto& p : sim.world.parcels)
    if (sim.world.transitStopCoverage(p.centerX(), p.centerY(), 700.0) > 0.5) ++covered;
  transit_coverage = sim.world.parcels.empty() ? 0.0 : static_cast<double>(covered) / static_cast<double>(sim.world.parcels.size());
  accessibility_index = transit_coverage * 0.5;
  sim.log("info", "mobility", "Mobility initialized",
          Json{{"vehicles", static_cast<std::int64_t>(vehicles.size())},
               {"transit_lines", static_cast<std::int64_t>(sim.world.transit_lines.size())},
               {"transit_coverage", transit_coverage}});
}

void Mobility::updateTransitVehicles(Simulation& sim) {
  int totalTransit = 0;
  for (const auto& [rid, r] : sim.population.residents)
    if (r.in_transit && r.trip_mode == "transit") ++totalTransit;
  for (auto& [vid, v] : vehicles) {
    if (v.kind != "transit") continue;
    const int li = sim.world.findTransitLine(v.line_id);
    if (li < 0) continue;
    const auto& line = sim.world.transit_lines[static_cast<std::size_t>(li)];
    if (line.stop_x.size() < 2) continue;
    double total = 0.0;
    for (std::size_t i = 1; i < line.stop_x.size(); ++i)
      total += std::hypot(line.stop_x[i] - line.stop_x[i - 1], line.stop_y[i] - line.stop_y[i - 1]);
    const int nVeh = std::max(1, static_cast<int>(line.vehicle_entities.size()));
    int index = 0;
    for (std::size_t i = 0; i < line.vehicle_entities.size(); ++i)
      if (line.vehicle_entities[i] == std::to_string(vid)) index = static_cast<int>(i);
    const double speedMpm = line.speed_kph * 1000.0 / 60.0;
    const double offset = total > 0.0 ? total * static_cast<double>(index) / static_cast<double>(nVeh) : 0.0;
    double x = v.x, y = v.y;
    evalLinePosition(line, offset + static_cast<double>(sim.now_) * speedMpm * 0.45, x, y);
    if (line.disrupted_until > sim.now_) {
      // Parked at first stop during a disruption.
      x = line.stop_x[0]; y = line.stop_y[0];
    }
    v.x = x; v.y = y;
    v.load = line.vehicle_entities.size() > 0 ? static_cast<double>(totalTransit) / static_cast<double>(line.vehicle_entities.size()) : 0.0;
    if (auto* e = sim.world.findEntity(vid)) { e->x = x; e->y = y; }
  }
}

bool Mobility::planTrip(Simulation& sim, agents::Resident& r, const std::string& purpose, ParcelId destParcel, int destNode,
                        SimTime now) {
  const int fromNode = r.location_node;
  if (fromNode < 0 || destNode < 0) return false;
  const auto& origin = sim.world.nodes[static_cast<std::size_t>(fromNode)];
  const auto& dest = sim.world.nodes[static_cast<std::size_t>(destNode)];
  agents::Household* hh = sim.population.household(r.household);
  const int cadence = static_cast<int>(std::max<std::int64_t>(1, sim.settings_.cadence.count("mobility") ? sim.settings_.cadence.at("mobility") : 15));
  const double stepMin = static_cast<double>(cadence);
  const SimTime day = now / 1440;

  ModeCandidate cand[kModes];
  // 0: car
  if (hh && hh->vehicle_id != 0 && r.age >= 18) {
    auto* veh = vehicle(hh->vehicle_id);
    if (veh && !veh->active) {
      Route route = sim.world.shortestPath(fromNode, destNode, TravelMode::Car, now);
      if (route.found) {
        cand[0].valid = true;
        cand[0].route = std::move(route);
        const double fuelCost = cand[0].route.distance_m * 0.00018; // currency units (about 18 cents/km)
        cand[0].cost = fuelCost + sim.policies.get("congestion_charge", 0.0);
        cand[0].pref = static_cast<std::int32_t>((r.id * 7 + static_cast<std::uint64_t>(day) * 3) % 81) - 40;
        cand[0].flags = 2;
      }
    }
  }
  // 1: transit
  {
    Route route = sim.world.shortestPath(fromNode, destNode, TravelMode::Transit, now);
    if (route.found && route.walk_min + route.wait_min + route.distance_m > 0.0) {
      bool capacityOk = true;
      std::map<std::string, int> needed;
      for (const auto& s : route.steps) {
        if (!s.line_id.empty() && s.from == s.to) needed[s.line_id]++;
      }
      for (const auto& [lineId, count] : needed) {
        const int li = sim.world.findTransitLine(lineId);
        if (li < 0) { capacityOk = false; break; }
        const auto& line = sim.world.transit_lines[static_cast<std::size_t>(li)];
        const double allowed = line.capacity * std::max(1, line.vehicles) * std::max(1.0, stepMin / std::max(1.0, line.headway_min));
        if (static_cast<double>(line_boardings_tick[lineId] + count) > allowed + 1e-9) {
          capacityOk = false;
          ++stats.denied_boardings;
          sim.world.transit_lines[static_cast<std::size_t>(li)].denied_boardings++;
          break;
        }
      }
      if (capacityOk) {
        cand[1].valid = true;
        cand[1].route = std::move(route);
        cand[1].cost = std::max(0.0, sim.policies.get("transit_fare", 2.5));
        cand[1].pref = static_cast<std::int32_t>((r.id * 11 + static_cast<std::uint64_t>(day) * 5) % 101) - 30;
        cand[1].flags = 1;
      }
    }
  }
  // 2: walk (only feasible for short trips)
  {
    Route route = sim.world.shortestPath(fromNode, destNode, TravelMode::Walk, now);
    if (route.found && route.distance_m <= 3500.0) {
      cand[2].valid = true;
      cand[2].route = std::move(route);
      cand[2].cost = 0.0;
      cand[2].pref = static_cast<std::int32_t>((r.id * 13 + static_cast<std::uint64_t>(day)) % 81) - 30;
      cand[2].flags = 0;
    }
  }
  compute::AgentScoreBatch batch;
  batch.request_count = 1;
  batch.modes_per_request = kModes;
  batch.time_decimin.assign(kModes, kInvalid);
  batch.cost_cents.assign(kModes, kInvalid);
  batch.preference_bp.assign(kModes, 0);
  batch.flags.assign(kModes, 0);
  for (int m = 0; m < kModes; ++m) {
    if (!cand[m].valid) continue;
    batch.time_decimin[static_cast<std::size_t>(m)] = static_cast<std::int32_t>(std::llround(cand[m].route.total_time_min * 10.0));
    batch.cost_cents[static_cast<std::size_t>(m)] = static_cast<std::int32_t>(std::llround(cand[m].cost * 100.0));
    batch.preference_bp[static_cast<std::size_t>(m)] = cand[m].pref;
    batch.flags[static_cast<std::size_t>(m)] = cand[m].flags;
  }
  if (!sim.computeBackend) throw std::runtime_error("mobility trip planning requires a compute backend");
  compute::AgentScoreResult scored = sim.computeBackend->scoreAgents(batch);
  int mode = scored.choice.empty() ? -1 : scored.choice[0];
  if (mode < 0 || mode >= 3 || !cand[mode].valid) {
    if (cand[2].valid) mode = 2;
    else if (cand[1].valid) mode = 1;
    else if (cand[0].valid) mode = 0;
    else return false;
  }
  const Route& route = cand[mode].route;
  r.in_transit = true;
  r.trip_purpose = purpose;
  r.destination_parcel = destParcel;
  r.destination_node = destNode;
  r.active_route = route;
  r.route_index = 0;
  r.route_progress_m = 0.0;
  r.last_trip_minute = now;
  r.trip_eta_minute = now + static_cast<SimTime>(std::ceil(route.total_time_min));
  r.trips_today++;
  r.vehicle_id = 0;

  if (mode == 0) {
    const EntityId vid = hh->vehicle_id;
    auto* veh = vehicle(vid);
    veh->active = true;
    veh->returning = false;
    veh->route = route;
    veh->route_index = 0;
    veh->progress_m = 0.0;
    veh->driver = r.id;
    veh->dest_node = destNode;
    veh->dest_parcel = destParcel;
    veh->purpose = purpose;
    veh->depart_minute = now;
    veh->eta_minute = r.trip_eta_minute;
    veh->x = origin.x; veh->y = origin.y;
    if (auto* e = sim.world.findEntity(vid)) { e->x = origin.x; e->y = origin.y; }
    r.trip_mode = "car";
    r.vehicle_id = vid;
    ++stats.car_trips;
  } else if (mode == 1) {
    r.trip_mode = "transit";
    ++stats.transit_trips;
    for (const auto& s : route.steps) {
      if (!s.line_id.empty() && s.from == s.to) {
        line_boardings_tick[s.line_id]++;
        const int li = sim.world.findTransitLine(s.line_id);
        if (li >= 0) {
          auto& line = sim.world.transit_lines[static_cast<std::size_t>(li)];
          line.ridership_today += 1.0;
          line.total_boardings += 1.0;
        }
      }
    }
  } else {
    r.trip_mode = "walk";
    ++stats.walk_trips;
  }
  sim.recordDomainEvent("mobility.trip_started",
                        Json{{"resident", static_cast<std::uint64_t>(r.id)}, {"mode", r.trip_mode}, {"purpose", purpose},
                             {"from_node", fromNode}, {"to_node", destNode}, {"to_parcel", static_cast<std::int64_t>(destParcel)}},
                        "mobility");
  return true;
}

void Mobility::dispatchFreight(Simulation& sim, SimTime now) {
  const std::int64_t day = now / 1440;
  const SimTime tod = sim.world.minuteOfDay(now);
  if (tod < 9 * 60 || stats.last_freight_dispatch_day == day) return;
  stats.last_freight_dispatch_day = day;
  int dispatched = 0;
  for (auto& [bid, b] : sim.population.businesses) {
    if (b.sector != "industrial" || b.freight_vehicle == 0) continue;
    auto* veh = vehicle(b.freight_vehicle);
    if (!veh || veh->active) continue;
    const auto* originP = sim.world.parcel(b.parcel);
    if (!originP) continue;
    auto* destP = nearestParcelBy(sim, originP->centerX(), originP->centerY(), [&](const world::Parcel& p) {
      return (p.zone == "commercial" || p.zone == "mixed") && p.jobs_retail > 0;
    });
    if (!destP) destP = nearestParcelBy(sim, originP->centerX(), originP->centerY(), [](const world::Parcel& p) {
      return p.zone == "commercial" || p.zone == "mixed";
    });
    if (!destP) continue;
    const int fromNode = sim.world.nearestNode(originP->centerX(), originP->centerY());
    const int toNode = sim.world.nearestNode(destP->centerX(), destP->centerY());
    if (fromNode == toNode) continue;
    Route route = sim.world.shortestPath(fromNode, toNode, TravelMode::Freight, now);
    if (!route.found) continue;
    veh->active = true;
    veh->returning = false;
    veh->route = route;
    veh->route_index = 0;
    veh->progress_m = 0.0;
    veh->driver = 0;
    veh->home_node = fromNode;
    veh->dest_node = toNode;
    veh->dest_parcel = destP->id;
    veh->purpose = "freight";
    veh->depart_minute = now;
    veh->eta_minute = now + static_cast<SimTime>(std::ceil(route.total_time_min));
    veh->x = sim.world.nodes[static_cast<std::size_t>(fromNode)].x;
    veh->y = sim.world.nodes[static_cast<std::size_t>(fromNode)].y;
    veh->load = 1.0;
    ++stats.freight_trips;
    ++dispatched;
    sim.recordDomainEvent("mobility.freight_dispatched",
                          Json{{"vehicle", static_cast<std::uint64_t>(veh->id)}, {"business", static_cast<std::uint64_t>(bid)},
                               {"from_parcel", originP->key}, {"to_parcel", destP->key}},
                          "mobility");
  }
  if (dispatched > 0) sim.log("info", "mobility", "Dispatched freight vehicles", Json{{"count", dispatched}, {"day", day}});
}

void Mobility::advanceVehicle(Simulation& sim, VehicleState& v, double dtMin, SimTime now) {
  // Re-route if any remaining edge is closed.
  if (routeHasClosedEdge(sim, v.route, v.route_index, now) && v.route_index < static_cast<int>(v.route.steps.size())) {
    const int startNode = v.route.steps[static_cast<std::size_t>(v.route_index)].from;
    const TravelMode mode = v.kind == "freight" ? TravelMode::Freight : TravelMode::Car;
    Route fresh = sim.world.shortestPath(startNode, v.dest_node, mode, now);
    if (fresh.found) {
      v.route = fresh;
      v.route_index = 0;
      v.progress_m = 0.0;
      v.eta_minute = now + static_cast<SimTime>(std::ceil(fresh.total_time_min));
      ++stats.reroutes;
      sim.recordDomainEvent("mobility.rerouted",
                            Json{{"vehicle", static_cast<std::uint64_t>(v.id)}, {"kind", v.kind}, {"start_node", startNode},
                                 {"dest_node", v.dest_node}, {"reason", "closure"}},
                            "mobility");
    } else {
      sim.log("warn", "mobility", "No alternative route; vehicle waiting", Json{{"vehicle", static_cast<std::uint64_t>(v.id)}});
      return;
    }
  }
  const bool arrived = advanceAlongRoute(v.route, v.route_index, v.progress_m, dtMin);
  if (!arrived) {
    routePosition(sim.world, v.route, v.route_index, v.progress_m, v.x, v.y, v.x, v.y);
    if (auto* e = sim.world.findEntity(v.id)) { e->x = v.x; e->y = v.y; }
    v.active = true;
    return;
  }
  if (v.dest_node >= 0 && v.dest_node < static_cast<int>(sim.world.nodes.size())) {
    v.x = sim.world.nodes[static_cast<std::size_t>(v.dest_node)].x;
    v.y = sim.world.nodes[static_cast<std::size_t>(v.dest_node)].y;
  }
  if (auto* e = sim.world.findEntity(v.id)) { e->x = v.x; e->y = v.y; }
  if (v.kind == "freight") {
    if (!v.returning) {
      // Deliver, then plan the return leg to the business home node.
      const int customerNode = v.dest_node;
      Route back = sim.world.shortestPath(customerNode, v.home_node, TravelMode::Freight, now);
      if (back.found) {
        v.returning = true;
        v.route = back;
        v.route_index = 0;
        v.progress_m = 0.0;
        const int home = v.home_node;
        v.dest_node = home;
        v.dest_parcel = v.dest_parcel;
        v.eta_minute = now + static_cast<SimTime>(std::ceil(back.total_time_min));
        v.load = 0.0;
        v.active = true;
        if (auto* e = sim.world.findEntity(v.id)) {
          e->x = sim.world.nodes[static_cast<std::size_t>(customerNode)].x;
          e->y = sim.world.nodes[static_cast<std::size_t>(customerNode)].y;
        }
        return;
      }
    }
    stats.vehicle_km += v.route.distance_m;
    stats.completed_trips++;
    v.active = false;
    v.returning = false;
    v.load = 0.0;
    return;
  }
  // Car arrival: deliver the driver to the destination.
  agents::Resident* r = sim.population.resident(v.driver);
  if (r) {
    const Route finished = v.route;
    r->in_transit = false;
    r->activity = v.purpose;
    r->last_activity = v.purpose;
    r->activity_since = now;
    r->location_parcel = v.dest_parcel;
    r->destination_parcel = v.dest_parcel;
    r->location_node = v.dest_node;
    r->vehicle_id = 0;
    r->active_route = Route{};
    r->route_index = 0;
    r->route_progress_m = 0.0;
    ++stats.completed_trips;
    stats.trip_time_sum += finished.total_time_min;
    stats.trip_time_count++;
    if (v.purpose == "work") {
      stats.commute_time_sum += finished.total_time_min;
      stats.commute_count++;
    }
    stats.vehicle_km += finished.distance_m;
    stats.passenger_km += finished.distance_m;
    if (const auto* p = sim.world.parcel(v.dest_parcel)) sim.world.moveEntity(r->id, p->centerX(), p->centerY(), v.dest_parcel, true);
    else sim.world.moveEntity(r->id, v.x, v.y, v.dest_parcel, true);
  }
  v.active = false;
  v.progress_m = 0.0;
  v.route_index = 0;
  if (auto* e = sim.world.findEntity(v.id)) { e->x = v.x; e->y = v.y; }
}

int Mobility::applyClosure(Simulation& sim, int edgeId, SimTime until, bool permanent) {
  if (edgeId < 0 || edgeId >= static_cast<int>(sim.world.edges.size())) return 0;
  auto& e = sim.world.edges[static_cast<std::size_t>(edgeId)];
  e.closed = permanent;
  e.closed_until = permanent ? 0 : std::max(until, sim.now_ + 1);
  return 1;
}
int Mobility::applyReopen(Simulation& sim, int edgeId) {
  if (edgeId < 0 || edgeId >= static_cast<int>(sim.world.edges.size())) return 0;
  auto& e = sim.world.edges[static_cast<std::size_t>(edgeId)];
  e.closed = false;
  e.closed_until = 0;
  return 1;
}
int Mobility::applyIncident(Simulation& sim, int edgeId, double factor, SimTime until) {
  if (edgeId < 0 || edgeId >= static_cast<int>(sim.world.edges.size())) return 0;
  auto& e = sim.world.edges[static_cast<std::size_t>(edgeId)];
  e.incident_factor = std::clamp(factor, 0.1, 2.0);
  e.incident_until = std::max(until, sim.now_ + 1);
  return 1;
}
int Mobility::applyTransitDisruption(Simulation& sim, const std::string& lineId, SimTime until) {
  const int li = sim.world.findTransitLine(lineId);
  if (li < 0) return 0;
  sim.world.transit_lines[static_cast<std::size_t>(li)].disrupted_until = std::max(until, sim.now_ + 1);
  return 1;
}

void Mobility::tick(Simulation& sim) {
  const SimTime now = sim.now_;
  const std::int64_t day = now / 1440;
  const SimTime tod = sim.world.minuteOfDay(now);
  const int cadence = static_cast<int>(std::max<std::int64_t>(1, sim.settings_.cadence.count("mobility") ? sim.settings_.cadence.at("mobility") : 15));
  const SimTime prevTick = stats.last_tick;
  const double dtMin = prevTick < 0 || now <= prevTick ? static_cast<double>(cadence) : static_cast<double>(now - prevTick);
  stats.last_tick = now;
  resetDaily(sim, day);
  line_boardings_tick.clear();

  // Expire closures/incidents and reset flows.
  for (auto& e : sim.world.edges) {
    if (!e.closed && e.closed_until > 0 && e.closed_until <= now) e.closed_until = 0;
    if (e.incident_until > 0 && e.incident_until <= now) { e.incident_until = 0; e.incident_factor = 1.0; }
    e.flow_vph = 0.0;
  }
  // Flow estimation from active car and freight vehicles on their current and
  // next edge. This is a deterministic coarse-grained flow model (per tick).
  const double flowFactor = 60.0 / std::max(1.0, dtMin);
  for (const auto& [vid, v] : vehicles) {
    if (!v.active || (v.kind != "car" && v.kind != "freight")) continue;
    for (int k = v.route_index; k < static_cast<int>(v.route.steps.size()) && k < v.route_index + 2; ++k) {
      const auto& s = v.route.steps[static_cast<std::size_t>(k)];
      if (s.distance_m <= 1e-9) continue;
      const int eid = sim.world.findEdge(s.edge_id);
      if (eid >= 0) sim.world.edges[static_cast<std::size_t>(eid)].flow_vph += flowFactor;
    }
  }
  double sumFlow = 0.0, sumCap = 0.0;
  for (const auto& e : sim.world.edges) {
    if (!e.allow_car) continue;
    sumFlow += e.flow_vph;
    sumCap += e.capacity_vph;
  }
  congestion_ratio = sumCap > 0.0 ? sumFlow / sumCap : 0.0;

  // Resident activity planning and trip generation.
  std::vector<EntityId> residentIds;
  residentIds.reserve(sim.population.residents.size());
  for (const auto& [rid, r] : sim.population.residents) residentIds.push_back(rid);
  for (EntityId rid : residentIds) {
    auto* rp = sim.population.resident(rid);
    if (!rp) continue;
    auto& r = *rp;
    if (r.plan_day != day) {
      r.plan_day = day;
      r.plan_bits = 0;
      r.trips_today = 0;
      if (r.age >= 16) {
        if (((r.id * 7 + static_cast<std::uint64_t>(day) * 11) % 10) < 6) r.plan_bits |= 1;
        if (((r.id * 5 + static_cast<std::uint64_t>(day) * 13) % 10) < 4) r.plan_bits |= 2;
      }
    }
    if (r.in_transit || r.age < 18) continue;
    const bool worksToday = r.employed && ((r.id + static_cast<std::uint64_t>(day)) % 7 != 0);
    auto* homeP = sim.world.parcel(r.home_parcel);
    if (!homeP) continue;
    int shopW, shopE, leisureW, leisureE;
    if (r.employed && worksToday) {
      shopW = r.work_end;
      shopE = std::min(1439, r.work_end + 150);
      leisureW = shopW;
      leisureE = shopE;
    } else {
      shopW = 600; shopE = 1080; leisureW = 1020; leisureE = 1320;
    }
    const int t = static_cast<int>(tod);
    std::string desired = r.activity;
    if (r.activity == "home" || r.activity.empty()) {
      desired = "home";
      if (r.employed && worksToday && r.work_parcel != kNoParcel && t >= r.work_start && t < r.work_end) {
        desired = "work";
      } else if (r.student && t >= 540 && t < 870) {
        desired = "school";
      } else if (t >= shopW && t < shopE && (r.plan_bits & 1) == 0) {
        desired = "shop";
      } else if (t >= leisureW && t < leisureE && (r.plan_bits & 2) == 0) {
        desired = "leisure";
      }
    } else if (r.activity == "work") {
      if (!worksToday || t >= r.work_end) desired = "home";
    } else if (r.activity == "school") {
      if (t >= 870) desired = "home";
    } else if (r.activity == "shop") {
      if (now - r.activity_since >= 45 || t < shopW || t >= shopE + 60) desired = "home";
    } else if (r.activity == "leisure") {
      if (now - r.activity_since >= 60 || t < leisureW || t >= leisureE + 60) desired = "home";
    }
    if (desired == r.activity) continue;

    double ox = sim.world.entity(r.id).x, oy = sim.world.entity(r.id).y;
    world::Parcel* destP = nullptr;
    if (desired == "home") destP = homeP;
    else if (desired == "work") destP = sim.world.parcel(r.work_parcel);
    else if (desired == "school") {
      destP = nearestParcelBy(sim, homeP->centerX(), homeP->centerY(), [](const world::Parcel& p) { return p.zone == "civic" || p.jobs_civic > 0; });
    } else if (desired == "shop") {
      destP = nearestParcelBy(sim, homeP->centerX(), homeP->centerY(), [](const world::Parcel& p) {
        return (p.zone == "commercial" || p.zone == "mixed") && p.jobs_retail > 0;
      });
      if (!destP) destP = nearestParcelBy(sim, homeP->centerX(), homeP->centerY(), [](const world::Parcel& p) {
        return p.zone == "commercial" || p.zone == "mixed";
      });
    } else if (desired == "leisure") {
      destP = nearestParcelBy(sim, homeP->centerX(), homeP->centerY(), [](const world::Parcel& p) { return p.zone == "park"; });
      if (!destP) destP = nearestParcelBy(sim, homeP->centerX(), homeP->centerY(), [](const world::Parcel& p) { return p.zone == "civic"; });
      if (!destP) destP = nearestParcelBy(sim, homeP->centerX(), homeP->centerY(), [](const world::Parcel& p) { return p.zone == "commercial"; });
    }
    if (!destP) {
      if (desired != "home") continue;
      destP = homeP;
    }
    const int destNode = sim.world.nearestNode(destP->centerX(), destP->centerY());
    if (desired == "home") { (void)ox; (void)oy; }
    if (destNode == r.location_node) {
      // Already at destination access node: complete instantly as a local move.
      r.activity = desired;
      r.last_activity = desired;
      r.activity_since = now;
      r.location_parcel = destP->id;
      r.destination_parcel = destP->id;
      if (desired == "shop") r.plan_bits |= 1;
      if (desired == "leisure") r.plan_bits |= 2;
      sim.world.moveEntity(r.id, destP->centerX(), destP->centerY(), destP->id, true);
      continue;
    }
    if (planTrip(sim, r, desired, destP->id, destNode, now)) {
      if (desired == "shop") r.plan_bits |= 1;
      if (desired == "leisure") r.plan_bits |= 2;
    }
  }

  // Advance transit/walk resident trips.
  for (EntityId rid : residentIds) {
    auto* rp = sim.population.resident(rid);
    if (!rp || !rp->in_transit || (rp->trip_mode != "transit" && rp->trip_mode != "walk")) continue;
    auto& r = *rp;
    bool needReroute = false;
    if (r.trip_mode == "transit") needReroute = routeTransitDisrupted(sim, r.active_route, r.route_index, now);
    if (routeHasClosedEdge(sim, r.active_route, r.route_index, now)) needReroute = true;
    if (needReroute && r.route_index < static_cast<int>(r.active_route.steps.size())) {
      const int startNode = r.active_route.steps[static_cast<std::size_t>(r.route_index)].from;
      Route fresh;
      if (r.trip_mode == "transit") {
        fresh = sim.world.shortestPath(startNode, r.destination_node, TravelMode::Transit, now);
        if (!fresh.found) fresh = sim.world.shortestPath(startNode, r.destination_node, TravelMode::Walk, now);
      } else {
        fresh = sim.world.shortestPath(startNode, r.destination_node, TravelMode::Walk, now);
      }
      if (fresh.found) {
        r.active_route = std::move(fresh);
        r.route_index = 0;
        r.route_progress_m = 0.0;
        r.trip_eta_minute = now + static_cast<SimTime>(std::ceil(r.active_route.total_time_min));
        ++stats.reroutes;
        sim.recordDomainEvent("mobility.rerouted",
                              Json{{"resident", static_cast<std::uint64_t>(r.id)}, {"mode", r.trip_mode}, {"start_node", startNode},
                                   {"dest_node", r.destination_node}, {"reason", "disruption_or_closure"}},
                              "mobility");
      }
    }
    const bool arrived = advanceAlongRoute(r.active_route, r.route_index, r.route_progress_m, dtMin);
    if (!arrived) {
      double x = 0.0, y = 0.0;
      routePosition(sim.world, r.active_route, r.route_index, r.route_progress_m, sim.world.entity(r.id).x, sim.world.entity(r.id).y, x, y);
      sim.world.moveEntity(r.id, x, y, world::kNoParcel, false);
      continue;
    }
    // Arrival.
    const Route finished = r.active_route;
    r.in_transit = false;
    r.activity = r.trip_purpose;
    r.last_activity = r.trip_purpose;
    r.activity_since = now;
    r.location_parcel = r.destination_parcel;
    r.location_node = r.destination_node;
    r.active_route = Route{};
    r.route_index = 0;
    r.route_progress_m = 0.0;
    ++stats.completed_trips;
    stats.trip_time_sum += finished.total_time_min;
    stats.trip_time_count++;
    if (r.trip_purpose == "work") {
      stats.commute_time_sum += finished.total_time_min;
      stats.commute_count++;
    }
    stats.passenger_km += r.trip_mode == "transit" ? finished.distance_m : 0.0;
    stats.walk_km += r.trip_mode == "walk" ? finished.distance_m : 0.0;
    if (const auto* p = sim.world.parcel(r.destination_parcel)) {
      sim.world.moveEntity(r.id, p->centerX(), p->centerY(), r.destination_parcel, true);
    }
  }

  // Advance cars and freight vehicles.
  for (auto& [vid, v] : vehicles) {
    if (!v.active || (v.kind != "car" && v.kind != "freight")) continue;
    advanceVehicle(sim, v, dtMin, now);
  }

  dispatchFreight(sim, now);
  updateTransitVehicles(sim);

  // Aggregates.
  active_trips = 0.0;
  for (const auto& [rid, r] : sim.population.residents) if (r.in_transit) active_trips += 1.0;
  for (const auto& [vid, v] : vehicles) if (v.active && v.kind == "freight") active_trips += 1.0;
  const std::int64_t totalModeTrips = stats.car_trips + stats.transit_trips + stats.walk_trips;
  if (totalModeTrips > 0) {
    car_share = static_cast<double>(stats.car_trips) / static_cast<double>(totalModeTrips);
    transit_share = static_cast<double>(stats.transit_trips) / static_cast<double>(totalModeTrips);
    walk_share = static_cast<double>(stats.walk_trips) / static_cast<double>(totalModeTrips);
  }
  avg_trip_time_min = stats.trip_time_count > 0 ? stats.trip_time_sum / static_cast<double>(stats.trip_time_count) : 0.0;
  avg_commute_time_min = stats.commute_count > 0 ? stats.commute_time_sum / static_cast<double>(stats.commute_count) : 0.0;
  std::size_t covered = 0;
  for (const auto& p : sim.world.parcels)
    if (sim.world.transitStopCoverage(p.centerX(), p.centerY(), 700.0) > 0.5) ++covered;
  transit_coverage = sim.world.parcels.empty() ? 0.0 : static_cast<double>(covered) / static_cast<double>(sim.world.parcels.size());
  accessibility_index = std::clamp(0.5 * transit_coverage + 0.5 * (1.0 - std::clamp(avg_trip_time_min / 60.0, 0.0, 1.0)), 0.0, 1.0);
  (void)tod;
}

Json Mobility::toJson() const {
  Json o = Json::object();
  Json vs = Json::array();
  for (const auto& [id, v] : vehicles) {
    Json j = Json::object();
    j["id"] = static_cast<std::uint64_t>(v.id); j["kind"] = v.kind;
    j["household"] = static_cast<std::uint64_t>(v.household); j["business"] = static_cast<std::uint64_t>(v.business);
    j["driver"] = static_cast<std::uint64_t>(v.driver); j["line_id"] = v.line_id; j["home_node"] = v.home_node;
    j["active"] = v.active; j["returning"] = v.returning; j["route"] = world::routeToJson(v.route);
    j["route_index"] = v.route_index; j["progress_m"] = v.progress_m; j["dest_node"] = v.dest_node;
    j["dest_parcel"] = v.dest_parcel == kNoParcel ? Json(nullptr) : Json(static_cast<std::int64_t>(v.dest_parcel));
    j["purpose"] = v.purpose; j["depart_minute"] = v.depart_minute; j["eta_minute"] = v.eta_minute;
    j["load"] = v.load; j["x"] = v.x; j["y"] = v.y; j["transit_distance_m"] = v.transit_distance_m;
    j["transit_direction"] = v.transit_direction;
    vs.push_back(std::move(j));
  }
  o["vehicles"] = std::move(vs);
  o["stats"] = Json{{"car_trips", stats.car_trips}, {"transit_trips", stats.transit_trips}, {"walk_trips", stats.walk_trips},
                    {"freight_trips", stats.freight_trips}, {"completed_trips", stats.completed_trips}, {"reroutes", stats.reroutes},
                    {"denied_boardings", stats.denied_boardings}, {"cancelled_trips", stats.cancelled_trips},
                    {"trip_time_sum", stats.trip_time_sum}, {"trip_time_count", stats.trip_time_count},
                    {"commute_time_sum", stats.commute_time_sum}, {"commute_count", stats.commute_count},
                    {"vehicle_km", stats.vehicle_km}, {"passenger_km", stats.passenger_km}, {"walk_km", stats.walk_km},
                    {"last_freight_dispatch_day", stats.last_freight_dispatch_day}, {"last_reset_day", stats.last_reset_day},
                    {"last_tick", stats.last_tick}};
  Json lb = Json::object();
  for (const auto& [k, v] : line_boardings_tick) lb[k] = v;
  o["line_boardings_tick"] = std::move(lb);
  o["congestion_ratio"] = congestion_ratio; o["transit_coverage"] = transit_coverage;
  o["avg_trip_time_min"] = avg_trip_time_min; o["avg_commute_time_min"] = avg_commute_time_min;
  o["active_trips"] = active_trips; o["walk_share"] = walk_share; o["transit_share"] = transit_share;
  o["car_share"] = car_share; o["accessibility_index"] = accessibility_index;
  return o;
}

void Mobility::fromJson(const Json& o) {
  vehicles.clear();
  for (const auto& j : o.at("vehicles").asArray()) {
    VehicleState v;
    v.id = static_cast<EntityId>(j.at("id").asInt()); v.kind = j.at("kind").asString();
    v.household = static_cast<EntityId>(j.at("household").asInt()); v.business = static_cast<EntityId>(j.at("business").asInt());
    v.driver = static_cast<EntityId>(j.at("driver").asInt()); v.line_id = j.at("line_id").asString();
    v.home_node = static_cast<int>(j.at("home_node").asInt()); v.active = j.at("active").asBool(); v.returning = j.at("returning").asBool();
    v.route = world::routeFromJson(j.at("route")); v.route_index = static_cast<int>(j.at("route_index").asInt());
    v.progress_m = j.at("progress_m").asDouble(); v.dest_node = static_cast<int>(j.at("dest_node").asInt());
    v.dest_parcel = j.at("dest_parcel").isNull() ? kNoParcel : static_cast<ParcelId>(j.at("dest_parcel").asInt());
    v.purpose = j.at("purpose").asString(); v.depart_minute = j.at("depart_minute").asInt(); v.eta_minute = j.at("eta_minute").asInt();
    v.load = j.at("load").asDouble(); v.x = j.at("x").asDouble(); v.y = j.at("y").asDouble();
    v.transit_distance_m = j.at("transit_distance_m").asDouble(); v.transit_direction = static_cast<int>(j.at("transit_direction").asInt());
    vehicles.emplace(v.id, std::move(v));
  }
  const auto& s = o.at("stats");
  stats = MobilityStats{};
  stats.car_trips = s.at("car_trips").asInt(); stats.transit_trips = s.at("transit_trips").asInt();
  stats.walk_trips = s.at("walk_trips").asInt(); stats.freight_trips = s.at("freight_trips").asInt();
  stats.completed_trips = s.at("completed_trips").asInt(); stats.reroutes = s.at("reroutes").asInt();
  stats.denied_boardings = s.at("denied_boardings").asInt(); stats.cancelled_trips = s.at("cancelled_trips").asInt();
  stats.trip_time_sum = s.at("trip_time_sum").asDouble(); stats.trip_time_count = s.at("trip_time_count").asInt();
  stats.commute_time_sum = s.at("commute_time_sum").asDouble(); stats.commute_count = s.at("commute_count").asInt();
  stats.vehicle_km = s.at("vehicle_km").asDouble(); stats.passenger_km = s.at("passenger_km").asDouble();
  stats.walk_km = s.at("walk_km").asDouble(); stats.last_freight_dispatch_day = s.at("last_freight_dispatch_day").asInt();
  stats.last_reset_day = s.at("last_reset_day").asInt(); stats.last_tick = s.at("last_tick").asInt();
  line_boardings_tick.clear();
  for (const auto& [k, v] : o.at("line_boardings_tick").asObject()) line_boardings_tick[k] = v.asDouble();
  congestion_ratio = o.at("congestion_ratio").asDouble(); transit_coverage = o.at("transit_coverage").asDouble();
  avg_trip_time_min = o.at("avg_trip_time_min").asDouble(); avg_commute_time_min = o.at("avg_commute_time_min").asDouble();
  active_trips = o.at("active_trips").asDouble(); walk_share = o.at("walk_share").asDouble();
  transit_share = o.at("transit_share").asDouble(); car_share = o.at("car_share").asDouble();
  accessibility_index = o.at("accessibility_index").asDouble();
}

Json Mobility::inspect(bool include_vehicles) const {
  Json o = Json::object();
  o["stats"] = Json{{"car_trips", stats.car_trips}, {"transit_trips", stats.transit_trips}, {"walk_trips", stats.walk_trips},
                    {"freight_trips", stats.freight_trips}, {"completed_trips", stats.completed_trips}, {"reroutes", stats.reroutes},
                    {"denied_boardings", stats.denied_boardings}, {"active_trips", active_trips},
                    {"avg_trip_time_min", avg_trip_time_min}, {"avg_commute_time_min", avg_commute_time_min}};
  o["mode_share"] = Json{{"car", car_share}, {"transit", transit_share}, {"walk", walk_share}};
  o["congestion_ratio"] = congestion_ratio;
  o["transit_coverage"] = transit_coverage;
  o["accessibility_index"] = accessibility_index;
  if (include_vehicles) {
    Json vs = Json::array();
    for (const auto& [id, v] : vehicles) {
      if (!v.active && v.kind == "car") continue;
      vs.push_back(Json{{"id", static_cast<std::uint64_t>(v.id)}, {"kind", v.kind}, {"active", v.active}, {"x", v.x}, {"y", v.y},
                        {"line_id", v.line_id}, {"purpose", v.purpose}, {"route_steps", static_cast<std::int64_t>(v.route.steps.size())},
                        {"route_index", v.route_index}});
    }
    o["vehicles"] = std::move(vs);
  }
  return o;
}

} // namespace civitas::mobility
