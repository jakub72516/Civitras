#include "plugin_manager.hpp"
#include "../core/engine.hpp"
#include "../core/hash.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace civitas::plugins {

using core::Json;
using core::Simulation;

namespace {
std::string fileSha256(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return "";
  std::ostringstream ss;
  ss << in.rdbuf();
  return core::sha256(ss.str());
}
bool endsWith(const std::string& s, const std::string& suffix) {
  return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}
bool validSchemaMajor(const std::string& schema) {
  const auto dot = schema.find('.');
  const std::string major = dot == std::string::npos ? schema : schema.substr(0, dot);
  return major == kPluginSchemaMajor;
}
double currentUnemployment(const Simulation& sim) {
  std::size_t labor = 0, unemployed = 0;
  for (const auto& [rid, r] : sim.population.residents) {
    if (r.age >= 18 && r.age <= 67 && !r.student) {
      ++labor;
      if (!r.employed) ++unemployed;
    }
  }
  return labor > 0 ? static_cast<double>(unemployed) / static_cast<double>(labor) : 0.0;
}
void copyToBuffer(const std::string& msg, char* buf, std::size_t size) {
  if (!buf || size == 0) return;
  const std::size_t n = std::min(msg.size(), size - 1);
  std::memcpy(buf, msg.data(), n);
  buf[n] = '\0';
}
} // namespace

struct PluginManager::Impl {
  struct Handle {
    void* dl = nullptr;
    void (*shutdown)() = nullptr;
    std::string name;
  };
  std::vector<Handle> handles;
};

PluginManager::PluginManager() : impl_(std::make_unique<Impl>()) {}
PluginManager::~PluginManager() { shutdownAll(); }

void PluginManager::shutdownAll() {
  for (auto it = impl_->handles.rbegin(); it != impl_->handles.rend(); ++it) {
    if (it->shutdown) it->shutdown();
    if (it->dl) dlclose(it->dl);
  }
  impl_->handles.clear();
  plugins_.clear();
  policies_.clear();
  eventHandlers_.clear();
  metrics_.clear();
  declarations_.clear();
  sim_ = nullptr;
  registrationWorld_ = nullptr;
}

void PluginManager::bind(Simulation* sim) {
  sim_ = sim;
  for (const auto& msg : pendingLogs_) {
    if (sim_) sim_->log("info", "plugin:" + loadingPlugin_, msg);
  }
  pendingLogs_.clear();
}

void PluginManager::log(const char* level, const char* message) {
  if (sim_) sim_->log(level ? level : "info", "plugin:" + loadingPlugin_, message ? message : "");
  else pendingLogs_.emplace_back(message ? message : "");
}

bool PluginManager::registerPolicy(const PolicySpec& spec) {
  if (!spec.name || !*spec.name || !spec.apply) return false;
  const std::string name = spec.name;
  const std::string target = spec.policy_name && *spec.policy_name ? spec.policy_name : name;
  for (const auto& r : policies_)
    if (r.name == name) return false;
  if (registrationWorld_) {
    auto it = std::find_if(registrationWorld_->policy_defs.begin(), registrationWorld_->policy_defs.end(),
                           [&](const world::PolicyDefinition& d) { return d.name == target; });
    if (it == registrationWorld_->policy_defs.end()) {
      if (spec.min_value > spec.max_value) return false;
      world::PolicyDefinition d;
      d.name = target;
      d.category = "plugin";
      d.description = spec.description ? spec.description : "";
      d.unit = "";
      d.value = std::clamp(spec.default_value, spec.min_value, spec.max_value);
      d.min_value = spec.min_value;
      d.max_value = spec.max_value;
      d.integer = false;
      registrationWorld_->policy_defs.push_back(d);
    }
  }
  PolicyRegistration r;
  r.plugin = loadingPlugin_; r.name = name; r.policy_name = target;
  r.description = spec.description ? spec.description : "";
  r.default_value = spec.default_value; r.min_value = spec.min_value; r.max_value = spec.max_value;
  r.hook = spec.apply;
  policies_.push_back(std::move(r));
  return true;
}

