// Length-prefixed JSON framing over TCP (4-byte big-endian length, UTF-8 JSON)
// and task payload conversion for the distributed compute contract.
// Shared by the coordinator-side DistributedBackend, the worker server and the
// CLI `worker` / `distributed-run` commands.
#pragma once

#include "../../compute/compute_backend.hpp"
#include "../../engine/core/json.hpp"
#include "../partitioning/partitioning.hpp"

#include <cstdint>
#include <string>

namespace civitas::distributed {

using civitas::core::Json;

inline constexpr std::uint32_t kMaxFrameBytes = 512u * 1024u * 1024u;

bool sendFrame(int fd, const Json& message, std::uint64_t* bytesSent, std::string* error);
bool recvFrame(int fd, Json& message, std::uint64_t* bytesReceived, std::string* error);

// TCP helpers. All functions are blocking and report OS error text on failure.
int tcpConnect(const std::string& host, int port, std::string* error);
int tcpListen(const std::string& bindAddr, int port, std::string* error);
void closeSocket(int fd);
bool parseHostPort(const std::string& spec, std::string& host, int& port, std::string* error);

// Region slicing for the environment grid update. The band [rowBegin,rowEnd)
// is extended by one halo row on each side so that the worker backend sees
// exactly the same neighbours as the serial reference. Requires rowEnd>rowBegin.
compute::EnvironmentBatch sliceEnvironmentRows(const compute::EnvironmentBatch& full, std::uint32_t rowBegin,
                                               std::uint32_t rowEnd, std::uint32_t& localOffset);
void applyEnvironmentSlice(const compute::EnvironmentBatch& sub, compute::EnvironmentBatch& full,
                           std::uint32_t rowBegin, std::uint32_t rowEnd, std::uint32_t localOffset);

compute::AgentScoreBatch sliceScoreRequests(const compute::AgentScoreBatch& full, std::uint32_t begin,
                                            std::uint32_t end);
void applyScoreSlice(const compute::AgentScoreResult& sub, compute::AgentScoreResult& full, std::uint32_t begin,
                     std::uint32_t end);

Json environmentBatchToJson(const compute::EnvironmentBatch& b);
bool environmentBatchFromJson(const Json& j, compute::EnvironmentBatch& b, std::string* error);
Json scoreBatchToJson(const compute::AgentScoreBatch& b);
bool scoreBatchFromJson(const Json& j, compute::AgentScoreBatch& b, std::string* error);
Json scoreResultToJson(const compute::AgentScoreResult& r);
bool scoreResultFromJson(const Json& j, compute::AgentScoreResult& r, std::uint32_t requests, std::string* error);

} // namespace civitas::distributed
