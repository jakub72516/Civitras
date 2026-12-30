#pragma once
#include "../compute_backend.hpp"

#include <string>

namespace civitas::compute {

class CpuBackend final : public IComputeBackend {
public:
  explicit CpuBackend(DeviceInfo info);
  std::string name() const override { return "cpu"; }
  void environmentUpdate(EnvironmentBatch& batch) override;
  AgentScoreResult scoreAgents(const AgentScoreBatch& batch) override;
  DeviceInfo deviceInfo() const override { return info_; }

  static void environmentUpdateReference(EnvironmentBatch& batch);
  static AgentScoreResult scoreAgentsReference(const AgentScoreBatch& batch);

private:
  DeviceInfo info_;
};

std::unique_ptr<IComputeBackend> makeCpuBackend(const std::string& requested = "cpu", bool fallback = false,
                                                const std::string& reason = "");
std::unique_ptr<IComputeBackend> makeCudaBackend(); // nullptr when unavailable
std::unique_ptr<IComputeBackend> createComputeBackend(const std::string& requested);
std::string availableBackends();

} // namespace civitas::compute
