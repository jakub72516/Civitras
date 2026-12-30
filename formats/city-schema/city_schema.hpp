// Civitas city project schema (civitas.city/v1): declarative city definition,
// validation diagnostics, migrations, compilation to the engine World, and
// built-in starter templates.
#pragma once

#include "../schema.hpp"
#include "../../engine/core/engine.hpp"
#include "../../engine/world/world.hpp"
#include "../../engine/events/domain_events.hpp"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace civitas::formats {

using core::SimTime;

struct CompiledCity {
  std::string name;
  std::string description;
  std::uint64_t seed = 42;
  std::string start_datetime;
  SimTime start_minute_of_day = 0;
  std::int64_t default_end_minute = 1440;
  std::int64_t metric_every_minutes = 30;
  std::int64_t snapshot_every_minutes = 60;
  std::string default_backend = "cpu";
  std::map<std::string, SimTime> cadence;
  world::World world;
  std::vector<events::ScheduledEventDef> scheduled;
  Json plugins = Json::array();
};

const std::map<std::string, world::PolicyDefinition>& builtinPolicies();

// Migrates older project schemas to civitas.city/v1 in place. Returns true if
// the schema is supported after migration. Records info/error diagnostics.
bool migrateCityJson(Json& project, Diagnostics& diags);

// Validates and compiles a civitas.city/v1 project. Diagnostics carry JSON
// paths; returns true only when there are no error diagnostics.
bool compileCityJson(const Json& project, CompiledCity& out, Diagnostics& diags);

// Built-in starter templates (see cityTemplateNames()).
Json cityTemplateJson(const std::string& name, Diagnostics& diags);
std::vector<std::string> cityTemplateNames();

} // namespace civitas::formats
