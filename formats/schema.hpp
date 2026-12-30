// Shared diagnostics for declarative project and scenario loaders.
#pragma once

#include "../engine/core/json.hpp"

#include <sstream>
#include <string>
#include <vector>

namespace civitas::formats {

using core::Json;

struct Diagnostic {
  std::string severity = "error"; // "error" | "warning" | "info"
  std::string path;                // JSON pointer-ish path, e.g. /parcels/3/zone
  std::string message;
  int line = 0;
  int column = 0;

  bool isError() const { return severity == "error"; }
  std::string str() const {
    std::ostringstream ss;
    if (line > 0) ss << "line " << line << ":" << column << ": ";
    ss << severity << ": " << (path.empty() ? "/" : path) << ": " << message;
    return ss.str();
  }
  Json toJson() const {
    Json o = Json::object();
    o["severity"] = severity;
    o["path"] = path;
    o["message"] = message;
    if (line > 0) {
      o["line"] = line;
      o["column"] = column;
    }
    return o;
  }
};

struct Diagnostics {
  std::vector<Diagnostic> items;

  void add(const std::string& severity, const std::string& path, const std::string& message) {
    items.push_back(Diagnostic{severity, path, message, 0, 0});
  }
  void error(const std::string& path, const std::string& message) { add("error", path, message); }
  void warning(const std::string& path, const std::string& message) { add("warning", path, message); }
  void info(const std::string& path, const std::string& message) { add("info", path, message); }
  bool hasErrors() const {
    for (const auto& d : items)
      if (d.isError()) return true;
    return false;
  }
  bool hasWarnings() const {
    for (const auto& d : items)
      if (d.severity == "warning") return true;
    return false;
  }
  std::size_t errorCount() const {
    std::size_t n = 0;
    for (const auto& d : items)
      if (d.isError()) ++n;
    return n;
  }
  Json toJson() const {
    Json arr = Json::array();
    for (const auto& d : items) arr.push_back(d.toJson());
    return arr;
  }
  std::string format() const {
    std::ostringstream ss;
    for (const auto& d : items) ss << d.str() << "\n";
    return ss.str();
  }
  void append(const Diagnostics& other) { items.insert(items.end(), other.items.begin(), other.items.end()); }
};

} // namespace civitas::formats