bool PluginManager::registerEventHandler(const EventHandlerSpec& spec) {
  if (!spec.event_type || !*spec.event_type || !spec.handle) return false;
  const std::string type = spec.event_type;
  if (events::isBuiltinEventType(type) || !events::isPluginEventType(type)) return false;
  for (const auto& r : eventHandlers_)
    if (r.event_type == type) return false;
  eventHandlers_.push_back(EventRegistration{loadingPlugin_, type, spec.description ? spec.description : "", spec.handle});
  return true;
}

bool PluginManager::registerMetric(const MetricSpec& spec) {
  if (!spec.name || !*spec.name || !spec.compute) return false;
  for (const auto& r : metrics_)
    if (r.name == spec.name) return false;
  metrics_.push_back(MetricRegistration{loadingPlugin_, spec.name, spec.unit ? spec.unit : "",
                                        spec.description ? spec.description : "", spec.compute});
  return true;
}

bool PluginManager::registerDeclaration(const std::string& kind, const DeclarationSpec& spec) {
  if (!spec.name || !*spec.name) return false;
  for (const auto& r : declarations_)
    if (r.kind == kind && r.name == spec.name) return false;
  declarations_.push_back(DeclarationRegistration{loadingPlugin_, kind, spec.name,
                                                  spec.description ? spec.description : "",
                                                  spec.schema ? spec.schema : "1"});
  return true;
}
bool PluginManager::registerAgentType(const DeclarationSpec& spec) { return registerDeclaration("agent_type", spec); }
bool PluginManager::registerBuildingType(const DeclarationSpec& spec) { return registerDeclaration("building_type", spec); }
bool PluginManager::registerTransportMode(const DeclarationSpec& spec) { return registerDeclaration("transport_mode", spec); }
bool PluginManager::registerSubsystemBehavior(const DeclarationSpec& spec) { return registerDeclaration("subsystem_behavior", spec); }

bool PluginManager::load(const std::string& path, const std::string& configJson, std::string* error, world::World* world) {
  auto fail = [&](const std::string& msg) {
    if (error) *error = msg;
    return false;
  };
  Json config = Json::object();
  if (!configJson.empty()) {
    auto parsed = Json::tryParse(configJson);
    if (!parsed.ok) return fail("plugin config is not valid JSON: " + parsed.error);
    if (!parsed.value.isObject()) return fail("plugin config must be a JSON object");
    config = std::move(parsed.value);
  }
  void* dl = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (!dl) return fail("dlopen failed for '" + path + "': " + (dlerror() ? dlerror() : "unknown error"));
  using DescriptorFn = const PluginDescriptor* (*)();
  auto fn = reinterpret_cast<DescriptorFn>(dlsym(dl, "civitas_plugin_descriptor"));
  if (!fn) { dlclose(dl); return fail("plugin '" + path + "' does not export civitas_plugin_descriptor"); }
  const PluginDescriptor* desc = fn();
  if (!desc || desc->struct_size < sizeof(PluginDescriptor)) { dlclose(dl); return fail("plugin descriptor is incomplete"); }
  if (!desc->name || !*desc->name || !desc->version || !desc->schema_version || !desc->validate || !desc->init) {
    dlclose(dl);
    return fail("plugin descriptor is missing required fields");
  }
  const std::string name = desc->name;
  if (hasPlugin(name)) { dlclose(dl); return fail("plugin '" + name + "' is already loaded"); }
  if (desc->min_api_version > kPluginApiVersion || desc->max_api_version < kPluginApiVersion) {
    dlclose(dl);
    return fail("plugin '" + name + "' supports API [" + std::to_string(desc->min_api_version) + ", " +
                std::to_string(desc->max_api_version) + "] but host API is " + std::to_string(kPluginApiVersion));
  }
  if (!validSchemaMajor(desc->schema_version)) {
    dlclose(dl);
    return fail("plugin '" + name + "' requires schema major " + desc->schema_version + " but host supports " + kPluginSchemaMajor);
  }
  // Plugin's own config validation runs BEFORE init/registration.
  char errBuf[1024] = {0};
  const std::string cfg = config.dump();
  if (desc->validate(cfg.c_str(), errBuf, sizeof(errBuf)) != 0) {
    dlclose(dl);
    return fail("plugin '" + name + "' config validation failed: " + std::string(errBuf));
  }
  const std::string previous = loadingPlugin_;
  loadingPlugin_ = name;
  registrationWorld_ = world;
  const int initRc = desc->init(this, cfg.c_str());
  registrationWorld_ = nullptr;
  loadingPlugin_ = previous;
  if (initRc != 0) {
    auto strip = [&](auto& vec) {
      vec.erase(std::remove_if(vec.begin(), vec.end(), [&](const auto& r) { return r.plugin == name; }), vec.end());
    };
    strip(policies_); strip(eventHandlers_); strip(metrics_); strip(declarations_);
    dlclose(dl);
    return fail("plugin '" + name + "' init failed with code " + std::to_string(initRc));
  }
  LoadedPlugin lp;
  lp.name = name;
  lp.version = desc->version;
  lp.description = desc->description ? desc->description : "";
  lp.schema_version = desc->schema_version;
  lp.path = path;
  lp.sha256 = fileSha256(path);
  lp.config_json = cfg;
  lp.min_api = desc->min_api_version;
  lp.max_api = desc->max_api_version;
  lp.active = true;
  plugins_.push_back(std::move(lp));
  impl_->handles.push_back(Impl::Handle{dl, desc->shutdown, name});
  return true;
}

