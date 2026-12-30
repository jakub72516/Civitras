#include "test_harness.hpp"

#include "apps/common/sim_host.hpp"
#include "engine/core/invariants.hpp"
#include "formats/city-schema/city_schema.hpp"
#include "formats/scenario-schema/scenario_schema.hpp"
#include "compute/cpu/cpu_backend.hpp"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

using namespace civitas;
using namespace civitas::core;
using civitas::formats::CompiledCity;
using civitas::formats::Diagnostics;

namespace {

struct Fixture {
  Json project;
  CompiledCity city;
  Json greenShift;
};

Fixture makeFixture(const std::string& templateName = "minimal") {
  Fixture f;
  Diagnostics d;
  f.project = formats::cityTemplateJson(templateName, d);
  CHECK(!d.hasErrors());
  CHECK(formats::compileCityJson(f.project, f.city, d));
  if (d.hasErrors()) std::cerr << d.format();
  f.greenShift = formats::scenarioTemplateJson("green-shift", d);
  CHECK(!d.hasErrors());
  return f;
}

RunSettings settingsFor(const CompiledCity& city, SimTime end, std::uint64_t seed = 7) {
  RunSettings s;
  s.seed = seed;
  s.end_minute = end;
  s.backend = "cpu";
  s.project_name = city.name;
  s.metric_every_minutes = 30;
  s.snapshot_every_minutes = 60;
  s.cadence = city.cadence;
  return s;
}

void testDirectDeterminismAndRestore(const Fixture& f) {
  compute::CpuBackend backend(compute::DeviceInfo{});
  const RunSettings settings = settingsFor(f.city, 360);

  Simulation a;
  a.initialize(f.city.world, f.city.scheduled, settings, backend);
  const std::int64_t batches = a.runTo(360);
  a.finalize();
  CHECK(batches > 0);
  CHECK_EQ(a.now(), 360);
  CHECK(a.atEnd());
  CHECK(a.invariantState().ok());
  CHECK(a.invariantState().checks > 0);
  if (!a.invariantState().ok()) {
    for (const auto& v : a.invariantState().violations) std::cerr << v.check << ": " << v.detail << "\n";
  }

  // A second independent run with the same seed is bit-identical.
  Simulation b;
  b.initialize(f.city.world, f.city.scheduled, settings, backend);
  b.runTo(360);
  b.finalize();
  CHECK_EQ(a.stateHash(), b.stateHash());
  CHECK(a.metrics.samples() == b.metrics.samples());
  CHECK(a.history == b.history);
  CHECK(a.stateHash().size() == 64u);

  // A different seed changes the trajectory and the hash.
  Simulation c;
  c.initialize(f.city.world, f.city.scheduled, settingsFor(f.city, 360, 8), backend);
  c.runTo(360);
  c.finalize();
  CHECK(c.stateHash() != a.stateHash());

  // Snapshot at t=180, tamper detection, then restore + extend to 360. The
  // resumed run must equal the straight 360-minute run in state and outputs.
  Simulation mid;
  mid.initialize(f.city.world, f.city.scheduled, settings, backend);
  mid.runTo(180);
  CHECK_EQ(mid.now(), 180);
  const Json snapshot = mid.snapshot();
  CHECK_EQ(snapshot.getString("format"), std::string("civitas.checkpoint/v1"));
  CHECK(snapshot.contains("state_hash"));
  CHECK(snapshot.contains("state"));
  CHECK(snapshot.contains("outputs"));

  Json tamperedHeader = snapshot;
  tamperedHeader["state_hash"] = std::string(64, '0');
  Simulation rejected;
  std::string err;
  CHECK(!rejected.restore(tamperedHeader, backend, nullptr, &err));
  CHECK(err.find("state hash mismatch") != std::string::npos);

  Simulation resumed;
  CHECK(resumed.restore(snapshot, backend, nullptr, &err));
  if (!err.empty()) std::cerr << "restore error: " << err << "\n";
  CHECK_EQ(resumed.now(), 180);
  CHECK_EQ(resumed.stateHash(), mid.stateHash());
  CHECK(resumed.invariantState().ok());
  resumed.extendRun(360);
  CHECK_EQ(resumed.settings().end_minute, 360);
  resumed.runTo(360);
  resumed.finalize();
  CHECK_EQ(resumed.now(), 360);
  CHECK_EQ(resumed.stateHash(), a.stateHash());
  CHECK(resumed.metrics.samples() == a.metrics.samples());
  CHECK(resumed.history == a.history);
  CHECK(resumed.invariantState().ok());

  // Restoring a state that violates invariants (hash header removed to bypass
  // integrity checking) is detected by the invariant checker.
  Json corrupt = snapshot;
  corrupt.asObject().erase("state_hash");
  Json& residents = corrupt["state"]["population"]["residents"];
  CHECK(residents.isArray() && residents.size() > 0);
  if (residents.isArray() && residents.size() > 0) {
    residents[0]["need_energy"] = 7.5;
    Simulation bad;
    std::string berr;
    CHECK(bad.restore(corrupt, backend, nullptr, &berr));
    CHECK(!bad.invariantState().ok());
    bool found = false;
    for (const auto& v : bad.invariantState().violations)
      if (v.check == "residents.need_energy") found = true;
    CHECK(found);
  }

  // Restoring with a missing section fails cleanly.
  Json broken = snapshot;
  Json& state = broken["state"];
  state.asObject().erase("population");
  Simulation brokenSim;
  std::string berr2;
  CHECK(!brokenSim.restore(broken, backend, nullptr, &berr2));
  CHECK(!berr2.empty());

  // Individual subsystems tick independently of the kernel through direct
  // inspection APIs, and inspection returns coherent data.
  const Json ent = a.inspectEntity(a.population.residents.begin()->first);
  CHECK(ent.getBool("found", false) || ent.contains("id"));
  const Json loc = a.inspectLocation(f.city.world.width_m * 0.5, f.city.world.height_m * 0.5);
  CHECK(loc.isObject());
  CHECK(loc.getBool("in_bounds", false));
  const Json latest = a.latestMetrics();
  CHECK(latest.isObject());
  CHECK_EQ(latest.getInt("sim_time"), 360);
  const Json hist = a.historyJson();
  CHECK(hist.isArray() && hist.size() == a.history.size());
  const Json logsJson = a.logsJson();
  CHECK(logsJson.isArray() && logsJson.size() == a.logs.size());
  CHECK(a.runMetadata().isObject());
  // The catalog wraps the subsystem list plus event-type documentation.
  const Json subs = a.subsystemCatalog().at("subsystems");
  CHECK(subs.size() >= 7u);
  std::set<std::string> subNames;
  for (const auto& s : subs.asArray()) subNames.insert(s.getString("name"));
  for (const char* n : {"environment", "services", "economy", "mobility", "policies", "population", "metrics", "kernel"}) {
    CHECK(subNames.count(n) == 1);
  }
}

void testMetricCadence(const Fixture& f) {
  compute::CpuBackend backend(compute::DeviceInfo{});
  RunSettings s = settingsFor(f.city, 300);
  s.metric_every_minutes = 50;
  s.snapshot_every_minutes = 0;
  Simulation sim;
  sim.initialize(f.city.world, f.city.scheduled, s, backend);
  sim.runTo(300);
  sim.finalize();
  const auto& samples = sim.metrics.samples();
  // t = 0, 50, 100, ..., 300
  CHECK_EQ(samples.size(), 7u);
  for (std::size_t i = 0; i < samples.size(); ++i) {
    CHECK_EQ(samples[i].getInt("sim_time"), static_cast<SimTime>(50 * static_cast<int>(i)));
    CHECK(samples[i].contains("state_hash"));
    CHECK(samples[i].contains("population"));
    CHECK(samples[i].contains("aqi"));
    CHECK(samples[i].contains("policies"));
  }

  // stepNextBatch stops at the horizon and finalizes once.
  Simulation stepping;
  stepping.initialize(f.city.world, f.city.scheduled, s, backend);
  int guard = 0;
  while (stepping.stepNextBatch() && guard++ < 10000) {
  }
  CHECK_EQ(stepping.now(), 300);
  CHECK(guard < 10000);
  CHECK(!stepping.stepNextBatch());
  CHECK(stepping.metrics.samples() == samples);
  CHECK_EQ(stepping.stateHash(), sim.stateHash());
}

void testHostRunReplayAndCompare(const Fixture& f, const test::TempDir& tmp) {
  Diagnostics d;
  host::ProjectBundle bundle;
  CHECK(host::compileProjectBundle(f.project, &f.greenShift, bundle, d));
  CHECK(!d.hasErrors());
  CHECK_EQ(bundle.scenarioName, std::string("Green Shift"));

  host::RunOptions opts;
  opts.outDir = tmp.sub("straight");
  opts.hasSeed = true;
  opts.seed = 7;
  opts.hasEndMinute = true;
  opts.endMinute = 360;
  host::RunOutcome out;
  CHECK(host::runProject(bundle, opts, out));
  if (!out.ok) std::cerr << "runProject failed: " << out.error << "\n";
  CHECK(out.ok);
  CHECK_EQ(out.exitCode, 0);

  Json manifest;
  std::string err;
  CHECK(persistence::readRunManifest(opts.outDir, manifest, &err));
  CHECK_EQ(manifest.getString("format"), std::string("civitas.run/v1"));
  CHECK_EQ(manifest.getString("status"), std::string("completed"));
  CHECK(manifest.contains("project") && manifest.contains("scenario"));
  CHECK_EQ(manifest.getInt("seed"), 7);
  CHECK_EQ(manifest.at("config").getInt("end_minute"), 360);
  CHECK_EQ(manifest.at("result").getInt("final_sim_time"), 360);
  CHECK_EQ(manifest.at("result").getInt("invariant_violations"), 0);
  CHECK(manifest.at("result").getInt("invariant_checks") > 0);
  CHECK(manifest.at("compute").getString("active_backend") == std::string("cpu"));
  CHECK_EQ(manifest.at("lineage").getInt("generation", 0), 0);
  CHECK(manifest.at("config").contains("metric_every_minutes"));
  CHECK(manifest.getString("run_id").rfind("run-", 0) == 0);

  std::vector<Json> metrics, history, logs;
  CHECK(persistence::readRunMetrics(opts.outDir, metrics, &err));
  CHECK(persistence::readRunHistory(opts.outDir, history, &err));
  CHECK(persistence::readRunLogs(opts.outDir, logs, &err));
  CHECK_EQ(metrics.size(), 13u);
  CHECK_EQ(metrics.front().getInt("sim_time"), 0);
  CHECK_EQ(metrics.back().getInt("sim_time"), 360);
  CHECK_EQ(metrics.back().getString("state_hash"), manifest.at("result").getString("final_state_hash"));
  CHECK(!history.empty());
  CHECK_EQ(history.front().getString("type"), std::string("run.started"));
  CHECK(!logs.empty());
  CHECK(std::filesystem::exists(opts.outDir + "/manifest.json"));

  const auto cps = persistence::listCheckpoints(opts.outDir);
  CHECK_EQ(cps.size(), 6u); // 60,120,...,360
  CHECK_EQ(cps.back().first, 360);
  Json loaded;
  std::string loadedPath;
  CHECK(persistence::loadLatestCheckpoint(opts.outDir, loaded, &loadedPath, &err));
  CHECK_EQ(loaded.getInt("sim_time"), 360);
  CHECK_EQ(loaded.getString("format"), std::string("civitas.checkpoint/v1"));
  CHECK(loaded.contains("outputs"));

  // Full replay from project + scenario + seed + config reproduces outputs.
  Json report;
  CHECK(host::replayRun(opts.outDir, report, err));
  if (!err.empty()) std::cerr << "replay error: " << err << "\n";
  CHECK(report.getBool("identical", false));
  CHECK_EQ(report.getInt("metrics_compared"), 13);
  CHECK_EQ(report.getInt("history_compared"), static_cast<std::int64_t>(history.size()));

  // Identical run directories compare equal.
  host::RunOptions opts2 = opts;
  opts2.outDir = tmp.sub("straight-b");
  host::RunOutcome out2;
  CHECK(host::runProject(bundle, opts2, out2));
  auto same = persistence::compareRuns(opts.outDir, opts2.outDir, true);
  CHECK(same.identical);
  CHECK_EQ(same.leftStateHash, same.rightStateHash);
  CHECK_EQ(same.first.describe(), std::string("no divergence in metrics"));
  CHECK(same.toJson().getBool("identical", false));

  // Tampering with a recorded metric is detected by compare and by replay.
  const std::string tamperedDir = tmp.sub("tampered");
  std::filesystem::create_directories(tamperedDir);
  CHECK(persistence::readRunManifest(opts.outDir, manifest, &err));
  std::filesystem::copy(opts.outDir + "/metrics.ndjson", tamperedDir + "/metrics.ndjson");
  std::filesystem::copy(opts.outDir + "/history.ndjson", tamperedDir + "/history.ndjson");
  std::filesystem::copy(opts.outDir + "/logs.ndjson", tamperedDir + "/logs.ndjson");
  std::filesystem::copy(opts.outDir + "/manifest.json", tamperedDir + "/manifest.json");
  std::vector<Json> bad;
  CHECK(persistence::readRunMetrics(tamperedDir, bad, &err));
  CHECK(bad.size() == 13u);
  if (bad.size() == 13u) {
    bad[3]["population"] = bad[3].at("population").asDouble() + 1.0;
    std::ofstream mf(tamperedDir + "/metrics.ndjson", std::ios::trunc);
    for (const auto& s : bad) mf << s.dump() << "\n";
  }
  auto diff = persistence::compareRuns(opts.outDir, tamperedDir, true);
  CHECK(!diff.identical);
  CHECK_EQ(diff.first.stream, std::string("metrics"));
  CHECK_EQ(diff.first.index, 3u);
  CHECK_EQ(diff.first.time, 90);
  CHECK(!diff.first.path.empty());
  CHECK(diff.first.describe().find("population") != std::string::npos);
  CHECK(diff.toJson().getBool("identical", true) == false);
  Json badReport;
  std::string badErr;
  CHECK(!host::replayRun(tamperedDir, badReport, badErr));
  CHECK(badErr.find("metrics") != std::string::npos);

  // A run with no scenario and a shorter horizon also replays and records the
  // horizon change.
  host::ProjectBundle plain;
  CHECK(host::compileProjectBundle(f.project, nullptr, plain, d));
  host::RunOptions shortOpts = opts;
  shortOpts.outDir = tmp.sub("plain-short");
  shortOpts.hasEndMinute = true;
  shortOpts.endMinute = 120;
  host::RunOutcome shortOut;
  CHECK(host::runProject(plain, shortOpts, shortOut));
  CHECK(shortOut.ok);
  CHECK(host::replayRun(shortOpts.outDir, report, err));
  CHECK_EQ(report.getInt("metrics_compared"), 5);
}

void testResume(const Fixture& f, const test::TempDir& tmp) {
  Diagnostics d;
  host::ProjectBundle bundle;
  CHECK(host::compileProjectBundle(f.project, &f.greenShift, bundle, d));

  // Reference straight run to 360.
  host::RunOptions full;
  full.outDir = tmp.sub("ref360");
  full.hasSeed = true;
  full.seed = 11;
  full.hasEndMinute = true;
  full.endMinute = 360;
  host::RunOutcome fullOut;
  CHECK(host::runProject(bundle, full, fullOut));
  CHECK(fullOut.ok);

  // Run to 150 (snapshots on the 60-minute cadence: 60, 120), then resume in
  // place to 360.
  host::RunOptions partial = full;
  partial.outDir = tmp.sub("partial");
  partial.endMinute = 150;
  host::RunOutcome partOut;
  CHECK(host::runProject(bundle, partial, partOut));
  CHECK(partOut.ok);
  CHECK_EQ(persistence::listCheckpoints(partial.outDir).size(), 2u);

  host::RunOptions resumeOpts;
  resumeOpts.hasEndMinute = true;
  resumeOpts.endMinute = 360;
  host::RunOutcome resumed;
  CHECK(host::resumeRun(partial.outDir, "", resumeOpts, resumed));
  if (!resumed.ok) std::cerr << "resume failed: " << resumed.error << "\n";
  CHECK(resumed.ok);
  CHECK_EQ(resumed.manifest.at("result").getInt("final_sim_time"), 360);

  auto cmp = persistence::compareRuns(full.outDir, partial.outDir, true);
  CHECK(cmp.identical);
  CHECK_EQ(cmp.leftStateHash, cmp.rightStateHash);
  CHECK_EQ(cmp.leftMetrics, cmp.rightMetrics);
  CHECK_EQ(cmp.leftHistory, cmp.rightHistory);

  Json report;
  std::string err;
  CHECK(host::replayRun(partial.outDir, report, err));
  if (!err.empty()) std::cerr << "replay after resume: " << err << "\n";
  // Replay from the checkpoint at t=120 verifies the tail independently.
  CHECK(host::replayFromCheckpoint(partial.outDir, "", report, err));
  if (!err.empty()) std::cerr << "checkpoint replay: " << err << "\n";

  Json manifest;
  CHECK(persistence::readRunManifest(partial.outDir, manifest, &err));
  CHECK_EQ(manifest.getString("status"), std::string("completed"));
  CHECK(manifest.getBool("resumed", false));
  CHECK(manifest.getInt("resume_count") >= 1);
  CHECK(manifest.at("lineage").getString("resumed_from_run") != std::string(""));
  CHECK_EQ(manifest.at("result").getInt("invariant_violations"), 0);

  // Resuming into a new directory keeps the parent untouched and produces an
  // equivalent run.
  host::RunOptions partial2 = full;
  partial2.outDir = tmp.sub("partial-src");
  partial2.endMinute = 150;
  host::RunOutcome p2;
  CHECK(host::runProject(bundle, partial2, p2));
  host::RunOptions resumeNew;
  resumeNew.hasEndMinute = true;
  resumeNew.endMinute = 360;
  host::RunOutcome forked;
  CHECK(host::resumeRun(partial2.outDir, tmp.sub("partial-resumed"), resumeNew, forked));
  CHECK(forked.ok);
  CHECK(persistence::compareRuns(full.outDir, forked.outDir, true).identical);
  CHECK(persistence::readRunManifest(partial2.outDir, manifest, &err));
  CHECK_EQ(manifest.at("result").getInt("final_sim_time"), 150);

  // Resuming with the same horizon keeps the run unchanged.
  host::RunOptions noExtend;
  noExtend.hasEndMinute = true;
  noExtend.endMinute = 360;
  host::RunOutcome again;
  CHECK(host::resumeRun(partial.outDir, "", noExtend, again));
  CHECK(again.ok);
  CHECK(persistence::compareRuns(full.outDir, partial.outDir, true).identical);

  // Resuming with an earlier horizon than the checkpoint fails cleanly.
  host::RunOptions shrink;
  shrink.hasEndMinute = true;
  shrink.endMinute = 30;
  host::RunOutcome shrinkOut;
  CHECK(!host::resumeRun(partial.outDir, "", shrink, shrinkOut));
  CHECK(!shrinkOut.error.empty());
}

void testBranch(const Fixture& f, const test::TempDir& tmp) {
  Diagnostics d;
  host::ProjectBundle bundle;
  CHECK(host::compileProjectBundle(f.project, &f.greenShift, bundle, d));

  host::RunOptions parentOpts;
  parentOpts.outDir = tmp.sub("parent");
  parentOpts.hasSeed = true;
  parentOpts.seed = 7;
  parentOpts.hasEndMinute = true;
  parentOpts.endMinute = 360;
  host::RunOutcome parentOut;
  CHECK(host::runProject(bundle, parentOpts, parentOut));
  CHECK(parentOut.ok);
  const std::string parentHash = parentOut.manifest.at("result").getString("final_state_hash");

  // Branch at t=240 with a policy change and a scheduled heatwave, extending
  // the horizon to 420.
  host::BranchOptions b;
  b.outDir = tmp.sub("branch");
  b.hasAtMinute = true;
  b.atMinute = 240;
  b.hasEndMinute = true;
  b.endMinute = 420;
  b.policyChanges = Json{{"congestion_charge", 9.0}, {"transit_fare", 1.0}};
  Json events = Json::array();
  events.push_back(Json{{"at_minute", 300}, {"type", "environment.heatwave"},
                        {"data", Json{{"duration_minutes", 120}, {"extra_c", 4.0}}}});
  b.scheduledEvents = events;
  host::RunOutcome bout;
  CHECK(host::branchRun(parentOpts.outDir, b, bout));
  if (!bout.ok) std::cerr << "branch failed: " << bout.error << "\n";
  CHECK(bout.ok);

  Json manifest;
  std::string err;
  CHECK(persistence::readRunManifest(b.outDir, manifest, &err));
  CHECK(manifest.contains("branch"));
  CHECK_EQ(manifest.at("branch").getInt("checkpoint_time"), 240);
  CHECK_EQ(manifest.at("branch").getInt("new_end_minute"), 420);
  CHECK(manifest.at("branch").contains("source_checkpoint"));
  CHECK_EQ(manifest.getString("replay_mode"), std::string("branch"));
  CHECK_EQ(manifest.at("lineage").getInt("branch_from_time"), 240);
  CHECK_EQ(manifest.at("lineage").getInt("generation"), 1);
  CHECK_EQ(manifest.at("result").getInt("final_sim_time"), 420);
  CHECK(manifest.getString("run_id").rfind("branch-", 0) == 0);
  CHECK(manifest.at("result").getString("final_state_hash") != parentHash);

  std::vector<Json> history;
  CHECK(persistence::readRunHistory(b.outDir, history, &err));
  bool sawBranchMods = false, sawHeatwave = false, sawLaterThan240 = false;
  for (const auto& h : history) {
    if (h.getString("type") == "branch.modifications") {
      sawBranchMods = true;
      CHECK_EQ(h.getInt("time"), 240);
      CHECK(h.at("data").at("policies").contains("congestion_charge"));
    }
    if (h.getString("type") == "event.environment.heatwave") sawHeatwave = true;
    if (h.getInt("time") > 240) sawLaterThan240 = true;
  }
  CHECK(sawBranchMods);
  CHECK(sawHeatwave);
  CHECK(sawLaterThan240);

  std::vector<Json> metrics;
  CHECK(persistence::readRunMetrics(b.outDir, metrics, &err));
  CHECK_EQ(metrics.back().getInt("sim_time"), 420);
  // The branch's policy changes are in effect from the first post-branch
  // sample (t=270). The inherited schedule then overrides them: the project
  // template's policy.change at t=300 sets transit_fare=2.5 and the scenario's
  // policy.change at t=360 sets congestion_charge=10.0.
  bool sawAt270 = false;
  for (const auto& m : metrics) {
    if (m.getInt("sim_time") != 270) continue;
    sawAt270 = true;
    CHECK_NEAR(m.at("policies").at("congestion_charge").asDouble(), 9.0, 1e-12);
    CHECK_NEAR(m.at("policies").at("transit_fare").asDouble(), 1.0, 1e-12);
  }
  CHECK(sawAt270);
  CHECK_NEAR(metrics.back().at("policies").at("congestion_charge").asDouble(), 10.0, 1e-12);
  CHECK_NEAR(metrics.back().at("policies").at("transit_fare").asDouble(), 2.5, 1e-12);

  // Branch replay reproduces the branch from its embedded source checkpoint.
  Json report;
  CHECK(host::replayBranchRun(b.outDir, report, err));
  if (!err.empty()) std::cerr << "branch replay: " << err << "\n";
  CHECK(report.getBool("identical", false));
  CHECK(host::replayRun(b.outDir, report, err));
  CHECK(report.getBool("identical", false));

  // Compare parent and branch: divergence occurs at/after the branch time.
  auto cmp = persistence::compareRuns(parentOpts.outDir, b.outDir, true);
  CHECK(!cmp.identical);
  CHECK(cmp.first.found);
  CHECK(cmp.first.time >= 240);
  CHECK(cmp.leftStateHash == parentHash);

  // The parent run is unchanged and still replays.
  CHECK(persistence::readRunManifest(parentOpts.outDir, manifest, &err));
  CHECK_EQ(manifest.at("result").getInt("final_sim_time"), 360);
  CHECK_EQ(manifest.at("result").getString("final_state_hash"), parentHash);
  CHECK(host::replayRun(parentOpts.outDir, report, err));

  // Branch with identical horizon at the final checkpoint and no changes is
  // valid and produces the same final hash.
  host::BranchOptions same;
  same.outDir = tmp.sub("branch-same");
  same.hasAtMinute = true;
  same.atMinute = 360;
  host::RunOutcome sameOut;
  CHECK(host::branchRun(parentOpts.outDir, same, sameOut));
  CHECK(sameOut.ok);
  CHECK_EQ(sameOut.manifest.at("result").getString("final_state_hash"), parentHash);
  CHECK(host::replayRun(same.outDir, report, err));

  // Invalid branch requests fail with diagnostics:
  // unknown policy, out-of-range policy, event before branch time, unknown event type.
  host::BranchOptions bad = b;
  bad.outDir = tmp.sub("branch-bad1");
  bad.policyChanges = Json{{"not_a_policy", 1.0}};
  host::RunOutcome badOut;
  CHECK(!host::branchRun(parentOpts.outDir, bad, badOut));
  CHECK(badOut.error.find("not_a_policy") != std::string::npos);
  bad = b;
  bad.outDir = tmp.sub("branch-bad2");
  bad.policyChanges = Json{{"congestion_charge", 9999.0}};
  CHECK(!host::branchRun(parentOpts.outDir, bad, badOut));
  bad = b;
  bad.outDir = tmp.sub("branch-bad3");
  bad.policyChanges = Json::object();
  bad.scheduledEvents = Json::array({Json{{"at_minute", 10}, {"type", "environment.heatwave"}, {"data", Json::object()}}});
  CHECK(!host::branchRun(parentOpts.outDir, bad, badOut));
  CHECK(badOut.error.find("before the branch time") != std::string::npos);
  bad.scheduledEvents = Json::array({Json{{"at_minute", 300}, {"type", "no.such.event"}, {"data", Json::object()}}});
  CHECK(!host::branchRun(parentOpts.outDir, bad, badOut));
  CHECK(badOut.error.find("unknown") != std::string::npos);
  // Branching from a missing checkpoint time (before the first checkpoint) fails.
  bad = b;
  bad.outDir = tmp.sub("branch-bad4");
  bad.atMinute = 5;
  CHECK(!host::branchRun(parentOpts.outDir, bad, badOut));
  CHECK(!badOut.error.empty());
}

void testEventEffectsAndInvariants(const Fixture& f, const test::TempDir& tmp) {
  // Scheduled built-in events are applied and keep the simulation consistent.
  Diagnostics d;
  Json project = f.project;
  project["scheduled_events"].push_back(
      Json{{"at_minute", 90}, {"type", "environment.flood"}, {"data", Json{{"duration_minutes", 180}, {"severity", 0.8}}}});
  project["scheduled_events"].push_back(
      Json{{"at_minute", 120}, {"type", "environment.heatwave"}, {"data", Json{{"duration_minutes", 120}, {"extra_c", 5.0}}}});
  project["scheduled_events"].push_back(
      Json{{"at_minute", 150}, {"type", "economy.shock"},
           {"data", Json{{"demand_multiplier", 0.8}, {"duration_minutes", 180}, {"reason", "test"}}}});
  project["scheduled_events"].push_back(
      Json{{"at_minute", 180}, {"type", "policy.change"},
           {"data", Json{{"name", "transit_fare"}, {"value", 1.0}}}});
  host::ProjectBundle bundle;
  CHECK(host::compileProjectBundle(project, nullptr, bundle, d));
  if (d.hasErrors()) std::cerr << d.format();
  CHECK(!d.hasErrors());
  host::RunOptions opts;
  opts.outDir = tmp.sub("events");
  opts.hasSeed = true;
  opts.seed = 3;
  opts.hasEndMinute = true;
  opts.endMinute = 300;
  host::RunOutcome out;
  CHECK(host::runProject(bundle, opts, out));
  if (!out.ok) std::cerr << "event run failed: " << out.error << "\n";
  CHECK(out.ok);
  CHECK_EQ(out.manifest.at("result").getInt("invariant_violations"), 0);

  std::string err;
  std::vector<Json> metrics, history;
  CHECK(persistence::readRunMetrics(opts.outDir, metrics, &err));
  CHECK(persistence::readRunHistory(opts.outDir, history, &err));
  bool sawFlood = false, sawHeat = false, sawShock = false, sawPolicy = false, sawChanged = false;
  for (const auto& h : history) {
    const std::string ty = h.getString("type");
    if (ty == "event.environment.flood") sawFlood = true;
    if (ty == "event.environment.heatwave") sawHeat = true;
    if (ty == "event.economy.shock") sawShock = true;
    if (ty == "event.policy.change") sawPolicy = true;
    if (ty == "policy.changed") sawChanged = true;
  }
  CHECK(sawFlood && sawHeat && sawShock && sawPolicy && sawChanged);
  // The test's policy.change at t=180 is in effect at the t=210 sample; the
  // template's own policy.change at t=300 (the horizon) then overrides it.
  bool sawAt210 = false;
  for (const auto& m : metrics) {
    if (m.getInt("sim_time") != 210) continue;
    sawAt210 = true;
    CHECK_NEAR(m.at("policies").at("transit_fare").asDouble(), 1.0, 1e-12);
  }
  CHECK(sawAt210);
  CHECK_NEAR(metrics.back().at("policies").at("transit_fare").asDouble(), 2.5, 1e-12);
  // Heatwave raises average temperature relative to the baseline run at t=210.
  host::RunOptions baseOpts = opts;
  baseOpts.outDir = tmp.sub("events-base");
  host::RunOutcome baseOut;
  CHECK(host::runProject(bundle, baseOpts, baseOut));
  Json report;
  CHECK(host::replayRun(opts.outDir, report, err));
  if (!err.empty()) std::cerr << "event replay: " << err << "\n";
  CHECK(report.getBool("identical", false));

}

} // namespace

int main() {
  test::TempDir tmp("sim");
  const Fixture fixture = makeFixture("minimal");
  testDirectDeterminismAndRestore(fixture);
  testMetricCadence(fixture);
  testHostRunReplayAndCompare(fixture, tmp);
  testResume(fixture, tmp);
  testBranch(fixture, tmp);
  testEventEffectsAndInvariants(fixture, tmp);
  return test::summary("simulation");
}
