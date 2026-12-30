// Civitas command line interface.
// Hosts the deterministic engine, project/scenario formats, persistence and
// distributed worker commands. The CLI is the primary headless entry point.
#include "../common/sim_host.hpp"

#include "../../engine/core/hash.hpp"
#include "../../engine/core/json.hpp"
#include "../../engine/core/version.hpp"
#include "../../engine/persistence/persistence.hpp"
#include "../../formats/io.hpp"
#include "../../formats/result-schema/result_schema.hpp"
#include "../../compute/cpu/cpu_backend.hpp"
#include "../../distributed/transport/worker_server.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <thread>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <unistd.h>

namespace fs = std::filesystem;
using civitas::core::Json;
using civitas::core::SimTime;
using civitas::formats::Diagnostics;

namespace {

struct ParsedArgs {
  std::vector<std::string> positional;
  std::map<std::string, std::vector<std::string>> values;
  std::set<std::string> present;

  bool has(const std::string& name) const { return present.count(name) > 0; }
  bool flag(const std::string& name) const { return has(name); }
  std::string get(const std::string& name, const std::string& fallback = "") const {
    auto it = values.find(name);
    if (it == values.end() || it->second.empty()) return fallback;
    return it->second.back();
  }
  std::vector<std::string> getAll(const std::string& name) const {
    auto it = values.find(name);
    if (it == values.end()) return {};
    return it->second;
  }
};

ParsedArgs parseArgs(int argc, char** argv, int start) {
  static const std::set<std::string> boolFlags = {
      "help", "json", "quiet", "strict", "list", "no-checkpoints", "no-events", "force",
      "include-logs", "no-history", "from-checkpoint", "check", "version"};
  ParsedArgs a;
  for (int i = start; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "-h") { a.present.insert("help"); continue; }
    if (arg == "-p") arg = "--project";
    else if (arg == "-s") arg = "--scenario";
    else if (arg == "-o") arg = "--out";
    if (arg.rfind("--", 0) == 0) {
      std::string body = arg.substr(2);
      const auto eq = body.find('=');
      std::string name, value;
      bool hasEq = false;
      if (eq != std::string::npos) {
        name = body.substr(0, eq);
        value = body.substr(eq + 1);
        hasEq = true;
      } else {
        name = body;
      }
      a.present.insert(name);
      if (hasEq) {
        a.values[name].push_back(value);
      } else if (!boolFlags.count(name)) {
        if (i + 1 < argc && std::string(argv[i + 1]).rfind("--", 0) != 0) {
          a.values[name].push_back(argv[++i]);
        } else {
          a.values[name].push_back("");
        }
      }
      continue;
    }
    a.positional.push_back(arg);
  }
  return a;
}

std::string slugify(const std::string& input) {
  std::string out;
  bool lastDash = false;
  for (unsigned char c : input) {
    if (std::isalnum(c)) {
      out += static_cast<char>(std::tolower(c));
      lastDash = false;
    } else if (!lastDash && !out.empty()) {
      out += '-';
      lastDash = true;
    }
  }
  while (!out.empty() && out.back() == '-') out.pop_back();
  if (out.empty()) out = "item";
  if (out.size() > 60) out.resize(60);
  return out;
}

bool parseInt64(const std::string& s, std::int64_t& out) {
  if (s.empty()) return false;
  try {
    std::size_t pos = 0;
    long long v = std::stoll(s, &pos, 10);
    if (pos != s.size()) return false;
    out = v;
    return true;
  } catch (...) {
    return false;
  }
}

void printDiags(const Diagnostics& d, std::ostream& os) { os << d.format(); }

void printJson(const Json& j, std::ostream& os = std::cout) { os << j.dump(2) << "\n"; }

bool ensureWritableOutDir(const std::string& out, bool force, std::string& error) {
  std::error_code ec;
  if (!fs::exists(out, ec)) return true;
  if (!fs::is_directory(out, ec)) {
    error = "output path '" + out + "' exists and is not a directory";
    return false;
  }
  if (fs::is_empty(out, ec)) return true;
  if (!force) {
    error = "output directory '" + out + "' already exists and is not empty (use --force to overwrite)";
    return false;
  }
  // Remove only known run/export artifacts; refuse to recursively wipe unknown data.
  static const std::set<std::string> allowedFiles = {
      "manifest.json", "metrics.ndjson", "history.ndjson", "logs.ndjson", "result.json",
      "metrics.csv", "history-export.ndjson", "sweep-summary.json", "sweep-summary.csv"};
  static const std::set<std::string> allowedDirs = {"checkpoints"};
  for (const auto& entry : fs::directory_iterator(out, ec)) {
    const std::string name = entry.path().filename().string();
    if (allowedFiles.count(name) && entry.is_regular_file()) {
      fs::remove(entry.path(), ec);
    } else if (allowedDirs.count(name) && entry.is_directory()) {
      fs::remove_all(entry.path(), ec);
    } else {
      error = "output directory '" + out + "' contains unrelated entry '" + name + "'; refusing to overwrite";
      return false;
    }
  }
  return true;
}

void printRunSummary(const civitas::host::RunOutcome& out, const Json& manifest, bool quiet) {
  if (quiet) return;
  const Json* res = manifest.contains("result") ? &manifest.at("result") : nullptr;
  std::cout << "Run " << manifest.getString("run_id") << " completed\n";
  if (res) {
    std::cout << "  sim_time=" << res->getInt("final_sim_time", 0)
              << "  state_hash=" << res->getString("final_state_hash") << "\n"
              << "  metrics=" << res->getInt("metrics_samples", 0)
              << "  history=" << res->getInt("history_events", 0)
              << "  logs=" << res->getInt("log_records", 0)
              << "  checkpoints=" << res->getInt("checkpoints", 0) << "\n";
  }
  if (manifest.contains("compute") && manifest.at("compute").isObject()) {
    const Json& c = manifest.at("compute");
    std::cout << "  compute: requested=" << c.getString("requested_backend") << " active=" << c.getString("active_backend");
    if (c.getBool("fallback_used", false)) std::cout << " (fallback: " << c.getString("fallback_reason") << ")";
    std::cout << "\n";
  }
  if (out.latestMetrics.isObject()) {
    const Json& m = out.latestMetrics;
    std::cout << std::fixed << std::setprecision(4)
              << "  population=" << m.getDouble("population") << "  unemployment=" << m.getDouble("unemployment_rate")
              << "  gdp_annualized=" << m.getDouble("gdp_annualized") << "\n"
              << "  municipal_budget=" << m.getDouble("municipal_budget") << "  avg_happiness=" << m.getDouble("avg_happiness")
              << "  congestion=" << m.getDouble("congestion_ratio") << "\n"
              << "  transit_share=" << m.getDouble("mode_share_transit") << "  service_coverage=" << m.getDouble("service_coverage")
              << "  aqi=" << m.getDouble("aqi") << "  temperature_c=" << m.getDouble("avg_temperature_c") << "\n"
              << std::defaultfloat;
  }
  std::cout << "  output: " << out.outDir << "\n";
}

