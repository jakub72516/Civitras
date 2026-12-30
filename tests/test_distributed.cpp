#include "test_harness.hpp"

#include "apps/common/sim_host.hpp"
#include "compute/cpu/cpu_backend.hpp"
#include "distributed/partitioning/partitioning.hpp"
#include "distributed/recovery/recovery.hpp"
#include "distributed/transport/distributed_backend.hpp"
#include "distributed/transport/protocol.hpp"
#include "distributed/transport/worker_server.hpp"
#include "formats/city-schema/city_schema.hpp"

#include <string>
#include <vector>

using namespace civitas;
using namespace civitas::compute;
using civitas::core::Json;
using civitas::distributed::DistributedBackend;
using civitas::distributed::WorkerServer;

namespace {

struct Workers {
  std::vector<std::unique_ptr<WorkerServer>> servers;
  std::vector<std::string> specs;

  void start(int count, const std::string& backend = "cpu") {
    for (int i = 0; i < count; ++i) {
      auto s = std::make_unique<WorkerServer>("127.0.0.1", 0, backend, "test-worker-" + std::to_string(i));
      std::string err;
      CHECK(s->start(&err));
      if (!err.empty()) std::cerr << "worker start: " << err << "\n";
      CHECK(s->port() > 0);
      specs.push_back("127.0.0.1:" + std::to_string(s->port()));
      servers.push_back(std::move(s));
    }
  }
};

EnvironmentBatch makeEnvBatch(int cols, int rows) {
  EnvironmentBatch b;
  b.cols = cols;
  b.rows = rows;
  b.dt_minutes = 30.0f;
  const std::size_t n = static_cast<std::size_t>(cols) * rows;
  auto rnd = [&](std::size_t i, float lo, float hi) {
    std::uint64_t x = 99 + i * 2654435761u;
    x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
    const double u = static_cast<double>(x * 524287) / 9007199254740992.0;
    return static_cast<float>(lo + (hi - lo) * u);
  };
  b.temperature_c.resize(n);
  b.pollution.resize(n);
  b.noise_db.resize(n);
  b.flood_risk.resize(n);
  b.built_density.resize(n);
  b.green_cover.resize(n);
  b.pollution_source.resize(n);
  b.noise_target_db.resize(n);
  b.flood_source.resize(n);
  for (std::size_t i = 0; i < n; ++i) {
    b.temperature_c[i] = rnd(i, -10.0f, 35.0f);
    b.pollution[i] = rnd(i + 1, 0.0f, 300.0f);
    b.noise_db[i] = rnd(i + 2, 30.0f, 90.0f);
    b.flood_risk[i] = rnd(i + 3, 0.0f, 1.0f);
    b.built_density[i] = rnd(i + 4, 0.0f, 1.0f);
    b.green_cover[i] = rnd(i + 5, 0.0f, 1.0f);
    b.pollution_source[i] = rnd(i + 6, 0.0f, 2.0f);
    b.noise_target_db[i] = rnd(i + 7, 28.0f, 95.0f);
    b.flood_source[i] = rnd(i + 8, 0.0f, 0.05f);
  }
  return b;
}

AgentScoreBatch makeScoreBatch(std::uint32_t requests) {
  AgentScoreBatch b;
  b.request_count = requests;
  b.modes_per_request = 4;
  const std::size_t rows = requests * 4;
  b.time_decimin.resize(rows);
  b.cost_cents.resize(rows);
  b.preference_bp.resize(rows);
  b.flags.resize(rows);
  for (std::size_t i = 0; i < rows; ++i) {
    std::uint64_t x = 7 + i * 2246822519u;
    x ^= x >> 13; x ^= x << 27; x ^= x >> 17;
    const double u = static_cast<double>(x) / 18446744073709551616.0;
    b.time_decimin[i] = static_cast<std::int32_t>(u * 600.0);
    b.cost_cents[i] = static_cast<std::int32_t>(u * 500.0);
    b.preference_bp[i] = static_cast<std::int32_t>((u - 0.5) * 600.0);
    b.flags[i] = static_cast<std::uint8_t>(static_cast<int>(u * 8) & 7);
  }
  return b;
}

void testWorkerRpc(Workers& w) {
  civitas::distributed::WorkerClient client("127.0.0.1", w.servers[0]->port(), w.specs[0]);
  std::string err;
  CHECK(client.connect(&err));
  if (!err.empty()) std::cerr << "connect: " << err << "\n";
  CHECK(client.hello().getBool("ok", false));
  CHECK_EQ(client.hello().getInt("protocol"), 1);
  Json response;
  CHECK(client.rpc(Json{{"type", "ping"}}, response, &err));
  CHECK(response.getBool("ok", false));
  CHECK_EQ(response.getString("type"), std::string("pong"));
  // Unknown message types are application errors: rpc reports false with the
  // worker's error text instead of retrying (retries are for transport only).
  CHECK(!client.rpc(Json{{"type", "nonsense"}}, response, &err));
  CHECK(err.find("unknown message type") != std::string::npos);
  CHECK(client.bytesSent() > 0);
  CHECK(client.bytesReceived() > 0);
  CHECK(client.stats().attempts >= 1u);
}

void testDistributedBackendMatchesCpu(Workers& w) {
  DistributedBackend backend(w.specs, "cpu");
  CHECK_EQ(backend.workerCount(), 2u);
  CHECK(backend.name() == std::string("distributed"));
  const DeviceInfo info = backend.deviceInfo();
  CHECK(info.active_backend == std::string("distributed"));
  CHECK_NEAR(info.environment_abs_tolerance, 1e-4, 1e-15);
  CHECK(info.agent_scores_exact);
  CHECK(info.cuda_compiled == false); // CPU workers only

  // Environment update: bit-identical to the serial CPU reference because the
  // same scalar kernel runs per partition and the reduction is in order.
  EnvironmentBatch dist = makeEnvBatch(16, 10);
  EnvironmentBatch serial = makeEnvBatch(16, 10);
  CpuBackend cpu(DeviceInfo{});
  backend.environmentUpdate(dist);
  cpu.environmentUpdate(serial);
  CHECK_EQ(backend.envTasks(), 2u);
  CHECK(dist.temperature_c == serial.temperature_c);
  CHECK(dist.pollution == serial.pollution);
  CHECK(dist.noise_db == serial.noise_db);
  CHECK(dist.flood_risk == serial.flood_risk);

  // Agent scoring: integer results are bit-exact.
  AgentScoreBatch scores = makeScoreBatch(20);
  AgentScoreResult ds = backend.scoreAgents(scores);
  AgentScoreResult ss = cpu.scoreAgents(makeScoreBatch(20));
  CHECK_EQ(backend.scoreTasks(), 2u);
  CHECK(ds.choice == ss.choice);
  CHECK(ds.utility == ss.utility);

  // Metadata records the distributed contract.
  const Json meta = backend.metadataJson();
  CHECK(meta.isObject());
  CHECK_EQ(meta.getInt("protocol"), 1);
  CHECK(meta.contains("reduction_order") || meta.contains("reduction"));
  CHECK(meta.getBool("cpu_workers_bit_exact_with_reference", false));
  CHECK(meta.getInt("worker_count") == 2);
  CHECK(meta.getInt("env_tasks") >= 2);
  CHECK(meta.getInt("score_tasks") >= 2);

  // Odd sizes still partition deterministically (halo rows included).
  EnvironmentBatch odd = makeEnvBatch(7, 5);
  EnvironmentBatch oddSerial = makeEnvBatch(7, 5);
  backend.environmentUpdate(odd);
  cpu.environmentUpdate(oddSerial);
  CHECK(odd.temperature_c == oddSerial.temperature_c);
  CHECK(odd.pollution == oddSerial.pollution);
}

void testWorkerFailure(Workers& w) {
  // The backend connects to every worker at construction time.
  DistributedBackend backend(w.specs, "cpu");
  EnvironmentBatch batch = makeEnvBatch(8, 4);
  bool threw = false;
  try {
    backend.environmentUpdate(batch); // both workers healthy: no throw
  } catch (const std::exception& ex) {
    threw = true;
    std::cerr << "unexpected failure with healthy workers: " << ex.what() << "\n";
  }
  CHECK(!threw);

  // Stop one worker: tasks routed to it fail after retries with a clear error
  // naming the dead worker.
  w.servers[1]->stop();
  bool failed = false;
  std::string msg;
  try {
    backend.environmentUpdate(batch);
  } catch (const std::exception& ex) {
    failed = true;
    msg = ex.what();
  }
  CHECK(failed);
  CHECK(msg.find("worker") != std::string::npos);
  CHECK(msg.find(w.specs[1]) != std::string::npos || msg.find("127.0.0.1") != std::string::npos);
}

void testHostDistributedRun(const test::TempDir& tmp, Workers& w) {
  civitas::formats::Diagnostics d;
  Json project = civitas::formats::cityTemplateJson("minimal", d);
  CHECK(!d.hasErrors());
  civitas::host::ProjectBundle bundle;
  CHECK(civitas::host::compileProjectBundle(project, nullptr, bundle, d));
  if (d.hasErrors()) std::cerr << d.format();

  civitas::host::RunOptions local;
  local.outDir = tmp.sub("local");
  local.hasSeed = true;
  local.seed = 21;
  local.hasEndMinute = true;
  local.endMinute = 240;
  civitas::host::RunOutcome localOut;
  CHECK(civitas::host::runProject(bundle, local, localOut));
  CHECK(localOut.ok);

  civitas::host::RunOptions dist = local;
  dist.outDir = tmp.sub("dist");
  dist.distributed = true;
  dist.distributedWorkers = w.specs;
  dist.distributedWorkerBackend = "cpu";
  civitas::host::RunOutcome distOut;
  CHECK(civitas::host::runProject(bundle, dist, distOut));
  if (!distOut.ok) std::cerr << "distributed run failed: " << distOut.error << "\n";
  CHECK(distOut.ok);

  // Distributed CPU workers are bit-identical with the serial reference.
  auto cmp = civitas::persistence::compareRuns(local.outDir, dist.outDir, true);
  CHECK(cmp.identical);
  CHECK_EQ(cmp.leftStateHash, cmp.rightStateHash);

  Json manifest;
  std::string err;
  CHECK(civitas::persistence::readRunManifest(dist.outDir, manifest, &err));
  CHECK(manifest.contains("compute"));
  const Json& compute = manifest.at("compute");
  CHECK_EQ(compute.getString("active_backend"), std::string("distributed"));
  CHECK(compute.contains("distributed"));
  const Json& dd = compute.at("distributed");
  CHECK_EQ(dd.getInt("worker_count"), 2);
  CHECK(dd.getInt("env_tasks") > 0);
  CHECK(dd.getInt("score_tasks") >= 0);
  CHECK(dd.getBool("cpu_workers_bit_exact_with_reference", false));
  CHECK(manifest.at("config").contains("distributed_workers"));

  // Replay of the distributed run reproduces it.
  Json report;
  CHECK(civitas::host::replayRun(dist.outDir, report, err));
  if (!err.empty()) std::cerr << "distributed replay: " << err << "\n";
  CHECK(report.getBool("identical", false));
}

} // namespace

int main() {
  test::TempDir tmp("distributed");
  Workers w;
  w.start(2);
  testWorkerRpc(w);
  testDistributedBackendMatchesCpu(w);
  testHostDistributedRun(tmp, w);
  testWorkerFailure(w);
  return test::summary("distributed");
}
