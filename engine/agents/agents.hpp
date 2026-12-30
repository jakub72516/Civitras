// Population and economic agents: households, residents, businesses and institutions.
#pragma once

#include "../core/subsystem.hpp"
#include "../world/world.hpp"

#include <map>
#include <string>
#include <vector>

namespace civitas::core { class Simulation; }

namespace civitas::agents {

using core::Json;
using core::SimTime;
using world::EntityId;
using world::ParcelId;
using world::Route;

struct Household {
  EntityId id = 0;
  ParcelId parcel = world::kNoParcel;
  EntityId vehicle_id = 0;
  std::vector<EntityId> members;
  double income = 0.0;    // monthly gross household income
  double savings = 0.0;
  double rent = 0.0;      // monthly rent
  double satisfaction = 0.75;
  bool car_owned = false;
  int hardship_days = 0;
  int low_satisfaction_days = 0;
};

struct Resident {
  EntityId id = 0;
  EntityId household = 0;
  EntityId workplace = 0;
  ParcelId home_parcel = world::kNoParcel;
  ParcelId work_parcel = world::kNoParcel;
  ParcelId location_parcel = world::kNoParcel;
  ParcelId destination_parcel = world::kNoParcel;
  std::string name;
  std::string occupation = "unemployed";
  int age = 30;
  double wage = 0.0;       // monthly gross wage
  double education = 0.5;  // 0..1
  double health = 0.9;
  double happiness = 0.75;
  bool employed = false;
  bool student = false;
  bool service_worker = false;
  bool in_transit = false;
  int location_node = 0;
  int destination_node = 0;
  int wake_minute = 390;
  int work_start = 480;
  int work_end = 1020;
  SimTime activity_since = -100000;
  SimTime last_trip_minute = -100000;
  SimTime trip_eta_minute = 0;
  int trips_today = 0;
  std::string activity = "home"; // home, work, shop, school, leisure
  std::string trip_purpose;
  std::string trip_mode;
  Route active_route;
  int route_index = 0;
  double route_progress_m = 0.0;
  EntityId vehicle_id = 0; // car vehicle used for current trip
  // Needs (0..1) and simple goals/memory.
  double need_energy = 0.85;
  double need_food = 0.85;
  double need_social = 0.75;
  double need_health = 0.85;
  std::vector<std::string> goals;
  std::string last_activity;
  int memory_version = 0;
  std::int64_t plan_day = -1;
  int plan_bits = 0; // bit0: shop errand done, bit1: leisure done
};

struct Business {
  EntityId id = 0;
  ParcelId parcel = world::kNoParcel;
  std::string name;
  std::string sector; // retail, office, industrial, civic
  bool institution = false;
  int job_slots = 0;
  std::vector<EntityId> employees;
  double capital = 100000.0;
  double wage = 3500.0; // monthly gross wage per employee
  double revenue_ytd = 0.0;
  double profit_ytd = 0.0;
  double inventory = 0.0;
  double demand = 1.0;
  double productivity = 1.0;
  double tax_paid_ytd = 0.0;
  double last_profit = 0.0;
  int bad_days = 0;
  int age_days = 0;
  bool active = true;
  EntityId freight_vehicle = 0;
};

class Population {
public:
  core::SubsystemInfo describe() const;
  void initialize(core::Simulation& sim);
  void dailyTick(core::Simulation& sim);
  // Lifecycle primitives used by tests, plugins and the Simulator.
  bool removeResident(core::Simulation& sim, EntityId id, const std::string& reason);
  bool removeBusiness(core::Simulation& sim, EntityId id, const std::string& reason);

  Household* household(EntityId id);
  const Household* household(EntityId id) const;
  Resident* resident(EntityId id);
  const Resident* resident(EntityId id) const;
  Business* business(EntityId id);
  const Business* business(EntityId id) const;
  Resident* residentAt(int location_node, SimTime now); // unused helper kept for diagnostics

  Json toJson() const;
  void fromJson(const Json& j);
  Json inspect() const;

  std::map<EntityId, Household> households;
  std::map<EntityId, Resident> residents;
  std::map<EntityId, Business> businesses;
  // Counters (never reset during a run).
  std::int64_t births = 0, deaths = 0, relocations = 0, business_formations = 0, business_closures = 0;
  std::int64_t last_daily_tick = -1;

private:
  void spawnChild(core::Simulation& sim, Household& hh);
  bool tryRelocate(core::Simulation& sim, Household& hh);
  bool tryFormBusiness(core::Simulation& sim);
  std::map<ParcelId, std::vector<EntityId>> householdsByParcel_;
};

} // namespace civitas::agents