civitas::host::RunOptions buildRunOptions(const ParsedArgs& a, std::string& error) {
  civitas::host::RunOptions o;
  o.outDir = a.get("out");
  std::int64_t v = 0;
  if (a.has("seed")) {
    if (!parseInt64(a.get("seed"), v) || v < 0) {
      error = "--seed expects a non-negative integer";
      return o;
    }
    o.hasSeed = true;
    o.seed = static_cast<std::uint64_t>(v);
  }
  if (a.has("end-minute")) {
    if (!parseInt64(a.get("end-minute"), v) || v < 0) {
      error = "--end-minute expects a non-negative integer";
      return o;
    }
    o.hasEndMinute = true;
    o.endMinute = v;
  }
  if (a.has("duration-minutes")) {
    if (!parseInt64(a.get("duration-minutes"), v) || v < 1) {
      error = "--duration-minutes expects a positive integer";
      return o;
    }
    o.hasEndMinute = true;
    o.endMinute = v;
  }
  if (a.has("backend")) {
    o.hasBackend = true;
    o.backend = a.get("backend");
  }
  if (a.has("metric-every")) {
    if (!parseInt64(a.get("metric-every"), v) || v < 1) {
      error = "--metric-every expects a positive integer";
      return o;
    }
    o.hasMetricEvery = true;
    o.metricEvery = v;
  }
  if (a.has("snapshot-every")) {
    if (!parseInt64(a.get("snapshot-every"), v) || v < 0) {
      error = "--snapshot-every expects a non-negative integer";
      return o;
    }
    o.hasSnapshotEvery = true;
    o.snapshotEvery = v;
  }
  if (a.flag("no-checkpoints")) o.disableCheckpoints = true;
  if (a.flag("no-events")) o.recordEvents = false;
  o.pluginDirs = a.getAll("plugin-dir");
  return o;
}

void printHelp(std::ostream& os) {
  os << "civitas " << civitas::core::kEngineVersion << " - deterministic city simulation platform\n\n"
     << "Usage: civitas <command> [options]\n\n"
     << "Core commands:\n"
     << "  validate <project.json> [--scenario s.json] [--json] [--strict]\n"
     << "      Validate and compile a city project (and optional scenario).\n"
     << "  run --project p.json [--scenario s.json] [--out DIR]\n"
     << "      [--seed N] [--end-minute N] [--backend cpu|cuda|hybrid]\n"
     << "      [--metric-every N] [--snapshot-every N] [--plugin-dir DIR]\n"
     << "      [--no-checkpoints] [--no-events] [--force] [--quiet] [--json]\n"
     << "      Run a city headlessly, writing metrics/history/logs/checkpoints.\n"
     << "  resume <run-dir> [--out DIR] [--end-minute N] [--backend B]\n"
     << "      [--checkpoint FILE] [--plugin-dir DIR] [--force] [--quiet] [--json]\n"
     << "      Resume a run from its latest checkpoint (or extend the horizon).\n"
     << "  replay <run-dir> [--from-checkpoint [FILE]] [--json]\n"
     << "      Re-simulate from recorded project+scenario+seed+config and compare\n"
     << "      every metric sample and domain event; report the first divergence.\n"
     << "  branch <run-dir> --out DIR [--at MINUTE | --checkpoint FILE]\n"
     << "      [--end-minute N | --extend-minutes N] [--scenario s.json]\n"
     << "      [--set-policy name=value]... [--schedule-event JSON]...\n"
     << "      [--plugin-dir DIR] [--force] [--quiet] [--json]\n"
     << "      Fork a checkpoint into a new run with policy/event modifications.\n"
     << "  compare <run-dir-a> <run-dir-b> [--no-history] [--json]\n"
     << "      Compare two runs and report the first divergence or state hashes.\n"
     << "  inspect <run-dir> [--entity ID] [--location x,y] [--at MINUTE]\n"
     << "      [--metrics] [--events] [--logs] [--json]\n"
     << "      Inspect state restored from the latest checkpoint.\n"
     << "  export <run-dir> [--format result|csv|history] [--out FILE]\n"
     << "      [--include-logs] [--fields a,b,c]\n"
     << "      Export civitas.result/v1 JSON, metrics CSV or history NDJSON.\n"
     << "  verify-determinism --project p.json [--scenario s.json] [--runs N]\n"
     << "      [--out-dir DIR] [--seed N] [--end-minute N] [--backend B] [--json]\n"
     << "      Re-run and compare outputs for bit-exact determinism.\n"
     << "  sweep --project p.json --scenario s.json --out DIR [--force] [--json]\n"
     << "      Expand a scenario parameter sweep and run every variant.\n\n"
     << "Authoring commands:\n"
     << "  template <name> [--out FILE]       Write a city project template.\n"
     << "  template --list                    List city templates.\n"
     << "  scenario-template <name> [--out FILE]\n"
     << "  scenario-template --list           List scenario templates.\n"
     << "  migrate <file> [--type city|scenario] [--out FILE] [--check]\n"
     << "      Migrate older city/scenario schemas to the current version.\n\n"
     << "Distributed commands:\n"
     << "  worker --listen PORT [--bind ADDR] [--backend B] [--name NAME]\n"
     << "      Start a deterministic compute worker for distributed runs.\n"
     << "  distributed-run --project p.json [--scenario s.json] --workers h:p[,h:p]\n"
     << "      [--out DIR] [--seed N] [--end-minute N] [--plugin-dir DIR]\n"
     << "      [--visible] [--force] [--quiet] [--json]\n"
     << "      Run the simulation using region-partitioned compute offload.\n\n"
     << "Other:\n"
     << "  version [--json]                   Print version and available backends.\n"
     << "  help                               Show this help.\n";
}

// ---------------------------------------------------------------------------
// Authoring / validation commands

int cmdVersion(const ParsedArgs& a) {
  Json o = Json::object();
  o["engine"] = Json{{"name", std::string(civitas::core::kEngineName)}, {"version", std::string(civitas::core::kEngineVersion)},
                     {"state_format_version", civitas::core::kStateFormatVersion}};
  o["schemas"] = Json{{"city", std::string(civitas::core::kProjectSchemaV1)},
                      {"scenario", std::string(civitas::core::kScenarioSchemaV1)},
                      {"result", std::string(civitas::core::kResultSchemaV1)},
                      {"checkpoint", std::string(civitas::core::kCheckpointSchemaV1)},
                      {"run", std::string(civitas::core::kRunManifestSchemaV1)}};
  o["compute_backends_available"] = civitas::compute::availableBackends();
  o["compute_backends_supported"] = Json::array({"cpu", "cuda", "hybrid"});
  o["size_of_sim_time"] = static_cast<std::int64_t>(sizeof(SimTime));
  if (a.flag("json")) {
    printJson(o);
  } else {
    std::cout << "civitas " << civitas::core::kEngineVersion << "\n"
              << "  engine: " << civitas::core::kEngineName << " " << civitas::core::kEngineVersion
              << " (state format v" << civitas::core::kStateFormatVersion << ")\n"
              << "  schemas: " << civitas::core::kProjectSchemaV1 << ", " << civitas::core::kScenarioSchemaV1 << ", "
              << civitas::core::kResultSchemaV1 << ", " << civitas::core::kCheckpointSchemaV1 << ", "
              << civitas::core::kRunManifestSchemaV1 << "\n"
              << "  backends available: " << civitas::compute::availableBackends() << "\n";
  }
  return 0;
}

