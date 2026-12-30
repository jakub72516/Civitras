#include "json.hpp"

#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <sstream>

namespace civitas::core {

namespace {
[[noreturn]] void fail(const std::string& what) { throw JsonError(what); }

std::string escapeString(std::string_view s) {
  std::string out;
  out.reserve(s.size() + 2);
  out.push_back('"');
  for (unsigned char c : s) {
    switch (c) {
    case '"': out += "\\\""; break;
    case '\\': out += "\\\\"; break;
    case '\b': out += "\\b"; break;
    case '\f': out += "\\f"; break;
    case '\n': out += "\\n"; break;
    case '\r': out += "\\r"; break;
    case '\t': out += "\\t"; break;
    default:
      if (c < 0x20) {
        static const char* hex = "0123456789abcdef";
        out += "\\u00";
        out.push_back(hex[(c >> 4) & 0xF]);
        out.push_back(hex[c & 0xF]);
      } else {
        out.push_back(static_cast<char>(c));
      }
    }
  }
  out.push_back('"');
  return out;
}

std::string formatDouble(double v) {
  if (std::isnan(v) || std::isinf(v)) fail("non-finite number cannot be serialized");
  if (v == 0.0) return "0.0";
  char buf[64];
  auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), v, std::chars_format::general,
                                 std::numeric_limits<double>::max_digits10);
  if (ec != std::errc()) fail("number formatting failed");
  std::string s(buf, ptr);
  // Ensure a parsed token is still a double when it has no decimal/exponent.
  if (s.find('.') == std::string::npos && s.find('e') == std::string::npos && s.find('E') == std::string::npos)
    s += ".0";
  return s;
}

class Parser {
public:
  explicit Parser(std::string_view text) : text_(text) {}

  Json parse() {
    skipWs();
    Json v = parseValue(0);
    skipWs();
    if (pos_ != text_.size()) error("unexpected trailing characters");
    return v;
  }

  int line = 1;
  int column = 1;

  struct Failure {
    std::string message;
    int line;
    int column;
  };

private:
  std::string_view text_;
  std::size_t pos_ = 0;
  int line_ = 1;
  int column_ = 1;

  [[noreturn]] void error(const std::string& message) { throw Failure{message, line_, column_}; }
  char peek() const { return pos_ < text_.size() ? text_[pos_] : '\0'; }
  char get() {
    char c = peek();
    if (c == '\0') return c;
    ++pos_;
    if (c == '\n') {
      ++line_;
      column_ = 1;
    } else {
      ++column_;
    }
    return c;
  }
  bool consume(char c) {
    if (peek() == c) {
      get();
      return true;
    }
    return false;
  }
  void skipWs() {
    while (true) {
      char c = peek();
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n') get();
      else break;
    }
  }
  void expect(char c) {
    skipWs();
    if (!consume(c)) error(std::string("expected '") + c + "'");
  }
  static void appendUtf8(std::string& out, unsigned cp) {
    if (cp <= 0x7F) out.push_back(static_cast<char>(cp));
    else if (cp <= 0x7FF) {
      out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
      out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
      out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
  }
  unsigned parseHex4() {
    unsigned v = 0;
    for (int i = 0; i < 4; ++i) {
      char c = get();
      v <<= 4;
      if (c >= '0' && c <= '9') v |= static_cast<unsigned>(c - '0');
      else if (c >= 'a' && c <= 'f') v |= static_cast<unsigned>(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') v |= static_cast<unsigned>(c - 'A' + 10);
      else error("invalid unicode escape");
    }
    return v;
  }
  std::string parseString() {
    expect('"');
    std::string out;
    while (true) {
      char c = get();
      if (c == '\0') error("unterminated string");
      if (c == '"') break;
      if (static_cast<unsigned char>(c) < 0x20) error("unescaped control character in string");
      if (c == '\\') {
        char e = get();
        switch (e) {
        case '"': out.push_back('"'); break;
        case '\\': out.push_back('\\'); break;
        case '/': out.push_back('/'); break;
        case 'b': out.push_back('\b'); break;
        case 'f': out.push_back('\f'); break;
        case 'n': out.push_back('\n'); break;
        case 'r': out.push_back('\r'); break;
        case 't': out.push_back('\t'); break;
        case 'u': {
          unsigned cp = parseHex4();
          if (cp >= 0xD800 && cp <= 0xDBFF) {
            if (get() != '\\' || get() != 'u') error("invalid low surrogate");
            unsigned lo = parseHex4();
            if (lo < 0xDC00 || lo > 0xDFFF) error("invalid low surrogate");
            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
          } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
            error("unexpected low surrogate");
          }
          appendUtf8(out, cp);
          break;
        }
        default: error("invalid escape sequence");
        }
      } else {
        out.push_back(c);
      }
    }
    return out;
  }
  Json parseNumber() {
    std::size_t start = pos_;
    if (peek() == '-') get();
    if (peek() == '0') {
      get();
      if (peek() >= '0' && peek() <= '9') error("leading zeros are not allowed");
    } else {
      if (peek() < '1' || peek() > '9') error("invalid number");
      while (peek() >= '0' && peek() <= '9') get();
    }
    bool isFloat = false;
    if (peek() == '.') {
      isFloat = true;
      get();
      if (peek() < '0' || peek() > '9') error("digits required after decimal point");
      while (peek() >= '0' && peek() <= '9') get();
    }
    if (peek() == 'e' || peek() == 'E') {
      isFloat = true;
      get();
      if (peek() == '+' || peek() == '-') get();
      if (peek() < '0' || peek() > '9') error("digits required in exponent");
      while (peek() >= '0' && peek() <= '9') get();
    }
    std::string token(text_.substr(start, pos_ - start));
    if (!isFloat) {
      std::int64_t iv = 0;
      auto [ptr, ec] = std::from_chars(token.data(), token.data() + token.size(), iv);
      if (ec == std::errc() && ptr == token.data() + token.size()) return Json(iv);
    }
    char* end = nullptr;
    double dv = std::strtod(token.c_str(), &end);
    if (end != token.c_str() + token.size() || !std::isfinite(dv)) error("number out of range");
    return Json(dv);
  }
  Json parseValue(int depth) {
    if (depth > 256) error("nesting too deep");
    skipWs();
    char c = peek();
    if (c == '"') return Json(parseString());
    if (c == '{') {
      get();
      Json::Object obj;
      skipWs();
      if (consume('}')) return Json(std::move(obj));
      while (true) {
        skipWs();
        if (peek() != '"') error("expected string key");
        std::string key = parseString();
        expect(':');
        Json value = parseValue(depth + 1);
        obj.insert_or_assign(std::move(key), std::move(value));
        skipWs();
        if (consume(',')) continue;
        if (consume('}')) break;
        error("expected ',' or '}'");
      }
      return Json(std::move(obj));
    }
    if (c == '[') {
      get();
      Json::Array arr;
      skipWs();
      if (consume(']')) return Json(std::move(arr));
      while (true) {
        arr.push_back(parseValue(depth + 1));
        skipWs();
        if (consume(',')) continue;
        if (consume(']')) break;
        error("expected ',' or ']'");
      }
      return Json(std::move(arr));
    }
    if (c == 't') {
      for (char ch : std::string_view("true")) {
        if (get() != ch) error("invalid literal");
      }
      return Json(true);
    }
    if (c == 'f') {
      for (char ch : std::string_view("false")) {
        if (get() != ch) error("invalid literal");
      }
      return Json(false);
    }
    if (c == 'n') {
      for (char ch : std::string_view("null")) {
        if (get() != ch) error("invalid literal");
      }
      return Json(nullptr);
    }
    if (c == '-' || (c >= '0' && c <= '9')) return parseNumber();
    error("unexpected character");
  }
};

} // namespace

