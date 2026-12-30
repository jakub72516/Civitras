// Domain event definitions. Core event types are deterministic, declarative
// inputs; plugin event types use the "plugin." prefix and are dispatched only
// to registered plugin handlers through controlled contexts.
#pragma once

#include "../core/json.hpp"
#include "../core/event_kernel.hpp"

#include <string>
#include <vector>

namespace civitas::events {

using core::Json;
using core::SimTime;

struct ScheduledEventDef {
  SimTime at_minute = 0;
  int priority = 5;
  std::string type;
  Json data = Json::object();
  std::string source = "project";
};

const std::vector<std::string>& builtinEventTypes();
bool isBuiltinEventType(const std::string& type);
bool isPluginEventType(const std::string& type);
bool isAcceptedEventType(const std::string& type);
std::string eventTypeDescription(const std::string& type);

} // namespace civitas::events