int cmdValidate(const ParsedArgs& a) {
  if (a.positional.empty()) {
    std::cerr << "validate: project path required\n";
    return 2;
  }
  civitas::host::ProjectBundle bundle;
  Diagnostics diags;
  bool ok = civitas::host::loadProjectBundle(a.positional[0], a.get("scenario"), bundle, diags);
  bool strictFail = a.flag("strict") && diags.hasWarnings();
  if (a.flag("json")) {
    Json o = Json::object();
    o["valid"] = ok && !diags.hasErrors();
    o["diagnostics"] = diags.toJson();
    if (ok) {
      const auto& c = bundle.city;
      o["project"] = Json{{"name", c.name}, {"description", c.description}, {"seed", c.seed},
                          {"start_datetime", c.start_datetime}, {"start_minute_of_day", c.start_minute_of_day},
                          {"default_end_minute", c.default_end_minute}, {"metric_every_minutes", c.metric_every_minutes},
                          {"snapshot_every_minutes", c.snapshot_every_minutes}, {"default_backend", c.default_backend},
                          {"scenario_name", bundle.scenarioName}};
      o["compiled"] = Json{{"parcels", static_cast<std::int64_t>(c.world.parcels.size())},
                           {"buildings", static_cast<std::int64_t>(c.world.buildings.size())},
                           {"nodes", static_cast<std::int64_t>(c.world.nodes.size())},
                           {"edges", static_cast<std::int64_t>(c.world.edges.size())},
                           {"transit_lines", static_cast<std::int64_t>(c.world.transit_lines.size())},
                           {"services", static_cast<std::int64_t>(c.world.service_defs.size())},
                           {"policies", static_cast<std::int64_t>(c.world.policy_defs.size())},
                           {"scheduled_events", static_cast<std::int64_t>(c.scheduled.size())},
                           {"plugins", static_cast<std::int64_t>(bundle.effectiveProject.contains("plugins") && bundle.effectiveProject.at("plugins").isArray() ? bundle.effectiveProject.at("plugins").size() : 0)}};
    }
    printJson(o);
  } else {
    printDiags(diags, diags.hasErrors() ? std::cerr : std::cout);
    if (ok) {
      std::cout << "OK: " << bundle.city.name;
      if (!bundle.scenarioName.empty()) std::cout << " / " << bundle.scenarioName;
      std::cout << " (" << bundle.city.world.parcels.size() << " parcels, " << bundle.city.world.nodes.size()
                << " nodes, " << bundle.city.world.edges.size() << " edges, " << bundle.city.world.service_defs.size()
                << " services, " << bundle.city.scheduled.size() << " scheduled events)\n";
    } else {
      std::cout << "INVALID: " << diags.errorCount() << " error(s)\n";
    }
  }
  if (!ok) return 1;
  return strictFail ? 2 : 0;
}

int cmdTemplate(const ParsedArgs& a) {
  if (a.flag("list")) {
    for (const auto& n : civitas::formats::cityTemplateNames()) std::cout << n << "\n";
    return 0;
  }
  const std::string name = a.positional.empty() ? "gridtown" : a.positional[0];
  Diagnostics diags;
  Json project = civitas::formats::cityTemplateJson(name, diags);
  if (diags.hasErrors()) {
    printDiags(diags, std::cerr);
    return 2;
  }
  if (a.has("out")) {
    std::string err;
    if (!civitas::formats::writeTextFile(a.get("out"), project.dump(2) + "\n", &err)) {
      std::cerr << "template: " << err << "\n";
      return 2;
    }
    std::cout << "Wrote template '" << name << "' to " << a.get("out") << "\n";
  } else {
    printJson(project);
  }
  return 0;
}

int cmdScenarioTemplate(const ParsedArgs& a) {
  if (a.flag("list")) {
    for (const auto& n : civitas::formats::scenarioTemplateNames()) std::cout << n << "\n";
    return 0;
  }
  const std::string name = a.positional.empty() ? "baseline" : a.positional[0];
  Diagnostics diags;
  Json sc = civitas::formats::scenarioTemplateJson(name, diags);
  if (diags.hasErrors()) {
    printDiags(diags, std::cerr);
    return 2;
  }
  if (a.has("out")) {
    std::string err;
    if (!civitas::formats::writeTextFile(a.get("out"), sc.dump(2) + "\n", &err)) {
      std::cerr << "scenario-template: " << err << "\n";
      return 2;
    }
    std::cout << "Wrote scenario template '" << name << "' to " << a.get("out") << "\n";
  } else {
    printJson(sc);
  }
  return 0;
}

int cmdMigrate(const ParsedArgs& a) {
  if (a.positional.empty()) {
    std::cerr << "migrate: input file required\n";
    return 2;
  }
  Diagnostics diags;
  Json doc;
  if (!civitas::formats::readJsonFile(a.positional[0], doc, diags)) {
    printDiags(diags, std::cerr);
    return 1;
  }
  std::string type = a.get("type", "auto");
  if (type == "auto") {
    const std::string schema = doc.isObject() ? doc.getString("schema") : "";
    if (schema.rfind("civitas.city/", 0) == 0) type = "city";
    else if (schema.rfind("civitas.scenario/", 0) == 0) type = "scenario";
    else {
      std::cerr << "migrate: cannot detect document type from schema '" << schema << "' (use --type city|scenario)\n";
      return 2;
    }
  }
  bool ok = false;
  bool migrated = false;
  if (type == "city") {
    const std::size_t before = diags.items.size();
    ok = civitas::formats::migrateCityJson(doc, diags);
    for (std::size_t i = before; i < diags.items.size(); ++i)
      if (diags.items[i].severity == "info" && diags.items[i].message.find("migrated") != std::string::npos) migrated = true;
  } else if (type == "scenario") {
    const std::size_t before = diags.items.size();
    ok = civitas::formats::migrateScenarioJson(doc, diags);
    for (std::size_t i = before; i < diags.items.size(); ++i)
      if (diags.items[i].severity == "info" && diags.items[i].message.find("migrated") != std::string::npos) migrated = true;
  } else {
    std::cerr << "migrate: --type must be city, scenario or auto\n";
    return 2;
  }
  printDiags(diags, std::cerr);
  if (!ok) return 1;
  if (a.flag("check")) {
    std::cout << (migrated ? "MIGRATION NEEDED\n" : "UP TO DATE\n");
    return migrated ? 1 : 0;
  }
  const std::string text = doc.dump(2) + "\n";
  if (a.has("out")) {
    std::string err;
    if (!civitas::formats::writeTextFile(a.get("out"), text, &err)) {
      std::cerr << "migrate: " << err << "\n";
      return 2;
    }
    std::cout << "Wrote migrated " << type << " to " << a.get("out") << "\n";
  } else {
    std::cout << text;
  }
  return 0;
}

