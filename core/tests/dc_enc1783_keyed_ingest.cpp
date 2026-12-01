// ENC-1783 — versioned-layout ingest: the KEYED record layout, decoded by applying
// each key's DECLARED encoding generically (specs/2026-12-01-chart-fill/SPEC.md
// D-m; treaty ENC-1758 StreamSchema.keys / record_layout). The bytes are pinned in
// StreamSchema.hpp.
//
// The 3-key schema is treaty's keyed-depth golden (ENC-1758,
// treaty fixtures/dataplane/v1/stream_schema_keyed_depth.json at aa5a4f9), copied
// verbatim below: a test of this repo cannot read a sibling checkout.
//
// What it proves:
//   A. (acceptance) A 1-key and a 3-key schema, each with FULL and with COMPACT
//      (base + step) keys, decode through ONE function with no per-shape code:
//      the same logical records give the same exact key tuples, fields and
//      watermarks whichever form the schema declares. Keys before the base
//      (negative n) decode; full-width int64 keys at the extremes are exact.
//   B. The schema, not the code, decides the bytes: flipping one key's declared
//      form changes the stride and the decoded values of the same bytes
//      (anti-vacuity: a decoder that ignored the declaration would not move).
//   C. The pinned COMPACT arithmetic: int64 wraps (two's complement); float64 is
//      a rounded multiply then a rounded add, never an FMA (a case where the two
//      differ).
//   D. Every treaty consumer rule on keys / recordLayout is enforced, with the
//      rejected golden (two event-time keys) among them; the [x][fields] schema
//      is unchanged.
//   E. Decode refusals: partial records, non-finite field or float64 key, a
//      non-KEYED schema. Unaligned input decodes.
//   F. A KEYED stream registers, but a source.stream@1 that declares no `keys` is
//      refused by name in either order (KEYED bytes are never read as
//      [x][fields]). Binding one WITH `keys` is the per-key merge's test,
//      dc_enc1784_keyed_merge.
#include "dc/commands/CommandProcessor.hpp"
#include "dc/ingest/IngestProcessor.hpp"
#include "dc/manifest/KeyedRecords.hpp"
#include "dc/manifest/ManifestSceneBinding.hpp"
#include "dc/manifest/StreamSchema.hpp"
#include "dc/render/CpuBufferStore.hpp"
#include "dc/scene/ResourceRegistry.hpp"
#include "dc/scene/Scene.hpp"

#include <rapidjson/document.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace {

int g_fail = 0;
void check(bool cond, const std::string& msg) {
  std::printf("  %s: %s\n", cond ? "PASS" : "FAIL", msg.c_str());
  if (!cond) ++g_fail;
}
bool has(const std::string& s, const std::string& needle) {
  return s.find(needle) != std::string::npos;
}

// treaty fixtures/dataplane/v1/stream_schema_keyed_depth.json (ENC-1758), verbatim.
const char* kKeyedDepth = R"JSON({
  "name": "depth",
  "kind": "depth-heatmap",
  "fields": [
    { "name": "size", "dtype": "STREAM_FIELD_DTYPE_FLOAT32" }
  ],
  "live": true,
  "bufferId": 2,
  "keys": [
    {
      "name": "time",
      "dtype": "STREAM_KEY_DTYPE_INT64",
      "kind": "STREAM_KEY_KIND_ORDERED",
      "grid": { "int64Value": "60000000000" },
      "eventTime": true,
      "encoding": {
        "form": "STREAM_KEY_ENCODING_FORM_COMPACT",
        "compact": {
          "base": { "int64Value": "1764460800000000000" },
          "step": { "int64Value": "60000000000" },
          "countDtype": "STREAM_KEY_COUNT_DTYPE_INT32"
        }
      }
    },
    {
      "name": "price",
      "dtype": "STREAM_KEY_DTYPE_FLOAT64",
      "kind": "STREAM_KEY_KIND_ORDERED",
      "grid": { "float64Value": 0.01 },
      "encoding": {}
    },
    {
      "name": "side",
      "dtype": "STREAM_KEY_DTYPE_INT64",
      "kind": "STREAM_KEY_KIND_CATEGORICAL",
      "encoding": { "form": "STREAM_KEY_ENCODING_FORM_FULL" },
      "labels": ["bid", "ask"]
    }
  ],
  "recordLayout": "STREAM_RECORD_LAYOUT_KEYED"
})JSON";

