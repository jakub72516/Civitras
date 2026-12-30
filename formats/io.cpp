#include "io.hpp"

#include <filesystem>
#include <fstream>
#include <sstream>

namespace civitas::formats {

bool readTextFile(const std::string& path, std::string& out, std::string* error) {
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

bool writeTextFile(const std::string& path, const std::string& content, std::string* error) {
  std::error_code ec;
  const std::filesystem::path p(path);
  if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    if (error) *error = "cannot write '" + path + "'";
    return false;
  }
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
  return static_cast<bool>(out);
}

bool readJsonFile(const std::string& path, Json& out, Diagnostics& diags, const std::string& pathLabel) {
  std::string text;
  std::string err;
  if (!readTextFile(path, text, &err)) {
    diags.error(pathLabel.empty() ? path : pathLabel, err);
    return false;
  }
  auto res = Json::tryParse(text);
  if (!res.ok) {
    Diagnostic d;
    d.severity = "error";
    d.path = pathLabel.empty() ? path : pathLabel;
    d.message = "JSON parse error: " + res.error;
    d.line = res.line;
    d.column = res.column;
    diags.items.push_back(std::move(d));
    return false;
  }
  out = std::move(res.value);
  return true;
}

} // namespace civitas::formats
