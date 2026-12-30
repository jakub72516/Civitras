#include "economy.hpp"
#include "../core/engine.hpp"

#include <algorithm>
#include <cmath>

namespace civitas::economy {

using core::Simulation;

namespace {
constexpr double kHoursPerMonth = 30.0 * 24.0;
double sectorValuePerWorkerHour(const std::string& s) {
  if (s == "retail") return 46.0;
  if (s == "office") return 68.0;
  if (s == "industrial") return 56.0;
  if (s == "civic") return 42.0;
  return 45.0;
}
double sectorMaterialsShare(const std::string& s) {
  if (s == "retail") return 0.44;
  if (s == "office") return 0.20;
  if (s == "industrial") return 0.42;
  if (s == "civic") return 0.24;
  return 0.4;
}
} // namespace

core::SubsystemInfo Economy::describe() const {
  core::SubsystemInfo i;
  i.name = "economy";
  i.description = "Labor income, household consumption, business production, rents, taxes, municipal budget and shocks.";
  i.state_fields = {"municipal_budget", "gdp and tax flows", "demand shock", "charging cursors"};
  i.inputs = {"employment and wages", "policies: tax rates, fares, charges, funding", "service costs", "mobility trips", "business agents"};
  i.outputs = {"household savings and income", "business profits/capital", "municipal budget", "gdp, tax and rent metrics"};
  i.dependencies = {"world", "agents", "services", "mobility", "policies"};
  i.cadence_minutes = 60;
  i.resource_limits = {{"municipal_budget_no_hard_floor", 1}, {"tax_rates_validated", 1}};
  i.metrics = {"gdp_annualized", "gdp_today", "municipal_budget", "tax_revenue_today", "avg_monthly_income", "rent_burden"};
  return i;
}

void Economy::initialize(Simulation& sim) {
  municipal_budget = 2000000.0;
  gdp_today = gdp_last_hour = gdp_total = 0.0;
  tax_revenue_today = tax_revenue_total = 0.0;
  service_spending_today = service_spending_total = 0.0;
  wages_paid_today = wages_paid_total = 0.0;
  consumption_today = rent_paid_today = transfers_total = 0.0;
  demand_shock = 1.0;
  shock_until = 0;
  last_hour_tick = sim.now_;
  last_day_tick = -1;
  last_hour_wage_bill = last_hour_consumption = last_hour_tax = last_hour_gdp = 0.0;
  last_car_trips_charged = 0;
  last_transit_trips_charged = 0;
}

void Economy::applyShock(Simulation& sim, double demandMultiplier, SimTime until) {
  demand_shock = std::clamp(demandMultiplier, 0.25, 2.5);
  shock_until = until;
  sim.recordDomainEvent("economy.shock_applied",
                        Json{{"demand_multiplier", demand_shock}, {"until", until}}, "economy");
}

void Economy::tick(Simulation& sim) {
  const SimTime now = sim.now_;
  const double hours = last_hour_tick < 0 ? 1.0 : std::max(1.0, static_cast<double>(now - last_hour_tick) / 60.0);
  last_hour_tick = now;
  const std::int64_t day = now / 1440;
  const bool newDay = last_day_tick < 0 || (last_day_tick / 1440) != day;
  if (newDay) {
    last_day_tick = now;
    gdp_today = tax_revenue_today = service_spending_today = 0.0;
    wages_paid_today = consumption_today = rent_paid_today = 0.0;
  }
  if (shock_until > 0 && now >= shock_until) {
    demand_shock = 1.0;
    shock_until = 0;
  }
  const double shock = demand_shock;

  auto& pop = sim.population;
  auto& world = sim.world;
  auto& pol = sim.policies;
  const double propertyTaxRate = std::max(0.0, pol.get("property_tax_rate", 0.012));
  const double incomeTaxRate = std::clamp(pol.get("income_tax_rate", 0.18), 0.0, 0.9);
  const double salesTaxRate = std::clamp(pol.get("sales_tax_rate", 0.06), 0.0, 0.5);
  const double businessTaxRate = std::clamp(pol.get("business_tax_rate", 0.15), 0.0, 0.6);
  const double serviceFunding = std::clamp(pol.get("service_funding", 1.0), 0.3, 2.0);
  const double congestionCharge = std::max(0.0, pol.get("congestion_charge", 0.0));
  const double transitFare = std::max(0.0, pol.get("transit_fare", 2.5));
  const double transitSubsidy = std::clamp(pol.get("transit_subsidy", 0.5), 0.0, 1.0);
  const double rentControl = std::clamp(pol.get("rent_control_strength", 0.0), 0.0, 1.0);
  const double growthCap = std::max(0.0, pol.get("growth_cap", 0.05));

  double taxHour = 0.0, wageBill = 0.0, gdpHour = 0.0, consumptionPool = 0.0, rentPaid = 0.0;

  // Household income, taxes, rent and consumption.
  for (auto& [hid, hh] : pop.households) {
    double hourlyGross = 0.0;
    for (world::EntityId rid : hh.members) {
      if (const auto* r = pop.resident(rid); r && r->employed) hourlyGross += r->wage / kHoursPerMonth;
    }
    hourlyGross *= hours;
    const double incomeTax = hourlyGross * incomeTaxRate;
    const double netIncome = hourlyGross - incomeTax;
    taxHour += incomeTax;
    wageBill += hourlyGross;
    hh.savings += netIncome;
    const double rentDue = hh.rent / kHoursPerMonth * hours;
    const double rentPaidNow = std::min(hh.savings, rentDue);
    hh.savings -= rentPaidNow;
    rentPaid += rentPaidNow;
    const double desiredConsumption = netIncome * 0.58 + hh.savings * 0.0015 + 1.2 * static_cast<double>(hh.members.size()) * hours;
    const double spend = std::min(hh.savings, std::max(0.0, desiredConsumption));
    hh.savings -= spend;
    consumptionPool += spend;
    if (hh.savings < 0.0) hh.savings = 0.0;
  }

  // Business production, revenue, wages, materials and taxes.
  double totalRetailStaff = 0.0;
  for (const auto& [bid, b] : pop.businesses) {
    if (b.active && b.sector == "retail") totalRetailStaff += static_cast<double>(b.employees.size());
  }
  double transitFareRevenue = 0.0;
  for (auto& [bid, b] : pop.businesses) {
    if (!b.active) continue;
    const double staff = static_cast<double>(b.employees.size());
    double revenue = staff * sectorValuePerWorkerHour(b.sector) * b.productivity * shock * hours;
    if (b.sector == "retail" && totalRetailStaff > 0.0) revenue += consumptionPool * staff / totalRetailStaff;
    if (b.sector == "civic") revenue *= 0.85 + 0.15 * serviceFunding;
    const double materials = staff * sectorValuePerWorkerHour(b.sector) * b.productivity * sectorMaterialsShare(b.sector) * shock * hours;
    const double wages = staff * b.wage / kHoursPerMonth * hours;
    const double tax = std::max(0.0, revenue - materials - wages) * businessTaxRate;
    const double profit = revenue - materials - wages - tax;
    b.revenue_ytd += revenue;
    b.profit_ytd += profit - tax;
    b.tax_paid_ytd += tax;
    b.last_profit = profit;
    b.capital = std::max(-50000.0, b.capital + profit);
    b.demand = 0.9 * b.demand + 0.1 * shock;
    b.inventory = std::clamp(b.inventory + (staff * 0.4 * hours) - (b.sector == "retail" ? staff * 0.38 * hours * shock : 0.0), 0.0, 1000.0);
    taxHour += tax;
    gdpHour += std::max(0.0, revenue - materials);
  }

  // Property tax.
  for (const auto& p : world.parcels) {
    if (p.zone == "park" || !p.developed) continue;
    const double assessed = p.land_value * (0.65 + 0.12 * static_cast<double>(p.floors));
    taxHour += assessed * propertyTaxRate / (365.0 * 24.0) * hours;
  }

  // Congestion charges and transit fares on trips since the last hourly tick.
  const std::int64_t carTrips = sim.mobility.stats.car_trips;
  const std::int64_t transitTrips = sim.mobility.stats.transit_trips;
  const std::int64_t newCarTrips = std::max<std::int64_t>(0, carTrips - last_car_trips_charged);
  const std::int64_t newTransitTrips = std::max<std::int64_t>(0, transitTrips - last_transit_trips_charged);
  last_car_trips_charged = carTrips;
  last_transit_trips_charged = transitTrips;
  taxHour += static_cast<double>(newCarTrips) * congestionCharge;
  transitFareRevenue = static_cast<double>(newTransitTrips) * transitFare;

  // Service and transit operating costs.
  double transitSubsidyCost = 0.0;
  for (const auto& line : world.transit_lines) transitSubsidyCost += line.subsidy_per_hour * transitSubsidy * hours;
  const double serviceCost = sim.services.total_operating_cost_hourly * hours;
  const double spending = serviceCost + transitSubsidyCost;

  municipal_budget += taxHour + transitFareRevenue - spending;
  tax_revenue_today += taxHour + transitFareRevenue;
  tax_revenue_total += taxHour + transitFareRevenue;
  service_spending_today += spending;
  service_spending_total += spending;
  wages_paid_today += wageBill;
  wages_paid_total += wageBill;
  gdp_today += gdpHour;
  gdp_total += gdpHour;
  gdp_last_hour = gdpHour / hours;
  last_hour_gdp = gdpHour;
  last_hour_wage_bill = wageBill;
  last_hour_consumption = consumptionPool;
  last_hour_tax = taxHour + transitFareRevenue;
  consumption_today += consumptionPool;
  rent_paid_today += rentPaid;

  // Monthly land-value and rent adjustment (day 30, 60, ...).
  if (newDay && day > 0 && day % 30 == 0) {
    const double laborForce = static_cast<double>(std::max<std::size_t>(1, [&] {
      std::size_t n = 0;
      for (const auto& [rid, r] : pop.residents) if (r.age >= 18 && r.age <= 67 && !r.student) ++n;
      return n;
    }()));
    std::size_t employed = 0;
    for (const auto& [rid, r] : pop.residents) if (r.employed) ++employed;
    const double tightness = 1.0 - static_cast<double>(employed) / laborForce;
    for (auto& p : world.parcels) {
      if (p.zone == "park" || !p.developed) continue;
      const double rawGrowth = std::clamp(0.004 + 0.012 * tightness + 0.0004 * p.density, -0.02, growthCap);
      const double landGrowth = rawGrowth * (1.0 - 0.35 * rentControl);
      p.land_value = std::max(1000.0, p.land_value * (1.0 + landGrowth));
      const double rentGrowth = std::max(0.0, landGrowth) * (1.0 - 0.85 * rentControl);
      p.rent = std::max(50.0, p.rent * (1.0 + rentGrowth));
    }
    for (auto& [hid, hh] : pop.households) {
      if (const auto* p = world.parcel(hh.parcel)) hh.rent = p->rent;
    }
    sim.log("info", "economy", "Monthly land value and rent adjustment",
            Json{{"day", day}, {"rent_control_strength", rentControl}});
  }
  sim.log("debug", "economy", "Hourly economic flows",
          Json{{"gdp", gdpHour}, {"tax", taxHour + transitFareRevenue}, {"spending", spending},
               {"budget", municipal_budget}, {"demand_shock", shock}});
}

Json Economy::toJson() const {
  return Json{{"municipal_budget", municipal_budget},
              {"gdp_today", gdp_today}, {"gdp_last_hour", gdp_last_hour}, {"gdp_total", gdp_total},
              {"tax_revenue_today", tax_revenue_today}, {"tax_revenue_total", tax_revenue_total},
              {"service_spending_today", service_spending_today}, {"service_spending_total", service_spending_total},
              {"wages_paid_today", wages_paid_today}, {"wages_paid_total", wages_paid_total},
              {"consumption_today", consumption_today}, {"rent_paid_today", rent_paid_today},
              {"transfers_total", transfers_total}, {"demand_shock", demand_shock}, {"shock_until", shock_until},
              {"last_hour_tick", last_hour_tick}, {"last_day_tick", last_day_tick},
              {"last_hour_wage_bill", last_hour_wage_bill}, {"last_hour_consumption", last_hour_consumption},
              {"last_hour_tax", last_hour_tax}, {"last_hour_gdp", last_hour_gdp},
              {"last_car_trips_charged", last_car_trips_charged},
              {"last_transit_trips_charged", last_transit_trips_charged}};
}

void Economy::fromJson(const Json& j) {
  municipal_budget = j.at("municipal_budget").asDouble();
  gdp_today = j.at("gdp_today").asDouble(); gdp_last_hour = j.at("gdp_last_hour").asDouble();
  gdp_total = j.at("gdp_total").asDouble();
  tax_revenue_today = j.at("tax_revenue_today").asDouble(); tax_revenue_total = j.at("tax_revenue_total").asDouble();
  service_spending_today = j.at("service_spending_today").asDouble(); service_spending_total = j.at("service_spending_total").asDouble();
  wages_paid_today = j.at("wages_paid_today").asDouble(); wages_paid_total = j.at("wages_paid_total").asDouble();
  consumption_today = j.at("consumption_today").asDouble(); rent_paid_today = j.at("rent_paid_today").asDouble();
  transfers_total = j.at("transfers_total").asDouble();
  demand_shock = j.at("demand_shock").asDouble(); shock_until = j.at("shock_until").asInt();
  last_hour_tick = j.at("last_hour_tick").asInt(); last_day_tick = j.at("last_day_tick").asInt();
  last_hour_wage_bill = j.at("last_hour_wage_bill").asDouble(); last_hour_consumption = j.at("last_hour_consumption").asDouble();
  last_hour_tax = j.at("last_hour_tax").asDouble(); last_hour_gdp = j.at("last_hour_gdp").asDouble();
  last_car_trips_charged = j.at("last_car_trips_charged").asInt();
  last_transit_trips_charged = j.at("last_transit_trips_charged").asInt();
}

Json Economy::inspect() const {
  return Json{{"municipal_budget", municipal_budget}, {"gdp_today", gdp_today}, {"gdp_annualized", gdp_last_hour * 8760.0},
              {"tax_revenue_today", tax_revenue_today}, {"service_spending_today", service_spending_today},
              {"demand_shock", demand_shock}, {"shock_until", shock_until}, {"wages_paid_today", wages_paid_today},
              {"consumption_today", consumption_today}, {"rent_paid_today", rent_paid_today}};
}

} // namespace civitas::economy