// treaty fixtures/dataplane/v1/stream_schema_two_event_time_keys.json (ENC-1758):
// the rejected golden's rule, two event-time keys.
const char* kTwoEventTime = R"JSON({
  "name": "bad", "fields": [{ "name": "v", "dtype": "STREAM_FIELD_DTYPE_FLOAT32" }],
  "bufferId": 3, "recordLayout": "STREAM_RECORD_LAYOUT_KEYED",
  "keys": [
    { "name": "t1", "dtype": "STREAM_KEY_DTYPE_INT64", "kind": "STREAM_KEY_KIND_ORDERED",
      "eventTime": true, "encoding": {} },
    { "name": "t2", "dtype": "STREAM_KEY_DTYPE_INT64", "kind": "STREAM_KEY_KIND_ORDERED",
      "eventTime": true, "encoding": {} }
  ]
})JSON";

constexpr std::int64_t kBase = 1764460800000000000LL;  // the golden's time base (ns)
constexpr std::int64_t kStep = 60000000000LL;          // one minute (ns)

// ---- schema builders --------------------------------------------------------
std::string timeKey(bool compact) {
  return std::string(R"({"name":"time","dtype":"STREAM_KEY_DTYPE_INT64",)"
                     R"("kind":"STREAM_KEY_KIND_ORDERED","eventTime":true,"encoding":{)") +
         (compact ? R"("form":"STREAM_KEY_ENCODING_FORM_COMPACT",)" : "") +
         R"("compact":{"base":{"int64Value":"1764460800000000000"},)"
         R"("step":{"int64Value":"60000000000"},"countDtype":"STREAM_KEY_COUNT_DTYPE_INT32"}}})";
}
std::string priceKey(bool compact) {
  return std::string(R"({"name":"price","dtype":"STREAM_KEY_DTYPE_FLOAT64",)"
                     R"("kind":"STREAM_KEY_KIND_ORDERED","encoding":{)") +
         (compact ? R"("form":"STREAM_KEY_ENCODING_FORM_COMPACT",)" : "") +
         R"("compact":{"base":{"float64Value":100.5},"step":{"float64Value":0.25},)"
         R"("countDtype":"STREAM_KEY_COUNT_DTYPE_INT32"}}})";
}
std::string sideKey() {
  return R"({"name":"side","dtype":"STREAM_KEY_DTYPE_INT64","kind":"STREAM_KEY_KIND_CATEGORICAL","encoding":{},"labels":["bid","ask"]})";
}
std::string keyedSchema(const std::vector<std::string>& keys,
                        const std::vector<std::string>& fields, std::uint32_t bufferId = 7) {
  std::string s = R"({"name":"s","kind":"k","bufferId":)" + std::to_string(bufferId) +
                  R"(,"recordLayout":"STREAM_RECORD_LAYOUT_KEYED","fields":[)";
  for (std::size_t i = 0; i < fields.size(); ++i)
    s += (i ? "," : "") + std::string(R"({"name":")") + fields[i] +
         R"(","dtype":"STREAM_FIELD_DTYPE_FLOAT32"})";
  s += R"(],"keys":[)";
  for (std::size_t i = 0; i < keys.size(); ++i) s += (i ? "," : "") + keys[i];
  return s + "]}";
}

// ---- a writer for the pinned bytes, written from the header comment alone ----
struct W {
  std::vector<std::uint8_t> b;
  void u(std::uint64_t v, int n) {
    for (int i = 0; i < n; ++i) b.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
  }
  void i64(std::int64_t v) { u(static_cast<std::uint64_t>(v), 8); }
  void i32(std::int32_t v) { u(static_cast<std::uint32_t>(v), 4); }
  void f64(double v) {
    std::uint64_t x;
    std::memcpy(&x, &v, 8);
    u(x, 8);
  }
  void f32(float v) {
    std::uint32_t x;
    std::memcpy(&x, &v, 4);
    u(x, 4);
  }
};

// One logical record of the test streams.
struct Rec {
  std::int32_t tn;    // time step count from kBase (negative = before the base)
  std::int32_t pn;    // price step count from 100.5 by 0.25
  std::int64_t side;  // categorical id
  float size, other;
  std::int64_t wm;
};
const std::vector<Rec> kRecs = {
    {0, 0, 0, 1.5f, -2.0f, 10},
    {-525600, 3, 1, 2.25f, 0.0f, 11},  // a year before the base
    {1000000, -2147483647 - 1, 1, 3.0f, 7.5f, std::numeric_limits<std::int64_t>::max()},
    {17, -4, 0, 0.125f, 1e30f, std::numeric_limits<std::int64_t>::min()},
};
std::int64_t timeOf(const Rec& r) { return kBase + static_cast<std::int64_t>(r.tn) * kStep; }
// Independent of the decoder: every n * 0.25 + 100.5 here is exact in binary64.
double priceOf(const Rec& r) { return 100.5 + static_cast<double>(r.pn) * 0.25; }

