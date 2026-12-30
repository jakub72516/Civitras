#include "persistence.hpp"

#include "../core/hash.hpp"

#include <zlib.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <sstream>

namespace civitas::persistence {

namespace fs = std::filesystem;

namespace {
constexpr const char* kFormat = "civitas.run/v1";

bool readWholeFile(const std::string& path, std::string& out, std::string* error) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    if (error) *error = "cannot open '" + path + "'";
    return false;
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  out = ss.str();
  return true;
}

bool writeWholeFile(const std::string& path, const std::string& content, std::string* error) {
  std::error_code ec;
  const fs::path p(path);
  if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    if (error) *error = "cannot write '" + path + "'";
    return false;
  }
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
  if (!out) {
    if (error) *error = "failed while writing '" + path + "'";
    return false;
  }
  return true;
}

std::string pathIn(const std::string& dir, const std::string& name) {
  return (fs::path(dir) / name).string();
}

std::string jsonValuePreview(const Json& v) {
  std::string s = v.dump();
  if (s.size() > 160) s = s.substr(0, 157) + "...";
  return s;
}

} // namespace

bool gzipCompress(std::string_view in, std::string& out, std::string* error) {
  z_stream zs{};
  if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
    if (error) *error = "zlib deflateInit2 failed";
    return false;
  }
  zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(in.data()));
  zs.avail_in = static_cast<uInt>(in.size());
  out.clear();
  char buffer[32768];
  int rc = Z_OK;
  do {
    zs.next_out = reinterpret_cast<Bytef*>(buffer);
    zs.avail_out = sizeof(buffer);
    rc = deflate(&zs, Z_FINISH);
    if (rc != Z_OK && rc != Z_STREAM_END && rc != Z_BUF_ERROR) {
      deflateEnd(&zs);
      if (error) *error = "zlib deflate failed";
      return false;
    }
    out.append(buffer, sizeof(buffer) - zs.avail_out);
  } while (rc != Z_STREAM_END);
  deflateEnd(&zs);
  return true;
}

bool gzipDecompress(std::string_view in, std::string& out, std::string* error) {
  z_stream zs{};
  if (inflateInit2(&zs, 15 + 16) != Z_OK) {
    if (error) *error = "zlib inflateInit2 failed";
    return false;
  }
  zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(in.data()));
  zs.avail_in = static_cast<uInt>(in.size());
  out.clear();
  char buffer[32768];
  int rc = Z_OK;
  do {
    zs.next_out = reinterpret_cast<Bytef*>(buffer);
    zs.avail_out = sizeof(buffer);
    rc = inflate(&zs, Z_NO_FLUSH);
    if (rc != Z_OK && rc != Z_STREAM_END && rc != Z_BUF_ERROR) {
      inflateEnd(&zs);
      if (error) *error = "zlib inflate failed (corrupt gzip stream)";
      return false;
    }
    out.append(buffer, sizeof(buffer) - zs.avail_out);
    if (rc == Z_BUF_ERROR && zs.avail_in == 0 && zs.avail_out == sizeof(buffer)) {
      inflateEnd(&zs);
      if (error) *error = "truncated gzip stream";
      return false;
    }
  } while (rc != Z_STREAM_END);
  inflateEnd(&zs);
  return true;
}

bool saveCheckpointFile(const std::string& path, const Json& snapshot, std::string* error) {
  const std::string raw = snapshot.dump();
  std::string gz;
  if (!gzipCompress(raw, gz, error)) return false;
  if (!writeWholeFile(path, gz, error)) return false;
  return true;
}

bool loadCheckpointFile(const std::string& path, Json& snapshot, std::string* error) {
  std::string gz;
  if (!readWholeFile(path, gz, error)) return false;
  std::string raw;
  if (!gzipDecompress(gz, raw, error)) return false;
  auto parsed = Json::tryParse(raw);
  if (!parsed.ok) {
    if (error) *error = "checkpoint JSON parse error: " + parsed.error;
    return false;
  }
  snapshot = std::move(parsed.value);
  return true;
}

