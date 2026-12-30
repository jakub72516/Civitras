#include "city_schema.hpp"

#include "../../engine/services/services.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>

namespace civitas::formats {

namespace {
constexpr double kPi = 3.14159265358979323846;

std::string ptr(const std::string& base, const std::string& key) { return base + "/" + key; }

bool getNumber(const Json& obj, const std::string& key, const std::string& path, Diagnostics& d, double& out,
               bool required, double fallback) {
  if (!obj.contains(key)) {
    if (required) {
      d.error(ptr(path, key), "missing required number");
      return false;
    }
    out = fallback;
    return true;
  }
  const Json& v = obj.at(key);
  if (!v.isNumber()) {
    d.error(ptr(path, key), "expected a number");
    return false;
  }
  out = v.asDouble();
  if (!std::isfinite(out)) {
    d.error(ptr(path, key), "number must be finite");
    return false;
  }
  return true;
}

bool getInt(const Json& obj, const std::string& key, const std::string& path, Diagnostics& d, std::int64_t& out,
            bool required, std::int64_t fallback) {
  if (!obj.contains(key)) {
    if (required) {
      d.error(ptr(path, key), "missing required integer");
      return false;
    }
    out = fallback;
    return true;
  }
  const Json& v = obj.at(key);
  double dv = 0.0;
  if (v.isInt()) dv = static_cast<double>(v.asInt());
  else if (v.isDouble()) dv = v.asDouble();
  else {
    d.error(ptr(path, key), "expected an integer");
    return false;
  }
  if (!std::isfinite(dv) || std::floor(dv) != dv) {
    d.error(ptr(path, key), "expected an integer value");
    return false;
  }
  if (dv < static_cast<double>(std::numeric_limits<std::int64_t>::min()) ||
      dv > static_cast<double>(std::numeric_limits<std::int64_t>::max())) {
    d.error(ptr(path, key), "integer out of range");
    return false;
  }
  out = static_cast<std::int64_t>(dv);
  return true;
}

bool getBool(const Json& obj, const std::string& key, const std::string& path, Diagnostics& d, bool& out,
             bool fallback) {
  if (!obj.contains(key)) {
    out = fallback;
    return true;
  }
  if (!obj.at(key).isBool()) {
    d.error(ptr(path, key), "expected a boolean");
    return false;
  }
  out = obj.at(key).asBool();
  return true;
}

bool getString(const Json& obj, const std::string& key, const std::string& path, Diagnostics& d, std::string& out,
               bool required, const std::string& fallback) {
  if (!obj.contains(key)) {
    if (required) {
      d.error(ptr(path, key), "missing required string");
      return false;
    }
    out = fallback;
    return true;
  }
  if (!obj.at(key).isString()) {
    d.error(ptr(path, key), "expected a string");
    return false;
  }
  out = obj.at(key).asString();
  return true;
}

bool checkRange(Diagnostics& d, const std::string& path, double v, double lo, double hi, const std::string& what) {
  if (v < lo || v > hi) {
    d.error(path, what + " must be within [" + std::to_string(lo) + ", " + std::to_string(hi) + "] (got " +
                     std::to_string(v) + ")");
    return false;
  }
  return true;
}

int parseClockMinute(const std::string& dt, int* out) {
  // Accept YYYY-MM-DDTHH:MM optionally with :SS / Z.
  const auto t = dt.find('T');
  if (t == std::string::npos || t + 5 >= dt.size()) return 0;
  if (dt[t + 3] != ':') return 0;
  const int hh = std::atoi(dt.substr(t + 1, 2).c_str());
  const int mm = std::atoi(dt.substr(t + 4, 2).c_str());
  if (hh < 0 || hh > 23 || mm < 0 || mm > 59) return 0;
  if (out) *out = hh * 60 + mm;
  return 1;
}

bool knownZone(const std::string& z) {
  return z == "residential" || z == "commercial" || z == "industrial" || z == "mixed" || z == "civic" || z == "park";
}
bool knownCover(const std::string& c) {
  return c == "grass" || c == "forest" || c == "farmland" || c == "wetland" || c == "urban" || c == "barren" ||
         c == "water";
}
bool knownServiceType(const std::string& t) {
  for (const auto& k : services::Services::knownTypes())
    if (k == t) return true;
  return false;
}

void addPolicyDef(world::PolicyDefinition& d, const std::string& name, const std::string& category,
                  const std::string& description, const std::string& unit, double value, double lo, double hi,
                  bool integer = false) {
  d.name = name;
  d.category = category;
  d.description = description;
  d.unit = unit;
  d.value = value;
  d.min_value = lo;
  d.max_value = hi;
  d.integer = integer;
}

void rectFrom(const Json& p, const std::string& path, Diagnostics& d, double& x, double& y, double& w, double& h) {
  if (p.contains("rect")) {
    const Json& r = p.at("rect");
    if (!r.isArray() || r.size() != 4) {
      d.error(ptr(path, "rect"), "expected [x, y, width_m, height_m]");
      x = y = w = h = 0.0;
      return;
    }
    for (std::size_t i = 0; i < 4; ++i) {
      if (!r[i].isNumber()) {
        d.error(ptr(path, "rect") + "/" + std::to_string(i), "expected a number");
        x = y = w = h = 0.0;
        return;
      }
    }
    x = r[0].asDouble(); y = r[1].asDouble(); w = r[2].asDouble(); h = r[3].asDouble();
  } else {
    getNumber(p, "x", path, d, x, true, 0.0);
    getNumber(p, "y", path, d, y, true, 0.0);
    getNumber(p, "width_m", path, d, w, true, 0.0);
    getNumber(p, "height_m", path, d, h, true, 0.0);
  }
}

void validateEventData(const events::ScheduledEventDef& ev, const world::World& w, const std::string& path,
                       Diagnostics& d) {
  const Json& data = ev.data;
  if (!data.isObject()) {
    d.error(path + "/data", "event data must be an object");
    return;
  }
  auto needString = [&](const std::string& key) {
    if (!data.contains(key) || !data.at(key).isString() || data.at(key).asString().empty()) {
      d.error(ptr(path, "data") + "/" + key, "missing required string for '" + ev.type + "'");
      return std::string();
    }
    return data.at(key).asString();
  };
  auto needNumber = [&](const std::string& key, bool required, double fallback, double& out) -> bool {
    if (!data.contains(key)) {
      if (required) {
        d.error(ptr(path, "data") + "/" + key, "missing required number for '" + ev.type + "'");
        return false;
      }
      out = fallback;
      return true;
    }
    if (!data.at(key).isNumber()) {
      d.error(ptr(path, "data") + "/" + key, "expected a number");
      return false;
    }
    out = data.at(key).asDouble();
    return std::isfinite(out);
  };
  auto optionalDuration = [&]() {
    if (!data.contains("duration_minutes")) return;
    std::int64_t dur = 0;
    if (!getInt(data, "duration_minutes", ptr(path, "data"), d, dur, false, 60)) return;
    if (dur < 1) d.error(ptr(path, "data") + "/duration_minutes", "duration_minutes must be >= 1");
  };
  if (ev.type == "policy.change") {
    const std::string name = needString("name");
    double value = 0.0;
    if (!needNumber("value", true, 0.0, value)) return;
    if (name.empty()) return;
    const world::PolicyDefinition* def = nullptr;
    for (const auto& pd : w.policy_defs)
      if (pd.name == name) def = &pd;
    if (!def) d.error(ptr(path, "data") + "/name", "unknown policy '" + name + "'");
    else if (value < def->min_value - 1e-12 || value > def->max_value + 1e-12)
      d.error(ptr(path, "data") + "/value",
              "policy value " + std::to_string(value) + " outside [" + std::to_string(def->min_value) + ", " +
                  std::to_string(def->max_value) + "]");
  } else if (ev.type == "infrastructure.closure" || ev.type == "infrastructure.reopen" ||
             ev.type == "infrastructure.incident") {
    const std::string edge = needString("edge_id");
    if (!edge.empty() && w.findEdge(edge) < 0) d.error(ptr(path, "data") + "/edge_id", "unknown edge '" + edge + "'");
    if (ev.type == "infrastructure.incident") {
      double factor = 0.5;
      if (needNumber("factor", true, 0.5, factor) && (factor < 0.1 || factor > 2.0))
        d.error(ptr(path, "data") + "/factor", "incident factor must be within [0.1, 2.0]");
    }
    optionalDuration();
  } else if (ev.type == "transit.disruption") {
    const std::string line = needString("line_id");
    if (!line.empty() && w.findTransitLine(line) < 0)
      d.error(ptr(path, "data") + "/line_id", "unknown transit line '" + line + "'");
    optionalDuration();
  } else if (ev.type == "environment.weather_alert") {
    needString("message");
    std::int64_t level = 1;
    if (getInt(data, "level", ptr(path, "data"), d, level, false, 1) && (level < 0 || level > 3))
      d.error(ptr(path, "data") + "/level", "alert level must be within [0, 3]");
    optionalDuration();
  } else if (ev.type == "environment.flood" || ev.type == "environment.heatwave") {
    optionalDuration();
    if (ev.type == "environment.flood") {
      double sev = 0.6;
      if (needNumber("severity", false, 0.6, sev) && (sev < 0.05 || sev > 1.0))
        d.error(ptr(path, "data") + "/severity", "flood severity must be within [0.05, 1.0]");
    } else {
      double extra = 5.0;
      if (needNumber("extra_c", false, 5.0, extra) && (extra < 0.5 || extra > 15.0))
        d.error(ptr(path, "data") + "/extra_c", "heatwave extra_c must be within [0.5, 15]");
    }
  } else if (ev.type == "economy.shock") {
    double mult = 1.0;
    if (needNumber("demand_multiplier", true, 1.0, mult) && (mult < 0.25 || mult > 2.5))
      d.error(ptr(path, "data") + "/demand_multiplier", "demand_multiplier must be within [0.25, 2.5]");
    optionalDuration();
  } else if (ev.type == "landuse.rezone") {
    const std::string parcel = needString("parcel");
    const std::string zone = needString("zone");
    if (!parcel.empty() && !w.findParcelByKey(parcel)) d.error(ptr(path, "data") + "/parcel", "unknown parcel '" + parcel + "'");
    if (!zone.empty() && !knownZone(zone)) d.error(ptr(path, "data") + "/zone", "unknown zone '" + zone + "'");
  } else if (ev.type == "service.failure" || ev.type == "service.restore") {
    const std::string fid = needString("facility_id");
    bool found = false;
    for (const auto& f : w.service_defs)
      if (f.id == fid) found = true;
    if (!fid.empty() && !found) d.error(ptr(path, "data") + "/facility_id", "unknown facility '" + fid + "'");
    if (ev.type == "service.failure") optionalDuration();
  }
}

// ---------------------------------------------------------------------------
// Template builders

Json makeNode(const std::string& id, double x, double y, bool signalized) {
  return Json{{"id", id}, {"x", x}, {"y", y}, {"signalized", signalized}};
}

Json gridTownProject() {
  const int NX = 6, NY = 5;
  const double x0 = 200.0, y0 = 200.0, dx = 500.0, dy = 400.0;
  Json project = Json::object();
  project["schema"] = std::string(core::kProjectSchemaV1);
  project["name"] = "Gridtown";
  project["description"] = "A 20-block mid-sized city with a grid road network, bus and rail lines, mixed land uses and municipal services.";
  project["seed"] = 20260101;
  project["start_datetime"] = "2026-03-02T00:00";
  project["start_minute_of_day"] = 0;
  project["run"] = Json{{"duration_minutes", 2880}, {"metric_every_minutes", 30}, {"snapshot_every_minutes", 120},
                        {"backend", "cpu"}, {"cadence", Json{{"environment", 60}, {"services", 30}, {"economy", 60},
                                                              {"mobility", 15}, {"policies", 1440}, {"population", 1440}}}};
  const double width = x0 * 2 + dx * (NX - 1), height = y0 * 2 + dy * (NY - 1);
  project["world"] = Json{{"width_m", width}, {"height_m", height}, {"car_ownership_rate", 0.55},
                          {"vacancy_rate", 0.07},
                          {"climate", Json{{"base_temperature_c", 16.0}, {"base_rainfall_mm_per_day", 2.4},
                                           {"base_wind_mps", 3.2}, {"base_cloud_cover", 0.28},
                                           {"seasonal_offset_c", 0.0}}}};
  project["terrain"] = Json{{"cols", 29}, {"rows", 20}, {"cell_size_m", 100.0},
                            {"elevation", Json{{"base_m", 12.0}, {"slope_x", 0.0012}, {"slope_y", 0.0018},
                                               {"hill_amplitude", 2.5}, {"hill_wavelength_m", 1400.0},
                                               {"noise_amplitude", 0.6}, {"water_level_m", 6.0}}},
                            {"land_cover_default", "grass"},
                            {"water_rects", Json::array()},
                            {"land_cover_overrides", Json::array()}};
  project["terrain"]["water_rects"].push_back(Json::array({0.0, 0.0, 160.0, height}));
  project["terrain"]["land_cover_overrides"].push_back(
      Json{{"rect", Json::array({x0 + 4 * dx - 180, y0 + 3 * dy - 150, 420, 320})}, {"cover", "forest"}});
  project["terrain"]["land_cover_overrides"].push_back(
      Json{{"rect", Json::array({x0 + dx - 180, y0 + 2 * dy - 150, 380, 300})}, {"cover", "urban"}});

  Json nodes = Json::array();
  for (int r = 0; r < NY; ++r)
    for (int c = 0; c < NX; ++c) {
      const std::string id = "n" + std::to_string(r * NX + c);
      nodes.push_back(makeNode(id, x0 + c * dx, y0 + r * dy, ((r + c) % 3 == 0)));
    }
  Json edges = Json::array();
  auto nodeId = [&](int r, int c) { return "n" + std::to_string(r * NX + c); };
  for (int r = 0; r < NY; ++r) {
    for (int c = 0; c < NX; ++c) {
      if (c + 1 < NX) {
        for (int dir = 0; dir < 2; ++dir) {
          const std::string from = dir == 0 ? nodeId(r, c) : nodeId(r, c + 1);
          const std::string to = dir == 0 ? nodeId(r, c + 1) : nodeId(r, c);
          const bool arterial = (r == 2);
          edges.push_back(Json{{"id", "eh-" + std::to_string(r) + "-" + std::to_string(c) + "-" + std::to_string(dir)},
                               {"from", from}, {"to", to}, {"kind", "road"},
                               {"speed_kph", arterial ? 50.0 : 40.0}, {"lanes", arterial ? 4 : 2},
                               {"capacity_vph", arterial ? 2800.0 : 1400.0}});
        }
      }
      if (r + 1 < NY) {
        for (int dir = 0; dir < 2; ++dir) {
          const std::string from = dir == 0 ? nodeId(r, c) : nodeId(r + 1, c);
          const std::string to = dir == 0 ? nodeId(r + 1, c) : nodeId(r, c);
          const bool arterial = (c == 2);
          edges.push_back(Json{{"id", "ev-" + std::to_string(r) + "-" + std::to_string(c) + "-" + std::to_string(dir)},
                               {"from", from}, {"to", to}, {"kind", "road"},
                               {"speed_kph", arterial ? 50.0 : 40.0}, {"lanes", arterial ? 4 : 2},
                               {"capacity_vph", arterial ? 2800.0 : 1400.0}});
        }
      }
    }
  }
  // A pedestrian shortcut through the central park block.
  edges.push_back(Json{{"id", "ep-park-0"}, {"from", nodeId(3, 4)}, {"to", nodeId(4, 4)}, {"kind", "pedestrian"}});
  edges.push_back(Json{{"id", "ep-park-1"}, {"from", nodeId(4, 4)}, {"to", nodeId(3, 4)}, {"kind", "pedestrian"}});
  Json lines = Json::array();
  {
    Json stops = Json::array();
    for (int c = 0; c < NX; ++c) stops.push_back(nodeId(2, c));
    lines.push_back(Json{{"id", "bus-arterial"}, {"name", "Arterial Bus 1"}, {"mode", "bus"}, {"stops", stops},
                         {"headway_min", 8.0}, {"speed_kph", 24.0}, {"capacity", 70.0}, {"vehicles", 3},
                         {"fare", 2.5}, {"service_start", 300}, {"service_end", 1380}, {"subsidy_per_hour", 85.0}});
  }
  {
    Json stops = Json::array();
    for (int r = 0; r < NY; ++r) stops.push_back(nodeId(r, 2));
    lines.push_back(Json{{"id", "rail-cross"}, {"name", "Cross-town Rail"}, {"mode", "rail"}, {"stops", stops},
                         {"headway_min", 6.0}, {"speed_kph", 36.0}, {"capacity", 240.0}, {"vehicles", 2},
                         {"fare", 2.5}, {"service_start", 300}, {"service_end", 1380}, {"subsidy_per_hour", 160.0}});
  }
  project["network"] = Json{{"nodes", nodes}, {"edges", edges}, {"transit_lines", lines}};

  // 20 blocks with a deliberate mix of land uses.
  const std::string zones[4][5] = {
      {"industrial", "industrial", "residential", "residential", "park"},
      {"residential", "commercial", "commercial", "mixed", "residential"},
      {"residential", "residential", "civic", "commercial", "residential"},
      {"park", "residential", "residential", "residential", "park"},
  };
  Json parcels = Json::array();
  for (int r = 0; r < 4; ++r) {
    for (int c = 0; c < 5; ++c) {
      const std::string zone = zones[r][c];
      const double px = x0 + c * dx + 65.0, py = y0 + r * dy + 65.0, pw = dx - 130.0, ph = dy - 130.0;
      Json p = Json::object();
      p["id"] = "b" + std::to_string(r) + "-" + std::to_string(c);
      p["name"] = std::string(zone == "park" ? "Park" : zone == "industrial" ? "Works" : zone == "commercial" ? "Market" :
                              zone == "civic" ? "Civic" : zone == "mixed" ? "Midtown" : "Homes") +
                  " " + std::to_string(r + 1) + "-" + std::to_string(c + 1);
      p["neighborhood"] = r < 2 ? "Southside" : (r == 2 ? "Midtown" : "Northside");
      p["rect"] = Json::array({px, py, pw, ph});
      p["zone"] = zone;
      p["density"] = zone == "commercial" ? 2.4 : zone == "mixed" ? 2.2 : zone == "residential" ? (r == 3 ? 1.8 : 1.3)
                    : zone == "industrial" ? 1.2 : zone == "civic" ? 1.0 : 0.5;
      p["green_ratio"] = zone == "park" ? 0.85 : zone == "residential" ? 0.35 : 0.15;
      if (zone == "residential") {
        p["units"] = r == 3 ? 90 : 60;
        p["building_type"] = r == 3 ? "apartment" : "house";
        p["floors"] = r == 3 ? 4 : 2;
      } else if (zone == "mixed") {
        p["units"] = 120; p["floors"] = 5; p["building_type"] = "mixed_use";
        p["jobs"] = Json{{"retail", 110}, {"office", 160}, {"civic", 20}};
      } else if (zone == "commercial") {
        p["floors"] = 6; p["building_type"] = "commercial";
        p["jobs"] = Json{{"retail", c == 1 ? 220 : 140}, {"office", c == 1 ? 180 : 260}};
      } else if (zone == "industrial") {
        p["floors"] = 2; p["building_type"] = "industrial";
        p["jobs"] = Json{{"industrial", r == 0 && c == 0 ? 160 : 120}};
      } else if (zone == "civic") {
        p["floors"] = 3; p["building_type"] = "civic";
        p["jobs"] = Json{{"civic", 170}};
      } else {
        p["floors"] = 1; p["building_type"] = "park"; p["units"] = 0;
      }
      parcels.push_back(std::move(p));
    }
  }
  project["parcels"] = std::move(parcels);

  Json serviceArr = Json::array();
  auto addSvc = [&](const std::string& id, const std::string& type, const std::string& name, double x, double y,
                    int cap, double radius, double cost) {
    serviceArr.push_back(Json{{"id", id}, {"type", type}, {"name", name}, {"x", x}, {"y", y},
                              {"capacity", cap}, {"radius_m", radius}, {"operating_cost", cost}});
  };
  addSvc("svc-health-1", "health", "Southside Clinic", 1320, 720, 9000, 1500, 420);
  addSvc("svc-health-2", "health", "Northside General Hospital", 2420, 1480, 14000, 1900, 680);
  addSvc("svc-school-1", "education", "Southside Primary & Secondary", 2420, 720, 7000, 1700, 520);
  addSvc("svc-school-2", "education", "Northside Academy", 1220, 1500, 7000, 1700, 520);
  addSvc("svc-emergency-1", "emergency", "Central Fire & Rescue", 1620, 1020, 700, 2400, 560);
  addSvc("svc-waste-1", "waste", "Municipal Waste Depot", 720, 220, 60000, 3500, 410);
  addSvc("svc-water-1", "water", "Water Treatment Works", 180, 1880, 120000, 4200, 380);
  addSvc("svc-energy-1", "energy", "Grid Substation", 1200, 1820, 48000, 4200, 640);
  addSvc("svc-comms-1", "communications", "Fiber Exchange", 2200, 1020, 90000, 4200, 230);
  project["services"] = std::move(serviceArr);
  project["policies"] = Json{{"property_tax_rate", 0.012}, {"income_tax_rate", 0.18}, {"sales_tax_rate", 0.06},
                             {"business_tax_rate", 0.15}, {"service_funding", 1.0}, {"congestion_charge", 0.0},
                             {"transit_fare", 2.5}, {"transit_subsidy", 0.5}, {"rent_control_strength", 0.0},
                             {"growth_cap", 0.05}, {"green_infrastructure", 0.08}};
  project["scheduled_events"] = Json::array();
  project["plugins"] = Json::array();
  return project;
}

Json minimalProject() {
  Json project = Json::object();
  project["schema"] = std::string(core::kProjectSchemaV1);
  project["name"] = "Minimal Town";
  project["description"] = "A small two-parcel town useful for tests, tutorials and format examples.";
  project["seed"] = 7;
  project["run"] = Json{{"duration_minutes", 720}, {"metric_every_minutes", 30}, {"snapshot_every_minutes", 60}};
  project["world"] = Json{{"width_m", 1200}, {"height_m", 600}, {"car_ownership_rate", 0.5}, {"vacancy_rate", 0.05},
                          {"climate", Json{{"base_temperature_c", 15.0}, {"base_rainfall_mm_per_day", 2.0}}}};
  project["terrain"] = Json{{"cols", 12}, {"rows", 6}, {"cell_size_m", 100.0},
                            {"elevation", Json{{"base_m", 8.0}, {"noise_amplitude", 0.3}}}};
  project["network"] = Json{
      {"nodes", Json::array({makeNode("a", 150, 300, false), makeNode("b", 1050, 300, false),
                             makeNode("c", 600, 150, false)})},
      {"edges", Json::array({
                    Json{{"id", "ab-0"}, {"from", "a"}, {"to", "b"}, {"kind", "road"}, {"speed_kph", 40.0}},
                    Json{{"id", "ab-1"}, {"from", "b"}, {"to", "a"}, {"kind", "road"}, {"speed_kph", 40.0}},
                    Json{{"id", "bc-0"}, {"from", "b"}, {"to", "c"}, {"kind", "pedestrian"}},
                    Json{{"id", "bc-1"}, {"from", "c"}, {"to", "b"}, {"kind", "pedestrian"}}})},
      {"transit_lines", Json::array()}};
  project["parcels"] = Json::array({
      Json{{"id", "homes"}, {"name", "Homes"}, {"rect", Json::array({80.0, 80.0, 420.0, 440.0})},
           {"zone", "residential"}, {"density", 1.4}, {"units", 30}, {"floors", 2}, {"green_ratio", 0.4}},
      Json{{"id", "shops"}, {"name", "Shops"}, {"rect", Json::array({700.0, 80.0, 420.0, 440.0})},
           {"zone", "commercial"}, {"density", 1.5}, {"floors", 2},
           {"jobs", Json{{"retail", 45}, {"office", 35}}}},
      Json{{"id", "works"}, {"name", "Works"}, {"rect", Json::array({520.0, 380.0, 160.0, 140.0})},
           {"zone", "industrial"}, {"density", 1.0}, {"floors", 1}, {"jobs", Json{{"industrial", 40}}}},
      Json{{"id", "green"}, {"name", "Green"}, {"rect", Json::array({520.0, 80.0, 160.0, 180.0})},
           {"zone", "park"}, {"green_ratio", 0.9}}});
  project["services"] = Json::array({
      Json{{"id", "clinic"}, {"type", "health"}, {"name", "Clinic"}, {"x", 300.0}, {"y", 300.0},
           {"capacity", 4000}, {"radius_m", 900.0}, {"operating_cost", 180.0}},
      Json{{"id", "school"}, {"type", "education"}, {"name", "School"}, {"x", 900.0}, {"y", 300.0},
           {"capacity", 3000}, {"radius_m", 900.0}, {"operating_cost", 160.0}},
      Json{{"id", "depot"}, {"type", "waste"}, {"name", "Waste Depot"}, {"x", 600.0}, {"y", 500.0},
           {"capacity", 20000}, {"radius_m", 1400.0}, {"operating_cost", 120.0}}});
  project["policies"] = Json{{"service_funding", 1.0}};
  project["scheduled_events"] = Json::array({
      Json{{"at_minute", 300}, {"type", "policy.change"}, {"data", Json{{"name", "transit_fare"}, {"value", 2.5}}}}});
  project["plugins"] = Json::array();
  return project;
}

Json riversideProject() {
  Json p = minimalProject();
  p["name"] = "Riverside";
  p["description"] = "A riverfront town with a flood-prone low bank and a heatwave/flood scenario ready to explore.";
  p["seed"] = 20260401;
  p["run"] = Json{{"duration_minutes", 1440}, {"metric_every_minutes", 30}, {"snapshot_every_minutes", 120}};
  p["world"] = Json{{"width_m", 1600}, {"height_m", 1000}, {"car_ownership_rate", 0.48}, {"vacancy_rate", 0.06},
                    {"climate", Json{{"base_temperature_c", 19.0}, {"base_rainfall_mm_per_day", 4.5},
                                     {"base_wind_mps", 2.8}, {"base_cloud_cover", 0.35}}}};
  p["terrain"] = Json{{"cols", 32}, {"rows", 20}, {"cell_size_m", 50.0},
                      {"elevation", Json{{"base_m", 9.0}, {"slope_x", 0.004}, {"slope_y", 0.0015},
                                         {"hill_amplitude", 1.4}, {"hill_wavelength_m", 800.0},
                                         {"noise_amplitude", 0.5}, {"water_level_m", 6.5}}}};
  p["network"] = Json{
      {"nodes", Json::array({makeNode("nw", 200, 250, false), makeNode("ne", 1400, 250, true),
                             makeNode("sw", 200, 780, false), makeNode("se", 1400, 780, true),
                             makeNode("mid", 800, 500, true)})},
      {"edges", Json::array({
                    Json{{"id", "north-0"}, {"from", "nw"}, {"to", "ne"}, {"kind", "road"}, {"speed_kph", 45.0}, {"lanes", 3}, {"capacity_vph", 2000.0}},
                    Json{{"id", "north-1"}, {"from", "ne"}, {"to", "nw"}, {"kind", "road"}, {"speed_kph", 45.0}, {"lanes", 3}, {"capacity_vph", 2000.0}},
                    Json{{"id", "south-0"}, {"from", "sw"}, {"to", "se"}, {"kind", "road"}, {"speed_kph", 40.0}},
                    Json{{"id", "south-1"}, {"from", "se"}, {"to", "sw"}, {"kind", "road"}, {"speed_kph", 40.0}},
                    Json{{"id", "west-0"}, {"from", "nw"}, {"to", "sw"}, {"kind", "road"}, {"speed_kph", 40.0}},
                    Json{{"id", "west-1"}, {"from", "sw"}, {"to", "nw"}, {"kind", "road"}, {"speed_kph", 40.0}},
                    Json{{"id", "east-0"}, {"from", "ne"}, {"to", "se"}, {"kind", "road"}, {"speed_kph", 40.0}},
                    Json{{"id", "east-1"}, {"from", "se"}, {"to", "ne"}, {"kind", "road"}, {"speed_kph", 40.0}},
                    Json{{"id", "mid-n-0"}, {"from", "nw"}, {"to", "mid"}, {"kind", "road"}, {"speed_kph", 40.0}},
                    Json{{"id", "mid-n-1"}, {"from", "mid"}, {"to", "nw"}, {"kind", "road"}, {"speed_kph", 40.0}},
                    Json{{"id", "mid-e-0"}, {"from", "mid"}, {"to", "ne"}, {"kind", "road"}, {"speed_kph", 40.0}},
                    Json{{"id", "mid-e-1"}, {"from", "ne"}, {"to", "mid"}, {"kind", "road"}, {"speed_kph", 40.0}},
                    Json{{"id", "mid-s-0"}, {"from", "mid"}, {"to", "sw"}, {"kind", "road"}, {"speed_kph", 40.0}},
                    Json{{"id", "mid-s-1"}, {"from", "sw"}, {"to", "mid"}, {"kind", "road"}, {"speed_kph", 40.0}},
                    Json{{"id", "mid-se-0"}, {"from", "mid"}, {"to", "se"}, {"kind", "road"}, {"speed_kph", 40.0}},
                    Json{{"id", "mid-se-1"}, {"from", "se"}, {"to", "mid"}, {"kind", "road"}, {"speed_kph", 40.0}}})},
      {"transit_lines", Json::array({Json{{"id", "river-bus"}, {"name", "Riverfront Loop"}, {"mode", "bus"},
                                          {"stops", Json::array({"nw", "mid", "ne", "se", "sw"})},
                                          {"headway_min", 10.0}, {"speed_kph", 22.0}, {"capacity", 60.0},
                                          {"vehicles", 2}, {"fare", 2.0}, {"service_start", 300}, {"service_end", 1320},
                                          {"subsidy_per_hour", 70.0}}})}};
  p["parcels"] = Json::array({
      Json{{"id", "lowbank"}, {"name", "Lowbank Homes"}, {"rect", Json::array({120.0, 560.0, 420.0, 300.0})},
           {"zone", "residential"}, {"density", 1.8}, {"units", 70}, {"floors", 3}, {"green_ratio", 0.25}},
      Json{{"id", "terrace"}, {"name", "Terrace Homes"}, {"rect", Json::array({620.0, 220.0, 360.0, 180.0})},
           {"zone", "residential"}, {"density", 1.4}, {"units", 45}, {"floors", 2}, {"green_ratio", 0.35}},
      Json{{"id", "market"}, {"name", "Riverside Market"}, {"rect", Json::array({1040.0, 320.0, 280.0, 220.0})},
           {"zone", "mixed"}, {"density", 2.0}, {"floors", 4}, {"units", 50}, {"green_ratio", 0.12},
           {"jobs", Json{{"retail", 90}, {"office", 70}, {"civic", 15}}}},
      Json{{"id", "mill"}, {"name", "Old Mill Works"}, {"rect", Json::array({760.0, 680.0, 300.0, 180.0})},
           {"zone", "industrial"}, {"density", 1.0}, {"floors", 1}, {"green_ratio", 0.08},
           {"jobs", Json{{"industrial", 85}}}},
      Json{{"id", "riverpark"}, {"name", "River Park"}, {"rect", Json::array({300.0, 100.0, 300.0, 180.0})},
           {"zone", "park"}, {"green_ratio", 0.9}}});
  p["services"] = Json::array({
      Json{{"id", "clinic"}, {"type", "health"}, {"name", "Riverside Clinic"}, {"x", 600.0}, {"y", 400.0},
           {"capacity", 6500}, {"radius_m", 1200.0}, {"operating_cost", 260.0}},
      Json{{"id", "school"}, {"type", "education"}, {"name", "Riverside School"}, {"x", 1100.0}, {"y", 480.0},
           {"capacity", 4200}, {"radius_m", 1300.0}, {"operating_cost", 240.0}},
      Json{{"id", "rescue"}, {"type", "emergency"}, {"name", "Flood Rescue Station"}, {"x", 500.0}, {"y", 500.0},
           {"capacity", 400}, {"radius_m", 1800.0}, {"operating_cost", 300.0}},
      Json{{"id", "depot"}, {"type", "waste"}, {"name", "Waste Transfer"}, {"x", 1300.0}, {"y", 850.0},
           {"capacity", 30000}, {"radius_m", 2200.0}, {"operating_cost", 210.0}},
      Json{{"id", "pump"}, {"type", "water"}, {"name", "River Pumping Station"}, {"x", 250.0}, {"y", 900.0},
           {"capacity", 70000}, {"radius_m", 2200.0}, {"operating_cost", 200.0}}});
  p["scheduled_events"] = Json::array({
      Json{{"at_minute", 420}, {"type", "environment.weather_alert"},
           {"data", Json{{"message", "Heavy rain band approaching from the west"}, {"level", 1}, {"duration_minutes", 360}}}},
      Json{{"at_minute", 600}, {"type", "environment.flood"},
           {"data", Json{{"duration_minutes", 300}, {"severity", 0.65}}}},
      Json{{"at_minute", 900}, {"type", "environment.heatwave"},
           {"data", Json{{"duration_minutes", 240}, {"extra_c", 5.5}}}},
      Json{{"at_minute", 1080}, {"type", "economy.shock"},
           {"data", Json{{"demand_multiplier", 0.86}, {"duration_minutes", 180}, {"reason", "regional slowdown"}}}}});
  p["policies"] = Json{{"transit_fare", 2.0}, {"transit_subsidy", 0.65}, {"green_infrastructure", 0.18},
                       {"service_funding", 1.1}};
  return p;
}

} // namespace

const std::map<std::string, world::PolicyDefinition>& builtinPolicies() {
  static const std::map<std::string, world::PolicyDefinition> policies = [] {
    std::map<std::string, world::PolicyDefinition> m;
    world::PolicyDefinition d;
    addPolicyDef(d, "property_tax_rate", "tax", "Annual property tax rate applied to assessed land and building value.", "fraction", 0.012, 0.0, 0.05);
    m[d.name] = d;
    addPolicyDef(d, "income_tax_rate", "tax", "Flat household income tax rate.", "fraction", 0.18, 0.0, 0.60);
    m[d.name] = d;
    addPolicyDef(d, "sales_tax_rate", "tax", "Retail sales tax rate.", "fraction", 0.06, 0.0, 0.30);
    m[d.name] = d;
    addPolicyDef(d, "business_tax_rate", "tax", "Tax rate on business profits.", "fraction", 0.15, 0.0, 0.50);
    m[d.name] = d;
    addPolicyDef(d, "service_funding", "services", "Multiplier on municipal service capacity and operating cost.", "multiplier", 1.0, 0.3, 2.0);
    m[d.name] = d;
    addPolicyDef(d, "congestion_charge", "mobility", "Flat charge per car trip entering the network.", "currency/trip", 0.0, 0.0, 50.0);
    m[d.name] = d;
    addPolicyDef(d, "transit_fare", "mobility", "Transit fare per boarding.", "currency/trip", 2.5, 0.0, 10.0);
    m[d.name] = d;
    addPolicyDef(d, "transit_subsidy", "mobility", "Share of transit line operating subsidy paid by the city.", "fraction", 0.5, 0.0, 1.0);
    m[d.name] = d;
    addPolicyDef(d, "rent_control_strength", "housing", "Rent control strength dampening rent and land value growth.", "fraction", 0.0, 0.0, 1.0);
    m[d.name] = d;
    addPolicyDef(d, "growth_cap", "housing", "Maximum monthly land value growth rate.", "fraction", 0.05, 0.0, 0.20);
    m[d.name] = d;
    addPolicyDef(d, "green_infrastructure", "environment", "Share of green infrastructure investment reducing heat and pollution.", "fraction", 0.05, 0.0, 1.0);
    m[d.name] = d;
    return m;
  }();
  return policies;
}

bool migrateCityJson(Json& project, Diagnostics& diags) {
  if (!project.isObject()) {
    diags.error("", "project root must be a JSON object");
    return false;
  }
  if (!project.contains("schema") || !project.at("schema").isString()) {
    diags.error("/schema", "missing required string 'schema' (expected civitas.city/v1)");
    return false;
  }
  const std::string schema = project.at("schema").asString();
  if (schema == std::string(core::kProjectSchemaV1)) return true;
  if (schema == "civitas.city/v0") {
    // v0 differences: "size":[w,h], "blocks" (position:[x,y,w,h], kind->zone,
    // "jobs" same, "floors" optional "storeys"), "policy" instead of "policies".
    Json out = Json::object();
    out["schema"] = std::string(core::kProjectSchemaV1);
    out["name"] = project.contains("name") ? project.at("name") : Json(std::string("Migrated City"));
    if (project.contains("description")) out["description"] = project.at("description");
    if (project.contains("seed")) out["seed"] = project.at("seed");
    Json w = Json::object();
    if (project.contains("size")) {
      const Json& s = project.at("size");
      if (s.isArray() && s.size() == 2 && s[0].isNumber() && s[1].isNumber()) {
        w["width_m"] = s[0];
        w["height_m"] = s[1];
      } else {
        diags.error("/size", "legacy v0 'size' must be [width_m, height_m]");
      }
    }
    if (project.contains("world") && project.at("world").isObject()) {
      for (const auto& [k, v] : project.at("world").asObject()) w[k] = v;
    }
    out["world"] = w;
    if (project.contains("terrain")) out["terrain"] = project.at("terrain");
    if (project.contains("network")) out["network"] = project.at("network");
    if (project.contains("services")) out["services"] = project.at("services");
    if (project.contains("plugins")) out["plugins"] = project.at("plugins");
    if (project.contains("scheduled_events")) out["scheduled_events"] = project.at("scheduled_events");
    if (project.contains("run")) out["run"] = project.at("run");
    if (project.contains("policy")) out["policies"] = project.at("policy");
    else if (project.contains("policies")) out["policies"] = project.at("policies");
    if (project.contains("blocks") && project.at("blocks").isArray()) {
      Json parcels = Json::array();
      for (const auto& b : project.at("blocks").asArray()) {
        if (!b.isObject()) {
          parcels.push_back(b);
          continue;
        }
        Json p = b;
        if (p.contains("position") && !p.contains("rect")) {
          p["rect"] = p.at("position");
          p.asObject().erase("position");
        }
        if (p.contains("kind") && !p.contains("zone")) {
          p["zone"] = p.at("kind");
          p.asObject().erase("kind");
        }
        if (p.contains("storeys") && !p.contains("floors")) {
          p["floors"] = p.at("storeys");
          p.asObject().erase("storeys");
        }
        if (!p.contains("id") && p.contains("key")) p["id"] = p.at("key");
        parcels.push_back(std::move(p));
      }
      out["parcels"] = std::move(parcels);
    } else if (project.contains("parcels")) {
      out["parcels"] = project.at("parcels");
    }
    project = std::move(out);
    diags.info("/schema", "migrated city project from civitas.city/v0 to civitas.city/v1");
    return true;
  }
  diags.error("/schema", "unsupported project schema '" + schema + "' (supported: civitas.city/v1, migratable: civitas.city/v0)");
  return false;
}

bool compileCityJson(const Json& projectIn, CompiledCity& out, Diagnostics& diags) {
  out = CompiledCity{};
  if (!projectIn.isObject()) {
    diags.error("", "project root must be a JSON object");
    return false;
  }
  if (!projectIn.contains("schema") || !projectIn.at("schema").isString() ||
      projectIn.at("schema").asString() != std::string(core::kProjectSchemaV1)) {
    diags.error("/schema", "expected schema 'civitas.city/v1' (run migration first if the project is v0)");
    return false;
  }
  const Json& project = projectIn;
  getString(project, "name", "", diags, out.name, true, "");
  if (out.name.empty() && project.contains("name")) diags.error("/name", "name must not be empty");
  getString(project, "description", "", diags, out.description, false, "");
  getString(project, "start_datetime", "", diags, out.start_datetime, false, "");
  std::int64_t startMod = 0;
  if (!project.contains("start_minute_of_day") && !out.start_datetime.empty()) {
    int parsed = 0;
    if (parseClockMinute(out.start_datetime, &parsed)) startMod = parsed;
    else diags.warning("/start_datetime", "could not parse HH:MM from start_datetime; using minute 0");
    if (startMod < 0) startMod = 0;
  } else if (getInt(project, "start_minute_of_day", "", diags, startMod, false, 0)) {
    if (startMod < 0 || startMod > 1439) {
      diags.error("/start_minute_of_day", "start_minute_of_day must be within [0, 1439]");
      startMod = 0;
    }
  }
  out.start_minute_of_day = startMod;
  std::int64_t seed = 42;
  getInt(project, "seed", "", diags, seed, false, 42);
  if (seed < 0) diags.error("/seed", "seed must be a non-negative integer");
  out.seed = static_cast<std::uint64_t>(std::max<std::int64_t>(0, seed));

  if (project.contains("run")) {
    if (!project.at("run").isObject()) diags.error("/run", "expected an object");
    else {
      const Json& run = project.at("run");
      std::int64_t endMin = 1440;
      if (run.contains("duration_minutes") && !run.contains("end_minute")) {
        getInt(run, "duration_minutes", "/run", diags, endMin, false, 1440);
      } else {
        getInt(run, "end_minute", "/run", diags, endMin, false, 1440);
      }
      if (endMin < 1) diags.error("/run/duration_minutes", "run duration/end_minute must be >= 1");
      else if (endMin > 100LL * 365 * 24 * 60) diags.error("/run/duration_minutes", "run duration exceeds the 100-year horizon");
      out.default_end_minute = std::max<std::int64_t>(1, endMin);
      getInt(run, "metric_every_minutes", "/run", diags, out.metric_every_minutes, false, 30);
      if (out.metric_every_minutes < 1) diags.error("/run/metric_every_minutes", "must be >= 1");
      getInt(run, "snapshot_every_minutes", "/run", diags, out.snapshot_every_minutes, false, 60);
      if (out.snapshot_every_minutes < 0) diags.error("/run/snapshot_every_minutes", "must be >= 0");
      getString(run, "backend", "/run", diags, out.default_backend, false, "cpu");
      if (out.default_backend != "cpu" && out.default_backend != "cuda" && out.default_backend != "hybrid")
        diags.error("/run/backend", "backend must be cpu, cuda or hybrid");
      if (run.contains("cadence")) {
        if (!run.at("cadence").isObject()) diags.error("/run/cadence", "expected an object of subsystem -> minutes");
        else {
          static const std::set<std::string> subs = {"environment", "services", "economy", "mobility", "policies", "population"};
          for (const auto& [k, v] : run.at("cadence").asObject()) {
            if (!subs.count(k)) diags.error("/run/cadence/" + k, "unknown subsystem '" + k + "'");
            if (!v.isNumber() || v.asDouble() < 0 || std::floor(v.asDouble()) != v.asDouble())
              diags.error("/run/cadence/" + k, "cadence must be a non-negative integer number of minutes");
            else out.cadence[k] = static_cast<SimTime>(v.asInt());
          }
        }
      }
    }
  }
  if (project.contains("seed") && project.at("seed").isDouble()) diags.error("/seed", "seed must be an integer");

  // World dimensions and climate.
  world::World& w = out.world;
  w.name = out.name;
  w.start_minute_of_day = out.start_minute_of_day;
  w.start_datetime = out.start_datetime;
  double width = 2000.0, height = 1500.0;
  if (project.contains("world")) {
    if (!project.at("world").isObject()) diags.error("/world", "expected an object");
    else {
      const Json& wj = project.at("world");
      if (!getNumber(wj, "width_m", "/world", diags, width, true, 2000.0)) width = 2000.0;
      if (!getNumber(wj, "height_m", "/world", diags, height, true, 1500.0)) height = 1500.0;
      if (!checkRange(diags, "/world/width_m", width, 100.0, 200000.0, "width_m")) width = 2000.0;
      if (!checkRange(diags, "/world/height_m", height, 100.0, 200000.0, "height_m")) height = 1500.0;
      getNumber(wj, "car_ownership_rate", "/world", diags, w.car_ownership_rate, false, 0.55);
      getNumber(wj, "vacancy_rate", "/world", diags, w.vacancy_rate, false, 0.07);
      checkRange(diags, "/world/car_ownership_rate", w.car_ownership_rate, 0.0, 1.0, "car_ownership_rate");
      checkRange(diags, "/world/vacancy_rate", w.vacancy_rate, 0.0, 0.5, "vacancy_rate");
      if (wj.contains("climate")) {
        if (!wj.at("climate").isObject()) diags.error("/world/climate", "expected an object");
        else {
          const Json& cj = wj.at("climate");
          getNumber(cj, "base_temperature_c", "/world/climate", diags, w.base_temperature_c, false, 15.0);
          getNumber(cj, "base_rainfall_mm_per_day", "/world/climate", diags, w.base_rainfall_mm_per_day, false, 2.0);
          getNumber(cj, "base_wind_mps", "/world/climate", diags, w.base_wind_mps, false, 3.0);
          getNumber(cj, "base_cloud_cover", "/world/climate", diags, w.base_cloud_cover, false, 0.25);
          getNumber(cj, "seasonal_offset_c", "/world/climate", diags, w.seasonal_offset_c, false, 0.0);
          checkRange(diags, "/world/climate/base_temperature_c", w.base_temperature_c, -60.0, 60.0, "base_temperature_c");
          if (w.base_rainfall_mm_per_day < 0.0) diags.error("/world/climate/base_rainfall_mm_per_day", "must be >= 0");
          if (w.base_wind_mps < 0.0) diags.error("/world/climate/base_wind_mps", "must be >= 0");
          checkRange(diags, "/world/climate/base_cloud_cover", w.base_cloud_cover, 0.0, 1.0, "base_cloud_cover");
          checkRange(diags, "/world/climate/seasonal_offset_c", w.seasonal_offset_c, -30.0, 30.0, "seasonal_offset_c");
        }
      }
    }
  } else {
    diags.warning("/world", "no 'world' object; using default 2000m x 1500m extent");
  }
  w.width_m = width;
  w.height_m = height;

  // Terrain generation.
  auto& t = w.terrain;
  double cellSize = 200.0;
  std::int64_t cols = static_cast<std::int64_t>(std::ceil(width / cellSize));
  std::int64_t rows = static_cast<std::int64_t>(std::ceil(height / cellSize));
  double elevBase = 12.0, slopeX = 0.0, slopeY = 0.0, hillAmp = 0.0, hillWl = 1000.0, noiseAmp = 0.5, waterLevel = 0.0;
  std::string coverDefault = "grass";
  Json waterRects = Json::array();
  Json coverOverrides = Json::array();
  if (project.contains("terrain")) {
    if (!project.at("terrain").isObject()) diags.error("/terrain", "expected an object");
    else {
      const Json& tj = project.at("terrain");
      getNumber(tj, "cell_size_m", "/terrain", diags, cellSize, false, 200.0);
      if (cellSize < 1.0 || cellSize > 10000.0) {
        diags.error("/terrain/cell_size_m", "cell_size_m must be within [1, 10000]");
        cellSize = 200.0;
      }
      std::int64_t c = static_cast<std::int64_t>(std::ceil(width / cellSize));
      std::int64_t r = static_cast<std::int64_t>(std::ceil(height / cellSize));
      if (getInt(tj, "cols", "/terrain", diags, cols, false, c)) {
        if (cols < 1 || cols > 2000) diags.error("/terrain/cols", "cols must be within [1, 2000]");
      }
      if (getInt(tj, "rows", "/terrain", diags, rows, false, r)) {
        if (rows < 1 || rows > 2000) diags.error("/terrain/rows", "rows must be within [1, 2000]");
      }
      if (cols < 1) cols = 1;
      if (rows < 1) rows = 1;
      if (cols * rows > 1000000) diags.error("/terrain", "terrain cell count exceeds 1,000,000");
      if (tj.contains("elevation")) {
        if (!tj.at("elevation").isObject()) diags.error("/terrain/elevation", "expected an object");
        else {
          const Json& ej = tj.at("elevation");
          getNumber(ej, "base_m", "/terrain/elevation", diags, elevBase, false, 12.0);
          getNumber(ej, "slope_x", "/terrain/elevation", diags, slopeX, false, 0.0);
          getNumber(ej, "slope_y", "/terrain/elevation", diags, slopeY, false, 0.0);
          getNumber(ej, "hill_amplitude", "/terrain/elevation", diags, hillAmp, false, 0.0);
          getNumber(ej, "hill_wavelength_m", "/terrain/elevation", diags, hillWl, false, 1000.0);
          if (hillWl <= 0.0) diags.error("/terrain/elevation/hill_wavelength_m", "must be > 0");
          getNumber(ej, "noise_amplitude", "/terrain/elevation", diags, noiseAmp, false, 0.5);
          getNumber(ej, "water_level_m", "/terrain/elevation", diags, waterLevel, false, 0.0);
          checkRange(diags, "/terrain/elevation/noise_amplitude", noiseAmp, 0.0, 50.0, "noise_amplitude");
        }
      }
      getString(tj, "land_cover_default", "/terrain", diags, coverDefault, false, "grass");
      if (!knownCover(coverDefault) || coverDefault == "water")
        diags.error("/terrain/land_cover_default", "unknown land cover '" + coverDefault + "'");
      if (tj.contains("water_rects")) {
        if (!tj.at("water_rects").isArray()) diags.error("/terrain/water_rects", "expected an array of [x,y,w,h]");
        else waterRects = tj.at("water_rects");
      }
      if (tj.contains("land_cover_overrides")) {
        if (!tj.at("land_cover_overrides").isArray()) diags.error("/terrain/land_cover_overrides", "expected an array");
        else coverOverrides = tj.at("land_cover_overrides");
      }
    }
  }
  t.cols = static_cast<int>(cols);
  t.rows = static_cast<int>(rows);
  t.cell_size_m = cellSize;
  t.width_m = cols * cellSize;
  t.height_m = rows * cellSize;
  t.water_level_m = waterLevel;
  const std::size_t nCells = static_cast<std::size_t>(cols * rows);
  t.elevation_m.assign(nCells, 0.0f);
  t.water.assign(nCells, 0);
  t.land_cover.assign(nCells, coverDefault);
  for (int r = 0; r < t.rows; ++r) {
    for (int c = 0; c < t.cols; ++c) {
      const std::size_t i = static_cast<std::size_t>(r) * static_cast<std::size_t>(t.cols) + static_cast<std::size_t>(c);
      const double x = t.cellCenterX(c), y = t.cellCenterY(r);
      const double u = (c * 12.9898 + r * 78.233 + static_cast<double>(out.seed % 997) * 0.37);
      const double noise = std::sin(u) * 43758.5453;
      const double n = (noise - std::floor(noise)) * 2.0 - 1.0;
      double e = elevBase + slopeX * (x - width * 0.5) + slopeY * (y - height * 0.5) +
                 (hillWl > 0.0 ? hillAmp * std::sin(2.0 * kPi * x / hillWl) * std::cos(2.0 * kPi * y / hillWl) : 0.0) +
                 noiseAmp * n;
      t.elevation_m[i] = static_cast<float>(std::clamp(e, -100.0, 2000.0));
      if (static_cast<double>(t.elevation_m[i]) <= waterLevel) {
        t.water[i] = 1;
        t.land_cover[i] = "water";
      }
    }
  }
  auto markWaterRect = [&](const Json& rect, const std::string& path, bool water, const std::string& cover) {
    if (!rect.isArray() || rect.size() != 4) {
      if (water) diags.error(path, "expected [x, y, width_m, height_m]");
      return;
    }
    for (int i = 0; i < 4; ++i) {
      if (!rect[static_cast<std::size_t>(i)].isNumber()) {
        if (water) diags.error(path, "rect entries must be numbers");
        return;
      }
    }
    const double x0 = rect[0].asDouble(), y0 = rect[1].asDouble(), rw = rect[2].asDouble(), rh = rect[3].asDouble();
    if (rw <= 0.0 || rh <= 0.0) {
      if (water) diags.error(path, "rect width and height must be > 0");
      return;
    }
    for (int r = 0; r < t.rows; ++r) {
      for (int c = 0; c < t.cols; ++c) {
        const double x = t.cellCenterX(c), y = t.cellCenterY(r);
        if (x >= x0 && x <= x0 + rw && y >= y0 && y <= y0 + rh) {
          const std::size_t i = static_cast<std::size_t>(r * t.cols + c);
          if (water) {
            t.water[i] = 1;
            t.land_cover[i] = "water";
          } else if (!t.water[i]) {
            t.land_cover[i] = cover;
          }
        }
      }
    }
  };
  if (waterRects.isArray()) {
    for (std::size_t i = 0; i < waterRects.size(); ++i)
      markWaterRect(waterRects[i], "/terrain/water_rects/" + std::to_string(i), true, "water");
  }
  if (coverOverrides.isArray()) {
    for (std::size_t i = 0; i < coverOverrides.size(); ++i) {
      const Json& o = coverOverrides[i];
      const std::string path = "/terrain/land_cover_overrides/" + std::to_string(i);
      if (!o.isObject()) {
        diags.error(path, "expected an object with rect and cover");
        continue;
      }
      const std::string cover = o.getString("cover", "");
      if (!knownCover(cover) || cover == "water") {
        diags.error(path + "/cover", "unknown land cover '" + cover + "'");
        continue;
      }
      if (!o.contains("rect")) {
        diags.error(path + "/rect", "missing required rect");
        continue;
      }
      markWaterRect(o.at("rect"), path + "/rect", false, cover);
    }
  }

  // Network.
  std::map<std::string, double> nodeX, nodeY;
  if (project.contains("network")) {
    if (!project.at("network").isObject()) diags.error("/network", "expected an object");
    else {
      const Json& net = project.at("network");
      if (net.contains("nodes")) {
        if (!net.at("nodes").isArray()) diags.error("/network/nodes", "expected an array");
        else if (net.at("nodes").size() > 100000) diags.error("/network/nodes", "too many nodes (max 100000)");
        else {
          std::set<std::string> keys;
          for (std::size_t i = 0; i < net.at("nodes").size(); ++i) {
            const Json& nj = net.at("nodes")[i];
            const std::string path = "/network/nodes/" + std::to_string(i);
            if (!nj.isObject()) {
              diags.error(path, "expected an object");
              continue;
            }
            std::string id;
            double x = 0, y = 0;
            bool sig = false;
            getString(nj, "id", path, diags, id, true, "");
            getNumber(nj, "x", path, diags, x, true, 0.0);
            getNumber(nj, "y", path, diags, y, true, 0.0);
            getBool(nj, "signalized", path, diags, sig, false);
            if (id.empty()) continue;
            if (!keys.insert(id).second) {
              diags.error(path + "/id", "duplicate node id '" + id + "'");
              continue;
            }
            world::NetworkNode n;
            n.id = static_cast<int>(w.nodes.size());
            n.key = id; n.x = x; n.y = y; n.signalized = sig;
            w.nodes.push_back(n);
            nodeX[id] = x; nodeY[id] = y;
          }
        }
      }
      if (net.contains("edges")) {
        if (!net.at("edges").isArray()) diags.error("/network/edges", "expected an array");
        else if (net.at("edges").size() > 500000) diags.error("/network/edges", "too many edges (max 500000)");
        else {
          std::set<std::string> keys;
          for (std::size_t i = 0; i < net.at("edges").size(); ++i) {
            const Json& ej = net.at("edges")[i];
            const std::string path = "/network/edges/" + std::to_string(i);
            if (!ej.isObject()) {
              diags.error(path, "expected an object");
              continue;
            }
            std::string id, from, to, kind = "road";
            getString(ej, "id", path, diags, id, true, "");
            getString(ej, "from", path, diags, from, true, "");
            getString(ej, "to", path, diags, to, true, "");
            getString(ej, "kind", path, diags, kind, false, "road");
            if (kind != "road" && kind != "pedestrian" && kind != "rail") {
              diags.error(path + "/kind", "kind must be road, pedestrian or rail");
              continue;
            }
            if (id.empty() || from.empty() || to.empty()) continue;
            if (!keys.insert(id).second) {
              diags.error(path + "/id", "duplicate edge id '" + id + "'");
              continue;
            }
            auto fi = nodeX.find(from), ti = nodeX.find(to);
            if (fi == nodeX.end()) {
              diags.error(path + "/from", "unknown node '" + from + "'");
              continue;
            }
            if (ti == nodeX.end()) {
              diags.error(path + "/to", "unknown node '" + to + "'");
              continue;
            }
            if (from == to) {
              diags.error(path, "edge from and to nodes must differ");
              continue;
            }
            world::NetworkEdge e;
            e.id = static_cast<int>(w.edges.size());
            e.key = id;
            e.from = w.findNode(from);
            e.to = w.findNode(to);
            e.kind = kind;
            const double euclid = std::hypot(nodeX[from] - nodeX[to], nodeY[from] - nodeY[to]);
            getNumber(ej, "length_m", path, diags, e.length_m, false, euclid);
            if (e.length_m <= 0.0) {
              diags.error(path + "/length_m", "length_m must be > 0");
              e.length_m = std::max(1.0, euclid);
            }
            const double defaultSpeed = kind == "pedestrian" ? 5.0 : (kind == "rail" ? 50.0 : 40.0);
            getNumber(ej, "speed_kph", path, diags, e.speed_kph, false, defaultSpeed);
            if (e.speed_kph <= 0.0) {
              diags.error(path + "/speed_kph", "speed_kph must be > 0");
              e.speed_kph = defaultSpeed;
            }
            std::int64_t lanes = kind == "road" ? 2 : 1;
            getInt(ej, "lanes", path, diags, lanes, false, lanes);
            if (lanes < 1 || lanes > 100) {
              diags.error(path + "/lanes", "lanes must be within [1, 100]");
              lanes = 1;
            }
            e.lanes = static_cast<int>(lanes);
            const double defaultCap = kind == "road" ? 1200.0 * e.lanes : (kind == "rail" ? 5000.0 : 600.0);
            getNumber(ej, "capacity_vph", path, diags, e.capacity_vph, false, defaultCap);
            if (e.capacity_vph <= 0.0) {
              diags.error(path + "/capacity_vph", "capacity_vph must be > 0");
              e.capacity_vph = defaultCap;
            }
            getBool(ej, "allow_car", path, diags, e.allow_car, kind == "road");
            getBool(ej, "allow_walk", path, diags, e.allow_walk, kind == "road" || kind == "pedestrian");
            getBool(ej, "allow_freight", path, diags, e.allow_freight, kind == "road");
            if (kind == "pedestrian") { e.allow_car = false; e.allow_freight = false; e.allow_walk = true; }
            if (kind == "rail") { e.allow_car = false; e.allow_freight = false; e.allow_walk = false; }
            w.edges.push_back(std::move(e));
          }
        }
      }
      if (net.contains("transit_lines")) {
        if (!net.at("transit_lines").isArray()) diags.error("/network/transit_lines", "expected an array");
        else {
          std::set<std::string> lineIds;
          for (std::size_t i = 0; i < net.at("transit_lines").size(); ++i) {
            const Json& lj = net.at("transit_lines")[i];
            const std::string path = "/network/transit_lines/" + std::to_string(i);
            if (!lj.isObject()) {
              diags.error(path, "expected an object");
              continue;
            }
            world::TransitLine line;
            getString(lj, "id", path, diags, line.id, true, "");
            getString(lj, "name", path, diags, line.name, false, line.id);
            getString(lj, "mode", path, diags, line.mode, false, "bus");
            if (line.id.empty()) continue;
            if (!lineIds.insert(line.id).second) {
              diags.error(path + "/id", "duplicate transit line id '" + line.id + "'");
              continue;
            }
            if (line.mode != "bus" && line.mode != "rail") {
              diags.error(path + "/mode", "mode must be bus or rail");
              continue;
            }
            if (!lj.contains("stops") || !lj.at("stops").isArray() || lj.at("stops").size() < 2) {
              diags.error(path + "/stops", "stops must be an array of at least two node ids");
              continue;
            }
            bool stopsOk = true;
            for (std::size_t s = 0; s < lj.at("stops").size(); ++s) {
              const Json& sj = lj.at("stops")[s];
              const std::string sp = path + "/stops/" + std::to_string(s);
              if (!sj.isString()) {
                diags.error(sp, "node id must be a string");
                stopsOk = false;
                continue;
              }
              const std::string key = sj.asString();
              const int ni = w.findNode(key);
              if (ni < 0) {
                diags.error(sp, "unknown node '" + key + "'");
                stopsOk = false;
                continue;
              }
              line.stop_nodes.push_back(ni);
              line.stop_x.push_back(w.nodes[static_cast<std::size_t>(ni)].x);
              line.stop_y.push_back(w.nodes[static_cast<std::size_t>(ni)].y);
            }
            if (!stopsOk) continue;
            getNumber(lj, "headway_min", path, diags, line.headway_min, false, 10.0);
            getNumber(lj, "speed_kph", path, diags, line.speed_kph, false, 25.0);
            getNumber(lj, "capacity", path, diags, line.capacity, false, 80.0);
            getNumber(lj, "fare", path, diags, line.fare, false, 2.5);
            getNumber(lj, "subsidy_per_hour", path, diags, line.subsidy_per_hour, false, 60.0);
            std::int64_t vehicles = 2, sstart = 300, send = 1380;
            getInt(lj, "vehicles", path, diags, vehicles, false, 2);
            getInt(lj, "service_start", path, diags, sstart, false, 300);
            getInt(lj, "service_end", path, diags, send, false, 1380);
            if (line.headway_min <= 0.0) diags.error(path + "/headway_min", "headway_min must be > 0");
            if (line.speed_kph <= 0.0) diags.error(path + "/speed_kph", "speed_kph must be > 0");
            if (line.capacity <= 0.0) diags.error(path + "/capacity", "capacity must be > 0");
            if (line.fare < 0.0) diags.error(path + "/fare", "fare must be >= 0");
            if (line.subsidy_per_hour < 0.0) diags.error(path + "/subsidy_per_hour", "subsidy_per_hour must be >= 0");
            if (vehicles < 1 || vehicles > 200) {
              diags.error(path + "/vehicles", "vehicles must be within [1, 200]");
              vehicles = 1;
            }
            line.vehicles = static_cast<int>(vehicles);
            if (sstart < 0 || sstart > 1439 || send < 0 || send > 1439 || send <= sstart) {
              diags.error(path + "/service_start", "service_start/service_end must be within [0,1439] with end > start");
              sstart = 300; send = 1380;
            }
            line.service_start = sstart;
            line.service_end = send;
            w.transit_lines.push_back(std::move(line));
          }
        }
      }
    }
  }

  // Parcels. A project without a 'parcels' array compiles to an empty parcel
  // set (a greenfield city) with a warning instead of failing.
  if (!project.contains("parcels")) {
    diags.warning("/parcels", "no 'parcels' array; defaulting to an empty parcel set");
  } else if (!project.at("parcels").isArray()) {
    diags.error("/parcels", "expected an array of parcels");
  } else if (project.at("parcels").size() > 50000) {
    diags.error("/parcels", "too many parcels (max 50000)");
  } else {
    std::set<std::string> keys;
    for (std::size_t i = 0; i < project.at("parcels").size(); ++i) {
      const Json& pj = project.at("parcels")[i];
      const std::string path = "/parcels/" + std::to_string(i);
      if (!pj.isObject()) {
        diags.error(path, "expected an object");
        continue;
      }
      world::Parcel p;
      p.id = static_cast<world::ParcelId>(w.parcels.size());
      getString(pj, "id", path, diags, p.key, true, "");
      getString(pj, "name", path, diags, p.name, false, p.key);
      getString(pj, "neighborhood", path, diags, p.neighborhood, false, "");
      double x = 0, y = 0, pw = 0, ph = 0;
      rectFrom(pj, path, diags, x, y, pw, ph);
      p.x = x; p.y = y; p.width_m = pw; p.height_m = ph;
      if (p.key.empty()) continue;
      if (!keys.insert(p.key).second) {
        diags.error(path + "/id", "duplicate parcel id '" + p.key + "'");
        continue;
      }
      if (pw <= 0.0 || ph <= 0.0) diags.error(path, "parcel width_m and height_m must be > 0");
      if (x < -0.001 || y < -0.001 || x + pw > width + 0.001 || y + ph > height + 0.001)
        diags.error(path, "parcel rectangle lies outside the world extent [0," + std::to_string(width) + "] x [0," +
                               std::to_string(height) + "]");
      getString(pj, "zone", path, diags, p.zone, false, "residential");
      if (!knownZone(p.zone)) {
        diags.error(path + "/zone", "unknown zone '" + p.zone + "'");
        p.zone = "residential";
      }
      getNumber(pj, "density", path, diags, p.density, false, 1.0);
      if (!checkRange(diags, path + "/density", p.density, 0.05, 50.0, "density")) p.density = 1.0;
      getNumber(pj, "green_ratio", path, diags, p.green_ratio, false, 0.1);
      checkRange(diags, path + "/green_ratio", p.green_ratio, 0.0, 1.0, "green_ratio");
      getString(pj, "building_type", path, diags, p.building_type, false, "");
      getString(pj, "access_node", path, diags, p.access_node, false, "");
      if (!p.access_node.empty() && w.findNode(p.access_node) < 0)
        diags.error(path + "/access_node", "unknown node '" + p.access_node + "'");
      getBool(pj, "developed", path, diags, p.developed, p.zone != "park");
      if (p.zone == "park") p.developed = false;
      double landValue = 0.0, rent = 0.0;
      getNumber(pj, "land_value", path, diags, landValue, false, 0.0);
      getNumber(pj, "rent", path, diags, rent, false, 0.0);
      if (landValue < 0.0) diags.error(path + "/land_value", "land_value must be >= 0");
      if (rent < 0.0) diags.error(path + "/rent", "rent must be >= 0");
      p.land_value = landValue;
      p.rent = rent;
      const double area = std::max(0.0, pw) * std::max(0.0, ph);
      std::int64_t units = -1;
      if (pj.contains("units")) getInt(pj, "units", path, diags, units, true, 0);
      else if (p.developed && (p.zone == "residential" || p.zone == "mixed")) {
        const double perM2 = p.zone == "mixed" ? 0.00035 : 0.00055;
        units = static_cast<std::int64_t>(std::llround(area * p.density * perM2));
        units = std::clamp<std::int64_t>(units, 1, 5000);
      } else {
        units = 0;
      }
      if (units < 0) {
        diags.error(path + "/units", "units must be >= 0");
        units = 0;
      }
      if (units > 100000) diags.error(path + "/units", "units exceeds 100000");
      p.units = static_cast<int>(std::min<std::int64_t>(units, 100000));
      std::int64_t floors = 0;
      const bool hasFloors = pj.contains("floors");
      if (hasFloors) getInt(pj, "floors", path, diags, floors, true, 1);
      else {
        if (p.zone == "residential") floors = std::max<std::int64_t>(1, std::llround(1.0 + p.density * 1.4));
        else if (p.zone == "commercial") floors = std::max<std::int64_t>(1, std::llround(1.0 + p.density * 2.2));
        else if (p.zone == "mixed") floors = std::max<std::int64_t>(1, std::llround(1.0 + p.density * 1.8));
        else if (p.zone == "civic") floors = std::max<std::int64_t>(1, std::llround(1.0 + p.density));
        else if (p.zone == "industrial") floors = std::max<std::int64_t>(1, std::llround(p.density));
        else floors = 1;
      }
      if (floors < 1 || floors > 200) {
        diags.error(path + "/floors", "floors must be within [1, 200]");
        floors = 1;
      }
      p.floors = static_cast<int>(floors);
      auto jobField = [&](const std::string& key, double derivedFactor, int& outJobs) {
        const Json& jobs = pj.contains("jobs") && pj.at("jobs").isObject() ? pj.at("jobs") : Json::object();
        std::int64_t v = -1;
        if (pj.contains("jobs") && pj.at("jobs").isObject() && jobs.contains(key)) {
          getInt(jobs, key, path + "/jobs", diags, v, true, 0);
        } else {
          v = p.developed ? static_cast<std::int64_t>(std::llround(area * p.density * derivedFactor)) : 0;
        }
        if (v < 0) {
          diags.error(path + "/jobs/" + key, "job count must be >= 0");
          v = 0;
        }
        if (v > 1000000) {
          diags.error(path + "/jobs/" + key, "job count exceeds 1,000,000");
          v = 1000000;
        }
        outJobs = static_cast<int>(v);
      };
      if (!p.developed) {
        p.jobs_retail = p.jobs_office = p.jobs_industrial = p.jobs_civic = 0;
        p.units = 0;
      } else if (p.zone == "commercial") {
        jobField("retail", 0.0055, p.jobs_retail);
        jobField("office", 0.0125, p.jobs_office);
        jobField("industrial", 0.0, p.jobs_industrial);
        jobField("civic", 0.0, p.jobs_civic);
      } else if (p.zone == "industrial") {
        jobField("retail", 0.0, p.jobs_retail);
        jobField("office", 0.0, p.jobs_office);
        jobField("industrial", 0.012, p.jobs_industrial);
        jobField("civic", 0.0, p.jobs_civic);
      } else if (p.zone == "mixed") {
        jobField("retail", 0.0035, p.jobs_retail);
        jobField("office", 0.0055, p.jobs_office);
        jobField("industrial", 0.0, p.jobs_industrial);
        jobField("civic", 0.0006, p.jobs_civic);
      } else if (p.zone == "civic") {
        jobField("retail", 0.0, p.jobs_retail);
        jobField("office", 0.0, p.jobs_office);
        jobField("industrial", 0.0, p.jobs_industrial);
        jobField("civic", 0.009, p.jobs_civic);
      } else {
        p.jobs_retail = p.jobs_office = p.jobs_industrial = p.jobs_civic = 0;
      }
      if (p.building_type.empty()) {
        if (p.zone == "residential") p.building_type = p.density >= 1.5 ? "apartment" : "house";
        else if (p.zone == "mixed") p.building_type = "mixed_use";
        else if (p.zone == "commercial") p.building_type = "commercial";
        else if (p.zone == "industrial") p.building_type = "industrial";
        else if (p.zone == "civic") p.building_type = "civic";
        else p.building_type = "park";
      }
      w.parcels.push_back(std::move(p));
    }
  }
  // Validate cross references after parcels exist.
  for (const auto& p : w.parcels) {
    if (p.access_node.empty()) {
      auto* self = w.findParcelByKey(p.key);
      if (self) self->access_node = "";
    }
  }

  // Buildings (explicit or generated).
  if (project.contains("buildings")) {
    if (!project.at("buildings").isArray()) diags.error("/buildings", "expected an array");
    else {
      std::set<std::string> ids;
      for (std::size_t i = 0; i < project.at("buildings").size(); ++i) {
        const Json& bj = project.at("buildings")[i];
        const std::string path = "/buildings/" + std::to_string(i);
        if (!bj.isObject()) {
          diags.error(path, "expected an object");
          continue;
        }
        world::Building b;
        getString(bj, "id", path, diags, b.id, true, "");
        std::string parcelKey;
        getString(bj, "parcel", path, diags, parcelKey, true, "");
        const auto* p = w.findParcelByKey(parcelKey);
        if (!p) {
          diags.error(path + "/parcel", "unknown parcel '" + parcelKey + "'");
          continue;
        }
        if (b.id.empty()) continue;
        if (!ids.insert(b.id).second) {
          diags.error(path + "/id", "duplicate building id '" + b.id + "'");
          continue;
        }
        b.parcel = p->id;
        getString(bj, "type", path, diags, b.type, false, p->building_type);
        std::int64_t floors = p->floors;
        getInt(bj, "floors", path, diags, floors, false, p->floors);
        if (floors < 1 || floors > 300) {
          diags.error(path + "/floors", "floors must be within [1, 300]");
          floors = 1;
        }
        b.floors = static_cast<int>(floors);
        getNumber(bj, "height_m", path, diags, b.height_m, false, b.floors * 3.2);
        getNumber(bj, "footprint_m2", path, diags, b.footprint_m2, false, p->width_m * p->height_m * 0.55);
        getNumber(bj, "energy_rating", path, diags, b.energy_rating, false, 0.6);
        checkRange(diags, path + "/energy_rating", b.energy_rating, 0.0, 1.0, "energy_rating");
        std::int64_t year = 2000;
        getInt(bj, "year_built", path, diags, year, false, 2000);
        if (year < 1700 || year > 2200) diags.error(path + "/year_built", "year_built is out of range");
        b.year_built = static_cast<int>(year);
        w.buildings.push_back(std::move(b));
      }
    }
  } else {
    int k = 0;
    for (const auto& p : w.parcels) {
      if (!p.developed || p.zone == "park") continue;
      world::Building b;
      b.id = "b-" + p.key;
      b.parcel = p.id;
      b.type = p.building_type;
      b.floors = p.floors;
      b.height_m = p.floors * 3.2;
      b.footprint_m2 = p.width_m * p.height_m * 0.55;
      b.energy_rating = 0.45 + 0.02 * (k % 15);
      b.year_built = 1990 + (k * 7) % 35;
      ++k;
      w.buildings.push_back(std::move(b));
    }
  }

  // Service facilities.
  if (project.contains("services")) {
    if (!project.at("services").isArray()) diags.error("/services", "expected an array");
    else if (project.at("services").size() > 10000) diags.error("/services", "too many services (max 10000)");
    else {
      std::set<std::string> ids;
      for (std::size_t i = 0; i < project.at("services").size(); ++i) {
        const Json& sj = project.at("services")[i];
        const std::string path = "/services/" + std::to_string(i);
        if (!sj.isObject()) {
          diags.error(path, "expected an object");
          continue;
        }
        world::ServiceFacilityDef f;
        getString(sj, "id", path, diags, f.id, true, "");
        getString(sj, "type", path, diags, f.type, true, "");
        getString(sj, "name", path, diags, f.name, false, f.id);
        getNumber(sj, "x", path, diags, f.x, true, 0.0);
        getNumber(sj, "y", path, diags, f.y, true, 0.0);
        if (f.id.empty()) continue;
        if (!ids.insert(f.id).second) {
          diags.error(path + "/id", "duplicate service id '" + f.id + "'");
          continue;
        }
        if (!knownServiceType(f.type)) {
          diags.error(path + "/type", "unknown service type '" + f.type + "'");
          continue;
        }
        if (f.x < 0.0 || f.y < 0.0 || f.x > width || f.y > height)
          diags.error(path, "service location lies outside the world extent");
        std::int64_t cap = 1000;
        getInt(sj, "capacity", path, diags, cap, false, 1000);
        if (cap < 0) {
          diags.error(path + "/capacity", "capacity must be >= 0");
          cap = 0;
        }
        f.capacity = static_cast<int>(std::min<std::int64_t>(cap, 100000000));
        getNumber(sj, "radius_m", path, diags, f.radius_m, false, 1000.0);
        if (f.radius_m <= 0.0) diags.error(path + "/radius_m", "radius_m must be > 0");
        getNumber(sj, "operating_cost", path, diags, f.operating_cost, false, 0.0);
        if (f.operating_cost < 0.0) diags.error(path + "/operating_cost", "operating_cost must be >= 0");
        getString(sj, "parcel", path, diags, f.parcel_key, false, "");
        if (!f.parcel_key.empty() && !w.findParcelByKey(f.parcel_key))
          diags.error(path + "/parcel", "unknown parcel '" + f.parcel_key + "'");
        w.service_defs.push_back(std::move(f));
      }
    }
  }

  // Policies: start with the built-in catalog so projects can override any lever.
  std::map<std::string, world::PolicyDefinition> policyMap = builtinPolicies();
  if (project.contains("policies")) {
    const Json& pj = project.at("policies");
    if (pj.isObject()) {
      for (const auto& [name, v] : pj.asObject()) {
        auto it = policyMap.find(name);
        if (it == policyMap.end()) {
          diags.error("/policies/" + name, "unknown policy '" + name + "' (custom policies must use array form with min/max)");
          continue;
        }
        if (!v.isNumber()) {
          diags.error("/policies/" + name, "policy value must be a number");
          continue;
        }
        const double val = v.asDouble();
        if (!std::isfinite(val) || val < it->second.min_value - 1e-12 || val > it->second.max_value + 1e-12) {
          diags.error("/policies/" + name, "value " + std::to_string(val) + " outside [" +
                                                std::to_string(it->second.min_value) + ", " +
                                                std::to_string(it->second.max_value) + "]");
          continue;
        }
        it->second.value = val;
      }
    } else if (pj.isArray()) {
      std::set<std::string> seen;
      for (std::size_t i = 0; i < pj.size(); ++i) {
        const Json& e = pj[i];
        const std::string path = "/policies/" + std::to_string(i);
        if (!e.isObject()) {
          diags.error(path, "expected an object");
          continue;
        }
        std::string name;
        getString(e, "name", path, diags, name, true, "");
        if (name.empty()) continue;
        if (!seen.insert(name).second) {
          diags.error(path + "/name", "duplicate policy '" + name + "'");
          continue;
        }
        world::PolicyDefinition d;
        auto existing = policyMap.find(name);
        if (existing != policyMap.end()) d = existing->second;
        else {
          getString(e, "category", path, diags, d.category, false, "custom");
          getString(e, "description", path, diags, d.description, false, "");
          getString(e, "unit", path, diags, d.unit, false, "");
          getNumber(e, "min", path, diags, d.min_value, false, 0.0);
          getNumber(e, "max", path, diags, d.max_value, false, 1.0);
          d.name = name;
          d.value = d.min_value;
          if (d.min_value > d.max_value) {
            diags.error(path + "/min", "min must be <= max");
            std::swap(d.min_value, d.max_value);
          }
        }
        getNumber(e, "value", path, diags, d.value, existing == policyMap.end(), d.value);
        if (d.value < d.min_value - 1e-12 || d.value > d.max_value + 1e-12)
          diags.error(path + "/value", "policy value outside [min, max]");
        if (e.contains("min") && existing == policyMap.end()) getNumber(e, "min", path, diags, d.min_value, false, d.min_value);
        if (e.contains("max") && existing == policyMap.end()) getNumber(e, "max", path, diags, d.max_value, false, d.max_value);
        getBool(e, "integer", path, diags, d.integer, d.integer);
        policyMap[name] = d;
      }
    } else {
      diags.error("/policies", "expected an object of policy overrides or an array of policy definitions");
    }
  }
  for (const auto& [name, def] : policyMap) w.policy_defs.push_back(def);

  // Scheduled events.
  if (project.contains("scheduled_events")) {
    if (!project.at("scheduled_events").isArray()) diags.error("/scheduled_events", "expected an array");
    else {
      for (std::size_t i = 0; i < project.at("scheduled_events").size(); ++i) {
        const Json& ej = project.at("scheduled_events")[i];
        const std::string path = "/scheduled_events/" + std::to_string(i);
        if (!ej.isObject()) {
          diags.error(path, "expected an object");
          continue;
        }
        events::ScheduledEventDef ev;
        getInt(ej, "at_minute", path, diags, ev.at_minute, true, 0);
        if (ev.at_minute < 0) diags.error(path + "/at_minute", "at_minute must be >= 0");
        if (ev.at_minute > 100LL * 365 * 24 * 60) diags.error(path + "/at_minute", "at_minute exceeds the 100-year horizon");
        getString(ej, "type", path, diags, ev.type, true, "");
        std::int64_t pr = 5;
        getInt(ej, "priority", path, diags, pr, false, 5);
        if (pr < -10000 || pr > 10000) diags.error(path + "/priority", "priority is out of range");
        ev.priority = static_cast<int>(pr);
        if (ej.contains("data")) {
          if (!ej.at("data").isObject()) diags.error(path + "/data", "event data must be an object");
          else ev.data = ej.at("data");
        }
        ev.source = "project";
        if (ev.type.empty()) continue;
        if (!events::isAcceptedEventType(ev.type)) {
          diags.error(path + "/type", "unknown event type '" + ev.type + "'");
          continue;
        }
        if (ev.at_minute >= 0 && ev.at_minute <= 100LL * 365 * 24 * 60) validateEventData(ev, w, path, diags);
        out.scheduled.push_back(std::move(ev));
      }
    }
  }

  // Plugins.
  if (project.contains("plugins")) {
    if (!project.at("plugins").isArray()) diags.error("/plugins", "expected an array");
    else {
      out.plugins = Json::array();
      std::set<std::string> names;
      for (std::size_t i = 0; i < project.at("plugins").size(); ++i) {
        const Json& pj = project.at("plugins")[i];
        const std::string path = "/plugins/" + std::to_string(i);
        if (!pj.isObject()) {
          diags.error(path, "expected an object");
          continue;
        }
        std::string name;
        getString(pj, "name", path, diags, name, true, "");
        if (name.empty()) continue;
        if (!names.insert(name).second) {
          diags.error(path + "/name", "duplicate plugin request '" + name + "'");
          continue;
        }
        if (pj.contains("config") && !pj.at("config").isObject()) diags.error(path + "/config", "plugin config must be an object");
        if (pj.contains("path") && !pj.at("path").isString()) diags.error(path + "/path", "plugin path must be a string");
        if (pj.contains("optional") && !pj.at("optional").isBool()) diags.error(path + "/optional", "optional must be a boolean");
        out.plugins.push_back(pj);
      }
    }
  }

  // Final world invariants and seed overrides from template/custom.
  for (auto& p : w.parcels) {
    if (p.access_node.empty()) {
      const int ni = w.nearestNode(p.centerX(), p.centerY());
      if (ni >= 0) p.access_node = w.nodes[static_cast<std::size_t>(ni)].key;
    }
  }
  w.height_m = height;
  w.width_m = width;
  auto violations = w.validate();
  for (const auto& v : violations) diags.warning("/world", "invariant: " + v);
  return !diags.hasErrors();
}

std::vector<std::string> cityTemplateNames() { return {"minimal", "gridtown", "riverside"}; }

Json cityTemplateJson(const std::string& name, Diagnostics& diags) {
  if (name == "minimal" || name == "minimal-town") return minimalProject();
  if (name == "gridtown" || name == "grid") return gridTownProject();
  if (name == "riverside" || name == "river") return riversideProject();
  diags.error("/template", "unknown template '" + name + "' (available: minimal, gridtown, riverside)");
  return Json(nullptr);
}

} // namespace civitas::formats
