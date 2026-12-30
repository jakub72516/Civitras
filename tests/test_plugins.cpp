#include "test_harness.hpp"

#include "apps/common/sim_host.hpp"
#include "compute/cpu/cpu_backend.hpp"
#include "engine/plugins/plugin_api.hpp"
#include "engine/plugins/plugin_manager.hpp"
#include "formats/city-schema/city_schema.hpp"

#include <dlfcn.h>
#include <string>
#include <vector>

using namespace civitas;
using namespace civitas::core;
using civitas::formats::CompiledCity;
using civitas::formats::Diagnostics;

namespace {

#ifndef CIVITAS_TEST_PLUGIN_PATH
#define CIVITAS_TEST_PLUGIN_PATH ""
#endif

const std::string kPluginPath = CIVITAS_TEST_PLUGIN_PATH;

std::string pluginDir() {
  const std::filesystem::path p(kPluginPath);
  return p.parent_path().string();
}

void testDescriptorAbi() {
  void* handle = dlopen(kPluginPath.c_str(), RTLD_NOW | RTLD_LOCAL);
  CHECK(handle != nullptr);
  if (!handle) {
    std::cerr << "dlopen: " << dlerror() << "\n";
    return;
  }
  using DescriptorFn = const civitas::plugins::PluginDescriptor* (*)();
  auto fn = reinterpret_cast<DescriptorFn>(dlsym(handle, "civitas_plugin_descriptor"));
  CHECK(fn != nullptr);
  if (!fn) {
    dlclose(handle);
    return;
  }
  const civitas::plugins::PluginDescriptor* d = fn();
  CHECK(d != nullptr);
  CHECK_EQ(d->struct_size, sizeof(civitas::plugins::PluginDescriptor));
  CHECK_EQ(std::string(d->name), std::string("green_advisor"));
  CHECK(std::string(d->version) == "1.0.0");
  CHECK_EQ(d->min_api_version, civitas::plugins::kPluginApiVersion);
  CHECK_EQ(d->max_api_version, civitas::plugins::kPluginApiVersion);
  CHECK(std::string(d->schema_version) == std::string("1"));
  CHECK(d->validate != nullptr);
  CHECK(d->init != nullptr);
  CHECK(d->shutdown != nullptr);

  // validate() rejects out-of-range configurations and accepts valid ones.
  char err[256] = {0};
  CHECK_EQ(d->validate("{}", err, sizeof(err)), 0);
  CHECK_EQ(d->validate("{\"boost\": 0.1, \"trigger_aqi\": 30}", err, sizeof(err)), 0);
  CHECK_EQ(d->validate("{\"boost\": 2.0}", err, sizeof(err)), 1);
  CHECK(std::string(err).find("boost") != std::string::npos);
  CHECK_EQ(d->validate("{\"trigger_aqi\": -1}", err, sizeof(err)), 1);
  CHECK_EQ(d->validate("{\"pressure_scale\": 0}", err, sizeof(err)), 1);
  CHECK_EQ(d->validate("{\"enabled\": \"yes\"}", err, sizeof(err)), 1);

  // shutdown resets state without crashing.
  d->shutdown();
  dlclose(handle);
}

void testPluginManagerLoading() {
  world::World world;
  plugins::PluginManager pm;

  // Required plugin found by explicit path.
  std::string err;
  Json entries = Json::array({Json{{"name", "green_advisor"}, {"path", kPluginPath}}});
  CHECK(pm.loadRequested(&world, entries, {}, &err));
  if (!err.empty()) std::cerr << "loadRequested: " << err << "\n";
  CHECK(pm.hasPlugin("green_advisor"));
  CHECK(pm.hasPolicy("green_advisor"));
  CHECK(pm.hasEventHandler("plugin.green_advisor.funding"));

  // Missing required plugin fails with a clear error.
  plugins::PluginManager pm2;
  entries = Json::array({Json{{"name", "does_not_exist"}}});
  CHECK(!pm2.loadRequested(&world, entries, {}, &err));
  CHECK(err.find("does_not_exist") != std::string::npos);

  // Missing optional plugin is tolerated.
  plugins::PluginManager pm3;
  entries = Json::array({Json{{"name", "does_not_exist"}, {"optional", true}}});
  CHECK(pm3.loadRequested(&world, entries, {}, &err));

  // Search directory resolution (green_advisor.so / libgreen_advisor.so).
  plugins::PluginManager pm4;
  entries = Json::array({Json{{"name", "green_advisor"}}});
  CHECK(pm4.loadRequested(&world, entries, {pluginDir()}, &err));
  CHECK(pm4.hasPlugin("green_advisor"));

  // Bad config is rejected before registration (rollback).
  plugins::PluginManager pm5;
  Json badCfg = Json{{"name", "green_advisor"}, {"path", kPluginPath}, {"config", Json{{"boost", 5.0}}}};
  entries = Json::array({badCfg});
  CHECK(!pm5.loadRequested(&world, entries, {}, &err));
  CHECK(err.find("boost") != std::string::npos);
  CHECK(!pm5.hasPlugin("green_advisor"));

  // Invalid entries fail early.
  plugins::PluginManager pm6;
  CHECK(!pm6.loadRequested(&world, Json::array({Json{{"description", "no name"}}}), {}, &err));
  CHECK(!pm6.loadRequested(&world, Json("not an array"), {}, &err));
  CHECK(pm6.loadRequested(&world, Json::array(), {}, &err)); // empty is fine

  pm.shutdownAll();
  pm2.shutdownAll();
  pm3.shutdownAll();
  pm4.shutdownAll();
  pm5.shutdownAll();
  pm6.shutdownAll();
}

void testPluginRunIntegration(const test::TempDir& tmp) {
  Diagnostics d;
  Json project = formats::cityTemplateJson("minimal", d);
  CHECK(!d.hasErrors());
  project["plugins"] = Json::array({Json{{"name", "green_advisor"},
                                         {"config", Json{{"enabled", true}, {"boost", 0.05}, {"trigger_aqi", 20.0}}}}});
  project["scheduled_events"].push_back(
      Json{{"at_minute", 60}, {"type", "plugin.green_advisor.funding"}, {"data", Json{{"amount", 0.4}}}});
  project["scheduled_events"].push_back(
      Json{{"at_minute", 180}, {"type", "plugin.green_advisor.funding"}, {"data", Json::object()}});

  host::ProjectBundle bundle;
  CHECK(host::compileProjectBundle(project, nullptr, bundle, d));
  if (d.hasErrors()) std::cerr << d.format();
  CHECK(!d.hasErrors());

  host::RunOptions opts;
  opts.outDir = tmp.sub("plugin-run");
  opts.hasSeed = true;
  opts.seed = 5;
  opts.hasEndMinute = true;
  opts.endMinute = 240;
  opts.pluginDirs = {pluginDir()};
  host::RunOutcome out;
  CHECK(host::runProject(bundle, opts, out));
  if (!out.ok) std::cerr << "plugin run failed: " << out.error << "\n";
  CHECK(out.ok);

  Json manifest;
  std::string err;
  CHECK(persistence::readRunManifest(opts.outDir, manifest, &err));
  CHECK(manifest.at("plugins").isArray());
  CHECK_EQ(manifest.at("plugins").size(), 1u);
  const Json& p = manifest.at("plugins")[0];
  CHECK_EQ(p.getString("name"), std::string("green_advisor"));
  CHECK_EQ(p.getString("version"), std::string("1.0.0"));
  CHECK(p.getBool("active", false));
  CHECK_EQ(p.getInt("plugin_api_version"), civitas::plugins::kPluginApiVersion);
  CHECK(p.getString("sha256").size() == 64u);

  std::vector<Json> metrics, history;
  CHECK(persistence::readRunMetrics(opts.outDir, metrics, &err));
  CHECK(persistence::readRunHistory(opts.outDir, history, &err));
  CHECK(metrics.back().at("plugin_metrics").contains("green_advisor_pressure"));
  CHECK(metrics.back().at("plugin_metrics").at("green_advisor_pressure").isNumber());
  // The funding event set green_infrastructure to 0.4 at minute 60; the second
  // event (no amount) applies a default step of current + boost = 0.45.
  bool sawAt60 = false, sawAt180 = false;
  for (const auto& m : metrics) {
    if (m.getInt("sim_time") == 60) {
      sawAt60 = true;
      CHECK_NEAR(m.at("policies").at("green_infrastructure").asDouble(), 0.4, 1e-9);
    }
    if (m.getInt("sim_time") == 180) {
      sawAt180 = true;
      CHECK_NEAR(m.at("policies").at("green_infrastructure").asDouble(), 0.45, 1e-9);
    }
  }
  CHECK(sawAt60 && sawAt180);
  bool sawFunding = false;
  for (const auto& h : history)
    if (h.getString("type") == "event.plugin.green_advisor.funding") sawFunding = true;
  CHECK(sawFunding);

  // Replay reproduces the plugin run exactly.
  Json report;
  CHECK(host::replayRun(opts.outDir, report, err));
  if (!err.empty()) std::cerr << "plugin replay: " << err << "\n";
  CHECK(report.getBool("identical", false));

  // In-memory policy hook behaviour: high AQI raises green_infrastructure,
  // bounded by the policy definition.
  compute::CpuBackend backend(compute::DeviceInfo{});
  formats::CompiledCity city;
  Diagnostics cd;
  CHECK(formats::compileCityJson(project, city, cd));
  plugins::PluginManager pm;
  CHECK(pm.loadRequested(&city.world, Json::array({Json{{"name", "green_advisor"}, {"path", kPluginPath}}}), {}, &err));
  RunSettings settings;
  settings.seed = 5;
  settings.end_minute = 240;
  settings.project_name = city.name;
  Simulation sim;
  sim.initialize(city.world, city.scheduled, settings, backend, &pm);
  // Policy hooks run once at initialization. The minimal city's initial AQI
  // (~5) is below the plugin's default trigger (35), so the hook leaves
  // green_infrastructure at its policy-definition default.
  CHECK_NEAR(sim.policies.get("green_infrastructure"), 0.05, 1e-12);
  const Json before = sim.policies.inspect();
  CHECK(before.isArray() && before.size() > 0);
  sim.runTo(240);
  sim.finalize();
  CHECK(sim.invariantState().ok());
  CHECK(sim.policies.get("green_infrastructure") >= 0.0);
  CHECK(sim.policies.get("green_infrastructure") <= 1.0);
  pm.shutdownAll();

  // A run whose required plugin cannot be found fails with a useful error.
  host::ProjectBundle bundle2;
  Json project2 = project;
  project2["plugins"] = Json::array({Json{{"name", "green_advisor"}, {"path", "/nonexistent/definitely_missing.so"}}});
  CHECK(host::compileProjectBundle(project2, nullptr, bundle2, d));
  host::RunOptions opts2 = opts;
  opts2.outDir = tmp.sub("plugin-missing");
  host::RunOutcome missing;
  CHECK(!host::runProject(bundle2, opts2, missing));
  CHECK(missing.error.find("green_advisor") != std::string::npos);
  // An optional plugin that is missing still runs.
  host::ProjectBundle bundle3;
  Json project3 = project;
  project3["plugins"] = Json::array({Json{{"name", "optional_missing_plugin"}, {"optional", true}}});
  CHECK(host::compileProjectBundle(project3, nullptr, bundle3, d));
  host::RunOptions opts3 = opts;
  opts3.outDir = tmp.sub("plugin-optional");
  opts3.pluginDirs = {};
  host::RunOutcome optOut;
  CHECK(host::runProject(bundle3, opts3, optOut));
  CHECK(optOut.ok);
}

} // namespace

int main() {
  if (kPluginPath.empty()) {
    std::cerr << "CIVITAS_TEST_PLUGIN_PATH is empty; skipping plugin tests\n";
    return test::summary("plugins");
  }
  test::TempDir tmp("plugins");
  testDescriptorAbi();
  testPluginManagerLoading();
  testPluginRunIntegration(tmp);
  return test::summary("plugins");
}
