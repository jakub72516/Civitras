// Civitas determinism benchmark.
//
// Runs the same city configuration repeatedly with the same seed and verifies
// that every run produces the identical final state hash, then verifies that a
// full replay of one run directory (re-simulate from the recorded project,
// scenario, seed and configuration) reproduces every metric sample and domain
// event. Reports per-rep wall time, replay time and hash stability.
//
// Usage: civitas_bench_determinism [--minutes M] [--reps R]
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
  int minutes = 720; // half a simulated day
  int reps = 5;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--minutes" && i + 1 < argc) {
      minutes = std::stoi(argv[++i]);
    } else if (a == "--reps" && i + 1 < argc) {
      reps = std::stoi(argv[++i]);
    } else {
      std::cerr << "usage: civitas_bench_determinism [--minutes M] [--reps R]\n";
      return 2;
    }
  }
  if (minutes <= 0 || reps <= 0) {
    std::cerr << "minutes and reps must be positive\n";
    return 2;
  }

  const fs::path tmp =
      fs::temp_directory_path() / ("civitas-bench-det-" + std::to_string(static_cast<long>(getpid())));
  std::error_code ec;
  fs::remove_all(tmp, ec);
  fs::create_directories(tmp, ec);

  formats::Diagnostics d;
  const Json project = formats::cityTemplateJson("gridtown", d);
  host::ProjectBundle bundle;
  formats::Diagnostics cd;
  if (!host::compileProjectBundle(project, nullptr, bundle, cd)) {
    std::cerr << "gridtown failed to compile:\n" << cd.format() << "\n";
    fs::remove_all(tmp, ec);
    return 1;
  }

  std::cout << "civitas determinism benchmark: gridtown, " << minutes << " sim-minutes, " << reps
            << " identical runs + one replay\n";

  std::string referenceHash;
  double totalRunMs = 0.0;
  bool hashesIdentical = true;
  for (int r = 0; r < reps; ++r) {
    host::RunOptions opts;
    opts.hasSeed = true;
    opts.seed = 20260101;
    opts.hasEndMinute = true;
    opts.endMinute = minutes;
    opts.hasBackend = true;
    opts.backend = "cpu";
    opts.outDir = (tmp / ("det-" + std::to_string(r))).string();
    host::RunOutcome out;
    const auto t0 = Clock::now();
    const bool ok = host::runProject(bundle, opts, out);
    totalRunMs += elapsedMs(t0);
    if (!ok || !out.ok) {
      std::cerr << "run " << r << " failed: " << (out.ok ? out.error : "runProject failed") << "\n";
      fs::remove_all(tmp, ec);
      return 1;
    }
    const std::string h = out.manifest.at("result").getString("final_state_hash");
    if (r == 0) {
      referenceHash = h;
    } else if (h != referenceHash) {
      hashesIdentical = false;
      std::cerr << "run " << r << " diverged: " << h << " != " << referenceHash << "\n";
    }
    std::printf("  run %d: %8.1f ms  final=%s\n", r, elapsedMs(t0), h.substr(0, 16).c_str());
  }

  // Full replay of the first run: re-simulates from the manifest and compares
  // every metric sample and domain event against the recorded outputs.
  Json report;
  std::string err;
  const auto tr0 = Clock::now();
  const bool replayOk = host::replayRun((tmp / "det-0").string(), report, err);
  const double replayMs = elapsedMs(tr0);
  const bool replayIdentical = replayOk && report.isObject() && report.getBool("identical", false);
  std::printf("  replay: %8.1f ms  identical=%s\n", replayMs, replayIdentical ? "yes" : "no");
  if (!replayIdentical) {
    std::cerr << "replay mismatch: " << (err.empty() ? report.dump() : err) << "\n";
  }

  fs::remove_all(tmp, ec);
  const bool pass = hashesIdentical && replayIdentical;
  std::printf("result: %d identical runs, final hash %s, replay %s (%.1f ms/run avg)\n", reps,
              hashesIdentical ? referenceHash.substr(0, 16).c_str() : "DIVERGED",
              replayIdentical ? "passed" : "FAILED", totalRunMs / reps);
  return pass ? 0 : 1;
}