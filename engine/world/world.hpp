// Spatial world model: terrain fields, parcels, buildings, multimodal networks,
// transit lines, service definitions, policy definitions, and entity registry.
#pragma once

#include "../core/event_kernel.hpp"
#include "../core/json.hpp"

#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace civitas::world {

using core::Json;
using core::SimTime;

using EntityId = std::uint64_t;
inline constexpr EntityId kNoEntity = 0;
using ParcelId = std::uint32_t;
inline constexpr ParcelId kNoParcel = std::numeric_limits<ParcelId>::max();

enum class EntityKind { Household, Resident, Business, Institution, Vehicle, TransitVehicle, FreightVehicle, Agency, Facility };
const char* entityKindName(EntityKind kind);
EntityKind parseEntityKind(const std::string& s);

struct EntityInfo {
  EntityId id = 0;
  EntityKind kind = EntityKind::Resident;
  std::string name;
  ParcelId parcel = kNoParcel;
  double x = 0.0;
  double y = 0.0;
  bool active = true;
};

enum class TravelMode { Car, Transit, Walk, Freight };
const char* travelModeName(TravelMode m);
TravelMode parseTravelMode(const std::string& s);

struct Terrain {
  int cols = 0;
  int rows = 0;
  double cell_size_m = 200.0;
  double width_m = 0.0;
  double height_m = 0.0;
  double water_level_m = 0.0;
  std::vector<float> elevation_m;
  std::vector<std::uint8_t> water;
  std::vector<std::string> land_cover;
  // Dynamic environmental fields (per cell, row-major).
  std::vector<float> temperature_c;
  std::vector<float> pollution;
  std::vector<float> noise_db;
  std::vector<float> heat_index;
  std::vector<float> flood_risk;
  std::vector<float> soil_moisture;
  std::vector<float> green_cover;
  std::vector<float> built_density;

  std::size_t cellCount() const { return static_cast<std::size_t>(cols) * static_cast<std::size_t>(rows); }
  int cellIndexAt(double x, double y) const;
  double cellCenterX(int c) const { return (c + 0.5) * cell_size_m; }
  double cellCenterY(int r) const { return (r + 0.5) * cell_size_m; }
};

struct Parcel {
  ParcelId id = 0;
  std::string key;
  std::string name;
  std::string neighborhood;
  double x = 0.0, y = 0.0, width_m = 0.0, height_m = 0.0;
  std::string zone = "residential"; // residential, commercial, industrial, mixed, civic, park
  std::string building_type = "house";
  double density = 1.0;
  double green_ratio = 0.1;
  int units = 0;
  int occupied_units = 0;
  int jobs_retail = 0, jobs_office = 0, jobs_industrial = 0, jobs_civic = 0;
  int floors = 1;
  double land_value = 0.0;
  double rent = 0.0;
  bool developed = true;
  std::string access_node;

  double centerX() const { return x + width_m * 0.5; }
  double centerY() const { return y + height_m * 0.5; }
  int jobsTotal() const { return jobs_retail + jobs_office + jobs_industrial + jobs_civic; }
};

struct Building {
  std::string id;
  ParcelId parcel = 0;
  std::string type;
  int floors = 1;
  double height_m = 6.0;
  double footprint_m2 = 0.0;
  double energy_rating = 0.6;
  int year_built = 2000;
};

struct NetworkNode {
  int id = 0;
  std::string key;
  double x = 0.0, y = 0.0;
  bool signalized = false;
};

struct NetworkEdge {
  int id = 0;
  std::string key;
  int from = 0, to = 0;
  std::string kind = "road"; // road, pedestrian, rail
  double length_m = 0.0;
  double speed_kph = 40.0;
  int lanes = 2;
  double capacity_vph = 1200.0;
  bool allow_car = true;
  bool allow_walk = true;
  bool allow_freight = true;
  // Dynamic congestion / disruption state.
  double flow_vph = 0.0;
  bool closed = false;
  SimTime closed_until = 0;
  double incident_factor = 1.0;
  SimTime incident_until = 0;
};

struct TransitLine {
  std::string id;
  std::string name;
  std::string mode = "bus"; // bus or rail
  std::vector<int> stop_nodes;
  std::vector<double> stop_x, stop_y;
  double headway_min = 10.0;
  double speed_kph = 25.0;
  double capacity = 80.0; // passengers per vehicle
  int vehicles = 2;
  double fare = 2.5;
  SimTime service_start = 300; // minute of day
  SimTime service_end = 1380;
  double subsidy_per_hour = 60.0;
  // Runtime state.
  double ridership_today = 0.0;
  double total_boardings = 0.0;
  int denied_boardings = 0;
  SimTime disrupted_until = 0;
  std::vector<std::string> vehicle_entities; // not serialized; rebuilt by mobility
};

