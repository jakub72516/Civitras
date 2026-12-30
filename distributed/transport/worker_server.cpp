#include "worker_server.hpp"

#include "../../compute/cpu/cpu_backend.hpp"

#include <cstring>
#include <netinet/in.h>
#include <poll.h>
#include <netinet/tcp.h>
#include <stdexcept>
#include <sys/socket.h>
#include <unistd.h>

namespace civitas::distributed {

namespace {

Json deviceInfoToJson(const compute::DeviceInfo& d) {
  return Json{{"requested_backend", d.requested_backend},
              {"active_backend", d.active_backend},
              {"device_name", d.device_name},
              {"device_index", d.device_index},
              {"compute_capability", d.compute_capability},
              {"cuda_compiled", d.cuda_compiled},
              {"fallback_used", d.fallback_used},
              {"fallback_reason", d.fallback_reason},
              {"environment_abs_tolerance", d.environment_abs_tolerance},
              {"agent_scores_exact", d.agent_scores_exact}};
}

} // namespace

WorkerServer::WorkerServer(std::string bindAddr, int port, std::string backendName, std::string workerName)
    : bindAddr_(std::move(bindAddr)), port_(port), backendName_(std::move(backendName)), name_(std::move(workerName)) {}

WorkerServer::~WorkerServer() { stop(); }

bool WorkerServer::start(std::string* error) {
  if (running_.load()) return true;
  try {
    backend_ = compute::createComputeBackend(backendName_);
  } catch (const std::exception& ex) {
    if (error) *error = ex.what();
    return false;
  }
  listenFd_ = tcpListen(bindAddr_, port_, error);
  if (listenFd_ < 0) return false;
  // Resolve the actual port when port 0 was requested.
  sockaddr_storage ss{};
  socklen_t slen = sizeof(ss);
  if (::getsockname(listenFd_, reinterpret_cast<sockaddr*>(&ss), &slen) == 0) {
    if (ss.ss_family == AF_INET) port_ = ntohs(reinterpret_cast<sockaddr_in*>(&ss)->sin_port);
    else if (ss.ss_family == AF_INET6) port_ = ntohs(reinterpret_cast<sockaddr_in6*>(&ss)->sin6_port);
  }
  running_.store(true);
  thread_ = std::thread([this] { acceptLoop(); });
  return true;
}

void WorkerServer::stop() {
  if (!running_.exchange(false)) {
    if (thread_.joinable()) thread_.join();
    return;
  }
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (activeFd_ >= 0) ::shutdown(activeFd_, SHUT_RDWR);
  }
  if (thread_.joinable()) thread_.join();
  if (listenFd_ >= 0) {
    ::close(listenFd_);
    listenFd_ = -1;
  }
}

void WorkerServer::acceptLoop() {
  while (running_.load()) {
    pollfd pfd{listenFd_, POLLIN, 0};
    const int pr = ::poll(&pfd, 1, 50);
    if (pr <= 0) continue;
    if (!(pfd.revents & POLLIN)) continue;
    sockaddr_storage addr{};
    socklen_t alen = sizeof(addr);
    const int fd = ::accept(listenFd_, reinterpret_cast<sockaddr*>(&addr), &alen);
    if (fd < 0) {
      if (!running_.load()) break;
      if (errno == EINTR) continue;
      continue;
    }
    int one = 1;
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    serveConnection(fd);
    closeSocket(fd);
  }
}

void WorkerServer::serveConnection(int fd) {
  {
    std::lock_guard<std::mutex> lock(mu_);
    activeFd_ = fd;
  }
  while (running_.load()) {
    Json request;
    std::string err;
    if (!recvFrame(fd, request, nullptr, &err)) break;
    Json response = dispatch(request);
    if (!sendFrame(fd, response, nullptr, &err)) break;
    if (request.getString("type") == "shutdown") break;
  }
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (activeFd_ == fd) activeFd_ = -1;
  }
}

Json WorkerServer::dispatch(const Json& request) {
  const std::string type = request.getString("type");
  try {
    if (type == "hello") {
      return Json{{"ok", true},
                  {"type", "hello"},
                  {"protocol", 1},
                  {"worker", name_},
                  {"pid", static_cast<std::int64_t>(::getpid())},
                  {"backend", deviceInfoToJson(backend_->deviceInfo())}};
    }
    if (type == "ping") {
      return Json{{"ok", true}, {"type", "pong"}, {"worker", name_}, {"tasks_served", static_cast<std::int64_t>(tasksServed_.load())}};
    }
    if (type == "shutdown") {
      return Json{{"ok", true}, {"type", "shutdown_ack"}, {"worker", name_}};
    }
    if (type == "env_task") {
      compute::EnvironmentBatch batch;
      std::string err;
      if (!environmentBatchFromJson(request.at("batch"), batch, &err)) {
        return Json{{"ok", false}, {"type", "env_result"}, {"error", err}};
      }
      backend_->environmentUpdate(batch);
      ++tasksServed_;
      return Json{{"ok", true},
                  {"type", "env_result"},
                  {"task_id", request.getString("task_id")},
                  {"batch", environmentBatchToJson(batch)}};
    }
    if (type == "score_task") {
      compute::AgentScoreBatch batch;
      std::string err;
      if (!scoreBatchFromJson(request.at("batch"), batch, &err)) {
        return Json{{"ok", false}, {"type", "score_result"}, {"error", err}};
      }
      compute::AgentScoreResult result = backend_->scoreAgents(batch);
      ++tasksServed_;
      return Json{{"ok", true},
                  {"type", "score_result"},
                  {"task_id", request.getString("task_id")},
                  {"result", scoreResultToJson(result)}};
    }
    return Json{{"ok", false}, {"error", "unknown message type '" + type + "'"}};
  } catch (const std::exception& ex) {
    return Json{{"ok", false}, {"type", type + "_result"}, {"error", ex.what()}};
  }
}

Json WorkerServer::info() const {
  return Json{{"name", name_},
              {"port", port_},
              {"running", running_.load()},
              {"tasks_served", static_cast<std::int64_t>(tasksServed_.load())},
              {"backend", backend_ ? deviceInfoToJson(backend_->deviceInfo()) : Json::object()}};
}

} // namespace civitas::distributed
