// Declarative metadata for every simulation subsystem.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace civitas::core {

struct SubsystemInfo {
  std::string name;
  std::string description;
  std::vector<std::string> state_fields;
  std::vector<std::string> inputs;
  std::vector<std::string> outputs;
  std::vector<std::string> dependencies;
  std::int64_t cadence_minutes = 0;
  std::map<std::string, double> resource_limits;
  std::vector<std::string> metrics;
};

} // namespace civitas::core
