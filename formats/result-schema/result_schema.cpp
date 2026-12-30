#include "result_schema.hpp"

#include "../io.hpp"
#include "../../engine/core/version.hpp"
#include "../../engine/persistence/persistence.hpp"

#include <algorithm>
#include <cmath>
#include <set>
#include <sstream>

namespace civitas::formats {

using core::SimTime;
using persistence::RunComparison;
using persistence::Divergence;

namespace {

bool isScalarNumber(const Json& v) { return v.isNumber(); }

std::string csvEscape(const std::string& s) {
  bool need = false;
  for (char c : s) {
    if (c == ',' || c == '"' || c == '\n' || c == '\r') { need = true; break; }
  }
  if (!need) return s;
  std::string out = "\"";
  for (char c : s) {
    if (c == '"') out += "\"\"";
    else out += c;
  }
  out += "\"";
  return out;
}

std::string csvValue(const Json& v) {
  if (v.isNull()) return "";
  if (v.isBool()) return v.asBool() ? "true" : "false";
  if (v.isInt()) return std::to_string(v.asInt());
  if (v.isDouble()) return v.dump();
  if (v.isString()) return csvEscape(v.asString());
  return csvEscape(v.dump());
}

Json seriesSummary(const std::vector<Json>& metrics, const std::string& key) {
  bool any = false;
  double first = 0.0, latest = 0.0, mn = 0.0, mx = 0.0, sum = 0.0;
  std::int64_t count = 0;
  std::int64_t minTime = -1, maxTime = -1;
  double prev = 0.0;
  SimTime firstTime = 0, lastTime = 0;
  for (const auto& m : metrics) {
    if (!m.isObject() || !m.contains(key) || !m.at(key).isNumber()) continue;
    const double v = m.at(key).asDouble();
    const SimTime t = m.getInt("sim_time", 0);
    if (!any) {
      first = latest = mn = mx = prev = v;
      firstTime = lastTime = t;
      minTime = maxTime = t;
      any = true;
    } else {
      if (v < mn) { mn = v; minTime = t; }
      if (v > mx) { mx = v; maxTime = t; }
      latest = v;
      lastTime = t;
    }
    sum += v;
    ++count;
  }
  if (!any) return Json{{"available", false}};
  return Json{{"available", true},        {"first", first},
              {"latest", latest},          {"change", latest - first},
              {"min", mn},                 {"min_time", minTime},
              {"max", mx},                 {"max_time", maxTime},
              {"average", sum / static_cast<double>(count)},
              {"count", count},            {"first_time", firstTime},
              {"last_time", lastTime}};
}

} // namespace

Json summarizeMetrics(const std::vector<Json>& metrics) {
  Json out = Json::object();
  out["sample_count"] = static_cast<std::int64_t>(metrics.size());
  if (!metrics.empty() && metrics.front().isObject()) out["first_sim_time"] = metrics.front().getInt("sim_time", 0);
  if (!metrics.empty() && metrics.back().isObject()) {
    out["last_sim_time"] = metrics.back().getInt("sim_time", 0);
    out["final_state_hash"] = metrics.back().getString("state_hash");
  }
  static const char* keys[] = {
      "population",        "households",       "unemployment_rate",     "avg_monthly_income",
      "avg_happiness",     "gdp_annualized",   "municipal_budget",      "congestion_ratio",
      "mode_share_transit", "mode_share_car",  "avg_trip_time_min",     "transit_coverage",
      "service_coverage",  "service_unmet",    "housing_vacancy_rate",  "aqi",
      "avg_temperature_c", "avg_pollution",    "avg_flood_risk",        "avg_green_cover",
      "flooded_parcels",   "energy_demand_mw", "total_emissions_tco2e", "car_ownership_rate",
      "businesses",        "completed_trips"};
  Json series = Json::object();
  for (const char* k : keys) {
    Json s = seriesSummary(metrics, k);
    if (s.getBool("available", false)) series[k] = std::move(s);
  }
  out["series"] = std::move(series);
  return out;
}

bool buildResultDocument(const std::string& runDir, Json& outDocument, Diagnostics& diags, bool includeHistory,
                         bool includeLogs) {
  Json manifest;
  std::string err;
  if (!persistence::readRunManifest(runDir, manifest, &err)) {
    diags.error("result", err);
    return false;
  }
  std::vector<Json> metrics, history, logs;
  if (!persistence::readRunMetrics(runDir, metrics, &err)) {
    diags.error("result", err);
    return false;
  }
  if (includeHistory && !persistence::readRunHistory(runDir, history, &err)) {
    diags.error("result", err);
    return false;
  }
  if (includeLogs && !persistence::readRunLogs(runDir, logs, &err)) {
    diags.error("result", err);
    return false;
  }
  Json doc = Json::object();
  doc["schema"] = std::string(core::kResultSchemaV1);
  doc["engine"] = Json{{"name", std::string(core::kEngineName)}, {"version", std::string(core::kEngineVersion)}};
  doc["project"] = manifest.contains("project") ? manifest.at("project") : Json::object();
  doc["scenario"] = manifest.contains("scenario") ? manifest.at("scenario") : Json(nullptr);
  doc["seed"] = manifest.contains("seed") ? manifest.at("seed") : Json(nullptr);
  doc["config"] = manifest.contains("config") ? manifest.at("config") : Json::object();
  doc["compute"] = manifest.contains("compute") ? manifest.at("compute") : Json::object();
  doc["plugins"] = manifest.contains("plugins") ? manifest.at("plugins") : Json::array();
  doc["lineage"] = manifest.contains("lineage") ? manifest.at("lineage") : Json::object();
  doc["status"] = manifest.getString("status", "unknown");
  if (manifest.contains("result")) doc["run_result"] = manifest.at("result");
  doc["summary"] = summarizeMetrics(metrics);
  Json mArr = Json::array();
  for (const auto& m : metrics) mArr.push_back(m);
  doc["metrics"] = std::move(mArr);
  if (includeHistory) {
    Json hArr = Json::array();
    for (const auto& h : history) hArr.push_back(h);
    doc["history"] = std::move(hArr);
  }
  if (includeLogs) {
    Json lArr = Json::array();
    for (const auto& l : logs) lArr.push_back(l);
    doc["logs"] = std::move(lArr);
  }
  doc["state_hash"] = metrics.empty() || !metrics.back().isObject() ? std::string() : metrics.back().getString("state_hash");
  outDocument = std::move(doc);
  return true;
}

bool exportResultJson(const std::string& runDir, const std::string& outPath, Diagnostics& diags, bool includeHistory,
                      bool includeLogs) {
  Json doc;
  if (!buildResultDocument(runDir, doc, diags, includeHistory, includeLogs)) return false;
  std::string err;
  if (!writeTextFile(outPath, doc.dump(2) + "\n", &err)) {
    diags.error(outPath, err);
    return false;
  }
  return true;
}

bool exportMetricsCsv(const std::string& runDir, const std::string& outPath, Diagnostics& diags,
                      const std::vector<std::string>& requested) {
  std::vector<Json> metrics;
  std::string err;
  if (!persistence::readRunMetrics(runDir, metrics, &err)) {
    diags.error("result", err);
    return false;
  }
  std::vector<std::string> fields = requested;
  if (fields.empty()) {
    // Union of scalar top-level keys across samples, sorted with sim_time
    // first and state_hash last.
    std::set<std::string> keys;
    for (const auto& m : metrics) {
      if (!m.isObject()) continue;
      for (const auto& [k, v] : m.asObject()) {
        if (k == "state_hash") continue;
        if (v.isNull() || v.isBool() || v.isNumber() || v.isString()) keys.insert(k);
      }
    }
    fields.push_back("sim_time");
    for (const auto& k : keys)
      if (k != "sim_time" && k != "state_hash") fields.push_back(k);
    fields.push_back("state_hash");
  }
  std::ostringstream csv;
  for (std::size_t i = 0; i < fields.size(); ++i) {
    if (i) csv << ",";
    csv << csvEscape(fields[i]);
  }
  csv << "\n";
  for (const auto& m : metrics) {
    for (std::size_t i = 0; i < fields.size(); ++i) {
      if (i) csv << ",";
      if (m.isObject() && m.contains(fields[i])) csv << csvValue(m.at(fields[i]));
    }
    csv << "\n";
  }
  if (!writeTextFile(outPath, csv.str(), &err)) {
    diags.error(outPath, err);
    return false;
  }
  return true;
}

bool exportHistoryNdjson(const std::string& runDir, const std::string& outPath, Diagnostics& diags) {
  std::vector<Json> history;
  std::string err;
  if (!persistence::readRunHistory(runDir, history, &err)) {
    diags.error("result", err);
    return false;
  }
  std::ostringstream out;
  for (const auto& h : history) out << h.dump() << "\n";
  if (!writeTextFile(outPath, out.str(), &err)) {
    diags.error(outPath, err);
    return false;
  }
  return true;
}

std::string formatResultSummary(const Json& doc) {
  std::ostringstream ss;
  const Json& s = doc.contains("summary") ? doc.at("summary") : Json::object();
  ss << "Result: " << doc.getString("status", "unknown");
  if (doc.contains("project") && doc.at("project").isObject()) ss << "  project=" << doc.at("project").getString("name");
  if (doc.contains("scenario") && doc.at("scenario").isObject()) ss << "  scenario=" << doc.at("scenario").getString("name");
  ss << "  seed=" << doc.getInt("seed", 0);
  if (doc.contains("config") && doc.at("config").isObject()) {
    ss << "  end_minute=" << doc.at("config").getInt("end_minute", 0);
  }
  ss << "\n";
  ss << "  metrics samples: " << s.getInt("sample_count", 0) << "  final_state_hash: " << s.getString("final_state_hash") << "\n";
  if (s.contains("series") && s.at("series").isObject()) {
    const Json& ser = s.at("series");
    auto line = [&](const std::string& key, const std::string& label) {
      if (!ser.contains(key)) return;
      const Json& x = ser.at(key);
      char buf[160];
      std::snprintf(buf, sizeof(buf), "  %-26s first=%12.4f  latest=%12.4f  min=%12.4f  max=%12.4f\n", label.c_str(),
                    x.getDouble("first"), x.getDouble("latest"), x.getDouble("min"), x.getDouble("max"));
      ss << buf;
    };
    line("population", "population");
    line("unemployment_rate", "unemployment_rate");
    line("gdp_annualized", "gdp_annualized");
    line("municipal_budget", "municipal_budget");
    line("avg_happiness", "avg_happiness");
    line("congestion_ratio", "congestion_ratio");
    line("mode_share_transit", "mode_share_transit");
    line("service_coverage", "service_coverage");
    line("aqi", "aqi");
    line("avg_temperature_c", "avg_temperature_c");
    line("avg_flood_risk", "avg_flood_risk");
    line("total_emissions_tco2e", "total_emissions_tco2e");
  }
  return ss.str();
}

} // namespace civitas::formats
