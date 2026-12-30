// Optional CUDA compute backend. Built only when CIVITAS_ENABLE_CUDA=ON and a
// CUDA compiler/toolkit is available. If no supported device is present,
// makeCudaBackend() returns nullptr and the factory records a CPU fallback.
#include "../cpu/cpu_backend.hpp"
#include "cuda_kernels.hpp"

#include <cuda_runtime.h>

#include <limits>
#include <stdexcept>
#include <string>

namespace civitas::compute {

namespace {

class CudaBackend final : public IComputeBackend {
public:
  CudaBackend(int device, const cudaDeviceProp& prop, DeviceInfo info) : device_(device), info_(std::move(info)) {
    (void)prop;
  }

  std::string name() const override { return "cuda"; }

  void environmentUpdate(EnvironmentBatch& batch) override {
    validateEnvironment(batch);
    EnvironmentBatch out = batch;
    cudaSetDevice(device_);
    cuda_detail::launchEnvironmentUpdate(batch, out, nullptr);
    if (cudaDetailError("environmentUpdate")) {
      throw std::runtime_error(std::string("CUDA environmentUpdate failed: ") + cuda_detail::lastKernelError());
    }
    batch.temperature_c = std::move(out.temperature_c);
    batch.pollution = std::move(out.pollution);
    batch.noise_db = std::move(out.noise_db);
    batch.flood_risk = std::move(out.flood_risk);
  }

  AgentScoreResult scoreAgents(const AgentScoreBatch& batch) override {
    validateScore(batch);
    AgentScoreResult out;
    out.choice.assign(batch.request_count, -1);
    out.utility.assign(batch.request_count, std::numeric_limits<std::int32_t>::min());
    if (batch.request_count == 0) return out;
    cudaSetDevice(device_);
    cuda_detail::launchScoreAgents(batch, out, nullptr);
    if (cudaDetailError("scoreAgents")) {
      throw std::runtime_error(std::string("CUDA scoreAgents failed: ") + cuda_detail::lastKernelError());
    }
    return out;
  }

  DeviceInfo deviceInfo() const override { return info_; }

private:
  static void validateEnvironment(const EnvironmentBatch& b) {
    const std::size_t n = static_cast<std::size_t>(b.cols) * static_cast<std::size_t>(b.rows);
    if (b.cols <= 0 || b.rows <= 0 || b.temperature_c.size() != n || b.pollution.size() != n ||
        b.noise_db.size() != n || b.flood_risk.size() != n || b.built_density.size() != n ||
        b.green_cover.size() != n || b.pollution_source.size() != n || b.noise_target_db.size() != n ||
        b.flood_source.size() != n)
      throw std::invalid_argument("environment batch shape mismatch");
  }
  static void validateScore(const AgentScoreBatch& b) {
    const std::size_t rows = static_cast<std::size_t>(b.request_count) * b.modes_per_request;
    if (b.time_decimin.size() != rows || b.cost_cents.size() != rows || b.preference_bp.size() != rows ||
        b.flags.size() != rows)
      throw std::invalid_argument("agent score batch shape mismatch");
  }
  static bool cudaDetailError(const char* op) {
    (void)op;
    return cuda_detail::lastKernelError()[0] != 'n' || std::string(cuda_detail::lastKernelError()) != "no error";
  }

  int device_ = 0;
  DeviceInfo info_;
};

} // namespace

std::unique_ptr<IComputeBackend> makeCudaBackend() {
  int count = 0;
  if (cudaGetDeviceCount(&count) != cudaSuccess || count <= 0) return nullptr;
  int device = 0;
  if (cudaSetDevice(device) != cudaSuccess) return nullptr;
  cudaDeviceProp prop{};
  if (cudaGetDeviceProperties(&prop, device) != cudaSuccess) return nullptr;
  std::size_t freeMem = 0, totalMem = 0;
  cudaMemGetInfo(&freeMem, &totalMem);
  DeviceInfo info;
  info.requested_backend = "cuda";
  info.active_backend = "cuda";
  info.device_name = prop.name;
  info.device_index = device;
  info.compute_capability = std::to_string(prop.major) + "." + std::to_string(prop.minor);
  info.total_memory_bytes = static_cast<std::uint64_t>(totalMem);
  info.free_memory_bytes = static_cast<std::uint64_t>(freeMem);
  info.cuda_compiled = true;
  info.fallback_used = false;
  info.fallback_reason.clear();
  info.environment_abs_tolerance = 1e-4; // documented CPU/CUDA tolerance; not assumed bit-exact
  info.agent_scores_exact = true;
  return std::make_unique<CudaBackend>(device, prop, std::move(info));
}

} // namespace civitas::compute