std::string checkpointFilename(SimTime t) {
  char buf[64];
  std::snprintf(buf, sizeof(buf), "ckpt-%012lld.json.gz", static_cast<long long>(t < 0 ? 0 : t));
  return std::string(buf);
}

// ---------------------------------------------------------------------------
// RunSink

RunSink::~RunSink() { close(); }

bool RunSink::openStreams(bool truncate, std::string* error) {
  close();
  std::error_code ec;
  fs::create_directories(fs::path(dir_) / "checkpoints", ec);
  const auto mode = std::ios::binary | std::ios::out | (truncate ? std::ios::trunc : std::ios::app);
  history_.open(pathIn(dir_, "history.ndjson"), mode);
  metrics_.open(pathIn(dir_, "metrics.ndjson"), mode);
  logs_.open(pathIn(dir_, "logs.ndjson"), mode);
  if (!history_ || !metrics_ || !logs_) {
    if (error) *error = "cannot open output streams in '" + dir_ + "'";
    return false;
  }
  return true;
}

bool RunSink::begin(const std::string& runDir, const Json& manifestIn, std::string* error) {
  dir_ = runDir;
  std::error_code ec;
  fs::create_directories(dir_, ec);
  if (!openStreams(true, error)) return false;
  Json manifest = manifestIn;
  if (!manifest.contains("format")) manifest["format"] = std::string(kFormat);
  if (!writeRunManifest(dir_, manifest, error)) return false;
  checkpointsWritten_ = 0;
  lastCheckpointPath_.clear();
  lastError_.clear();
  return true;
}

void RunSink::close() {
  if (history_.is_open()) history_.close();
  if (metrics_.is_open()) metrics_.close();
  if (logs_.is_open()) logs_.close();
}

bool RunSink::appendLine(std::ofstream& out, const Json& value) {
  if (!out.is_open()) return false;
  out << value.dump() << "\n";
  if (!out) {
    lastError_ = "failed writing run stream in '" + dir_ + "'";
    return false;
  }
  return true;
}

bool RunSink::seedFromCheckpointOutputs(const Json& outputs, std::string* error) {
  if (dir_.empty()) {
    if (error) *error = "run sink is not open";
    return false;
  }
  // Truncate streams, then write checkpoint output records.
  if (!openStreams(true, error)) return false;
  auto writeAll = [&](const Json& collection, std::ofstream& out) {
    if (!collection.isArray()) return true;
    for (const auto& rec : collection.asArray()) {
      if (!appendLine(out, rec)) return false;
    }
    return true;
  };
  // metrics are stored as the MetricsRecorder document ({interval_minutes,
  // samples}) in checkpoints; streams store bare sample records.
  Json metricRecords = Json::array();
  if (outputs.contains("metrics")) {
    const Json& m = outputs.at("metrics");
    if (m.isArray()) metricRecords = m;
    else if (m.isObject() && m.contains("samples") && m.at("samples").isArray()) metricRecords = m.at("samples");
  }
  const Json empty = Json::array();
  const Json& hist = outputs.contains("history") ? outputs.at("history") : empty;
  const Json& logs = outputs.contains("logs") ? outputs.at("logs") : empty;
  if (!writeAll(hist, history_) || !writeAll(metricRecords, metrics_) || !writeAll(logs, logs_)) {
    if (error) *error = lastError_;
    return false;
  }
  history_.flush();
  metrics_.flush();
  logs_.flush();
  close();
  if (!openStreams(false, error)) return false;
  return true;
}

bool RunSink::seedFromSimulation(const core::Simulation& sim, std::string* error) {
  Json outputs = Json::object();
  outputs["metrics"] = sim.metrics.toJson();
  outputs["history"] = sim.historyJson();
  outputs["logs"] = sim.logsJson();
  return seedFromCheckpointOutputs(outputs, error);
}

