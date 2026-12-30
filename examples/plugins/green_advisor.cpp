// Example Civitas plugin: "green_advisor".
//
// Demonstrates the complete plugin API v1 surface without touching engine
// internals:
//   * a policy hook that gradually raises green_infrastructure when air quality
//     crosses a configured threshold (deterministic, bounded by policy limits),
//   * an event handler for "plugin.green_advisor.funding" that sets
//     green_infrastructure to a requested value,
//   * a derived metric "green_advisor_pressure" combining AQI and the current
//     green infrastructure share,
//   * configuration validation and a clean shutdown hook.
//
// Build: cmake --build build --target civitas_plugin_green_advisor
// The resulting shared library is build/plugins/green_advisor.so and can be
// loaded with `civitas run --plugin-dir build/plugins` or through the viewer.
#include "engine/plugins/plugin_api.hpp"

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {

struct Config {
  bool enabled = true;
  double boost = 0.05;        // green_infrastructure increment per policy tick while AQI is high
  double trigger_aqi = 35.0;  // AQI above which the advisor nudges the policy
  double pressure_scale = 80.0;
};

Config gConfig;

// Minimal, dependency-free extraction of a numeric field from the config JSON.
// The plugin validates everything it reads and never evaluates arbitrary code.
bool findNumber(const char* json, const char* key, double& out) {
  if (!json || !key) return false;
  const std::string needle = std::string("\"") + key + "\"";
  const char* p = std::strstr(json, needle.c_str());
  if (!p) return false;
  p += needle.size();
  while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') ++p;
  if (*p != ':') return false;
  ++p;
  while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') ++p;
  char* end = nullptr;
  const double v = std::strtod(p, &end);
  if (end == p || !std::isfinite(v)) return false;
  out = v;
  return true;
}

bool findBool(const char* json, const char* key, bool& out) {
  if (!json || !key) return false;
  const std::string needle = std::string("\"") + key + "\"";
  const char* p = std::strstr(json, needle.c_str());
  if (!p) return false;
  p += needle.size();
  while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') ++p;
  if (*p != ':') return false;
  ++p;
  while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') ++p;
  if (std::strncmp(p, "true", 4) == 0) { out = true; return true; }
  if (std::strncmp(p, "false", 5) == 0) { out = false; return true; }
  return false;
}

int validateConfig(const char* configJson, char* errorBuf, std::size_t errorBufSize) {
  const char* json = (configJson && *configJson) ? configJson : "{}";
  auto fail = [&](const char* message) {
    if (errorBuf && errorBufSize > 0) {
      std::snprintf(errorBuf, errorBufSize, "%s", message);
    }
    return 1;
  };
  double boost = 0.05, trigger = 35.0, scale = 80.0;
  bool enabled = true;
  if (findNumber(json, "boost", boost) && (boost < 0.0 || boost > 0.5)) {
    return fail("green_advisor: config 'boost' must be within [0, 0.5]");
  }
  if (findNumber(json, "trigger_aqi", trigger) && (trigger < 0.0 || trigger > 500.0)) {
    return fail("green_advisor: config 'trigger_aqi' must be within [0, 500]");
  }
  if (findNumber(json, "pressure_scale", scale) && scale <= 0.0) {
    return fail("green_advisor: config 'pressure_scale' must be positive");
  }
  if (findBool(json, "enabled", enabled) == false && std::strstr(json, "\"enabled\"")) {
    return fail("green_advisor: config 'enabled' must be a boolean");
  }
  return 0;
}

double readGreenShare(const civitas::plugins::PolicyContext* ctx) {
  if (ctx->read_policy) return ctx->read_policy(ctx->host, "green_infrastructure");
  return 0.0;
}

void applyPolicy(civitas::plugins::PolicyContext* ctx) {
  if (!ctx || !ctx->value || !gConfig.enabled) return;
  if (ctx->api_version != civitas::plugins::kPluginApiVersion) return;
  // Reactive, smooth adjustment: each policy tick while AQI is above the
  // trigger raises the green infrastructure share by a bounded step.
  if (ctx->aqi > gConfig.trigger_aqi) {
    double next = *ctx->value + gConfig.boost * 0.1;
    if (next > ctx->max_value) next = ctx->max_value;
    if (next < ctx->min_value) next = ctx->min_value;
    *ctx->value = next;
  }
  (void)readGreenShare;
}

int handleFunding(civitas::plugins::EventContext* ctx) {
  if (!ctx || !ctx->event_type) return 0;
  if (std::strcmp(ctx->event_type, "plugin.green_advisor.funding") != 0) return 0;
  if (!gConfig.enabled || !ctx->set_policy) return 0;
  double amount = -1.0;
  if (!findNumber(ctx->data_json, "amount", amount)) {
    // Without an explicit amount, apply a default funding step.
    amount = ctx->read_policy ? ctx->read_policy(ctx->host, "green_infrastructure") + gConfig.boost : gConfig.boost;
  }
  if (!std::isfinite(amount)) return 0;
  return ctx->set_policy(ctx->host, "green_infrastructure", amount) == 0 ? 1 : 0;
}

double computePressure(const civitas::plugins::MetricContext* ctx) {
  if (!ctx) return 0.0;
  const double share = ctx->read_policy ? ctx->read_policy(ctx->host, "green_infrastructure") : 0.0;
  const double exposure = ctx->aqi / gConfig.pressure_scale;
  double p = exposure * (1.0 - share);
  if (p < 0.0) p = 0.0;
  if (p > 10.0) p = 10.0;
  return p;
}

int pluginInit(civitas::plugins::PluginHost* host, const char* configJson) {
  if (!host) return 1;
  gConfig = Config{};
  const char* json = (configJson && *configJson) ? configJson : "{}";
  findBool(json, "enabled", gConfig.enabled);
  findNumber(json, "boost", gConfig.boost);
  findNumber(json, "trigger_aqi", gConfig.trigger_aqi);
  findNumber(json, "pressure_scale", gConfig.pressure_scale);
  // Clamp defensively even if validate() was skipped by a custom host.
  if (gConfig.boost < 0.0) gConfig.boost = 0.0;
  if (gConfig.boost > 0.5) gConfig.boost = 0.5;

  civitas::plugins::PolicySpec policy;
  policy.name = "green_advisor";
  policy.policy_name = "green_infrastructure";
  policy.description = "Raises green infrastructure when AQI exceeds the configured trigger.";
  policy.default_value = 0.08;
  policy.min_value = 0.0;
  policy.max_value = 1.0;
  policy.apply = &applyPolicy;
  if (!host->registerPolicy(policy)) {
    host->log("error", "green_advisor: failed to register policy hook");
    return 1;
  }

  civitas::plugins::EventHandlerSpec event;
  event.event_type = "plugin.green_advisor.funding";
  event.description = "Set green_infrastructure to data.amount (or apply a default step).";
  event.handle = &handleFunding;
  if (!host->registerEventHandler(event)) {
    host->log("error", "green_advisor: failed to register event handler");
    return 1;
  }

  civitas::plugins::MetricSpec metric;
  metric.name = "green_advisor_pressure";
  metric.unit = "index";
  metric.description = "Normalized AQI exposure weighted by (1 - green_infrastructure).";
  metric.compute = &computePressure;
  if (!host->registerMetric(metric)) {
    host->log("error", "green_advisor: failed to register metric");
    return 1;
  }

  host->log("info", gConfig.enabled ? "green_advisor: active" : "green_advisor: disabled by config");
  return 0;
}

void pluginShutdown() { gConfig = Config{}; }

const civitas::plugins::PluginDescriptor kDescriptor = {
    /*struct_size=*/sizeof(civitas::plugins::PluginDescriptor),
    /*name=*/"green_advisor",
    /*version=*/"1.0.0",
    /*description=*/"Example policy advisor that links air quality to green infrastructure investment.",
    /*min_api_version=*/1,
    /*max_api_version=*/1,
    /*schema_version=*/"1",
    /*validate=*/&validateConfig,
    /*init=*/&pluginInit,
    /*shutdown=*/&pluginShutdown,
};

} // namespace

CIVITAS_PLUGIN_EXPORT const civitas::plugins::PluginDescriptor* civitas_plugin_descriptor() {
  return &kDescriptor;
}
