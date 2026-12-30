#include "world.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <queue>
#include <stdexcept>

namespace civitas::world {

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kInf = std::numeric_limits<double>::infinity();

Json floatArray(const std::vector<float>& v) {
  Json a = Json::array();
  for (float x : v) a.push_back(static_cast<double>(x));
  return a;
}
std::vector<float> toFloatArray(const Json& j) {
  std::vector<float> out;
  out.reserve(j.size());
  for (const auto& v : j.asArray()) out.push_back(static_cast<float>(v.asDouble()));
  return out;
}
Json stringArray(const std::vector<std::string>& v, const std::string& key = "") {
  Json a = Json::array();
  for (const auto& s : v) a.push_back(s);
  return a;
}
} // namespace

const char* entityKindName(EntityKind k) {
  switch (k) {
  case EntityKind::Household: return "household";
  case EntityKind::Resident: return "resident";
  case EntityKind::Business: return "business";
  case EntityKind::Institution: return "institution";
  case EntityKind::Vehicle: return "vehicle";
  case EntityKind::TransitVehicle: return "transit_vehicle";
  case EntityKind::FreightVehicle: return "freight_vehicle";
  case EntityKind::Agency: return "agency";
  case EntityKind::Facility: return "facility";
  }
  return "unknown";
}
EntityKind parseEntityKind(const std::string& s) {
  for (auto k : {EntityKind::Household, EntityKind::Resident, EntityKind::Business, EntityKind::Institution,
                 EntityKind::Vehicle, EntityKind::TransitVehicle, EntityKind::FreightVehicle, EntityKind::Agency,
                 EntityKind::Facility})
    if (s == entityKindName(k)) return k;
  throw std::invalid_argument("unknown entity kind '" + s + "'");
}
const char* travelModeName(TravelMode m) {
  switch (m) {
  case TravelMode::Car: return "car";
  case TravelMode::Transit: return "transit";
  case TravelMode::Walk: return "walk";
  case TravelMode::Freight: return "freight";
  }
  return "unknown";
}
TravelMode parseTravelMode(const std::string& s) {
  if (s == "car") return TravelMode::Car;
  if (s == "transit") return TravelMode::Transit;
  if (s == "walk") return TravelMode::Walk;
  if (s == "freight") return TravelMode::Freight;
  throw std::invalid_argument("unknown travel mode '" + s + "'");
}

Json routeToJson(const Route& r) {
  Json o = Json::object();
  o["found"] = r.found;
  o["mode"] = travelModeName(r.mode);
  o["total_time_min"] = r.total_time_min;
  o["distance_m"] = r.distance_m;
  o["walk_min"] = r.walk_min;
  o["wait_min"] = r.wait_min;
  o["transfers"] = r.transfers;
  o["failure_reason"] = r.failure_reason;
  Json steps = Json::array();
  for (const auto& s : r.steps) {
    Json sj = Json::object();
    sj["edge_id"] = s.edge_id;
    sj["from"] = s.from;
    sj["to"] = s.to;
    sj["mode"] = s.mode;
    sj["line_id"] = s.line_id;
    sj["distance_m"] = s.distance_m;
    sj["time_min"] = s.time_min;
    sj["wait_min"] = s.wait_min;
    sj["signal_min"] = s.signal_min;
    steps.push_back(std::move(sj));
  }
  o["steps"] = std::move(steps);
  return o;
}

Route routeFromJson(const Json& j) {
  Route r;
  r.found = j.at("found").asBool();
  r.mode = parseTravelMode(j.at("mode").asString());
  r.total_time_min = j.at("total_time_min").asDouble();
  r.distance_m = j.at("distance_m").asDouble();
  r.walk_min = j.at("walk_min").asDouble();
  r.wait_min = j.at("wait_min").asDouble();
  r.transfers = static_cast<int>(j.at("transfers").asInt());
  if (j.contains("failure_reason")) r.failure_reason = j.at("failure_reason").asString();
  for (const auto& sj : j.at("steps").asArray()) {
    RouteStep s;
    s.edge_id = sj.at("edge_id").asString();
    s.from = static_cast<int>(sj.at("from").asInt());
    s.to = static_cast<int>(sj.at("to").asInt());
    s.mode = sj.at("mode").asString();
    s.line_id = sj.at("line_id").asString();
    s.distance_m = sj.at("distance_m").asDouble();
    s.time_min = sj.at("time_min").asDouble();
    s.wait_min = sj.at("wait_min").asDouble();
    s.signal_min = sj.at("signal_min").asDouble();
    r.steps.push_back(std::move(s));
  }
  return r;
}

