#include "../../engine/core/version.hpp"
#include "scenario_schema.hpp"

#include <algorithm>
#include <cmath>
#include <set>

namespace civitas::formats {

namespace {

std::string jp(const std::string& base, const std::string& key) { return base + "/" + key; }

std::string escapeToken(const std::string& token) {
  std::string out;
  for (char c : token) {
    if (c == '~') out += "~0";
    else if (c == '/') out += "~1";
    else out += c;
  }
  return out;
}

std::string unescapeToken(const std::string& token) {
  std::string out;
  for (std::size_t i = 0; i < token.size(); ++i) {
    if (token[i] == '~' && i + 1 < token.size()) {
      if (token[i + 1] == '0') { out += '~'; ++i; continue; }
      if (token[i + 1] == '1') { out += '/'; ++i; continue; }
    }
    out += token[i];
  }
  return out;
}

bool splitPointer(const std::string& path, std::vector<std::string>& tokens, std::string& error) {
  tokens.clear();
  if (path.empty()) return true;
  if (path[0] != '/') {
    error = "JSON pointer must be empty or start with '/'";
    return false;
  }
  std::size_t start = 1;
  while (true) {
    const auto slash = path.find('/', start);
    const std::string raw = slash == std::string::npos ? path.substr(start) : path.substr(start, slash - start);
    tokens.push_back(unescapeToken(raw));
    if (slash == std::string::npos) break;
    start = slash + 1;
  }
  return true;
}

bool parseIntToken(const std::string& token, std::size_t& out) {
  if (token.empty()) return false;
  if (token.size() > 1 && token[0] == '0') return false;
  std::size_t v = 0;
  for (char c : token) {
    if (c < '0' || c > '9') return false;
    v = v * 10 + static_cast<std::size_t>(c - '0');
  }
  out = v;
  return true;
}

Json deepMerge(const Json& base, const Json& patch) {
  if (!base.isObject() || !patch.isObject()) return patch;
  Json out = base;
  for (const auto& [k, v] : patch.asObject()) {
    if (out.contains(k) && out.at(k).isObject() && v.isObject()) out[k] = deepMerge(out.at(k), v);
    else out[k] = v;
  }
  return out;
}

bool navigateParent(Json* root, const std::vector<std::string>& tokens, Json*& parent, std::string& error) {
  parent = root;
  for (std::size_t i = 0; i + 1 < tokens.size(); ++i) {
    const std::string& tok = tokens[i];
    if (parent->isObject()) {
      if (!parent->contains(tok)) {
        error = "path component '" + tok + "' does not exist";
        return false;
      }
      parent = &(*parent)[tok];
    } else if (parent->isArray()) {
      std::size_t idx = 0;
      if (!parseIntToken(tok, idx) || idx >= parent->size()) {
        error = "array index '" + tok + "' is out of range";
        return false;
      }
      parent = &(*parent)[idx];
    } else {
      error = "path component '" + tok + "' traverses a non-container value";
      return false;
    }
  }
  return true;
}

bool applyOneOp(Json& doc, const Json& opObj, const std::string& basePath, Diagnostics& diags) {
  if (!opObj.isObject()) {
    diags.error(basePath.empty() ? "/" : basePath, "override operation must be an object");
    return false;
  }
  const std::string op = opObj.getString("op");
  const std::string pathStr = opObj.getString("path");
  const std::string opPath = basePath.empty() ? "/op" : basePath + "/op";
  const std::string pathPath = basePath.empty() ? "/path" : basePath + "/path";
  const std::string valuePath = basePath.empty() ? "/value" : basePath + "/value";
  if (op.empty()) {
    diags.error(opPath, "override operation is missing 'op'");
    return false;
  }
  static const std::set<std::string> known = {"set", "add", "replace", "remove", "append", "merge"};
  if (!known.count(op)) {
    diags.error(opPath,
                "unknown override operation '" + op + "' (supported: set, add, replace, remove, append, merge)");
    return false;
  }
  if (!opObj.contains("path") || !opObj.at("path").isString()) {
    diags.error(pathPath, "override operation requires string 'path'");
    return false;
  }
  const bool ignoreMissing = opObj.getBool("ignore_missing", false);
  const bool hasValue = opObj.contains("value");
  if (op != "remove" && !hasValue) {
    diags.error(valuePath, "override operation '" + op + "' requires 'value'");
    return false;
  }
  std::vector<std::string> tokens;
  std::string err;
  if (!splitPointer(pathStr, tokens, err)) {
    diags.error(pathPath, err + " (got '" + pathStr + "')");
    return false;
  }
  const std::string targetPath = pathPath;
  if (tokens.empty()) {
    if (op == "set" || op == "replace" || op == "merge" || op == "add") {
      if (op == "merge") doc = deepMerge(doc, opObj.at("value"));
      else doc = opObj.at("value");
      return true;
    }
    diags.error(targetPath, "operation '" + op + "' cannot be applied to the document root");
    return false;
  }
  const std::string& last = tokens.back();
  Json* parent = nullptr;
  if (!navigateParent(&doc, tokens, parent, err)) {
    if (ignoreMissing) return true;
    diags.error(targetPath, err);
    return false;
  }
  if (parent->isObject()) {
    if (op == "remove") {
      if (!parent->contains(last)) {
        if (!ignoreMissing) diags.error(targetPath, "path does not exist");
        return ignoreMissing;
      }
      parent->asObject().erase(last);
      return true;
    }
    if (op == "add" || op == "replace" || op == "set") {
      if (op == "replace" && !parent->contains(last)) {
        if (!ignoreMissing) diags.error(targetPath, "replace target does not exist");
        return ignoreMissing;
      }
      (*parent)[last] = opObj.at("value");
      return true;
    }
    if (op == "merge") {
      if (!parent->contains(last)) {
        if (!ignoreMissing) {
          diags.error(targetPath, "merge target does not exist");
          return false;
        }
        (*parent)[last] = opObj.at("value");
        return true;
      }
      (*parent)[last] = deepMerge((*parent)[last], opObj.at("value"));
      return true;
    }
    if (op == "append") {
      if (!parent->contains(last)) {
        if (!ignoreMissing) {
          diags.error(targetPath, "append target does not exist");
          return false;
        }
        (*parent)[last] = Json::array();
      }
      Json& target = (*parent)[last];
      if (!target.isArray()) {
        diags.error(targetPath, "append target must be an array");
        return false;
      }
      const Json& v = opObj.at("value");
      if (v.isArray()) {
        for (const auto& item : v.asArray()) target.push_back(item);
      } else {
        target.push_back(v);
      }
      return true;
    }
  } else if (parent->isArray()) {
    std::size_t idx = 0;
    if (last == "-" && (op == "add" || op == "append")) {
      (*parent).push_back(opObj.at("value"));
      return true;
    }
    if (!parseIntToken(last, idx)) {
      diags.error(targetPath, "array index '" + last + "' is not a non-negative integer");
      return false;
    }
    if ((op == "add" || op == "append") && idx <= parent->size()) {
      Json::Array& arr = parent->asArray();
      if (idx == arr.size()) arr.push_back(opObj.at("value"));
      else arr.insert(arr.begin() + static_cast<std::ptrdiff_t>(idx), opObj.at("value"));
      return true;
    }
    if (idx >= parent->size()) {
      if (!ignoreMissing) diags.error(targetPath, "array index is out of range");
      return ignoreMissing;
    }
    if (op == "remove") {
      Json::Array& arr = parent->asArray();
      arr.erase(arr.begin() + static_cast<std::ptrdiff_t>(idx));
      return true;
    }
    if (op == "merge") {
      (*parent)[idx] = deepMerge((*parent)[idx], opObj.at("value"));
      return true;
    }
    (*parent)[idx] = opObj.at("value");
    return true;
  }
  diags.error(targetPath, "path traverses a non-container value");
  return false;
}

int findFieldIndex(const Json& arr, const std::string& field, const std::string& value) {
  if (!arr.isArray()) return -1;
  for (std::size_t i = 0; i < arr.size(); ++i) {
    if (arr[i].isObject() && arr[i].getString(field) == value) return static_cast<int>(i);
  }
  return -1;
}

int findByIdIndex(const Json& arr, const std::string& id) { return findFieldIndex(arr, "id", id); }

void appendOp(std::vector<Json>& ops, const std::string& op, const std::string& path, Json value,
              bool ignoreMissing = false) {
  Json o = Json::object();
  o["op"] = op;
  o["path"] = path;
  if (op != "remove") o["value"] = std::move(value);
  if (ignoreMissing) o["ignore_missing"] = true;
  ops.push_back(std::move(o));
}

// Converts typed scenario fields into patch operations against the project.
void buildTypedOps(const Json& scenario, std::vector<Json>& ops, Diagnostics& diags) {
  if (scenario.contains("seed")) {
    const Json& v = scenario.at("seed");
    if (!v.isNumber() || std::floor(v.asDouble()) != v.asDouble())
      diags.error("/seed", "seed must be an integer");
    else if (v.asDouble() < 0)
      diags.error("/seed", "seed must be a non-negative integer");
    else
      appendOp(ops, "set", "/seed", v);
  }
  if (scenario.contains("duration_minutes")) {
    const Json& v = scenario.at("duration_minutes");
    if (!v.isNumber() || std::floor(v.asDouble()) != v.asDouble() || v.asDouble() < 1)
      diags.error("/duration_minutes", "duration_minutes must be an integer >= 1");
    else {
      appendOp(ops, "set", "/run/duration_minutes", v);
      appendOp(ops, "remove", "/run/end_minute", Json(nullptr), true);
    }
  }
  if (scenario.contains("end_minute")) {
    const Json& v = scenario.at("end_minute");
    if (!v.isNumber() || std::floor(v.asDouble()) != v.asDouble() || v.asDouble() < 1)
      diags.error("/end_minute", "end_minute must be an integer >= 1");
    else
      appendOp(ops, "set", "/run/end_minute", v);
  }
  if (scenario.contains("start_minute_of_day")) {
    const Json& v = scenario.at("start_minute_of_day");
    if (!v.isNumber() || std::floor(v.asDouble()) != v.asDouble() || v.asDouble() < 0 || v.asDouble() > 1439)
      diags.error("/start_minute_of_day", "start_minute_of_day must be an integer within [0, 1439]");
    else
      appendOp(ops, "set", "/start_minute_of_day", v);
  }
  for (const char* key : {"backend", "metric_every_minutes", "snapshot_every_minutes"}) {
    if (!scenario.contains(key)) continue;
    if (std::string(key) == "backend" && !scenario.at(key).isString())
      diags.error("/backend", "backend must be a string (cpu, cuda or hybrid)");
    else if (std::string(key) != "backend" && !scenario.at(key).isNumber())
      diags.error(std::string("/") + key, std::string(key) + " must be a number");
    else
      appendOp(ops, "set", std::string("/run/") + key, scenario.at(key));
  }
  if (scenario.contains("run")) {
    if (!scenario.at("run").isObject()) diags.error("/run", "run must be an object");
    else {
      const Json& r = scenario.at("run");
      if (r.contains("duration_minutes") && !r.contains("end_minute"))
        appendOp(ops, "remove", "/run/end_minute", Json(nullptr), true);
      if (r.contains("end_minute") && !r.contains("duration_minutes"))
        appendOp(ops, "remove", "/run/duration_minutes", Json(nullptr), true);
      appendOp(ops, "merge", "/run", r);
    }
  }
  if (scenario.contains("cadence")) {
    if (!scenario.at("cadence").isObject()) diags.error("/cadence", "cadence must be an object");
    else appendOp(ops, "merge", "/run/cadence", scenario.at("cadence"));
  }
  if (scenario.contains("world")) {
    if (!scenario.at("world").isObject()) diags.error("/world", "world must be an object");
    else appendOp(ops, "merge", "/world", scenario.at("world"));
  }
  if (scenario.contains("climate")) {
    if (!scenario.at("climate").isObject()) diags.error("/climate", "climate must be an object");
    else appendOp(ops, "merge", "/world/climate", scenario.at("climate"));
  }
  if (scenario.contains("policies")) {
    if (!scenario.at("policies").isObject()) {
      diags.error("/policies", "policies override must be an object of policy name -> value");
    } else {
      for (const auto& [k, v] : scenario.at("policies").asObject()) {
        if (!v.isNumber()) diags.error("/policies/" + k, "policy value must be a number");
        else appendOp(ops, "set", "/policies/" + escapeToken(k), v);
      }
    }
  }
  const Json* projectBackref = scenario.contains("__project__") ? &scenario.at("__project__") : nullptr;
  if (scenario.contains("parcels")) {
    if (!scenario.at("parcels").isArray()) {
      diags.error("/parcels", "parcels override must be an array of {id, ...fields}");
    } else {
      const Json* parcelsArr = projectBackref && projectBackref->contains("parcels") ? &projectBackref->at("parcels") : nullptr;
      for (std::size_t i = 0; i < scenario.at("parcels").size(); ++i) {
        const Json& p = scenario.at("parcels")[i];
        const std::string path = "/parcels/" + std::to_string(i);
        if (!p.isObject() || !p.contains("id") || !p.at("id").isString()) {
          diags.error(path, "parcel override must be an object with string 'id'");
          continue;
        }
        const std::string id = p.at("id").asString();
        const int idx = parcelsArr ? findByIdIndex(*parcelsArr, id) : -1;
        if (parcelsArr && idx < 0) {
          diags.error(path + "/id", "unknown parcel '" + id + "'");
          continue;
        }
        if (idx >= 0) appendOp(ops, "merge", "/parcels/" + std::to_string(idx), p);
      }
    }
  }
  const std::string svcKey = scenario.contains("services") ? "services" : "service_overrides";
  if (scenario.contains(svcKey)) {
    const Json& arr = scenario.at(svcKey);
    if (!arr.isArray()) {
      diags.error("/" + svcKey, "must be an array of {id, ...fields}");
    } else {
      const Json* svcArr = projectBackref && projectBackref->contains("services") ? &projectBackref->at("services") : nullptr;
      for (std::size_t i = 0; i < arr.size(); ++i) {
        const Json& s = arr[i];
        const std::string path = "/" + svcKey + "/" + std::to_string(i);
        if (!s.isObject() || !s.contains("id") || !s.at("id").isString()) {
          diags.error(path, "service override must be an object with string 'id'");
          continue;
        }
        const std::string id = s.at("id").asString();
        const int idx = svcArr ? findByIdIndex(*svcArr, id) : -1;
        if (idx < 0) {
          diags.error(path + "/id", "unknown service '" + id + "' in project services array");
          continue;
        }
        appendOp(ops, "merge", "/services/" + std::to_string(idx), s);
      }
    }
  }
  if (scenario.contains("scheduled_events")) {
    if (!scenario.at("scheduled_events").isArray()) diags.error("/scheduled_events", "expected an array");
    else appendOp(ops, "append", "/scheduled_events", scenario.at("scheduled_events"));
  }
  if (scenario.contains("plugins")) {
    if (!scenario.at("plugins").isArray()) {
      diags.error("/plugins", "expected an array");
    } else {
      const Json* pluginsArr = projectBackref && projectBackref->contains("plugins") ? &projectBackref->at("plugins") : nullptr;
      for (std::size_t i = 0; i < scenario.at("plugins").size(); ++i) {
        const Json& pl = scenario.at("plugins")[i];
        const std::string path = "/plugins/" + std::to_string(i);
        if (!pl.isObject() || !pl.contains("name") || !pl.at("name").isString()) {
          diags.error(path, "plugin request must be an object with string 'name'");
          continue;
        }
        const int idx = pluginsArr ? findFieldIndex(*pluginsArr, "name", pl.at("name").asString()) : -1;
        if (idx >= 0) appendOp(ops, "merge", "/plugins/" + std::to_string(idx), pl);
        else appendOp(ops, "append", "/plugins", pl);
      }
    }
  }
}

} // namespace

bool applyOverrideOps(Json& document, const std::vector<Json>& ops, Diagnostics& diags, const std::string& basePath) {
  const std::size_t before = diags.errorCount();
  for (std::size_t i = 0; i < ops.size(); ++i) {
    const std::string opBase = basePath.empty() ? "/overrides/" + std::to_string(i) : basePath + "/" + std::to_string(i);
    applyOneOp(document, ops[i], opBase, diags);
  }
  return diags.errorCount() == before;
}

bool migrateScenarioJson(Json& scenario, Diagnostics& diags) {
  if (!scenario.isObject()) {
    diags.error("/", "scenario root must be a JSON object");
    return false;
  }
  if (!scenario.contains("schema") || !scenario.at("schema").isString()) {
    diags.error("/schema", "missing required string 'schema' (expected civitas.scenario/v1)");
    return false;
  }
  const std::string schema = scenario.at("schema").asString();
  if (schema == std::string(core::kScenarioSchemaV1)) return true;
  if (schema == "civitas.scenario/v0") {
    Json out = Json::object();
    out["schema"] = std::string(core::kScenarioSchemaV1);
    out["name"] = scenario.contains("name") ? scenario.at("name") : Json(std::string("Migrated Scenario"));
    if (scenario.contains("description")) out["description"] = scenario.at("description");
    if (scenario.contains("seed")) out["seed"] = scenario.at("seed");
    if (scenario.contains("duration")) out["duration_minutes"] = scenario.at("duration");
    else if (scenario.contains("duration_minutes")) out["duration_minutes"] = scenario.at("duration_minutes");
    if (scenario.contains("policy")) out["policies"] = scenario.at("policy");
    else if (scenario.contains("policies")) out["policies"] = scenario.at("policies");
    if (scenario.contains("events")) out["scheduled_events"] = scenario.at("events");
    else if (scenario.contains("scheduled_events")) out["scheduled_events"] = scenario.at("scheduled_events");
    if (scenario.contains("changes")) out["overrides"] = scenario.at("changes");
    else if (scenario.contains("overrides")) out["overrides"] = scenario.at("overrides");
    if (scenario.contains("variants") || scenario.contains("sweep")) {
      Json sw = Json::object();
      if (scenario.contains("variants")) sw["variants"] = scenario.at("variants");
      if (scenario.contains("sweep")) sw = scenario.at("sweep");
      out["sweep"] = sw;
    }
    scenario = std::move(out);
    diags.info("/schema", "migrated scenario from civitas.scenario/v0 to civitas.scenario/v1");
    return true;
  }
  diags.error("/schema", "unsupported scenario schema '" + schema + "' (supported: civitas.scenario/v1, migratable: civitas.scenario/v0)");
  return false;
}

bool parseScenarioJson(const Json& scenario, ScenarioSpec& out, Diagnostics& diags) {
  out = ScenarioSpec{};
  const std::size_t errorsBefore = diags.errorCount();
  if (!scenario.isObject()) {
    diags.error("/", "scenario root must be a JSON object");
    return false;
  }
  if (!scenario.contains("schema") || !scenario.at("schema").isString() ||
      scenario.at("schema").asString() != std::string(core::kScenarioSchemaV1)) {
    diags.error("/schema", "expected schema 'civitas.scenario/v1'");
    return false;
  }
  static const std::set<std::string> knownKeys = {
      "schema", "name", "description", "seed", "duration_minutes", "end_minute", "start_minute_of_day",
      "backend", "metric_every_minutes", "snapshot_every_minutes", "run", "cadence", "world", "climate",
      "policies", "parcels", "services", "service_overrides", "scheduled_events", "plugins", "overrides",
      "sweep", "parameters", "variants"};
  for (const auto& [k, v] : scenario.asObject()) {
    if (!knownKeys.count(k)) diags.warning("/" + k, "unknown scenario field '" + k + "' is ignored");
  }
  if (!scenario.contains("name") || !scenario.at("name").isString() || scenario.at("name").asString().empty()) {
    diags.error("/name", "scenario requires a non-empty string 'name'");
  } else {
    out.name = scenario.at("name").asString();
  }
  if (scenario.contains("description")) {
    if (!scenario.at("description").isString()) diags.error("/description", "description must be a string");
    else out.description = scenario.at("description").asString();
  }
  if (scenario.contains("overrides")) {
    if (!scenario.at("overrides").isArray()) {
      diags.error("/overrides", "overrides must be an array of patch operations");
    } else {
      for (std::size_t i = 0; i < scenario.at("overrides").size(); ++i) {
        const Json& op = scenario.at("overrides")[i];
        const std::string path = "/overrides/" + std::to_string(i);
        if (!op.isObject()) {
          diags.error(path, "override operation must be an object");
          continue;
        }
        if (!op.contains("op") || !op.at("op").isString()) diags.error(path + "/op", "override requires string 'op'");
        if (!op.contains("path") || !op.at("path").isString()) diags.error(path + "/path", "override requires string 'path'");
        out.overrides.push_back(op);
      }
    }
  }
  // Validate the sweep block structurally.
  if (scenario.contains("sweep")) {
    if (!scenario.at("sweep").isObject()) diags.error("/sweep", "sweep must be an object");
    else out.sweep = scenario.at("sweep");
  } else if (scenario.contains("parameters") || scenario.contains("variants")) {
    Json sw = Json::object();
    if (scenario.contains("parameters")) sw["parameters"] = scenario.at("parameters");
    if (scenario.contains("variants")) sw["variants"] = scenario.at("variants");
    out.sweep = sw;
  }
  Json tmp = scenario;
  tmp["__project__"] = Json::object();
  std::vector<Json> probe;
  buildTypedOps(tmp, probe, diags);
  out.raw = scenario;
  return diags.errorCount() == errorsBefore;
}

bool applyScenarioToProject(const Json& project, const Json& scenarioIn, Json& outProject, Diagnostics& diags,
                            ScenarioSpec* parsedOut) {
  Json scenario = scenarioIn;
  migrateScenarioJson(scenario, diags);
  ScenarioSpec spec;
  parseScenarioJson(scenario, spec, diags);
  if (parsedOut) *parsedOut = spec;
  if (diags.hasErrors()) return false;
  outProject = project;
  // Build typed ops with project backref, then apply, then explicit overrides.
  Json scWithProject = scenario;
  scWithProject["__project__"] = project;
  std::vector<Json> typedOps;
  buildTypedOps(scWithProject, typedOps, diags);
  const std::size_t before = diags.errorCount();
  for (std::size_t i = 0; i < typedOps.size(); ++i) {
    std::string kind = typedOps[i].getString("op");
    const std::string path = typedOps[i].getString("path");
    if (kind == "set" && path.rfind("/policies/", 0) == 0 && outProject.contains("policies") &&
        outProject.at("policies").isArray()) {
      const std::string name = unescapeToken(path.substr(10));
      bool found = false;
      for (auto& e : outProject["policies"].asArray()) {
        if (e.isObject() && e.getString("name") == name) {
          e["value"] = typedOps[i].at("value");
          found = true;
        }
      }
      if (!found) {
        outProject["policies"].push_back(Json{{"name", name}, {"value", typedOps[i].at("value")}});
      }
      continue;
    }
    applyOneOp(outProject, typedOps[i], "/", diags);
  }
  if (diags.errorCount() != before) return false;
  const std::size_t beforeOverrides = diags.errorCount();
  applyOverrideOps(outProject, spec.overrides, diags, "/overrides");
  return diags.errorCount() == beforeOverrides;
}

std::vector<SweepVariant> expandSweep(const ScenarioSpec& spec, Diagnostics& diags) {
  std::vector<SweepVariant> variants;
  const Json& sweep = spec.sweep;
  const std::size_t before = diags.errorCount();
  if (!sweep.isObject()) {
    diags.error("/sweep", "sweep must be an object");
    return variants;
  }
  const bool hasParams = sweep.contains("parameters");
  const bool hasVariants = sweep.contains("variants");
  if (hasParams && hasVariants) {
    diags.error("/sweep", "declare either 'parameters' (cartesian sweep) or 'variants' (explicit list), not both");
    return variants;
  }
  if (!hasParams && !hasVariants) {
    // Accept a bare parameter list as sweep.parameters for convenience.
    if (sweep.empty()) {
      variants.push_back(SweepVariant{spec.name + " [base]", {}, Json::object()});
      return variants;
    }
    diags.error("/sweep", "sweep must declare 'parameters' or 'variants'");
    return variants;
  }
  const bool includeBase = sweep.getBool("include_base", false);
  if (hasVariants) {
    const Json& vs = sweep.at("variants");
    if (!vs.isArray() || vs.empty()) {
      diags.error("/sweep/variants", "variants must be a non-empty array");
      return variants;
    }
    std::set<std::string> names;
    if (includeBase) variants.push_back(SweepVariant{spec.name + " [base]", {}, Json::object()});
    for (std::size_t i = 0; i < vs.size(); ++i) {
      const std::string path = "/sweep/variants/" + std::to_string(i);
      const Json& v = vs[i];
      if (!v.isObject()) {
        diags.error(path, "variant must be an object");
        continue;
      }
      std::string name = v.getString("name");
      if (name.empty()) {
        diags.error(path + "/name", "variant requires non-empty string 'name'");
        continue;
      }
      if (!names.insert(name).second) {
        diags.error(path + "/name", "duplicate variant name '" + name + "'");
        continue;
      }
      SweepVariant out;
      out.name = name;
      const Json* ops = v.contains("overrides") ? &v.at("overrides") : (v.contains("changes") ? &v.at("changes") : nullptr);
      if (ops) {
        if (!ops->isArray()) {
          diags.error(path + "/overrides", "overrides must be an array");
          continue;
        }
        for (std::size_t j = 0; j < ops->size(); ++j) {
          if (!(*ops)[j].isObject()) diags.error(path + "/overrides/" + std::to_string(j), "override must be an object");
          else out.overrides.push_back((*ops)[j]);
        }
      }
      // A variant may include typed scenario fields directly (policies, world,
      // scheduled_events, ...): convert them into ops via the typed compiler.
      Json typedProbe;
      for (const char* key : {"seed", "duration_minutes", "end_minute", "start_minute_of_day", "backend",
                              "metric_every_minutes", "snapshot_every_minutes", "run", "cadence", "world",
                              "climate", "policies", "scheduled_events", "plugins"}) {
        if (v.contains(key)) typedProbe[key] = v.at(key);
      }
      if (typedProbe.isObject() && !typedProbe.asObject().empty()) {
        std::vector<Json> typedOps;
        buildTypedOps(typedProbe, typedOps, diags);
        for (auto& op : typedOps) out.overrides.push_back(std::move(op));
      }
      if (v.contains("parameters") && v.at("parameters").isObject()) out.parameters = v.at("parameters");
      variants.push_back(std::move(out));
    }
    return diags.errorCount() == before ? variants : std::vector<SweepVariant>{};
  }
  const Json& params = sweep.at("parameters");
  if (!params.isArray() || params.empty()) {
    diags.error("/sweep/parameters", "parameters must be a non-empty array of {path, values}");
    return variants;
  }
  struct Axis {
    std::string name;
    std::string path;
    std::vector<Json> values;
  };
  std::vector<Axis> axes;
  for (std::size_t i = 0; i < params.size(); ++i) {
    const std::string path = "/sweep/parameters/" + std::to_string(i);
    const Json& p = params[i];
    if (!p.isObject()) {
      diags.error(path, "sweep parameter must be an object");
      continue;
    }
    if (!p.contains("path") || !p.at("path").isString() || p.at("path").asString().empty() ||
        p.at("path").asString()[0] != '/') {
      diags.error(path + "/path", "sweep parameter requires a JSON pointer 'path' starting with '/'");
      continue;
    }
    if (!p.contains("values") || !p.at("values").isArray() || p.at("values").empty()) {
      diags.error(path + "/values", "sweep parameter requires a non-empty 'values' array");
      continue;
    }
    Axis a;
    a.path = p.at("path").asString();
    a.name = p.getString("name", a.path);
    for (const auto& v : p.at("values").asArray()) a.values.push_back(v);
    axes.push_back(std::move(a));
  }
  if (diags.errorCount() != before) return variants;
  std::size_t total = 1;
  for (const auto& a : axes) {
    if (total > 10000 / a.values.size()) {
      diags.error("/sweep", "sweep expands to more than 10000 variants; reduce the parameter grid");
      return variants;
    }
    total *= a.values.size();
  }
  auto valueLabel = [](const Json& v) {
    if (v.isString()) return v.asString();
    return v.dump();
  };
  if (includeBase) variants.push_back(SweepVariant{spec.name + " [base]", {}, Json::object()});
  // Iterate the cartesian product with the last axis varying fastest.
  std::vector<std::size_t> idx(axes.size(), 0);
  for (std::size_t n = 0; n < total; ++n) {
    SweepVariant var;
    var.name = spec.name;
    std::string label;
    for (std::size_t i = 0; i < axes.size(); ++i) {
      const auto& a = axes[i];
      const Json& val = a.values[idx[i]];
      Json op = Json::object();
      op["op"] = "set";
      op["path"] = a.path;
      op["value"] = val;
      var.overrides.push_back(std::move(op));
      var.parameters[a.name] = val;
      label += (i ? "," : "");
      label += a.name + "=" + valueLabel(val);
    }
    var.name = spec.name + " [" + label + "]";
    variants.push_back(std::move(var));
    for (std::size_t i = axes.size(); i-- > 0;) {
      ++idx[i];
      if (idx[i] < axes[i].values.size()) break;
      idx[i] = 0;
    }
  }
  return variants;
}

std::vector<std::string> scenarioTemplateNames() {
  return {"baseline", "green-shift", "flood-response", "heatwave", "austerity", "transit-push", "policy-sweep"};
}

Json scenarioTemplateJson(const std::string& name, Diagnostics& diags) {
  Json s = Json::object();
  s["schema"] = std::string(core::kScenarioSchemaV1);
  if (name == "baseline") {
    s["name"] = "Baseline";
    s["description"] = "Leaves the city project unchanged; useful for reference runs and sweeps.";
    s["overrides"] = Json::array();
  } else if (name == "green-shift") {
    s["name"] = "Green Shift";
    s["description"] = "Congestion charging, cheaper and better-funded transit and green infrastructure investment.";
    s["policies"] = Json{{"congestion_charge", 8.0}, {"transit_subsidy", 0.8}, {"transit_fare", 1.5},
                         {"green_infrastructure", 0.25}};
    s["scheduled_events"] = Json::array({
        Json{{"at_minute", 360}, {"type", "policy.change"}, {"data", Json{{"name", "congestion_charge"}, {"value", 10.0}}}},
        Json{{"at_minute", 720}, {"type", "economy.shock"},
             {"data", Json{{"demand_multiplier", 1.08}, {"duration_minutes", 240}, {"reason", "green investment boost"}}}}});
  } else if (name == "flood-response") {
    s["name"] = "Flood Response";
    s["description"] = "A severe rain band triggers river flooding; green infrastructure and emergency capacity are boosted.";
    s["duration_minutes"] = 1440;
    s["policies"] = Json{{"green_infrastructure", 0.3}, {"service_funding", 1.1}};
    s["scheduled_events"] = Json::array({
        Json{{"at_minute", 240}, {"type", "environment.weather_alert"},
             {"data", Json{{"message", "Severe rain band approaching"}, {"level", 2}, {"duration_minutes", 480}}}},
        Json{{"at_minute", 420}, {"type", "environment.flood"},
             {"data", Json{{"duration_minutes", 360}, {"severity", 0.8}}}},
        Json{{"at_minute", 480}, {"type", "economy.shock"},
             {"data", Json{{"demand_multiplier", 0.9}, {"duration_minutes", 300}, {"reason", "flood disruption"}}}}});
  } else if (name == "heatwave") {
    s["name"] = "Heatwave";
    s["description"] = "A multi-day heatwave stresses health and energy systems; green cover and service funding are raised.";
    s["duration_minutes"] = 1440;
    s["policies"] = Json{{"green_infrastructure", 0.35}, {"service_funding", 1.15}};
    s["scheduled_events"] = Json::array({
        Json{{"at_minute", 300}, {"type", "environment.weather_alert"},
             {"data", Json{{"message", "Excessive heat warning"}, {"level", 2}, {"duration_minutes", 600}}}},
        Json{{"at_minute", 360}, {"type", "environment.heatwave"},
             {"data", Json{{"duration_minutes", 480}, {"extra_c", 7.0}}}}});
  } else if (name == "austerity") {
    s["name"] = "Austerity";
    s["description"] = "Reduced service funding with lower income and property taxes.";
    s["policies"] = Json{{"service_funding", 0.75}, {"income_tax_rate", 0.15}, {"property_tax_rate", 0.009}};
  } else if (name == "transit-push") {
    s["name"] = "Transit Push";
    s["description"] = "High congestion charge funds a fare cut and expanded transit subsidy, then fares partially rebound.";
    s["policies"] = Json{{"congestion_charge", 12.0}, {"transit_fare", 1.0}, {"transit_subsidy", 0.9}};
    s["scheduled_events"] = Json::array({
        Json{{"at_minute", 720}, {"type", "policy.change"}, {"data", Json{{"name", "transit_fare"}, {"value", 1.5}}}},
        Json{{"at_minute", 720}, {"type", "policy.change"}, {"data", Json{{"name", "transit_subsidy"}, {"value", 0.75}}}}});
  } else if (name == "policy-sweep") {
    s["name"] = "Policy Sweep";
    s["description"] = "Cartesian sweep over congestion charge and transit subsidy; run with 'civitas sweep'.";
    s["sweep"] = Json{{"parameters", Json::array({
                          Json{{"name", "charge"}, {"path", "/policies/congestion_charge"}, {"values", Json::array({0.0, 5.0, 10.0})}},
                          Json{{"name", "subsidy"}, {"path", "/policies/transit_subsidy"}, {"values", Json::array({0.3, 0.7})}}})}};
  } else {
    diags.error("/template", "unknown scenario template '" + name + "' (available: baseline, green-shift, flood-response, heatwave, austerity, transit-push, policy-sweep)");
    return Json(nullptr);
  }
  return s;
}

} // namespace civitas::formats
