#include "cpu_backend.hpp"
#include "../../engine/core/json.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace civitas::compute {

namespace {
inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
} // namespace

CpuBackend::CpuBackend(DeviceInfo info) : info_(std::move(info)) {}

void CpuBackend::environmentUpdateReference(EnvironmentBatch& b) {
  const int cols = b.cols, rows = b.rows;
  const std::size_t n = static_cast<std::size_t>(cols) * static_cast<std::size_t>(rows);
  auto valid = [&](const std::vector<float>& v) { return v.size() == n; };
  if (cols <= 0 || rows <= 0 || !valid(b.temperature_c) || !valid(b.pollution) || !valid(b.noise_db) ||
      !valid(b.flood_risk) || !valid(b.built_density) || !valid(b.green_cover) || !valid(b.pollution_source) ||
      !valid(b.noise_target_db) || !valid(b.flood_source))
    throw std::invalid_argument("environment batch shape mismatch");

  const float dt = b.dt_minutes;
  const std::vector<float> t0 = b.temperature_c;
  const std::vector<float> p0 = b.pollution;
  const std::vector<float> n0 = b.noise_db;
  const std::vector<float> f0 = b.flood_risk;
  auto idx = [cols](int r, int c) { return static_cast<std::size_t>(r * cols + c); };
  for (int r = 0; r < rows; ++r) {
    for (int c = 0; c < cols; ++c) {
      const int up = r > 0 ? r - 1 : r;
      const int down = r + 1 < rows ? r + 1 : r;
      const int left = c > 0 ? c - 1 : c;
      const int right = c + 1 < cols ? c + 1 : c;
      const std::size_t i = idx(r, c);
      auto lap = [&](const std::vector<float>& a) {
        return (a[idx(up, c)] + a[idx(down, c)] + a[idx(r, left)] + a[idx(r, right)] - 4.0f * a[i]);
      };
      float nt = t0[i] + dt * (0.0015f * lap(t0) - 0.012f * t0[i] + 0.010f * b.built_density[i] * (1.0f - b.green_cover[i]) -
                               0.018f * b.green_cover[i]);
      float np = p0[i] + dt * (0.0015f * lap(p0) - 0.012f * p0[i] + b.pollution_source[i]);
      float nn = n0[i] + dt * (0.0015f * lap(n0) - 0.030f * (n0[i] - b.noise_target_db[i]));
      float nf = f0[i] + dt * (0.0012f * lap(f0) - 0.010f * f0[i] + b.flood_source[i]);
      b.temperature_c[i] = clampf(nt, -60.0f, 65.0f);
      b.pollution[i] = clampf(np, 0.0f, 1000.0f);
      b.noise_db[i] = clampf(nn, 25.0f, 120.0f);
      b.flood_risk[i] = clampf(nf, 0.0f, 1.0f);
    }
  }
}

void CpuBackend::environmentUpdate(EnvironmentBatch& batch) { environmentUpdateReference(batch); }