int Terrain::cellIndexAt(double x, double y) const {
  if (cols <= 0 || rows <= 0) return -1;
  int c = static_cast<int>(std::floor(x / cell_size_m));
  int r = static_cast<int>(std::floor(y / cell_size_m));
  c = std::clamp(c, 0, cols - 1);
  r = std::clamp(r, 0, rows - 1);
  return r * cols + c;
}

EntityId World::addEntity(EntityKind kind, std::string name, ParcelId parcel, double x, double y) {
  if (nextEntityId_ == std::numeric_limits<EntityId>::max()) throw std::runtime_error("entity id space exhausted");
  EntityId id = nextEntityId_++;
  EntityInfo info;
  info.id = id;
  info.kind = kind;
  info.name = std::move(name);
  info.parcel = parcel;
  info.x = x;
  info.y = y;
  info.active = true;
  entities.emplace(id, std::move(info));
  return id;
}
bool World::removeEntity(EntityId id) { return entities.erase(id) > 0; }
EntityInfo& World::entity(EntityId id) {
  auto it = entities.find(id);
  if (it == entities.end()) throw std::out_of_range("unknown entity id " + std::to_string(id));
  return it->second;
}
const EntityInfo& World::entity(EntityId id) const {
  auto it = entities.find(id);
  if (it == entities.end()) throw std::out_of_range("unknown entity id " + std::to_string(id));
  return it->second;
}
EntityInfo* World::findEntity(EntityId id) {
  auto it = entities.find(id);
  return it == entities.end() ? nullptr : &it->second;
}
const EntityInfo* World::findEntity(EntityId id) const {
  auto it = entities.find(id);
  return it == entities.end() ? nullptr : &it->second;
}
void World::moveEntity(EntityId id, double x, double y, ParcelId parcel, bool updateParcel) {
  auto& e = entity(id);
  e.x = x;
  e.y = y;
  if (updateParcel) e.parcel = parcel;
}

Parcel* World::findParcelByKey(const std::string& key) {
  for (auto& p : parcels)
    if (p.key == key) return &p;
  return nullptr;
}
const Parcel* World::findParcelByKey(const std::string& key) const {
  for (const auto& p : parcels)
    if (p.key == key) return &p;
  return nullptr;
}
Parcel* World::parcel(ParcelId id) {
  if (id == kNoParcel || id >= parcels.size()) return nullptr;
  return &parcels[id];
}
const Parcel* World::parcel(ParcelId id) const {
  if (id == kNoParcel || id >= parcels.size()) return nullptr;
  return &parcels[id];
}
Parcel* World::nearestParcel(double x, double y, const std::function<bool(const Parcel&)>& pred) {
  Parcel* best = nullptr;
  double bestD = kInf;
  for (auto& p : parcels) {
    if (pred && !pred(p)) continue;
    if (!pred && p.zone == "park") continue;
    double dx = p.centerX() - x, dy = p.centerY() - y;
    double d = dx * dx + dy * dy;
    if (d < bestD) {
      bestD = d;
      best = &p;
    }
  }
  return best;
}
const Parcel* World::nearestParcel(double x, double y, const std::function<bool(const Parcel&)>& pred) const {
  const Parcel* best = nullptr;
  double bestD = kInf;
  for (const auto& p : parcels) {
    if (pred && !pred(p)) continue;
    if (!pred && p.zone == "park") continue;
    double dx = p.centerX() - x, dy = p.centerY() - y;
    double d = dx * dx + dy * dy;
    if (d < bestD) {
      bestD = d;
      best = &p;
    }
  }
  return best;
}
bool World::hasZone(ParcelId id) const {
  const auto* p = parcel(id);
  return p && p->zone != "park";
}
void World::setZone(ParcelId id, const std::string& zone) {
  auto* p = parcel(id);
  if (!p) throw std::out_of_range("unknown parcel");
  p->zone = zone;
  if (zone == "park") {
    p->units = 0;
    p->jobs_retail = p->jobs_office = p->jobs_industrial = p->jobs_civic = 0;
    p->developed = false;
  }
}

int World::cellMinuteOfDay(SimTime t) const { return static_cast<int>(minuteOfDay(t)); }

