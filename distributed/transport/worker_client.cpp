#include "worker_client.hpp"

#include <algorithm>
#include <chrono>
#include <thread>
#include <utility>

namespace civitas::distributed {

WorkerClient::WorkerClient(std::string host, int port, std::string spec, RetryPolicy policy)
    : host_(std::move(host)), port_(port), spec_(std::move(spec)), policy_(policy) {}

WorkerClient::~WorkerClient() { close(); }

void WorkerClient::close() {
  if (fd_ >= 0) {
    closeSocket(fd_);
    fd_ = -1;
  }
}

bool WorkerClient::connect(std::string* error) {
  close();
  fd_ = tcpConnect(host_, port_, error);
  if (fd_ < 0) return false;
  Json req{{"type", "hello"}, {"protocol", 1}};
  Json resp;
  std::string err;
  if (!sendFrame(fd_, req, &bytesSent_, &err) || !recvFrame(fd_, resp, &bytesReceived_, &err)) {
    if (error) *error = err;
    close();
    return false;
  }
  if (!resp.getBool("ok", false) || resp.getString("type") != "hello") {
    if (error) *error = "worker rejected hello: " + resp.getString("error", "unknown error");
    close();
    return false;
  }
  hello_ = resp;
  return true;
}

bool WorkerClient::rpc(const Json& request, Json& response, std::string* error) {
  std::string lastError;
  // Application errors should not be retried; wrap attempt so we can detect.
  const int maxAttempts = std::max(1, policy_.max_attempts);
  for (int attemptNo = 1; attemptNo <= maxAttempts; ++attemptNo) {
    ++stats_.attempts;
    std::string err;
    // Inline one attempt so we can distinguish transport errors from worker
    // application errors (which carry a well-formed error response).
    bool applicationError = false;
    auto runOnce = [&](std::string* outErr) -> bool {
      if (fd_ < 0) {
        if (!connect(outErr)) return false;
      }
      if (!sendFrame(fd_, request, &bytesSent_, outErr)) {
        close();
        return false;
      }
      Json resp;
      if (!recvFrame(fd_, resp, &bytesReceived_, outErr)) {
        close();
        return false;
      }
      if (!resp.getBool("ok", false)) {
        applicationError = true;
        lastError = resp.getString("error", "worker task failed");
        return false;
      }
      response = std::move(resp);
      return true;
    };
    if (runOnce(&err)) return true;
    if (applicationError) {
      ++stats_.failures;
      if (error) *error = lastError;
      return false;
    }
    lastError = err;
    if (attemptNo == maxAttempts) break;
    ++stats_.retries;
    int delay = policy_.initial_backoff_ms;
    for (int i = 1; i < attemptNo; ++i) delay = std::min(2000, delay * 2);
    if (delay > 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(delay));
    }
  }
  ++stats_.failures;
  if (error) *error = lastError;
  return false;
}

} // namespace civitas::distributed
