# Plugin API

Plugins are shared libraries (C++ ABI, `dlopen`/`dlsym`) that extend a run
without touching engine internals: they register policy hooks, event handlers
and metrics through a controlled `PluginHost`. Plugins never receive a mutable
pointer to simulation state — all mutation goes through callback functions in
the context structs.

## Exported symbol

Every plugin exports exactly one C symbol:

```cpp
#include "engine/plugins/plugin_api.hpp"

using namespace civitas::plugins;

CIVITAS_PLUGIN_EXPORT const PluginDescriptor* civitas_plugin_descriptor() {
  static const PluginDescriptor d = { … };
  return &d;
}
```

`CIVITAS_PLUGIN_EXPORT` is `extern "C" __attribute__((visibility("default")))`.

## Descriptor

```cpp
struct PluginDescriptor {
  std::uint32_t struct_size;      // sizeof(PluginDescriptor) — ABI guard
  const char* name;               // unique plugin name
  const char* version;
  const char* description;
  std::uint32_t min_api_version;  // must be <= kPluginApiVersion (1)
  std::uint32_t max_api_version;
  const char* schema_version;     // "1"
  int  (*validate)(const char* config_json, char* error_buf, std::size_t error_buf_size);
  int  (*init)(PluginHost* host, const char* config_json);
  void (*shutdown)();
};
```

Loading sequence: `dlopen` → `dlsym(civitas_plugin_descriptor)` → API/schema
checks → `validate(config)` → `init(host, config)`. A failure at any step
leaves no registrations from that plugin behind and produces a diagnostic
naming the plugin.

## Registration specs

During `init` the plugin calls the host:

```cpp
host->registerPolicy({ .name = "green_advisor",        // registration name
                       .policy_name = "green_infrastructure", // lever it adjusts
                       .description = "…",
                       .default_value = 0.08, .min_value = 0.0, .max_value = 1.0,
                       .apply = &policyHook });

host->registerEventHandler({ .event_type = "plugin.my_event",
                            .description = "…", .handle = &eventHook });

host->registerMetric({ .name = "green_index", .unit = "index",
                       .description = "…", .compute = &metricHook });

host->registerAgentType(...);        // DeclarationSpec {name, description, schema}
host->registerBuildingType(...);
host->registerTransportMode(...);
host->registerSubsystemBehavior(...);
host->log("info", "…");              // routed into the run's logs.ndjson
```

### Hooks

```cpp
void policyHook(PolicyContext* c);
// c->value is the proposed lever value; clamp it within
// [c->min_value, c->max_value] or call c->set_policy(c->host, name, v).
// c carries sim_time and a snapshot of key indicators
// (congestion_ratio, aqi, temperature_c, unemployment_rate).

int eventHook(EventContext* c);
// Return 1 if the event was handled. c->data_json holds the event payload;
// c->schedule_event(...) can queue follow-up events.

double metricHook(const MetricContext* c);
// Pure read of c's aggregate fields (population, gdp_annualized, aqi, …);
// the returned value is recorded as plugin_metrics[name] in metric samples.
```

Policy hooks run **once at initialization** (so plugin influence is part of
the initial state and t=0 metrics) and again on every policies tick.

## Declaring a plugin in a project

```jsonc
"plugins": [
  { "name": "green_advisor",                 // searched as green_advisor.so / libgreen_advisor.so
    "path": "/opt/civitas/plugins/ga.so",    // optional explicit path (authoritative)
    "optional": false,                       // true => missing plugin only warns
    "config": { "trigger_aqi": 35 }          // passed to validate()/init() as JSON
  }
]
```

Search order: explicit `path` (a required plugin with a missing explicit path
fails, naming the plugin) → host search directories, which the CLI populates
from `--plugin-dir` flags, the project's local `plugins/` directory, and the
install plugin directory.

## Example

[`examples/plugins/green_advisor.cpp`](../examples/plugins/green_advisor.cpp)
registers a policy hook on `green_infrastructure` that raises the lever when
AQI exceeds a configurable trigger. Build it with
`-DCIVITAS_BUILD_EXAMPLES=ON` (default) → `build/plugins/libgreen_advisor.so`,
and run it with:

```sh
build/civitas run --project examples/cities/green-advisor-town.json \
  --plugin-dir build/plugins --out runs/ga
```

Plugin metadata (name, version, sha256 of the library, registrations, config)
is embedded in the run manifest and in every checkpoint, so resumed/branched
runs keep the same plugin set.