int World::findNode(const std::string& key) const {
  for (const auto& n : nodes)
    if (n.key == key) return n.id;
  return -1;
}
int World::findEdge(const std::string& key) const {
  for (const auto& e : edges)
    if (e.key == key) return e.id;
  return -1;
}
int World::findTransitLine(const std::string& id) const {
  for (std::size_t i = 0; i < transit_lines.size(); ++i)
    if (transit_lines[i].id == id) return static_cast<int>(i);
  return -1;
}
int World::nearestNode(double x, double y) const {
  int best = -1;
  double bestD = kInf;
  for (const auto& n : nodes) {
    double dx = n.x - x, dy = n.y - y;
    double d = dx * dx + dy * dy;
    if (d < bestD) {
      bestD = d;
      best = n.id;
    }
  }
  return best;
}
bool World::lineActive(const TransitLine& line, SimTime departTime) const {
  if (line.disrupted_until > departTime) return false;
  SimTime tod = minuteOfDay(departTime);
  return tod >= line.service_start && tod <= line.service_end;
}
double World::edgeTraversalMinutes(const NetworkEdge& e, TravelMode mode, SimTime departTime) const {
  const double free = e.speed_kph > 0.01 ? e.length_m / (e.speed_kph * 1000.0 / 60.0) : 0.0;
  double ratio = e.capacity_vph > 0.01 ? e.flow_vph / e.capacity_vph : 0.0;
  ratio = std::max(0.0, ratio);
  double congestion = 1.0 + 0.15 * ratio * ratio * ratio * ratio;
  if (mode == TravelMode::Walk) return e.length_m / 83.0; // 5 km/h
  double t = free * congestion * edgeSpeedFactor(e, departTime);
  if (mode == TravelMode::Freight) t /= 0.85;
  if (e.to >= 0 && e.to < static_cast<int>(nodes.size()) && nodes[e.to].signalized) {
    const double phase = static_cast<double>((e.to + departTime) % 4);
    t += 0.45 + 0.12 * phase;
  }
  return std::max(t, 0.05);
}
double World::transitStopCoverage(double x, double y, double radius_m) const {
  for (const auto& line : transit_lines) {
    for (std::size_t i = 0; i < line.stop_x.size(); ++i) {
      double dx = line.stop_x[i] - x, dy = line.stop_y[i] - y;
      if (dx * dx + dy * dy <= radius_m * radius_m) return 1.0;
    }
  }
  return 0.0;
}