bool parse(const std::string& json, dc::StreamSchema& s, std::string* msg = nullptr) {
  auto r = dc::parseStreamSchema(json, s);
  if (msg) *msg = r.message;
  if (!r.ok()) std::printf("    parse: %s\n", r.message.c_str());
  return r.ok();
}

// ---- A + B: one decoder, many schemas ----------------------------------------
void testAcceptance() {
  std::printf("A. 1-key and 3-key schemas, FULL and COMPACT, one code path\n");

  // ---- 1 key: time, full then compact. Fields size, other.
  for (bool compact : {false, true}) {
    dc::StreamSchema s;
    const std::string label = std::string("A1 time ") + (compact ? "COMPACT" : "FULL");
    check(parse(keyedSchema({timeKey(compact)}, {"size", "other"}), s), label + ": parses");
    check(s.keyed() && s.keys.size() == 1 && s.keys[0].compactOffered &&
              s.keys[0].compactOnWire == compact,
          label + ": compact offered; on the wire iff form COMPACT");
    const std::size_t stride = (compact ? 4 : 8) + 2 * 4 + 8;
    check(s.strideBytes() == stride, label + ": stride " + std::to_string(stride));
    W w;
    for (const auto& r : kRecs) {
      compact ? w.i32(r.tn) : w.i64(timeOf(r));
      w.f32(r.size);
      w.f32(r.other);
      w.i64(r.wm);
    }
    dc::KeyedColumns c;
    auto res = dc::decodeKeyedRecords(s, w.b.data(), w.b.size(), c);
    check(res.ok(), label + ": decodes [" + res.message + "]");
    bool ok = c.count == kRecs.size() && c.keys.size() == 1 && c.fields.size() == 2 &&
              c.keys[0].dtype == dc::StreamKey::Dtype::Int64;
    for (std::size_t i = 0; ok && i < kRecs.size(); ++i) {
      ok = c.keys[0].i64[i] == timeOf(kRecs[i]) && c.fields[0][i] == kRecs[i].size &&
           c.fields[1][i] == kRecs[i].other && c.watermark[i] == kRecs[i].wm;
    }
    check(ok, label + ": exact time keys (incl. a year before the base), fields, "
                      "watermarks");
  }

  // ---- 1 key, full-width extremes: an int64 key travels as itself.
  {
    dc::StreamSchema s;
    parse(keyedSchema({R"({"name":"seq","dtype":"STREAM_KEY_DTYPE_INT64","kind":"STREAM_KEY_KIND_ORDERED","encoding":{"form":"STREAM_KEY_ENCODING_FORM_FULL"}})"},
                      {}),
          s);
    W w;
    const std::int64_t vals[] = {std::numeric_limits<std::int64_t>::min(), -1, 0,
                                 std::numeric_limits<std::int64_t>::max()};
    for (auto v : vals) {
      w.i64(v);
      w.i64(5);
    }
    dc::KeyedColumns c;
    bool ok = dc::decodeKeyedRecords(s, w.b.data(), w.b.size(), c).ok() && c.count == 4 &&
              s.strideBytes() == 16 && c.fields.empty();
    for (int i = 0; ok && i < 4; ++i) ok = c.keys[0].i64[i] == vals[i];
    check(ok, "A1 seq FULL: int64 min/-1/0/max exact, no fields (stride 16)");
  }

  // ---- 3 keys: every combination of time/price form; side always FULL.
  for (int combo = 0; combo < 4; ++combo) {
    const bool tc = combo & 1, pc = combo & 2;
    const std::string label = std::string("A3 time ") + (tc ? "COMPACT" : "FULL") +
                              ", price " + (pc ? "COMPACT" : "FULL") + ", side FULL";
    dc::StreamSchema s;
    check(parse(keyedSchema({timeKey(tc), priceKey(pc), sideKey()}, {"size"}), s),
          label + ": parses");
    W w;
    for (const auto& r : kRecs) {
      tc ? w.i32(r.tn) : w.i64(timeOf(r));
      pc ? w.i32(r.pn) : w.f64(priceOf(r));
      w.i64(r.side);
      w.f32(r.size);
      w.i64(r.wm);
    }
    const std::size_t stride = (tc ? 4 : 8) + (pc ? 4 : 8) + 8 + 4 + 8;
    check(s.strideBytes() == stride && w.b.size() == stride * kRecs.size(),
          label + ": stride " + std::to_string(stride));
    dc::KeyedColumns c;
    auto res = dc::decodeKeyedRecords(s, w.b.data(), w.b.size(), c);
    bool ok = res.ok() && c.count == kRecs.size() && c.keys.size() == 3 &&
              c.keys[1].dtype == dc::StreamKey::Dtype::Float64;
    for (std::size_t i = 0; ok && i < kRecs.size(); ++i) {
      const double price = priceOf(kRecs[i]);
      ok = c.keys[0].i64[i] == timeOf(kRecs[i]) &&
           std::memcmp(&c.keys[1].f64[i], &price, 8) == 0 &&
           c.keys[2].i64[i] == kRecs[i].side && c.fields[0][i] == kRecs[i].size &&
           c.watermark[i] == kRecs[i].wm;
    }
    check(ok, label + ": same exact key tuples as every other form [" + res.message + "]");
  }

  // ---- the treaty golden itself (compact time, full price, full side).
  {
    dc::StreamSchema s;
    check(parse(kKeyedDepth, s), "A golden: treaty's keyed-depth golden parses");
    check(s.keys.size() == 3 && s.keys[0].name == "time" && s.keys[0].eventTime &&
              s.keys[0].hasGrid && s.keys[0].grid.i == kStep && s.keys[0].compactOnWire &&
              s.keys[0].compactBase.i == kBase && s.keys[0].compactStep.i == kStep &&
              s.keys[1].name == "price" && s.keys[1].hasGrid && s.keys[1].grid.f == 0.01 &&
              !s.keys[1].compactOffered && !s.keys[1].compactOnWire &&
              s.keys[2].kind == dc::StreamKey::Kind::Categorical &&
              s.keys[2].labels == std::vector<std::string>{"bid", "ask"} &&
              s.fields == std::vector<std::string>{"size"} && s.bufferId == 2 && s.live &&
              s.strideBytes() == 4 + 8 + 8 + 4 + 8,
          "A golden: every key value read; stride 32");
    W w;
    w.i32(-3);
    w.f64(187.25);
    w.i64(1);
    w.f32(400.0f);
    w.i64(99);
    dc::KeyedColumns c;
    check(dc::decodeKeyedRecords(s, w.b.data(), w.b.size(), c).ok() && c.count == 1 &&
              c.keys[0].i64[0] == kBase - 3 * kStep && c.keys[1].f64[0] == 187.25 &&
              c.keys[2].i64[0] == 1 && c.fields[0][0] == 400.0f && c.watermark[0] == 99,
          "A golden: a record decodes (3 minutes before the base)");
  }

  // ---- B: the declaration decides. Same bytes, one key's form flipped.
  {
    dc::StreamSchema full, compact;
    parse(keyedSchema({timeKey(false)}, {"size"}), full);
    parse(keyedSchema({timeKey(true)}, {"size"}), compact);
    check(full.strideBytes() == 20 && compact.strideBytes() == 16,
          "B: flipping the form moves the stride (20 -> 16)");
    W w;  // 80 bytes = 4 FULL records = 5 COMPACT records
    for (int i = 0; i < 4; ++i) {
      w.i64(kBase + i * kStep);
      w.f32(1.0f);
      w.i64(i);
    }
    dc::KeyedColumns a, b;
    const bool okA = dc::decodeKeyedRecords(full, w.b.data(), w.b.size(), a).ok();
    const bool okB = dc::decodeKeyedRecords(compact, w.b.data(), w.b.size(), b).ok();
    check(okA && a.count == 4 && a.keys[0].i64[1] == kBase + kStep,
          "B: FULL reads the FULL bytes as written");
    check(okB && b.count == 5 && b.keys[0].i64[0] != a.keys[0].i64[0],
          "B: the same bytes under COMPACT decode differently (the code follows the "
          "schema, not a hard-wired shape)");
  }
}

