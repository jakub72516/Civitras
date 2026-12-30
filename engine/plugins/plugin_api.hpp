// Civitas Plugin API v1.
// Plugins are shared libraries exporting:
//   extern "C" const civitas::plugins::PluginDescriptor* civitas_plugin_descriptor();
// They receive a controlled PluginHost during initialization and never get a
// mutable pointer to core simulation state. All mutations pass through the
// policy/event callbacks in the context structs below.
#pragma once

#include <cstddef>
#include <cstdint>

namespace civitas::plugins {

inline constexpr std::uint32_t kPluginApiVersion = 1;
inline constexpr const char* kPluginSchemaMajor = "1";

struct PluginHost;

struct PolicyContext {
  std::uint32_t api_version = kPluginApiVersion;
  void* host = nullptr;
  const char* policy_name = nullptr;
  double* value = nullptr;
  double min_value = 0.0, max_value = 1.0;
  std::int64_t sim_time = 0;
  double congestion_ratio = 0.0, aqi = 0.0, temperature_c = 0.0, unemployment_rate = 0.0;
  double (*read_policy)(void* host, const char* name) = nullptr;
  int (*set_policy)(void* host, const char* name, double value) = nullptr;
  int (*schedule_event)(void* host, const char* type, std::int64_t at_minute, const char* data_json) = nullptr;
};

struct EventContext {
  std::uint32_t api_version = kPluginApiVersion;
  void* host = nullptr;
  const char* event_type = nullptr;
  const char* data_json = nullptr;
  std::int64_t sim_time = 0;
  double (*read_policy)(void* host, const char* name) = nullptr;
  int (*set_policy)(void* host, const char* name, double value) = nullptr;
  int (*schedule_event)(void* host, const char* type, std::int64_t at_minute, const char* data_json) = nullptr;
};

struct MetricContext {
  std::uint32_t api_version = kPluginApiVersion;
  void* host = nullptr;
  std::int64_t sim_time = 0;
  double population = 0.0, households = 0.0, employed = 0.0, unemployed = 0.0;
  double unemployment_rate = 0.0, gdp_annualized = 0.0, avg_monthly_income = 0.0, municipal_budget = 0.0;
  double congestion_ratio = 0.0, transit_mode_share = 0.0, aqi = 0.0, temperature_c = 0.0;
  double energy_demand_mw = 0.0, emissions_today_tco2e = 0.0, average_happiness = 0.0;
  double (*read_policy)(void* host, const char* name) = nullptr;
};

// Function pointer types. Policy hooks mutate (*value) within [min_value,max_value]
// or call set_policy for validated changes. Event hooks return 1 if handled.
using PolicyHook = void (*)(PolicyContext*);
using EventHook = int (*)(EventContext*);
using MetricHook = double (*)(const MetricContext*);

struct PolicySpec {
  const char* name = nullptr;         // unique registration name
  const char* policy_name = nullptr;  // policy lever targeted; defaults to name
  const char* description = nullptr;
  double default_value = 0.0;
  double min_value = 0.0;
  double max_value = 1.0;
  PolicyHook apply = nullptr;
};

struct EventHandlerSpec {
  const char* event_type = nullptr;
  const char* description = nullptr;
  EventHook handle = nullptr;
};

struct MetricSpec {
  const char* name = nullptr;
  const char* unit = nullptr;
  const char* description = nullptr;
  MetricHook compute = nullptr;
};

struct DeclarationSpec {
  const char* name = nullptr;
  const char* description = nullptr;
  const char* schema = nullptr;
};

struct PluginDescriptor {
  std::uint32_t struct_size = 0;
  const char* name = nullptr;
  const char* version = nullptr;
  const char* description = nullptr;
  std::uint32_t min_api_version = 0;
  std::uint32_t max_api_version = 0;
  const char* schema_version = nullptr;
  // Called before init. Return 0 when the configuration is valid; otherwise
  // write a diagnostic into error_buf and return non-zero.
  int (*validate)(const char* config_json, char* error_buf, std::size_t error_buf_size) = nullptr;
  // Register extensions through the host. Return 0 on success.
  int (*init)(PluginHost* host, const char* config_json) = nullptr;
  void (*shutdown)() = nullptr;
};

class PluginHost {
public:
  virtual ~PluginHost() = default;
  virtual std::uint32_t apiVersion() const = 0;
  virtual bool registerPolicy(const PolicySpec& spec) = 0;
  virtual bool registerEventHandler(const EventHandlerSpec& spec) = 0;
  virtual bool registerMetric(const MetricSpec& spec) = 0;
  virtual bool registerAgentType(const DeclarationSpec& spec) = 0;
  virtual bool registerBuildingType(const DeclarationSpec& spec) = 0;
  virtual bool registerTransportMode(const DeclarationSpec& spec) = 0;
  virtual bool registerSubsystemBehavior(const DeclarationSpec& spec) = 0;
  virtual void log(const char* level, const char* message) = 0;
};

} // namespace civitas::plugins

#define CIVITAS_PLUGIN_EXPORT extern "C" __attribute__((visibility("default")))
