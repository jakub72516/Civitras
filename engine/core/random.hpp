// Deterministic, explicitly seeded random streams. No global RNG state exists.
#pragma once

#include "json.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <string>

namespace civitas::core {

class Rng {
public:
  Rng() = default;
  explicit Rng(std::uint64_t seed);
  void seed(std::uint64_t s);
  std::uint64_t nextU64();
  std::uint32_t nextU32() { return static_cast<std::uint32_t>(nextU64() >> 32); }
  double uniform01(); // [0, 1)
  double uniform(double lo, double hi) { return lo + (hi - lo) * uniform01(); }
  std::int64_t rangeInt(std::int64_t lo, std::int64_t hiInclusive);
  bool bernoulli(double p);
  double normal(double mean = 0.0, double stddev = 1.0); // Box-Muller, stateless cache
  std::size_t index(std::size_t n) { return n == 0 ? 0 : static_cast<std::size_t>(rangeInt(0, static_cast<std::int64_t>(n - 1))); }

  Json toJson() const;
  static Rng fromJson(const Json& j);
  const std::array<std::uint64_t, 4>& state() const { return s_; }

private:
  std::array<std::uint64_t, 4> s_{0, 0, 0, 0};
};

// Named, partitioned streams. A stream key derives an independent generator
// from (root_seed, key) so adding a new stream never shifts existing streams.
class RngStreams {
public:
  RngStreams() = default;
  explicit RngStreams(std::uint64_t rootSeed) : rootSeed_(rootSeed) {}
  void reset(std::uint64_t rootSeed);
  Rng& stream(const std::string& key);
  const Rng* find(const std::string& key) const;
  std::uint64_t rootSeed() const { return rootSeed_; }
  std::uint64_t deriveSeed(const std::string& key) const;
  Json toJson() const;
  void fromJson(const Json& j);

private:
  std::uint64_t rootSeed_ = 0;
  std::map<std::string, Rng> streams_;
};

} // namespace civitas::core