Route World::shortestPath(int from, int to, TravelMode mode, SimTime departTime) const {
  Route route;
  route.mode = mode;
  const int n = static_cast<int>(nodes.size());
  if (from < 0 || to < 0 || from >= n || to >= n) {
    route.failure_reason = "invalid origin or destination node";
    return route;
  }
  if (from == to) {
    route.found = true;
    return route;
  }
  const int L = mode == TravelMode::Transit ? static_cast<int>(transit_lines.size()) : 0;
  const int stride = L + 1;
  const int states = n * stride;
  auto sid = [stride](int node, int slot) { return node * stride + slot; };

  std::vector<std::vector<int>> out(static_cast<std::size_t>(n));
  for (const auto& e : edges) {
    if (e.from >= 0 && e.from < n) out[static_cast<std::size_t>(e.from)].push_back(e.id);
  }
  std::vector<std::vector<int>> lineStops; // per line: positions of nodes not needed
  auto isClosed = [&](const NetworkEdge& e) { return edgeClosedAt(e, departTime); };

  std::vector<double> dist(static_cast<std::size_t>(states), kInf);
  std::vector<int> parent(static_cast<std::size_t>(states), -1);
  std::vector<RouteStep> parentStep(static_cast<std::size_t>(states));
  std::vector<std::uint8_t> hasStep(static_cast<std::size_t>(states), 0);
  using QItem = std::pair<double, int>;
  std::priority_queue<QItem, std::vector<QItem>, std::greater<QItem>> pq;
  const int start = sid(from, 0);
  dist[start] = 0.0;
  pq.emplace(0.0, start);
  auto relax = [&](int fromState, int toState, double cost, const RouteStep& step, bool stepped) {
    const double nd = dist[fromState] + cost;
    if (nd + 1e-12 < dist[toState]) {
      dist[toState] = nd;
      parent[toState] = fromState;
      parentStep[toState] = step;
      hasStep[toState] = stepped ? 1 : 0;
      pq.emplace(nd, toState);
    }
  };

  while (!pq.empty()) {
    auto [d, s] = pq.top();
    pq.pop();
    if (d > dist[s] + 1e-12) continue;
    const int node = s / stride;
    const int slot = s % stride;
    if (node == to && slot == 0) break;

    if (slot == 0) {
      // Street transitions.
      for (int eid : out[static_cast<std::size_t>(node)]) {
        const auto& e = edges[static_cast<std::size_t>(eid)];
        if (isClosed(e)) continue;
        bool allowed = false;
        if (mode == TravelMode::Car || mode == TravelMode::Freight) allowed = e.allow_car && (mode != TravelMode::Freight || e.allow_freight);
        else allowed = e.allow_walk; // walk and transit access/egress walk
        if (!allowed) continue;
        if (mode == TravelMode::Freight && !e.allow_freight) continue;
        double t = edgeTraversalMinutes(e, mode == TravelMode::Transit ? TravelMode::Walk : mode, departTime);
        RouteStep st;
        st.edge_id = e.key;
        st.from = node;
        st.to = e.to;
        st.mode = mode == TravelMode::Transit ? "walk" : travelModeName(mode);
        st.distance_m = e.length_m;
        st.time_min = t;
        relax(s, sid(e.to, 0), t, st, true);
      }
      // Board a transit line at this node (with wait, zero ride).
      for (int l = 0; l < L; ++l) {
        const auto& line = transit_lines[static_cast<std::size_t>(l)];
        if (!lineActive(line, departTime)) continue;
        bool serves = false;
        for (int sn : line.stop_nodes) if (sn == node) { serves = true; break; }
        if (!serves) continue;
        double wait = line.headway_min * 0.5 + 0.5;
        RouteStep st;
        st.edge_id = "board." + line.id;
        st.from = node;
        st.to = node;
        st.mode = line.mode;
        st.line_id = line.id;
        st.time_min = wait;
        st.wait_min = wait;
        relax(s, sid(node, l + 1), wait, st, true);
      }
    } else {
      const int l = slot - 1;
      const auto& line = transit_lines[static_cast<std::size_t>(l)];
      // Alight.
      RouteStep alight;
      alight.from = node;
      alight.to = node;
      relax(s, sid(node, 0), 0.0, alight, false);
      if (!lineActive(line, departTime)) continue;
      // Ride to adjacent stop on this line (either direction).
      for (std::size_t i = 0; i < line.stop_nodes.size(); ++i) {
        if (line.stop_nodes[i] != node) continue;
        auto tryRide = [&](std::size_t j) {
          if (j >= line.stop_nodes.size()) return;
          int nextNode = line.stop_nodes[j];
          if (nextNode < 0 || nextNode >= n || nextNode == node) return;
          double dx = line.stop_x[j] - line.stop_x[i], dy = line.stop_y[j] - line.stop_y[i];
          double len = std::sqrt(dx * dx + dy * dy);
          double ride = line.speed_kph > 0.01 ? len / (line.speed_kph * 1000.0 / 60.0) : 0.0;
          double sig = (nextNode >= 0 && nodes[nextNode].signalized) ? 0.25 : 0.0;
          RouteStep st;
          st.edge_id = "transit." + line.id + "." + std::to_string(i) + "." + std::to_string(j);
          st.from = node;
          st.to = nextNode;
          st.mode = line.mode;
          st.line_id = line.id;
          st.distance_m = len;
          st.time_min = ride + sig;
          st.signal_min = sig;
          relax(s, sid(nextNode, slot), ride + sig, st, true);
        };
        tryRide(i + 1);
        if (i > 0) tryRide(i - 1);
      }
    }
  }

  const int target = sid(to, 0);
  if (!std::isfinite(dist[target])) {
    route.failure_reason = "no route found";
    return route;
  }
  route.found = true;
  route.total_time_min = dist[target];
  std::vector<RouteStep> rev;
  int cur = target;
  while (cur != start && cur >= 0) {
    if (hasStep[cur]) rev.push_back(parentStep[cur]);
    cur = parent[cur];
  }
  std::reverse(rev.begin(), rev.end());
  route.steps = std::move(rev);
  int boardings = 0;
  std::size_t i = 0;
  while (i < route.steps.size()) {
    const auto& s = route.steps[i];
    route.distance_m += s.distance_m;
    if (s.mode == "walk") route.walk_min += s.time_min;
    route.wait_min += s.wait_min;
    if (!s.line_id.empty() && s.from == s.to) ++boardings;
    ++i;
  }
  route.transfers = std::max(0, boardings - 1);
  return route;
}

