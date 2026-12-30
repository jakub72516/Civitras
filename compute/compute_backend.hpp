// Compute backend contract. The CPU implementation in compute/cpu is the
// correctness reference. Accelerated backends implement the same operations
// with documented numeric policies and never change scheduling semantics.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace civitas::compute {

struct DeviceInfo {
  std::string requested_backend = "cpu";
  std::string active_backend = "cpu";
  std::string device_name = "CPU reference";
  int device_index = -1;
  std::string compute_capability;
  std::uint64_t total_memory_bytes = 0;
  std::uint64_t free_memory_bytes = 0;
  bool cuda_compiled = false;
  bool fallback_used = false;
  std::string fallback_reason;
  // Numeric promises:
  //   environment_abs_tolerance: CPU/CUDA comparison tolerance per field value.
  //   agent_scores_exact: integer scoring is bit-exact across supported backends.
  double environment_abs_tolerance = 0.0;
  bool agent_scores_exact = true;
};

// Per-cell environment update. Arrays are all cols*rows floats, row-major.
// The first four arrays are updated in place; the rest are read-only inputs.
struct EnvironmentBatch {
  int cols = 0;
  int rows = 0;
  float dt_minutes = 60.0f;
  std::vector<float> temperature_c;
  std::vector<float> pollution;
  std::vector<float> noise_db;
  std::vector<float> flood_risk;
  std::vector<float> built_density;
  std::vector<float> green_cover;
  std::vector<float> pollution_source; // ug/m3 per minute
  std::vector<float> noise_target_db;
  std::vector<float> flood_source;     // risk per minute
};

// Rectangular batch of candidate modes. One row is one (request, mode) pair.
// Modes per request default to 4 (car, transit, walk, freight). Invalid rows
// carry time_decimin = INT32_MIN. time_decimin is tenths of a minute; cost_cents
// is integer cents; preference_bp is hundredths of a utility point.
struct AgentScoreBatch {
  std::uint32_t request_count = 0;
  std::uint32_t modes_per_request = 4;
  std::vector<std::int32_t> time_decimin;
  std::vector<std::int32_t> cost_cents;
  std::vector<std::int32_t> preference_bp;
  std::vector<std::uint8_t> flags; // bit0 transit, bit1 car, bit2 freight
};

struct AgentScoreResult {
  std::vector<std::int32_t> choice;  // mode index per request, -1 if no valid mode
  std::vector<std::int32_t> utility; // utility of chosen mode
};

inline constexpr std::int64_t kScoreBase = 10000;
inline constexpr std::int64_t kScoreTimeWeight = 3;
inline constexpr std::int64_t kScoreCostWeight = 2;
inline constexpr std::int64_t kScoreTransitBonus = 120;
inline constexpr std::int64_t kScoreCarPenalty = -40;

class IComputeBackend {
public:
  virtual ~IComputeBackend() = default;
  virtual std::string name() const = 0;
  virtual void environmentUpdate(EnvironmentBatch& batch) = 0;
  virtual AgentScoreResult scoreAgents(const AgentScoreBatch& batch) = 0;
  virtual DeviceInfo deviceInfo() const = 0;
};

} // namespace civitas::compute
