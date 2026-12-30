// Deterministic compute worker server. Serves the same task contract for any
// compute backend (cpu/cuda/hybrid) using length-prefixed JSON over TCP.
#pragma once

#include "protocol.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace civitas::distributed {

class WorkerServer {
public:
  WorkerServer(std::string bindAddr, int port, std::string backendName = "cpu", std::string workerName = "worker");
  ~WorkerServer();
  WorkerServer(const WorkerServer&) = delete;
  WorkerServer& operator=(const WorkerServer&) = delete;

  bool start(std::string* error);
  void stop();
  bool running() const { return running_.load(); }
  int port() const { return port_; }
  const std::string& name() const { return name_; }
  std::uint64_t tasksServed() const { return tasksServed_.load(); }
  Json info() const;

private:
  void acceptLoop();
  void serveConnection(int fd);
  Json dispatch(const Json& request);

  std::string bindAddr_;
  int port_ = 0;
  std::string backendName_;
  std::string name_;
  std::unique_ptr<compute::IComputeBackend> backend_;
  int listenFd_ = -1;
  std::atomic<bool> running_{false};
  std::thread thread_;
  mutable std::mutex mu_;
  int activeFd_ = -1;
  std::atomic<std::uint64_t> tasksServed_{0};
};

} // namespace civitas::distributed