Json World::toJson() const {
  Json o = Json::object();
  o["name"] = name;
  o["width_m"] = width_m;
  o["height_m"] = height_m;
  o["start_minute_of_day"] = start_minute_of_day;
  o["start_datetime"] = start_datetime;
  o["car_ownership_rate"] = car_ownership_rate;
  o["vacancy_rate"] = vacancy_rate;
  o["base_temperature_c"] = base_temperature_c;
  o["base_rainfall_mm_per_day"] = base_rainfall_mm_per_day;
  o["base_wind_mps"] = base_wind_mps;
  o["base_cloud_cover"] = base_cloud_cover;
  o["seasonal_offset_c"] = seasonal_offset_c;
  {
    Json t = Json::object();
    t["cols"] = terrain.cols;
    t["rows"] = terrain.rows;
    t["cell_size_m"] = terrain.cell_size_m;
    t["water_level_m"] = terrain.water_level_m;
    t["elevation_m"] = floatArray(terrain.elevation_m);
    Json w = Json::array();
    for (auto b : terrain.water) w.push_back(static_cast<int>(b));
    t["water"] = std::move(w);
    t["land_cover"] = stringArray(terrain.land_cover);
    t["temperature_c"] = floatArray(terrain.temperature_c);
    t["pollution"] = floatArray(terrain.pollution);
    t["noise_db"] = floatArray(terrain.noise_db);
    t["heat_index"] = floatArray(terrain.heat_index);
    t["flood_risk"] = floatArray(terrain.flood_risk);
    t["soil_moisture"] = floatArray(terrain.soil_moisture);
    t["green_cover"] = floatArray(terrain.green_cover);
    t["built_density"] = floatArray(terrain.built_density);
    o["terrain"] = std::move(t);
  }
  Json ps = Json::array();
  for (const auto& p : parcels) {
    Json pj = Json::object();
    pj["id"] = static_cast<std::int64_t>(p.id);
    pj["key"] = p.key;
    pj["name"] = p.name;
    pj["neighborhood"] = p.neighborhood;
    pj["x"] = p.x; pj["y"] = p.y; pj["w"] = p.width_m; pj["h"] = p.height_m;
    pj["zone"] = p.zone; pj["building_type"] = p.building_type;
    pj["density"] = p.density; pj["green_ratio"] = p.green_ratio;
    pj["units"] = p.units; pj["occupied_units"] = p.occupied_units;
    pj["jobs_retail"] = p.jobs_retail; pj["jobs_office"] = p.jobs_office;
    pj["jobs_industrial"] = p.jobs_industrial; pj["jobs_civic"] = p.jobs_civic;
    pj["floors"] = p.floors; pj["land_value"] = p.land_value; pj["rent"] = p.rent;
    pj["developed"] = p.developed; pj["access_node"] = p.access_node;
    ps.push_back(std::move(pj));
  }
  o["parcels"] = std::move(ps);
  Json bs = Json::array();
  for (const auto& b : buildings) {
    Json bj = Json::object();
    bj["id"] = b.id; bj["parcel"] = static_cast<std::int64_t>(b.parcel); bj["type"] = b.type;
    bj["floors"] = b.floors; bj["height_m"] = b.height_m; bj["footprint_m2"] = b.footprint_m2;
    bj["energy_rating"] = b.energy_rating; bj["year_built"] = b.year_built;
    bs.push_back(std::move(bj));
  }
  o["buildings"] = std::move(bs);
  Json ns = Json::array();
  for (const auto& n : nodes) {
    Json nj = Json::object();
    nj["id"] = n.id; nj["key"] = n.key; nj["x"] = n.x; nj["y"] = n.y; nj["signalized"] = n.signalized;
    ns.push_back(std::move(nj));
  }
  o["nodes"] = std::move(ns);
  Json es = Json::array();
  for (const auto& e : edges) {
    Json ej = Json::object();
    ej["id"] = e.id; ej["key"] = e.key; ej["from"] = e.from; ej["to"] = e.to; ej["kind"] = e.kind;
    ej["length_m"] = e.length_m; ej["speed_kph"] = e.speed_kph; ej["lanes"] = e.lanes;
    ej["capacity_vph"] = e.capacity_vph; ej["allow_car"] = e.allow_car; ej["allow_walk"] = e.allow_walk;
    ej["allow_freight"] = e.allow_freight; ej["flow_vph"] = e.flow_vph; ej["closed"] = e.closed;
    ej["closed_until"] = e.closed_until; ej["incident_factor"] = e.incident_factor; ej["incident_until"] = e.incident_until;
    es.push_back(std::move(ej));
  }
  o["edges"] = std::move(es);
  Json ls = Json::array();
  for (const auto& l : transit_lines) {
    Json lj = Json::object();
    lj["id"] = l.id; lj["name"] = l.name; lj["mode"] = l.mode;
    Json stops = Json::array();
    for (int nid : l.stop_nodes) stops.push_back(nid);
    lj["stop_nodes"] = std::move(stops);
    Json sx = Json::array(), sy = Json::array();
    for (double v : l.stop_x) sx.push_back(v);
    for (double v : l.stop_y) sy.push_back(v);
    lj["stop_x"] = std::move(sx); lj["stop_y"] = std::move(sy);
    lj["headway_min"] = l.headway_min; lj["speed_kph"] = l.speed_kph; lj["capacity"] = l.capacity;
    lj["vehicles"] = l.vehicles; lj["fare"] = l.fare; lj["service_start"] = l.service_start;
    lj["service_end"] = l.service_end; lj["subsidy_per_hour"] = l.subsidy_per_hour;
    lj["ridership_today"] = l.ridership_today; lj["total_boardings"] = l.total_boardings;
    lj["denied_boardings"] = l.denied_boardings; lj["disrupted_until"] = l.disrupted_until;
    ls.push_back(std::move(lj));
  }
  o["transit_lines"] = std::move(ls);
  Json fs = Json::array();
  for (const auto& f : service_defs) {
    Json fj = Json::object();
    fj["id"] = f.id; fj["type"] = f.type; fj["name"] = f.name; fj["x"] = f.x; fj["y"] = f.y;
    fj["capacity"] = f.capacity; fj["radius_m"] = f.radius_m; fj["operating_cost"] = f.operating_cost;
    fj["parcel_key"] = f.parcel_key;
    fs.push_back(std::move(fj));
  }
  o["service_defs"] = std::move(fs);
  Json pds = Json::array();
  for (const auto& d : policy_defs) {
    Json dj = Json::object();
    dj["name"] = d.name; dj["category"] = d.category; dj["description"] = d.description; dj["unit"] = d.unit;
    dj["value"] = d.value; dj["min_value"] = d.min_value; dj["max_value"] = d.max_value; dj["integer"] = d.integer;
    pds.push_back(std::move(dj));
  }
  o["policy_defs"] = std::move(pds);
  Json ents = Json::array();
  for (const auto& [id, e] : entities) {
    Json ej = Json::object();
    ej["id"] = static_cast<std::uint64_t>(e.id);
    ej["kind"] = entityKindName(e.kind);
    ej["name"] = e.name;
    ej["parcel"] = e.parcel == kNoParcel ? Json(nullptr) : Json(static_cast<std::int64_t>(e.parcel));
    ej["x"] = e.x; ej["y"] = e.y; ej["active"] = e.active;
    ents.push_back(std::move(ej));
  }
  o["entities"] = std::move(ents);
  o["next_entity_id"] = static_cast<std::uint64_t>(nextEntityId_);
  return o;
}