// ---------------------------------------------------------------------------
// Run lifecycle commands

int cmdRun(const ParsedArgs& a) {
  if (!a.has("project")) {
    std::cerr << "run: --project <file> is required\n";
    return 2;
  }
  std::string optErr;
  civitas::host::RunOptions opts = buildRunOptions(a, optErr);
  if (!optErr.empty()) {
    std::cerr << "run: " << optErr << "\n";
    return 2;
  }
  if (opts.outDir.empty()) opts.outDir = "run-output";
  civitas::host::ProjectBundle bundle;
  Diagnostics diags;
  if (!civitas::host::loadProjectBundle(a.get("project"), a.get("scenario"), bundle, diags)) {
    printDiags(diags, std::cerr);
    return 2;
  }
  if (diags.hasWarnings()) printDiags(diags, std::cerr);
  std::string err;
  if (!ensureWritableOutDir(opts.outDir, a.flag("force"), err)) {
    std::cerr << "run: " << err << "\n";
    return 2;
  }
  civitas::host::RunOutcome out;
  if (!civitas::host::runProject(bundle, opts, out)) {
    std::cerr << "run: " << out.error << "\n";
    return out.exitCode;
  }
  if (a.flag("json")) {
    Json doc = out.manifest;
    doc["latest_metrics"] = out.latestMetrics;
    printJson(doc);
  } else {
    printRunSummary(out, out.manifest, a.flag("quiet"));
  }
  return 0;
}

int cmdResume(const ParsedArgs& a) {
  if (a.positional.empty()) {
    std::cerr << "resume: run directory required\n";
    return 2;
  }
  std::string optErr;
  civitas::host::RunOptions opts = buildRunOptions(a, optErr);
  if (!optErr.empty()) {
    std::cerr << "resume: " << optErr << "\n";
    return 2;
  }
  const std::string runDir = a.positional[0];
  const std::string outOverride = a.get("out");
  if (!outOverride.empty() && outOverride != runDir) {
    std::string err;
    if (!ensureWritableOutDir(outOverride, a.flag("force"), err)) {
      std::cerr << "resume: " << err << "\n";
      return 2;
    }
  }
  civitas::host::RunOutcome out;
  if (!civitas::host::resumeRun(runDir, outOverride, opts, out, a.get("checkpoint"))) {
    std::cerr << "resume: " << out.error << "\n";
    return out.exitCode;
  }
  if (a.flag("json")) {
    Json doc = out.manifest;
    doc["latest_metrics"] = out.latestMetrics;
    printJson(doc);
  } else {
    printRunSummary(out, out.manifest, a.flag("quiet"));
  }
  return 0;
}

int cmdReplay(const ParsedArgs& a) {
  if (a.positional.empty()) {
    std::cerr << "replay: run directory required\n";
    return 2;
  }
  const std::string runDir = a.positional[0];
  const bool fromCheckpoint = a.flag("from-checkpoint");
  Json report;
  std::string error;
  bool ok = false;
  if (fromCheckpoint) {
    std::string cpPath;
    if (a.has("checkpoint")) cpPath = a.get("checkpoint");
    else if (a.positional.size() > 1) cpPath = a.positional[1];
    ok = civitas::host::replayFromCheckpoint(runDir, cpPath, report, error);
  } else {
    ok = civitas::host::replayRun(runDir, report, error);
  }
  report["mode"] = fromCheckpoint ? "checkpoint" : "full";
  report["ok"] = ok;
  if (a.flag("json")) {
    printJson(report);
  } else if (ok) {
    std::string shownHash = report.getString("left_state_hash");
    if (shownHash.empty()) shownHash = report.getString("final_state_hash");
    if (shownHash.empty()) shownHash = report.getString("right_state_hash");
    std::cout << "REPLAY PASS: " << (fromCheckpoint ? "checkpoint replay" : "full re-simulation")
              << " matched every metric sample and domain event for " << runDir << "\n";
    if (!shownHash.empty()) std::cout << "  state_hash=" << shownHash << "\n";
  } else {
    std::cout << "REPLAY FAIL: " << error << "\n";
  }
  return ok ? 0 : 1;
}

bool parseScheduleEventArg(const std::string& text, Json& eventOut, std::string& error) {
  std::string payload = text;
  if (!payload.empty() && payload[0] == '@') {
    std::string fileErr;
    if (!civitas::formats::readTextFile(payload.substr(1), payload, &fileErr)) {
      error = fileErr;
      return false;
    }
  }
  auto parsed = Json::tryParse(payload);
  if (!parsed.ok) {
    error = "invalid JSON in --schedule-event: " + parsed.error;
    return false;
  }
  if (!parsed.value.isObject()) {
    error = "--schedule-event expects a JSON object {at_minute, type, data, priority?}";
    return false;
  }
  if (!parsed.value.contains("type") || !parsed.value.at("type").isString()) {
    error = "--schedule-event requires string 'type'";
    return false;
  }
  if (!parsed.value.contains("at_minute") || !parsed.value.at("at_minute").isNumber()) {
    error = "--schedule-event requires integer 'at_minute'";
    return false;
  }
  eventOut = parsed.value;
  return true;
}

