// Civitas deterministic simulation orchestrator.
// The engine has no dependency on wall-clock time, the filesystem, the viewer,
// or CUDA APIs. Hosts inject a compute backend and optional observer sinks.
#pragma once

#include "event_kernel.hpp"
#include "json.hpp"
#include "random.hpp"
#include "subsystem.hpp"
#include "version.hpp"
#include "invariants.hpp"
#include "../events/domain_events.hpp"
#include "../world/world.hpp"
#include "../agents/agents.hpp"
#include "../mobility/mobility.hpp"
#include "../economy/economy.hpp"
#include "../services/services.hpp"
#include "../environment/environment.hpp"
#include "../policies/policies.hpp"
#include "../metrics/metrics.hpp"
#include "../../compute/compute_backend.hpp"
#include "../plugins/plugin_manager.hpp"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace civitas::core {

struct RunSettings {
  std::uint64_t seed = 42;
  SimTime end_minute = 1440;
  std::string backend = "cpu";
  std::string scenario_name;
  std::string project_name;
  std::int64_t metric_every_minutes = 30;
  std::int64_t snapshot_every_minutes = 60;
  bool record_events = true;
  std::map<std::string, SimTime> cadence;
};

class IRunSink {
public:
  virtual ~IRunSink() = default;
  virtual void onDomainEvent(const Json& record) { (void)record; }
  virtual void onMetric(const Json& sample) { (void)sample; }
  virtual void onLog(const Json& record) { (void)record; }
  virtual void onCheckpoint(const Json& snapshot) { (void)snapshot; }
};

class Simulation {
public:
  Simulation();

  // Initializes from a validated, compiled world and declarative scheduled
  // events. The compute backend and plugin manager are non-owning and must
  // outlive the Simulation.
  void initialize(const world::World& initialWorld, const std::vector<events::ScheduledEventDef>& scheduled,
                  const RunSettings& settings, compute::IComputeBackend& backend,
                  plugins::PluginManager* pluginManager = nullptr);

  // Runs all event batches with time <= target. Returns number of batches.
  std::int64_t runTo(SimTime target);
  // Processes the next event batch. Returns false when the run has reached its
  // configured end minute; in that case final metrics are recorded.
  bool stepNextBatch(SimTime* batchTime = nullptr);
  // Records final metrics if not already done at the current end time.
  void finalize();

  // Checkpoint / replay / branching.
  Json stateBody() const;
  std::string stateHash() const;
  Json snapshot() const;
  bool restore(const Json& snapshot, compute::IComputeBackend& backend, plugins::PluginManager* pluginManager,
               std::string* error = nullptr);
  void extendRun(SimTime newEndMinute);

  // Observation API.
  void setSink(IRunSink* sink) { sink_ = sink; }
  IRunSink* sink() const { return sink_; }
  void recordDomainEvent(const std::string& type, Json data, const std::string& source = "simulation");
  void log(const std::string& level, const std::string& subsystem, const std::string& message,
           Json fields = Json::object());
  void recordMetrics();

  // Runtime invariants (pure reads; never affect the simulation state).
  void verifyInvariants();
  const InvariantReport& invariantState() const { return invariants_; }
  Json runMetadata() const;
  Json subsystemCatalog() const;
  Json inspectEntity(world::EntityId id) const;
  Json inspectLocation(double x, double y) const;
  Json inspectEntityAt(world::EntityId id, SimTime atTime) const;
  Json latestMetrics() const;
  Json historyJson() const;
  Json logsJson() const;
  plugins::MetricContext metricContextBase() const;

  SimTime now() const { return now_; }
  const RunSettings& settings() const { return settings_; }
  bool atEnd() const { return now_ >= settings_.end_minute; }
  std::string nextEventType() const;

  // State. Public to subsystem implementations; hosts should prefer the API above.
  RunSettings settings_;
  world::World world;
  EventKernel kernel;
  RngStreams rng;
  policies::Policies policies;
  agents::Population population;
  mobility::Mobility mobility;
  economy::Economy economy;
  services::Services services;
  environment::Environment environment;
  metrics::MetricsRecorder metrics;
  compute::IComputeBackend* computeBackend = nullptr;
  plugins::PluginManager* plugins = nullptr;
  SimTime now_ = 0;
  IRunSink* sink_ = nullptr;
  bool initialized_ = false;
  std::uint64_t domainEventSeq = 1;

  std::vector<Json> history;
  std::vector<Json> logs;

private:
  void scheduleRepeating(const std::string& type, SimTime first, SimTime period, int priority);
  void handleEvent(const Event& event);
  void handleDomainEvent(const Event& event);
  void tickSubsystem(const std::string& name);
  Json snapshotWithState(const Json& body) const;
  void scheduleMetricsAndCheckpoints();
  bool finalized_ = false;
  SimTime finalizedAt_ = -1;
  // Grid coverage of the pre-scheduled metrics/checkpoint markers: the last
  // marker time scheduled for each. extendRun/restore reschedule only times
  // beyond these, so markers are never duplicated.
  SimTime metricsMarkerThrough_ = 0;
  SimTime snapshotMarkerThrough_ = 0;
  InvariantReport invariants_;
};

} // namespace civitas::core
