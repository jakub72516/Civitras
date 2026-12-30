// Civitas persistence: run directories, append-only output streams, compressed
// checkpoints, resume helpers and deterministic comparison/divergence reports.
//
// The engine itself never touches the filesystem; persistence is a host-side
// layer used by the CLI, viewer server and tests.
#pragma once

#include "../core/engine.hpp"

#include <cstdint>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace civitas::persistence {

using core::Json;
using core::SimTime;

// gzip (RFC 1952) compression helpers built on zlib.
bool gzipCompress(std::string_view in, std::string& out, std::string* error = nullptr);
bool gzipDecompress(std::string_view in, std::string& out, std::string* error = nullptr);

// Checkpoints are gzip-compressed JSON documents. Files carry a small header
// inside the gzip payload: the raw JSON snapshot.
bool saveCheckpointFile(const std::string& path, const Json& snapshot, std::string* error = nullptr);
bool loadCheckpointFile(const std::string& path, Json& snapshot, std::string* error = nullptr);

// Deterministic checkpoint filename for a simulation time.
std::string checkpointFilename(SimTime t);

// Receives engine observations and writes a run directory:
//   manifest.json          civitas.run/v1 metadata (rewritten atomically)
//   metrics.ndjson         one metric sample per line
//   history.ndjson         one domain event per line
//   logs.ndjson            one log record per line
//   checkpoints/ckpt-*.json.gz
class RunSink : public core::IRunSink {
public:
  RunSink() = default;
  ~RunSink() override;
  RunSink(const RunSink&) = delete;
  RunSink& operator=(const RunSink&) = delete;

  // Prepares the run directory. Existing output files are truncated; the
  // manifest is written as manifest.json (with format civitas.run/v1).
  bool begin(const std::string& runDir, const Json& manifest, std::string* error = nullptr);
  void close();

  // Rewrites the NDJSON streams from a checkpoint's "outputs" block so that
  // resuming a run never duplicates or loses records.
  bool seedFromCheckpointOutputs(const Json& outputs, std::string* error = nullptr);
  // Rewrites all output streams directly from in-memory simulation state.
  bool seedFromSimulation(const core::Simulation& sim, std::string* error = nullptr);

  bool updateManifest(const Json& manifest, std::string* error = nullptr);

  void onDomainEvent(const Json& record) override;
  void onMetric(const Json& sample) override;
  void onLog(const Json& record) override;
  void onCheckpoint(const Json& snapshot) override;

  const std::string& dir() const { return dir_; }
  std::size_t checkpointsWritten() const { return checkpointsWritten_; }
  const std::string& lastCheckpointPath() const { return lastCheckpointPath_; }
  bool failed() const { return !lastError_.empty(); }
  const std::string& lastError() const { return lastError_; }

private:
  bool appendLine(std::ofstream& out, const Json& value);
  bool openStreams(bool truncate, std::string* error);

  std::string dir_;
  std::ofstream history_;
  std::ofstream metrics_;
  std::ofstream logs_;
  std::size_t checkpointsWritten_ = 0;
  std::string lastCheckpointPath_;
  std::string lastError_;
};

// Manifest and stream readers.
bool writeRunManifest(const std::string& dir, const Json& manifest, std::string* error = nullptr);
bool readRunManifest(const std::string& dir, Json& out, std::string* error = nullptr);
bool readNdjsonFile(const std::string& path, std::vector<Json>& out, std::string* error = nullptr,
                    std::size_t* badLine = nullptr);
bool readRunMetrics(const std::string& dir, std::vector<Json>& out, std::string* error = nullptr);
bool readRunHistory(const std::string& dir, std::vector<Json>& out, std::string* error = nullptr);
bool readRunLogs(const std::string& dir, std::vector<Json>& out, std::string* error = nullptr);

// Sorted list of checkpoints (sim time, absolute path).
std::vector<std::pair<SimTime, std::string>> listCheckpoints(const std::string& dir);
bool loadLatestCheckpoint(const std::string& dir, Json& snapshot, std::string* loadedPath = nullptr,
                          std::string* error = nullptr);
bool loadCheckpointAtOrBefore(const std::string& dir, SimTime t, Json& snapshot, std::string* loadedPath = nullptr,
                              std::string* error = nullptr);

// First divergence between two record streams, comparing every field.
struct Divergence {
  bool found = false;
  std::string stream; // "metrics" | "history" | "logs" | "manifest" | ...
  std::string path;   // JSON pointer-ish path of first differing value
  SimTime time = -1;
  std::size_t index = 0;
  Json left;
  Json right;

  std::string describe() const;
  Json toJson() const;
};

Divergence compareRecords(const std::vector<Json>& a, const std::vector<Json>& b, const std::string& stream,
                          bool compareStateHashOnly = false);
struct RunComparison {
  bool identical = false;
  Divergence first;
  std::size_t metricsCompared = 0;
  std::size_t historyCompared = 0;
  std::size_t leftMetrics = 0;
  std::size_t rightMetrics = 0;
  std::size_t leftHistory = 0;
  std::size_t rightHistory = 0;
  std::string leftStateHash;
  std::string rightStateHash;
  Json toJson() const;
};
RunComparison compareRuns(const std::string& dirA, const std::string& dirB, bool includeHistory = true);

// Small helpers shared by CLI and viewer.
std::string sha256FileContent(const std::string& path);
bool directoryExists(const std::string& path);
bool removeRunOutputs(const std::string& dir, std::string* error = nullptr);

} // namespace civitas::persistence