int cmdBranch(const ParsedArgs& a) {
  if (a.positional.empty()) {
    std::cerr << "branch: parent run directory required\n";
    return 2;
  }
  civitas::host::BranchOptions bo;
  bo.outDir = a.get("out");
  if (bo.outDir.empty()) {
    std::cerr << "branch: --out <dir> is required\n";
    return 2;
  }
  std::string err;
  civitas::host::RunOptions ropts = buildRunOptions(a, err);
  if (!err.empty()) {
    std::cerr << "branch: " << err << "\n";
    return 2;
  }
  if (ropts.hasSeed) {
    std::cerr << "branch: cannot change the seed when branching from a checkpoint\n";
    return 2;
  }
  bo.checkpointPath = a.get("checkpoint");
  if (a.has("at")) {
    if (!parseInt64(a.get("at"), bo.atMinute) || bo.atMinute < 0) {
      std::cerr << "branch: --at expects a non-negative integer minute\n";
      return 2;
    }
    bo.hasAtMinute = true;
  }
  if (ropts.hasEndMinute) {
    bo.hasEndMinute = true;
    bo.endMinute = ropts.endMinute;
  }
  if (a.has("extend-minutes")) {
    if (!parseInt64(a.get("extend-minutes"), bo.extendMinutes) || bo.extendMinutes < 0) {
      std::cerr << "branch: --extend-minutes expects a non-negative integer\n";
      return 2;
    }
    bo.hasExtendMinutes = true;
  }
  bo.pluginDirs = ropts.pluginDirs;
  // --set-policy name=value
  for (const auto& kv : a.getAll("set-policy")) {
    const auto eq = kv.find('=');
    if (eq == std::string::npos) {
      std::cerr << "branch: --set-policy expects name=value (got '" << kv << "')\n";
      return 2;
    }
    const std::string name = kv.substr(0, eq);
    const std::string val = kv.substr(eq + 1);
    auto parsed = Json::tryParse(val);
    if (!parsed.ok || !parsed.value.isNumber()) {
      std::cerr << "branch: --set-policy value for '" << name << "' must be a number\n";
      return 2;
    }
    bo.policyChanges[name] = parsed.value;
  }
  // --schedule-event JSON
  for (const auto& evText : a.getAll("schedule-event")) {
    Json ev;
    if (!parseScheduleEventArg(evText, ev, err)) {
      std::cerr << "branch: " << err << "\n";
      return 2;
    }
    bo.scheduledEvents.push_back(ev);
  }
  // --scenario file: only policies, scheduled_events and simple overrides are
  // applicable when resuming from a checkpoint; world configuration is fixed.
  if (!a.get("scenario").empty()) {
    Diagnostics diags;
    Json sc;
    if (!civitas::formats::readJsonFile(a.get("scenario"), sc, diags, "/scenario")) {
      printDiags(diags, std::cerr);
      return 2;
    }
    if (!civitas::formats::migrateScenarioJson(sc, diags)) {
      printDiags(diags, std::cerr);
      return 2;
    }
    civitas::formats::ScenarioSpec spec;
    if (!civitas::formats::parseScenarioJson(sc, spec, diags)) {
      printDiags(diags, std::cerr);
      return 2;
    }
    for (const char* key : {"seed", "duration_minutes", "end_minute", "start_minute_of_day", "backend",
                            "metric_every_minutes", "snapshot_every_minutes", "run", "cadence", "world", "climate",
                            "parcels", "services", "service_overrides", "plugins"}) {
      if (sc.contains(key)) {
        std::cerr << "branch: scenario field '" << key
                  << "' cannot be applied when branching from a checkpoint (only policies and scheduled_events are mutable at branch time)\n";
        return 2;
      }
    }
    if (sc.contains("policies")) {
      for (const auto& [k, v] : sc.at("policies").asObject()) bo.policyChanges[k] = v;
    }
    if (sc.contains("scheduled_events")) {
      for (const auto& ev : sc.at("scheduled_events").asArray()) bo.scheduledEvents.push_back(ev);
    }
    for (const auto& op : spec.overrides) {
      const std::string opName = op.getString("op");
      const std::string path = op.getString("path");
      if (path.rfind("/policies/", 0) == 0 && op.contains("value") && op.at("value").isNumber() &&
          (opName == "set" || opName == "replace" || opName == "add" || opName == "merge")) {
        bo.policyChanges[path.substr(10)] = op.at("value");
      } else if ((path == "/scheduled_events" || path == "/scheduled_events/-") && opName == "append" && op.contains("value")) {
        if (op.at("value").isArray()) {
          for (const auto& ev : op.at("value").asArray()) bo.scheduledEvents.push_back(ev);
        } else {
          bo.scheduledEvents.push_back(op.at("value"));
        }
      } else {
        std::cerr << "branch: override op '" << opName << "' at '" << path
                  << "' is not applicable at branch time (only /policies/<name> assignments and /scheduled_events appends)\n";
        return 2;
      }
    }
    bo.scenarioName = spec.name;
    bo.scenarioJson = sc;
  }
  std::string outErr;
  if (!ensureWritableOutDir(bo.outDir, a.flag("force"), outErr)) {
    std::cerr << "branch: " << outErr << "\n";
    return 2;
  }
  if (fs::exists(bo.outDir) && fs::equivalent(fs::path(bo.outDir), fs::path(a.positional[0]))) {
    std::cerr << "branch: output directory must differ from the parent run directory\n";
    return 2;
  }
  civitas::host::RunOutcome out;
  if (!civitas::host::branchRun(a.positional[0], bo, out)) {
    std::cerr << "branch: " << out.error << "\n";
    return out.exitCode;
  }
  if (a.flag("json")) {
    Json doc = out.manifest;
    doc["latest_metrics"] = out.latestMetrics;
    printJson(doc);
  } else {
    printRunSummary(out, out.manifest, a.flag("quiet"));
  }
  return 0;
}

int cmdCompare(const ParsedArgs& a) {
  if (a.positional.size() < 2) {
    std::cerr << "compare: two run directories required\n";
    return 2;
  }
  civitas::persistence::RunComparison cmp =
      civitas::persistence::compareRuns(a.positional[0], a.positional[1], !a.flag("no-history"));
  Json report = cmp.toJson();
  report["left"] = a.positional[0];
  report["right"] = a.positional[1];
  if (a.flag("json")) {
    printJson(report);
  } else if (cmp.identical) {
    std::cout << "IDENTICAL: " << cmp.metricsCompared << " metric samples and " << cmp.historyCompared
              << " domain events match\n  state_hash=" << cmp.leftStateHash << "\n";
  } else {
    std::cout << "DIVERGED: " << cmp.first.describe() << "\n";
    if (!cmp.leftStateHash.empty() || !cmp.rightStateHash.empty()) {
      std::cout << "  left_state_hash=" << cmp.leftStateHash << "\n  right_state_hash=" << cmp.rightStateHash << "\n";
    }
  }
  return cmp.identical ? 0 : 1;
}

int cmdExport(const ParsedArgs& a) {
  if (a.positional.empty()) {
    std::cerr << "export: run directory required\n";
    return 2;
  }
  const std::string runDir = a.positional[0];
  const std::string format = a.get("format", "result");
  Diagnostics diags;
  bool ok = false;
  std::string outPath = a.get("out");
  if (format == "result") {
    if (outPath.empty()) outPath = (fs::path(runDir) / "result.json").string();
    ok = civitas::formats::exportResultJson(runDir, outPath, diags, true, a.flag("include-logs"));
  } else if (format == "csv") {
    if (outPath.empty()) outPath = (fs::path(runDir) / "metrics.csv").string();
    std::vector<std::string> fields;
    if (a.has("fields")) {
      std::stringstream ss(a.get("fields"));
      std::string item;
      while (std::getline(ss, item, ','))
        if (!item.empty()) fields.push_back(item);
    }
    ok = civitas::formats::exportMetricsCsv(runDir, outPath, diags, fields);
  } else if (format == "history") {
    if (outPath.empty()) outPath = (fs::path(runDir) / "history-export.ndjson").string();
    ok = civitas::formats::exportHistoryNdjson(runDir, outPath, diags);
  } else {
    std::cerr << "export: --format must be result, csv or history\n";
    return 2;
  }
  if (!ok) {
    printDiags(diags, std::cerr);
    return 1;
  }
  if (a.flag("json")) printJson(Json{{"exported", true}, {"format", format}, {"output", outPath}});
  else std::cout << "Exported " << format << " to " << outPath << "\n";
  return 0;
}

