// Minimal dependency-free test harness used by the Civitas test suite.
// Each test binary returns non-zero when any check fails.
#pragma once

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <string>
#include <unistd.h>

namespace test {

inline int gChecks = 0;
inline int gFailures = 0;

inline void reportFailure(const char* file, int line, const std::string& message) {
  ++gFailures;
  std::cerr << "FAIL " << file << ":" << line << ": " << message << "\n";
}

inline void check(bool condition, const char* expr, const char* file, int line) {
  ++gChecks;
  if (!condition) reportFailure(file, line, std::string("check failed: ") + expr);
}

template <typename A, typename B>
inline void checkEq(const A& a, const B& b, const char* aStr, const char* bStr, const char* file, int line) {
  ++gChecks;
  if (!(a == b)) {
    std::ostringstream ss;
    ss << aStr << " == " << bStr << " (got " << a << " vs " << b << ")";
    reportFailure(file, line, ss.str());
  }
}

template <typename A, typename B>
inline void checkNear(const A& a, const B& b, double tolerance, const char* aStr, const char* bStr, const char* file,
                      int line) {
  ++gChecks;
  const double diff = std::fabs(static_cast<double>(a) - static_cast<double>(b));
  if (!(diff <= tolerance)) {
    std::ostringstream ss;
    ss << aStr << " ~= " << bStr << " within " << tolerance << " (got " << a << " vs " << b << ", diff " << diff << ")";
    reportFailure(file, line, ss.str());
  }
}

template <typename Fn> inline void checkThrows(Fn&& fn, const char* expr, const char* file, int line) {
  ++gChecks;
  bool threw = false;
  try {
    fn();
  } catch (...) {
    threw = true;
  }
  if (!threw) reportFailure(file, line, std::string("expected exception from: ") + expr);
}

inline int summary(const char* suite) {
  if (gFailures == 0) {
    std::cout << "PASS " << suite << " (" << gChecks << " checks)\n";
    return 0;
  }
  std::cerr << "FAILED " << suite << ": " << gFailures << " of " << gChecks << " checks failed\n";
  return 1;
}

// Unique temporary directory removed on destruction.
class TempDir {
public:
  explicit TempDir(const std::string& label) {
    path_ = std::filesystem::temp_directory_path() /
            ("civitas-test-" + label + "-" + std::to_string(static_cast<long long>(::getpid())));
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
    std::filesystem::create_directories(path_, ec);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;
  const std::filesystem::path& path() const { return path_; }
  std::string str() const { return path_.string(); }
  std::string sub(const std::string& name) const { return (path_ / name).string(); }

private:
  std::filesystem::path path_;
};

} // namespace test

#define CHECK(cond) ::test::check((cond), #cond, __FILE__, __LINE__)
#define CHECK_EQ(a, b) ::test::checkEq((a), (b), #a, #b, __FILE__, __LINE__)
#define CHECK_NEAR(a, b, tol) ::test::checkNear((a), (b), (tol), #a, #b, __FILE__, __LINE__)
#define CHECK_THROWS(expr) ::test::checkThrows([&]() { expr; }, #expr, __FILE__, __LINE__)
