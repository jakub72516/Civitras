// Coordinator-side compute backend that offloads region-partitioned
// environment updates and request-partitioned agent scoring to TCP workers.
// Results are reduced in deterministic partition order, so the simulation
// trajectory is independent of network timing and worker scheduling.
#pragma once

#include "../../compute/compute_backend.hpp"
#include "worker_client.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace civitas::distributed {

class DistributedBackend final : public compute::IComputeBackend {
public:
  DistributedBackend(const std::vector<std::string>& workerSpecs, std::string workerBackend = "cpu",
                     RetryPolicy policy = {});
  ~DistributedBackend() override = default;

  std::string name() const override { return "distributed"; }
  void environmentUpdate(compute::EnvironmentBatch& batch) override;
  compute::AgentScoreResult scoreAgents(const compute::AgentScoreBatch& batch) override;
  compute::DeviceInfo deviceInfo() const override { return info_; }

  Json metadataJson() const;
  std::size_t workerCount() const { return workers_.size(); }
  std::uint64_t envTasks() const { return envTasks_; }
  std::uint64_t scoreTasks() const { return scoreTasks_; }

private:
  std::unique_ptr<WorkerClient> makeClient(const std::string& spec);

  std::string workerBackend_;
  RetryPolicy policy_;
  std::vector<std::unique_ptr<WorkerClient>> workers_;
  compute::DeviceInfo info_;
  std::uint64_t envTasks_ = 0;
  std::uint64_t scoreTasks_ = 0;
  std::uint64_t nextTaskId_ = 1;
};

} // namespace civitas::distributed