AgentScoreResult CpuBackend::scoreAgentsReference(const AgentScoreBatch& b) {
  AgentScoreResult out;
  const std::size_t rows = static_cast<std::size_t>(b.request_count) * b.modes_per_request;
  if (b.time_decimin.size() != rows || b.cost_cents.size() != rows || b.preference_bp.size() != rows || b.flags.size() != rows)
    throw std::invalid_argument("agent score batch shape mismatch");
  out.choice.assign(b.request_count, -1);
  out.utility.assign(b.request_count, std::numeric_limits<std::int32_t>::min());
  const std::int64_t kMin = std::numeric_limits<std::int32_t>::min();
  for (std::uint32_t q = 0; q < b.request_count; ++q) {
    std::int64_t best = kMin;
    std::int32_t bestMode = -1;
    for (std::uint32_t m = 0; m < b.modes_per_request; ++m) {
      const std::size_t i = static_cast<std::size_t>(q) * b.modes_per_request + m;
      const std::int32_t t = b.time_decimin[i];
      const std::int32_t c = b.cost_cents[i];
      if (t == std::numeric_limits<std::int32_t>::min() || t < 0 || c < 0) continue;
      std::int64_t u = kScoreBase - static_cast<std::int64_t>(t) * kScoreTimeWeight -
                       static_cast<std::int64_t>(c) * kScoreCostWeight + b.preference_bp[i];
      if (b.flags[i] & 1u) u += kScoreTransitBonus;
      if (b.flags[i] & 2u) u += kScoreCarPenalty;
      u = std::clamp<std::int64_t>(u, kMin + 1, std::numeric_limits<std::int32_t>::max());
      if (u > best) {
        best = u;
        bestMode = static_cast<std::int32_t>(m);
      }
    }
    out.choice[q] = bestMode;
    out.utility[q] = bestMode >= 0 ? static_cast<std::int32_t>(best) : std::numeric_limits<std::int32_t>::min();
  }
  return out;
}

AgentScoreResult CpuBackend::scoreAgents(const AgentScoreBatch& batch) { return scoreAgentsReference(batch); }

std::unique_ptr<IComputeBackend> makeCpuBackend(const std::string& requested, bool fallback, const std::string& reason) {
  DeviceInfo info;
  info.requested_backend = requested;
  info.active_backend = "cpu";
  info.device_name = "CPU reference (deterministic scalar/float32)";
  info.device_index = -1;
  info.fallback_used = fallback;
  info.fallback_reason = reason;
  info.environment_abs_tolerance = 1e-4; // tolerance for comparison with CUDA
  info.agent_scores_exact = true;
  return std::make_unique<CpuBackend>(std::move(info));
}

std::unique_ptr<IComputeBackend> createComputeBackend(const std::string& requestedRaw) {
  std::string requested = requestedRaw;
  std::transform(requested.begin(), requested.end(), requested.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  if (requested.empty() || requested == "cpu" || requested == "reference") return makeCpuBackend("cpu");
  if (requested == "cuda" || requested == "gpu") {
    if (auto cuda = makeCudaBackend()) return cuda;
    return makeCpuBackend(requested, true, "CUDA backend is not compiled or no supported device is available");
  }
  if (requested == "hybrid") {
    if (auto cuda = makeCudaBackend()) {
      class HybridBackend final : public IComputeBackend {
      public:
        HybridBackend(std::unique_ptr<IComputeBackend> gpu, std::unique_ptr<IComputeBackend> cpu)
            : gpu_(std::move(gpu)), cpu_(std::move(cpu)) {
          info_ = gpu_->deviceInfo();
          info_.requested_backend = "hybrid";
          info_.active_backend = "hybrid";
          info_.device_name = "Hybrid: " + info_.device_name + " + CPU reference (agent scoring)";
          info_.environment_abs_tolerance = 1e-4;
          info_.agent_scores_exact = true;
        }
        std::string name() const override { return "hybrid"; }
        void environmentUpdate(EnvironmentBatch& b) override { gpu_->environmentUpdate(b); }
        AgentScoreResult scoreAgents(const AgentScoreBatch& b) override { return cpu_->scoreAgents(b); }
        DeviceInfo deviceInfo() const override { return info_; }

      private:
        std::unique_ptr<IComputeBackend> gpu_, cpu_;
        DeviceInfo info_;
      };
      return std::make_unique<HybridBackend>(std::move(cuda), makeCpuBackend("hybrid"));
    }
    return makeCpuBackend("hybrid", true, "CUDA backend is not compiled or no supported device is available");
  }
  throw std::invalid_argument("unknown compute backend '" + requestedRaw + "' (expected cpu, cuda, or hybrid)");
}

std::string availableBackends() {
  std::string s = "cpu";
  if (makeCudaBackend()) s += ", cuda, hybrid";
  return s;
}

} // namespace civitas::compute