Json::Json(std::uint64_t v) {
  // Integers that fit int64 stay exact; larger ones fall back to double, the
  // same representation the parser picks for oversized integers, so dump and
  // re-parse round-trip consistently.
  if (v <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
    data_ = static_cast<std::int64_t>(v);
  else
    data_ = static_cast<double>(v);
}

Json Json::parse(std::string_view text) {
  try {
    Parser p(text);
    Json v = p.parse();
    return v;
  } catch (const Parser::Failure& f) {
    throw JsonError(f.message + " at line " + std::to_string(f.line) + ", column " + std::to_string(f.column));
  }
}

Json::ParseResult Json::tryParse(std::string_view text) {
  ParseResult r;
  try {
    Parser p(text);
    r.value = p.parse();
    r.ok = true;
  } catch (const Parser::Failure& f) {
    r.error = f.message;
    r.line = f.line;
    r.column = f.column;
  }
  return r;
}

bool Json::asBool() const {
  if (!isBool()) fail("JSON value is not a boolean");
  return std::get<bool>(data_);
}
std::int64_t Json::asInt() const {
  if (!isInt()) fail("JSON value is not an integer");
  return std::get<std::int64_t>(data_);
}
double Json::asDouble() const {
  if (isDouble()) return std::get<double>(data_);
  if (isInt()) return static_cast<double>(std::get<std::int64_t>(data_));
  fail("JSON value is not a number");
}
const std::string& Json::asString() const {
  if (!isString()) fail("JSON value is not a string");
  return std::get<std::string>(data_);
}
const Json::Array& Json::asArray() const {
  if (!isArray()) fail("JSON value is not an array");
  return std::get<Array>(data_);
}
Json::Array& Json::asArray() {
  if (!isArray()) fail("JSON value is not an array");
  return std::get<Array>(data_);
}
const Json::Object& Json::asObject() const {
  if (!isObject()) fail("JSON value is not an object");
  return std::get<Object>(data_);
}
Json::Object& Json::asObject() {
  if (!isObject()) fail("JSON value is not an object");
  return std::get<Object>(data_);
}
const Json& Json::at(std::string_view key) const {
  if (!isObject()) fail("JSON value is not an object");
  auto it = asObject().find(std::string(key));
  if (it == asObject().end()) fail("missing JSON key '" + std::string(key) + "'");
  return it->second;
}
Json& Json::operator[](const std::string& key) {
  if (isNull()) data_ = Object{};
  if (!isObject()) fail("JSON value is not an object");
  return std::get<Object>(data_)[key];
}
const Json& Json::at(std::size_t index) const {
  const auto& a = asArray();
  if (index >= a.size()) fail("JSON array index out of range");
  return a[index];
}
Json& Json::operator[](std::size_t index) {
  auto& a = asArray();
  if (index >= a.size()) fail("JSON array index out of range");
  return a[index];
}
void Json::push_back(Json value) {
  if (isNull()) data_ = Array{};
  asArray().push_back(std::move(value));
}
std::size_t Json::size() const {
  if (isObject()) return asObject().size();
  if (isArray()) return asArray().size();
  if (isString()) return asString().size();
  return 0;
}
bool Json::empty() const { return size() == 0; }

std::string Json::getString(std::string_view key, std::string_view fallback) const {
  if (!contains(key)) return std::string(fallback);
  return at(key).asString();
}
std::int64_t Json::getInt(std::string_view key, std::int64_t fallback) const {
  if (!contains(key)) return fallback;
  const auto& v = at(key);
  if (v.isInt()) return v.asInt();
  if (v.isDouble()) return static_cast<std::int64_t>(v.asDouble());
  fail("JSON key '" + std::string(key) + "' is not an integer");
}
double Json::getDouble(std::string_view key, double fallback) const {
  if (!contains(key)) return fallback;
  return at(key).asDouble();
}
bool Json::getBool(std::string_view key, bool fallback) const {
  if (!contains(key)) return fallback;
  return at(key).asBool();
}

void Json::dumpTo(std::string& out, int indent, int depth) const {
  switch (data_.index()) {
  case 0: out += "null"; break;
  case 1: out += std::get<bool>(data_) ? "true" : "false"; break;
  case 2: out += std::to_string(std::get<std::int64_t>(data_)); break;
  case 3: out += formatDouble(std::get<double>(data_)); break;
  case 4: out += escapeString(std::get<std::string>(data_)); break;
  case 5: {
    const auto& a = std::get<Array>(data_);
    if (a.empty()) {
      out += "[]";
      break;
    }
    out.push_back('[');
    for (std::size_t i = 0; i < a.size(); ++i) {
      if (i) out.push_back(',');
      if (indent >= 0) {
        out.push_back('\n');
        out.append(static_cast<std::size_t>((depth + 1) * indent), ' ');
      }
      a[i].dumpTo(out, indent, depth + 1);
    }
    if (indent >= 0) {
      out.push_back('\n');
      out.append(static_cast<std::size_t>(depth * indent), ' ');
    }
    out.push_back(']');
    break;
  }
  case 6: {
    const auto& o = std::get<Object>(data_);
    if (o.empty()) {
      out += "{}";
      break;
    }
    out.push_back('{');
    bool first = true;
    for (const auto& [k, v] : o) {
      if (!first) out.push_back(',');
      first = false;
      if (indent >= 0) {
        out.push_back('\n');
        out.append(static_cast<std::size_t>((depth + 1) * indent), ' ');
      }
      out += escapeString(k);
      out.push_back(':');
      if (indent >= 0) out.push_back(' ');
      v.dumpTo(out, indent, depth + 1);
    }
    if (indent >= 0) {
      out.push_back('\n');
      out.append(static_cast<std::size_t>(depth * indent), ' ');
    }
    out.push_back('}');
    break;
  }
  default: fail("invalid JSON state");
  }
}

std::string Json::dump(int indent) const {
  std::string out;
  dumpTo(out, indent, 0);
  return out;
}

std::string Json::firstDifference(const Json& a, const Json& b, const std::string& path) {
  if (a.isObject() && b.isObject()) {
    const auto& ao = a.asObject();
    const auto& bo = b.asObject();
    for (const auto& [k, v] : ao) {
      std::string child = path + "/" + k;
      auto it = bo.find(k);
      if (it == bo.end()) return child + " (missing in right)";
      std::string d = firstDifference(v, it->second, child);
      if (!d.empty()) return d;
    }
    for (const auto& [k, v] : bo) {
      if (!ao.count(k)) return path + "/" + k + " (missing in left)";
    }
    return "";
  }
  if (a.isArray() && b.isArray()) {
    const auto& aa = a.asArray();
    const auto& ba = b.asArray();
    if (aa.size() != ba.size()) return path + " (array length " + std::to_string(aa.size()) + " != " + std::to_string(ba.size()) + ")";
    for (std::size_t i = 0; i < aa.size(); ++i) {
      std::string d = firstDifference(aa[i], ba[i], path + "/" + std::to_string(i));
      if (!d.empty()) return d;
    }
    return "";
  }
  if (a.isNumber() && b.isNumber()) {
    if (a.asDouble() == b.asDouble()) return "";
    return path + " (" + a.dump() + " != " + b.dump() + ")";
  }
  if (a != b) return path + " (" + a.dump() + " != " + b.dump() + ")";
  return "";
}

} // namespace civitas::core