struct ServiceFacilityDef {
  std::string id;
  std::string type; // housing, education, health, emergency, waste, water, energy, communications
  std::string name;
  double x = 0.0, y = 0.0;
  int capacity = 0;
  double radius_m = 1000.0;
  double operating_cost = 0.0;
  std::string parcel_key;
};

struct PolicyDefinition {
  std::string name;
  std::string category;
  std::string description;
  std::string unit;
  double value = 0.0;
  double min_value = 0.0;
  double max_value = 1.0;
  bool integer = false;
};

struct RouteStep {
  std::string edge_id;
  int from = -1, to = -1;
  std::string mode; // car, walk, transit
  std::string line_id;
  double distance_m = 0.0;
  double time_min = 0.0;
  double wait_min = 0.0;
  double signal_min = 0.0;
};

struct Route {
  bool found = false;
  TravelMode mode = TravelMode::Car;
  std::vector<RouteStep> steps;
  double total_time_min = 0.0;
  double distance_m = 0.0;
  double walk_min = 0.0;
  double wait_min = 0.0;
  int transfers = 0;
  std::string failure_reason;

  Json toJson() const;
};

class World {
public:
  // Static configuration.
  std::string name;
  double width_m = 0.0, height_m = 0.0;
  SimTime start_minute_of_day = 0;
  std::string start_datetime;
  double car_ownership_rate = 0.55;
  double vacancy_rate = 0.07;
  double base_temperature_c = 15.0;
  double base_rainfall_mm_per_day = 2.0;
  double base_wind_mps = 3.0;
  double base_cloud_cover = 0.25;
  double seasonal_offset_c = 0.0;
  Terrain terrain;
  std::vector<Parcel> parcels;
  std::vector<Building> buildings;
  std::vector<NetworkNode> nodes;
  std::vector<NetworkEdge> edges;
  std::vector<TransitLine> transit_lines;
  std::vector<ServiceFacilityDef> service_defs;
  std::vector<PolicyDefinition> policy_defs;

  // Dynamic entity registry.
  std::map<EntityId, EntityInfo> entities;

  EntityId addEntity(EntityKind kind, std::string name, ParcelId parcel = kNoParcel, double x = 0.0, double y = 0.0);
  bool removeEntity(EntityId id);
  EntityInfo& entity(EntityId id);
  const EntityInfo& entity(EntityId id) const;
  EntityInfo* findEntity(EntityId id);
  const EntityInfo* findEntity(EntityId id) const;
  void moveEntity(EntityId id, double x, double y, ParcelId parcel = kNoParcel, bool updateParcel = false);
  EntityId nextEntityId() const { return nextEntityId_; }

  // Lookups.
  Parcel* findParcelByKey(const std::string& key);
  const Parcel* findParcelByKey(const std::string& key) const;
  Parcel* parcel(ParcelId id);
  const Parcel* parcel(ParcelId id) const;
  Parcel* nearestParcel(double x, double y, const std::function<bool(const Parcel&)>& pred = {});
  const Parcel* nearestParcel(double x, double y, const std::function<bool(const Parcel&)>& pred = {}) const;
  bool hasZone(ParcelId id) const;
  void setZone(ParcelId id, const std::string& zone);
  int cellMinuteOfDay(SimTime t) const;
  SimTime minuteOfDay(SimTime t) const { return ((t + start_minute_of_day) % 1440 + 1440) % 1440; }

  // Network queries.
  int findNode(const std::string& key) const;
  int findEdge(const std::string& key) const;
  int findTransitLine(const std::string& id) const;
  int nearestNode(double x, double y) const;
  double edgeTraversalMinutes(const NetworkEdge& e, TravelMode mode, SimTime departTime) const;
  bool edgeClosedAt(const NetworkEdge& e, SimTime t) const { return e.closed || (e.closed_until > 0 && e.closed_until > t); }
  double edgeSpeedFactor(const NetworkEdge& e, SimTime t) const { return (e.incident_until > 0 && e.incident_until > t) ? e.incident_factor : 1.0; }
  Route shortestPath(int from, int to, TravelMode mode, SimTime departTime) const;
  bool lineActive(const TransitLine& line, SimTime departTime) const;
  double transitStopCoverage(double x, double y, double radius_m = 700.0) const;

  Json toJson() const;
  void fromJson(const Json& j);

  // Invariant validation: returns list of human-readable violations.
  std::vector<std::string> validate() const;

private:
  EntityId nextEntityId_ = 1;
};

Json routeToJson(const Route& r);
Route routeFromJson(const Json& j);

} // namespace civitas::world
