#include "test_harness.hpp"

#include "formats/city-schema/city_schema.hpp"
#include "formats/scenario-schema/scenario_schema.hpp"
#include "formats/result-schema/result_schema.hpp"

#include <algorithm>
#include <string>
#include <vector>

using namespace civitas;
using namespace civitas::formats;
using core::Json;

namespace {

bool hasDiagAt(const Diagnostics& d, const std::string& severity, const std::string& path) {
  for (const auto& item : d.items) {
    if (item.severity == severity && item.path == path) return true;
  }
  return false;
}

std::string diagText(const Diagnostics& d) { return d.format(); }

void testCityTemplatesCompile() {
  const auto names = cityTemplateNames();
  CHECK(names.size() >= 3);
  for (const auto& t : {"minimal", "gridtown", "riverside"}) {
    CHECK(std::find(names.begin(), names.end(), t) != names.end());
  }
  for (const auto& name : names) {
    Diagnostics diags;
    Json doc = cityTemplateJson(name, diags);
    CHECK(diags.errorCount() == 0);
    CHECK_EQ(doc.getString("schema"), std::string("civitas.city/v1"));
    diags = Diagnostics{};
    CompiledCity city;
    const bool ok = compileCityJson(doc, city, diags);
    if (!ok) std::cerr << "template " << name << " failed:\n" << diagText(diags);
    CHECK(ok);
    CHECK(!city.name.empty());
    CHECK(city.world.parcels.size() > 0);
    CHECK(city.world.nodes.size() > 0);
    CHECK(city.world.edges.size() > 0);
    CHECK(city.default_end_minute >= 1);
    // Round-trip through the JSON serializer does not change validity.
    auto parsed = Json::tryParse(doc.dump());
    CHECK(parsed.ok);
    Diagnostics diags2;
    CompiledCity city2;
    CHECK(compileCityJson(parsed.value, city2, diags2));
    CHECK_EQ(city2.world.parcels.size(), city.world.parcels.size());
  }
  Diagnostics diags;
  Json missing = cityTemplateJson("does-not-exist", diags);
  CHECK(diags.hasErrors());
  CHECK(missing.isNull());
}

void testCityValidationDiagnostics() {
  Diagnostics d;
  CompiledCity city;

  // Wrong root type.
  CHECK(!compileCityJson(Json::array(), city, d));
  CHECK(hasDiagAt(d, "error", ""));

  // Missing schema fails fast with a precise path.
  d = Diagnostics{};
  Json p = cityTemplateJson("minimal", d);
  p.asObject().erase("schema");
  p.asObject().erase("name");
  d = Diagnostics{};
  CHECK(!compileCityJson(p, city, d));
  CHECK(hasDiagAt(d, "error", "/schema"));

  // Missing name is reported on its own.
  p = cityTemplateJson("minimal", d);
  p.asObject().erase("name");
  d = Diagnostics{};
  CHECK(!compileCityJson(p, city, d));
  CHECK(hasDiagAt(d, "error", "/name"));

  // Unsupported schema version.
  d = Diagnostics{};
  p = cityTemplateJson("minimal", d);
  p["schema"] = "civitas.city/v99";
  d = Diagnostics{};
  CHECK(!compileCityJson(p, city, d));
  CHECK(hasDiagAt(d, "error", "/schema"));

  // Precise paths for nested errors.
  d = Diagnostics{};
  p = cityTemplateJson("minimal", d);
  p["run"]["metric_every_minutes"] = 0;
  p["start_minute_of_day"] = 2000;
  p["seed"] = -5;
  d = Diagnostics{};
  CHECK(!compileCityJson(p, city, d));
  CHECK(hasDiagAt(d, "error", "/run/metric_every_minutes"));
  CHECK(hasDiagAt(d, "error", "/start_minute_of_day"));
  CHECK(hasDiagAt(d, "error", "/seed"));

  // Duplicate node ids and unknown edge endpoints.
  d = Diagnostics{};
  p = cityTemplateJson("minimal", d);
  const Json node = p.at("network").at("nodes")[0];
  p["network"]["nodes"].push_back(node);
  Json badEdge = Json{{"id", "bad-edge"}, {"from", "no-such-node"}, {"to", node.at("id")}, {"kind", "road"}};
  p["network"]["edges"].push_back(badEdge);
  d = Diagnostics{};
  CHECK(!compileCityJson(p, city, d));
  // The duplicate node sits at the end of the array; the bad edge likewise.
  CHECK(hasDiagAt(d, "error", "/network/nodes/" + std::to_string(p.at("network").at("nodes").size() - 1) + "/id"));
  CHECK(hasDiagAt(d, "error", "/network/edges/" + std::to_string(p.at("network").at("edges").size() - 1) + "/from"));

  // Invalid zone and duplicate parcel ids report the element path.
  d = Diagnostics{};
  p = cityTemplateJson("minimal", d);
  p["parcels"][0]["zone"] = "moon-base";
  p["parcels"][1]["id"] = p["parcels"][0]["id"].asString();
  d = Diagnostics{};
  CHECK(!compileCityJson(p, city, d));
  CHECK(hasDiagAt(d, "error", "/parcels/0/zone"));
  CHECK(hasDiagAt(d, "error", "/parcels/1/id"));

  // Unknown policy names are reported, and invalid policy values too.
  d = Diagnostics{};
  p = cityTemplateJson("minimal", d);
  p["policies"]["not_a_policy"] = 1.0;
  p["policies"]["congestion_charge"] = -3.0;
  d = Diagnostics{};
  CHECK(!compileCityJson(p, city, d));
  CHECK(hasDiagAt(d, "error", "/policies/not_a_policy"));
  CHECK(hasDiagAt(d, "error", "/policies/congestion_charge"));

  // Scheduled event with a negative time and an unknown type.
  d = Diagnostics{};
  p = cityTemplateJson("minimal", d);
  p["scheduled_events"].push_back(Json{{"at_minute", -1}, {"type", "environment.flood"}, {"data", Json::object()}});
  p["scheduled_events"].push_back(Json{{"at_minute", 10}, {"type", "evil.execute_code"}, {"data", Json::object()}});
  d = Diagnostics{};
  CHECK(!compileCityJson(p, city, d));
  // The template already ships one event; the two broken ones follow it.
  const std::size_t nEv = p.at("scheduled_events").size();
  CHECK(hasDiagAt(d, "error", "/scheduled_events/" + std::to_string(nEv - 2) + "/at_minute"));
  CHECK(hasDiagAt(d, "error", "/scheduled_events/" + std::to_string(nEv - 1) + "/type"));

  // Warnings do not fail compilation.
  d = Diagnostics{};
  p = Json{{"schema", "civitas.city/v1"}, {"name", "Tiny"}};
  CHECK(compileCityJson(p, city, d));
  CHECK(d.hasWarnings());
}

void testCityMigration() {
  // v0 documents migrate to v1 with informative diagnostics.
  Json v0 = Json::object();
  v0["schema"] = "civitas.city/v0";
  v0["name"] = "Legacy";
  v0["size"] = Json::array();
  v0["size"].push_back(500.0);
  v0["size"].push_back(400.0);
  v0["blocks"] = Json::array();
  v0["blocks"].push_back(Json{{"key", "b1"}, {"position", Json::array({10.0, 20.0, 100.0, 80.0})}, {"kind", "residential"}, {"storeys", 3}});
  Diagnostics d;
  CHECK(migrateCityJson(v0, d));
  CHECK(!d.hasErrors());
  CHECK(hasDiagAt(d, "info", "/schema"));
  CHECK_EQ(v0.getString("schema"), std::string("civitas.city/v1"));
  CHECK(v0.contains("parcels"));
  CHECK(v0.contains("world"));
  const Json& p = v0.at("parcels")[0];
  CHECK_EQ(p.getString("id"), std::string("b1"));
  CHECK_EQ(p.getString("zone"), std::string("residential"));
  CHECK_EQ(p.getInt("floors"), 3);
  CHECK(p.contains("rect"));
  // Already-migrated documents are a no-op.
  Diagnostics d2;
  CHECK(migrateCityJson(v0, d2));
  CHECK_EQ(d2.items.size(), 0u);
  // Unknown schema fails with a clear error.
  Json future = Json{{"schema", "civitas.city/v42"}, {"name", "X"}};
  Diagnostics d3;
  CHECK(!migrateCityJson(future, d3));
  CHECK(d3.hasErrors());
}

void testOverrideOps() {
  Json doc = Json{{"a", 1}, {"policies", Json{{"fare", 2.0}, {"tax", 0.2}}}, {"list", Json::array({1, 2})}};
  Diagnostics d;
  std::vector<Json> ops = {
      Json{{"op", "set"}, {"path", "/a"}, {"value", 5}},
      Json{{"op", "set"}, {"path", "/policies/fare"}, {"value", 3.5}},
      Json{{"op", "add"}, {"path", "/created"}, {"value", true}},
      Json{{"op", "append"}, {"path", "/list"}, {"value", Json::array({3, 4})}},
      Json{{"op", "merge"}, {"path", "/policies"}, {"value", Json{{"subsidy", 0.5}}}},
  };
  CHECK(applyOverrideOps(doc, ops, d));
  if (d.hasErrors()) std::cerr << diagText(d);
  CHECK(!d.hasErrors());
  CHECK_EQ(doc.at("a").asInt(), 5);
  CHECK_NEAR(doc.at("policies").at("fare").asDouble(), 3.5, 1e-12);
  CHECK_NEAR(doc.at("policies").at("tax").asDouble(), 0.2, 1e-12);
  CHECK_NEAR(doc.at("policies").at("subsidy").asDouble(), 0.5, 1e-12);
  CHECK_EQ(doc.at("created").asBool(), true);
  CHECK_EQ(doc.at("list").size(), 4u);

  // replace requires an existing target; set creates it; remove deletes it.
  Diagnostics d2;
  std::vector<Json> ops2 = {
      Json{{"op", "replace"}, {"path", "/missing"}, {"value", 1}},
      Json{{"op", "remove"}, {"path", "/also_missing"}},
  };
  CHECK(!applyOverrideOps(doc, ops2, d2));
  CHECK(hasDiagAt(d2, "error", "/overrides/0/path"));
  CHECK(hasDiagAt(d2, "error", "/overrides/1/path"));

  Diagnostics d3;
  std::vector<Json> ops3 = {
      Json{{"op", "replace"}, {"path", "/a"}, {"value", 9}},
      Json{{"op", "remove"}, {"path", "/created"}},
  };
  CHECK(applyOverrideOps(doc, ops3, d3));
  CHECK_EQ(doc.at("a").asInt(), 9);
  CHECK(!doc.contains("created"));

  // RFC 6901 escaping: ~1 -> '/', ~0 -> '~'.
  Json esc = Json{{"a/b", Json{{"c~d", 1}}}};
  Diagnostics d4;
  std::vector<Json> ops4 = {Json{{"op", "set"}, {"path", "/a~1b/c~0d"}, {"value", 7}}};
  CHECK(applyOverrideOps(esc, ops4, d4));
  CHECK_EQ(esc.at("a/b").at("c~d").asInt(), 7);

  // Unknown operations fail rather than silently running code.
  Diagnostics d5;
  std::vector<Json> ops5 = {Json{{"op", "eval"}, {"path", "/a"}, {"value", "process.exit()"}}};
  CHECK(!applyOverrideOps(doc, ops5, d5));
  CHECK(hasDiagAt(d5, "error", "/overrides/0/op"));
}

void testScenarioTemplatesAndApplication() {
  const auto names = scenarioTemplateNames();
  for (const auto& t : {"baseline", "green-shift", "flood-response", "heatwave", "austerity", "transit-push", "policy-sweep"}) {
    CHECK(std::find(names.begin(), names.end(), t) != names.end());
  }
  Diagnostics d;
  Json project = cityTemplateJson("minimal", d);
  CHECK(!d.hasErrors());

  // Every non-sweep template applies cleanly and compiles.
  for (const auto& name : {"green-shift", "flood-response", "heatwave", "austerity", "transit-push"}) {
    Diagnostics sd;
    Json scen = scenarioTemplateJson(name, sd);
    CHECK(!sd.hasErrors());
    Json effective;
    Diagnostics applyDiags;
    CHECK(applyScenarioToProject(project, scen, effective, applyDiags));
    if (applyDiags.hasErrors()) std::cerr << name << ":\n" << diagText(applyDiags);
    CHECK(!applyDiags.hasErrors());
    CompiledCity city;
    Diagnostics compileDiags;
    CHECK(compileCityJson(effective, city, compileDiags));
    if (compileDiags.hasErrors()) std::cerr << name << " compile:\n" << diagText(compileDiags);
    CHECK(!compileDiags.hasErrors());
  }

  // green-shift sets policies and appends scheduled events.
  Json green = scenarioTemplateJson("green-shift", d);
  Json effective;
  Diagnostics ad;
  ScenarioSpec spec;
  CHECK(applyScenarioToProject(project, green, effective, ad, &spec));
  CHECK(!ad.hasErrors());
  CHECK_EQ(spec.name, std::string("Green Shift"));
  CHECK_NEAR(effective.at("policies").at("congestion_charge").asDouble(), 8.0, 1e-12);
  CHECK_NEAR(effective.at("policies").at("transit_fare").asDouble(), 1.5, 1e-12);
  CHECK(effective.at("scheduled_events").size() == project.at("scheduled_events").size() + 2);
  // The source project is not mutated by application: the scenario's policy
  // keys do not leak back into it.
  CHECK(!project.at("policies").contains("congestion_charge"));
  CHECK_NEAR(project.at("policies").at("service_funding").asDouble(), 1.0, 1e-12);

  // Invalid scenario diagnostics carry paths.
  Json bad = Json{{"schema", "civitas.scenario/v1"}, {"name", "Bad"},
                  {"policies", Json{{"congestion_charge", "free"}}},
                  {"overrides", Json::array({Json{{"op", "remove"}, {"path", "/policies/not_a_policy"}}})}};
  Diagnostics bd;
  Json ignored;
  CHECK(!applyScenarioToProject(project, bad, ignored, bd));
  CHECK(hasDiagAt(bd, "error", "/policies/congestion_charge"));
  Diagnostics pd;
  ScenarioSpec parsed;
  CHECK(!parseScenarioJson(bad, parsed, pd));
  CHECK(hasDiagAt(pd, "error", "/policies/congestion_charge"));
  CHECK(pd.hasErrors());

  // Unknown schema versions are rejected.
  Json future = Json{{"schema", "civitas.scenario/v9"}, {"name", "X"}};
  Diagnostics fd;
  ScenarioSpec fs;
  CHECK(!parseScenarioJson(future, fs, fd));
  CHECK(hasDiagAt(fd, "error", "/schema"));

  // Legacy v0 scenario migrates typed fields to overrides.
  Json legacy = Json{{"schema", "civitas.scenario/v0"}, {"name", "Old"},
                     {"policy", Json{{"transit_fare", 1.0}}},
                     {"events", Json::array({Json{{"at_minute", 5}, {"type", "policy.change"}, {"data", Json{}}}})}};
  Diagnostics md;
  CHECK(migrateScenarioJson(legacy, md));
  CHECK(!md.hasErrors());
  CHECK_EQ(legacy.getString("schema"), std::string("civitas.scenario/v1"));
  Json legacyEffective;
  Diagnostics led;
  CHECK(applyScenarioToProject(project, legacy, legacyEffective, led));
  CHECK_NEAR(legacyEffective.at("policies").at("transit_fare").asDouble(), 1.0, 1e-12);
}

void testSweeps() {
  Diagnostics d;
  Json project = cityTemplateJson("minimal", d);
  CHECK(!d.hasErrors());

  // Cartesian product over parameters, with include_base opt-in.
  Json sweepScenario = Json{
      {"schema", "civitas.scenario/v1"},
      {"name", "Sweep"},
      {"sweep", Json{{"include_base", true},
                     {"parameters", Json::array({
                                        Json{{"name", "charge"}, {"path", "/policies/congestion_charge"}, {"values", Json::array({0.0, 5.0})}},
                                        Json{{"name", "fare"}, {"path", "/policies/transit_fare"}, {"values", Json::array({1.5, 2.5, 3.0})}},
                                    })}}}};
  Json effective;
  Diagnostics ad;
  ScenarioSpec spec;
  CHECK(applyScenarioToProject(project, sweepScenario, effective, ad, &spec));
  CHECK(!ad.hasErrors());
  Diagnostics sd;
  auto variants = expandSweep(spec, sd);
  CHECK(!sd.hasErrors());
  CHECK_EQ(variants.size(), 7u); // base + 2*3
  CHECK_EQ(variants[0].name, std::string("Sweep [base]"));
  CHECK_EQ(variants[1].name, std::string("Sweep [charge=0.0,fare=1.5]"));
  CHECK_EQ(variants[6].name, std::string("Sweep [charge=5.0,fare=3.0]"));
  // Each variant patch sets the swept fields.
  Diagnostics vd;
  Json vp = effective;
  CHECK(applyOverrideOps(vp, variants[6].overrides, vd));
  CHECK_NEAR(vp.at("policies").at("congestion_charge").asDouble(), 5.0, 1e-12);
  CHECK_NEAR(vp.at("policies").at("transit_fare").asDouble(), 3.0, 1e-12);

  // Without include_base the base scenario is not included.
  sweepScenario["sweep"].asObject().erase("include_base");
  Diagnostics ad2;
  ScenarioSpec spec2;
  CHECK(applyScenarioToProject(project, sweepScenario, effective, ad2, &spec2));
  Diagnostics sd2;
  auto variants2 = expandSweep(spec2, sd2);
  CHECK_EQ(variants2.size(), 6u);

  // No sweep section yields a single base variant.
  Diagnostics nd;
  ScenarioSpec plain;
  Json plainScen = scenarioTemplateJson("green-shift", nd);
  CHECK(parseScenarioJson(plainScen, plain, nd));
  auto one = expandSweep(plain, nd);
  CHECK_EQ(one.size(), 1u);
  CHECK_EQ(one[0].name, std::string("Green Shift [base]"));

  // Explicit variants with their own overrides.
  Json explicitSweep = Json{
      {"schema", "civitas.scenario/v1"}, {"name", "Explicit"},
      {"overrides", Json::array({Json{{"op", "set"}, {"path", "/seed"}, {"value", 1}}})},
      {"sweep", Json{{"variants", Json::array({
                          Json{{"name", "low"}, {"overrides", Json::array({Json{{"op", "set"}, {"path", "/seed"}, {"value", 2}}})}},
                          Json{{"name", "high"}, {"overrides", Json::array({Json{{"op", "set"}, {"path", "/seed"}, {"value", 3}}})}},
                      })}}}};
  Diagnostics ed;
  ScenarioSpec espec;
  CHECK(applyScenarioToProject(project, explicitSweep, effective, ed, &espec));
  CHECK(!ed.hasErrors());
  auto ev = expandSweep(espec, ed);
  CHECK_EQ(ev.size(), 2u);
  CHECK_EQ(ev[0].name, std::string("low"));
  CHECK_EQ(ev[1].name, std::string("high"));
  Json lo = effective;
  CHECK(applyOverrideOps(lo, ev[0].overrides, ed));
  CHECK_EQ(lo.at("seed").asInt(), 2);

  // Oversized sweep is rejected with a diagnostic instead of exploding.
  Json huge = sweepScenario;
  huge["sweep"] = Json{{"parameters", Json::array({Json{{"name", "charge"}, {"path", "/policies/congestion_charge"}, {"values", Json::array()}}})}};
  for (int i = 0; i < 101; ++i) huge["sweep"]["parameters"][0]["values"].push_back(static_cast<double>(i));
  huge["sweep"]["parameters"].push_back(Json{{"name", "fare"}, {"path", "/policies/transit_fare"}, {"values", Json::array()}});
  for (int i = 0; i < 101; ++i) huge["sweep"]["parameters"][1]["values"].push_back(static_cast<double>(i));
  Diagnostics hd;
  ScenarioSpec hspec;
  CHECK(applyScenarioToProject(project, huge, effective, hd, &hspec));
  auto hv = expandSweep(hspec, hd);
  CHECK(hd.hasErrors());
  CHECK(hv.empty());

  // Built-in policy-sweep expands to 3*2 = 6.
  Diagnostics bd;
  Json ps = scenarioTemplateJson("policy-sweep", bd);
  ScenarioSpec pss;
  CHECK(applyScenarioToProject(project, ps, effective, bd, &pss));
  CHECK(!bd.hasErrors());
  auto pv = expandSweep(pss, bd);
  CHECK_EQ(pv.size(), 6u);
}

void testResultSummary() {
  std::vector<Json> metrics = {
      Json{{"sim_time", 0}, {"population", 100}, {"aqi", 10.0}},
      Json{{"sim_time", 30}, {"population", 110}, {"aqi", 40.0}},
      Json{{"sim_time", 60}, {"population", 105}, {"aqi", 25.0}},
  };
  Json summary = summarizeMetrics(metrics);
  CHECK(summary.isObject());
  CHECK_EQ(summary.at("sample_count").asInt(), 3);
  CHECK_EQ(summary.getInt("first_sim_time"), 0);
  CHECK_EQ(summary.getInt("last_sim_time"), 60);
  CHECK(summary.at("series").contains("population"));
  CHECK(summary.at("series").contains("aqi"));
  CHECK(!summary.at("series").contains("gdp_annualized"));
  const Json& aqi = summary.at("series").at("aqi");
  CHECK_NEAR(aqi.at("max").asDouble(), 40.0, 1e-12);
  CHECK_NEAR(aqi.at("min").asDouble(), 10.0, 1e-12);
  CHECK_NEAR(aqi.at("average").asDouble(), 25.0, 1e-12);
  CHECK_EQ(aqi.at("max_time").asInt(), 30);
  CHECK_NEAR(aqi.at("change").asDouble(), 15.0, 1e-12);
  CHECK_EQ(summarizeMetrics({}).getInt("sample_count"), 0);
}

} // namespace

int main() {
  testCityTemplatesCompile();
  testCityValidationDiagnostics();
  testCityMigration();
  testOverrideOps();
  testScenarioTemplatesAndApplication();
  testSweeps();
  testResultSummary();
  return test::summary("formats");
}
