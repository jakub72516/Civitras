// Civitas result schema (civitas.result/v1): summary statistics and exports
// derived from a run directory (metrics, history, logs, manifest).
#pragma once

#include "../schema.hpp"

#include <string>
#include <vector>

namespace civitas::formats {

// Deterministic summary of numeric metric series: first/latest/min/max/avg
// where meaningful, plus peak timestamps for selected indicators.
Json summarizeMetrics(const std::vector<Json>& metrics);

// Builds a civitas.result/v1 document from a run directory.
bool buildResultDocument(const std::string& runDir, Json& outDocument, Diagnostics& diags, bool includeHistory = true,
                         bool includeLogs = false);

// Exports: result JSON (civitas.result/v1), metric time series as CSV, and
// history as NDJSON. All deterministic and independent of wall-clock time.
bool exportResultJson(const std::string& runDir, const std::string& outPath, Diagnostics& diags,
                      bool includeHistory = true, bool includeLogs = false);
bool exportMetricsCsv(const std::string& runDir, const std::string& outPath, Diagnostics& diags,
                      const std::vector<std::string>& fields = {});
bool exportHistoryNdjson(const std::string& runDir, const std::string& outPath, Diagnostics& diags);

// Renders a compact human-readable summary block for CLI output.
std::string formatResultSummary(const Json& resultDoc);

} // namespace civitas::formats