// ---- C: pinned arithmetic ----------------------------------------------------
void testArithmetic() {
  std::printf("C. the pinned COMPACT arithmetic\n");
  // FMA would compute 3 * 0.1 + base exactly, then round: -2.7755575615628914e-17.
  // Two rounded operations give exactly 0.
  const double base = -(3.0 * 0.1);
  const double v = dc::decodeCompactFloat64(3, base, 0.1);
  check(v == 0.0, "C: float64 is multiply-then-add, never fused (got " + std::to_string(v) + ")");
  check(std::fma(3.0, 0.1, base) != 0.0, "C: ... and the case does separate FMA from it");
  check(dc::decodeCompactInt64(-1, kBase, kStep) == kBase - kStep, "C: int64 negative n");
  check(dc::decodeCompactInt64(2, std::numeric_limits<std::int64_t>::max(), 1) ==
            std::numeric_limits<std::int64_t>::min() + 1,
        "C: int64 wraps two's complement (defined, not UB)");
  check(dc::decodeCompactInt64(2147483647, 0, 1000) == 2147483647000LL,
        "C: n = INT32_MAX widens before the multiply");
  check(dc::decodeCompactInt64(-2147483647 - 1, 0, 1000) == -2147483648000LL,
        "C: n = INT32_MIN widens before the multiply");
}