bool PluginManager::loadRequested(world::World* world, const Json& projectPlugins, const std::vector<std::string>& searchDirs,
                                  std::string* error) {
  if (projectPlugins.isNull()) return true;
  if (!projectPlugins.isArray()) {
    if (error) *error = "plugins must be an array";
    return false;
  }
  for (const auto& entry : projectPlugins.asArray()) {
    if (!entry.isObject()) {
      if (error) *error = "plugin entry must be an object";
      return false;
    }
    const std::string name = entry.getString("name");
    if (name.empty()) {
      if (error) *error = "plugin entry is missing 'name'";
      return false;
    }
    const bool optional = entry.getBool("optional", false);
    const std::string config = entry.contains("config") ? entry.at("config").dump() : "{}";
    std::string found;
    if (entry.contains("path")) {
      // An explicit path is authoritative: a missing explicit path fails (or
      // skips for optional plugins) instead of silently falling back to the
      // search directories.
      const std::string p = entry.at("path").asString();
      if (std::filesystem::exists(p)) {
        found = p;
      } else if (optional) {
        if (sim_) sim_->log("warn", "plugins", "Optional plugin not found at explicit path '" + p + "'");
        continue;
      } else {
        if (error) *error = "required plugin '" + name + "' not found at explicit path '" + p + "'";
        return false;
      }
    } else {
      std::vector<std::string> candidates;
      for (const auto& dir : searchDirs) {
        candidates.push_back((std::filesystem::path(dir) / (name + ".so")).string());
        candidates.push_back((std::filesystem::path(dir) / ("lib" + name + ".so")).string());
      }
      for (const auto& c : candidates) {
        if (std::filesystem::exists(c)) { found = c; break; }
      }
      if (found.empty()) {
        if (optional) {
          if (sim_) sim_->log("warn", "plugins", "Optional plugin not found: " + name);
          continue;
        }
        if (error) {
          *error = "required plugin '" + name + "' not found";
          if (!searchDirs.empty()) {
            *error += " (searched:";
            for (const auto& d : searchDirs) *error += " " + d;
            *error += ")";
          }
        }
        return false;
      }
    }
    if (!load(found, config, error, world)) return false;
  }
  return true;
}