void World::fromJson(const Json& o) {
  name = o.at("name").asString();
  width_m = o.at("width_m").asDouble();
  height_m = o.at("height_m").asDouble();
  start_minute_of_day = o.at("start_minute_of_day").asInt();
  start_datetime = o.at("start_datetime").asString();
  car_ownership_rate = o.at("car_ownership_rate").asDouble();
  vacancy_rate = o.at("vacancy_rate").asDouble();
  base_temperature_c = o.at("base_temperature_c").asDouble();
  base_rainfall_mm_per_day = o.at("base_rainfall_mm_per_day").asDouble();
  base_wind_mps = o.at("base_wind_mps").asDouble();
  base_cloud_cover = o.at("base_cloud_cover").asDouble();
  seasonal_offset_c = o.at("seasonal_offset_c").asDouble();
  {
    const auto& t = o.at("terrain");
    terrain.cols = static_cast<int>(t.at("cols").asInt());
    terrain.rows = static_cast<int>(t.at("rows").asInt());
    terrain.cell_size_m = t.at("cell_size_m").asDouble();
    terrain.width_m = width_m;
    terrain.height_m = height_m;
    terrain.water_level_m = t.at("water_level_m").asDouble();
    terrain.elevation_m = toFloatArray(t.at("elevation_m"));
    terrain.water.clear();
    for (const auto& v : t.at("water").asArray()) terrain.water.push_back(static_cast<std::uint8_t>(v.asInt()));
    terrain.land_cover.clear();
    for (const auto& v : t.at("land_cover").asArray()) terrain.land_cover.push_back(v.asString());
    terrain.temperature_c = toFloatArray(t.at("temperature_c"));
    terrain.pollution = toFloatArray(t.at("pollution"));
    terrain.noise_db = toFloatArray(t.at("noise_db"));
    terrain.heat_index = toFloatArray(t.at("heat_index"));
    terrain.flood_risk = toFloatArray(t.at("flood_risk"));
    terrain.soil_moisture = toFloatArray(t.at("soil_moisture"));
    terrain.green_cover = toFloatArray(t.at("green_cover"));
    terrain.built_density = toFloatArray(t.at("built_density"));
  }
  parcels.clear();
  for (const auto& pj : o.at("parcels").asArray()) {
    Parcel p;
    p.id = static_cast<ParcelId>(pj.at("id").asInt());
    p.key = pj.at("key").asString();
    p.name = pj.at("name").asString();
    p.neighborhood = pj.at("neighborhood").asString();
    p.x = pj.at("x").asDouble(); p.y = pj.at("y").asDouble();
    p.width_m = pj.at("w").asDouble(); p.height_m = pj.at("h").asDouble();
    p.zone = pj.at("zone").asString(); p.building_type = pj.at("building_type").asString();
    p.density = pj.at("density").asDouble(); p.green_ratio = pj.at("green_ratio").asDouble();
    p.units = static_cast<int>(pj.at("units").asInt()); p.occupied_units = static_cast<int>(pj.at("occupied_units").asInt());
    p.jobs_retail = static_cast<int>(pj.at("jobs_retail").asInt());
    p.jobs_office = static_cast<int>(pj.at("jobs_office").asInt());
    p.jobs_industrial = static_cast<int>(pj.at("jobs_industrial").asInt());
    p.jobs_civic = static_cast<int>(pj.at("jobs_civic").asInt());
    p.floors = static_cast<int>(pj.at("floors").asInt());
    p.land_value = pj.at("land_value").asDouble(); p.rent = pj.at("rent").asDouble();
    p.developed = pj.at("developed").asBool(); p.access_node = pj.at("access_node").asString();
    parcels.push_back(std::move(p));
  }
  buildings.clear();
  for (const auto& bj : o.at("buildings").asArray()) {
    Building b;
    b.id = bj.at("id").asString(); b.parcel = static_cast<ParcelId>(bj.at("parcel").asInt());
    b.type = bj.at("type").asString(); b.floors = static_cast<int>(bj.at("floors").asInt());
    b.height_m = bj.at("height_m").asDouble(); b.footprint_m2 = bj.at("footprint_m2").asDouble();
    b.energy_rating = bj.at("energy_rating").asDouble(); b.year_built = static_cast<int>(bj.at("year_built").asInt());
    buildings.push_back(std::move(b));
  }
  nodes.clear();
  for (const auto& nj : o.at("nodes").asArray()) {
    NetworkNode n;
    n.id = static_cast<int>(nj.at("id").asInt()); n.key = nj.at("key").asString();
    n.x = nj.at("x").asDouble(); n.y = nj.at("y").asDouble(); n.signalized = nj.at("signalized").asBool();
    nodes.push_back(std::move(n));
  }
  edges.clear();
  for (const auto& ej : o.at("edges").asArray()) {
    NetworkEdge e;
    e.id = static_cast<int>(ej.at("id").asInt()); e.key = ej.at("key").asString();
    e.from = static_cast<int>(ej.at("from").asInt()); e.to = static_cast<int>(ej.at("to").asInt());
    e.kind = ej.at("kind").asString(); e.length_m = ej.at("length_m").asDouble();
    e.speed_kph = ej.at("speed_kph").asDouble(); e.lanes = static_cast<int>(ej.at("lanes").asInt());
    e.capacity_vph = ej.at("capacity_vph").asDouble(); e.allow_car = ej.at("allow_car").asBool();
    e.allow_walk = ej.at("allow_walk").asBool(); e.allow_freight = ej.at("allow_freight").asBool();
    e.flow_vph = ej.at("flow_vph").asDouble(); e.closed = ej.at("closed").asBool();
    e.closed_until = ej.at("closed_until").asInt(); e.incident_factor = ej.at("incident_factor").asDouble();
    e.incident_until = ej.at("incident_until").asInt();
    edges.push_back(std::move(e));
  }
  transit_lines.clear();
  for (const auto& lj : o.at("transit_lines").asArray()) {
    TransitLine l;
    l.id = lj.at("id").asString(); l.name = lj.at("name").asString(); l.mode = lj.at("mode").asString();
    for (const auto& v : lj.at("stop_nodes").asArray()) l.stop_nodes.push_back(static_cast<int>(v.asInt()));
    for (const auto& v : lj.at("stop_x").asArray()) l.stop_x.push_back(v.asDouble());
    for (const auto& v : lj.at("stop_y").asArray()) l.stop_y.push_back(v.asDouble());
    l.headway_min = lj.at("headway_min").asDouble(); l.speed_kph = lj.at("speed_kph").asDouble();
    l.capacity = lj.at("capacity").asDouble(); l.vehicles = static_cast<int>(lj.at("vehicles").asInt());
    l.fare = lj.at("fare").asDouble(); l.service_start = lj.at("service_start").asInt();
    l.service_end = lj.at("service_end").asInt(); l.subsidy_per_hour = lj.at("subsidy_per_hour").asDouble();
    l.ridership_today = lj.at("ridership_today").asDouble(); l.total_boardings = lj.at("total_boardings").asDouble();
    l.denied_boardings = static_cast<int>(lj.at("denied_boardings").asInt());
    l.disrupted_until = lj.at("disrupted_until").asInt();
    transit_lines.push_back(std::move(l));
  }
  service_defs.clear();
  for (const auto& fj : o.at("service_defs").asArray()) {
    ServiceFacilityDef f;
    f.id = fj.at("id").asString(); f.type = fj.at("type").asString(); f.name = fj.at("name").asString();
    f.x = fj.at("x").asDouble(); f.y = fj.at("y").asDouble(); f.capacity = static_cast<int>(fj.at("capacity").asInt());
    f.radius_m = fj.at("radius_m").asDouble(); f.operating_cost = fj.at("operating_cost").asDouble();
    f.parcel_key = fj.at("parcel_key").asString();
    service_defs.push_back(std::move(f));
  }
  policy_defs.clear();
  for (const auto& dj : o.at("policy_defs").asArray()) {
    PolicyDefinition d;
    d.name = dj.at("name").asString(); d.category = dj.at("category").asString(); d.description = dj.at("description").asString();
    d.unit = dj.at("unit").asString(); d.value = dj.at("value").asDouble(); d.min_value = dj.at("min_value").asDouble();
    d.max_value = dj.at("max_value").asDouble(); d.integer = dj.at("integer").asBool();
    policy_defs.push_back(std::move(d));
  }
  entities.clear();
  for (const auto& ej : o.at("entities").asArray()) {
    EntityInfo e;
    e.id = static_cast<EntityId>(ej.at("id").asInt());
    e.kind = parseEntityKind(ej.at("kind").asString());
    e.name = ej.at("name").asString();
    e.parcel = ej.at("parcel").isNull() ? kNoParcel : static_cast<ParcelId>(ej.at("parcel").asInt());
    e.x = ej.at("x").asDouble(); e.y = ej.at("y").asDouble(); e.active = ej.at("active").asBool();
    entities.emplace(e.id, std::move(e));
  }
  nextEntityId_ = static_cast<EntityId>(o.at("next_entity_id").asInt());
}

