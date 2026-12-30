#pragma once
#include "plugin_api.hpp"
#include "../core/json.hpp"
#include "../core/subsystem.hpp"
#include "../world/world.hpp"

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace civitas::core {
class Simulation;
}

namespace civitas::plugins {

using core::Json;

struct LoadedPlugin {
  std::string name, version, description, schema_version, path, sha256, config_json;
  std::uint32_t min_api = 0, max_api = 0;
  bool active = false;
};

struct PolicyRegistration {
  std::string plugin, name, policy_name, description;
  double default_value = 0.0, min_value = 0.0, max_value = 1.0;
  PolicyHook hook = nullptr;
};
struct EventRegistration {
  std::string plugin, event_type, description;
  EventHook hook = nullptr;
};
struct MetricRegistration {
  std::string plugin, name, unit, description;
  MetricHook hook = nullptr;
};
struct DeclarationRegistration {
  std::string plugin, kind, name, description, schema;
};

class PluginManager final : public PluginHost {
public:
  PluginManager();
  ~PluginManager() override;
  PluginManager(const PluginManager&) = delete;
  PluginManager& operator=(const PluginManager&) = delete;

  // Loads a plugin shared library. Performs API/schema checks and the plugin's
  // own validate() BEFORE init(). On failure returns false and leaves no
  // registrations from that plugin behind.
  bool load(const std::string& path, const std::string& config_json, std::string* error,
            world::World* world = nullptr);
  // Loads every plugin required by the project. Search order: explicit paths
  // from the project entry and searchDirs (which the host populates from CLI
  // flags, project-local plugins/, and install plugin directories).
  bool loadRequested(world::World* world, const Json& projectPlugins, const std::vector<std::string>& searchDirs,
                     std::string* error);
  void shutdownAll();

  // Host API implementation.
  std::uint32_t apiVersion() const override { return kPluginApiVersion; }
  bool registerPolicy(const PolicySpec& spec) override;
  bool registerEventHandler(const EventHandlerSpec& spec) override;
  bool registerMetric(const MetricSpec& spec) override;
  bool registerAgentType(const DeclarationSpec& spec) override;
  bool registerBuildingType(const DeclarationSpec& spec) override;
  bool registerTransportMode(const DeclarationSpec& spec) override;
  bool registerSubsystemBehavior(const DeclarationSpec& spec) override;
  bool registerDeclaration(const std::string& kind, const DeclarationSpec& spec);
  void log(const char* level, const char* message) override;

  // Simulation callbacks.
  void bind(core::Simulation* sim);
  core::Simulation* boundSimulation() const { return sim_; }
  void applyPolicyHooks(core::Simulation& sim);
  bool dispatchEvent(core::Simulation& sim, const std::string& type, const core::Json& data);
  std::map<std::string, double> computeMetrics(core::Simulation& sim);
  bool hasEventHandler(const std::string& type) const;
  bool hasPolicy(const std::string& policyName) const;
  bool hasPlugin(const std::string& name) const;

  Json metadataJson() const;
  Json declarationsJson() const;
  Json inspect() const;
  const std::vector<LoadedPlugin>& plugins() const { return plugins_; }
  const std::vector<PolicyRegistration>& policies() const { return policies_; }
  const std::vector<EventRegistration>& events() const { return eventHandlers_; }
  const std::vector<MetricRegistration>& metrics() const { return metrics_; }
  const std::vector<DeclarationRegistration>& declarations() const { return declarations_; }
  core::SubsystemInfo describe() const;

  // Callback bridge (used by PolicyContext/EventContext function pointers).
  static double contextReadPolicy(void* host, const char* name);
  static int contextSetPolicy(void* host, const char* name, double value);
  static int contextScheduleEvent(void* host, const char* type, std::int64_t atMinute, const char* dataJson);

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
  core::Simulation* sim_ = nullptr;
  world::World* registrationWorld_ = nullptr;
  std::string loadingPlugin_;
  std::vector<LoadedPlugin> plugins_;
  std::vector<PolicyRegistration> policies_;
  std::vector<EventRegistration> eventHandlers_;
  std::vector<MetricRegistration> metrics_;
  std::vector<DeclarationRegistration> declarations_;
  std::vector<std::string> pendingLogs_;
};

} // namespace civitas::plugins