int cmdInspect(const ParsedArgs& a) {
  if (a.positional.empty()) {
    std::cerr << "inspect: run directory required\n";
    return 2;
  }
  const std::string runDir = a.positional[0];
  Json snapshot;
  std::string loadedPath, err;
  if (!civitas::persistence::loadLatestCheckpoint(runDir, snapshot, &loadedPath, &err)) {
    std::cerr << "inspect: " << err << "\n";
    return 2;
  }
  auto backend = civitas::compute::makeCpuBackend("cpu");
  civitas::core::Simulation sim;
  if (!sim.restore(snapshot, *backend, nullptr, &err)) {
    std::cerr << "inspect: " << err << "\n";
    return 2;
  }
  Json doc = Json::object();
  doc["checkpoint"] = loadedPath;
  doc["sim_time"] = sim.now();
  doc["state_hash"] = sim.stateHash();
  bool specific = false;
  if (a.has("entity")) {
    std::int64_t id = 0;
    if (!parseInt64(a.get("entity"), id) || id < 0) {
      std::cerr << "inspect: --entity expects a non-negative integer id\n";
      return 2;
    }
    if (a.has("at")) {
      std::int64_t at = 0;
      if (!parseInt64(a.get("at"), at) || at < 0) {
        std::cerr << "inspect: --at expects a non-negative integer minute\n";
        return 2;
      }
      doc["entity_at_time"] = sim.inspectEntityAt(static_cast<civitas::world::EntityId>(id), at);
    } else {
      doc["entity"] = sim.inspectEntity(static_cast<civitas::world::EntityId>(id));
    }
    specific = true;
  }
  if (a.has("location")) {
    const std::string loc = a.get("location");
    const auto comma = loc.find(',');
    double x = 0.0, y = 0.0;
    try {
      if (comma == std::string::npos) throw std::runtime_error("bad");
      x = std::stod(loc.substr(0, comma));
      y = std::stod(loc.substr(comma + 1));
    } catch (...) {
      std::cerr << "inspect: --location expects x,y in metres\n";
      return 2;
    }
    doc["location"] = sim.inspectLocation(x, y);
    specific = true;
  }
  if (a.flag("metrics") || !specific) doc["latest_metrics"] = sim.latestMetrics();
  if (a.flag("events")) doc["history"] = sim.historyJson();
  if (a.flag("logs")) doc["logs"] = sim.logsJson();
  if (a.flag("json")) {
    doc["metadata"] = sim.runMetadata();
    printJson(doc);
  } else {
    if (a.has("entity") || a.has("location")) {
      printJson(doc);
    } else {
      const Json& m = doc.at("latest_metrics");
      std::cout << "Run checkpoint: " << loadedPath << "  sim_time=" << sim.now() << "  state_hash=" << doc.getString("state_hash") << "\n";
      std::cout << std::fixed << std::setprecision(4)
                << "  population=" << m.getDouble("population") << "  households=" << m.getDouble("households")
                << "  unemployment=" << m.getDouble("unemployment_rate") << "  avg_happiness=" << m.getDouble("avg_happiness") << "\n"
                << "  gdp_annualized=" << m.getDouble("gdp_annualized") << "  municipal_budget=" << m.getDouble("municipal_budget")
                << "  congestion=" << m.getDouble("congestion_ratio") << "  transit_share=" << m.getDouble("mode_share_transit") << "\n"
                << "  service_coverage=" << m.getDouble("service_coverage") << "  aqi=" << m.getDouble("aqi")
                << "  temperature_c=" << m.getDouble("avg_temperature_c") << "  flooded_parcels=" << m.getInt("flooded_parcels") << "\n"
                << std::defaultfloat;
    }
  }
  return 0;
}

int cmdVerifyDeterminism(const ParsedArgs& a) {
  if (!a.has("project")) {
    std::cerr << "verify-determinism: --project <file> is required\n";
    return 2;
  }
  std::string err;
  civitas::host::RunOptions baseOpts = buildRunOptions(a, err);
  if (!err.empty()) {
    std::cerr << "verify-determinism: " << err << "\n";
    return 2;
  }
  std::int64_t runCount = 2;
  if (a.has("runs") && (!parseInt64(a.get("runs"), runCount) || runCount < 2 || runCount > 20)) {
    std::cerr << "verify-determinism: --runs expects an integer within [2, 20]\n";
    return 2;
  }
  civitas::host::ProjectBundle bundle;
  Diagnostics diags;
  if (!civitas::host::loadProjectBundle(a.get("project"), a.get("scenario"), bundle, diags)) {
    printDiags(diags, std::cerr);
    return 2;
  }
  std::error_code ec;
  fs::path root = a.has("out-dir") ? fs::path(a.get("out-dir"))
                                    : fs::temp_directory_path(ec) / ("civitas-verify-" + std::to_string(static_cast<long long>(::getpid())));
  if (a.flag("force")) fs::remove_all(root, ec);
  fs::create_directories(root, ec);
  Json report = Json::object();
  report["runs"] = runCount;
  report["engine_version"] = std::string(civitas::core::kEngineVersion);
  report["project"] = bundle.city.name;
  report["scenario"] = bundle.scenarioName;
  Json details = Json::array();
  bool allIdentical = true;
  Json firstDivergence = Json(nullptr);
  std::string firstHash;
  for (std::int64_t i = 0; i < runCount; ++i) {
    civitas::host::RunOptions opts = baseOpts;
    opts.outDir = (root / ("run-" + std::to_string(i))).string();
    fs::remove_all(opts.outDir, ec);
    civitas::host::RunOutcome out;
    Json entry = Json::object();
    entry["index"] = i;
    entry["dir"] = opts.outDir;
    if (!civitas::host::runProject(bundle, opts, out)) {
      allIdentical = false;
      entry["ok"] = false;
      entry["error"] = out.error;
      details.push_back(entry);
      break;
    }
    const std::string hash = out.manifest.contains("result") ? out.manifest.at("result").getString("final_state_hash") : "";
    entry["ok"] = true;
    entry["final_state_hash"] = hash;
    entry["seed"] = out.manifest.getInt("seed", 0);
    if (i == 0) {
      firstHash = hash;
      entry["identical_to_first"] = true;
    } else {
      civitas::persistence::RunComparison cmp = civitas::persistence::compareRuns((root / "run-0").string(), opts.outDir, true);
      entry["identical_to_first"] = cmp.identical;
      entry["divergence"] = cmp.first.toJson();
      if (!cmp.identical) {
        allIdentical = false;
        if (firstDivergence.isNull()) firstDivergence = cmp.first.toJson();
      }
    }
    details.push_back(entry);
  }
  report["identical"] = allIdentical;
  report["first_state_hash"] = firstHash;
  report["first_divergence"] = firstDivergence;
  report["run_details"] = details;
  if (!a.has("out-dir")) fs::remove_all(root, ec);
  if (a.flag("json")) {
    printJson(report);
  } else if (allIdentical) {
    std::cout << "DETERMINISTIC: " << runCount << " runs produced identical metrics and history\n"
              << "  state_hash=" << firstHash << "\n";
  } else {
    std::cout << "NON-DETERMINISTIC: outputs differ between runs\n";
    if (!firstDivergence.isNull()) std::cout << "  first divergence: " << firstDivergence.getString("description") << "\n";
  }
  return allIdentical ? 0 : 1;
}

