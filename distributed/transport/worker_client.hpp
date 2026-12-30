// Persistent TCP client for a Civitas compute worker with automatic reconnect
// and idempotent task retry.
#pragma once

#include "protocol.hpp"
#include "../recovery/recovery.hpp"

#include <cstdint>
#include <string>

namespace civitas::distributed {

class WorkerClient {
public:
  WorkerClient(std::string host, int port, std::string spec, RetryPolicy policy = {});
  ~WorkerClient();
  WorkerClient(const WorkerClient&) = delete;
  WorkerClient& operator=(const WorkerClient&) = delete;

  bool connect(std::string* error);
  const Json& hello() const { return hello_; }
  // Sends one request and waits for the response. Transport failures close the
  // socket and retry the whole request per the retry policy.
  bool rpc(const Json& request, Json& response, std::string* error);

  const std::string& host() const { return host_; }
  int port() const { return port_; }
  const std::string& spec() const { return spec_; }
  std::uint64_t bytesSent() const { return bytesSent_; }
  std::uint64_t bytesReceived() const { return bytesReceived_; }
  const RetryStats& stats() const { return stats_; }

private:
  void close();

  std::string host_;
  int port_ = 0;
  std::string spec_;
  RetryPolicy policy_;
  int fd_ = -1;
  Json hello_ = Json::object();
  std::uint64_t bytesSent_ = 0;
  std::uint64_t bytesReceived_ = 0;
  RetryStats stats_;
};

} // namespace civitas::distributed
