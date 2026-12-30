// Civitas simulation throughput benchmark.
//
// Runs every built-in city template through the full host path (compile,
// initialize, tick, record metrics, write run artifacts) for a configurable
// horizon and repeated a configurable number of times, reporting simulated
// minutes per wall-clock second. The final state hash is printed per template
// so identical configurations can be compared across machines/builds; the
// hash must also be stable across repetitions of the same run.
//
// Usage: civitas_bench_sim [--minutes M] [--reps N]
#include "apps/common/sim_host.hpp"
#include "formats/city-schema/city_schema.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#include <unistd.h> // getpid

using namespace civitas;
using core::Json;
namespace fs = std::filesystem;

namespace {

using Clock = std::chrono::steady_clock;

double elapsedMs(const Clock::time_point& t0) {
  return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}

} // namespace

int main(int argc, char** argv) {
  int minutes = 1440; // one simulated day by default
  int reps = 3;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--minutes" && i + 1 < argc) {
      minutes = std::stoi(argv[++i]);
    } else if (a == "--reps" && i + 1 < argc) {
      reps = std::stoi(argv[++i]);
    } else {
      std::cerr << "usage: civitas_bench_sim [--minutes M] [--reps N]\n";
      return 2;
    }
  }
  if (minutes <= 0 || reps <= 0) {
    std::cerr << "minutes and reps must be positive\n";
    return 2;
  }

  const fs::path tmp = fs::temp_directory_path() / ("civitas-bench-sim-" + std::to_string(static_cast<long>(getpid())));
  std::error_code ec;
  fs::remove_all(tmp, ec);
  fs::create_directories(tmp, ec);

  const std::vector<std::string> templates = formats::cityTemplateNames();
  std::cout << "civitas simulation throughput benchmark: " << minutes << " sim-minutes, " << reps
            << " reps per template, backend=cpu\n";

  int failures = 0;
  for (const auto& name : templates) {
    formats::Diagnostics d;
    const Json project = formats::cityTemplateJson(name, d);
    host::ProjectBundle bundle;
    formats::Diagnostics cd;
    if (!host::compileProjectBundle(project, nullptr, bundle, cd)) {
      std::cerr << "template '" << name << "' failed to compile:\n" << cd.format() << "\n";
      ++failures;
      continue;
    }

    double totalMs = 0.0;
    std::string firstHash, lastHash;
    bool allOk = true;
    for (int r = 0; r < reps && allOk; ++r) {
      host::RunOptions opts;
      opts.hasSeed = true;
      opts.seed = 7;
      opts.hasEndMinute = true;
      opts.endMinute = minutes;
      opts.hasBackend = true;
      opts.backend = "cpu";
      opts.outDir = (tmp / (name + "-" + std::to_string(r))).string();
      host::RunOutcome out;
      const auto t0 = Clock::now();
      const bool ok = host::runProject(bundle, opts, out);
      totalMs += elapsedMs(t0);
      if (!ok || !out.ok) {
        std::cerr << "template '" << name << "' rep " << r << " failed: " << (out.ok ? out.error : "runProject failed")
                  << "\n";
        allOk = false;
        break;
      }
      const std::string h = out.manifest.at("result").getString("final_state_hash");
      if (r == 0) firstHash = h;
      lastHash = h;
    }
    if (!allOk) {
      ++failures;
      continue;
    }
    const double avgMs = totalMs / reps;
    const double simMinPerSec = (minutes * 1000.0) / avgMs;
    const bool stable = (firstHash == lastHash);
    std::printf("%-14s %9.1f ms/run  %10.1f sim-min/s  final=%s%s\n", name.c_str(), avgMs, simMinPerSec,
                lastHash.substr(0, 16).c_str(), stable ? "" : "  (UNSTABLE ACROSS REPS)");
    if (!stable) ++failures;
  }

  fs::remove_all(tmp, ec);
  if (failures > 0) {
    std::cerr << failures << " template(s) failed or produced unstable hashes\n";
    return 1;
  }
  std::cout << "all templates ran deterministically\n";
  return 0;
}