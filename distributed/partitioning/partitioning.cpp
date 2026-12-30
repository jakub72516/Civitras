#include "partitioning.hpp"

#include <algorithm>

namespace civitas::distributed {

std::vector<Partition> partitionUnits(std::uint32_t units, std::uint32_t workerCount) {
  std::vector<Partition> parts;
  if (units == 0 || workerCount == 0) return parts;
  const std::uint32_t n = std::min(units, workerCount);
  const std::uint32_t base = units / n;
  const std::uint32_t extra = units % n;
  std::uint32_t cursor = 0;
  for (std::uint32_t i = 0; i < n; ++i) {
    const std::uint32_t size = base + (i < extra ? 1u : 0u);
    Partition p;
    p.index = i;
    p.worker = i;
    p.begin = cursor;
    p.end = cursor + size;
    cursor += size;
    parts.push_back(p);
  }
  return parts;
}

std::vector<Partition> partitionRows(std::uint32_t rows, std::uint32_t cols, std::uint32_t workerCount) {
  (void)cols; // row bands are independent of width; cells per row are contiguous
  return partitionUnits(rows, workerCount);
}

std::vector<Partition> partitionRequests(std::uint32_t requests, std::uint32_t workerCount) {
  return partitionUnits(requests, workerCount);
}

} // namespace civitas::distributed
