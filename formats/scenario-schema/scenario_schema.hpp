// Civitas scenario schema (civitas.scenario/v1): declarative overrides,
// parameter sweeps and built-in scenario templates layered over a city project.
#pragma once

#include "../schema.hpp"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace civitas::formats {

// A scenario is a declarative layer on top of a city project. It never carries
// executable code; all modifications are either typed fields or patch
// operations applied to the project JSON before validation/compilation.
struct ScenarioSpec {
  std::string name;
  std::string description;
  std::vector<Json> overrides; // patch operations, applied in order after typed fields
  Json sweep = Json::object();
  Json raw = Json::object();
};

struct SweepVariant {
  std::string name;
  std::vector<Json> overrides; // applied on top of the base scenario result
  Json parameters = Json::object();
};

bool migrateScenarioJson(Json& scenario, Diagnostics& diags);

// Parses a civitas.scenario/v1 document into a ScenarioSpec. Structural errors
// carry JSON-pointer paths. Typed fields are validated here; cross-references
// against a project are validated by applyScenarioToProject().
bool parseScenarioJson(const Json& scenario, ScenarioSpec& out, Diagnostics& diags);

// JSON patch operations: set, add, replace, remove, append, merge.
// Paths use RFC 6901 JSON pointers ("" is the document root).
bool applyOverrideOps(Json& document, const std::vector<Json>& ops, Diagnostics& diags, const std::string& basePath = "");

// Applies a scenario document to a city project, producing the effective
// project JSON. Diagnostics pinpoint invalid paths or unknown targets.
bool applyScenarioToProject(const Json& project, const Json& scenario, Json& outProject, Diagnostics& diags,
                            ScenarioSpec* parsedOut = nullptr);

// Expands sweep.parameters (cartesian product) and/or explicit sweep.variants.
// Returns at least one variant (the base scenario) when no sweep is declared.
std::vector<SweepVariant> expandSweep(const ScenarioSpec& spec, Diagnostics& diags);

// Built-in scenario templates.
std::vector<std::string> scenarioTemplateNames();
Json scenarioTemplateJson(const std::string& name, Diagnostics& diags);

} // namespace civitas::formats