bool RunSink::updateManifest(const Json& manifest, std::string* error) {
  if (dir_.empty()) {
    if (error) *error = "run sink is not open";
    return false;
  }
  return writeRunManifest(dir_, manifest, error);
}

void RunSink::onDomainEvent(const Json& record) {
  if (!appendLine(history_, record)) history_.clear();
}

void RunSink::onMetric(const Json& sample) {
  if (!appendLine(metrics_, sample)) metrics_.clear();
}

void RunSink::onLog(const Json& record) {
  if (!appendLine(logs_, record)) logs_.clear();
}

void RunSink::onCheckpoint(const Json& snapshot) {
  if (dir_.empty()) return;
  std::error_code ec;
  fs::create_directories(fs::path(dir_) / "checkpoints", ec);
  SimTime t = 0;
  if (snapshot.contains("sim_time") && snapshot.at("sim_time").isNumber()) t = snapshot.at("sim_time").asInt();
  const std::string path = (fs::path(dir_) / "checkpoints" / checkpointFilename(t)).string();
  std::string err;
  if (!saveCheckpointFile(path, snapshot, &err)) {
    lastError_ = err;
    return;
  }
  lastCheckpointPath_ = path;
  ++checkpointsWritten_;
}

// ---------------------------------------------------------------------------
// Manifest & stream readers

bool writeRunManifest(const std::string& dir, const Json& manifest, std::string* error) {
  std::error_code ec;
  fs::create_directories(dir, ec);
  const std::string target = pathIn(dir, "manifest.json");
  const std::string tmp = target + ".tmp";
  Json copy = manifest;
  if (!copy.contains("format")) copy["format"] = std::string(kFormat);
  if (!writeWholeFile(tmp, copy.dump(2) + "\n", error)) return false;
  fs::rename(tmp, target, ec);
  if (ec) {
    // Windows/cross-device fallback: overwrite directly.
    if (!writeWholeFile(target, copy.dump(2) + "\n", error)) return false;
  }
  return true;
}

bool readRunManifest(const std::string& dir, Json& out, std::string* error) {
  const std::string path = pathIn(dir, "manifest.json");
  std::string text;
  if (!readWholeFile(path, text, error)) return false;
  auto parsed = Json::tryParse(text);
  if (!parsed.ok) {
    if (error) *error = "manifest JSON parse error in '" + path + "': " + parsed.error;
    return false;
  }
  if (!parsed.value.isObject()) {
    if (error) *error = "manifest '" + path + "' is not a JSON object";
    return false;
  }
  const std::string fmt = parsed.value.getString("format");
  if (fmt != kFormat) {
    if (error) *error = "unsupported run manifest format '" + fmt + "' (expected " + kFormat + ")";
    return false;
  }
  out = std::move(parsed.value);
  return true;
}

bool readNdjsonFile(const std::string& path, std::vector<Json>& out, std::string* error, std::size_t* badLine) {
  out.clear();
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    if (error) *error = "cannot open '" + path + "'";
    return false;
  }
  std::string line;
  std::size_t lineNo = 0;
  while (std::getline(in, line)) {
    ++lineNo;
    if (line.empty() || (line.size() == 1 && line[0] == '\r')) continue;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty()) continue;
    auto parsed = Json::tryParse(line);
    if (!parsed.ok) {
      if (badLine) *badLine = lineNo;
      if (error) *error = "JSON parse error in '" + path + "' line " + std::to_string(lineNo) + ": " + parsed.error;
      return false;
    }
    out.push_back(std::move(parsed.value));
  }
  return true;
}

bool readRunMetrics(const std::string& dir, std::vector<Json>& out, std::string* error) {
  return readNdjsonFile(pathIn(dir, "metrics.ndjson"), out, error);
}
bool readRunHistory(const std::string& dir, std::vector<Json>& out, std::string* error) {
  return readNdjsonFile(pathIn(dir, "history.ndjson"), out, error);
}
bool readRunLogs(const std::string& dir, std::vector<Json>& out, std::string* error) {
  return readNdjsonFile(pathIn(dir, "logs.ndjson"), out, error);
}

