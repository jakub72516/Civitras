#include "domain_events.hpp"

#include <algorithm>

namespace civitas::events {

const std::vector<std::string>& builtinEventTypes() {
  static const std::vector<std::string> types = {
      "policy.change",          "infrastructure.closure", "infrastructure.reopen",
      "infrastructure.incident", "transit.disruption",     "environment.weather_alert",
      "environment.flood",      "environment.heatwave",    "economy.shock",
      "landuse.rezone",         "service.failure",         "service.restore"};
  return types;
}

bool isBuiltinEventType(const std::string& type) {
  const auto& t = builtinEventTypes();
  return std::find(t.begin(), t.end(), type) != t.end();
}

bool isPluginEventType(const std::string& type) { return type.rfind("plugin.", 0) == 0; }

bool isAcceptedEventType(const std::string& type) { return isBuiltinEventType(type) || isPluginEventType(type); }

std::string eventTypeDescription(const std::string& type) {
  if (type == "policy.change") return "data: {name:string, value:number}";
  if (type == "infrastructure.closure") return "data: {edge_id:string, duration_minutes?:int, permanent?:bool, reason?:string}";
  if (type == "infrastructure.reopen") return "data: {edge_id:string}";
  if (type == "infrastructure.incident") return "data: {edge_id:string, factor:number, duration_minutes:int, reason?:string}";
  if (type == "transit.disruption") return "data: {line_id:string, duration_minutes:int, reason?:string}";
  if (type == "environment.weather_alert") return "data: {message:string, level:int, duration_minutes:int}";
  if (type == "environment.flood") return "data: {duration_minutes:int, severity?:number}";
  if (type == "environment.heatwave") return "data: {duration_minutes:int, extra_c?:number}";
  if (type == "economy.shock") return "data: {demand_multiplier:number, duration_minutes:int, reason?:string}";
  if (type == "landuse.rezone") return "data: {parcel:string, zone:string}";
  if (type == "service.failure") return "data: {facility_id:string, duration_minutes:int}";
  if (type == "service.restore") return "data: {facility_id:string}";
  if (isPluginEventType(type)) return "plugin-defined event; requires a loaded plugin handler";
  return "unknown event type";
}

} // namespace civitas::events
