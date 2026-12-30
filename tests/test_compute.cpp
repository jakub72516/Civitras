#include "test_harness.hpp"

#include "compute/compute_backend.hpp"
#include "compute/cpu/cpu_backend.hpp"
#include "distributed/partitioning/partitioning.hpp"
#include "distributed/transport/protocol.hpp"
#include "distributed/recovery/recovery.hpp"

#include <cmath>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <vector>

using namespace civitas::compute;
using civitas::core::Json;
using civitas::distributed::Partition;

namespace {

std::vector<float> seq(std::size_t n, float base = 0.0f) {
  std::vector<float> v(n);
  for (std::size_t i = 0; i < n; ++i) v[i] = base + static_cast<float>(i) * 0.01f;
  return v;
}

EnvironmentBatch makeEnvBatch(int cols, int rows, std::uint64_t seed) {
  EnvironmentBatch b;
  b.cols = cols;
  b.rows = rows;
  b.dt_minutes = 30.0f;
  const std::size_t n = static_cast<std::size_t>(cols) * rows;
  // Deterministic pseudo-random values without the engine RNG dependency.
  auto rnd = [&](std::size_t i, float lo, float hi) {
    std::uint64_t x = seed + i * 2654435761u;
    x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
    const double u = static_cast<double>(x * 524287) / 9007199254740992.0;
    return static_cast<float>(lo + (hi - lo) * u);
  };
  b.temperature_c = seq(n);
  b.pollution = seq(n, 10.0f);
  b.noise_db = seq(n, 40.0f);
  b.flood_risk = seq(n, 0.3f);
  b.built_density.assign(n, 0.0f);
  b.green_cover.assign(n, 0.0f);
  b.pollution_source.assign(n, 0.0f);
  b.noise_target_db.assign(n, 0.0f);
  b.flood_source.assign(n, 0.0f);
  for (std::size_t i = 0; i < n; ++i) {
    b.built_density[i] = rnd(i, 0.0f, 1.0f);
    b.green_cover[i] = rnd(i + 7919, 0.0f, 1.0f);
    b.pollution_source[i] = rnd(i + 104729, 0.0f, 2.0f);
    b.noise_target_db[i] = rnd(i + 15485863, 28.0f, 95.0f);
    b.flood_source[i] = rnd(i + 32452843, 0.0f, 0.05f);
  }
  return b;
}

AgentScoreBatch makeScoreBatch(std::uint32_t requests, std::uint32_t modes, std::uint64_t seed) {
  AgentScoreBatch b;
  b.request_count = requests;
  b.modes_per_request = modes;
  const std::size_t rows = requests * modes;
  auto rnd = [&](std::size_t i) {
    std::uint64_t x = seed + i * 2246822519u;
    x ^= x >> 13; x ^= x << 27; x ^= x >> 17;
    return static_cast<double>(x) / 18446744073709551616.0;
  };
  b.time_decimin.resize(rows);
  b.cost_cents.resize(rows);
  b.preference_bp.resize(rows);
  b.flags.resize(rows);
  for (std::size_t i = 0; i < rows; ++i) {
    const double u = rnd(i);
    const double v = rnd(i + rows);
    if (i % 17 == 0) {
      b.time_decimin[i] = std::numeric_limits<std::int32_t>::min(); // invalid row
    } else {
      b.time_decimin[i] = static_cast<std::int32_t>(u * 600.0);
      b.cost_cents[i] = static_cast<std::int32_t>(v * 900.0);
    }
    b.preference_bp[i] = static_cast<std::int32_t>((v - 0.5) * 800.0);
    b.flags[i] = static_cast<std::uint8_t>((static_cast<int>(u * 8) & 7));
  }
  return b;
}

void testEnvironmentContract() {
  CpuBackend backend(DeviceInfo{});
  EnvironmentBatch b = makeEnvBatch(13, 9, 1234);
  const EnvironmentBatch before = b;
  backend.environmentUpdate(b);
  const std::size_t n = b.temperature_c.size();
  CHECK_EQ(n, 13u * 9u);
  // In-place update of the four dynamic fields; inputs untouched.
  CHECK(b.built_density == before.built_density);
  CHECK(b.green_cover == before.green_cover);
  CHECK(b.pollution_source == before.pollution_source);
  CHECK(b.noise_target_db == before.noise_target_db);
  CHECK(b.flood_source == before.flood_source);
  for (std::size_t i = 0; i < n; ++i) {
    CHECK(b.temperature_c[i] >= -60.0f && b.temperature_c[i] <= 65.0f);
    CHECK(b.pollution[i] >= 0.0f && b.pollution[i] <= 1000.0f);
    CHECK(b.noise_db[i] >= 25.0f && b.noise_db[i] <= 120.0f);
    CHECK(b.flood_risk[i] >= 0.0f && b.flood_risk[i] <= 1.0f);
  }
  // Repeated identical inputs give identical results (determinism).
  EnvironmentBatch b2 = makeEnvBatch(13, 9, 1234);
  backend.environmentUpdate(b2);
  CHECK(b.temperature_c == b2.temperature_c);
  CHECK(b.pollution == b2.pollution);
  CHECK(b.noise_db == b2.noise_db);
  CHECK(b.flood_risk == b2.flood_risk);

  // Shape mismatches are rejected.
  EnvironmentBatch bad = makeEnvBatch(4, 4, 1);
  bad.pollution.resize(10);
  CHECK_THROWS(backend.environmentUpdate(bad));

  // Zero-size grids are rejected (dims must be positive).
  EnvironmentBatch empty = makeEnvBatch(0, 0, 1);
  CHECK_THROWS(backend.environmentUpdate(empty));
}

void testScoringContract() {
  CpuBackend backend(DeviceInfo{});
  AgentScoreBatch b = makeScoreBatch(12, 4, 777);
  AgentScoreResult r = backend.scoreAgents(b);
  CHECK_EQ(r.choice.size(), 12u);
  CHECK_EQ(r.utility.size(), 12u);
  // Every request must pick a valid mode unless all rows are invalid.
  for (std::size_t q = 0; q < r.choice.size(); ++q) {
    CHECK(r.choice[q] >= -1 && r.choice[q] < 4);
    if (r.choice[q] >= 0) CHECK(r.utility[q] > std::numeric_limits<std::int32_t>::min());
  }
  // Integer scoring is bit-exact across invocations.
  AgentScoreResult r2 = backend.scoreAgents(makeScoreBatch(12, 4, 777));
  CHECK(r.choice == r2.choice);
  CHECK(r.utility == r2.utility);
  // The reference formula holds for one hand-computed case.
  AgentScoreBatch one;
  one.request_count = 1;
  one.modes_per_request = 4;
  one.time_decimin = {100, 120, 200, std::numeric_limits<std::int32_t>::min()};
  one.cost_cents = {50, 30, 10, 20};
  one.preference_bp = {0, 120, -50, 0};
  one.flags = {0, 1, 2, 3};
  AgentScoreResult o = backend.scoreAgents(one);
  // u = 10000 - 3*t - 2*c + pref; +120 transit bonus when flags&1; -40 when flags&2.
  // mode0: 10000 - 300 - 100 + 0 = 9600; mode1: 10000-360-60+120+120 = 9820;
  // mode2: 10000-600-20-50-40 = 9290; mode3 invalid.
  CHECK_EQ(o.choice[0], 1);
  CHECK_EQ(o.utility[0], 9820);
  // All-invalid batch selects nothing.
  AgentScoreBatch none = one;
  none.time_decimin = {std::numeric_limits<std::int32_t>::min(), std::numeric_limits<std::int32_t>::min(),
                       std::numeric_limits<std::int32_t>::min(), std::numeric_limits<std::int32_t>::min()};
  AgentScoreResult on = backend.scoreAgents(none);
  CHECK_EQ(on.choice[0], -1);
  CHECK_EQ(on.utility[0], std::numeric_limits<std::int32_t>::min());
  // Shape mismatch is rejected.
  AgentScoreBatch mismatch = makeScoreBatch(5, 4, 1);
  mismatch.flags.resize(10);
  CHECK_THROWS(backend.scoreAgents(mismatch));
}

void testBackendFactory() {
  auto cpu = createComputeBackend("cpu");
  CHECK(cpu->name() == "cpu");
  CHECK(!cpu->deviceInfo().fallback_used);
  CHECK_NEAR(cpu->deviceInfo().environment_abs_tolerance, 1e-4, 1e-15);
  CHECK(cpu->deviceInfo().agent_scores_exact);

  auto empty = createComputeBackend("");
  CHECK(empty->name() == "cpu");

  // Without a CUDA toolkit, cuda/hybrid fall back to CPU with a recorded reason.
  auto cuda = createComputeBackend("cuda");
  CHECK(cuda->deviceInfo().fallback_used || cuda->deviceInfo().active_backend == "cuda");
  if (cuda->deviceInfo().fallback_used) {
    CHECK(!cuda->deviceInfo().fallback_reason.empty());
    CHECK(cuda->deviceInfo().active_backend == "cpu");
  }
  auto hybrid = createComputeBackend("hybrid");
  CHECK(hybrid->name() == "hybrid" || hybrid->deviceInfo().active_backend == "cpu");
  CHECK(hybrid->deviceInfo().agent_scores_exact);

  CHECK_THROWS(createComputeBackend("tpu"));
  CHECK_THROWS(createComputeBackend("CPU!"));

  const std::string list = availableBackends();
  CHECK(list.find("cpu") != std::string::npos);
  CHECK(makeCudaBackend() != nullptr || list == "cpu");
}

void testPartitioning() {
  auto parts = civitas::distributed::partitionUnits(10, 3);
  CHECK_EQ(parts.size(), 3u);
  std::uint32_t total = 0;
  for (const auto& p : parts) {
    CHECK(p.count() > 0);
    total += p.count();
  }
  CHECK_EQ(total, 10u);
  // Contiguous and ordered, earlier workers get the extra unit.
  CHECK_EQ(parts[0].begin, 0u);
  CHECK_EQ(parts[0].end, parts[1].begin);
  CHECK_EQ(parts[1].end, parts[2].begin);
  CHECK_EQ(parts[2].end, 10u);
  CHECK(parts[0].count() >= parts[2].count());

  // Fewer units than workers.
  parts = civitas::distributed::partitionUnits(2, 8);
  CHECK_EQ(parts.size(), 2u);
  // Single worker.
  parts = civitas::distributed::partitionUnits(7, 1);
  CHECK_EQ(parts.size(), 1u);
  CHECK_EQ(parts[0].count(), 7u);
  // Zero units.
  parts = civitas::distributed::partitionUnits(0, 3);
  CHECK(parts.empty() || parts[0].count() == 0u);

  auto rows = civitas::distributed::partitionRows(12, 8, 4);
  std::uint32_t covered = 0;
  for (const auto& p : rows) covered += p.count();
  CHECK_EQ(covered, 12u);
  auto reqs = civitas::distributed::partitionRequests(100, 5);
  covered = 0;
  for (const auto& p : reqs) covered += p.count();
  CHECK_EQ(covered, 100u);

  // Determinism: same inputs always give the same plan.
  auto a = civitas::distributed::partitionRows(17, 5, 4);
  auto b = civitas::distributed::partitionRows(17, 5, 4);
  CHECK(a.size() == b.size());
  for (std::size_t i = 0; i < a.size(); ++i) {
    CHECK_EQ(a[i].worker, b[i].worker);
    CHECK_EQ(a[i].begin, b[i].begin);
    CHECK_EQ(a[i].end, b[i].end);
  }
}

void testProtocolSlices() {
  const EnvironmentBatch full = makeEnvBatch(9, 7, 42);
  std::uint32_t localOffset = 0;
  auto sub = civitas::distributed::sliceEnvironmentRows(full, 2, 5, localOffset);
  CHECK_EQ(sub.cols, 9);
  // Band rows 2..4 plus one halo row above (global row 1) and below (row 5).
  CHECK_EQ(sub.rows, 5u);
  CHECK_EQ(sub.temperature_c.size(), 45u);
  // Halo semantics: local row 0 equals global row 1 (the halo row above the band).
  for (std::size_t c = 0; c < 9; ++c) {
    CHECK_EQ(sub.temperature_c[c], full.temperature_c[1 * 9 + c]);
  }
  // Update the slice, then apply it back into a copy: the band must match the
  // serial reference exactly because the halos expose the same neighbours.
  EnvironmentBatch copy = full;
  CpuBackend backend(DeviceInfo{});
  backend.environmentUpdate(copy);
  backend.environmentUpdate(sub);
  EnvironmentBatch merged = full;
  civitas::distributed::applyEnvironmentSlice(sub, merged, 2, 5, localOffset);
  // Band rows use the same formula and neighbours as the serial reference, so
  // rows 2..4 must match exactly (halo rows carry the pre-update values).
  for (int r = 2; r <= 4; ++r) {
    for (int c = 0; c < 9; ++c) {
      CHECK_NEAR(merged.temperature_c[r * 9 + c], copy.temperature_c[r * 9 + c], 1e-3);
      CHECK_NEAR(merged.pollution[r * 9 + c], copy.pollution[r * 9 + c], 1e-3);
    }
  }

  // Score slicing preserves rows: scoring the slice must agree with the
  // full-batch scoring for the same requests (integer scoring is per-request).
  AgentScoreBatch scores = makeScoreBatch(10, 4, 9);
  auto half = civitas::distributed::sliceScoreRequests(scores, 4, 7);
  CHECK_EQ(half.request_count, 3u);
  CHECK_EQ(half.time_decimin.size(), 12u);
  CpuBackend scoreBackend(DeviceInfo{});
  AgentScoreResult rh = scoreBackend.scoreAgents(half);
  AgentScoreResult r = scoreBackend.scoreAgents(scores);
  for (std::size_t q = 0; q < 3; ++q) {
    CHECK_EQ(rh.choice[q], r.choice[q + 4]);
    CHECK_EQ(rh.utility[q], r.utility[q + 4]);
  }
  AgentScoreResult mergedScores;
  mergedScores.choice.assign(10, -1);
  mergedScores.utility.assign(10, std::numeric_limits<std::int32_t>::min());
  civitas::distributed::applyScoreSlice(rh, mergedScores, 4, 7);
  for (std::size_t q = 4; q < 7; ++q) {
    CHECK_EQ(mergedScores.choice[q], r.choice[q]);
    CHECK_EQ(mergedScores.utility[q], r.utility[q]);
  }

  // JSON round-trips of all payloads are exact.
  auto envJson = civitas::distributed::environmentBatchToJson(sub);
  EnvironmentBatch restored;
  std::string err;
  CHECK(civitas::distributed::environmentBatchFromJson(envJson, restored, &err));
  if (!err.empty()) std::cerr << "env json: " << err << "\n";
  CHECK_EQ(restored.cols, sub.cols);
  CHECK_EQ(restored.rows, sub.rows);
  CHECK(restored.temperature_c == sub.temperature_c);
  CHECK(restored.flood_source == sub.flood_source);
  CHECK(!civitas::distributed::environmentBatchFromJson(Json("bad"), restored, &err));

  auto scoreJson = civitas::distributed::scoreBatchToJson(scores);
  AgentScoreBatch restoredScores;
  CHECK(civitas::distributed::scoreBatchFromJson(scoreJson, restoredScores, &err));
  CHECK_EQ(restoredScores.request_count, 10u);
  CHECK(restoredScores.time_decimin == scores.time_decimin);
  CHECK(!civitas::distributed::scoreBatchFromJson(Json::array(), restoredScores, &err));

  auto resultJson = civitas::distributed::scoreResultToJson(r);
  AgentScoreResult restoredResult;
  CHECK(civitas::distributed::scoreResultFromJson(resultJson, restoredResult, 10, &err));
  CHECK(restoredResult.choice == r.choice);
  CHECK(restoredResult.utility == r.utility);
  CHECK(!civitas::distributed::scoreResultFromJson(Json(nullptr), restoredResult, 10, &err));
}

void testRecovery() {
  civitas::distributed::RetryPolicy policy;
  policy.max_attempts = 4;
  policy.initial_backoff_ms = 1;
  civitas::distributed::RetryStats stats;
  int attempts = 0;
  std::string err;
  bool ok = civitas::distributed::runWithRetry(
      policy,
      [&](std::string* e) {
        ++attempts;
        if (attempts < 3) {
          *e = "transient failure";
          return false;
        }
        return true;
      },
      stats, &err);
  CHECK(ok);
  CHECK_EQ(attempts, 3);
  CHECK_EQ(stats.attempts, 3u);
  CHECK_EQ(stats.retries, 2u);
  CHECK_EQ(stats.failures, 0u);

  // Exhausted retries report failure with the last error text.
  stats = {};
  attempts = 0;
  ok = civitas::distributed::runWithRetry(
      policy,
      [&](std::string* e) {
        ++attempts;
        *e = "always fails";
        return false;
      },
      stats, &err);
  CHECK(!ok);
  CHECK_EQ(attempts, 4);
  CHECK_EQ(stats.failures, 1u);
  CHECK(err.find("always fails") != std::string::npos);
}

} // namespace

int main() {
  testEnvironmentContract();
  testScoringContract();
  testBackendFactory();
  testPartitioning();
  testProtocolSlices();
  testRecovery();
  return test::summary("compute");
}