std::vector<std::pair<SimTime, std::string>> listCheckpoints(const std::string& dir) {
  std::vector<std::pair<SimTime, std::string>> result;
  const fs::path cpDir = fs::path(dir) / "checkpoints";
  std::error_code ec;
  if (!fs::is_directory(cpDir, ec)) return result;
  for (const auto& entry : fs::directory_iterator(cpDir, ec)) {
    if (!entry.is_regular_file()) continue;
    const std::string name = entry.path().filename().string();
    if (name.rfind("ckpt-", 0) != 0) continue;
    // Name: ckpt-<time>.json.gz
    const std::string rest = name.substr(5);
    const auto dot = rest.find('.');
    if (dot == std::string::npos) continue;
    long long t = 0;
    try {
      t = std::stoll(rest.substr(0, dot));
    } catch (...) {
      continue;
    }
    result.emplace_back(static_cast<SimTime>(t), entry.path().string());
  }
  std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
    if (a.first != b.first) return a.first < b.first;
    return a.second < b.second;
  });
  return result;
}

bool loadLatestCheckpoint(const std::string& dir, Json& snapshot, std::string* loadedPath, std::string* error) {
  auto list = listCheckpoints(dir);
  if (list.empty()) {
    if (error) *error = "no checkpoints found in '" + dir + "'";
    return false;
  }
  auto& last = list.back();
  if (!loadCheckpointFile(last.second, snapshot, error)) return false;
  if (loadedPath) *loadedPath = last.second;
  return true;
}

bool loadCheckpointAtOrBefore(const std::string& dir, SimTime t, Json& snapshot, std::string* loadedPath,
                              std::string* error) {
  auto list = listCheckpoints(dir);
  for (auto it = list.rbegin(); it != list.rend(); ++it) {
    if (it->first <= t) {
      if (!loadCheckpointFile(it->second, snapshot, error)) return false;
      if (loadedPath) *loadedPath = it->second;
      return true;
    }
  }
  if (error) *error = "no checkpoint at or before time " + std::to_string(t) + " in '" + dir + "'";
  return false;
}

// ---------------------------------------------------------------------------
// Comparison / divergence

std::string Divergence::describe() const {
  if (!found) return stream.empty() ? "no divergence" : "no divergence in " + stream;
  std::ostringstream ss;
  ss << "first divergence in " << stream;
  if (index > 0) ss << " at record " << index;
  if (time >= 0) ss << " (sim_time " << time << ")";
  if (!path.empty()) ss << " at " << path;
  if (!left.isNull() || !right.isNull()) {
    ss << ": " << jsonValuePreview(left) << " != " << jsonValuePreview(right);
  }
  return ss.str();
}

Json Divergence::toJson() const {
  if (!found) {
    return Json{{"found", false}};
  }
  return Json{{"found", true},
              {"stream", stream},
              {"path", path},
              {"index", static_cast<std::int64_t>(index)},
              {"sim_time", time},
              {"left", left},
              {"right", right},
              {"description", describe()}};
}

