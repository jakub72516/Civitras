#include "sim_host.hpp"

#include "../../compute/cpu/cpu_backend.hpp"
#include "../../distributed/transport/distributed_backend.hpp"

#include "../../engine/core/hash.hpp"
#include "../../engine/core/version.hpp"
#include "../../formats/io.hpp"
#include "../../formats/result-schema/result_schema.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <unistd.h>

namespace civitas::host {

namespace fs = std::filesystem;

namespace {

using formats::Diagnostics;

Json toJsonStringArray(const std::vector<std::string>& items) {
  Json arr = Json::array();
  for (const auto& item : items) arr.push_back(item);
  return arr;
}

std::string absoluteNormal(const std::string& p) {
  std::error_code ec;
  auto a = fs::absolute(fs::path(p), ec);
  if (ec) return p;
  return a.lexically_normal().string();
}

std::string tempRunDir(const std::string& tag) {
  std::error_code ec;
  fs::path base = fs::temp_directory_path(ec);
  if (ec) base = "/tmp";
  fs::path dir = base / ("civitas-" + tag + "-" + std::to_string(static_cast<long long>(::getpid())));
  fs::remove_all(dir, ec);
  return dir.string();
}

void applyOptionsToSettings(core::RunSettings& s, const RunOptions& opts) {
  if (opts.hasSeed) s.seed = opts.seed;
  if (opts.hasEndMinute) s.end_minute = opts.endMinute;
  if (opts.hasBackend && opts.backend != "distributed") s.backend = opts.backend;
  if (opts.distributed || !opts.distributedWorkers.empty()) s.backend = "distributed";
  if (opts.hasMetricEvery) s.metric_every_minutes = opts.metricEvery;
  if (opts.hasSnapshotEvery) s.snapshot_every_minutes = opts.snapshotEvery;
  if (opts.disableCheckpoints) s.snapshot_every_minutes = 0;
  s.record_events = opts.recordEvents;
}

RunOptions optionsFromManifest(const Json& manifest, const std::string& runDir) {
  RunOptions opts;
  opts.hasSeed = true;
  opts.seed = manifest.contains("seed") && manifest.at("seed").isNumber()
                  ? static_cast<std::uint64_t>(manifest.at("seed").asInt())
                  : 0;
  const Json* cfg = manifest.contains("config") && manifest.at("config").isObject() ? &manifest.at("config") : nullptr;
  if (cfg) {
    if (cfg->contains("end_minute")) {
      opts.hasEndMinute = true;
      opts.endMinute = cfg->at("end_minute").asInt();
    }
    if (cfg->contains("backend_requested")) {
      opts.hasBackend = true;
      opts.backend = cfg->at("backend_requested").asString();
    }
    if (cfg->contains("metric_every_minutes")) {
      opts.hasMetricEvery = true;
      opts.metricEvery = cfg->at("metric_every_minutes").asInt();
    }
    if (cfg->contains("snapshot_every_minutes")) {
      opts.hasSnapshotEvery = true;
      opts.snapshotEvery = cfg->at("snapshot_every_minutes").asInt();
    }
    if (cfg->contains("record_events")) opts.recordEvents = cfg->at("record_events").asBool();
    if (cfg->contains("plugin_dirs") && cfg->at("plugin_dirs").isArray()) {
      for (const auto& d : cfg->at("plugin_dirs").asArray()) opts.pluginDirs.push_back(d.asString());
    }
    if (cfg->contains("distributed_workers") && cfg->at("distributed_workers").isArray()) {
      for (const auto& w : cfg->at("distributed_workers").asArray()) opts.distributedWorkers.push_back(w.asString());
    }
    if (cfg->contains("distributed_worker_backend"))
      opts.distributedWorkerBackend = cfg->at("distributed_worker_backend").asString();
    if (opts.backend == "distributed" || !opts.distributedWorkers.empty()) opts.distributed = true;
  }
  if (opts.pluginDirs.empty()) {
    // Fallback: look next to the run directory.
    opts.pluginDirs.push_back((fs::path(runDir) / "plugins").string());
  }
  return opts;
}



} // namespace

bool loadBundleFromManifest(const Json& manifest, ProjectBundle& bundle, Diagnostics& diags) {
  if (!manifest.contains("project") || !manifest.at("project").isObject() ||
      !manifest.at("project").contains("json") || !manifest.at("project").at("json").isObject()) {
    diags.error("/project/json", "run manifest does not embed the project definition");
    return false;
  }
  const Json& baseProject = manifest.at("project").at("json");
  const Json* scenario = nullptr;
  if (manifest.contains("scenario") && manifest.at("scenario").isObject() &&
      manifest.at("scenario").contains("json") && manifest.at("scenario").at("json").isObject()) {
    scenario = &manifest.at("scenario").at("json");
  }
  Json variantOverrides = Json::array();
  std::string variantName;
  if (manifest.contains("variant") && manifest.at("variant").isObject()) {
    const Json& v = manifest.at("variant");
    if (v.contains("overrides") && v.at("overrides").isArray()) variantOverrides = v.at("overrides");
    variantName = v.getString("name", "");
  }
  if (!compileProjectBundle(baseProject, scenario, bundle, diags, variantOverrides, variantName)) return false;
  if (manifest.contains("project") && manifest.at("project").isObject()) {
    bundle.projectPath = manifest.at("project").getString("source_path", "");
  }
  if (scenario) bundle.scenarioPath = manifest.at("scenario").getString("source_path", "");
  return true;
}

bool compileProjectBundle(const Json& baseProjectIn, const Json* scenarioIn, ProjectBundle& out, Diagnostics& diags,
                          const Json& variantOverrides, const std::string& variantName) {
  out = ProjectBundle{};
  if (!baseProjectIn.isObject()) {
    diags.error("/", "project root must be a JSON object");
    return false;
  }
  Json project = baseProjectIn;
  if (!formats::migrateCityJson(project, diags)) return false;
  out.projectRaw = project;
  out.scenarioRaw = Json(nullptr);
  Json effective = project;
  out.scenarioName.clear();
  if (scenarioIn && scenarioIn->isObject()) {
    Json sc = *scenarioIn;
    if (!formats::migrateScenarioJson(sc, diags)) return false;
    out.scenarioRaw = sc;
    formats::ScenarioSpec spec;
    if (!formats::applyScenarioToProject(project, sc, effective, diags, &spec)) return false;
    out.scenarioName = spec.name;
  }
  out.variantOverrides = Json::array();
  out.variantName.clear();
  if (variantOverrides.isArray() && !variantOverrides.empty()) {
    if (!formats::applyOverrideOps(effective, variantOverrides.asArray(), diags, "/variant/overrides")) return false;
    out.variantOverrides = variantOverrides;
    out.variantName = variantName;
    if (!variantName.empty()) {
      if (out.scenarioName.empty()) out.scenarioName = variantName;
      else if (variantName == out.scenarioName || variantName.rfind(out.scenarioName + " ", 0) == 0 ||
               variantName.rfind(out.scenarioName + " [", 0) == 0) out.scenarioName = variantName;
      else out.scenarioName += " / " + variantName;
    }
  }
  out.effectiveProject = effective;
  if (!formats::compileCityJson(effective, out.city, diags)) return false;
  return true;
}

bool loadProjectBundle(const std::string& projectPath, const std::string& scenarioPath, ProjectBundle& out,
                       Diagnostics& diags) {
  Json projectJson;
  if (!formats::readJsonFile(projectPath, projectJson, diags, "/project")) return false;
  Json scenarioJson;
  const Json* scenarioPtr = nullptr;
  if (!scenarioPath.empty()) {
    if (!formats::readJsonFile(scenarioPath, scenarioJson, diags, "/scenario")) return false;
    scenarioPtr = &scenarioJson;
  }
  if (!compileProjectBundle(projectJson, scenarioPtr, out, diags)) return false;
  out.projectPath = projectPath;
  out.scenarioPath = scenarioPath;
  return true;
}

std::vector<std::string> pluginSearchDirs(const std::vector<std::string>& extraDirs, const std::string& projectPath,
                                          const std::string& runDir) {
  std::vector<std::string> dirs;
  auto add = [&](const std::string& raw) {
    if (raw.empty()) return;
    const std::string abs = absoluteNormal(raw);
    if (abs.empty()) return;
    for (const auto& d : dirs)
      if (absoluteNormal(d) == abs) return;
    dirs.push_back(abs);
  };
  for (const auto& d : extraDirs) add(d);
  if (!projectPath.empty()) add((fs::path(projectPath).parent_path() / "plugins").string());
  if (!runDir.empty()) add((fs::path(runDir) / "plugins").string());
  add("plugins");
  add("build/plugins");
  add("build/plugins/Release");
  if (const char* env = std::getenv("CIVITAS_PLUGIN_PATH")) {
    std::string s(env);
    std::stringstream ss(s);
    std::string item;
    while (std::getline(ss, item, ':')) add(item);
  }
  return dirs;
}

bool prepareSimulation(SimulationHandle& handle, world::World& worldForPlugins, const Json& pluginsJson,
                       const std::vector<std::string>& searchDirs, const std::string& requestedBackend,
                       std::string* error, const std::vector<std::string>& distributedWorkers,
                       const std::string& distributedWorkerBackend) {
  Json distributedMeta = Json(nullptr);
  try {
    if (!distributedWorkers.empty()) {
      auto db = std::make_unique<distributed::DistributedBackend>(distributedWorkers, distributedWorkerBackend);
      distributedMeta = db->metadataJson();
      handle.backend = std::move(db);
    } else {
      handle.backend = compute::createComputeBackend(requestedBackend);
    }
  } catch (const std::exception& ex) {
    if (error) *error = ex.what();
    return false;
  }
  const auto d = handle.backend->deviceInfo();
  handle.computeInfo = Json{{"requested_backend", d.requested_backend},
                            {"active_backend", d.active_backend},
                            {"backend_name", handle.backend->name()},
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
  if (!distributedMeta.isNull()) handle.computeInfo["distributed"] = distributedMeta;
  handle.plugins = std::make_unique<plugins::PluginManager>();
  Json pluginsArr = pluginsJson.isArray() ? pluginsJson : Json::array();
  if (!handle.plugins->loadRequested(&worldForPlugins, pluginsArr, searchDirs, error)) {
    handle.plugins.reset();
    handle.backend.reset();
    return false;
  }
  return true;
}

namespace {
void refreshComputeInfo(SimulationHandle& handle) {
  if (auto* db = dynamic_cast<distributed::DistributedBackend*>(handle.backend.get())) {
    handle.computeInfo["distributed"] = db->metadataJson();
  }
}
} // namespace

core::RunSettings deriveRunSettings(const ProjectBundle& bundle, const RunOptions& opts) {
  core::RunSettings s;
  s.seed = bundle.city.seed;
  s.end_minute = bundle.city.default_end_minute;
  s.backend = bundle.city.default_backend;
  s.project_name = bundle.city.name;
  s.scenario_name = bundle.scenarioName;
  s.metric_every_minutes = bundle.city.metric_every_minutes;
  s.snapshot_every_minutes = bundle.city.snapshot_every_minutes;
  s.cadence = bundle.city.cadence;
  s.record_events = true;
  applyOptionsToSettings(s, opts);
  return s;
}

std::string runIdFor(const ProjectBundle& bundle, const RunOptions& opts) {
  const core::RunSettings s = deriveRunSettings(bundle, opts);
  std::string key = bundle.projectRaw.dump() + "|" + bundle.scenarioRaw.dump() + "|" +
                    std::to_string(s.seed) + "|" + std::to_string(s.end_minute) + "|" + s.backend + "|" +
                    std::to_string(s.metric_every_minutes) + "|" + std::to_string(s.snapshot_every_minutes) + "|" +
                    bundle.variantName;
  return "run-" + core::sha256(key).substr(0, 16);
}

Json buildRunManifest(const ProjectBundle& bundle, const RunOptions& opts, const Json& computeInfo,
                      const Json& pluginMetadata) {
  const core::RunSettings s = deriveRunSettings(bundle, opts);
  Json m = Json::object();
  m["format"] = std::string(core::kRunManifestSchemaV1);
  m["run_id"] = runIdFor(bundle, opts);
  m["engine"] = Json{{"name", std::string(core::kEngineName)},
                     {"version", std::string(core::kEngineVersion)},
                     {"state_format_version", core::kStateFormatVersion}};
  Json proj = Json::object();
  proj["name"] = bundle.city.name;
  proj["source_path"] = bundle.projectPath;
  proj["source_sha256"] = core::sha256(bundle.projectRaw.dump());
  proj["json"] = bundle.projectRaw;
  proj["effective_sha256"] = core::sha256(bundle.effectiveProject.dump());
  m["project"] = std::move(proj);
  if (bundle.scenarioRaw.isObject()) {
    Json sc = Json::object();
    sc["name"] = bundle.scenarioName;
    sc["source_path"] = bundle.scenarioPath;
    sc["source_sha256"] = core::sha256(bundle.scenarioRaw.dump());
    sc["json"] = bundle.scenarioRaw;
    m["scenario"] = std::move(sc);
  } else {
    m["scenario"] = Json(nullptr);
  }
  if (!bundle.variantName.empty() || (bundle.variantOverrides.isArray() && !bundle.variantOverrides.empty())) {
    m["variant"] = Json{{"name", bundle.variantName}, {"overrides", bundle.variantOverrides}};
  }
  m["seed"] = s.seed;
  Json cad = Json::object();
  for (const auto& [k, v] : s.cadence) cad[k] = v;
  Json dirs = Json::array();
  for (const auto& d : opts.pluginDirs) dirs.push_back(d);
  Json distWorkers = Json::array();
  for (const auto& w : opts.distributedWorkers) distWorkers.push_back(w);
  m["config"] = Json{{"end_minute", s.end_minute},
                     {"backend_requested", s.backend},
                     {"metric_every_minutes", s.metric_every_minutes},
                     {"snapshot_every_minutes", s.snapshot_every_minutes},
                     {"record_events", s.record_events},
                     {"cadence", std::move(cad)},
                     {"distributed_workers", std::move(distWorkers)},
                     {"distributed_worker_backend", opts.distributedWorkerBackend},
                     {"plugin_dirs", std::move(dirs)}};
  m["compute"] = computeInfo;
  m["plugins"] = pluginMetadata;
  m["lineage"] = Json{{"parent_run_id", nullptr},
                      {"resumed_from_run", nullptr},
                      {"branch_from_time", nullptr},
                      {"generation", 0}};
  m["status"] = "running";
  m["started_at_sim_time"] = 0;
  m["outputs"] = Json{{"metrics", "metrics.ndjson"},
                      {"history", "history.ndjson"},
                      {"logs", "logs.ndjson"},
                      {"checkpoints", "checkpoints/"}};
  if (opts.extraManifest.isObject()) {
    for (const auto& [k, v] : opts.extraManifest.asObject()) m[k] = v;
  }
  return m;
}

bool runProject(const ProjectBundle& bundle, const RunOptions& opts, RunOutcome& out) {
  out = RunOutcome{};
  if (opts.outDir.empty()) {
    out.error = "run output directory is required";
    out.exitCode = 2;
    return false;
  }
  out.outDir = opts.outDir;
  core::RunSettings settings = deriveRunSettings(bundle, opts);
  RunOptions manifestOpts = opts;
  // Record the resolved absolute plugin search paths so replay works from any cwd.
  manifestOpts.pluginDirs = pluginSearchDirs(opts.pluginDirs, bundle.projectPath, opts.outDir);
  if (!bundle.projectPath.empty()) manifestOpts.pluginDirs = pluginSearchDirs(opts.pluginDirs, bundle.projectPath, opts.outDir);

  world::World simWorld = bundle.city.world;
  SimulationHandle handle;
  const Json pluginsJson = bundle.effectiveProject.contains("plugins") ? bundle.effectiveProject.at("plugins") : Json::array();
  std::string err;
  if (!prepareSimulation(handle, simWorld, pluginsJson, manifestOpts.pluginDirs, settings.backend, &err,
                         opts.distributedWorkers, opts.distributedWorkerBackend)) {
    out.error = err;
    out.exitCode = 2;
    return false;
  }
  Json manifest = buildRunManifest(bundle, manifestOpts, handle.computeInfo, handle.plugins->metadataJson());
  persistence::RunSink sink;
  if (!sink.begin(opts.outDir, manifest, &err)) {
    out.error = err;
    out.exitCode = 2;
    return false;
  }
  const auto t0 = std::chrono::steady_clock::now();
  try {
    handle.sim.initialize(simWorld, bundle.city.scheduled, settings, *handle.backend, handle.plugins.get());
  } catch (const std::exception& ex) {
    out.error = std::string("simulation initialization failed: ") + ex.what();
    out.exitCode = 1;
    return false;
  }
  if (!sink.seedFromSimulation(handle.sim, &err)) {
    out.error = err;
    out.exitCode = 2;
    return false;
  }
  handle.sim.setSink(&sink);
  const std::int64_t batches = handle.sim.runTo(settings.end_minute);
  handle.sim.finalize();
  const auto t1 = std::chrono::steady_clock::now();
  sink.close();
  if (sink.failed()) {
    out.error = sink.lastError();
    out.exitCode = 2;
    return false;
  }
  const double elapsedMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
  manifest["status"] = "completed";
  manifest["result"] = Json{{"final_sim_time", handle.sim.now()},
                            {"final_state_hash", handle.sim.stateHash()},
                            {"metrics_samples", static_cast<std::int64_t>(handle.sim.metrics.samples().size())},
                            {"history_events", static_cast<std::int64_t>(handle.sim.history.size())},
                            {"log_records", static_cast<std::int64_t>(handle.sim.logs.size())},
                            {"checkpoints", static_cast<std::int64_t>(sink.checkpointsWritten())},
                            {"batches", batches},
                            {"invariant_checks", handle.sim.invariantState().checks},
                            {"invariant_violations",
                             static_cast<std::int64_t>(handle.sim.invariantState().violations.size())}};
  refreshComputeInfo(handle);
  manifest["compute"] = handle.computeInfo;
  manifest["host_timing"] = Json{{"elapsed_ms", elapsedMs}, {"wall_clock_recorded", true}};
  if (!sink.updateManifest(manifest, &err)) {
    out.error = err;
    out.exitCode = 2;
    return false;
  }
  out.ok = true;
  out.exitCode = 0;
  out.manifest = std::move(manifest);
  out.latestMetrics = handle.sim.latestMetrics();
  return true;
}

bool resumeRun(const std::string& runDir, const std::string& outDirOverride, const RunOptions& opts, RunOutcome& out,
               const std::string& checkpointPath) {
  out = RunOutcome{};
  std::string err;
  Json manifest;
  if (!persistence::readRunManifest(runDir, manifest, &err)) {
    out.error = err;
    out.exitCode = 2;
    return false;
  }
  const std::string outDir = outDirOverride.empty() ? runDir : outDirOverride;
  out.outDir = outDir;

  Diagnostics diags;
  ProjectBundle bundle;
  if (!loadBundleFromManifest(manifest, bundle, diags)) {
    out.error = "cannot reconstruct project from manifest:\n" + diags.format();
    out.exitCode = 2;
    return false;
  }
  Json snapshot;
  std::string loadedPath;
  if (!persistence::loadLatestCheckpoint(runDir, snapshot, &loadedPath, &err)) {
    // Allow an explicit checkpoint path.
    if (!checkpointPath.empty()) {
      if (!persistence::loadCheckpointFile(checkpointPath, snapshot, &err)) {
        out.error = err;
        out.exitCode = 2;
        return false;
      }
      loadedPath = checkpointPath;
    } else {
      out.error = err;
      out.exitCode = 2;
      return false;
    }
  }
  const SimTime checkpointTime = snapshot.getInt("sim_time", 0);
  if (opts.hasEndMinute && opts.endMinute < checkpointTime) {
    out.error = "cannot resume with end_minute " + std::to_string(opts.endMinute) +
                ": earlier than the latest checkpoint at minute " + std::to_string(checkpointTime);
    out.exitCode = 2;
    return false;
  }

  // Settings come from the manifest config, then CLI overrides.
  RunOptions base = optionsFromManifest(manifest, runDir);
  RunOptions merged = base;
  merged.outDir = outDir;
  if (opts.hasEndMinute) {
    merged.hasEndMinute = true;
    merged.endMinute = opts.endMinute;
  }
  if (opts.hasBackend) {
    merged.hasBackend = true;
    merged.backend = opts.backend;
  }
  // Merge plugin dirs: explicit CLI dirs first.
  if (!opts.pluginDirs.empty()) {
    std::vector<std::string> dirs = opts.pluginDirs;
    for (const auto& d : base.pluginDirs) dirs.push_back(d);
    merged.pluginDirs = dirs;
  }
  merged.pluginDirs = pluginSearchDirs(merged.pluginDirs, bundle.projectPath, runDir);

  const core::RunSettings baseSettings = deriveRunSettings(bundle, base);
  const core::RunSettings targetSettings = deriveRunSettings(bundle, merged);
  // Reject incompatible mid-run config changes (seed/metric cadence cannot change
  // inside a restored kernel state).
  if (opts.hasSeed && opts.seed != baseSettings.seed) {
    out.error = "cannot change seed when resuming a run; use a new run instead";
    out.exitCode = 2;
    return false;
  }
  if (opts.hasMetricEvery && opts.metricEvery != baseSettings.metric_every_minutes) {
    out.error = "cannot change metric_every_minutes when resuming a run";
    out.exitCode = 2;
    return false;
  }

  world::World simWorld = bundle.city.world;
  SimulationHandle handle;
  const Json pluginsJson = bundle.effectiveProject.contains("plugins") ? bundle.effectiveProject.at("plugins") : Json::array();
  if (!prepareSimulation(handle, simWorld, pluginsJson, merged.pluginDirs, targetSettings.backend, &err,
                         merged.distributedWorkers, merged.distributedWorkerBackend)) {
    out.error = err;
    out.exitCode = 2;
    return false;
  }
  if (!handle.sim.restore(snapshot, *handle.backend, handle.plugins.get(), &err)) {
    out.error = err;
    out.exitCode = 2;
    return false;
  }
  const SimTime newEnd = std::max(targetSettings.end_minute, handle.sim.now());
  const bool sameDir = outDir == runDir || absoluteNormal(outDir) == absoluteNormal(runDir);

  Json newManifest = manifest;
  newManifest["status"] = "running";
  newManifest["resumed"] = true;
  newManifest["lineage"] = Json{{"parent_run_id", sameDir ? manifest.at("lineage").at("parent_run_id") : manifest.getString("run_id")},
                                {"resumed_from_run", manifest.getString("run_id")},
                                {"branch_from_time", sameDir ? manifest.at("lineage").at("branch_from_time") : Json(checkpointTime)},
                                {"generation", manifest.contains("lineage") ? manifest.at("lineage").getInt("generation", 0) + 1 : 1}};
  newManifest["resume_count"] = manifest.getInt("resume_count", 0) + 1;
  if (manifest.contains("config") && manifest.at("config").isObject()) {
    Json cfg = manifest.at("config");
    cfg["end_minute"] = newEnd;
    cfg["backend_requested"] = targetSettings.backend;
    cfg["plugin_dirs"] = toJsonStringArray(merged.pluginDirs);
    newManifest["config"] = std::move(cfg);
  }
  newManifest["compute"] = handle.computeInfo;
  newManifest["plugins"] = handle.plugins->metadataJson();
  newManifest.asObject().erase("host_timing");
  // Keep the previous result for reference on branches under "previous_result".
  if (newManifest.contains("result") && !sameDir) {
    newManifest["previous_result"] = newManifest.at("result");
  }
  if (newManifest.contains("result")) newManifest.asObject().erase("result");
  if (sameDir && manifest.contains("result")) {
    newManifest["previous_result"] = manifest.at("result");
  }

  persistence::RunSink sink;
  if (!sink.begin(outDir, newManifest, &err)) {
    out.error = err;
    out.exitCode = 2;
    return false;
  }
  if (!snapshot.contains("outputs")) {
    out.error = "checkpoint is missing recorded outputs required for resume";
    out.exitCode = 2;
    return false;
  }
  // Seed streams from checkpoint outputs up to checkpoint time, then trim any
  // records that were produced after the checkpoint (only possible in-place).
  if (!sink.seedFromCheckpointOutputs(snapshot.at("outputs"), &err)) {
    out.error = err;
    out.exitCode = 2;
    return false;
  }
  const auto t0 = std::chrono::steady_clock::now();
  handle.sim.setSink(&sink);
  handle.sim.extendRun(newEnd);
  handle.sim.runTo(newEnd);
  handle.sim.finalize();
  const auto t1 = std::chrono::steady_clock::now();
  sink.close();
  if (sink.failed()) {
    out.error = sink.lastError();
    out.exitCode = 2;
    return false;
  }
  // Output streams after resume start at checkpoint time; trimming duplicate
  // records is automatic because snapshot outputs were captured at checkpoint.
  newManifest["status"] = "completed";
  newManifest["result"] = Json{{"final_sim_time", handle.sim.now()},
                               {"final_state_hash", handle.sim.stateHash()},
                               {"metrics_samples", static_cast<std::int64_t>(handle.sim.metrics.samples().size())},
                               {"history_events", static_cast<std::int64_t>(handle.sim.history.size())},
                               {"log_records", static_cast<std::int64_t>(handle.sim.logs.size())},
                               {"checkpoints", static_cast<std::int64_t>(sink.checkpointsWritten())},
                               {"resumed_from_checkpoint_time", checkpointTime},
                               {"resumed_from_checkpoint", loadedPath}};
  refreshComputeInfo(handle);
  newManifest["compute"] = handle.computeInfo;
  newManifest["host_timing"] = Json{{"elapsed_ms", std::chrono::duration<double, std::milli>(t1 - t0).count()},
                                    {"wall_clock_recorded", true}};
  if (!sink.updateManifest(newManifest, &err)) {
    out.error = err;
    out.exitCode = 2;
    return false;
  }
  out.ok = true;
  out.exitCode = 0;
  out.manifest = std::move(newManifest);
  out.latestMetrics = handle.sim.latestMetrics();
  return true;
}

bool replayRun(const std::string& runDir, Json& report, std::string& error) {
  report = Json::object();
  Json manifest;
  if (!persistence::readRunManifest(runDir, manifest, &error)) return false;
  if (manifest.contains("branch") && manifest.at("branch").isObject() &&
      manifest.at("branch").contains("source_checkpoint")) {
    return replayBranchRun(runDir, report, error);
  }
  Diagnostics diags;
  ProjectBundle bundle;
  if (!loadBundleFromManifest(manifest, bundle, diags)) {
    error = "cannot reconstruct project from manifest:\n" + diags.format();
    return false;
  }
  RunOptions opts = optionsFromManifest(manifest, runDir);
  const std::string tmp = tempRunDir("replay");
  opts.outDir = tmp;
  // Plugin dirs for replay include recorded dirs and run-local fallbacks.
  opts.pluginDirs = pluginSearchDirs(opts.pluginDirs, bundle.projectPath, runDir);
  opts.extraManifest = Json::object();
  RunOutcome run;
  bool ok = runProject(bundle, opts, run);
  std::error_code ec;
  if (!ok) {
    fs::remove_all(tmp, ec);
    error = "re-simulation failed: " + run.error;
    return false;
  }
  persistence::RunComparison cmp = persistence::compareRuns(runDir, tmp, true);
  fs::remove_all(tmp, ec);
  report = cmp.toJson();
  report["recorded_run"] = runDir;
  report["replay_run_id"] = run.manifest.getString("run_id");
  report["engine_version"] = std::string(core::kEngineVersion);
  report["config"] = manifest.contains("config") ? manifest.at("config") : Json::object();
  if (!cmp.identical) {
    error = cmp.first.describe();
    return false;
  }
  return true;
}

bool replayFromCheckpoint(const std::string& runDir, const std::string& checkpointPath, Json& report,
                          std::string& error) {
  report = Json::object();
  Json manifest;
  if (!persistence::readRunManifest(runDir, manifest, &error)) return false;
  Diagnostics diags;
  ProjectBundle bundle;
  if (!loadBundleFromManifest(manifest, bundle, diags)) {
    error = "cannot reconstruct project from manifest:\n" + diags.format();
    return false;
  }
  Json snapshot;
  std::string loadedPath;
  if (!checkpointPath.empty()) {
    if (!persistence::loadCheckpointFile(checkpointPath, snapshot, &error)) return false;
  } else {
    if (!persistence::loadLatestCheckpoint(runDir, snapshot, &loadedPath, &error)) return false;
  }
  RunOptions opts = optionsFromManifest(manifest, runDir);
  const SimTime targetEnd = deriveRunSettings(bundle, opts).end_minute;
  world::World simWorld = bundle.city.world;
  SimulationHandle handle;
  const Json pluginsJson = bundle.effectiveProject.contains("plugins") ? bundle.effectiveProject.at("plugins") : Json::array();
  if (!prepareSimulation(handle, simWorld, pluginsJson, opts.pluginDirs, opts.backend, &error,
                         opts.distributedWorkers, opts.distributedWorkerBackend))
    return false;
  if (!handle.sim.restore(snapshot, *handle.backend, handle.plugins.get(), &error)) return false;
  handle.sim.setSink(nullptr);
  if (targetEnd > handle.sim.settings().end_minute) handle.sim.extendRun(targetEnd);
  handle.sim.runTo(std::max(targetEnd, handle.sim.now()));
  handle.sim.finalize();

  std::vector<Json> recordedMetrics, recordedHistory;
  if (!persistence::readRunMetrics(runDir, recordedMetrics, &error)) return false;
  if (!persistence::readRunHistory(runDir, recordedHistory, &error)) return false;
  std::vector<Json> rebuiltMetrics;
  const Json metricDoc = handle.sim.metrics.toJson();
  for (const auto& m : metricDoc.at("samples").asArray()) rebuiltMetrics.push_back(m);
  std::vector<Json> rebuiltHistory;
  for (const auto& h : handle.sim.history) rebuiltHistory.push_back(h);

  persistence::Divergence dm = persistence::compareRecords(recordedMetrics, rebuiltMetrics, "metrics");
  persistence::Divergence dh = persistence::compareRecords(recordedHistory, rebuiltHistory, "history");
  bool identical = !dm.found && !dh.found;
  report = Json{{"identical", identical},
                {"checkpoint", loadedPath},
                {"checkpoint_time", snapshot.getInt("sim_time", 0)},
                {"target_end_minute", targetEnd},
                {"final_state_hash", handle.sim.stateHash()},
                {"metrics_compared", static_cast<std::int64_t>(recordedMetrics.size())},
                {"history_compared", static_cast<std::int64_t>(recordedHistory.size())},
                {"metrics_divergence", dm.toJson()},
                {"history_divergence", dh.toJson()}};
  if (!identical) {
    error = dm.found ? dm.describe() : dh.describe();
    return false;
  }
  return true;
}


namespace {

bool applyBranchMods(core::Simulation& sim, const Json& policyChanges, const Json& events, std::string& error) {
  Json appliedPolicies = Json::object();
  if (policyChanges.isObject()) {
    for (const auto& [name, v] : policyChanges.asObject()) {
      if (!v.isNumber()) {
        error = "branch policy change for '" + name + "' must be a number";
        return false;
      }
      std::string perr;
      if (!sim.policies.set(name, v.asDouble(), &perr)) {
        error = "branch policy change failed: " + perr;
        return false;
      }
      appliedPolicies[name] = v;
    }
  }
  Json appliedEvents = Json::array();
  if (events.isArray()) {
    for (const auto& e : events.asArray()) {
      if (!e.isObject()) {
        error = "scheduled branch event must be an object";
        return false;
      }
      const std::string type = e.getString("type");
      const SimTime at = e.getInt("at_minute", -1);
      if (type.empty()) {
        error = "scheduled branch event is missing 'type'";
        return false;
      }
      if (at < sim.now()) {
        error = "scheduled branch event '" + type + "' at minute " + std::to_string(at) +
                " is before the branch time " + std::to_string(sim.now());
        return false;
      }
      bool accepted = events::isAcceptedEventType(type) || (sim.plugins && sim.plugins->hasEventHandler(type));
      if (!accepted) {
        error = "scheduled branch event has unknown type '" + type + "'";
        return false;
      }
      Json data = e.contains("data") ? e.at("data") : Json::object();
      if (!data.isObject()) {
        error = "scheduled branch event data must be an object";
        return false;
      }
      std::int64_t pr = e.getInt("priority", 5);
      if (pr < -10000 || pr > 10000) {
        error = "scheduled branch event priority is out of range";
        return false;
      }
      sim.kernel.schedule(at, static_cast<int>(pr), type, data, "branch");
      appliedEvents.push_back(Json{{"at_minute", at}, {"type", type}, {"data", data}, {"priority", pr}});
    }
  }
  if (!appliedPolicies.empty() || !appliedEvents.empty()) {
    sim.recordDomainEvent("branch.modifications",
                          Json{{"policies", appliedPolicies}, {"scheduled_events", appliedEvents}}, "branch");
    sim.log("info", "branch", "Branch modifications applied",
            Json{{"policies", appliedPolicies}, {"scheduled_events", static_cast<std::int64_t>(appliedEvents.size())}});
  }
  return true;
}

} // namespace

bool branchRun(const std::string& runDir, const BranchOptions& bopts, RunOutcome& out) {
  out = RunOutcome{};
  std::string err;
  Json manifest;
  if (!persistence::readRunManifest(runDir, manifest, &err)) {
    out.error = err;
    out.exitCode = 2;
    return false;
  }
  if (bopts.outDir.empty()) {
    out.error = "branch output directory is required";
    out.exitCode = 2;
    return false;
  }
  out.outDir = bopts.outDir;
  Diagnostics diags;
  ProjectBundle bundle;
  if (!loadBundleFromManifest(manifest, bundle, diags)) {
    out.error = "cannot reconstruct project from manifest:\n" + diags.format();
    out.exitCode = 2;
    return false;
  }
  Json snapshot;
  std::string loadedPath;
  if (!bopts.checkpointPath.empty()) {
    if (!persistence::loadCheckpointFile(bopts.checkpointPath, snapshot, &err)) {
      out.error = err;
      out.exitCode = 2;
      return false;
    }
    loadedPath = bopts.checkpointPath;
  } else if (bopts.hasAtMinute) {
    if (!persistence::loadCheckpointAtOrBefore(runDir, bopts.atMinute, snapshot, &loadedPath, &err)) {
      out.error = err;
      out.exitCode = 2;
      return false;
    }
  } else {
    if (!persistence::loadLatestCheckpoint(runDir, snapshot, &loadedPath, &err)) {
      out.error = err;
      out.exitCode = 2;
      return false;
    }
  }
  const SimTime checkpointTime = snapshot.getInt("sim_time", 0);
  RunOptions base = optionsFromManifest(manifest, runDir);
  RunOptions merged = base;
  merged.outDir = bopts.outDir;
  if (!bopts.pluginDirs.empty()) {
    std::vector<std::string> dirs = bopts.pluginDirs;
    for (const auto& d : base.pluginDirs) dirs.push_back(d);
    merged.pluginDirs = dirs;
  }
  merged.pluginDirs = pluginSearchDirs(merged.pluginDirs, bundle.projectPath, runDir);
  const core::RunSettings baseSettings = deriveRunSettings(bundle, base);
  SimTime newEnd = std::max(checkpointTime, baseSettings.end_minute);
  if (bopts.hasEndMinute) newEnd = std::max(checkpointTime, bopts.endMinute);
  else if (bopts.hasExtendMinutes) newEnd = std::max(checkpointTime, baseSettings.end_minute + bopts.extendMinutes);
  if (newEnd < checkpointTime) {
    out.error = "branch end minute cannot precede the checkpoint time";
    out.exitCode = 2;
    return false;
  }
  world::World simWorld = bundle.city.world;
  SimulationHandle handle;
  const Json pluginsJson = bundle.effectiveProject.contains("plugins") ? bundle.effectiveProject.at("plugins") : Json::array();
  if (!prepareSimulation(handle, simWorld, pluginsJson, merged.pluginDirs, baseSettings.backend, &err,
                         merged.distributedWorkers, merged.distributedWorkerBackend)) {
    out.error = err;
    out.exitCode = 2;
    return false;
  }
  if (!handle.sim.restore(snapshot, *handle.backend, handle.plugins.get(), &err)) {
    out.error = err;
    out.exitCode = 2;
    return false;
  }
  Json branch = Json::object();
  branch["parent_run_id"] = manifest.getString("run_id");
  branch["checkpoint_time"] = checkpointTime;
  branch["checkpoint_source"] = loadedPath;
  branch["new_end_minute"] = newEnd;
  branch["policy_changes"] = bopts.policyChanges;
  branch["scheduled_events"] = bopts.scheduledEvents;
  branch["scenario_name"] = bopts.scenarioName;
  branch["scenario"] = bopts.scenarioJson;
  branch["source_checkpoint"] = snapshot;
  Json newManifest = manifest;
  newManifest["run_id"] = "branch-" +
                          core::sha256(manifest.getString("run_id") + "|" + std::to_string(checkpointTime) + "|" +
                                       std::to_string(newEnd) + "|" + bopts.policyChanges.dump() + "|" +
                                       bopts.scheduledEvents.dump() + "|" + bopts.scenarioName)
                              .substr(0, 16);
  newManifest["status"] = "running";
  newManifest["branch"] = branch;
  newManifest["replay_mode"] = "branch";
  Json lineage = manifest.contains("lineage") && manifest.at("lineage").isObject() ? manifest.at("lineage") : Json::object();
  lineage["parent_run_id"] = manifest.getString("run_id");
  lineage["resumed_from_run"] = manifest.getString("run_id");
  lineage["branch_from_time"] = checkpointTime;
  lineage["generation"] = lineage.getInt("generation", 0) + 1;
  newManifest["lineage"] = std::move(lineage);
  Json cfg = manifest.contains("config") && manifest.at("config").isObject() ? manifest.at("config") : Json::object();
  cfg["end_minute"] = newEnd;
  cfg["plugin_dirs"] = toJsonStringArray(merged.pluginDirs);
  newManifest["config"] = std::move(cfg);
  newManifest["compute"] = handle.computeInfo;
  newManifest["plugins"] = handle.plugins->metadataJson();
  if (newManifest.contains("result")) {
    newManifest["previous_result"] = newManifest.at("result");
    newManifest.asObject().erase("result");
  }
  newManifest.asObject().erase("host_timing");

  persistence::RunSink sink;
  if (!sink.begin(bopts.outDir, newManifest, &err)) {
    out.error = err;
    out.exitCode = 2;
    return false;
  }
  if (!snapshot.contains("outputs")) {
    out.error = "checkpoint is missing recorded outputs required for branching";
    out.exitCode = 2;
    return false;
  }
  if (!sink.seedFromCheckpointOutputs(snapshot.at("outputs"), &err)) {
    out.error = err;
    out.exitCode = 2;
    return false;
  }
  const auto t0 = std::chrono::steady_clock::now();
  handle.sim.setSink(&sink);
  if (!applyBranchMods(handle.sim, bopts.policyChanges, bopts.scheduledEvents, err)) {
    out.error = err;
    out.exitCode = 2;
    return false;
  }
  handle.sim.extendRun(newEnd);
  handle.sim.runTo(newEnd);
  handle.sim.finalize();
  const auto t1 = std::chrono::steady_clock::now();
  sink.close();
  if (sink.failed()) {
    out.error = sink.lastError();
    out.exitCode = 2;
    return false;
  }
  newManifest["status"] = "completed";
  newManifest["result"] = Json{{"final_sim_time", handle.sim.now()},
                               {"final_state_hash", handle.sim.stateHash()},
                               {"metrics_samples", static_cast<std::int64_t>(handle.sim.metrics.samples().size())},
                               {"history_events", static_cast<std::int64_t>(handle.sim.history.size())},
                               {"log_records", static_cast<std::int64_t>(handle.sim.logs.size())},
                               {"checkpoints", static_cast<std::int64_t>(sink.checkpointsWritten())},
                               {"branch_from_time", checkpointTime}};
  refreshComputeInfo(handle);
  newManifest["compute"] = handle.computeInfo;
  newManifest["host_timing"] = Json{{"elapsed_ms", std::chrono::duration<double, std::milli>(t1 - t0).count()},
                                    {"wall_clock_recorded", true}};
  if (!sink.updateManifest(newManifest, &err)) {
    out.error = err;
    out.exitCode = 2;
    return false;
  }
  out.ok = true;
  out.exitCode = 0;
  out.manifest = std::move(newManifest);
  out.latestMetrics = handle.sim.latestMetrics();
  return true;
}

bool replayBranchRun(const std::string& runDir, Json& report, std::string& error) {
  report = Json::object();
  Json manifest;
  if (!persistence::readRunManifest(runDir, manifest, &error)) return false;
  if (!manifest.contains("branch") || !manifest.at("branch").isObject() ||
      !manifest.at("branch").contains("source_checkpoint")) {
    error = "run manifest does not contain a branch source checkpoint";
    return false;
  }
  const Json& branch = manifest.at("branch");
  const Json& snapshot = branch.at("source_checkpoint");
  Diagnostics diags;
  ProjectBundle bundle;
  if (!loadBundleFromManifest(manifest, bundle, diags)) {
    error = "cannot reconstruct project from manifest:\n" + diags.format();
    return false;
  }
  RunOptions opts = optionsFromManifest(manifest, runDir);
  opts.pluginDirs = pluginSearchDirs(opts.pluginDirs, bundle.projectPath, runDir);
  const SimTime newEnd = branch.getInt("new_end_minute", 0);
  world::World simWorld = bundle.city.world;
  SimulationHandle handle;
  const Json pluginsJson = bundle.effectiveProject.contains("plugins") ? bundle.effectiveProject.at("plugins") : Json::array();
  if (!prepareSimulation(handle, simWorld, pluginsJson, opts.pluginDirs, opts.backend, &error,
                         opts.distributedWorkers, opts.distributedWorkerBackend))
    return false;
  if (!handle.sim.restore(snapshot, *handle.backend, handle.plugins.get(), &error)) return false;
  const std::string tmp = tempRunDir("replay-branch");
  persistence::RunSink sink;
  Json tempManifest = manifest;
  tempManifest["status"] = "running";
  if (tempManifest.contains("result")) tempManifest.asObject().erase("result");
  if (!sink.begin(tmp, tempManifest, &error)) return false;
  if (!snapshot.contains("outputs") || !sink.seedFromCheckpointOutputs(snapshot.at("outputs"), &error)) return false;
  handle.sim.setSink(&sink);
  if (!applyBranchMods(handle.sim, branch.contains("policy_changes") ? branch.at("policy_changes") : Json::object(),
                       branch.contains("scheduled_events") ? branch.at("scheduled_events") : Json::array(), error))
    return false;
  handle.sim.extendRun(newEnd);
  handle.sim.runTo(newEnd);
  handle.sim.finalize();
  sink.close();
  persistence::RunComparison cmp = persistence::compareRuns(runDir, tmp, true);
  std::error_code ec;
  fs::remove_all(tmp, ec);
  report = cmp.toJson();
  report["recorded_run"] = runDir;
  report["replay_mode"] = "branch";
  report["engine_version"] = std::string(core::kEngineVersion);
  if (!cmp.identical) {
    error = cmp.first.describe();
    return false;
  }
  return true;
}

} // namespace civitas::host
