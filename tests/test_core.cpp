#include "test_harness.hpp"

#include "engine/core/event_kernel.hpp"
#include "engine/core/hash.hpp"
#include "engine/core/json.hpp"
#include "engine/core/random.hpp"
#include "engine/core/version.hpp"

#include <string>
#include <vector>

using namespace civitas::core;

namespace {

void testJson() {
  auto r = Json::tryParse(R"({"a": 1, "b": [true, null, "x\ny", 2.5e-3], "c": {"d": -7}})");
  CHECK(r.ok);
  CHECK(r.value.isObject());
  CHECK_EQ(r.value.at("a").asInt(), 1);
  CHECK(r.value.at("b").isArray());
  CHECK_EQ(r.value.at("b").size(), 4u);
  CHECK_EQ(r.value.at("b")[0].asBool(), true);
  CHECK(r.value.at("b")[1].isNull());
  CHECK_EQ(r.value.at("b")[2].asString(), std::string("x\ny"));
  CHECK_NEAR(r.value.at("b")[3].asDouble(), 0.0025, 1e-12);
  CHECK_EQ(r.value.at("c").at("d").asInt(), -7);

  // Round-trip of a nested document with exact doubles.
  Json doc = Json::object();
  doc["pi"] = 3.141592653589793;
  doc["tiny"] = 1e-300;
  doc["big"] = 123456789012345.0;
  doc["i64"] = static_cast<std::int64_t>(-9007199254740991LL);
  doc["u64"] = static_cast<std::uint64_t>(18446744073709551615ULL);
  doc["bool"] = true;
  doc["text"] = std::string("quote \" backslash \\ newline \n tab \t unicode \xc3\xa9");
  Json arr = Json::array();
  arr.push_back(1);
  arr.push_back("two");
  arr.push_back(Json::object());
  doc["arr"] = std::move(arr);
  const std::string dumped = doc.dump();
  auto parsed = Json::tryParse(dumped);
  CHECK(parsed.ok);
  CHECK(parsed.value == doc);
  auto pretty = Json::tryParse(doc.dump(2));
  CHECK(pretty.ok);
  CHECK(pretty.value == doc);
  CHECK_EQ(Json::tryParse(dumped).value.at("i64").asInt(), -9007199254740991LL);

  // Invalid documents report useful positions.
  auto bad = Json::tryParse("{\n  \"a\": [1, 2,, 3]\n}");
  CHECK(!bad.ok);
  CHECK(!bad.error.empty());
  CHECK(bad.line >= 1);
  auto truncated = Json::tryParse("[1, 2");
  CHECK(!truncated.ok);
  CHECK_THROWS(Json::parse("{"));
  CHECK(Json::tryParse("42").value.asInt() == 42);

  // Object access helpers.
  Json obj = Json{{"s", "text"}, {"n", 5}, {"d", 1.5}, {"b", true}};
  CHECK_EQ(obj.getString("s"), std::string("text"));
  CHECK_EQ(obj.getString("missing", "fallback"), std::string("fallback"));
  CHECK_EQ(obj.getInt("n"), 5);
  CHECK_EQ(obj.getInt("missing", 9), 9);
  CHECK_NEAR(obj.getDouble("d"), 1.5, 1e-12);
  CHECK_EQ(obj.getBool("b"), true);
  CHECK(obj.contains("n"));
  CHECK(!obj.contains("zzz"));
}

void testHash() {
  CHECK_EQ(sha256(""), std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
  CHECK_EQ(sha256("abc"), std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
  CHECK_EQ(sha256("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
           std::string("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
  CHECK_EQ(sha256("abc").size(), 64u);
  CHECK_EQ(fnv1a64("hello"), fnv1a64("hello"));
  CHECK(fnv1a64("hello") != fnv1a64("hellp"));
  std::uint64_t state = 12345;
  const std::uint64_t a = splitmix64(state);
  const std::uint64_t b = splitmix64(state);
  CHECK(a != b);
  CHECK_EQ(hashCombine(1, 2), hashCombine(1, 2));
  CHECK(hashCombine(1, 2) != hashCombine(2, 1));
}

void testEventKernel() {
  EventKernel k;
  std::vector<std::string> order;
  const auto e1 = k.schedule(10, 5, "a", Json::object(), "test");
  const auto e2 = k.schedule(10, 5, "b", Json::object(), "test");
  const auto e3 = k.schedule(10, 1, "c", Json::object(), "test");
  const auto e4 = k.schedule(5, 9, "d", Json::object(), "test");
  const auto e5 = k.schedule(10, 5, "cancelled", Json::object(), "test");
  CHECK(e1 < e2);
  CHECK(k.pending() == 5u);
  CHECK(k.cancel(e5));
  CHECK(!k.cancel(e5));
  CHECK(!k.isPending(e5));
  CHECK_EQ(k.nextTime(), 5);

  SimTime t = -1;
  auto handler = [&](const Event& e) {
    order.push_back(e.type);
    if (e.type == "a") {
      // Scheduling at the current time during a handler joins the same batch
      // and runs after already-queued events of equal priority.
      k.schedule(10, 5, "late", Json::object(), "handler");
    }
  };
  CHECK_EQ(k.processNextBatch(handler, &t), 1u);
  CHECK_EQ(t, 5);
  CHECK_EQ(k.processNextBatch(handler, &t), 4u); // c, a, b, late
  CHECK_EQ(t, 10);
  const std::vector<std::string> expected = {"d", "c", "a", "b", "late"};
  CHECK(order == expected);
  CHECK(k.empty());
  CHECK_EQ(k.totalProcessed(), 5u);
  CHECK_EQ(k.totalCancelled(), 1u);
  CHECK_EQ(k.totalScheduled(), 6u);
  // Nothing is pending, so the kernel reports its current time (10 after the
  // last batch) as the "next" time.
  CHECK_EQ(k.nextTime(), 10);

  // Batching stops at the earliest scheduled time only.
  EventKernel k2;
  for (int i = 0; i < 20; ++i) k2.schedule(100 + i, 0, "ev", Json::object(), "test");
  SimTime t2 = 0;
  std::size_t processed = 0;
  int batches = 0;
  while (!k2.empty()) {
    processed += k2.processNextBatch([](const Event&) {}, &t2);
    ++batches;
  }
  CHECK_EQ(processed, 20u);
  CHECK_EQ(batches, 20);

  // Serialization preserves pending events, sequences and counters.
  EventKernel k3;
  k3.schedule(7, 2, "x", Json{{"v", 1}}, "s");
  k3.schedule(8, 1, "y", Json::object(), "s");
  Event ev;
  CHECK(k3.popNext(ev));
  Json saved = k3.toJson();
  EventKernel k4;
  k4.fromJson(saved);
  CHECK_EQ(k4.pending(), 1u);
  CHECK_EQ(k4.totalProcessed(), 1u);
  std::vector<std::string> types;
  k4.processNextBatch([&](const Event& e) { types.push_back(e.type); });
  CHECK(types == std::vector<std::string>{"y"});
}

void testRng() {
  RngStreams a(1234), b(1234);
  CHECK_EQ(a.rootSeed(), 1234u);
  CHECK(a.deriveSeed("environment") != a.deriveSeed("economy"));
  CHECK_EQ(a.deriveSeed("environment"), b.deriveSeed("environment"));

  std::vector<std::uint64_t> va, vb;
  for (int i = 0; i < 8; ++i) va.push_back(a.stream("mobility").nextU64());
  for (int i = 0; i < 8; ++i) vb.push_back(b.stream("mobility").nextU64());
  CHECK(va == vb);
  CHECK(a.stream("mobility").state() == b.stream("mobility").state());

  // Streams are independent: consuming another stream does not shift this one.
  RngStreams c(1234);
  for (int i = 0; i < 5; ++i) c.stream("economy").nextU64();
  RngStreams cFresh(1234);
  CHECK_EQ(c.stream("mobility").nextU64(), cFresh.stream("mobility").nextU64());

  // Different roots produce different sequences.
  RngStreams d(1235);
  CHECK(d.stream("mobility").nextU64() != RngStreams(1234).stream("mobility").nextU64());

  // Uniform / range / normal properties and bounds.
  RngStreams dist(99);
  Rng& r = dist.stream("dist");
  double sum = 0.0;
  int zeros = 0;
  for (int i = 0; i < 2000; ++i) {
    const double u = r.uniform01();
    CHECK(u >= 0.0 && u < 1.0);
    sum += u;
    const std::int64_t k = r.rangeInt(2, 5);
    CHECK(k >= 2 && k <= 5);
    if (k == 2) ++zeros;
  }
  CHECK(sum > 900.0 && sum < 1100.0);
  CHECK(zeros > 300);

  // Serialization round-trip.
  Json st = a.toJson();
  auto parsed = Json::tryParse(st.dump());
  CHECK(parsed.ok);
  RngStreams restored;
  restored.fromJson(parsed.value);
  CHECK_EQ(restored.rootSeed(), 1234u);
  for (int i = 0; i < 4; ++i) {
    CHECK_EQ(restored.stream("mobility").nextU64(), a.stream("mobility").nextU64());
  }
  // Serialization carries every stream: an untouched stream still matches.
  CHECK_EQ(restored.stream("economy").nextU64(), a.stream("economy").nextU64());

  // Seed material is accepted as hex or decimal in JSON.
  Json rngJson = Rng(7).toJson();
  auto p2 = Json::tryParse(rngJson.dump());
  CHECK(p2.ok);
  Rng r7 = Rng::fromJson(p2.value);
  CHECK(r7.state() == Rng(7).state());
}

} // namespace

int main() {
  testJson();
  testHash();
  testEventKernel();
  testRng();
  return test::summary("core");
}