namespace {

void findFirstLeafDifference(const Json& a, const Json& b, const std::string& path, std::string& outPath, Json& outLeft,
                             Json& outRight) {
  if (a == b) return;
  if (a.isObject() && b.isObject()) {
    // Union of keys in sorted order, missing keys treated as null with a marker.
    std::vector<std::string> keys;
    for (const auto& [k, _] : a.asObject()) keys.push_back(k);
    for (const auto& [k, _] : b.asObject())
      if (!a.contains(k)) keys.push_back(k);
    std::sort(keys.begin(), keys.end());
    keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
    for (const auto& k : keys) {
      if (!a.contains(k) || !b.contains(k)) {
        outPath = path + "/" + k;
        outLeft = a.contains(k) ? a.at(k) : Json{{"__missing__", true}};
        outRight = b.contains(k) ? b.at(k) : Json{{"__missing__", true}};
        return;
      }
      const Json& av = a.at(k);
      const Json& bv = b.at(k);
      if (av != bv) {
        findFirstLeafDifference(av, bv, path + "/" + k, outPath, outLeft, outRight);
        return;
      }
    }
    return;
  }
  if (a.isArray() && b.isArray()) {
    std::size_t n = std::max(a.size(), b.size());
    for (std::size_t i = 0; i < n; ++i) {
      const std::string p = path + "/" + std::to_string(i);
      if (i >= a.size()) {
        outPath = p;
        outLeft = Json{{"__missing__", true}};
        outRight = b[i];
        return;
      }
      if (i >= b.size()) {
        outPath = p;
        outLeft = a[i];
        outRight = Json{{"__missing__", true}};
        return;
      }
      if (a[i] != b[i]) {
        findFirstLeafDifference(a[i], b[i], p, outPath, outLeft, outRight);
        return;
      }
    }
    return;
  }
  outPath = path.empty() ? "/" : path;
  outLeft = a;
  outRight = b;
}

} // namespace

Divergence compareRecords(const std::vector<Json>& a, const std::vector<Json>& b, const std::string& stream,
                          bool compareStateHashOnly) {
  Divergence d;
  d.stream = stream;
  const std::size_t n = std::min(a.size(), b.size());
  for (std::size_t i = 0; i < n; ++i) {
    const Json& ra = a[i];
    const Json& rb = b[i];
    if (ra == rb) continue;
    Json left = ra;
    Json right = rb;
    std::string path;
    if (compareStateHashOnly) {
      // Only compare sim_time and state_hash when checking equivalence of
      // re-simulated outputs against recorded profiles.
      for (const char* key : {"sim_time", "state_hash"}) {
        Json lv = ra.contains(key) ? ra.at(key) : Json(nullptr);
        Json rv = rb.contains(key) ? rb.at(key) : Json(nullptr);
        if (lv != rv) {
          path = std::string("/") + key;
          left = lv;
          right = rv;
          break;
        }
      }
      if (path.empty()) continue;
    } else {
      findFirstLeafDifference(ra, rb, "", path, left, right);
    }
    d.found = true;
    d.index = i;
    d.path = path;
    if (ra.isObject() && ra.contains("sim_time") && ra.at("sim_time").isNumber()) d.time = ra.at("sim_time").asInt();
    else if (ra.isObject() && ra.contains("time") && ra.at("time").isNumber()) d.time = ra.at("time").asInt();
    d.left = left;
    d.right = right;
    return d;
  }
  if (a.size() != b.size()) {
    const std::size_t i = n;
    d.found = true;
    d.index = i;
    d.path = "/__length__";
    d.left = a.size() > i ? a[i] : Json(nullptr);
    d.right = b.size() > i ? b[i] : Json(nullptr);
    const Json& ref = a.size() > i ? a[i] : b[i];
    if (ref.isObject() && ref.contains("sim_time") && ref.at("sim_time").isNumber())
      d.time = ref.at("sim_time").asInt();
    else if (ref.isObject() && ref.contains("time") && ref.at("time").isNumber())
      d.time = ref.at("time").asInt();
  }
  return d;
}

Json RunComparison::toJson() const {
  return Json{{"identical", identical},
              {"first_divergence", first.toJson()},
              {"metrics_compared", static_cast<std::int64_t>(metricsCompared)},
              {"history_compared", static_cast<std::int64_t>(historyCompared)},
              {"left_metrics", static_cast<std::int64_t>(leftMetrics)},
              {"right_metrics", static_cast<std::int64_t>(rightMetrics)},
              {"left_history", static_cast<std::int64_t>(leftHistory)},
              {"right_history", static_cast<std::int64_t>(rightHistory)},
              {"left_state_hash", leftStateHash},
              {"right_state_hash", rightStateHash}};
}