int cmdSweep(const ParsedArgs& a) {
  if (!a.has("project") || !a.has("scenario")) {
    std::cerr << "sweep: --project and --scenario are required\n";
    return 2;
  }
  std::string err;
  civitas::host::RunOptions baseOpts = buildRunOptions(a, err);
  if (!err.empty()) {
    std::cerr << "sweep: " << err << "\n";
    return 2;
  }
  Diagnostics diags;
  Json projectJson, scenarioJson;
  if (!civitas::formats::readJsonFile(a.get("project"), projectJson, diags, "/project") ||
      !civitas::formats::readJsonFile(a.get("scenario"), scenarioJson, diags, "/scenario")) {
    printDiags(diags, std::cerr);
    return 2;
  }
  if (!civitas::formats::migrateScenarioJson(scenarioJson, diags)) {
    printDiags(diags, std::cerr);
    return 2;
  }
  civitas::formats::ScenarioSpec spec;
  if (!civitas::formats::parseScenarioJson(scenarioJson, spec, diags)) {
    printDiags(diags, std::cerr);
    return 2;
  }
  std::vector<civitas::formats::SweepVariant> variants = civitas::formats::expandSweep(spec, diags);
  if (diags.hasErrors() || variants.empty()) {
    printDiags(diags, std::cerr);
    return 2;
  }
  const std::string rootOut = a.get("out", "sweep-output");
  std::error_code ec;
  if (fs::exists(rootOut, ec) && !fs::is_empty(rootOut, ec)) {
    if (!a.flag("force")) {
      std::cerr << "sweep: output directory '" << rootOut << "' already exists and is not empty (use --force to overwrite)\n";
      return 2;
    }
    // Remove only previous variant-* directories and sweep summaries.
    for (const auto& entry : fs::directory_iterator(rootOut, ec)) {
      const std::string name = entry.path().filename().string();
      if (name.rfind("variant-", 0) == 0 && entry.is_directory()) fs::remove_all(entry.path(), ec);
      else if ((name == "sweep-summary.json" || name == "sweep-summary.csv") && entry.is_regular_file()) fs::remove(entry.path(), ec);
    }
  }
  fs::create_directories(rootOut, ec);
  Json summary = Json::object();
  summary["engine_version"] = std::string(civitas::core::kEngineVersion);
  summary["scenario"] = spec.name;
  summary["project"] = projectJson.getString("name");
  summary["variant_count"] = static_cast<std::int64_t>(variants.size());
  Json entries = Json::array();
  std::ostringstream csv;
  csv << "index,variant,dir,status,population,unemployment_rate,gdp_annualized,municipal_budget,avg_happiness,"
         "congestion_ratio,mode_share_transit,service_coverage,aqi,total_emissions_tco2e,final_state_hash,error\n";
  bool anyFailed = false;
  auto csvEscape = [](const std::string& s) {
    if (s.find_first_of(",\"\n\r") == std::string::npos) return s;
    std::string o = "\"";
    for (char c : s) { if (c == '"') o += "\"\""; else o += c; }
    return o + "\"";
  };
  for (std::size_t i = 0; i < variants.size(); ++i) {
    const auto& var = variants[i];
    char idx[24]; // %03zu: up to 20 digits for size_t + sign + NUL
    std::snprintf(idx, sizeof(idx), "%03zu", i);
    std::string dir = (fs::path(rootOut) / (std::string("variant-") + idx + "-" + slugify(var.name))).string();
    civitas::host::ProjectBundle bundle;
    Diagnostics vd;
    Json entry = Json::object();
    entry["index"] = static_cast<std::int64_t>(i);
    entry["variant"] = var.name;
    entry["parameters"] = var.parameters;
    entry["dir"] = dir;
    civitas::host::RunOutcome out;
    bool ok = false;
    std::string verr;
    if (!civitas::host::compileProjectBundle(projectJson, &scenarioJson, bundle, vd, var.overrides, var.name)) {
      verr = vd.format();
    } else {
      civitas::host::RunOptions opts = baseOpts;
      opts.outDir = dir;
      civitas::host::RunOptions runOpts = opts;
      fs::remove_all(dir, ec);
      ok = civitas::host::runProject(bundle, runOpts, out);
      if (!ok) verr = out.error;
    }
    entry["ok"] = ok;
    if (ok) {
      const Json& m = out.latestMetrics;
      entry["status"] = "completed";
      entry["final_state_hash"] = out.manifest.contains("result") ? out.manifest.at("result").getString("final_state_hash") : "";
      entry["metrics"] = Json{{"population", m.getDouble("population")},
                              {"unemployment_rate", m.getDouble("unemployment_rate")},
                              {"gdp_annualized", m.getDouble("gdp_annualized")},
                              {"municipal_budget", m.getDouble("municipal_budget")},
                              {"avg_happiness", m.getDouble("avg_happiness")},
                              {"congestion_ratio", m.getDouble("congestion_ratio")},
                              {"mode_share_transit", m.getDouble("mode_share_transit")},
                              {"service_coverage", m.getDouble("service_coverage")},
                              {"aqi", m.getDouble("aqi")},
                              {"total_emissions_tco2e", m.getDouble("total_emissions_tco2e")}};
      csv << i << "," << csvEscape(var.name) << "," << csvEscape(dir) << ",completed," << std::fixed << std::setprecision(6)
          << m.getDouble("population") << "," << m.getDouble("unemployment_rate") << "," << m.getDouble("gdp_annualized") << ","
          << m.getDouble("municipal_budget") << "," << m.getDouble("avg_happiness") << "," << m.getDouble("congestion_ratio") << ","
          << m.getDouble("mode_share_transit") << "," << m.getDouble("service_coverage") << "," << m.getDouble("aqi") << ","
          << m.getDouble("total_emissions_tco2e") << "," << entry.getString("final_state_hash") << ",\n" << std::defaultfloat;
      if (!a.flag("quiet") && !a.flag("json")) {
        std::cout << "[" << (i + 1) << "/" << variants.size() << "] " << var.name << "\n  pop=" << std::fixed
                  << std::setprecision(1) << m.getDouble("population") << " unemp=" << std::setprecision(4)
                  << m.getDouble("unemployment_rate") << " gdp=" << std::setprecision(0) << m.getDouble("gdp_annualized")
                  << " budget=" << m.getDouble("municipal_budget") << " happiness=" << std::setprecision(4)
                  << m.getDouble("avg_happiness") << " transit=" << m.getDouble("mode_share_transit")
                  << " aqi=" << m.getDouble("aqi") << std::defaultfloat << "  hash=" << entry.getString("final_state_hash").substr(0, 12) << "\n";
      }
    } else {
      anyFailed = true;
      entry["status"] = "error";
      entry["error"] = verr;
      csv << i << "," << csvEscape(var.name) << "," << csvEscape(dir) << ",error,,,,,,,,,,,,," << csvEscape(verr) << "\n";
      if (!a.flag("json")) std::cerr << "[" << (i + 1) << "/" << variants.size() << "] " << var.name << " FAILED: " << verr << "\n";
    }
    entries.push_back(std::move(entry));
  }
  summary["variants"] = entries;
  summary["all_variants_succeeded"] = !anyFailed;
  std::string werr;
  civitas::formats::writeTextFile((fs::path(rootOut) / "sweep-summary.json").string(), summary.dump(2) + "\n", &werr);
  civitas::formats::writeTextFile((fs::path(rootOut) / "sweep-summary.csv").string(), csv.str(), &werr);
  if (a.flag("json")) {
    printJson(summary);
  } else if (!a.flag("quiet")) {
    std::cout << "Sweep summary written to " << (fs::path(rootOut) / "sweep-summary.json").string() << "\n";
  }
  return anyFailed ? 1 : 0;
}

