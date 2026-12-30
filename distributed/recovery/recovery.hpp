// Retry/recovery helpers for idempotent distributed tasks. Backoff uses wall
// clock time on the host side only; simulation time and ordering are never
// affected, and task results are deterministic for a given task id.
#pragma once

#include <cstdint>
#include <functional>
#include <string>

namespace civitas::distributed {

struct RetryPolicy {
  int max_attempts = 3;
  int initial_backoff_ms = 25;
};

struct RetryStats {
  std::uint64_t attempts = 0;
  std::uint64_t retries = 0;
  std::uint64_t failures = 0;
};

// Runs op(attemptError) until it succeeds or max_attempts is exhausted.
// op returns true on success. Each failed attempt increments attempts and, if
// another attempt will follow, retries. Total failures are recorded if the
// operation never succeeds. Sleeps initial_backoff_ms * 2^(attempt-1) ms
// (capped at 2000 ms) between attempts.
bool runWithRetry(const RetryPolicy& policy, const std::function<bool(std::string*)>& op, RetryStats& stats,
                  std::string* error);

} // namespace civitas::distributed
