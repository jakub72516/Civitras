// Civitas viewer server.
//
// A dependency-free local HTTP server that exposes the shared simulation host
// (run / resume / branch / replay / compare / inspect) as a small JSON API and
// serves the vanilla JS/canvas single-page application in ./web.
//
// The viewer is a host-side tool: it never participates in simulation
// semantics. Every run is produced by the same deterministic engine and
// formats the CLI uses, so a run created in the viewer can be inspected,
// replayed and resumed from the CLI and vice versa.
#include "../common/sim_host.hpp"

#include "../../compute/compute_backend.hpp"
#include "../../compute/cpu/cpu_backend.hpp"
#include "../../engine/core/version.hpp"
#include "../../engine/persistence/persistence.hpp"
#include "../../formats/io.hpp"
#include "../../formats/result-schema/result_schema.hpp"

#include <algorithm>
#include <atomic>
#include <arpa/inet.h>
#include <cctype>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <netinet/in.h>
#include <poll.h>
#include <sstream>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;
using civitas::core::Json;
using civitas::core::SimTime;
using civitas::formats::Diagnostics;
namespace host = civitas::host;
namespace world = civitas::world;

namespace {

struct ServerConfig {
  std::string bindAddr = "127.0.0.1";
  int port = 8080;
  std::string workspace = "civitas-viewer-runs";
  std::string webDir;
  std::vector<std::string> pluginDirs;
  bool quiet = false;
};

std::atomic<bool> gStop{false};
void onSignal(int) { gStop.store(true); }

std::string lower(std::string s) {
  for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

std::string trim(const std::string& s) {
  std::size_t a = 0, b = s.size();
  while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
  while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
  return s.substr(a, b - a);
}

int hexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

std::string urlDecode(const std::string& s, bool plusAsSpace) {
  std::string out;
  out.reserve(s.size());
  for (std::size_t i = 0; i < s.size(); ++i) {
    char c = s[i];
    if (c == '%' && i + 2 < s.size()) {
      const int h = hexVal(s[i + 1]), l = hexVal(s[i + 2]);
      if (h >= 0 && l >= 0) {
        out += static_cast<char>((h << 4) | l);
        i += 2;
        continue;
      }
    }
    if (c == '+' && plusAsSpace) {
      out += ' ';
      continue;
    }
    out += c;
  }
  return out;
}

std::int64_t numberAsInt(const Json& v, std::int64_t fallback = 0) {
  if (v.isInt()) return v.asInt();
  if (v.isDouble()) return static_cast<std::int64_t>(v.asDouble());
  return fallback;
}

std::int64_t objectInt(const Json& obj, const std::string& key, std::int64_t fallback = 0) {
  if (!obj.isObject() || !obj.contains(key)) return fallback;
  return numberAsInt(obj.at(key), fallback);
}

std::string slugify(const std::string& input) {
  std::string out;
  bool lastDash = false;
  for (unsigned char c : input) {
    if (std::isalnum(c)) {
      out += static_cast<char>(std::tolower(c));
      lastDash = false;
    } else if (!lastDash && !out.empty()) {
      out += '-';
      lastDash = true;
    }
  }
  while (!out.empty() && out.back() == '-') out.pop_back();
  if (out.empty()) out = "run";
  if (out.size() > 48) out.resize(48);
  return out;
}

bool validRunId(const std::string& id) {
  if (id.empty() || id.size() > 100) return false;
  if (id == "." || id == "..") return false;
  for (unsigned char c : id) {
    if (!(std::isalnum(c) || c == '-' || c == '_' || c == '.')) return false;
  }
  return id.front() != '.';
}

// ---------------------------------------------------------------------------
// HTTP plumbing

struct HttpRequest {
  std::string method;
  std::string rawTarget;
  std::string path;
  std::string query;
  std::map<std::string, std::string> headers;
  std::string body;
  std::map<std::string, std::string> queryParams;

  std::string param(const std::string& key, const std::string& fallback = "") const {
    auto it = queryParams.find(key);
    return it == queryParams.end() ? fallback : it->second;
  }
};

const char* statusText(int code) {
  switch (code) {
    case 200: return "OK";
    case 201: return "Created";
    case 400: return "Bad Request";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 413: return "Payload Too Large";
    case 422: return "Unprocessable Entity";
    case 500: return "Internal Server Error";
    default: return "OK";
  }
}

bool writeAll(int fd, const char* data, std::size_t len) {
  while (len > 0) {
    const ssize_t n = ::send(fd, data, len, MSG_NOSIGNAL);
    if (n < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    data += n;
    len -= static_cast<std::size_t>(n);
  }
  return true;
}

void sendRaw(int fd, int code, const std::string& contentType, const std::string& body,
             const std::string& extraHeaders = "") {
  std::ostringstream ss;
  ss << "HTTP/1.1 " << code << " " << statusText(code) << "\r\n"
     << "Content-Type: " << contentType << "\r\n"
     << "Content-Length: " << body.size() << "\r\n"
     << "Cache-Control: no-store\r\n"
     << "X-Content-Type-Options: nosniff\r\n"
     << "Connection: close\r\n"
     << extraHeaders << "\r\n";
  const std::string head = ss.str();
  if (writeAll(fd, head.data(), head.size())) writeAll(fd, body.data(), body.size() != 0 ? body.size() : 0);
}

void sendJson(int fd, int code, const Json& doc) {
  sendRaw(fd, code, "application/json; charset=utf-8", doc.dump(2) + "\n");
}

void sendError(int fd, int code, const std::string& message, const Json& details = Json(nullptr)) {
  Json o = Json::object();
  o["ok"] = false;
  o["error"] = message;
  if (!details.isNull()) o["details"] = details;
  sendJson(fd, code, o);
}

bool readRequest(int fd, HttpRequest& req, int& errCode) {
  std::string buf;
  buf.reserve(4096);
  char tmp[4096];
  std::size_t headerEnd = std::string::npos;
  while (headerEnd == std::string::npos) {
    const ssize_t n = ::recv(fd, tmp, sizeof(tmp), 0);
    if (n <= 0) {
      if (n < 0 && errno == EINTR) continue;
      return false;
    }
    buf.append(tmp, static_cast<std::size_t>(n));
    headerEnd = buf.find("\r\n\r\n");
    if (buf.size() > 128 * 1024 && headerEnd == std::string::npos) {
      errCode = 413;
      return false;
    }
  }
  const std::string head = buf.substr(0, headerEnd);
  std::string rest = buf.substr(headerEnd + 4);
  std::istringstream hs(head);
  std::string line;
  if (!std::getline(hs, line)) return false;
  if (!line.empty() && line.back() == '\r') line.pop_back();
  {
    std::istringstream ls(line);
    std::string version;
    if (!(ls >> req.method >> req.rawTarget >> version)) return false;
  }
  while (std::getline(hs, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty()) continue;
    const auto colon = line.find(':');
    if (colon == std::string::npos) continue;
    req.headers[lower(trim(line.substr(0, colon)))] = trim(line.substr(colon + 1));
  }
  std::size_t contentLength = 0;
  if (auto it = req.headers.find("content-length"); it != req.headers.end()) {
    try {
      contentLength = static_cast<std::size_t>(std::stoull(it->second));
    } catch (...) {
      errCode = 400;
      return false;
    }
  }
  constexpr std::size_t kMaxBody = 64u * 1024u * 1024u;
  if (contentLength > kMaxBody) {
    errCode = 413;
    return false;
  }
  while (rest.size() < contentLength) {
    const ssize_t n = ::recv(fd, tmp, sizeof(tmp), 0);
    if (n <= 0) {
      if (n < 0 && errno == EINTR) continue;
      break;
    }
    rest.append(tmp, static_cast<std::size_t>(n));
  }
  req.body = rest.substr(0, std::min(rest.size(), contentLength));
  const auto qpos = req.rawTarget.find('?');
  if (qpos == std::string::npos) {
    req.path = urlDecode(req.rawTarget, false);
  } else {
    req.path = urlDecode(req.rawTarget.substr(0, qpos), false);
    req.query = req.rawTarget.substr(qpos + 1);
    std::stringstream ss(req.query);
    std::string item;
    while (std::getline(ss, item, '&')) {
      if (item.empty()) continue;
      const auto eq = item.find('=');
      const std::string k = urlDecode(eq == std::string::npos ? item : item.substr(0, eq), true);
      const std::string v = eq == std::string::npos ? "" : urlDecode(item.substr(eq + 1), true);
      req.queryParams[k] = v;
    }
  }
  return true;
}

std::string mimeTypeFor(const fs::path& p) {
  const std::string ext = lower(p.extension().string());
  if (ext == ".html" || ext == ".htm") return "text/html; charset=utf-8";
  if (ext == ".js" || ext == ".mjs") return "text/javascript; charset=utf-8";
  if (ext == ".css") return "text/css; charset=utf-8";
  if (ext == ".json") return "application/json; charset=utf-8";
  if (ext == ".svg") return "image/svg+xml";
  if (ext == ".png") return "image/png";
  if (ext == ".ico") return "image/x-icon";
  if (ext == ".txt") return "text/plain; charset=utf-8";
  if (ext == ".md") return "text/markdown; charset=utf-8";
  return "application/octet-stream";
}

bool serveStatic(int fd, const ServerConfig& cfg, const std::string& path) {
  std::string rel = path == "/" ? "/index.html" : path;
  if (rel.find("..") != std::string::npos || rel.find('\\') != std::string::npos) {
    sendError(fd, 400, "invalid static path");
    return true;
  }
  fs::path root = fs::weakly_canonical(cfg.webDir);
  fs::path target = fs::weakly_canonical(root / rel.substr(1));
  std::error_code ec;
  const std::string rootStr = root.string();
  const std::string targetStr = target.string();
  if (targetStr.rfind(rootStr, 0) != 0 || !fs::is_regular_file(target, ec)) {
    sendError(fd, 404, "not found");
    return true;
  }
  std::ifstream in(target, std::ios::binary);
  if (!in) {
    sendError(fd, 404, "not found");
    return true;
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  sendRaw(fd, 200, mimeTypeFor(target), ss.str());
  return true;
}

// ---------------------------------------------------------------------------
// Viewer service

struct Viewer {
  ServerConfig cfg;
  std::mutex runMutex;

  fs::path workspace() const { return fs::absolute(cfg.workspace); }
  fs::path runDir(const std::string& id) const { return workspace() / id; }

  Json runSummary(const std::string& id, bool includeManifest = false) const {
    Json out = Json::object();
    out["id"] = id;
    Json manifest;
    std::string err;
    if (!civitas::persistence::readRunManifest(runDir(id).string(), manifest, &err)) {
      out["valid"] = false;
      out["error"] = err;
      return out;
    }
    out["valid"] = true;
    out["run_id"] = manifest.getString("run_id", id);
    out["name"] = manifest.contains("project") && manifest.at("project").isObject()
                      ? manifest.at("project").getString("name", id)
                      : id;
    out["scenario"] = manifest.contains("scenario") && manifest.at("scenario").isObject()
                          ? manifest.at("scenario").getString("name", "")
                          : "";
    out["seed"] = manifest.getInt("seed", 0);
    out["status"] = manifest.getString("status", "unknown");
    out["end_minute"] = manifest.contains("config") ? manifest.at("config").getInt("end_minute", 0) : 0;
    out["backend"] = manifest.contains("compute") ? manifest.at("compute").getString("active_backend", "") : "";
    out["requested_backend"] =
        manifest.contains("config") ? manifest.at("config").getString("backend_requested", "") : "";
    out["final_sim_time"] = manifest.contains("result") ? manifest.at("result").getInt("final_sim_time", 0) : 0;
    out["final_state_hash"] =
        manifest.contains("result") ? manifest.at("result").getString("final_state_hash", "") : "";
    out["resumed"] = manifest.getBool("resumed", false);
    out["is_branch"] = manifest.contains("branch") && manifest.at("branch").isObject();
    out["branch_from_time"] = manifest.contains("lineage") ? objectInt(manifest.at("lineage"), "branch_from_time", 0) : 0;
    out["has_result"] = manifest.contains("result");
    std::error_code ec;
    const auto mtime = fs::last_write_time(runDir(id), ec);
    out["mtime"] = ec ? 0.0 : static_cast<double>(mtime.time_since_epoch().count());
    if (includeManifest) out["manifest"] = manifest;
    return out;
  }

  Json listRuns() const {
    Json runs = Json::array();
    std::error_code ec;
    if (!fs::is_directory(workspace(), ec)) {
      return Json{{"runs", runs}, {"workspace", workspace().string()}};
    }
    std::vector<Json> items;
    for (const auto& entry : fs::directory_iterator(workspace(), ec)) {
      if (!entry.is_directory()) continue;
      const std::string id = entry.path().filename().string();
      if (!validRunId(id)) continue;
      if (!fs::exists(entry.path() / "manifest.json")) continue;
      items.push_back(runSummary(id));
    }
    std::sort(items.begin(), items.end(), [](const Json& a, const Json& b) {
      return a.getDouble("mtime", 0.0) > b.getDouble("mtime", 0.0);
    });
    for (auto& it : items) runs.push_back(std::move(it));
    return Json{{"runs", std::move(runs)}, {"workspace", workspace().string()}};
  }

  std::string uniqueRunId(const std::string& wanted) const {
    std::string base = slugify(wanted);
    std::error_code ec;
    if (!fs::exists(runDir(base), ec)) return base;
    for (int i = 2; i < 10000; ++i) {
      const std::string cand = base + "-" + std::to_string(i);
      if (!fs::exists(runDir(cand), ec)) return cand;
    }
    return base + "-" + std::to_string(static_cast<long long>(::getpid()));
  }

  struct SceneData {
    Json json = Json(nullptr);
    std::string error;
  };

  Json buildScene(const host::ProjectBundle& bundle, const Json& manifest) const {
    const world::World& w = bundle.city.world;
    Json scene = Json::object();
    scene["world"] = Json{{"name", w.name},
                          {"width_m", w.width_m},
                          {"height_m", w.height_m},
                          {"start_minute_of_day", w.start_minute_of_day},
                          {"start_datetime", w.start_datetime},
                          {"base_temperature_c", w.base_temperature_c},
                          {"base_rainfall_mm_per_day", w.base_rainfall_mm_per_day}};
    Json terrain = Json::object();
    terrain["cols"] = w.terrain.cols;
    terrain["rows"] = w.terrain.rows;
    terrain["cell_size_m"] = w.terrain.cell_size_m;
    terrain["water_level_m"] = w.terrain.water_level_m;
    Json elev = Json::array(), water = Json::array(), cover = Json::array();
    for (float v : w.terrain.elevation_m) elev.push_back(v);
    for (std::size_t i = 0; i < w.terrain.cellCount() && i < w.terrain.water.size(); ++i)
      water.push_back(static_cast<std::int64_t>(w.terrain.water[i]));
    for (const auto& c : w.terrain.land_cover) cover.push_back(c);
    terrain["elevation_m"] = std::move(elev);
    terrain["water"] = std::move(water);
    terrain["land_cover"] = std::move(cover);
    scene["terrain"] = std::move(terrain);

    Json parcels = Json::array();
    for (const auto& p : w.parcels) {
      parcels.push_back(Json{{"id", static_cast<std::int64_t>(p.id)},
                             {"key", p.key},
                             {"name", p.name},
                             {"neighborhood", p.neighborhood},
                             {"x", p.x},
                             {"y", p.y},
                             {"width_m", p.width_m},
                             {"height_m", p.height_m},
                             {"zone", p.zone},
                             {"building_type", p.building_type},
                             {"density", p.density},
                             {"green_ratio", p.green_ratio},
                             {"units", p.units},
                             {"jobs", p.jobsTotal()},
                             {"floors", p.floors},
                             {"developed", p.developed}});
    }
    scene["parcels"] = std::move(parcels);

    Json nodes = Json::array();
    for (const auto& n : w.nodes)
      nodes.push_back(Json{{"id", n.id}, {"key", n.key}, {"x", n.x}, {"y", n.y}, {"signalized", n.signalized}});
    scene["nodes"] = std::move(nodes);
    Json edges = Json::array();
    for (const auto& e : w.edges)
      edges.push_back(Json{{"id", e.id},
                           {"key", e.key},
                           {"from", e.from},
                           {"to", e.to},
                           {"kind", e.kind},
                           {"length_m", e.length_m},
                           {"speed_kph", e.speed_kph},
                           {"lanes", e.lanes},
                           {"allow_car", e.allow_car},
                           {"allow_walk", e.allow_walk},
                           {"allow_freight", e.allow_freight}});
    scene["edges"] = std::move(edges);

    Json lines = Json::array();
    for (const auto& l : w.transit_lines) {
      Json stops = Json::array();
      for (std::size_t i = 0; i < l.stop_x.size() && i < l.stop_y.size(); ++i)
        stops.push_back(Json{{"x", l.stop_x[i]}, {"y", l.stop_y[i]}, {"node", i < l.stop_nodes.size() ? Json(l.stop_nodes[i]) : Json(nullptr)}});
      lines.push_back(Json{{"id", l.id},
                           {"name", l.name},
                           {"mode", l.mode},
                           {"headway_min", l.headway_min},
                           {"speed_kph", l.speed_kph},
                           {"capacity", l.capacity},
                           {"vehicles", l.vehicles},
                           {"fare", l.fare},
                           {"service_start", l.service_start},
                           {"service_end", l.service_end},
                           {"stops", std::move(stops)}});
    }
    scene["transit_lines"] = std::move(lines);

    Json services = Json::array();
    for (const auto& s : w.service_defs) {
      services.push_back(Json{{"id", s.id},
                              {"type", s.type},
                              {"name", s.name},
                              {"x", s.x},
                              {"y", s.y},
                              {"capacity", s.capacity},
                              {"radius_m", s.radius_m}});
    }
    scene["services"] = std::move(services);

    Json policies = Json::array();
    for (const auto& p : w.policy_defs) {
      policies.push_back(Json{{"name", p.name},
                              {"category", p.category},
                              {"description", p.description},
                              {"unit", p.unit},
                              {"value", p.value},
                              {"min_value", p.min_value},
                              {"max_value", p.max_value},
                              {"integer", p.integer}});
    }
    scene["policies"] = std::move(policies);
    scene["run_id"] = manifest.getString("run_id", "");
    return scene;
  }

  // Restores a simulation from a checkpoint so the viewer can inspect entities,
  // locations and metadata through the same public engine API the CLI uses.
  bool restoreAt(const std::string& id, bool hasAt, SimTime at, host::SimulationHandle& handle, Json& manifest,
                 std::string& error, std::string* loadedCheckpoint = nullptr) const {
    if (!civitas::persistence::readRunManifest(runDir(id).string(), manifest, &error)) return false;
    Diagnostics diags;
    host::ProjectBundle bundle;
    if (!host::loadBundleFromManifest(manifest, bundle, diags)) {
      error = diags.format();
      return false;
    }
    Json snapshot;
    std::string cp;
    bool loaded = false;
    if (hasAt) loaded = civitas::persistence::loadCheckpointAtOrBefore(runDir(id).string(), at, snapshot, &cp, &error);
    else loaded = civitas::persistence::loadLatestCheckpoint(runDir(id).string(), snapshot, &cp, &error);
    if (!loaded) return false;
    if (loadedCheckpoint) *loadedCheckpoint = cp;
    std::vector<std::string> dirs = cfg.pluginDirs;
    if (manifest.contains("config") && manifest.at("config").contains("plugin_dirs") &&
        manifest.at("config").at("plugin_dirs").isArray()) {
      for (const auto& d : manifest.at("config").at("plugin_dirs").asArray()) dirs.push_back(d.asString());
    }
    world::World pluginWorld = bundle.city.world;
    const Json pluginsJson = bundle.effectiveProject.contains("plugins") ? bundle.effectiveProject.at("plugins") : Json::array();
    if (!host::prepareSimulation(handle, pluginWorld, pluginsJson, dirs, "cpu", &error)) return false;
    if (!handle.sim.restore(snapshot, *handle.backend, handle.plugins.get(), &error)) return false;
    return true;
  }

  Json runState(const std::string& id, std::string& error) const {
    Json manifest;
    if (!civitas::persistence::readRunManifest(runDir(id).string(), manifest, &error)) return Json(nullptr);
    std::vector<Json> metrics, history, logs;
    if (!civitas::persistence::readRunMetrics(runDir(id).string(), metrics, &error)) return Json(nullptr);
    civitas::persistence::readRunHistory(runDir(id).string(), history, nullptr);
    civitas::persistence::readRunLogs(runDir(id).string(), logs, nullptr);
    Json cps = Json::array();
    for (const auto& [t, p] : civitas::persistence::listCheckpoints(runDir(id).string())) {
      cps.push_back(Json{{"sim_time", t}, {"file", fs::path(p).filename().string()}});
    }
    Json doc = Json::object();
    doc["id"] = id;
    doc["summary"] = runSummary(id, false);
    doc["manifest"] = manifest;
    Json mArr = Json::array();
    for (const auto& m : metrics) mArr.push_back(m);
    doc["metrics"] = std::move(mArr);
    Json hArr = Json::array();
    for (const auto& h : history) hArr.push_back(h);
    doc["history"] = std::move(hArr);
    Json lArr = Json::array();
    for (const auto& l : logs) lArr.push_back(l);
    doc["logs"] = std::move(lArr);
    doc["checkpoints"] = std::move(cps);
    Diagnostics diags;
    host::ProjectBundle bundle;
    if (host::loadBundleFromManifest(manifest, bundle, diags)) {
      doc["scene"] = buildScene(bundle, manifest);
    } else {
      doc["scene"] = Json(nullptr);
      doc["scene_error"] = diags.format();
    }
    return doc;
  }

  // POST /api/run
  Json createRun(const Json& body, int& httpCode) {
    httpCode = 200;
    if (!body.isObject()) {
      httpCode = 400;
      return Json{{"error", "request body must be a JSON object"}};
    }
    host::ProjectBundle bundle;
    Diagnostics diags;
    bool compiled = false;
    const bool inlineProject = body.contains("project") && body.at("project").isObject();
    const std::string projectPath = body.getString("project_path", "");
    const std::string scenarioPath = body.getString("scenario_path", "");
    if (inlineProject) {
      const Json* scenario = nullptr;
      if (body.contains("scenario") && body.at("scenario").isObject()) scenario = &body.at("scenario");
      compiled = host::compileProjectBundle(body.at("project"), scenario, bundle, diags);
    } else if (!projectPath.empty()) {
      compiled = host::loadProjectBundle(projectPath, scenarioPath, bundle, diags);
      if (compiled && body.contains("scenario") && body.at("scenario").isObject()) {
        // Inline scenario applied on top of a project loaded from disk.
        Json merged;
        Diagnostics sdiags;
        if (!civitas::formats::applyScenarioToProject(bundle.projectRaw, body.at("scenario"), merged, sdiags)) {
          httpCode = 422;
          return Json{{"error", "scenario is invalid"}, {"diagnostics", sdiags.toJson()}};
        }
        host::ProjectBundle rebundled;
        Diagnostics rdiags;
        if (!host::compileProjectBundle(bundle.projectRaw, &body.at("scenario"), rebundled, rdiags)) {
          httpCode = 422;
          return Json{{"error", "scenario is invalid"}, {"diagnostics", rdiags.toJson()}};
        }
        bundle = std::move(rebundled);
        bundle.projectPath = projectPath;
      }
    } else {
      httpCode = 400;
      return Json{{"error", "provide 'project' (inline JSON) or 'project_path'"}};
    }
    if (!compiled || diags.hasErrors()) {
      httpCode = 422;
      return Json{{"error", "project is invalid"}, {"diagnostics", diags.toJson()}};
    }
    host::RunOptions opts;
    if (body.contains("seed") && body.at("seed").isNumber()) {
      opts.hasSeed = true;
      opts.seed = static_cast<std::uint64_t>(numberAsInt(body.at("seed"), 0));
    }
    if (body.contains("end_minute") && body.at("end_minute").isNumber()) {
      opts.hasEndMinute = true;
      opts.endMinute = numberAsInt(body.at("end_minute"), 1440);
      if (opts.endMinute <= 0) {
        httpCode = 422;
        return Json{{"error", "end_minute must be positive"}};
      }
    }
    if (body.contains("backend") && body.at("backend").isString()) {
      opts.hasBackend = true;
      opts.backend = body.at("backend").isString() ? body.at("backend").asString() : "";
    }
    if (body.contains("metric_every_minutes") && body.at("metric_every_minutes").isNumber()) {
      opts.hasMetricEvery = true;
      opts.metricEvery = numberAsInt(body.at("metric_every_minutes"), 30);
    }
    if (body.contains("snapshot_every_minutes") && body.at("snapshot_every_minutes").isNumber()) {
      opts.hasSnapshotEvery = true;
      opts.snapshotEvery = numberAsInt(body.at("snapshot_every_minutes"), 60);
    }
    if (body.getBool("no_checkpoints", false)) opts.disableCheckpoints = true;
    opts.pluginDirs = cfg.pluginDirs;
    if (body.contains("plugin_dirs") && body.at("plugin_dirs").isArray()) {
      for (const auto& d : body.at("plugin_dirs").asArray()) opts.pluginDirs.push_back(d.asString());
    }
    const std::string wanted = body.getString("name", bundle.city.name);
    std::lock_guard<std::mutex> lock(runMutex);
    std::error_code ec;
    fs::create_directories(workspace(), ec);
    const std::string id = uniqueRunId(wanted.empty() ? "run" : wanted);
    opts.outDir = runDir(id).string();
    host::RunOutcome outcome;
    if (!host::runProject(bundle, opts, outcome)) {
      httpCode = outcome.exitCode == 2 ? 409 : 422;
      return Json{{"error", outcome.error}};
    }
    Json out = Json::object();
    out["ok"] = true;
    out["run_id"] = id;
    out["summary"] = runSummary(id);
    out["manifest"] = outcome.manifest;
    out["latest_metrics"] = outcome.latestMetrics;
    return out;
  }

  Json resumeRunApi(const std::string& id, const Json& body, int& httpCode) {
    httpCode = 200;
    Json manifest;
    std::string err;
    if (!civitas::persistence::readRunManifest(runDir(id).string(), manifest, &err)) {
      httpCode = 404;
      return Json{{"error", err}};
    }
    host::RunOptions opts;
    const SimTime currentEnd = manifest.contains("config") ? manifest.at("config").getInt("end_minute", 0) : 0;
    if (body.isObject() && body.contains("end_minute") && body.at("end_minute").isNumber()) {
      opts.hasEndMinute = true;
      opts.endMinute = numberAsInt(body.at("end_minute"), 0);
    } else if (body.isObject() && body.contains("extend_minutes") && body.at("extend_minutes").isNumber()) {
      const SimTime ext = numberAsInt(body.at("extend_minutes"), 0);
      if (ext <= 0) {
        httpCode = 400;
        return Json{{"error", "extend_minutes must be positive"}};
      }
      opts.hasEndMinute = true;
      opts.endMinute = currentEnd + ext;
    }
    if (body.isObject() && body.contains("backend") && body.at("backend").isString()) {
      opts.hasBackend = true;
      opts.backend = body.at("backend").isString() ? body.at("backend").asString() : "";
    }
    opts.pluginDirs = cfg.pluginDirs;
    std::lock_guard<std::mutex> lock(runMutex);
    host::RunOutcome outcome;
    if (!host::resumeRun(runDir(id).string(), "", opts, outcome)) {
      httpCode = outcome.exitCode == 2 ? 409 : 422;
      return Json{{"error", outcome.error}};
    }
    return Json{{"ok", true}, {"run_id", id}, {"summary", runSummary(id)}, {"manifest", outcome.manifest}};
  }

  Json branchRunApi(const std::string& id, const Json& body, int& httpCode) {
    httpCode = 200;
    if (!body.isObject()) {
      httpCode = 400;
      return Json{{"error", "request body must be a JSON object"}};
    }
    Json manifest;
    std::string err;
    if (!civitas::persistence::readRunManifest(runDir(id).string(), manifest, &err)) {
      httpCode = 404;
      return Json{{"error", err}};
    }
    host::BranchOptions bo;
    if (body.contains("at_minute") && body.at("at_minute").isNumber()) {
      bo.hasAtMinute = true;
      bo.atMinute = numberAsInt(body.at("at_minute"), 0);
    }
    if (body.contains("end_minute") && body.at("end_minute").isNumber()) {
      bo.hasEndMinute = true;
      bo.endMinute = numberAsInt(body.at("end_minute"), 0);
    }
    if (body.contains("extend_minutes") && body.at("extend_minutes").isNumber()) {
      bo.hasExtendMinutes = true;
      bo.extendMinutes = numberAsInt(body.at("extend_minutes"), 0);
    }
    if (body.contains("policies") && body.at("policies").isObject()) bo.policyChanges = body.at("policies");
    if (body.contains("events") && body.at("events").isArray()) bo.scheduledEvents = body.at("events");
    bo.pluginDirs = cfg.pluginDirs;
    std::lock_guard<std::mutex> lock(runMutex);
    std::error_code ec;
    fs::create_directories(workspace(), ec);
    const std::string base = body.getString("name", id + "-branch");
    const std::string newId = uniqueRunId(base);
    bo.outDir = runDir(newId).string();
    host::RunOutcome outcome;
    if (!host::branchRun(runDir(id).string(), bo, outcome)) {
      httpCode = outcome.exitCode == 2 ? 409 : 422;
      std::error_code rec;
      fs::remove_all(bo.outDir, rec);
      return Json{{"error", outcome.error}};
    }
    return Json{{"ok", true}, {"run_id", newId}, {"summary", runSummary(newId)}, {"manifest", outcome.manifest}};
  }

  Json replayApi(const std::string& id, const Json& body, int& httpCode) const {
    httpCode = 200;
    Json report;
    std::string err;
    bool ok = false;
    if (body.isObject() && body.getBool("from_checkpoint", false)) {
      ok = host::replayFromCheckpoint(runDir(id).string(), body.getString("checkpoint", ""), report, err);
    } else {
      ok = host::replayRun(runDir(id).string(), report, err);
    }
    if (!ok) {
      httpCode = 422;
      return Json{{"ok", false}, {"error", err}, {"report", report}};
    }
    return Json{{"ok", true}, {"report", report}};
  }

  Json compareApi(const std::string& id, const Json& body, int& httpCode) const {
    httpCode = 200;
    const std::string other = body.isObject() ? body.getString("other", "") : "";
    if (!validRunId(other)) {
      httpCode = 400;
      return Json{{"error", "valid 'other' run id is required"}};
    }
    if (!fs::exists(runDir(id) / "manifest.json") || !fs::exists(runDir(other) / "manifest.json")) {
      httpCode = 404;
      return Json{{"error", "run not found"}};
    }
    const bool includeHistory = !(body.isObject() && body.contains("include_history") && body.at("include_history").isBool() &&
                                  !body.at("include_history").asBool());
    auto cmp = civitas::persistence::compareRuns(runDir(id).string(), runDir(other).string(), includeHistory);
    return Json{{"ok", true}, {"comparison", cmp.toJson()}};
  }

  Json validateApi(const Json& body, int& httpCode) const {
    httpCode = 200;
    if (!body.isObject()) {
      httpCode = 400;
      return Json{{"error", "request body must be a JSON object"}};
    }
    host::ProjectBundle bundle;
    Diagnostics diags;
    bool ok = false;
    if (body.contains("project") && body.at("project").isObject()) {
      const Json* scenario = body.contains("scenario") && body.at("scenario").isObject() ? &body.at("scenario") : nullptr;
      ok = host::compileProjectBundle(body.at("project"), scenario, bundle, diags);
    } else if (!body.getString("project_path", "").empty()) {
      ok = host::loadProjectBundle(body.getString("project_path"), body.getString("scenario_path", ""), bundle, diags);
    } else {
      httpCode = 400;
      return Json{{"error", "provide 'project' or 'project_path'"}};
    }
    Json out = Json::object();
    out["valid"] = ok && !diags.hasErrors();
    out["diagnostics"] = diags.toJson();
    if (ok) {
      out["city"] = Json{{"name", bundle.city.name},
                         {"parcels", static_cast<std::int64_t>(bundle.city.world.parcels.size())},
                         {"nodes", static_cast<std::int64_t>(bundle.city.world.nodes.size())},
                         {"edges", static_cast<std::int64_t>(bundle.city.world.edges.size())},
                         {"services", static_cast<std::int64_t>(bundle.city.world.service_defs.size())},
                         {"scheduled_events", static_cast<std::int64_t>(bundle.city.scheduled.size())},
                         {"seed", bundle.city.seed},
                         {"default_end_minute", bundle.city.default_end_minute}};
    }
    return out;
  }

  void handleApi(int fd, const HttpRequest& req) {
    const std::string& p = req.path;
    // GET /api/health
    if (p == "/api/health" && req.method == "GET") {
      Json o = Json::object();
      o["ok"] = true;
      o["service"] = "civitas-viewer";
      o["engine"] = Json{{"name", std::string(civitas::core::kEngineName)},
                          {"version", std::string(civitas::core::kEngineVersion)},
                          {"state_format_version", civitas::core::kStateFormatVersion}};
      o["compute_backends_available"] = civitas::compute::availableBackends();
      o["compute_backends_supported"] = Json::array({"cpu", "cuda", "hybrid"});
      o["workspace"] = workspace().string();
      o["web_dir"] = cfg.webDir;
      sendJson(fd, 200, o);
      return;
    }
    if (p == "/api/runs" && req.method == "GET") {
      sendJson(fd, 200, listRuns());
      return;
    }
    if (p == "/api/templates/cities" && req.method == "GET") {
      Json names = Json::array();
      for (const auto& n : civitas::formats::cityTemplateNames()) names.push_back(n);
      sendJson(fd, 200, Json{{"templates", std::move(names)}});
      return;
    }
    if (p.rfind("/api/templates/city/", 0) == 0 && req.method == "GET") {
      const std::string name = p.substr(std::string("/api/templates/city/").size());
      Diagnostics diags;
      Json t = civitas::formats::cityTemplateJson(name, diags);
      if (diags.hasErrors() || t.isNull()) {
        sendError(fd, 404, "unknown city template '" + name + "'", diags.toJson());
        return;
      }
      sendJson(fd, 200, Json{{"name", name}, {"project", t}});
      return;
    }
    if (p == "/api/templates/scenarios" && req.method == "GET") {
      Json names = Json::array();
      for (const auto& n : civitas::formats::scenarioTemplateNames()) names.push_back(n);
      sendJson(fd, 200, Json{{"templates", std::move(names)}});
      return;
    }
    if (p.rfind("/api/templates/scenario/", 0) == 0 && req.method == "GET") {
      const std::string name = p.substr(std::string("/api/templates/scenario/").size());
      Diagnostics diags;
      Json t = civitas::formats::scenarioTemplateJson(name, diags);
      if (diags.hasErrors() || t.isNull()) {
        sendError(fd, 404, "unknown scenario template '" + name + "'", diags.toJson());
        return;
      }
      sendJson(fd, 200, Json{{"name", name}, {"scenario", t}});
      return;
    }
    if (p == "/api/validate" && req.method == "POST") {
      auto parsed = Json::tryParse(req.body);
      if (!parsed.ok) {
        sendError(fd, 400, "invalid JSON body: " + parsed.error);
        return;
      }
      int code = 200;
      Json r = validateApi(parsed.value, code);
      sendJson(fd, code, r);
      return;
    }
    if (p == "/api/run" && req.method == "POST") {
      auto parsed = Json::tryParse(req.body);
      if (!parsed.ok) {
        sendError(fd, 400, "invalid JSON body: " + parsed.error);
        return;
      }
      int code = 200;
      Json r = createRun(parsed.value, code);
      sendJson(fd, code, r);
      return;
    }
    // /api/run/{id}[/action]
    if (p.rfind("/api/run/", 0) == 0) {
      const std::string rest = p.substr(std::string("/api/run/").size());
      const auto slash = rest.find('/');
      const std::string id = slash == std::string::npos ? rest : rest.substr(0, slash);
      const std::string action = slash == std::string::npos ? "" : rest.substr(slash + 1);
      if (!validRunId(id) || !fs::exists(runDir(id) / "manifest.json")) {
        sendError(fd, 404, "run not found: " + id);
        return;
      }
      const std::string dir = runDir(id).string();
      if (action.empty() && req.method == "GET") {
        std::string err;
        Json state = runState(id, err);
        if (state.isNull()) sendError(fd, 500, err);
        else sendJson(fd, 200, state);
        return;
      }
      if (action == "scene" && req.method == "GET") {
        Json manifest;
        std::string err;
        civitas::persistence::readRunManifest(dir, manifest, &err);
        Diagnostics diags;
        host::ProjectBundle bundle;
        if (!host::loadBundleFromManifest(manifest, bundle, diags)) {
          sendError(fd, 422, "cannot reconstruct project from manifest", diags.toJson());
          return;
        }
        sendJson(fd, 200, buildScene(bundle, manifest));
        return;
      }
      if (action == "entities" && req.method == "GET") {
        const bool hasAt = !req.param("at").empty();
        SimTime at = 0;
        if (hasAt) {
          try { at = std::stoll(req.param("at")); } catch (...) { sendError(fd, 400, "invalid 'at'"); return; }
        }
        host::SimulationHandle handle;
        Json manifest;
        std::string err, cp;
        if (!restoreAt(id, hasAt, at, handle, manifest, err, &cp)) {
          sendError(fd, 422, "cannot restore checkpoint: " + err);
          return;
        }
        Json entities = Json::array();
        for (const auto& [eid, e] : handle.sim.world.entities) {
          entities.push_back(Json{{"id", static_cast<std::uint64_t>(eid)},
                                  {"kind", world::entityKindName(e.kind)},
                                  {"name", e.name},
                                  {"x", e.x},
                                  {"y", e.y},
                                  {"parcel", e.parcel == world::kNoParcel ? Json(nullptr) : Json(static_cast<std::int64_t>(e.parcel))},
                                  {"active", e.active}});
        }
        Json edges = Json::array();
        for (const auto& e : handle.sim.world.edges)
          edges.push_back(Json{{"id", e.id}, {"flow_vph", e.flow_vph}, {"closed", e.closed}});
        sendJson(fd, 200, Json{{"sim_time", handle.sim.now()},
                               {"checkpoint", fs::path(cp).filename().string()},
                               {"entities", std::move(entities)},
                               {"edge_dynamics", std::move(edges)},
                               {"state_hash", handle.sim.stateHash()}});
        return;
      }
      if (action == "inspect/entity" && req.method == "GET") {
        const std::string idStr = req.param("id");
        if (idStr.empty()) {
          sendError(fd, 400, "query parameter 'id' is required");
          return;
        }
        std::int64_t entityId = 0;
        try { entityId = std::stoll(idStr); } catch (...) { sendError(fd, 400, "invalid entity id"); return; }
        const bool hasAt = !req.param("at").empty();
        SimTime at = 0;
        if (hasAt) {
          try { at = std::stoll(req.param("at")); } catch (...) { sendError(fd, 400, "invalid 'at'"); return; }
        }
        host::SimulationHandle handle;
        Json manifest;
        std::string err, cp;
        if (!restoreAt(id, hasAt, at, handle, manifest, err, &cp)) {
          sendError(fd, 422, "cannot restore checkpoint: " + err);
          return;
        }
        Json doc = Json::object();
        doc["checkpoint"] = fs::path(cp).filename().string();
        doc["sim_time"] = handle.sim.now();
        doc["entity"] = handle.sim.inspectEntity(static_cast<world::EntityId>(entityId));
        doc["metadata"] = handle.sim.runMetadata();
        sendJson(fd, 200, doc);
        return;
      }
      if (action == "inspect/location" && req.method == "GET") {
        double x = 0.0, y = 0.0;
        try {
          x = std::stod(req.param("x"));
          y = std::stod(req.param("y"));
        } catch (...) {
          sendError(fd, 400, "query parameters 'x' and 'y' are required numbers");
          return;
        }
        const bool hasAt = !req.param("at").empty();
        SimTime at = 0;
        if (hasAt) {
          try { at = std::stoll(req.param("at")); } catch (...) { sendError(fd, 400, "invalid 'at'"); return; }
        }
        host::SimulationHandle handle;
        Json manifest;
        std::string err, cp;
        if (!restoreAt(id, hasAt, at, handle, manifest, err, &cp)) {
          sendError(fd, 422, "cannot restore checkpoint: " + err);
          return;
        }
        // Prefer the checkpoint at or before the requested inspection time. If
        // the caller asked for a time between checkpoints we load the nearest
        // earlier checkpoint and annotate the response with both times.
        Json doc = Json::object();
        doc["checkpoint"] = fs::path(cp).filename().string();
        doc["sim_time"] = handle.sim.now();
        doc["requested_time"] = hasAt ? Json(at) : Json(nullptr);
        doc["location"] = handle.sim.inspectLocation(x, y);
        sendJson(fd, 200, doc);
        return;
      }
      if (action == "resume" && req.method == "POST") {
        Json body = Json::object();
        if (!trim(req.body).empty()) {
          auto parsed = Json::tryParse(req.body);
          if (!parsed.ok) { sendError(fd, 400, "invalid JSON body: " + parsed.error); return; }
          body = parsed.value;
        }
        int code = 200;
        Json r = resumeRunApi(id, body, code);
        sendJson(fd, code, r);
        return;
      }
      if (action == "branch" && req.method == "POST") {
        auto parsed = Json::tryParse(req.body);
        if (!parsed.ok) { sendError(fd, 400, "invalid JSON body: " + parsed.error); return; }
        int code = 200;
        Json r = branchRunApi(id, parsed.value, code);
        sendJson(fd, code, r);
        return;
      }
      if (action == "replay" && req.method == "POST") {
        Json body = Json::object();
        if (!trim(req.body).empty()) {
          auto parsed = Json::tryParse(req.body);
          if (!parsed.ok) { sendError(fd, 400, "invalid JSON body: " + parsed.error); return; }
          body = parsed.value;
        }
        int code = 200;
        Json r = replayApi(id, body, code);
        sendJson(fd, code, r);
        return;
      }
      if (action == "compare" && req.method == "POST") {
        auto parsed = Json::tryParse(req.body);
        if (!parsed.ok) { sendError(fd, 400, "invalid JSON body: " + parsed.error); return; }
        int code = 200;
        Json r = compareApi(id, parsed.value, code);
        sendJson(fd, code, r);
        return;
      }
      sendError(fd, 404, "unknown run endpoint");
      return;
    }
    sendError(fd, 404, "unknown API endpoint");
  }

  void handleConnection(int fd) {
    timeval tv{10, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    HttpRequest req;
    int errCode = 400;
    if (!readRequest(fd, req, errCode)) {
      if (errCode == 413) sendError(fd, 413, "request too large");
      ::close(fd);
      return;
    }
    if (req.path.rfind("/api/", 0) == 0) {
      try {
        handleApi(fd, req);
      } catch (const std::exception& ex) {
        sendError(fd, 500, std::string("server error: ") + ex.what());
      }
    } else if (req.method == "GET" || req.method == "HEAD") {
      serveStatic(fd, cfg, req.path);
    } else {
      sendError(fd, 405, "method not allowed");
    }
    ::close(fd);
  }

  bool run(std::string* error) {
    std::error_code ec;
    fs::create_directories(workspace(), ec);
    std::error_code wec;
    if (!fs::is_directory(cfg.webDir) || !fs::exists(fs::path(cfg.webDir) / "index.html")) {
      if (error) *error = "viewer web assets not found in '" + cfg.webDir + "' (use --web-dir)";
      return false;
    }
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
      if (error) *error = std::string("socket: ") + std::strerror(errno);
      return false;
    }
    const int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(cfg.port));
    if (::inet_pton(AF_INET, cfg.bindAddr.c_str(), &addr.sin_addr) != 1) {
      ::close(fd);
      if (error) *error = "invalid bind address '" + cfg.bindAddr + "' (IPv4 dotted quad required)";
      return false;
    }
    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
      const std::string msg = std::string("bind ") + cfg.bindAddr + ":" + std::to_string(cfg.port) + ": " + std::strerror(errno);
      ::close(fd);
      if (error) *error = msg;
      return false;
    }
    if (::listen(fd, 64) != 0) {
      if (error) *error = std::string("listen: ") + std::strerror(errno);
      ::close(fd);
      return false;
    }
    socklen_t alen = sizeof(addr);
    ::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &alen);
    const int actualPort = ntohs(addr.sin_port);
    if (!cfg.quiet) {
      std::cout << "civitas-viewer listening on http://" << cfg.bindAddr << ":" << actualPort
                << "  workspace=" << workspace().string() << "  web=" << cfg.webDir << std::endl;
    }
    if (const char* ready = std::getenv("CIVITAS_VIEWER_READY_FILE")) {
      std::ofstream rf(ready);
      rf << actualPort << "\n";
    }
    while (!gStop.load()) {
      pollfd pfd{fd, POLLIN, 0};
      const int pr = ::poll(&pfd, 1, 100);
      if (pr <= 0) continue;
      if (!(pfd.revents & POLLIN)) continue;
      sockaddr_storage peer{};
      socklen_t plen = sizeof(peer);
      const int cfd = ::accept(fd, reinterpret_cast<sockaddr*>(&peer), &plen);
      if (cfd < 0) continue;
      // One short-lived detached thread per request keeps the UI responsive
      // while a long simulation runs; run-mutating endpoints are serialized.
      std::thread([this, cfd]() { handleConnection(cfd); }).detach();
    }
    ::close(fd);
    return true;
  }
};

std::string findWebDir(const std::string& explicitDir) {
  std::vector<fs::path> candidates;
  if (!explicitDir.empty()) candidates.push_back(explicitDir);
  if (const char* env = std::getenv("CIVITAS_VIEWER_WEB")) candidates.push_back(env);
#ifdef CIVITAS_SOURCE_WEB_DIR
  candidates.push_back(CIVITAS_SOURCE_WEB_DIR);
#endif
  std::error_code ec;
  const fs::path exe = fs::read_symlink("/proc/self/exe", ec);
  if (!ec) {
    const fs::path dir = exe.parent_path();
    candidates.push_back(dir / "web");
    candidates.push_back(dir / "share" / "civitas-viewer");
    candidates.push_back(dir / ".." / "share" / "civitas-viewer");
    candidates.push_back(dir / ".." / "apps" / "civitas-viewer" / "web");
    candidates.push_back(dir / ".." / ".." / "apps" / "civitas-viewer" / "web");
  }
  candidates.push_back("apps/civitas-viewer/web");
  for (const auto& c : candidates) {
    if (fs::is_directory(c, ec) && fs::exists(c / "index.html", ec)) return fs::weakly_canonical(c, ec).string();
  }
  return explicitDir.empty() ? candidates.front().string() : explicitDir;
}

std::string helpText() {
  return "civitas-viewer - local web UI and JSON API for Civitas runs\n"
         "\n"
         "Usage: civitas-viewer [options]\n"
         "  --bind ADDR         Bind address (default 127.0.0.1; use 0.0.0.0 to expose on LAN)\n"
         "  --port PORT         TCP port (default 8080; 0 picks a free port)\n"
         "  --workspace DIR     Directory holding run directories (default ./civitas-viewer-runs)\n"
         "  --web-dir DIR       Static web assets directory (default: bundled web/)\n"
         "  --plugin-dir DIR    Additional plugin search directory (repeatable)\n"
         "  --quiet             Suppress the startup banner\n"
         "  --help              Show this help\n";
}

int parseArgs(int argc, char** argv, ServerConfig& cfg) {
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto next = [&](std::string& out) -> bool {
      if (i + 1 >= argc) return false;
      out = argv[++i];
      return true;
    };
    const auto eq = a.find('=');
    std::string inlineVal;
    bool hasInline = false;
    if (a.rfind("--", 0) == 0 && eq != std::string::npos) {
      inlineVal = a.substr(eq + 1);
      a = a.substr(0, eq);
      hasInline = true;
    }
    auto take = [&](std::string& out) -> bool {
      if (hasInline) { out = inlineVal; return true; }
      return next(out);
    };
    if (a == "--help" || a == "-h") {
      std::cout << helpText();
      return 1;
    } else if (a == "--quiet") {
      cfg.quiet = true;
    } else if (a == "--bind") {
      if (!take(cfg.bindAddr)) { std::cerr << "civitas-viewer: --bind expects an address\n"; return -1; }
    } else if (a == "--port") {
      std::string v;
      if (!take(v)) { std::cerr << "civitas-viewer: --port expects a number\n"; return -1; }
      try { cfg.port = std::stoi(v); } catch (...) { std::cerr << "civitas-viewer: invalid port\n"; return -1; }
      if (cfg.port < 0 || cfg.port > 65535) { std::cerr << "civitas-viewer: port out of range\n"; return -1; }
    } else if (a == "--workspace") {
      if (!take(cfg.workspace)) { std::cerr << "civitas-viewer: --workspace expects a directory\n"; return -1; }
    } else if (a == "--web-dir") {
      if (!take(cfg.webDir)) { std::cerr << "civitas-viewer: --web-dir expects a directory\n"; return -1; }
    } else if (a == "--plugin-dir") {
      std::string d;
      if (!take(d)) { std::cerr << "civitas-viewer: --plugin-dir expects a directory\n"; return -1; }
      cfg.pluginDirs.push_back(d);
    } else {
      std::cerr << "civitas-viewer: unknown option '" << a << "' (try --help)\n";
      return -1;
    }
  }
  return 0;
}

} // namespace

int main(int argc, char** argv) {
  ServerConfig cfg;
  const int pr = parseArgs(argc, argv, cfg);
  if (pr == 1) return 0;
  if (pr < 0) return 2;
  cfg.webDir = findWebDir(cfg.webDir);
  std::signal(SIGINT, onSignal);
  std::signal(SIGTERM, onSignal);
  std::signal(SIGPIPE, SIG_IGN);
  Viewer viewer;
  viewer.cfg = cfg;
  std::string err;
  try {
    if (!viewer.run(&err)) {
      std::cerr << "civitas-viewer: " << err << "\n";
      return 2;
    }
  } catch (const std::exception& ex) {
    std::cerr << "civitas-viewer: fatal: " << ex.what() << "\n";
    return 1;
  }
  return 0;
}