// ---- D: schema validation ----------------------------------------------------
void testValidation() {
  std::printf("D. treaty consumer rules on keys / recordLayout\n");
  struct Case {
    const char* what;
    std::string json;
    const char* needle;
  };
  const std::string T = timeKey(false);
  auto one = [&](const std::string& key) { return keyedSchema({key}, {"v"}); };
  const std::vector<Case> cases = {
      {"two event-time keys (treaty's rejected golden)", kTwoEventTime, "at most one"},
      {"keys without KEYED",
       R"({"name":"s","bufferId":1,"keys":[)" + T + "]}", "not STREAM_RECORD_LAYOUT_KEYED"},
      {"KEYED without keys",
       R"({"name":"s","bufferId":1,"recordLayout":"STREAM_RECORD_LAYOUT_KEYED"})", "non-empty"},
      {"KEYED with a timeBasis",
       R"({"name":"s","bufferId":1,"recordLayout":1,"timeBasis":{"periodMs":"60000"},"keys":[)" +
           T + "]}",
       "timeBasis"},
      {"unknown layout", R"({"name":"s","bufferId":1,"recordLayout":"STREAM_RECORD_LAYOUT_V9"})",
       "recordLayout"},
      {"unknown layout number", R"({"name":"s","bufferId":1,"recordLayout":2})", "recordLayout"},
      {"key named x",
       one(R"({"name":"x","dtype":"STREAM_KEY_DTYPE_INT64","kind":"STREAM_KEY_KIND_ORDERED","encoding":{}})"),
       "reserved"},
      {"key repeats a field name",
       one(R"({"name":"v","dtype":"STREAM_KEY_DTYPE_INT64","kind":"STREAM_KEY_KIND_ORDERED","encoding":{}})"),
       "repeats"},
      {"two keys of one name", keyedSchema({T, T}, {"v"}), "repeats"},
      {"dtype unset",
       one(R"({"name":"k","kind":"STREAM_KEY_KIND_ORDERED","encoding":{}})"), "'dtype'"},
      {"dtype UNSPECIFIED",
       one(R"({"name":"k","dtype":"STREAM_KEY_DTYPE_UNSPECIFIED","kind":"STREAM_KEY_KIND_ORDERED","encoding":{}})"),
       "'dtype'"},
      {"kind unknown number",
       one(R"({"name":"k","dtype":1,"kind":7,"encoding":{}})"), "'kind'"},
      {"event time on a FLOAT64 key",
       one(R"({"name":"k","dtype":"STREAM_KEY_DTYPE_FLOAT64","kind":"STREAM_KEY_KIND_ORDERED","eventTime":true,"encoding":{}})"),
       "ORDERED and INT64"},
      {"categorical FLOAT64",
       one(R"({"name":"k","dtype":"STREAM_KEY_DTYPE_FLOAT64","kind":"STREAM_KEY_KIND_CATEGORICAL","encoding":{}})"),
       "CATEGORICAL key is INT64"},
      {"categorical with a grid",
       one(R"({"name":"k","dtype":1,"kind":2,"grid":{"int64Value":"1"},"encoding":{}})"), "no grid"},
      {"labels on an ordered key",
       one(R"({"name":"k","dtype":1,"kind":1,"labels":["a"],"encoding":{}})"), "labels"},
      {"grid on the wrong arm",
       one(R"({"name":"k","dtype":1,"kind":1,"grid":{"float64Value":1.0},"encoding":{}})"),
       "int64Value"},
      {"grid 0", one(R"({"name":"k","dtype":1,"kind":1,"grid":{"int64Value":"0"},"encoding":{}})"),
       "> 0"},
      {"scalar sets both arms",
       one(R"({"name":"k","dtype":1,"kind":1,"grid":{"int64Value":"1","float64Value":1},"encoding":{}})"),
       "oneof"},
      {"encoding absent", one(R"({"name":"k","dtype":1,"kind":1})"), "'encoding'"},
      {"form unknown", one(R"({"name":"k","dtype":1,"kind":1,"encoding":{"form":9}})"), "'form'"},
      {"COMPACT without compact",
       one(R"({"name":"k","dtype":1,"kind":1,"encoding":{"form":"STREAM_KEY_ENCODING_FORM_COMPACT"}})"),
       "without a compact form"},
      {"compact countDtype unset",
       one(R"({"name":"k","dtype":1,"kind":1,"encoding":{"compact":{"base":{"int64Value":"0"},"step":{"int64Value":"1"}}}})"),
       "countDtype"},
      {"compact step absent",
       one(R"({"name":"k","dtype":1,"kind":1,"encoding":{"compact":{"base":{"int64Value":"0"},"countDtype":1}}})"),
       "'step'"},
      {"compact float64 step 0",
       one(R"({"name":"k","dtype":2,"kind":1,"encoding":{"compact":{"base":{"float64Value":0},"step":{"float64Value":0},"countDtype":1}}})"),
       "> 0"},
      {"compact float64 base NaN",
       one(R"({"name":"k","dtype":2,"kind":1,"encoding":{"compact":{"base":{"float64Value":"NaN"},"step":{"float64Value":1},"countDtype":1}}})"),
       "finite"},
      {"compact float64 step Infinity",
       one(R"({"name":"k","dtype":2,"kind":1,"encoding":{"compact":{"base":{"float64Value":0},"step":{"float64Value":"Infinity"},"countDtype":1}}})"),
       "finite"},
      {"unknown key member",
       one(R"({"name":"k","dtype":1,"kind":1,"encoding":{},"unit":"ns"})"), "unknown field 'unit'"},
      {"unknown compact member",
       one(R"({"name":"k","dtype":1,"kind":1,"encoding":{"compact":{"base":{"int64Value":"0"},"step":{"int64Value":"1"},"countDtype":1,"anchor":1}}})"),
       "unknown field 'anchor'"},
  };
  for (const auto& c : cases) {
    dc::StreamSchema s;
    auto r = dc::parseStreamSchema(c.json, s);
    check(!r.ok() && has(r.message, c.needle),
          std::string("D refuses: ") + c.what + " [" + r.message + "]");
  }

  // Positive controls: protojson spellings and forms that ARE valid.
  struct Ok {
    const char* what;
    std::string json;
  };
  const std::vector<Ok> oks = {
      {"proto field names + enum numbers",
       R"({"name":"s","buffer_id":1,"record_layout":1,"keys":[{"name":"k","dtype":1,"kind":1,"event_time":true,"encoding":{"form":2,"compact":{"base":{"int64_value":"-5"},"step":{"int64_value":3},"count_dtype":1}}}]})"},
      {"compact offered but FULL on the wire", keyedSchema({timeKey(false)}, {"v"})},
      {"float64 scalars as strings",
       one(R"({"name":"k","dtype":2,"kind":1,"grid":{"float64Value":"0.5"},"encoding":{"form":2,"compact":{"base":{"float64Value":"-1e3"},"step":{"float64Value":"0.5"},"countDtype":"STREAM_KEY_COUNT_DTYPE_INT32"}}})")},
      {"no event-time key (valid, unfillable)",
       one(R"({"name":"k","dtype":1,"kind":2,"encoding":{}})")},
      {"recordLayout UNSPECIFIED by name, no keys",
       R"({"name":"s","bufferId":1,"recordLayout":"STREAM_RECORD_LAYOUT_UNSPECIFIED"})"},
  };
  for (const auto& o : oks) {
    dc::StreamSchema s;
    std::string msg;
    check(parse(o.json, s, &msg), std::string("D accepts: ") + o.what);
  }
  {
    dc::StreamSchema s;
    parse(R"({"name":"s","buffer_id":1,"record_layout":1,"keys":[{"name":"k","dtype":1,"kind":1,"event_time":true,"encoding":{"form":2,"compact":{"base":{"int64_value":"-5"},"step":{"int64_value":3},"count_dtype":1}}}]})",
          s);
    check(s.keys.size() == 1 && s.keys[0].compactBase.i == -5 && s.keys[0].compactStep.i == 3 &&
              s.keys[0].compactOnWire && s.keys[0].eventTime,
          "D: proto-name spelling reads the same values");
  }

  // Float64 scalars parse to the EXACT double the producer marshalled (review
  // finding: rapidjson's default parse is off by ULPs for long significands, so a
  // COMPACT float64 key would decode differently here than at the producer).
  {
    const double want = 0.07 * 3;  // 0.21000000000000002, Go protojson's spelling
    auto bitsEq = [](double a, double b) { return std::memcmp(&a, &b, 8) == 0; };
    rapidjson::Document fast;
    fast.Parse("0.21000000000000002");
    check(!bitsEq(fast.GetDouble(), want),
          "D control: rapidjson's default parse misreads 0.21000000000000002 (the case "
          "discriminates)");
    for (const char* spelling : {"0.21000000000000002", "\"0.21000000000000002\""}) {
      dc::StreamSchema s;
      parse(one(std::string(R"({"name":"k","dtype":2,"kind":1,"encoding":{"form":2,"compact":{"base":{"float64Value":)") +
                spelling + R"(},"step":{"float64Value":0.01},"countDtype":1}}})"),
            s);
      check(s.keys.size() == 1 && bitsEq(s.keys[0].compactBase.f, want),
            std::string("D: float64 base ") + spelling + " parses bit-exact");
    }
    // A sweep in shortest round-trip form, the form a protojson producer emits.
    std::uint64_t x = 0x9E3779B97F4A7C15ULL;
    int wrong = 0;
    for (int i = 0; i < 2000; ++i) {
      x = x * 6364136223846793005ULL + 1442695040888963407ULL;
      const double v = 1.0 + static_cast<double>(x >> 11) / 9007199254740992.0 * 1e5;
      char buf[40];
      std::snprintf(buf, sizeof buf, "%.17g", v);
      dc::StreamSchema s;
      dc::parseStreamSchema(one(std::string(R"({"name":"k","dtype":2,"kind":1,"grid":{"float64Value":)") +
                                buf + R"(},"encoding":{}})"),
                            s);
      if (s.keys.size() != 1 || !bitsEq(s.keys[0].grid.f, v)) ++wrong;
    }
    check(wrong == 0, "D: 2000 random %.17g float64 grids parse bit-exact (" +
                          std::to_string(wrong) + " wrong)");
  }
  for (const char* lax : {"\".5\"", "\"1.\"", "\"0x1p3\"", "\"inf\"", "\" 1\"", "\"+1\"", "\"01\""}) {
    dc::StreamSchema s;
    auto r = dc::parseStreamSchema(
        one(std::string(R"({"name":"k","dtype":2,"kind":1,"grid":{"float64Value":)") + lax +
            R"(},"encoding":{}})"),
        s);
    check(!r.ok(), std::string("D refuses a float64 string outside JSON number grammar: ") + lax);
  }
  {
    dc::StreamSchema s;
    check(parse(one(R"({"name":"k","dtype":2,"kind":1,"grid":{"float64Value":"5e-324"},"encoding":{}})"), s) &&
              s.keys[0].grid.f > 0,
          "D accepts: a subnormal float64 string (strtod's ERANGE on underflow is not an error)");
  }

  // The [x][fields] layout is untouched.
  {
    dc::StreamSchema s;
    parse(R"({"name":"bars","bufferId":1,"fields":[{"name":"o","dtype":1}],"timeBasis":{"periodMs":"60000"}})",
          s);
    check(!s.keyed() && s.keys.empty() && s.strideBytes() == 8 && s.laneOf("o") == 1 &&
              s.laneOf("x") == -1,
          "D: an unkeyed schema keeps [x][fields] (stride 8, lane of o = 1)");
    dc::KeyedColumns c;
    std::uint8_t b[8] = {};
    auto r = dc::decodeKeyedRecords(s, b, 8, c);
    check(!r.ok() && has(r.message, "not in the KEYED"), "E: a non-KEYED schema is refused");
  }
}

