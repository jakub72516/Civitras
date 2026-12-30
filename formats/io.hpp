#pragma once
#include "schema.hpp"
#include <string>

namespace civitas::formats {

bool readTextFile(const std::string& path, std::string& out, std::string* error);
bool writeTextFile(const std::string& path, const std::string& content, std::string* error);
bool readJsonFile(const std::string& path, Json& out, Diagnostics& diags, const std::string& pathLabel = "");

} // namespace civitas::formats
