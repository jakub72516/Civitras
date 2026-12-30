#include "random.hpp"
#include "hash.hpp"

#include <cmath>
#include <cstdio>

namespace civitas::core {

namespace {
inline std::uint64_t rotl(std::uint64_t x, int k) { return (x << k) | (x >> (64 - k)); }
} // namespace

Rng::Rng(std::uint64_t seed) { this->seed(seed); }

void Rng::seed(std::uint64_t s) {
  std::uint64_t x = s;
  for (auto& word : s_) word = splitmix64(x);
}

std::uint64_t Rng::nextU64() {
  const std::uint64_t result = rotl(s_[1] * 5, 7) * 9;
  const std::uint64_t t = s_[1] << 17;
  s_[2] ^= s_[0];
  s_[3] ^= s_[1];
  s_[1] ^= s_[2];
  s_[0] ^= s_[3];
  s_[2] ^= t;
  s_[3] = rotl(s_[3], 45);
  return result;
}

double Rng::uniform01() { return static_cast<double>(nextU64() >> 11) * (1.0 / 9007199254740992.0); }

std::int64_t Rng::rangeInt(std::int64_t lo, std::int64_t hiInclusive) {
  if (hiInclusive <= lo) return lo;
  const auto span = static_cast<std::uint64_t>(hiInclusive - lo) + 1ULL;
  // Rejection sampling for unbiased bounded integers.
  const std::uint64_t limit = UINT64_MAX - (UINT64_MAX % span);
  std::uint64_t v;
  do { v = nextU64(); } while (v >= limit);
  return lo + static_cast<std::int64_t>(v % span);
}

bool Rng::bernoulli(double p) {
  if (p <= 0.0) return false;
  if (p >= 1.0) return true;
  return uniform01() < p;
}

double Rng::normal(double mean, double stddev) {
  double u1 = uniform01();
  if (u1 < 1e-300) u1 = 1e-300;
  const double u2 = uniform01();
  return mean + stddev * std::sqrt(-2.0 * std::log(u1)) * std::cos(6.2831853071795864769 * u2);
}

namespace {
std::string u64Hex(std::uint64_t v) {
  char buf[17];
  std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(v));
  return std::string(buf);
}
std::uint64_t jsonToU64(const Json& j) {
  if (j.isString()) {
    const std::string& s = j.asString();
    if (s.empty()) throw JsonError("empty 64-bit value");
    std::size_t consumed = 0;
    const unsigned long long v = std::stoull(s, &consumed, 16);
    if (consumed != s.size()) throw JsonError("invalid 64-bit hexadecimal value");
    return static_cast<std::uint64_t>(v);
  }
  if (j.isNumber()) return static_cast<std::uint64_t>(j.asInt());
  throw JsonError("expected 64-bit number or hex string");
}
} // namespace

Json Rng::toJson() const {
  Json a = Json::array();
  for (auto w : s_) a.push_back(u64Hex(w));
  return a;
}

Rng Rng::fromJson(const Json& j) {
  Rng r;
  const auto& a = j.asArray();
  if (a.size() != 4) throw JsonError("Rng state must contain 4 words");
  for (std::size_t i = 0; i < 4; ++i) r.s_[i] = jsonToU64(a[i]);
  return r;
}

void RngStreams::reset(std::uint64_t rootSeed) {
  rootSeed_ = rootSeed;
  streams_.clear();
}

std::uint64_t RngStreams::deriveSeed(const std::string& key) const {
  std::uint64_t h = fnv1a64(key);
  h ^= rootSeed_ + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
  std::uint64_t x = h;
  return splitmix64(x);
}

Rng& RngStreams::stream(const std::string& key) {
  auto it = streams_.find(key);
  if (it == streams_.end()) it = streams_.emplace(key, Rng(deriveSeed(key))).first;
  return it->second;
}

const Rng* RngStreams::find(const std::string& key) const {
  auto it = streams_.find(key);
  return it == streams_.end() ? nullptr : &it->second;
}

Json RngStreams::toJson() const {
  Json o = Json::object();
  o["root_seed"] = u64Hex(rootSeed_);
  Json s = Json::object();
  for (const auto& [k, rng] : streams_) s[k] = rng.toJson();
  o["streams"] = std::move(s);
  return o;
}

void RngStreams::fromJson(const Json& j) {
  rootSeed_ = jsonToU64(j.at("root_seed"));
  streams_.clear();
  for (const auto& [k, v] : j.at("streams").asObject()) streams_[k] = Rng::fromJson(v);
}

} // namespace civitas::core