// ---- E: decode refusals, alignment ---------------------------------------------
void testDecodeEdges() {
  std::printf("E. decode refusals and alignment\n");
  dc::StreamSchema s;
  parse(keyedSchema({timeKey(true), priceKey(false), sideKey()}, {"size"}), s);
  auto rec = [](W& w, double price, float size) {
    w.i32(1);
    w.f64(price);
    w.i64(0);
    w.f32(size);
    w.i64(1);
  };
  dc::KeyedColumns c;
  {
    W w;
    rec(w, 1.0, 1.0f);
    auto r = dc::decodeKeyedRecords(s, w.b.data(), w.b.size() - 1, c);
    check(!r.ok() && has(r.message, "not whole KEYED records"), "E: a partial record is refused");
    check(dc::decodeKeyedRecords(s, nullptr, 0, c).ok() && c.count == 0,
          "E: zero bytes is zero records");
  }
  {
    W w;
    rec(w, 1.0, 1.0f);
    rec(w, 2.0, std::numeric_limits<float>::quiet_NaN());
    auto r = dc::decodeKeyedRecords(s, w.b.data(), w.b.size(), c);
    check(!r.ok() && has(r.message, "record 1") && has(r.message, "field 'size'"),
          "E: a NaN field is refused naming record and field [" + r.message + "]");
  }
  {
    W w;
    rec(w, std::numeric_limits<double>::infinity(), 1.0f);
    auto r = dc::decodeKeyedRecords(s, w.b.data(), w.b.size(), c);
    check(!r.ok() && has(r.message, "key 'price'") && has(r.message, "not finite"),
          "E: an infinite float64 key is refused naming it [" + r.message + "]");
  }
  {
    dc::StreamSchema big;
    parse(keyedSchema({R"({"name":"p","dtype":2,"kind":1,"encoding":{"form":2,"compact":{"base":{"float64Value":0},"step":{"float64Value":1e300},"countDtype":1}}})"},
                      {}),
          big);
    W w;
    w.i32(2147483647);
    w.i64(0);
    auto r = dc::decodeKeyedRecords(big, w.b.data(), w.b.size(), c);
    check(!r.ok() && has(r.message, "not finite"),
          "E: a COMPACT float64 that overflows to infinity is refused");
  }
  {
    W w;
    w.b.push_back(0xEE);  // misalign every lane by one byte
    for (const auto& r : kRecs) {
      w.i32(r.tn);
      w.f64(priceOf(r));
      w.i64(r.side);
      w.f32(r.size);
      w.i64(r.wm);
    }
    auto r = dc::decodeKeyedRecords(s, w.b.data() + 1, w.b.size() - 1, c);
    bool ok = r.ok() && c.count == kRecs.size();
    for (std::size_t i = 0; ok && i < kRecs.size(); ++i)
      ok = c.keys[0].i64[i] == timeOf(kRecs[i]) && c.watermark[i] == kRecs[i].wm;
    check(ok, "E: unaligned records decode (no alignment assumed)");
  }
}

