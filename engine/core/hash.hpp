#pragma once
#include <cstdint>
#include <string>
#include <string_view>

namespace civitas::core {

// SHA-256 over arbitrary bytes, lowercase hex.
std::string sha256(std::string_view data);
std::uint64_t fnv1a64(std::string_view data);
std::uint64_t splitmix64(std::uint64_t& state);
std::uint64_t hashCombine(std::uint64_t seed, std::uint64_t value);

} // namespace civitas::core
