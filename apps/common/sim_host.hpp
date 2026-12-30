// Host-side helpers shared by the Civitas CLI and viewer server: loading and
// compiling project bundles, constructing compute backends and plugin managers,
// and driving deterministic runs, resumes and replay verification through an
// IRunSink-backed run directory.
#pragma once

#include "../../engine/core/engine.hpp"
#include "../../engine/persistence/persistence.hpp"
#include "../../formats/city-schema/city_schema.hpp"
#include "../../formats/scenario-schema/scenario_schema.hpp"

#include <string>
#include <vector>

namespace civitas::host {

using core::Json;
using core::SimTime;

struct ProjectBundle {
  Json projectRaw;       // migrated base project (before scenario)
  Json scenarioRaw;      // migrated scenario, null if none
  Json effectiveProject; // after applying scenario + any variant overrides
  formats::CompiledCity city;
  std::string scenarioName;
  std::string projectPath;
  std::string scenarioPath;
  Json variantOverrides = Json::array();
  std::string variantName;
};

// Reads, migrates and compiles project (+ optional scenario). Diagnostics
// pinpoint migration/validation errors. Never executes arbitrary code.
bool loadProjectBundle(const std::string& projectPath, const std::string& scenarioPath, ProjectBundle& out,
                       formats::Diagnostics& diags);

// Same, from already-parsed JSON values (used by the viewer API and replay).
bool compileProjectBundle(const Json& baseProjectIn, const Json* scenarioIn, ProjectBundle& out,
                          formats::Diagnostics& diags, const Json& variantOverrides = Json::array(),
                          const std::string& variantName = "");

struct RunOptions {
  bool hasSeed = false;
  std::uint64_t seed = 0;
  bool hasEndMinute = false;
  SimTime endMinute = 0;
  bool hasBackend = false;
  std::string backend;
  bool hasMetricEvery = false;
  std::int64_t metricEvery = 30;
  bool hasSnapshotEvery = false;
  std::int64_t snapshotEvery = 60;
  bool disableCheckpoints = false;
  bool recordEvents = true;
  std::vector<std::string> pluginDirs;
  std::string outDir;
  Json extraManifest = Json::object();
  // Optional distributed compute offload (see distributed/transport).
  std::vector<std::string> distributedWorkers;
  std::string distributedWorkerBackend = "cpu";
  bool distributed = false;
};

struct RunOutcome {
  bool ok = false;
  int exitCode = 1;
  std::string error;
  Json manifest = Json::object();
  Json latestMetrics = Json(nullptr);
  std::string outDir;
};

// Resolves plugin search paths for a project path/run dir.
std::vector<std::string> pluginSearchDirs(const std::vector<std::string>& extraDirs, const std::string& projectPath,
                                          const std::string& runDir = "");

// Initializes a simulation with the appropriate backend and plugins. The
// returned holder owns the backend and plugin manager.
struct SimulationHandle {
  std::unique_ptr<compute::IComputeBackend> backend;
  std::unique_ptr<plugins::PluginManager> plugins;
  core::Simulation sim;
  Json computeInfo = Json::object();
};

// Loads plugins described by the effective project and creates the compute
// backend. On failure returns false with a descriptive error.
bool prepareSimulation(SimulationHandle& handle, world::World& worldForPlugins, const Json& pluginsJson,
                       const std::vector<std::string>& searchDirs, const std::string& requestedBackend,
                       std::string* error, const std::vector<std::string>& distributedWorkers = {},
                       const std::string& distributedWorkerBackend = "cpu");

// Builds the deterministic run manifest (civitas.run/v1).
Json buildRunManifest(const ProjectBundle& bundle, const RunOptions& opts, const Json& computeInfo,
                      const Json& pluginMetadata);

bool runProject(const ProjectBundle& bundle, const RunOptions& opts, RunOutcome& out);

// Resumes a run directory from its latest (or given) checkpoint. If
// outDirOverride is non-empty the resumed lineage is written to a new directory,
// otherwise the existing run directory is updated in place.
bool resumeRun(const std::string& runDir, const std::string& outDirOverride, const RunOptions& opts, RunOutcome& out,
               const std::string& checkpointPath = "");

// Re-simulates from the recorded project + scenario + seed + configuration in
// the manifest (never from checkpoints) and compares all metric samples and
// domain events. Returns true when outputs are identical.
bool replayRun(const std::string& runDir, Json& report, std::string& error);

// Replays from a checkpoint to the recorded end and verifies the tail matches
// the recorded outputs. Used to validate checkpoint/resume reproducibility.
bool replayFromCheckpoint(const std::string& runDir, const std::string& checkpointPath, Json& report,
                          std::string& error);

// Branching: restores a checkpoint from an existing run and continues into a
// new run directory with optional runtime policy changes and scheduled events.
struct BranchOptions {
  std::string outDir;
  std::string checkpointPath; // explicit checkpoint; empty = latest or atMinute
  bool hasAtMinute = false;
  SimTime atMinute = 0;
  bool hasEndMinute = false;
  SimTime endMinute = 0;
  bool hasExtendMinutes = false;
  SimTime extendMinutes = 0;
  Json policyChanges = Json::object(); // policy name -> value
  Json scheduledEvents = Json::array(); // objects: {at_minute, type, data, priority?}
  std::string scenarioName;
  Json scenarioJson = Json(nullptr);
  std::vector<std::string> pluginDirs;
};
bool branchRun(const std::string& runDir, const BranchOptions& bopts, RunOutcome& out);
bool replayBranchRun(const std::string& runDir, Json& report, std::string& error);

// Loads (migrates) project/scenario from a manifest and compiles the bundle.
bool loadBundleFromManifest(const Json& manifest, ProjectBundle& bundle, formats::Diagnostics& diags);

// Applies CLI overrides (seed/end/backend/metrics/snapshots) to a bundle's city
// defaults before manifest creation. Returns effective RunSettings.
core::RunSettings deriveRunSettings(const ProjectBundle& bundle, const RunOptions& opts);

std::string runIdFor(const ProjectBundle& bundle, const RunOptions& opts);

} // namespace civitas::host
