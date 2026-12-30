// Civitas distributed-compute benchmark.
//
// Starts in-process CPU workers, runs the same city configuration once on the
// local CPU reference backend and once through the DistributedBackend (row-band
// partitioning with halo rows), and reports wall time, speedup and whether the
// final state hashes are bit-identical. CPU workers are expected to reproduce
// the reference run exactly (recorded as cpu_workers_bit_exact_with_reference
// in distributed run metadata); GPU-backed workers carry the documented
// environment tolerance instead.
//
// Usage: civitas_bench_distributed [--minutes M] [--workers W]
#include "apps/common/sim_host.hpp"
#include "compute/cpu/cpu_backend.hpp"
#include "distributed/transport/distributed_backend.hpp"
#include "distributed/transport/worker_server.hpp"
#include "formats/city-schema/city_schema.hpp"

#include <chrono>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

using namespace civitas;
using core::Json;
namespace fs = std::filesystem;

namespace {

using Clock = std::chrono::steady_clock;

double elapsedMs(const Clock::time_point& t0) {
  return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}

core::RunSettings baseSettings(const std::string& projectName, int minutes) {
  core::RunSettings s;
  s.seed = 7;
  s.end_minute = minutes;
  s.backend = "cpu";
  s.project_name = projectName;
  return s;
}

} // namespace

int main(int argc, char** argv) {
  int minutes = 1440;
  int workers = 2;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--minutes" && i + 1 < argc) {
      minutes = std::stoi(argv[++i]);
    } else if (a == "--workers" && i + 1 < argc) {
      workers = std::stoi(argv[++i]);
    } else {
      std::cerr << "usage: civitas_bench_distributed [--minutes M] [--workers W]\n";
      return 2;
    }
  }
  if (minutes <= 0 || workers < 1) {
    std::cerr << "minutes must be positive and workers >= 1\n";
    return 2;
  }

  formats::Diagnostics d;
  const Json project = formats::cityTemplateJson("gridtown", d);
  formats::CompiledCity city;
  formats::Diagnostics cd;
  if (!formats::compileCityJson(project, city, cd)) {
    std::cerr << "gridtown failed to compile:\n" << cd.format() << "\n";
    return 1;
  }

  // Start in-process workers first so connection setup is not timed.
  std::vector<std::unique_ptr<distributed::WorkerServer>> servers;
  std::vector<std::string> specs;
  for (int i = 0; i < workers; ++i) {
    auto s = std::make_unique<distributed::WorkerServer>("127.0.0.1", 0, "cpu", "bench-worker-" + std::to_string(i));
    std::string err;
    if (!s->start(&err)) {
      std::cerr << "worker " << i << " failed to start: " << (err.empty() ? "unknown error" : err) << "\n";
      return 1;
    }
    if (s->port() <= 0) {
      std::cerr << "worker " << i << " has no port after start\n";
      return 1;
    }
    specs.push_back("127.0.0.1:" + std::to_string(s->port()));
    servers.push_back(std::move(s));
  }

  std::cout << "civitas distributed benchmark: gridtown, " << minutes << " sim-minutes, " << workers
            << " in-process CPU workers\n";

  // Reference run: local CPU backend.
  const auto t0 = Clock::now();
  compute::CpuBackend localBackend(compute::DeviceInfo{});
  core::RunSettings sLocal = baseSettings(city.name, minutes);
  core::Simulation local;
  local.initialize(city.world, city.scheduled, sLocal, localBackend);
  local.runTo(minutes);
  local.finalize();
  const double localMs = elapsedMs(t0);
  const std::string localHash = local.stateHash();
  std::printf("  local cpu:   %8.1f ms  final=%s\n", localMs, localHash.substr(0, 16).c_str());

  // Distributed run: identical settings, offloaded through the workers.
  const auto t1 = Clock::now();
  distributed::DistributedBackend dist(specs, "cpu");
  core::RunSettings sDist = baseSettings(city.name, minutes);
  core::Simulation distributed;
  distributed.initialize(city.world, city.scheduled, sDist, dist);
  distributed.runTo(minutes);
  distributed.finalize();
  const double distMs = elapsedMs(t1);
  const std::string distHash = distributed.stateHash();
  std::printf("  distributed: %8.1f ms  final=%s  (env tasks: %llu, score tasks: %llu)\n", distMs,
              distHash.substr(0, 16).c_str(), static_cast<unsigned long long>(dist.envTasks()),
              static_cast<unsigned long long>(dist.scoreTasks()));

  const bool bitExact = (localHash == distHash);
  const double speedup = distMs > 0.0 ? localMs / distMs : 0.0;
  std::printf("result: %s, speedup %.2fx\n", bitExact ? "bit-identical to reference" : "HASH MISMATCH", speedup);

  // Server destructors stop the worker threads.
  return bitExact ? 0 : 1;
}