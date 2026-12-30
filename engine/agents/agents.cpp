#include "agents.hpp"
#include "../core/engine.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <set>

namespace civitas::agents {

using core::Simulation;
using world::kNoParcel;

namespace {
const std::vector<std::string> kFirstNames = {
    "Ada", "Amir", "Ana", "Ari", "Ava", "Ben", "Bianca", "Caleb", "Carmen", "Chen", "Clara", "Darius",
    "Dina", "Eli", "Elena", "Emil", "Esme", "Farah", "Felix", "Greta", "Hana", "Hugo", "Iris", "Ivan",
    "Jade", "Jonas", "Kai", "Lena", "Leo", "Lina", "Luca", "Maja", "Mara", "Mateo", "Mila", "Nadia",
    "Nico", "Nora", "Omar", "Pia", "Rafa", "Rosa", "Sami", "Sara", "Theo", "Tomas", "Una", "Vera",
    "Wiktor", "Yara", "Zoe", "Zoya"};
const std::vector<std::string> kLastNames = {
    "Abara", "Bauer", "Costa", "Dahl", "Egan", "Fischer", "Garcia", "Haddad", "Ibrahim", "Jansen",
    "Kowalski", "Larsen", "Mendes", "Novak", "Okafor", "Pereira", "Quinn", "Rossi", "Sato", "Silva",
    "Tanaka", "Ueda", "Varga", "Weber", "Xu", "Yilmaz", "Zielinski"};

double zoneLandFactor(const std::string& zone) {
  if (zone == "commercial") return 1.45;
  if (zone == "mixed") return 1.25;
  if (zone == "industrial") return 0.9;
  if (zone == "civic") return 0.7;
  if (zone == "park") return 0.2;
  return 1.0;
}

std::string sectorOccupation(const std::string& sector) {
  if (sector == "retail") return "retail_worker";
  if (sector == "office") return "office_worker";
  if (sector == "industrial") return "industrial_worker";
  if (sector == "civic") return "public_service_worker";
  return "worker";
}

double sectorBaseWage(const std::string& sector) {
  if (sector == "retail") return 3000.0;
  if (sector == "office") return 4700.0;
  if (sector == "industrial") return 3600.0;
  if (sector == "civic") return 3900.0;
  return 3200.0;
}

void recomputeHouseholdIncome(Simulation& sim, Household& hh) {
  double income = 0.0;
  for (EntityId rid : hh.members) {
    if (const auto* r = sim.population.resident(rid)) income += r->employed ? r->wage : 0.0;
  }
  hh.income = income;
}

void setResidentLocationAtHome(Simulation& sim, Resident& r) {
  const auto* p = sim.world.parcel(r.home_parcel);
  if (!p) return;
  r.location_parcel = r.home_parcel;
  r.location_node = sim.world.nearestNode(p->centerX(), p->centerY());
  r.activity = "home";
  r.activity_since = sim.now_;
}

void syncBusinessEmployment(Simulation& sim, Business& b, EntityId rid, bool employed) {
  if (employed) {
    if (std::find(b.employees.begin(), b.employees.end(), rid) == b.employees.end()) b.employees.push_back(rid);
  } else {
    b.employees.erase(std::remove(b.employees.begin(), b.employees.end(), rid), b.employees.end());
  }
}

Json optParcel(world::ParcelId p) { return p == kNoParcel ? Json(nullptr) : Json(static_cast<std::int64_t>(p)); }
} // namespace

core::SubsystemInfo Population::describe() const {
  core::SubsystemInfo i;
  i.name = "population";
  i.description = "Households, residents, businesses and institutions with schedules, needs, employment and lifecycle.";
  i.state_fields = {"households", "residents", "businesses", "employment links", "needs and goals", "lifecycle counters"};
  i.inputs = {"world parcels and buildings", "wages and savings from economy", "service coverage", "population events"};
  i.outputs = {"commuters and trip demand to mobility", "labor supply and consumption to economy", "service demand to services"};
  i.dependencies = {"world", "economy", "mobility", "services"};
  i.cadence_minutes = 1440;
  i.resource_limits = {{"residents_per_household_max", 6}, {"population_scale_limit_soft", 500000}};
  i.metrics = {"population", "households", "employed", "unemployed", "avg_monthly_income", "avg_happiness",
               "births", "deaths", "relocations", "business_formations", "business_closures"};
  return i;
}

void Population::initialize(Simulation& sim) {
  households.clear();
  residents.clear();
  businesses.clear();
  householdsByParcel_.clear();
  births = deaths = relocations = business_formations = business_closures = 0;
  last_daily_tick = sim.now_ / 1440;

  auto& hrng = sim.rng.stream("population.households");
  auto& brng = sim.rng.stream("economy.businesses");

  // Households and residents.
  for (auto& p : sim.world.parcels) {
    if (p.zone == "park" || !p.developed) {
      p.occupied_units = 0;
      continue;
    }
    if (p.access_node.empty()) p.access_node = "";
    if (p.land_value <= 0.0) {
      p.land_value = (120000.0 + 90000.0 * p.density) * zoneLandFactor(p.zone);
    }
    if (p.rent <= 0.0) {
      p.rent = 420.0 + 520.0 * p.density + p.land_value * 0.0022;
    }
    int occupied = 0;
    if (p.units > 0) {
      const double keep = std::clamp(1.0 - sim.world.vacancy_rate, 0.0, 1.0);
      occupied = std::clamp(static_cast<int>(std::lround(p.units * keep)), 0, p.units);
      // Small households imply at least one occupied unit when vacancy target allows it.
      if (occupied == 0 && keep >= 0.5) occupied = 1;
    }
    p.occupied_units = occupied;
    for (int u = 0; u < occupied; ++u) {
      const double jx = hrng.uniform(-p.width_m * 0.3, p.width_m * 0.3);
      const double jy = hrng.uniform(-p.height_m * 0.3, p.height_m * 0.3);
      EntityId hid = sim.world.addEntity(world::EntityKind::Household, "Household " + std::to_string(households.size() + 1),
                                         p.id, p.centerX() + jx, p.centerY() + jy);
      Household hh;
      hh.id = hid;
      hh.parcel = p.id;
      hh.rent = p.rent;
      const int nMembers = 1 + hrng.index(p.density >= 1.5 ? 4 : 3);
      for (int m = 0; m < nMembers; ++m) {
        Resident r;
        r.id = sim.world.addEntity(world::EntityKind::Resident, "", p.id, p.centerX() + jx, p.centerY() + jy);
        r.name = kFirstNames[hrng.index(kFirstNames.size())] + " " + kLastNames[hrng.index(kLastNames.size())];
        sim.world.entity(r.id).name = r.name;
        r.household = hid;
        r.home_parcel = p.id;
        r.location_parcel = p.id;
        r.age = m == 0 ? static_cast<int>(hrng.rangeInt(23, 64)) : static_cast<int>(hrng.rangeInt(0, 82));
        r.student = r.age >= 18 && r.age <= 24 && hrng.bernoulli(0.5);
        r.education = std::clamp(hrng.normal(r.student ? 0.62 : 0.45, 0.18), 0.05, 0.99);
        r.health = std::clamp(hrng.normal(0.88, 0.06), 0.4, 1.0);
        r.happiness = std::clamp(hrng.normal(0.74, 0.08), 0.3, 1.0);
        r.wake_minute = 360 + static_cast<int>(hrng.rangeInt(0, 80));
        r.work_start = 450 + static_cast<int>(hrng.rangeInt(0, 120));
        r.work_end = 960 + static_cast<int>(hrng.rangeInt(0, 140));
        r.location_node = sim.world.nearestNode(p.centerX(), p.centerY());
        r.activity = "home";
        r.activity_since = sim.now_;
        r.last_activity = "home";
        r.need_energy = hrng.uniform(0.65, 0.95);
        r.need_food = hrng.uniform(0.65, 0.95);
        r.need_social = hrng.uniform(0.55, 0.9);
        r.need_health = hrng.uniform(0.65, 0.95);
        r.goals = r.age >= 18 && r.age <= 67 ? std::vector<std::string>{"employment", "stable_housing"}
                                             : std::vector<std::string>{"wellbeing"};
        hh.members.push_back(r.id);
        residents.emplace(r.id, std::move(r));
      }
      householdsByParcel_[p.id].push_back(hid);
      households.emplace(hid, std::move(hh));
      sim.world.entities.at(hid).parcel = p.id;
    }
  }

  // Businesses and institutions.
  const char* sectorNames[] = {"retail", "office", "industrial", "civic"};
  int businessCounter = 0;
  for (const auto& p : sim.world.parcels) {
    if (p.zone == "park" || !p.developed) continue;
    const int sectorJobs[4] = {p.jobs_retail, p.jobs_office, p.jobs_industrial, p.jobs_civic};
    const std::string sectors[4] = {"retail", "office", "industrial", "civic"};
    for (int s = 0; s < 4; ++s) {
      if (sectorJobs[s] <= 0) continue;
      const int perBusiness = sectors[s] == "civic" ? 25 : 10;
      const int count = std::max(1, (sectorJobs[s] + perBusiness - 1) / perBusiness);
      int remaining = sectorJobs[s];
      for (int c = 0; c < count; ++c) {
        const int slots = remaining / (count - c) + (remaining % (count - c) ? 1 : 0);
        remaining -= slots;
        ++businessCounter;
        const bool institution = sectors[s] == "civic";
        const std::string prefix = institution ? "Civic Institution " : "Enterprise ";
        EntityId bid = sim.world.addEntity(institution ? world::EntityKind::Institution : world::EntityKind::Business,
                                           prefix + std::to_string(businessCounter), p.id, p.centerX(), p.centerY());
        Business b;
        b.id = bid;
        b.parcel = p.id;
        b.name = sim.world.entity(bid).name;
        b.sector = sectors[s];
        b.institution = institution;
        b.job_slots = slots;
        b.capital = 60000.0 + 6000.0 * slots + brng.uniform(0, 20000);
        b.wage = std::round(sectorBaseWage(sectors[s]) * brng.uniform(0.82, 1.25));
        b.productivity = std::round(brng.uniform(0.85, 1.2) * 1000.0) / 1000.0;
        b.inventory = 60.0 + brng.uniform(0, 60);
        b.demand = 1.0;
        businesses.emplace(bid, std::move(b));
      }
    }
  }

  // Employment matching: deterministic shuffle, then fill job slots in stable
  // business order (businesses are in ascending EntityId order in the map).
  std::vector<EntityId> workers;
  for (const auto& [rid, r] : residents) {
    if (r.age >= 18 && r.age <= 67 && !r.student) workers.push_back(rid);
  }
  auto& erg = sim.rng.stream("economy.employment");
  for (std::size_t i = workers.size(); i > 1; --i) std::swap(workers[i - 1], workers[erg.index(i)]);
  std::size_t wi = 0;
  for (auto& [bid, b] : businesses) {
    for (int s = 0; s < b.job_slots && wi < workers.size(); ++s) {
      Resident& r = residents.at(workers[wi++]);
      r.employed = true;
      r.workplace = bid;
      r.work_parcel = b.parcel;
      r.wage = b.wage;
      r.occupation = sectorOccupation(b.sector);
      r.service_worker = b.institution;
      b.employees.push_back(r.id);
    }
  }
  for (auto& [hid, hh] : households) {
    double satisfactionSum = 0.0;
    for (EntityId rid : hh.members) satisfactionSum += residents.at(rid).happiness;
    recomputeHouseholdIncome(sim, hh);
    hh.savings = hh.income * 2.5;
    hh.satisfaction = hh.members.empty() ? 0.5 : satisfactionSum / static_cast<double>(hh.members.size());
  }
  sim.log("info", "population", "Generated population and businesses",
          Json{{"households", static_cast<std::int64_t>(households.size())},
               {"residents", static_cast<std::int64_t>(residents.size())},
               {"businesses", static_cast<std::int64_t>(businesses.size())}});
}

bool Population::removeResident(Simulation& sim, EntityId id, const std::string& reason) {
  auto it = residents.find(id);
  if (it == residents.end()) return false;
  Resident r = it->second;
  if (r.employed) {
    if (auto* b = business(r.workplace)) syncBusinessEmployment(sim, *b, id, false);
  }
  auto hit = households.find(r.household);
  if (hit != households.end()) {
    auto& hh = hit->second;
    hh.members.erase(std::remove(hh.members.begin(), hh.members.end(), id), hh.members.end());
    if (hh.members.empty()) {
      if (auto* p = sim.world.parcel(hh.parcel)) p->occupied_units = std::max(0, p->occupied_units - 1);
      if (hh.vehicle_id != 0) sim.mobility.removeVehicle(sim, hh.vehicle_id);
      auto pit = householdsByParcel_.find(hh.parcel);
      if (pit != householdsByParcel_.end())
        pit->second.erase(std::remove(pit->second.begin(), pit->second.end(), hh.id), pit->second.end());
      sim.world.removeEntity(hh.id);
      households.erase(hit);
    } else {
      recomputeHouseholdIncome(sim, hh);
    }
  }
  sim.world.removeEntity(id);
  residents.erase(it);
  if (reason == "death") ++deaths;
  sim.recordDomainEvent(reason == "death" ? "population.death" : "population.agent_removed",
                        Json{{"resident", static_cast<std::uint64_t>(id)}, {"reason", reason}}, "population");
  return true;
}

bool Population::removeBusiness(Simulation& sim, EntityId id, const std::string& reason) {
  auto it = businesses.find(id);
  if (it == businesses.end()) return false;
  Business b = it->second;
  for (EntityId rid : b.employees) {
    if (auto* r = resident(rid)) {
      r->employed = false;
      r->workplace = 0;
      r->work_parcel = kNoParcel;
      r->wage = 0.0;
      r->occupation = "unemployed";
      r->service_worker = false;
      auto hit = households.find(r->household);
      if (hit != households.end()) recomputeHouseholdIncome(sim, hit->second);
    }
  }
  if (b.freight_vehicle != 0) sim.mobility.removeVehicle(sim, b.freight_vehicle);
  sim.world.removeEntity(id);
  businesses.erase(it);
  ++business_closures;
  sim.recordDomainEvent("population.business_closed",
                        Json{{"business", static_cast<std::uint64_t>(id)}, {"name", b.name}, {"reason", reason}},
                        "population");
  return true;
}

Household* Population::household(EntityId id) {
  auto it = households.find(id);
  return it == households.end() ? nullptr : &it->second;
}
const Household* Population::household(EntityId id) const {
  auto it = households.find(id);
  return it == households.end() ? nullptr : &it->second;
}
Resident* Population::resident(EntityId id) {
  auto it = residents.find(id);
  return it == residents.end() ? nullptr : &it->second;
}
const Resident* Population::resident(EntityId id) const {
  auto it = residents.find(id);
  return it == residents.end() ? nullptr : &it->second;
}
Business* Population::business(EntityId id) {
  auto it = businesses.find(id);
  return it == businesses.end() ? nullptr : &it->second;
}
const Business* Population::business(EntityId id) const {
  auto it = businesses.find(id);
  return it == businesses.end() ? nullptr : &it->second;
}
Resident* Population::residentAt(int, SimTime) { return nullptr; }

void Population::spawnChild(Simulation& sim, Household& hh) {
  auto& rng = sim.rng.stream("population.lifecycle");
  const auto* p = sim.world.parcel(hh.parcel);
  if (!p) return;
  Resident child;
  child.id = sim.world.addEntity(world::EntityKind::Resident, "", hh.parcel, p->centerX(), p->centerY());
  child.name = kFirstNames[rng.index(kFirstNames.size())] + " " + kLastNames[rng.index(kLastNames.size())];
  sim.world.entity(child.id).name = child.name;
  child.household = hh.id;
  child.home_parcel = hh.parcel;
  child.age = 0;
  child.health = 0.95;
  child.happiness = 0.85;
  child.location_node = sim.world.nearestNode(p->centerX(), p->centerY());
  child.activity = "home";
  child.activity_since = sim.now_;
  child.last_activity = "home";
  child.goals = {"wellbeing", "education"};
  hh.members.push_back(child.id);
  ++births;
  sim.recordDomainEvent("population.birth",
                        Json{{"resident", static_cast<std::uint64_t>(child.id)}, {"household", static_cast<std::uint64_t>(hh.id)}},
                        "population");
  residents.emplace(child.id, std::move(child));
}

bool Population::tryRelocate(Simulation& sim, Household& hh) {
  for (EntityId rid : hh.members)
    if (const auto* r = resident(rid); r && r->in_transit) return false;
  ParcelId best = kNoParcel;
  double bestScore = 1e300;
  for (const auto& p : sim.world.parcels) {
    if (p.zone != "residential" && p.zone != "mixed") continue;
    if (p.occupied_units >= p.units) continue;
    if (p.id == hh.parcel) continue;
    const double score = p.rent + 0.05 * std::hypot(p.centerX() - 0.5 * sim.world.width_m, p.centerY() - 0.5 * sim.world.height_m);
    if (score < bestScore) {
      bestScore = score;
      best = p.id;
    }
  }
  if (best == kNoParcel) return false;
  if (auto* oldP = sim.world.parcel(hh.parcel)) {
    oldP->occupied_units = std::max(0, oldP->occupied_units - 1);
    auto& v = householdsByParcel_[hh.parcel];
    v.erase(std::remove(v.begin(), v.end(), hh.id), v.end());
  }
  auto* newP = sim.world.parcel(best);
  newP->occupied_units = std::min(newP->units, newP->occupied_units + 1);
  householdsByParcel_[best].push_back(hh.id);
  const std::string oldKey = sim.world.parcel(hh.parcel) ? sim.world.parcel(hh.parcel)->key : "";
  hh.parcel = best;
  hh.rent = newP->rent;
  hh.low_satisfaction_days = 0;
  hh.hardship_days = 0;
  hh.satisfaction = std::min(1.0, hh.satisfaction + 0.12);
  for (EntityId rid : hh.members) {
    if (auto* r = resident(rid)) {
      r->home_parcel = best;
      setResidentLocationAtHome(sim, *r);
      sim.world.moveEntity(rid, newP->centerX(), newP->centerY(), best, true);
    }
  }
  sim.world.moveEntity(hh.id, newP->centerX(), newP->centerY(), best, true);
  ++relocations;
  sim.recordDomainEvent("population.relocated",
                        Json{{"household", static_cast<std::uint64_t>(hh.id)}, {"from", oldKey}, {"to", newP->key}},
                        "population");
  return true;
}

bool Population::tryFormBusiness(Simulation& sim) {
  auto& rng = sim.rng.stream("population.lifecycle");
  std::vector<EntityId> unemployed;
  for (const auto& [rid, r] : residents)
    if (!r.employed && !r.student && r.age >= 18 && r.age <= 67) unemployed.push_back(rid);
  if (unemployed.empty()) return false;
  ParcelId best = kNoParcel;
  for (const auto& p : sim.world.parcels) {
    if (p.zone != "commercial" && p.zone != "mixed") continue;
    if (p.occupied_units >= p.units && p.jobsTotal() > 0) {
      // Prefer parcels with high land value and existing foot traffic; vacancy
      // of commercial units is represented by low job density.
      if (best == kNoParcel) best = p.id;
      if (const auto* cur = sim.world.parcel(best); cur && p.jobsTotal() < cur->jobsTotal()) best = p.id;
    } else if (best == kNoParcel) {
      best = p.id;
    }
  }
  if (best == kNoParcel) return false;
  auto* p = sim.world.parcel(best);
  const bool office = rng.bernoulli(0.4);
  const std::string sector = office ? "office" : "retail";
  const int slots = 2 + static_cast<int>(rng.rangeInt(0, 3));
  EntityId bid = sim.world.addEntity(world::EntityKind::Business, "New Venture " + std::to_string(sim.world.nextEntityId()),
                                     best, p->centerX(), p->centerY());
  sim.world.entity(bid).name = "New Venture " + std::to_string(bid);
  Business b;
  b.id = bid;
  b.parcel = best;
  b.name = sim.world.entity(bid).name;
  b.sector = sector;
  b.job_slots = slots;
  b.capital = 28000.0 + rng.uniform(0, 12000);
  b.wage = std::round(sectorBaseWage(sector) * rng.uniform(0.8, 1.1));
  b.productivity = 0.95;
  for (int s = 0; s < slots && !unemployed.empty(); ++s) {
    EntityId rid = unemployed.back();
    unemployed.pop_back();
    auto& r = residents.at(rid);
    r.employed = true;
    r.workplace = bid;
    r.work_parcel = best;
    r.wage = b.wage;
    r.occupation = sectorOccupation(sector);
    b.employees.push_back(rid);
    auto hit = households.find(r.household);
    if (hit != households.end()) recomputeHouseholdIncome(sim, hit->second);
  }
  if (office) p->jobs_office += slots; else p->jobs_retail += slots;
  businesses.emplace(bid, std::move(b));
  ++business_formations;
  sim.recordDomainEvent("population.business_formed",
                        Json{{"business", static_cast<std::uint64_t>(bid)}, {"sector", sector}, {"parcel", p->key}},
                        "population");
  return true;
}

void Population::dailyTick(Simulation& sim) {
  const std::int64_t day = sim.now_ / 1440;
  if (day <= last_daily_tick) return;
  last_daily_tick = day;
  auto& rng = sim.rng.stream("population.lifecycle");

  const double healthCoverage = sim.services.by_type.count("health") ? sim.services.by_type.at("health").coverage : 0.5;
  // Needs, health and happiness update.
  for (auto& [rid, r] : residents) {
    const double activityBoost = r.activity == "home" ? 0.10 : (r.activity == "leisure" || r.activity == "shop" ? 0.04 : 0.0);
    const double energyDelta = r.activity == "home" ? 0.10 : -0.03;
    r.need_energy = std::clamp(r.need_energy + energyDelta + rng.normal(0.0, 0.01), 0.0, 1.0);
    r.need_food = std::clamp(r.need_food + (r.activity == "home" ? 0.08 : -0.02) + rng.normal(0.0, 0.01), 0.0, 1.0);
    r.need_social = std::clamp(r.need_social + (r.activity == "leisure" || r.activity == "shop" ? 0.06 : -0.02) + rng.normal(0.0, 0.015), 0.0, 1.0);
    r.need_health = std::clamp(r.need_health + (0.03 * healthCoverage - 0.015) + rng.normal(0.0, 0.008), 0.0, 1.0);
    if (r.age >= 65) r.health = std::clamp(r.health - 0.0008, 0.2, 1.0);
    const auto* hh = household(r.household);
    const double burden = hh && hh->income > 1.0 ? (hh->rent * 12.0) / (hh->income * 12.0 + 1.0) : 0.9;
    double happiness = 0.20 * r.need_food + 0.16 * r.need_social + 0.20 * r.health + 0.12 * r.need_energy +
                       (r.employed ? 0.12 : 0.0) + (r.student ? 0.05 : 0.0) + activityBoost -
                       std::max(0.0, burden - 0.32) * 0.55 + rng.normal(0.0, 0.015);
    if (hh) happiness += std::clamp(hh->savings / std::max(1.0, hh->income * 3.0), 0.0, 1.0) * 0.08;
    r.happiness = std::clamp(happiness, 0.0, 1.0);
    if (!r.employed && !r.student && r.age >= 18 && r.age <= 67) r.happiness = std::max(0.0, r.happiness - 0.06);
  }
  for (auto& [hid, hh] : households) {
    recomputeHouseholdIncome(sim, hh);
    double sum = 0.0;
    for (EntityId rid : hh.members)
      if (const auto* r = resident(rid)) sum += r->happiness;
    hh.satisfaction = hh.members.empty() ? 0.5 : sum / static_cast<double>(hh.members.size());
    if (hh.savings < hh.rent * 0.25) ++hh.hardship_days; else hh.hardship_days = 0;
    if (hh.satisfaction < 0.42) ++hh.low_satisfaction_days; else hh.low_satisfaction_days = 0;
  }

  // Monthly aging / retirement.
  if (day % 30 == 0) {
    for (auto& [rid, r] : residents) {
      ++r.age;
      if (r.age == 68 && r.employed) {
        if (auto* b = business(r.workplace)) syncBusinessEmployment(sim, *b, rid, false);
        r.employed = false;
        r.workplace = 0;
        r.work_parcel = kNoParcel;
        r.wage = 0.0;
        r.occupation = "retired";
        r.service_worker = false;
        if (auto* hh = household(r.household)) recomputeHouseholdIncome(sim, *hh);
      }
      if (r.student && r.age > 25) r.student = false;
    }
  }

  // Births.
  std::vector<EntityId> hhIds;
  hhIds.reserve(households.size());
  for (const auto& [hid, hh] : households) hhIds.push_back(hid);
  for (EntityId hid : hhIds) {
    auto* hh = household(hid);
    if (!hh || hh->members.size() >= 6) continue;
    bool hasParent = false;
    for (EntityId rid : hh->members)
      if (const auto* r = resident(rid); r && r->age >= 24 && r->age <= 42) hasParent = true;
    if (hasParent && rng.bernoulli(0.0009)) spawnChild(sim, *hh);
  }

  // Deaths and morbidity-related removal (never remove a resident mid-trip).
  std::vector<EntityId> residentIds;
  residentIds.reserve(residents.size());
  for (const auto& [rid, r] : residents) residentIds.push_back(rid);
  for (EntityId rid : residentIds) {
    const auto* r = resident(rid);
    if (!r || r->in_transit) continue;
    double p = 0.000002;
    if (r->age >= 75) p += 0.00045 * static_cast<double>(r->age - 74);
    if (r->health < 0.25) p += 0.02;
    if (rng.bernoulli(p)) removeResident(sim, rid, "death");
  }

  // Relocations for persistently dissatisfied or financially stressed households.
  hhIds.clear();
  for (const auto& [hid, hh] : households) hhIds.push_back(hid);
  for (EntityId hid : hhIds) {
    auto* hh = household(hid);
    if (!hh) continue;
    if ((hh->low_satisfaction_days >= 2 || hh->hardship_days >= 3) && rng.bernoulli(0.55)) tryRelocate(sim, *hh);
  }

  // Business distress, closure and formation.
  std::vector<EntityId> businessIds;
  for (const auto& [bid, b] : businesses) businessIds.push_back(bid);
  for (EntityId bid : businessIds) {
    auto* b = business(bid);
    if (!b || !b->active) continue;
    if (b->last_profit < 0.0) ++b->bad_days; else b->bad_days = 0;
    if (!b->institution && b->bad_days >= 5 && b->capital < 15000.0) removeBusiness(sim, bid, "insolvency");
  }
  if (rng.bernoulli(0.18)) tryFormBusiness(sim);

  sim.recordDomainEvent("population.lifecycle",
                        Json{{"day", day}, {"births", births}, {"deaths", deaths}, {"relocations", relocations},
                             {"business_formations", business_formations}, {"business_closures", business_closures}},
                        "population");
}

Json Population::toJson() const {
  Json o = Json::object();
  Json hs = Json::array();
  for (const auto& [id, h] : households) {
    Json j = Json::object();
    j["id"] = static_cast<std::uint64_t>(h.id);
    j["parcel"] = static_cast<std::int64_t>(h.parcel);
    j["vehicle_id"] = static_cast<std::uint64_t>(h.vehicle_id);
    Json mem = Json::array();
    for (auto m : h.members) mem.push_back(static_cast<std::uint64_t>(m));
    j["members"] = std::move(mem);
    j["income"] = h.income; j["savings"] = h.savings; j["rent"] = h.rent;
    j["satisfaction"] = h.satisfaction; j["car_owned"] = h.car_owned;
    j["hardship_days"] = h.hardship_days; j["low_satisfaction_days"] = h.low_satisfaction_days;
    hs.push_back(std::move(j));
  }
  o["households"] = std::move(hs);
  Json rs = Json::array();
  for (const auto& [id, r] : residents) {
    Json j = Json::object();
    j["id"] = static_cast<std::uint64_t>(r.id);
    j["household"] = static_cast<std::uint64_t>(r.household);
    j["workplace"] = static_cast<std::uint64_t>(r.workplace);
    j["home_parcel"] = static_cast<std::int64_t>(r.home_parcel);
    j["work_parcel"] = optParcel(r.work_parcel);
    j["location_parcel"] = optParcel(r.location_parcel);
    j["destination_parcel"] = optParcel(r.destination_parcel);
    j["name"] = r.name; j["occupation"] = r.occupation; j["age"] = r.age;
    j["wage"] = r.wage; j["education"] = r.education; j["health"] = r.health; j["happiness"] = r.happiness;
    j["employed"] = r.employed; j["student"] = r.student; j["service_worker"] = r.service_worker;
    j["in_transit"] = r.in_transit; j["location_node"] = r.location_node; j["destination_node"] = r.destination_node;
    j["wake_minute"] = r.wake_minute; j["work_start"] = r.work_start; j["work_end"] = r.work_end;
    j["activity_since"] = r.activity_since; j["last_trip_minute"] = r.last_trip_minute;
    j["trip_eta_minute"] = r.trip_eta_minute; j["trips_today"] = r.trips_today;
    j["activity"] = r.activity; j["trip_purpose"] = r.trip_purpose; j["trip_mode"] = r.trip_mode;
    j["active_route"] = world::routeToJson(r.active_route);
    j["route_index"] = r.route_index; j["route_progress_m"] = r.route_progress_m;
    j["vehicle_id"] = static_cast<std::uint64_t>(r.vehicle_id);
    j["need_energy"] = r.need_energy; j["need_food"] = r.need_food; j["need_social"] = r.need_social; j["need_health"] = r.need_health;
    Json goals = Json::array();
    for (const auto& g : r.goals) goals.push_back(g);
    j["goals"] = std::move(goals);
    j["last_activity"] = r.last_activity; j["memory_version"] = r.memory_version;
    j["plan_day"] = r.plan_day; j["plan_bits"] = r.plan_bits;
    rs.push_back(std::move(j));
  }
  o["residents"] = std::move(rs);
  Json bs = Json::array();
  for (const auto& [id, b] : businesses) {
    Json j = Json::object();
    j["id"] = static_cast<std::uint64_t>(b.id);
    j["parcel"] = static_cast<std::int64_t>(b.parcel);
    j["name"] = b.name; j["sector"] = b.sector; j["institution"] = b.institution; j["job_slots"] = b.job_slots;
    Json emp = Json::array();
    for (auto e : b.employees) emp.push_back(static_cast<std::uint64_t>(e));
    j["employees"] = std::move(emp);
    j["capital"] = b.capital; j["wage"] = b.wage; j["revenue_ytd"] = b.revenue_ytd; j["profit_ytd"] = b.profit_ytd;
    j["inventory"] = b.inventory; j["demand"] = b.demand; j["productivity"] = b.productivity;
    j["tax_paid_ytd"] = b.tax_paid_ytd; j["last_profit"] = b.last_profit; j["bad_days"] = b.bad_days;
    j["age_days"] = b.age_days; j["active"] = b.active;
    j["freight_vehicle"] = static_cast<std::uint64_t>(b.freight_vehicle);
    bs.push_back(std::move(j));
  }
  o["businesses"] = std::move(bs);
  o["births"] = births; o["deaths"] = deaths; o["relocations"] = relocations;
  o["business_formations"] = business_formations; o["business_closures"] = business_closures;
  o["last_daily_tick"] = last_daily_tick;
  return o;
}

void Population::fromJson(const Json& o) {
  households.clear(); residents.clear(); businesses.clear(); householdsByParcel_.clear();
  for (const auto& j : o.at("households").asArray()) {
    Household h;
    h.id = static_cast<EntityId>(j.at("id").asInt());
    h.parcel = static_cast<ParcelId>(j.at("parcel").asInt());
    h.vehicle_id = static_cast<EntityId>(j.at("vehicle_id").asInt());
    for (const auto& m : j.at("members").asArray()) h.members.push_back(static_cast<EntityId>(m.asInt()));
    h.income = j.at("income").asDouble(); h.savings = j.at("savings").asDouble(); h.rent = j.at("rent").asDouble();
    h.satisfaction = j.at("satisfaction").asDouble(); h.car_owned = j.at("car_owned").asBool();
    h.hardship_days = static_cast<int>(j.at("hardship_days").asInt());
    h.low_satisfaction_days = static_cast<int>(j.at("low_satisfaction_days").asInt());
    householdsByParcel_[h.parcel].push_back(h.id);
    households.emplace(h.id, std::move(h));
  }
  for (const auto& j : o.at("residents").asArray()) {
    Resident r;
    r.id = static_cast<EntityId>(j.at("id").asInt());
    r.household = static_cast<EntityId>(j.at("household").asInt());
    r.workplace = static_cast<EntityId>(j.at("workplace").asInt());
    r.home_parcel = static_cast<ParcelId>(j.at("home_parcel").asInt());
    r.work_parcel = j.at("work_parcel").isNull() ? kNoParcel : static_cast<ParcelId>(j.at("work_parcel").asInt());
    r.location_parcel = j.at("location_parcel").isNull() ? kNoParcel : static_cast<ParcelId>(j.at("location_parcel").asInt());
    r.destination_parcel = j.at("destination_parcel").isNull() ? kNoParcel : static_cast<ParcelId>(j.at("destination_parcel").asInt());
    r.name = j.at("name").asString(); r.occupation = j.at("occupation").asString();
    r.age = static_cast<int>(j.at("age").asInt()); r.wage = j.at("wage").asDouble();
    r.education = j.at("education").asDouble(); r.health = j.at("health").asDouble(); r.happiness = j.at("happiness").asDouble();
    r.employed = j.at("employed").asBool(); r.student = j.at("student").asBool(); r.service_worker = j.at("service_worker").asBool();
    r.in_transit = j.at("in_transit").asBool(); r.location_node = static_cast<int>(j.at("location_node").asInt());
    r.destination_node = static_cast<int>(j.at("destination_node").asInt());
    r.wake_minute = static_cast<int>(j.at("wake_minute").asInt());
    r.work_start = static_cast<int>(j.at("work_start").asInt()); r.work_end = static_cast<int>(j.at("work_end").asInt());
    r.activity_since = j.at("activity_since").asInt(); r.last_trip_minute = j.at("last_trip_minute").asInt();
    r.trip_eta_minute = j.at("trip_eta_minute").asInt(); r.trips_today = static_cast<int>(j.at("trips_today").asInt());
    r.activity = j.at("activity").asString(); r.trip_purpose = j.at("trip_purpose").asString(); r.trip_mode = j.at("trip_mode").asString();
    r.active_route = world::routeFromJson(j.at("active_route"));
    r.route_index = static_cast<int>(j.at("route_index").asInt()); r.route_progress_m = j.at("route_progress_m").asDouble();
    r.vehicle_id = static_cast<EntityId>(j.at("vehicle_id").asInt());
    r.need_energy = j.at("need_energy").asDouble(); r.need_food = j.at("need_food").asDouble();
    r.need_social = j.at("need_social").asDouble(); r.need_health = j.at("need_health").asDouble();
    for (const auto& g : j.at("goals").asArray()) r.goals.push_back(g.asString());
    r.last_activity = j.at("last_activity").asString(); r.memory_version = static_cast<int>(j.at("memory_version").asInt());
    if (j.contains("plan_day")) r.plan_day = j.at("plan_day").asInt();
    if (j.contains("plan_bits")) r.plan_bits = static_cast<int>(j.at("plan_bits").asInt());
    residents.emplace(r.id, std::move(r));
  }
  for (const auto& j : o.at("businesses").asArray()) {
    Business b;
    b.id = static_cast<EntityId>(j.at("id").asInt());
    b.parcel = static_cast<ParcelId>(j.at("parcel").asInt());
    b.name = j.at("name").asString(); b.sector = j.at("sector").asString(); b.institution = j.at("institution").asBool();
    b.job_slots = static_cast<int>(j.at("job_slots").asInt());
    for (const auto& e : j.at("employees").asArray()) b.employees.push_back(static_cast<EntityId>(e.asInt()));
    b.capital = j.at("capital").asDouble(); b.wage = j.at("wage").asDouble();
    b.revenue_ytd = j.at("revenue_ytd").asDouble(); b.profit_ytd = j.at("profit_ytd").asDouble();
    b.inventory = j.at("inventory").asDouble(); b.demand = j.at("demand").asDouble(); b.productivity = j.at("productivity").asDouble();
    b.tax_paid_ytd = j.at("tax_paid_ytd").asDouble(); b.last_profit = j.at("last_profit").asDouble();
    b.bad_days = static_cast<int>(j.at("bad_days").asInt()); b.age_days = static_cast<int>(j.at("age_days").asInt());
    b.active = j.at("active").asBool();
    b.freight_vehicle = static_cast<EntityId>(j.at("freight_vehicle").asInt());
    businesses.emplace(b.id, std::move(b));
  }
  births = o.at("births").asInt(); deaths = o.at("deaths").asInt(); relocations = o.at("relocations").asInt();
  business_formations = o.at("business_formations").asInt(); business_closures = o.at("business_closures").asInt();
  last_daily_tick = o.at("last_daily_tick").asInt();
}

Json Population::inspect() const {
  return Json{{"households", static_cast<std::int64_t>(households.size())},
              {"residents", static_cast<std::int64_t>(residents.size())},
              {"businesses", static_cast<std::int64_t>(businesses.size())},
              {"births", births}, {"deaths", deaths}, {"relocations", relocations},
              {"business_formations", business_formations}, {"business_closures", business_closures}};
}

} // namespace civitas::agents
