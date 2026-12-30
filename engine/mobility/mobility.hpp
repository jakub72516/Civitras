// Multimodal mobility: routes, vehicles, transit lines, congestion, disruptions.
#pragma once

#include "../agents/agents.hpp"
#include "../core/subsystem.hpp"
#include "../world/world.hpp"

#include <map>
#include <string>
#include <vector>

namespace civitas::core { class Simulation; }

namespace civitas::mobility {

using core::Json;
using core::SimTime;
using world::EntityId;
using world::ParcelId;
using world::Route;
using world::TravelMode;

struct VehicleState {
  EntityId id = 0;
  std::string kind = "car"; // car, freight, transit
  EntityId household = 0;
  EntityId business = 0;
  EntityId driver = 0;
  std::string line_id;
  int home_node = -1;
  bool active = false;
  bool returning = false;
  Route route;
  int route_index = 0;
  double progress_m = 0.0;
  int dest_node = -1;
  ParcelId dest_parcel = world::kNoParcel;
  std::string purpose;
  SimTime depart_minute = 0;
  SimTime eta_minute = 0;
  double load = 0.0;
  double x = 0.0, y = 0.0;
  double transit_distance_m = 0.0;
  int transit_direction = 1;
};

struct MobilityStats {
  std::int64_t car_trips = 0, transit_trips = 0, walk_trips = 0, freight_trips = 0;
  std::int64_t completed_trips = 0, reroutes = 0, denied_boardings = 0, cancelled_trips = 0;
  double trip_time_sum = 0.0;
  std::int64_t trip_time_count = 0;
  double commute_time_sum = 0.0;
  std::int64_t commute_count = 0;
  double vehicle_km = 0.0, passenger_km = 0.0, walk_km = 0.0;
  std::int64_t last_freight_dispatch_day = -1;
  std::int64_t last_reset_day = -1;
  std::int64_t last_tick = -1;
};

class Mobility {
public:
  core::SubsystemInfo describe() const;
  void initialize(core::Simulation& sim);
  void tick(core::Simulation& sim);

  VehicleState* vehicle(EntityId id);
  const VehicleState* vehicle(EntityId id) const;
  EntityId addVehicle(core::Simulation& sim, const std::string& kind, EntityId household, EntityId owner_business,
                      int node, const std::string& name);
  bool removeVehicle(core::Simulation& sim, EntityId id);

  // Domain event hooks.
  int applyClosure(core::Simulation& sim, int edgeId, SimTime until, bool permanent);
  int applyReopen(core::Simulation& sim, int edgeId);
  int applyIncident(core::Simulation& sim, int edgeId, double factor, SimTime until);
  int applyTransitDisruption(core::Simulation& sim, const std::string& lineId, SimTime until);

  Json toJson() const;
  void fromJson(const Json& j);
  Json inspect(bool include_vehicles = true) const;

  std::map<EntityId, VehicleState> vehicles;
  MobilityStats stats;
  std::map<std::string, double> line_boardings_tick;

  // Latest tick aggregates for metrics.
  double congestion_ratio = 0.0;
  double transit_coverage = 0.0;
  double avg_trip_time_min = 0.0;
  double avg_commute_time_min = 0.0;
  double active_trips = 0.0;
  double walk_share = 0.0, transit_share = 0.0, car_share = 0.0;
  double accessibility_index = 0.0;

private:
  void rebuildLineEntities();
  void updateTransitVehicles(core::Simulation& sim);
  void resetDaily(core::Simulation& sim, std::int64_t day);
  bool planTrip(core::Simulation& sim, agents::Resident& r, const std::string& purpose, ParcelId destParcel,
                int destNode, SimTime now);
  void advanceVehicle(core::Simulation& sim, VehicleState& v, double dtMin, SimTime now);
  void dispatchFreight(core::Simulation& sim, SimTime now);
};

} // namespace civitas::mobility
