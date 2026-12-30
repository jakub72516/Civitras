// Deterministic region partitioning for distributed compute tasks.
// Partition plans depend only on problem size and worker count, never on
// timing, worker addresses, or hash-map iteration order.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace civitas::distributed {

struct Partition {
  std::uint32_t index = 0;
  std::uint32_t worker = 0; // assigned worker slot
  std::uint32_t begin = 0;  // inclusive unit index (row or request)
  std::uint32_t end = 0;    // exclusive
  std::uint32_t count() const { return end - begin; }
};

// Splits [0, units) into at most min(units, workerCount) contiguous,
// balanced partitions. Earlier workers receive the extra unit when uneven.
std::vector<Partition> partitionUnits(std::uint32_t units, std::uint32_t workerCount);

// Region partition for a rows x cols grid: contiguous row bands.
std::vector<Partition> partitionRows(std::uint32_t rows, std::uint32_t cols, std::uint32_t workerCount);

// Request partition for agent scoring batches.
std::vector<Partition> partitionRequests(std::uint32_t requests, std::uint32_t workerCount);

} // namespace civitas::distributed
