#include "recovery.hpp"

#include <algorithm>
#include <chrono>
#include <thread>

namespace civitas::distributed {

bool runWithRetry(const RetryPolicy& policy, const std::function<bool(std::string*)>& op, RetryStats& stats,
                  std::string* error) {
  const int maxAttempts = std::max(1, policy.max_attempts);
  std::string lastError;
  for (int attempt = 1; attempt <= maxAttempts; ++attempt) {
    ++stats.attempts;
    std::string attemptError;
    if (op(&attemptError)) return true;
    lastError = attemptError;
    if (attempt == maxAttempts) break;
    ++stats.retries;
    int delay = policy.initial_backoff_ms;
    for (int i = 1; i < attempt; ++i) delay = std::min(2000, delay * 2);
    if (delay > 0) std::this_thread::sleep_for(std::chrono::milliseconds(delay));
  }
  ++stats.failures;
  if (error) *error = lastError;
  return false;
}

} // namespace civitas::distributed
