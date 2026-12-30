// Civitas deterministic JSON value, parser and canonical writer.
// No exceptions escape the public parser API: parse() returns a ParseResult.
#pragma once

#include <cstdint>
#include <initializer_list>
#include <map>
#include <utility>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace civitas::core {

class JsonError : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

struct JsonParseResult;

class Json {
public:
  using Array = std::vector<Json>;
  using Object = std::map<std::string, Json>;
  using ParseResult = JsonParseResult;

  Json() : data_(nullptr) {}
  Json(std::nullptr_t) : data_(nullptr) {}
  Json(bool v) : data_(v) {}
  Json(int v) : data_(static_cast<std::int64_t>(v)) {}
  Json(std::int64_t v) : data_(v) {}
  Json(std::uint64_t v);
  Json(double v) : data_(v) {}
  Json(const char* v) : data_(std::string(v)) {}
  Json(std::string v) : data_(std::move(v)) {}
  Json(Array v) : data_(std::move(v)) {}
  Json(Object v) : data_(std::move(v)) {}
  // Object literal helper: Json{{"key", value}, ...}
  Json(std::initializer_list<std::pair<std::string, Json>> init) : data_(Object{}) {
    Object obj;
    for (const auto& [k, v] : init) obj[k] = v;
    data_ = std::move(obj);
  }

  static Json object() { return Json(Object{}); }
  static Json array() { return Json(Array{}); }
  static Json array(std::initializer_list<Json> init) { return Json(Array(init)); }
  static Json parse(std::string_view text);

  static ParseResult tryParse(std::string_view text);

  bool isNull() const { return std::holds_alternative<std::nullptr_t>(data_); }
  bool isBool() const { return std::holds_alternative<bool>(data_); }
  bool isInt() const { return std::holds_alternative<std::int64_t>(data_); }
  bool isDouble() const { return std::holds_alternative<double>(data_); }
  bool isNumber() const { return isInt() || isDouble(); }
  bool isString() const { return std::holds_alternative<std::string>(data_); }
  bool isArray() const { return std::holds_alternative<Array>(data_); }
  bool isObject() const { return std::holds_alternative<Object>(data_); }

  bool asBool() const;
  std::int64_t asInt() const;
  double asDouble() const;
  const std::string& asString() const;
  const Array& asArray() const;
  Array& asArray();
  const Object& asObject() const;
  Object& asObject();

  bool contains(std::string_view key) const { return isObject() && asObject().count(std::string(key)) > 0; }
  const Json& at(std::string_view key) const;
  Json& operator[](const std::string& key);
  Json& operator[](const char* key) { return (*this)[std::string(key)]; }
  const Json& operator[](std::string_view key) const { return at(key); }
  const Json& at(std::size_t index) const;
  Json& operator[](std::size_t index);
  const Json& operator[](std::size_t index) const { return at(index); }
  // Integer-literal convenience overloads: without them `j[0]` is ambiguous
  // because 0 is both a null pointer constant (const char* overload) and an
  // integral conversion (size_t overload).
  Json& operator[](int index) { return (*this)[static_cast<std::size_t>(index)]; }
  const Json& operator[](int index) const { return at(static_cast<std::size_t>(index)); }
  void push_back(Json value);

  std::size_t size() const;
  bool empty() const;

  // Calls fn(key, value) for objects, fn(index, value) for arrays.
  template <typename Fn> void forEach(Fn&& fn) const {
    if (isObject()) {
      for (const auto& [k, v] : asObject()) fn(k, v);
    } else if (isArray()) {
      const auto& a = asArray();
      for (std::size_t i = 0; i < a.size(); ++i) fn(i, a[i]);
    }
  }

  // String typed getters used by project/scenario loaders.
  std::string getString(std::string_view key, std::string_view fallback = "") const;
  std::int64_t getInt(std::string_view key, std::int64_t fallback = 0) const;
  double getDouble(std::string_view key, double fallback = 0.0) const;
  bool getBool(std::string_view key, bool fallback = false) const;

  std::string dump(int indent = -1) const;
  bool operator==(const Json& other) const { return data_ == other.data_; }
  bool operator!=(const Json& other) const { return !(*this == other); }

  // Returns the first differing JSON path (RFC 6901-like) between a and b.
  static std::string firstDifference(const Json& a, const Json& b, const std::string& path = "");

private:
  void dumpTo(std::string& out, int indent, int depth) const;

  std::variant<std::nullptr_t, bool, std::int64_t, double, std::string, Array, Object> data_;
};

struct JsonParseResult {
  bool ok = false;
  Json value;
  std::string error;
  int line = 1;
  int column = 1;
};

} // namespace civitas::core