bool PluginManager::hasPlugin(const std::string& name) const {
  return std::any_of(plugins_.begin(), plugins_.end(), [&](const LoadedPlugin& p) { return p.name == name; });
}
bool PluginManager::hasEventHandler(const std::string& type) const {
  return std::any_of(eventHandlers_.begin(), eventHandlers_.end(), [&](const EventRegistration& r) { return r.event_type == type; });
}
bool PluginManager::hasPolicy(const std::string& policyName) const {
  // Matches either the hook registration name (e.g. "green_advisor") or the
  // engine policy it adjusts (e.g. "green_infrastructure").
  return std::any_of(policies_.begin(), policies_.end(),
                     [&](const PolicyRegistration& r) { return r.name == policyName || r.policy_name == policyName; });
}

double PluginManager::contextReadPolicy(void* host, const char* name) {
  auto* pm = static_cast<PluginManager*>(host);
  if (!pm || !pm->sim_ || !name) return 0.0;
  return pm->sim_->policies.get(name, 0.0);
}

int PluginManager::contextSetPolicy(void* host, const char* name, double value) {
  auto* pm = static_cast<PluginManager*>(host);
  if (!pm || !pm->sim_ || !name) return 1;
  std::string err;
  if (!pm->sim_->policies.set(name, value, &err)) {
    pm->sim_->log("warn", "plugins", "Plugin policy change rejected: " + err);
    return 2;
  }
  return 0;
}

int PluginManager::contextScheduleEvent(void* host, const char* type, std::int64_t atMinute, const char* dataJson) {
  auto* pm = static_cast<PluginManager*>(host);
  if (!pm || !pm->sim_ || !type) return 1;
  if (pm->sim_->now_ > atMinute) return 2;
  try {
    Json data = Json::object();
    if (dataJson && *dataJson) data = Json::parse(dataJson);
    pm->sim_->kernel.schedule(atMinute, 5, type, std::move(data), "plugin:" + pm->loadingPlugin_);
    return 0;
  } catch (...) {
    return 3;
  }
}

void PluginManager::applyPolicyHooks(Simulation& sim) {
  if (policies_.empty()) return;
  for (const auto& reg : policies_) {
    double* target = sim.policies.mutableValue(reg.policy_name);
    if (!target) continue;
    const world::PolicyDefinition* def = nullptr;
    for (const auto& d : sim.world.policy_defs)
      if (d.name == reg.policy_name) { def = &d; break; }
    PolicyContext ctx;
    ctx.host = this;
    ctx.policy_name = reg.policy_name.c_str();
    ctx.value = target;
    ctx.min_value = def ? def->min_value : reg.min_value;
    ctx.max_value = def ? def->max_value : reg.max_value;
    ctx.sim_time = sim.now_;
    ctx.congestion_ratio = sim.mobility.congestion_ratio;
    ctx.aqi = sim.environment.state.aqi;
    ctx.temperature_c = sim.environment.state.temperature_c;
    ctx.unemployment_rate = currentUnemployment(sim);
    ctx.read_policy = &PluginManager::contextReadPolicy;
    ctx.set_policy = &PluginManager::contextSetPolicy;
    ctx.schedule_event = &PluginManager::contextScheduleEvent;
    const double before = *target;
    reg.hook(&ctx);
    if (!std::isfinite(*target)) *target = before;
    *target = std::clamp(*target, ctx.min_value, ctx.max_value);
    if (def && def->integer) *target = std::round(*target);
    if (*target != before) {
      sim.recordDomainEvent("policy.plugin_hook",
                            Json{{"plugin", reg.plugin}, {"policy", reg.policy_name}, {"before", before}, {"after", *target}},
                            "plugins");
    }
  }
}

