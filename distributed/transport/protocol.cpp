#include "protocol.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

namespace civitas::distributed {

namespace {

bool sendAll(int fd, const char* data, std::size_t len, std::uint64_t* bytes, std::string* error) {
  std::size_t sent = 0;
  while (sent < len) {
    const ssize_t n = ::send(fd, data + sent, len - sent, MSG_NOSIGNAL);
    if (n < 0) {
      if (errno == EINTR) continue;
      if (error) *error = std::string("socket send failed: ") + std::strerror(errno);
      return false;
    }
    if (n == 0) {
      if (error) *error = "socket closed while sending";
      return false;
    }
    sent += static_cast<std::size_t>(n);
    if (bytes) *bytes += static_cast<std::uint64_t>(n);
  }
  return true;
}

bool recvAll(int fd, char* data, std::size_t len, std::uint64_t* bytes, std::string* error) {
  std::size_t got = 0;
  while (got < len) {
    const ssize_t n = ::recv(fd, data + got, len - got, 0);
    if (n < 0) {
      if (errno == EINTR) continue;
      if (error) *error = std::string("socket receive failed: ") + std::strerror(errno);
      return false;
    }
    if (n == 0) {
      if (error) *error = "socket closed by peer";
      return false;
    }
    got += static_cast<std::size_t>(n);
    if (bytes) *bytes += static_cast<std::uint64_t>(n);
  }
  return true;
}

Json floatArrayJson(const std::vector<float>& v) {
  Json a = Json::array();
  for (float x : v) a.push_back(static_cast<double>(x));
  return a;
}

bool readFloatArray(const Json& j, std::vector<float>& out, std::string* error, const char* name) {
  if (!j.isArray()) {
    if (error) *error = std::string("expected array for ") + name;
    return false;
  }
  out.resize(j.size());
  std::size_t i = 0;
  for (const auto& x : j.asArray()) {
    if (!x.isNumber()) {
      if (error) *error = std::string("expected number in ") + name;
      return false;
    }
    out[i++] = static_cast<float>(x.asDouble());
  }
  return true;
}

Json intArrayJson(const std::vector<std::int32_t>& v) {
  Json a = Json::array();
  for (std::int32_t x : v) a.push_back(static_cast<std::int64_t>(x));
  return a;
}

bool readIntArray(const Json& j, std::vector<std::int32_t>& out, std::string* error, const char* name) {
  if (!j.isArray()) {
    if (error) *error = std::string("expected array for ") + name;
    return false;
  }
  out.resize(j.size());
  std::size_t i = 0;
  for (const auto& x : j.asArray()) {
    if (!x.isNumber()) {
      if (error) *error = std::string("expected number in ") + name;
      return false;
    }
    out[i++] = static_cast<std::int32_t>(x.asInt());
  }
  return true;
}

} // namespace

bool sendFrame(int fd, const Json& message, std::uint64_t* bytesSent, std::string* error) {
  const std::string body = message.dump();
  if (body.size() > kMaxFrameBytes) {
    if (error) *error = "message exceeds maximum frame size";
    return false;
  }
  const std::uint32_t len = static_cast<std::uint32_t>(body.size());
  char header[4] = {static_cast<char>((len >> 24) & 0xff), static_cast<char>((len >> 16) & 0xff),
                    static_cast<char>((len >> 8) & 0xff), static_cast<char>(len & 0xff)};
  if (!sendAll(fd, header, 4, bytesSent, error)) return false;
  return sendAll(fd, body.data(), body.size(), bytesSent, error);
}

bool recvFrame(int fd, Json& message, std::uint64_t* bytesReceived, std::string* error) {
  unsigned char header[4];
  if (!recvAll(fd, reinterpret_cast<char*>(header), 4, bytesReceived, error)) return false;
  const std::uint32_t len = (static_cast<std::uint32_t>(header[0]) << 24) |
                            (static_cast<std::uint32_t>(header[1]) << 16) |
                            (static_cast<std::uint32_t>(header[2]) << 8) | static_cast<std::uint32_t>(header[3]);
  if (len > kMaxFrameBytes) {
    if (error) *error = "frame exceeds maximum allowed size";
    return false;
  }
  std::string body(len, '\0');
  if (len > 0 && !recvAll(fd, body.data(), len, bytesReceived, error)) return false;
  auto parsed = Json::tryParse(body);
  if (!parsed.ok) {
    if (error) *error = "invalid JSON frame: " + parsed.error;
    return false;
  }
  if (!parsed.value.isObject()) {
    if (error) *error = "protocol frame must be a JSON object";
    return false;
  }
  message = std::move(parsed.value);
  return true;
}

void closeSocket(int fd) {
  if (fd >= 0) ::close(fd);
}

int tcpConnect(const std::string& host, int port, std::string* error) {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* res = nullptr;
  const std::string portStr = std::to_string(port);
  const int rc = ::getaddrinfo(host.c_str(), portStr.c_str(), &hints, &res);
  if (rc != 0) {
    if (error) *error = std::string("resolve '") + host + "': " + gai_strerror(rc);
    return -1;
  }
  int fd = -1;
  std::string lastErr = "no addresses";
  for (addrinfo* ai = res; ai; ai = ai->ai_next) {
    fd = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (fd < 0) {
      lastErr = std::strerror(errno);
      continue;
    }
    int one = 1;
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    if (::connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) break;
    lastErr = std::strerror(errno);
    ::close(fd);
    fd = -1;
  }
  ::freeaddrinfo(res);
  if (fd < 0 && error) *error = "connect " + host + ":" + portStr + ": " + lastErr;
  return fd;
}

int tcpListen(const std::string& bindAddr, int port, std::string* error) {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = AI_PASSIVE;
  addrinfo* res = nullptr;
  const std::string portStr = std::to_string(port);
  const char* node = bindAddr.empty() ? nullptr : bindAddr.c_str();
  const int rc = ::getaddrinfo(node, portStr.c_str(), &hints, &res);
  if (rc != 0) {
    if (error) *error = std::string("resolve bind '") + bindAddr + "': " + gai_strerror(rc);
    return -1;
  }
  int fd = -1;
  std::string lastErr = "no addresses";
  for (addrinfo* ai = res; ai; ai = ai->ai_next) {
    fd = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (fd < 0) {
      lastErr = std::strerror(errno);
      continue;
    }
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (::bind(fd, ai->ai_addr, ai->ai_addrlen) == 0 && ::listen(fd, 16) == 0) break;
    lastErr = std::strerror(errno);
    ::close(fd);
    fd = -1;
  }
  ::freeaddrinfo(res);
  if (fd < 0 && error) *error = "listen on " + bindAddr + ":" + portStr + ": " + lastErr;
  return fd;
}

bool parseHostPort(const std::string& spec, std::string& host, int& port, std::string* error) {
  const auto colon = spec.rfind(':');
  if (colon == std::string::npos || colon == 0 || colon + 1 >= spec.size()) {
    if (error) *error = "expected host:port (got '" + spec + "')";
    return false;
  }
  host = spec.substr(0, colon);
  try {
    std::size_t pos = 0;
    const int p = std::stoi(spec.substr(colon + 1), &pos, 10);
    if (pos != spec.size() - colon - 1 || p < 1 || p > 65535) throw std::out_of_range("port");
    port = p;
  } catch (...) {
    if (error) *error = "invalid port in '" + spec + "'";
    return false;
  }
  return true;
}

compute::EnvironmentBatch sliceEnvironmentRows(const compute::EnvironmentBatch& full, std::uint32_t rowBegin,
                                               std::uint32_t rowEnd, std::uint32_t& localOffset) {
  const int cols = full.cols, rows = full.rows;
  const int lo = static_cast<int>(rowBegin) > 0 ? static_cast<int>(rowBegin) - 1 : 0;
  const int hi = static_cast<int>(rowEnd) < rows ? static_cast<int>(rowEnd) + 1 : rows;
  localOffset = static_cast<std::uint32_t>(static_cast<int>(rowBegin) - lo);
  compute::EnvironmentBatch sub;
  sub.cols = cols;
  sub.rows = hi - lo;
  sub.dt_minutes = full.dt_minutes;
  auto slice = [&](const std::vector<float>& src, std::vector<float>& dst) {
    const std::size_t off = static_cast<std::size_t>(lo) * static_cast<std::size_t>(cols);
    const std::size_t n = static_cast<std::size_t>(sub.rows) * static_cast<std::size_t>(cols);
    dst.assign(src.begin() + static_cast<std::ptrdiff_t>(off), src.begin() + static_cast<std::ptrdiff_t>(off + n));
  };
  slice(full.temperature_c, sub.temperature_c);
  slice(full.pollution, sub.pollution);
  slice(full.noise_db, sub.noise_db);
  slice(full.flood_risk, sub.flood_risk);
  slice(full.built_density, sub.built_density);
  slice(full.green_cover, sub.green_cover);
  slice(full.pollution_source, sub.pollution_source);
  slice(full.noise_target_db, sub.noise_target_db);
  slice(full.flood_source, sub.flood_source);
  return sub;
}

void applyEnvironmentSlice(const compute::EnvironmentBatch& sub, compute::EnvironmentBatch& full,
                           std::uint32_t rowBegin, std::uint32_t rowEnd, std::uint32_t localOffset) {
  const int cols = full.cols;
  for (std::uint32_t r = rowBegin; r < rowEnd; ++r) {
    const std::size_t dstOff = static_cast<std::size_t>(r) * static_cast<std::size_t>(cols);
    const std::size_t srcOff = static_cast<std::size_t>(r - rowBegin + localOffset) * static_cast<std::size_t>(cols);
    for (int c = 0; c < cols; ++c) {
      const std::size_t di = dstOff + static_cast<std::size_t>(c);
      const std::size_t si = srcOff + static_cast<std::size_t>(c);
      full.temperature_c[di] = sub.temperature_c[si];
      full.pollution[di] = sub.pollution[si];
      full.noise_db[di] = sub.noise_db[si];
      full.flood_risk[di] = sub.flood_risk[si];
    }
  }
}

compute::AgentScoreBatch sliceScoreRequests(const compute::AgentScoreBatch& full, std::uint32_t begin,
                                            std::uint32_t end) {
  compute::AgentScoreBatch sub;
  sub.request_count = end - begin;
  sub.modes_per_request = full.modes_per_request;
  const std::size_t m = full.modes_per_request;
  const std::size_t off = static_cast<std::size_t>(begin) * m;
  const std::size_t n = static_cast<std::size_t>(sub.request_count) * m;
  auto cut = [&](const std::vector<std::int32_t>& src, std::vector<std::int32_t>& dst) {
    dst.assign(src.begin() + static_cast<std::ptrdiff_t>(off), src.begin() + static_cast<std::ptrdiff_t>(off + n));
  };
  cut(full.time_decimin, sub.time_decimin);
  cut(full.cost_cents, sub.cost_cents);
  cut(full.preference_bp, sub.preference_bp);
  sub.flags.assign(full.flags.begin() + static_cast<std::ptrdiff_t>(off),
                   full.flags.begin() + static_cast<std::ptrdiff_t>(off + n));
  return sub;
}

void applyScoreSlice(const compute::AgentScoreResult& sub, compute::AgentScoreResult& full, std::uint32_t begin,
                     std::uint32_t end) {
  for (std::uint32_t q = begin; q < end; ++q) {
    full.choice[q] = sub.choice[q - begin];
    full.utility[q] = sub.utility[q - begin];
  }
}

Json environmentBatchToJson(const compute::EnvironmentBatch& b) {
  return Json{{"cols", static_cast<std::int64_t>(b.cols)},
              {"rows", static_cast<std::int64_t>(b.rows)},
              {"dt_minutes", static_cast<double>(b.dt_minutes)},
              {"temperature_c", floatArrayJson(b.temperature_c)},
              {"pollution", floatArrayJson(b.pollution)},
              {"noise_db", floatArrayJson(b.noise_db)},
              {"flood_risk", floatArrayJson(b.flood_risk)},
              {"built_density", floatArrayJson(b.built_density)},
              {"green_cover", floatArrayJson(b.green_cover)},
              {"pollution_source", floatArrayJson(b.pollution_source)},
              {"noise_target_db", floatArrayJson(b.noise_target_db)},
              {"flood_source", floatArrayJson(b.flood_source)}};
}

bool environmentBatchFromJson(const Json& j, compute::EnvironmentBatch& b, std::string* error) {
  if (!j.isObject()) {
    if (error) *error = "environment batch must be an object";
    return false;
  }
  b = compute::EnvironmentBatch{};
  b.cols = static_cast<int>(j.getInt("cols", 0));
  b.rows = static_cast<int>(j.getInt("rows", 0));
  b.dt_minutes = static_cast<float>(j.getDouble("dt_minutes", 60.0));
  if (b.cols <= 0 || b.rows <= 0) {
    if (error) *error = "environment batch has non-positive dimensions";
    return false;
  }
  return readFloatArray(j.at("temperature_c"), b.temperature_c, error, "temperature_c") &&
         readFloatArray(j.at("pollution"), b.pollution, error, "pollution") &&
         readFloatArray(j.at("noise_db"), b.noise_db, error, "noise_db") &&
         readFloatArray(j.at("flood_risk"), b.flood_risk, error, "flood_risk") &&
         readFloatArray(j.at("built_density"), b.built_density, error, "built_density") &&
         readFloatArray(j.at("green_cover"), b.green_cover, error, "green_cover") &&
         readFloatArray(j.at("pollution_source"), b.pollution_source, error, "pollution_source") &&
         readFloatArray(j.at("noise_target_db"), b.noise_target_db, error, "noise_target_db") &&
         readFloatArray(j.at("flood_source"), b.flood_source, error, "flood_source");
}

Json scoreBatchToJson(const compute::AgentScoreBatch& b) {
  Json flags = Json::array();
  for (std::uint8_t f : b.flags) flags.push_back(static_cast<std::int64_t>(f));
  return Json{{"request_count", static_cast<std::int64_t>(b.request_count)},
              {"modes_per_request", static_cast<std::int64_t>(b.modes_per_request)},
              {"time_decimin", intArrayJson(b.time_decimin)},
              {"cost_cents", intArrayJson(b.cost_cents)},
              {"preference_bp", intArrayJson(b.preference_bp)},
              {"flags", std::move(flags)}};
}

bool scoreBatchFromJson(const Json& j, compute::AgentScoreBatch& b, std::string* error) {
  if (!j.isObject()) {
    if (error) *error = "agent score batch must be an object";
    return false;
  }
  b = compute::AgentScoreBatch{};
  b.request_count = static_cast<std::uint32_t>(j.getInt("request_count", 0));
  b.modes_per_request = static_cast<std::uint32_t>(j.getInt("modes_per_request", 4));
  if (!readIntArray(j.at("time_decimin"), b.time_decimin, error, "time_decimin") ||
      !readIntArray(j.at("cost_cents"), b.cost_cents, error, "cost_cents") ||
      !readIntArray(j.at("preference_bp"), b.preference_bp, error, "preference_bp"))
    return false;
  const Json& flags = j.at("flags");
  if (!flags.isArray()) {
    if (error) *error = "expected array for flags";
    return false;
  }
  b.flags.resize(flags.size());
  std::size_t i = 0;
  for (const auto& x : flags.asArray()) {
    if (!x.isNumber()) {
      if (error) *error = "expected number in flags";
      return false;
    }
    b.flags[i++] = static_cast<std::uint8_t>(x.asInt());
  }
  const std::size_t rows = static_cast<std::size_t>(b.request_count) * b.modes_per_request;
  if (b.time_decimin.size() != rows || b.cost_cents.size() != rows || b.preference_bp.size() != rows ||
      b.flags.size() != rows) {
    if (error) *error = "agent score batch shape mismatch";
    return false;
  }
  return true;
}

Json scoreResultToJson(const compute::AgentScoreResult& r) {
  return Json{{"choice", intArrayJson(r.choice)}, {"utility", intArrayJson(r.utility)}};
}

bool scoreResultFromJson(const Json& j, compute::AgentScoreResult& r, std::uint32_t requests, std::string* error) {
  if (!j.isObject()) {
    if (error) *error = "agent score result must be an object";
    return false;
  }
  r = compute::AgentScoreResult{};
  if (!readIntArray(j.at("choice"), r.choice, error, "choice") ||
      !readIntArray(j.at("utility"), r.utility, error, "utility"))
    return false;
  if (r.choice.size() != requests || r.utility.size() != requests) {
    if (error) *error = "agent score result size mismatch";
    return false;
  }
  return true;
}

} // namespace civitas::distributed