std::vector<std::string> World::validate() const {
  std::vector<std::string> errs;
  for (const auto& p : parcels) {
    if (p.x < 0 || p.y < 0 || p.x + p.width_m > width_m + 1e-6 || p.y + p.height_m > height_m + 1e-6)
      errs.push_back("parcel " + p.key + " lies outside city bounds");
    if (p.units < 0 || p.jobsTotal() < 0) errs.push_back("parcel " + p.key + " has negative capacity");
    if (p.occupied_units > p.units) errs.push_back("parcel " + p.key + " has occupied units above capacity");
  }
  for (const auto& e : edges) {
    if (e.from < 0 || e.to < 0 || e.from >= static_cast<int>(nodes.size()) || e.to >= static_cast<int>(nodes.size()))
      errs.push_back("edge " + e.key + " references a missing node");
    if (e.flow_vph < -1e-9) errs.push_back("edge " + e.key + " has negative flow");
    if (e.capacity_vph <= 0) errs.push_back("edge " + e.key + " has non-positive capacity");
  }
  for (const auto& l : transit_lines) {
    if (l.stop_nodes.size() != l.stop_x.size() || l.stop_nodes.size() != l.stop_y.size())
      errs.push_back("transit line " + l.id + " has inconsistent stop arrays");
    if (l.stop_nodes.size() < 2) errs.push_back("transit line " + l.id + " needs at least two stops");
    for (int n : l.stop_nodes)
      if (n < 0 || n >= static_cast<int>(nodes.size())) errs.push_back("transit line " + l.id + " references a missing node");
    if (l.headway_min <= 0 || l.capacity <= 0) errs.push_back("transit line " + l.id + " has invalid headway/capacity");
  }
  for (const auto& d : policy_defs) {
    if (d.min_value > d.max_value) errs.push_back("policy " + d.name + " has min above max");
    if (d.value < d.min_value - 1e-9 || d.value > d.max_value + 1e-9) errs.push_back("policy " + d.name + " value out of range");
  }
  for (const auto& [id, e] : entities) {
    if (id != e.id) errs.push_back("entity registry key/id mismatch");
    if (e.parcel != kNoParcel && !parcel(e.parcel)) errs.push_back("entity " + std::to_string(id) + " references missing parcel");
    if (!std::isfinite(e.x) || !std::isfinite(e.y)) errs.push_back("entity " + std::to_string(id) + " has non-finite coordinates");
  }
  return errs;
}

} // namespace civitas::world