RunComparison compareRuns(const std::string& dirA, const std::string& dirB, bool includeHistory) {
  RunComparison cmp;
  cmp.first.stream = "metrics"; // metrics are always compared first
  std::vector<Json> metricsA, metricsB, historyA, historyB;
  std::string err;
  if (!readRunMetrics(dirA, metricsA, &err) || !readRunMetrics(dirB, metricsB, &err)) {
    cmp.first.found = true;
    cmp.first.stream = "metrics";
    cmp.first.path = "/(read)";
    cmp.first.left = Json(dirA);
    cmp.first.right = Json(dirB);
    return cmp;
  }
  if (includeHistory) {
    if (!readRunHistory(dirA, historyA, &err) || !readRunHistory(dirB, historyB, &err)) {
      cmp.first.found = true;
      cmp.first.stream = "history";
      cmp.first.path = "/(read)";
      cmp.first.left = Json(dirA);
      cmp.first.right = Json(dirB);
      return cmp;
    }
  }
  cmp.leftMetrics = metricsA.size();
  cmp.rightMetrics = metricsB.size();
  cmp.leftHistory = historyA.size();
  cmp.rightHistory = historyB.size();
  cmp.metricsCompared = std::min(metricsA.size(), metricsB.size());
  cmp.historyCompared = std::min(historyA.size(), historyB.size());
  if (!metricsA.empty() && metricsA.back().isObject()) cmp.leftStateHash = metricsA.back().getString("state_hash");
  if (!metricsB.empty() && metricsB.back().isObject()) cmp.rightStateHash = metricsB.back().getString("state_hash");

  Json mA = Json::object(), mB = Json::object();
  if (!readRunManifest(dirA, mA, &err)) mA = Json::object();
  if (!readRunManifest(dirB, mB, &err)) mB = Json::object();

  Divergence d = compareRecords(metricsA, metricsB, "metrics");
  if (d.found) {
    cmp.first = d;
    return cmp;
  }
  if (includeHistory) {
    d = compareRecords(historyA, historyB, "history");
    if (d.found) {
      cmp.first = d;
      return cmp;
    }
  }
  // Compare final manifest result blocks (if present) and final state hashes.
  const Json* ra = mA.contains("result") ? &mA.at("result") : nullptr;
  const Json* rb = mB.contains("result") ? &mB.at("result") : nullptr;
  if (ra && rb && *ra != *rb) {
    // Only treat a differing final_state_hash as divergence; other result
    // fields may legitimately differ between separate run directories.
    const std::string ha = ra->getString("final_state_hash");
    const std::string hb = rb->getString("final_state_hash");
    if (ha != hb) {
      cmp.first.found = true;
      cmp.first.stream = "manifest.result";
      cmp.first.path = "/final_state_hash";
      cmp.first.left = ha;
      cmp.first.right = hb;
      if (mB.contains("config")) {
        const Json& cfg = mB.at("config");
        if (cfg.contains("end_minute")) cmp.first.time = cfg.at("end_minute").asInt();
      }
      return cmp;
    }
  }
  cmp.identical = true;
  return cmp;
}

std::string sha256FileContent(const std::string& path) {
  std::string content;
  if (!readWholeFile(path, content, nullptr)) return "";
  return core::sha256(content);
}

bool directoryExists(const std::string& path) {
  std::error_code ec;
  return fs::is_directory(path, ec);
}

bool removeRunOutputs(const std::string& dir, std::string* error) {
  std::error_code ec;
  for (const char* name : {"history.ndjson", "metrics.ndjson", "logs.ndjson", "manifest.json"}) {
    fs::remove(fs::path(dir) / name, ec);
    if (ec) {
      if (error) *error = "failed to remove '" + pathIn(dir, name) + "': " + ec.message();
      return false;
    }
  }
  fs::remove_all(fs::path(dir) / "checkpoints", ec);
  return true;
}

} // namespace civitas::persistence