bool PluginManager::dispatchEvent(Simulation& sim, const std::string& type, const Json& data) {
  bool handled = false;
  const std::string dataJson = data.dump();
  for (const auto& reg : eventHandlers_) {
    if (reg.event_type != type) continue;
    EventContext ctx;
    ctx.host = this;
    ctx.event_type = type.c_str();
    ctx.data_json = dataJson.c_str();
    ctx.sim_time = sim.now_;
    ctx.read_policy = &PluginManager::contextReadPolicy;
    ctx.set_policy = &PluginManager::contextSetPolicy;
    ctx.schedule_event = &PluginManager::contextScheduleEvent;
    if (reg.hook(&ctx) != 0) handled = true;
  }
  return handled;
}

std::map<std::string, double> PluginManager::computeMetrics(Simulation& sim) {
  std::map<std::string, double> out;
  if (metrics_.empty()) return out;
  MetricContext ctx = sim.metricContextBase();
  ctx.host = this;
  ctx.read_policy = &PluginManager::contextReadPolicy;
  for (const auto& reg : metrics_) {
    const double v = reg.hook(&ctx);
    if (std::isfinite(v)) out[reg.name] = v;
  }
  return out;
}

Json PluginManager::metadataJson() const {
  Json arr = Json::array();
  for (const auto& p : plugins_) {
    Json o = Json::object();
    o["name"] = p.name; o["version"] = p.version; o["description"] = p.description;
    o["schema_version"] = p.schema_version; o["plugin_api_version"] = static_cast<std::int64_t>(kPluginApiVersion);
    o["min_api_version"] = static_cast<std::int64_t>(p.min_api); o["max_api_version"] = static_cast<std::int64_t>(p.max_api);
    o["path"] = std::filesystem::path(p.path).filename().string();
    o["sha256"] = p.sha256;
    try { o["config"] = Json::parse(p.config_json); } catch (...) { o["config"] = Json::object(); }
    o["active"] = p.active;
    arr.push_back(std::move(o));
  }
  return arr;
}

Json PluginManager::declarationsJson() const {
  Json o = Json::object();
  for (const auto& r : declarations_) {
    if (!o.contains(r.kind)) o[r.kind] = Json::array();
    o[r.kind].push_back(Json{{"name", r.name}, {"description", r.description}, {"schema", r.schema}, {"plugin", r.plugin}});
  }
  return o;
}

Json PluginManager::inspect() const {
  Json o = Json::object();
  o["plugins"] = metadataJson();
  o["declarations"] = declarationsJson();
  Json ps = Json::array();
  for (const auto& r : policies_)
    ps.push_back(Json{{"name", r.name}, {"policy_name", r.policy_name}, {"plugin", r.plugin}, {"description", r.description}});
  o["policy_hooks"] = std::move(ps);
  Json es = Json::array();
  for (const auto& r : eventHandlers_)
    es.push_back(Json{{"event_type", r.event_type}, {"plugin", r.plugin}, {"description", r.description}});
  o["event_handlers"] = std::move(es);
  Json ms = Json::array();
  for (const auto& r : metrics_)
    ms.push_back(Json{{"name", r.name}, {"unit", r.unit}, {"plugin", r.plugin}, {"description", r.description}});
  o["metrics"] = std::move(ms);
  return o;
}

core::SubsystemInfo PluginManager::describe() const {
  core::SubsystemInfo i;
  i.name = "plugins";
  i.description = "Versioned extension registry: policy hooks, plugin events, metrics and declarative extension types with controlled mutation.";
  i.state_fields = {"loaded plugin metadata", "registrations"};
  i.inputs = {"project plugin requests and configs", "plugin shared libraries", "daily policy-hook phase", "plugin.* events"};
  i.outputs = {"policy adjustments", "plugin events", "plugin_metrics", "declarations for validation and run metadata"};
  i.dependencies = {"world", "policies", "metrics", "kernel"};
  i.cadence_minutes = 1440;
  i.resource_limits = {{"api_version", kPluginApiVersion}, {"direct_state_access", 0}};
  i.metrics = {"plugin_count", "plugin_policy_adjustments"};
  return i;
}

} // namespace civitas::plugins