// ---------------------------------------------------------------------------
// Distributed commands

namespace {
std::atomic<bool> gWorkerStop{false};
void onWorkerSignal(int) { gWorkerStop.store(true); }
} // namespace

int cmdWorker(const ParsedArgs& a) {
  if (!a.has("listen")) {
    std::cerr << "worker: --listen <port> is required\n";
    return 2;
  }
  std::int64_t portVal = 0;
  if (!parseInt64(a.get("listen"), portVal) || portVal < 0 || portVal > 65535) {
    std::cerr << "worker: --listen expects a TCP port in [0, 65535]\n";
    return 2;
  }
  const std::string bindAddr = a.get("bind", "127.0.0.1");
  const std::string backend = a.get("backend", "cpu");
  const std::string name = a.get("name", "worker-" + std::to_string(static_cast<long long>(::getpid())));
  civitas::distributed::WorkerServer server(bindAddr, static_cast<int>(portVal), backend, name);
  std::string err;
  if (!server.start(&err)) {
    std::cerr << "worker: " << err << "\n";
    return 2;
  }
  gWorkerStop.store(false);
  std::signal(SIGINT, onWorkerSignal);
  std::signal(SIGTERM, onWorkerSignal);
  if (a.flag("json")) {
    Json info = server.info();
    info["listen"] = Json{{"bind", bindAddr}, {"port", server.port()}};
    info["ready"] = true;
    printJson(info);
    std::cout.flush();
  } else {
    std::cout << "civitas worker '" << server.name() << "' listening on " << bindAddr << ":" << server.port()
              << " backend=" << server.info().at("backend").getString("active_backend") << "\n";
    std::cout.flush();
  }
  while (!gWorkerStop.load()) std::this_thread::sleep_for(std::chrono::milliseconds(50));
  server.stop();
  if (!a.flag("quiet") && !a.flag("json")) {
    std::cout << "worker '" << server.name() << "' stopped after " << server.tasksServed() << " task(s)\n";
  }
  return 0;
}

int cmdDistributedRun(const ParsedArgs& a) {
  if (!a.has("project")) {
    std::cerr << "distributed-run: --project <file> is required\n";
    return 2;
  }
  std::string optErr;
  civitas::host::RunOptions opts = buildRunOptions(a, optErr);
  if (!optErr.empty()) {
    std::cerr << "distributed-run: " << optErr << "\n";
    return 2;
  }
  if (opts.hasBackend) {
    std::cerr << "distributed-run: --backend cannot be combined with --workers (worker backends are selected with --worker-backend)\n";
    return 2;
  }
  for (const auto& spec : a.getAll("workers")) {
    std::stringstream ss(spec);
    std::string item;
    while (std::getline(ss, item, ',')) {
      if (item.empty()) continue;
      std::string host, herr;
      int port = 0;
      if (!civitas::distributed::parseHostPort(item, host, port, &herr)) {
        std::cerr << "distributed-run: invalid worker '" << item << "': " << herr << "\n";
        return 2;
      }
      opts.distributedWorkers.push_back(item);
    }
  }
  if (opts.distributedWorkers.empty()) {
    std::cerr << "distributed-run: --workers host:port[,host:port...] is required\n";
    return 2;
  }
  opts.distributed = true;
  opts.distributedWorkerBackend = a.get("worker-backend", "cpu");
  if (opts.outDir.empty()) opts.outDir = "run-output";
  civitas::host::ProjectBundle bundle;
  Diagnostics diags;
  if (!civitas::host::loadProjectBundle(a.get("project"), a.get("scenario"), bundle, diags)) {
    printDiags(diags, std::cerr);
    return 2;
  }
  if (diags.hasWarnings()) printDiags(diags, std::cerr);
  std::string err;
  if (!ensureWritableOutDir(opts.outDir, a.flag("force"), err)) {
    std::cerr << "distributed-run: " << err << "\n";
    return 2;
  }
  civitas::host::RunOutcome out;
  if (!civitas::host::runProject(bundle, opts, out)) {
    std::cerr << "distributed-run: " << out.error << "\n";
    return out.exitCode;
  }
  if (a.flag("json")) {
    Json doc = out.manifest;
    doc["latest_metrics"] = out.latestMetrics;
    printJson(doc);
  } else {
    printRunSummary(out, out.manifest, a.flag("quiet"));
    if (!a.flag("quiet") && out.manifest.contains("compute") && out.manifest.at("compute").contains("distributed")) {
      const Json& d = out.manifest.at("compute").at("distributed");
      std::cout << "  distributed: workers=" << d.getInt("worker_count", 0)
                << " env_tasks=" << d.getInt("env_tasks", 0)
                << " score_tasks=" << d.getInt("score_tasks", 0)
                << " retries=" << d.getInt("retries", 0)
                << " reduction=" << d.getString("reduction_order") << "\n";
    }
  }
  return 0;
}

} // namespace

int main(int argc, char** argv) {
  std::ios::sync_with_stdio(false);
  if (argc < 2) {
    printHelp(std::cout);
    return 0;
  }
  const std::string command = argv[1];
  if (command == "help" || command == "--help" || command == "-h") {
    printHelp(std::cout);
    return 0;
  }
  ParsedArgs a = parseArgs(argc, argv, 2);
  if (a.flag("help") && command != "help") {
    printHelp(std::cout);
    return 0;
  }
  try {
    if (command == "version" || command == "--version") return cmdVersion(a);
    if (command == "validate") return cmdValidate(a);
    if (command == "template") return cmdTemplate(a);
    if (command == "scenario-template") return cmdScenarioTemplate(a);
    if (command == "migrate") return cmdMigrate(a);
    if (command == "run") return cmdRun(a);
    if (command == "resume") return cmdResume(a);
    if (command == "replay") return cmdReplay(a);
    if (command == "branch") return cmdBranch(a);
    if (command == "compare") return cmdCompare(a);
    if (command == "export") return cmdExport(a);
    if (command == "inspect") return cmdInspect(a);
    if (command == "verify-determinism") return cmdVerifyDeterminism(a);
    if (command == "sweep") return cmdSweep(a);
    if (command == "worker") return cmdWorker(a);
    if (command == "distributed-run") return cmdDistributedRun(a);
    std::cerr << "civitas: unknown command '" << command << "' (run 'civitas help')\n";
    return 2;
  } catch (const std::exception& ex) {
    std::cerr << "civitas: error: " << ex.what() << "\n";
    return 1;
  }
}