// ---- F: binding ----------------------------------------------------------------
struct Host {
  dc::Scene scene;
  dc::ResourceRegistry reg;
  dc::CommandProcessor cp{scene, reg};
  dc::IngestProcessor ingest;
  dc::CpuBufferStore store;
  dc::ManifestSceneBinding mb{cp, scene, store};
  Host() {
    cp.setIngestProcessor(&ingest);
    cp.setBufferBytesChangedHook([this](dc::Id id) {
      const auto* data = ingest.getBufferData(id);
      const auto size = ingest.getBufferSize(id);
      store.setCpuData(id, data && size > 0 ? data : nullptr, data && size > 0 ? size : 0);
    });
  }
};

void testBinding() {
  std::printf("F. a KEYED stream registers; a source with no `keys` is refused by name\n");
  const std::string manifest = R"({"version":"dc-manifest/1","id":"v",
"data":{"sources":[{"id":"d","type":"stream","consume":"append","stream":"depth","fields":["size"]}]},
"scales":[{"id":"sx","type":"linear","domainFrom":{"data":"d","field":"x"},"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"m","type":"line","from":"d","pipeline":"line2d@1",
  "encoding":{"x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"size"}}}],
"fit":[{"type":"fit.lifetime@1","scale":"sy"}],
"follow":{"type":"follow.live@1"}})";
  {
    Host h;
    auto r = h.mb.registerStreamSchema(kKeyedDepth);
    check(r.ok(), "F: the keyed golden registers with no manifest [" + r.message + "]");
    check(h.mb.streamSchema(2) && h.mb.streamSchema(2)->keyed(), "F: ... and is held as KEYED");
    check(h.mb.registerStreamSchema(kKeyedDepth).ok(), "F: a replay of it is a no-op");
    auto l = h.mb.load(manifest);
    check(!l.ok() && has(l.message, "KEYED") && has(l.message, "'d'"),
          "F: a manifest binding it then fails naming the source [" + l.message + "]");
    check(!h.mb.loaded(), "F: ... and nothing was loaded");
  }
  {
    Host h;
    check(h.mb.load(manifest).ok(), "F: the manifest loads with no schema");
    auto r = h.mb.registerStreamSchema(kKeyedDepth);
    check(!r.ok() && has(r.message, "KEYED") && has(r.message, "`keys`"),
          "F: registering the keyed schema under it fails by name [" + r.message + "]");
    check(h.mb.streamSchemaCount() == 0, "F: ... and it is not held");
    // A frame on its buffer id is therefore unregistered: counted, dropped, never
    // read as [x][fields].
    W w;
    w.u(1, 1);
    w.u(2, 4);
    w.u(0, 4);
    w.u(32, 4);
    for (int i = 0; i < 32; ++i) w.b.push_back(0);
    auto f = h.mb.ingestFrame(w.b.data(), w.b.size());
    check(f.result.ok() && f.ingestedRecords == 0 && f.droppedFrames == 1 &&
              h.mb.rowCount("d") == 0,
          "F: a frame on its buffer id is dropped, not misread");
  }
}

}  // namespace

int main() {
  testAcceptance();
  testArithmetic();
  testValidation();
  testDecodeEdges();
  testBinding();
  std::printf("%s (%d failure%s)\n", g_fail ? "FAIL" : "OK", g_fail, g_fail == 1 ? "" : "s");
  return g_fail ? 1 : 0;
}
