// Runtime invariants for the simulation state. Checks are pure reads: they
// never mutate state, never consume RNG, and therefore never change the
// deterministic trajectory or the state hash.
#pragma once

#include "json.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace civitas::core {

class Simulation;

struct InvariantViolation {
  std::string check;
  std::string detail;
};

struct InvariantReport {
  std::uint64_t checks = 0;
  std::vector<InvariantViolation> violations;

  bool ok() const { return violations.empty(); }
  Json toJson(std::size_t maxViolations = 20) const;
};

// Verifies structural and range invariants across world terrain, network,
// population, mobility, services, economy, policy bounds, metric history and
// the event kernel. Returns every violation found (never throws).
InvariantReport checkInvariants(const Simulation& sim);

} // namespace civitas::core
