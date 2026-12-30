#include "distributed_backend.hpp"

#include <algorithm>
#include <stdexcept>

namespace civitas::distributed {

DistributedBackend::DistributedBackend(const std::vector<std::string>& workerSpecs, std::string workerBackend,
                                       RetryPolicy policy)
    : workerBackend_(std::move(workerBackend)), policy_(policy) {
  if (workerSpecs.empty()) throw std::invalid_argument("distributed backend requires at least one worker");
  for (const auto& spec : workerSpecs) {
    std::string host, err;
    int port = 0;
    if (!parseHostPort(spec, host, port, &err)) throw std::invalid_argument("invalid worker '" + spec + "': " + err);
    workers_.push_back(makeClient(spec));
  }
  info_.requested_backend = "distributed";
  info_.active_backend = "distributed";
  info_.device_name = "Distributed workers (" + std::to_string(workers_.size()) + ")";
  info_.device_index = -1;
  info_.cuda_compiled = false;
  info_.fallback_used = false;
  info_.fallback_reason.clear();
  info_.environment_abs_tolerance = 1e-4;
  info_.agent_scores_exact = true;
  bool anyCuda = false;
  for (const auto& w : workers_) {
    const Json& b = w->hello().contains("backend") ? w->hello().at("backend") : Json::object();
    if (b.getBool("cuda_compiled", false) || b.getString("active_backend") == "cuda" ||
        b.getString("active_backend") == "hybrid")
      anyCuda = true;
  }
  info_.cuda_compiled = anyCuda;
}

std::unique_ptr<WorkerClient> DistributedBackend::makeClient(const std::string& spec) {
  std::string host, err;
  int port = 0;
  if (!parseHostPort(spec, host, port, &err)) throw std::invalid_argument("invalid worker '" + spec + "': " + err);
  auto client = std::make_unique<WorkerClient>(host, port, spec, policy_);
  if (!client->connect(&err)) throw std::runtime_error("cannot connect to worker " + spec + ": " + err);
  return client;
}

void DistributedBackend::environmentUpdate(compute::EnvironmentBatch& batch) {
  if (batch.cols <= 0 || batch.rows <= 0) throw std::invalid_argument("environment batch has non-positive dimensions");
  const auto parts = partitionRows(static_cast<std::uint32_t>(batch.rows), static_cast<std::uint32_t>(batch.cols),
                                   static_cast<std::uint32_t>(workers_.size()));
  if (parts.empty()) throw std::invalid_argument("environment batch is empty");
  // Workers must see the pre-update values for their halo rows, exactly like
  // the serial reference (which snapshots the four fields before updating).
  const compute::EnvironmentBatch original = batch;
  for (const auto& part : parts) {
    std::uint32_t localOffset = 0;
    compute::EnvironmentBatch sub = sliceEnvironmentRows(original, part.begin, part.end, localOffset);
    const std::uint64_t taskId = nextTaskId_++;
    Json request{{"type", "env_task"},
                 {"task_id", "env-" + std::to_string(taskId)},
                 {"partition", static_cast<std::int64_t>(part.index)},
                 {"row_begin", static_cast<std::int64_t>(part.begin)},
                 {"row_end", static_cast<std::int64_t>(part.end)},
                 {"batch", environmentBatchToJson(sub)}};
    Json response;
    std::string err;
    if (!workers_[part.worker]->rpc(request, response, &err)) {
      throw std::runtime_error("environment task failed on worker " + workers_[part.worker]->spec() + ": " + err);
    }
    compute::EnvironmentBatch updated;
    if (!environmentBatchFromJson(response.at("batch"), updated, &err) || updated.cols != sub.cols ||
        updated.rows != sub.rows) {
      throw std::runtime_error("invalid environment result from worker " + workers_[part.worker]->spec() + ": " + err);
    }
    applyEnvironmentSlice(updated, batch, part.begin, part.end, localOffset);
    ++envTasks_;
  }
}

compute::AgentScoreResult DistributedBackend::scoreAgents(const compute::AgentScoreBatch& batch) {
  compute::AgentScoreResult out;
  out.choice.assign(batch.request_count, -1);
  out.utility.assign(batch.request_count, std::numeric_limits<std::int32_t>::min());
  if (batch.request_count == 0) return out;
  const auto parts = partitionRequests(batch.request_count, static_cast<std::uint32_t>(workers_.size()));
  for (const auto& part : parts) {
    compute::AgentScoreBatch sub = sliceScoreRequests(batch, part.begin, part.end);
    const std::uint64_t taskId = nextTaskId_++;
    Json request{{"type", "score_task"},
                 {"task_id", "score-" + std::to_string(taskId)},
                 {"partition", static_cast<std::int64_t>(part.index)},
                 {"batch", scoreBatchToJson(sub)}};
    Json response;
    std::string err;
    if (!workers_[part.worker]->rpc(request, response, &err)) {
      throw std::runtime_error("agent scoring task failed on worker " + workers_[part.worker]->spec() + ": " + err);
    }
    compute::AgentScoreResult result;
    if (!scoreResultFromJson(response.at("result"), result, sub.request_count, &err)) {
      throw std::runtime_error("invalid agent score result from worker " + workers_[part.worker]->spec() + ": " + err);
    }
    applyScoreSlice(result, out, part.begin, part.end);
    ++scoreTasks_;
  }
  return out;
}

Json DistributedBackend::metadataJson() const {
  Json workers = Json::array();
  std::uint64_t attempts = 0, retries = 0, failures = 0, bytesSent = 0, bytesReceived = 0;
  for (const auto& w : workers_) {
    const Json& hello = w->hello();
    Json entry = Json::object();
    entry["spec"] = w->spec();
    entry["worker_name"] = hello.getString("worker", "");
    entry["backend"] = hello.contains("backend") ? hello.at("backend") : Json::object();
    entry["bytes_sent"] = w->bytesSent();
    entry["bytes_received"] = w->bytesReceived();
    entry["requests_attempted"] = static_cast<std::int64_t>(w->stats().attempts);
    entry["retries"] = static_cast<std::int64_t>(w->stats().retries);
    entry["failures"] = static_cast<std::int64_t>(w->stats().failures);
    workers.push_back(std::move(entry));
    attempts += w->stats().attempts;
    retries += w->stats().retries;
    failures += w->stats().failures;
    bytesSent += w->bytesSent();
    bytesReceived += w->bytesReceived();
  }
  return Json{{"protocol", 1},
              {"worker_requested_backend", workerBackend_},
              {"partition_strategy", "contiguous_row_bands_with_halo;contiguous_request_blocks"},
              {"reduction_order", "partition_index_ascending"},
              {"worker_count", static_cast<std::int64_t>(workers_.size())},
              {"workers", std::move(workers)},
              {"env_tasks", static_cast<std::int64_t>(envTasks_)},
              {"score_tasks", static_cast<std::int64_t>(scoreTasks_)},
              {"requests_attempted", static_cast<std::int64_t>(attempts)},
              {"retries", static_cast<std::int64_t>(retries)},
              {"failures", static_cast<std::int64_t>(failures)},
              {"bytes_sent", static_cast<std::int64_t>(bytesSent)},
              {"bytes_received", static_cast<std::int64_t>(bytesReceived)},
              {"ordering_independent_of_network_timing", true},
              {"cpu_workers_bit_exact_with_reference", true},
              {"mixed_backend_tolerance", 1e-4}};
}

} // namespace civitas::distributed
