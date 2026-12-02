// ENC-1784 — the per-key merge: one value per key, the HIGHER WATERMARK wins
// (specs/2026-12-01-chart-fill/SPEC.md D-g, D-h). Live frames and region replies
// are the same data: both merge per key, judged by watermark, never by arrival
// order. No close flag, no lock: an old key takes a later record whose watermark
// is higher.
//
// What it proves:
//   A. (acceptance) A lower-watermark record arriving LATER does not replace a
//      higher one — in a later call, in the same call, and from a region. An
//      equal-watermark overlap is harmless (identical values: nothing moves; and
//      the held value stays). A higher watermark replaces, also for an old key.
//   B. Live and region interleave: a region before, between and after live keys
//      lands sorted by key tuple; a region below the held watermark changes
//      nothing; live after a region is judged the same way. Every step's store
//      bytes equal ONE full build over the binding's columns.
//   C. Order independence over a 3-key schema (treaty's keyed-depth golden):
//      the same records in many shuffled orders, cut into random live / region
//      calls, give byte-identical columns equal to a reference model (per key,
//      the highest watermark). Anti-vacuity: an arrival-order-wins model
//      disagrees with the result on that data, so the data can see the rule.
//   D. Key columns (option B, ws #251 D-m): COMPACT in effect -> the exact step
//      count; FULL -> the value narrowed to f32; the manifest's keyForm picks
//      among the forms the schema declares; off-grid values and |n| > 2^24 are
//      refused whole; -0.0 and +0.0 are one key.
//   E. Binding rules, each refused by name with nothing changed.
//   F. The independent review's two findings, as regressions: a call carrying
//      both layouts whose [x][fields] rewrite re-loads the manifest, and a
//      redeclare of keys after the stream's schema was displaced.
#include "dc/commands/CommandProcessor.hpp"
#include "dc/ingest/IngestProcessor.hpp"
#include "dc/manifest/KeyedRecords.hpp"
#include "dc/manifest/Manifest.hpp"
#include "dc/manifest/ManifestSceneBinding.hpp"
#include "dc/manifest/StreamSchema.hpp"
#include "dc/render/CpuBufferStore.hpp"
#include "dc/scene/ResourceRegistry.hpp"
#include "dc/scene/Scene.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <random>
#include <string>
#include <tuple>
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

// Little-endian record writer.
struct W {
  std::vector<std::uint8_t> b;
  void u(std::uint64_t v, int n) {
    for (int i = 0; i < n; ++i) b.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
  }
  void i64(std::int64_t v) { u(static_cast<std::uint64_t>(v), 8); }
  void i32(std::int32_t v) { u(static_cast<std::uint32_t>(v), 4); }
  void f32(float f) {
    std::uint32_t x;
    std::memcpy(&x, &f, 4);
    u(x, 4);
  }
  void f64(double d) {
    std::uint64_t x;
    std::memcpy(&x, &d, 8);
    u(x, 8);
  }
};
// One 13-byte-header append frame around `payload`.
std::vector<std::uint8_t> frame(std::uint32_t bufferId, const std::vector<std::uint8_t>& p) {
  W w;
  w.u(1, 1);
  w.u(bufferId, 4);
  w.u(0, 4);
  w.u(p.size(), 4);
  w.b.insert(w.b.end(), p.begin(), p.end());
  return w.b;
}

std::vector<float> column(const Host& h, const char* src, const char* col) {
  const auto id = h.mb.manifest()->columnBufferId(src, col);
  if (!id) return {};
  const auto cs = h.mb.columnSource();
  const std::size_t n = cs.size(*id) / 4;
  std::vector<float> out(n);
  if (n) std::memcpy(out.data(), cs.data(*id), 4 * n);
  return out;
}

// The store equals ONE full build over the binding's columns.
std::string sameAsFullBuild(const Host& h) {
  dc::Manifest ref;
  if (!ref.load(h.mb.manifestJson()).ok()) return "reference load";
  if (!ref.build(h.mb.columnSource(), dc::ManifestSceneBinding::kIdBase + 16).ok())
    return "reference build";
  for (const auto& cm : ref.compiledMarks()) {
    const dc::Id id = cm.result.geometry.vertexBufferId;
    const auto size = h.store.getCpuDataSize(id);
    if (size != cm.result.bytes.size()) return cm.id + ": size differs from the full build";
    if (size && std::memcmp(h.store.getCpuData(id), cm.result.bytes.data(), size) != 0)
      return cm.id + ": bytes differ from the full build";
  }
  return "";
}

// ---- the 1-key stream: t (int64, FULL on the wire, compact offered: 1000 + 10n)
std::string schema1(bool live) {
  return std::string(R"JSON({"name":"s1","fields":[{"name":"v","dtype":"STREAM_FIELD_DTYPE_FLOAT32"}],
 "live":)JSON") + (live ? "true" : "false") + R"JSON(,"bufferId":7,"recordLayout":"STREAM_RECORD_LAYOUT_KEYED",
 "keys":[{"name":"t","dtype":"STREAM_KEY_DTYPE_INT64","kind":"STREAM_KEY_KIND_ORDERED",
   "encoding":{"compact":{"base":{"int64Value":"1000"},"step":{"int64Value":"10"},
     "countDtype":"STREAM_KEY_COUNT_DTYPE_INT32"}}}]})JSON";
}
const std::string kS1 = schema1(true);

// Y fit: fit.lifetime@1 (a rewrite must refold it) or fit.fixed@1. Byte-for-byte
// comparison with a full build after a region BEFORE the head is made under
// fit.fixed@1 only, as ENC-1717 does: under fit.lifetime@1 that differs from a
// full build on the [x][fields] layout too (measured at 0ca5acb; LIMITATIONS.md
// DC-L-1784 item 5), so it is not this merge's to prove.
const char* kLifetime = R"({"type":"fit.lifetime@1","scale":"sy"})";
const char* kFixed = R"({"type":"fit.fixed@1","scale":"sy","min":0,"max":20})";
// `follow`: the stream is live (a live stream needs a follow policy). A full
// build has no view input, so the byte-for-byte checks use a non-live stream:
// with follow.live@1 the [x][fields] layout differs from a full build too
// (measured at 0ca5acb).
std::string m1(const std::string& keyForm, const char* fit = kLifetime, bool follow = true) {
  return R"({"version":"dc-manifest/1","id":"v1",
"data":{"sources":[{"id":"d","type":"stream","stream":"s1","keys":["t"],"fields":["v"],
  "consume":"latestPerBucket")" +
         (keyForm.empty() ? std::string() : R"(,"keyForm":{"t":")" + keyForm + R"("})") +
         R"(}]},
"scales":[{"id":"sx","type":"linear","domainFrom":{"data":"d","field":"t"},"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"m","type":"line","from":"d","pipeline":"line2d@1",
  "encoding":{"x":{"scale":"sx","field":"t"},"y":{"scale":"sy","field":"v"}}}],
"fit":[)" + std::string(fit) + "]" +
         (follow ? R"(,"follow":{"type":"follow.live@1"})" : "") + "}";
}

struct R1 {
  std::int64_t t;
  float v;
  std::int64_t wm;
};
std::vector<std::uint8_t> recs1(const std::vector<R1>& rs) {
  W w;
  for (const auto& r : rs) {
    w.i64(r.t);
    w.f32(r.v);
    w.i64(r.wm);
  }
  return w.b;
}
dc::ManifestSceneBinding::FrameResult live1(Host& h, const std::vector<R1>& rs) {
  const auto f = frame(7, recs1(rs));
  return h.mb.ingestFrame(f.data(), f.size());
}
dc::ManifestSceneBinding::RegionResult region1(Host& h, const std::vector<R1>& rs) {
  const auto p = recs1(rs);
  return h.mb.ingestRegion("s1", {}, p.data(), p.size());
}
bool setup1(Host& h, const std::string& keyForm = "compact", const char* fit = kLifetime,
            bool live = true) {
  return h.mb.registerStreamSchema(schema1(live)).ok() &&
         h.mb.load(m1(keyForm, fit, live)).ok();
}
// t column as step counts (t = 1000 + 10 n), v column.
std::string state1(const Host& h) {
  const auto t = column(h, "d", "t"), v = column(h, "d", "v");
  std::string s;
  for (std::size_t i = 0; i < t.size() && i < v.size(); ++i) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%s%g:%g", i ? " " : "", t[i], v[i]);
    s += buf;
  }
  return s;
}

void testAcceptance() {
  std::printf("A. the higher watermark wins; arrival order never does\n");
  Host h;
  check(setup1(h), "1-key schema + keyed manifest load");
  auto f = live1(h, {{1010, 1.f, 10}});
  check(f.result.ok() && f.ingestedRecords == 1 && state1(h) == "1:1",
        "a first record lands [" + f.result.message + "] " + state1(h));
  f = live1(h, {{1010, 2.f, 7}});
  check(f.result.ok() && state1(h) == "1:1",
        "ACCEPTANCE: a lower watermark arriving later does not replace the higher one: " +
            state1(h));
  f = live1(h, {{1010, 1.f, 10}});
  check(f.result.ok() && state1(h) == "1:1" && h.mb.rowCount("d") == 1,
        "ACCEPTANCE: an equal-watermark overlap of the same value is harmless (one row): " +
            state1(h));
  f = live1(h, {{1010, 9.f, 10}});
  check(f.result.ok() && state1(h) == "1:1",
        "an equal watermark with another value keeps the held value: " + state1(h));
  f = live1(h, {{1010, 3.f, 11}});
  check(f.result.ok() && state1(h) == "1:3",
        "a higher watermark replaces (no lock on an old key): " + state1(h));
  // In ONE call: the later, lower record loses; the later, higher one wins.
  f = live1(h, {{1020, 4.f, 20}, {1020, 5.f, 15}, {1030, 1.f, 1}, {1030, 2.f, 2}});
  check(f.result.ok() && f.ingestedRecords == 4 && state1(h) == "1:3 2:4 3:2",
        "within one call: per key the higher watermark, whatever the order: " + state1(h));
  // A region is just more data: below the held watermark it changes nothing.
  auto r = region1(h, {{1020, 8.f, 19}, {1030, 8.f, 2}});
  check(r.result.ok() && r.replacedRows == 0 && state1(h) == "1:3 2:4 3:2",
        "ACCEPTANCE: a region with a lower / equal watermark replaces nothing [" +
            r.result.message + "] " + state1(h));
  r = region1(h, {{1020, 6.f, 21}});
  check(r.result.ok() && r.replacedRows == 1 && r.firstChangedRow == 1 &&
            state1(h) == "1:3 2:6 3:2",
        "a region with a higher watermark replaces that key: " + state1(h));
  // And live after the region is judged the same way.
  f = live1(h, {{1020, 7.f, 20}});
  check(f.result.ok() && state1(h) == "1:3 2:6 3:2",
        "live below the region's watermark does not undo the region: " + state1(h));
  const std::string fb = sameAsFullBuild(h);
  check(fb.empty(), "store bytes equal one full build " + fb);
}

void testInterleave() {
  std::printf("B. live and region interleave by key tuple\n");
  Host h;
  check(setup1(h, "compact", kFixed, /*live=*/false), "load (not live: full-build checks)");
  check(live1(h, {{1100, 1.f, 1}, {1110, 1.f, 1}, {1120, 1.f, 1}}).result.ok(), "live 10..12");
  std::string fb = sameAsFullBuild(h);
  check(fb.empty(), "after a live tail append: full-build equal " + fb);
  auto r = region1(h, {{1000, 2.f, 1}, {1010, 2.f, 1}});
  check(r.result.ok() && r.firstChangedRow == 0 && state1(h) == "0:2 1:2 10:1 11:1 12:1",
        "a region before the head lands first [" + r.result.message + "] " + state1(h));
  fb = sameAsFullBuild(h);
  check(fb.empty(), "... full-build equal " + fb);
  r = region1(h, {{1050, 3.f, 1}, {1110, 9.f, 0}});
  check(r.result.ok() && r.replacedRows == 0 && r.firstChangedRow == 2 &&
            state1(h) == "0:2 1:2 5:3 10:1 11:1 12:1",
        "a region into the gap interleaves; its lower-watermark key is ignored: " +
            state1(h));
  auto f = live1(h, {{1080, 4.f, 1}, {1200, 4.f, 1}});
  check(f.result.ok() && state1(h) == "0:2 1:2 5:3 8:4 10:1 11:1 12:1 20:4",
        "a live frame with a key between held ones stays sorted: " + state1(h));
  fb = sameAsFullBuild(h);
  check(fb.empty(), "... full-build equal " + fb);
  r = region1(h, {});
  check(r.result.ok() && r.ingestedRecords == 0 && h.mb.rowCount("d") == 8,
        "an empty region deletes nothing");
}

// ---- C: the 3-key golden ------------------------------------------------------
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

std::string mDepth(const std::string& keyForm) {
  return R"({"version":"dc-manifest/1","id":"vd",
"data":{"sources":[{"id":"d","type":"stream","stream":"depth","keys":["time","price","side"],
  "fields":["size"],"consume":"latestPerBucket")" +
         keyForm + R"(}]},
"scales":[{"id":"sx","type":"linear","domainFrom":{"data":"d","field":"time"},"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"m","type":"line","from":"d","pipeline":"line2d@1",
  "encoding":{"x":{"scale":"sx","field":"time"},"y":{"scale":"sy","field":"size"}}}],
"fit":[{"type":"fit.fixed@1","scale":"sy","min":0,"max":2000}],
"follow":{"type":"follow.live@1"}})";
}

struct RD {
  std::int32_t n;  // time step count
  double price;
  std::int64_t side;
  float size;
  std::int64_t wm;
};
std::vector<std::uint8_t> recsD(const std::vector<RD>& rs) {
  W w;
  for (const auto& r : rs) {
    w.i32(r.n);
    w.f64(r.price);
    w.i64(r.side);
    w.f32(r.size);
    w.i64(r.wm);
  }
  return w.b;
}
using DKey = std::tuple<std::int32_t, double, std::int64_t>;
DKey keyOf(const RD& r) { return {r.n, r.price == 0.0 ? 0.0 : r.price, r.side}; }

std::string stateD(const Host& h) {
  const auto t = column(h, "d", "time"), p = column(h, "d", "price"),
             s = column(h, "d", "side"), z = column(h, "d", "size");
  std::string out;
  for (std::size_t i = 0; i < t.size(); ++i) {
    char buf[96];
    std::snprintf(buf, sizeof buf, "%g/%.9g/%g=%.9g;", t[i], p[i], s[i], z[i]);
    out += buf;
  }
  return out;
}
// A reference model: per key, the record with the highest watermark (keys
// unique per watermark here). `arrival`: the BROKEN rule, the last one wins.
std::string modelD(const std::vector<RD>& rs, bool arrival) {
  std::map<DKey, RD> m;
  for (const auto& r : rs) {
    auto it = m.find(keyOf(r));
    if (it == m.end() || arrival || r.wm > it->second.wm) m[keyOf(r)] = r;
  }
  std::string out;
  for (const auto& [k, r] : m) {
    char buf[96];
    std::snprintf(buf, sizeof buf, "%g/%.9g/%g=%.9g;", static_cast<float>(r.n),
                  static_cast<float>(r.price),  // the winner's own bits (-0 stays -0)
                  static_cast<float>(r.side), r.size);
    out += buf;
  }
  return out;
}

void testOrderIndependence() {
  std::printf("C. 3 keys: shuffled orders and live/region cuts give one merged state\n");
  std::mt19937 rng(1784);
  std::vector<RD> pool;
  std::vector<std::int64_t> usedWm;
  // 48 keys (some before the base: n < 0; -0.0 and +0.0 prices) with 1..6
  // versions each, at distinct watermarks; plus exact duplicates (equal
  // watermark, same value), which must be harmless.
  for (int k = 0; k < 48; ++k) {
    const std::int32_t n = static_cast<std::int32_t>(k % 8) - 3;
    const double price = (k % 6 == 0) ? (k % 12 == 0 ? -0.0 : 0.0) : 100.0 + 0.01 * (k / 8);
    const std::int64_t side = k % 2;
    const int versions = 1 + static_cast<int>(rng() % 6);
    // Watermarks unique across the whole pool: -0.0 / +0.0 fold two generated
    // keys into one, and the reference model then must not meet a tie.
    std::vector<std::int64_t> wms;
    while (static_cast<int>(wms.size()) < versions) {
      const std::int64_t w = static_cast<std::int64_t>(rng() % 100000) - 50000;
      if (std::find(usedWm.begin(), usedWm.end(), w) == usedWm.end()) {
        usedWm.push_back(w);
        wms.push_back(w);
      }
    }
    for (auto w : wms) {
      RD r{n, price, side, static_cast<float>(rng() % 10000) / 7.f, w};
      pool.push_back(r);
      if (rng() % 4 == 0) pool.push_back(r);  // an identical overlap
    }
  }
  // k = 0 and k = 24 share (n, side) and spell price -0.0 / +0.0 differently
  // only by k % 12: the model folds them onto one key (keyOf), as the merge must.
  const std::string want = modelD(pool, false);
  std::string first;
  bool allEqual = true, arrivalDiffers = false, fullBuild = true;
  for (int trial = 0; trial < 24; ++trial) {
    std::vector<RD> order = pool;
    std::shuffle(order.begin(), order.end(), rng);
    if (modelD(order, true) != want) arrivalDiffers = true;
    Host h;
    if (!h.mb.registerStreamSchema(kKeyedDepth).ok() || !h.mb.load(mDepth("")).ok()) {
      check(false, "C: load");
      return;
    }
    std::size_t at = 0;
    while (at < order.size()) {
      const std::size_t len = 1 + rng() % 17;
      std::vector<RD> chunk(order.begin() + at,
                            order.begin() + std::min(order.size(), at + len));
      at += chunk.size();
      const auto p = recsD(chunk);
      bool ok;
      if (rng() % 2) {
        const auto f = frame(2, p);
        ok = h.mb.ingestFrame(f.data(), f.size()).result.ok();
      } else {
        ok = h.mb.ingestRegion("depth", {}, p.data(), p.size()).result.ok();
      }
      if (!ok) {
        check(false, "C: an ingest was refused");
        return;
      }
    }
    const std::string got = stateD(h);
    if (trial == 0) first = got;
    if (got != want || got != first) allEqual = false;
    if (!sameAsFullBuild(h).empty()) fullBuild = false;
  }
  check(allEqual, "C: 24 orders x random live/region cuts: every merged state equals the "
                  "highest-watermark reference model, byte for byte");
  check(fullBuild, "C: ... and every store equals one full build");
  check(arrivalDiffers,
        "C: anti-vacuity: an arrival-order-wins merge disagrees with the reference on "
        "this data (the data can see the rule)");
  check(want.find("=") != std::string::npos && pool.size() > 48,
        "C: the pool is non-trivial (" + std::to_string(pool.size()) + " records)");
  {
    // The -0.0 / +0.0 fold, directly: the two spellings are one key.
    Host h;
    h.mb.registerStreamSchema(kKeyedDepth);
    h.mb.load(mDepth(""));
    const auto p = recsD({{0, -0.0, 0, 1.f, 5}, {0, 0.0, 0, 2.f, 6}});
    h.mb.ingestRegion("depth", {}, p.data(), p.size());
    check(h.mb.rowCount("d") == 1 && column(h, "d", "size") == std::vector<float>{2.f},
          "C: -0.0 and +0.0 are one key (the higher watermark's value)");
  }
}

// ---- D: key columns ------------------------------------------------------------
void testColumns() {
  std::printf("D. key columns: exact step count when compact is in effect, else the value\n");
  {
    Host h;
    check(setup1(h, ""), "FULL on the wire, no preference");
    live1(h, {{1010, 1.f, 1}});
    check(column(h, "d", "t") == std::vector<float>{1010.f},
          "no preference, FULL on the wire: the column holds the value");
  }
  {
    Host h;
    check(setup1(h, "compact"), "keyForm compact over a FULL wire (compact offered)");
    auto f = live1(h, {{990, 1.f, 1}, {1010, 1.f, 1}});
    check(f.result.ok() && column(h, "d", "t") == std::vector<float>{-1.f, 1.f},
          "the column holds the exact step count, before the base too");
    f = live1(h, {{1015, 1.f, 1}});
    check(!f.result.ok() && has(f.result.message, "'t'") &&
              has(f.result.message, "base + n * step") && h.mb.rowCount("d") == 2,
          "an off-grid value is refused whole, naming the key [" + f.result.message + "]");
    f = live1(h, {{1000 + 10 * ((1 << 24) + 1), 1.f, 1}});
    check(!f.result.ok() && has(f.result.message, "2^24") && h.mb.rowCount("d") == 2,
          "a step count not exact in f32 is refused [" + f.result.message + "]");
    f = live1(h, {{1000 + 10 * (1 << 24), 1.f, 1}});
    check(f.result.ok() && column(h, "d", "t").back() == 16777216.f,
          "|n| = 2^24 is exact and lands");
  }
  {
    Host h;
    check(h.mb.registerStreamSchema(kKeyedDepth).ok() && h.mb.load(mDepth("")).ok(),
          "golden: time COMPACT on the wire");
    const auto p = recsD({{5, 100.25, 1, 3.f, 1}});
    h.mb.ingestRegion("depth", {}, p.data(), p.size());
    check(column(h, "d", "time") == std::vector<float>{5.f} &&
              column(h, "d", "price") == std::vector<float>{100.25f} &&
              column(h, "d", "side") == std::vector<float>{1.f},
          "COMPACT on the wire: the step count; FULL keys: their values");
    Host g;
    check(g.mb.registerStreamSchema(kKeyedDepth).ok() &&
              g.mb.load(mDepth(R"(,"keyForm":{"time":"full"})")).ok(),
          "keyForm full over a COMPACT wire");
    g.mb.ingestRegion("depth", {}, p.data(), p.size());
    // ENC-1838: the event-time key's full value is held from the first value
    // seen (base + 5 * step), in grid steps — no longer narrowed to f32.
    const auto p2 = recsD({{7, 100.25, 1, 3.f, 1}});
    g.mb.ingestRegion("depth", {}, p2.data(), p2.size());
    check(column(g, "d", "time") == std::vector<float>{0.f, 2.f},
          "keyForm full: grid steps from the first value seen (ENC-1838, DC-L-1838)");
  }
}

// ---- E: binding rules ------------------------------------------------------------
void testBinding() {
  std::printf("E. binding rules\n");
  {
    Host h;
    auto r = h.mb.load(R"({"version":"dc-manifest/1","id":"x",
"data":{"sources":[{"id":"d","type":"stream","stream":"s1","keys":["t"],"fields":["v"],
  "consume":"append"}]},"marks":[]})");
    check(!r.ok() && has(r.message, "latestPerBucket"),
          "a keyed source with consume 'append' is refused [" + r.message + "]");
    r = h.mb.load(R"({"version":"dc-manifest/1","id":"x",
"data":{"sources":[{"id":"d","type":"stream","stream":"s1","keys":["t"],"fields":["v"],
  "consume":"latestPerBucket","keyForm":{"q":"full"}}]},"marks":[]})");
    check(!r.ok() && has(r.message, "'q'"), "keyForm naming no listed key is refused [" +
                                                 r.message + "]");
    r = h.mb.load(R"({"version":"dc-manifest/1","id":"x",
"data":{"sources":[{"id":"d","type":"stream","stream":"s1","keys":["v"],"fields":["v"],
  "consume":"latestPerBucket"}]},"marks":[]})");
    check(!r.ok() && has(r.message, "'v'"), "a name both a key and a field is refused [" +
                                                 r.message + "]");
  }
  {
    Host h;
    h.mb.registerStreamSchema(kS1);
    std::string m = m1("");
    m.replace(m.find(R"("keys":["t"])"), 12, R"("keys":["t","zz"])");
    auto r = h.mb.load(m);
    check(!r.ok() && has(r.message, "'zz'") && has(r.message, "t"),
          "a key the schema does not carry is refused, listing its keys [" + r.message + "]");
  }
  {
    Host h;
    h.mb.registerStreamSchema(kKeyedDepth);
    auto r = h.mb.load(mDepth(R"(,"keyForm":{"price":"compact"})"));
    check(!r.ok() && has(r.message, "'price'") && has(r.message, "never invents"),
          "keyForm compact for a key with no declared compact form is refused [" +
              r.message + "]");
  }
  {
    Host h;
    // keys on an [x][fields] stream.
    h.mb.registerStreamSchema(R"({"name":"s1","fields":[{"name":"v","dtype":
      "STREAM_FIELD_DTYPE_FLOAT32"}],"bufferId":9})");
    auto r = h.mb.load(m1("", kLifetime, false));
    check(!r.ok() && has(r.message, "[x][fields]"),
          "a keyed source on an [x][fields] stream is refused [" + r.message + "]");
  }
  {
    Host h;
    check(setup1(h), "load");
    live1(h, {{1010, 1.f, 1}});
    std::string s2 = kS1;
    s2.replace(s2.find("\"1000\""), 6, "\"2000\"");
    auto r = h.mb.registerStreamSchema(s2);
    check(!r.ok() && has(r.message, "redeclares its keys") && h.mb.rowCount("d") == 1 &&
              h.mb.streamSchemaByName("s1") &&
              h.mb.streamSchemaByName("s1")->keys[0].compactBase.i == 1000,
          "a schema redeclaring the keys under held rows is refused [" + r.message + "]");
    check(h.mb.registerStreamSchema(kS1).ok(), "re-registering the same schema is a no-op");
  }
}


// ---- F: review findings (ENC-1784) -------------------------------------------------
// F1. One ingestFrame call carrying BOTH layouts, where the [x][fields] source's
//     latestPerBucket rewrite re-loads the manifest before the keyed merge runs:
//     the keyed sources are re-resolved by id (ASan caught a use-after-free here).
// F2. Displacing a stream's schema (another schema on its buffer id) and then
//     re-registering it with other keys is refused while keyed rows are held.
const char* kBars = R"JSON({"name":"bars","fields":[{"name":"o","dtype":"STREAM_FIELD_DTYPE_FLOAT32"}],"bufferId":9})JSON";
const char* kMixed = R"({"version":"dc-manifest/1","id":"mixed",
"data":{"sources":[{"id":"b","type":"stream","stream":"bars","fields":["o"],"consume":"latestPerBucket"},
 {"id":"d","type":"stream","stream":"s1","keys":["t"],"fields":["v"],"consume":"latestPerBucket",
  "keyForm":{"t":"compact"}}]},
"scales":[{"id":"sx","type":"linear","domainFrom":{"data":"d","field":"t"},"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"m","type":"line","from":"d","pipeline":"line2d@1",
  "encoding":{"x":{"scale":"sx","field":"t"},"y":{"scale":"sy","field":"v"}}},
  {"id":"m2","type":"line","from":"b","pipeline":"line2d@1",
  "encoding":{"x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"o"}}}],
"fit":[{"type":"fit.fixed@1","scale":"sy","min":0,"max":20}]})";

void testReviewFindings() {
  std::printf("F. review findings: mixed-layout call; displaced-schema redeclare\n");
  {
    Host h;
    check(h.mb.registerStreamSchema(schema1(false)).ok() &&
              h.mb.registerStreamSchema(kBars).ok() && h.mb.load(kMixed).ok(),
          "F1: a manifest with an [x][fields] and a keyed source loads");
    auto call = [&](float x, float o, std::int64_t t, float v, std::int64_t wm) {
      W b;
      b.f32(x);
      b.f32(o);
      auto all = frame(9, b.b);
      const auto k = frame(7, recs1({{t, v, wm}}));
      all.insert(all.end(), k.begin(), k.end());
      return h.mb.ingestFrame(all.data(), all.size());
    };
    auto f = call(1.f, 1.f, 1010, 1.f, 1);
    check(f.result.ok() && f.ingestedRecords == 2, "F1: both layouts in one call");
    f = call(1.f, 2.f, 1020, 2.f, 1);  // the bar rewrite re-loads the manifest first
    check(f.result.ok() && f.ingestedRecords == 2 && h.mb.rowCount("b") == 1 &&
              state1(h) == "1:1 2:2",
          "F1: a bar rewrite (manifest re-load) then a keyed insert, one call: " + state1(h));
    f = call(1.f, 3.f, 1010, 5.f, 9);
    check(f.result.ok() && state1(h) == "1:5 2:2" &&
              column(h, "b", "o") == std::vector<float>{3.f},
          "F1: ... and a keyed rewrite after a bar rewrite: " + state1(h));
    const std::string fb = sameAsFullBuild(h);
    check(fb.empty(), "F1: store equals one full build " + fb);
  }
  {
    Host h;
    check(setup1(h, "compact", kFixed, false), "F2: load");
    live1(h, {{1010, 1.f, 1}});
    std::string s2 = schema1(false);
    s2.replace(s2.find("\"1000\""), 6, "\"2000\"");
    s2.replace(s2.find("\"bufferId\":7"), 12, "\"bufferId\":8");
    // Displace s1 from buffer id 7 with an unrelated [x][fields] schema.
    auto d = h.mb.registerStreamSchema(R"({"name":"other","fields":[{"name":"q","dtype":
      "STREAM_FIELD_DTYPE_FLOAT32"}],"bufferId":7})");
    check(d.ok() && !h.mb.streamSchemaByName("s1"), "F2: another schema displaces s1");
    auto r = h.mb.registerStreamSchema(s2);
    check(!r.ok() && has(r.message, "redeclares its keys") && h.mb.rowCount("d") == 1,
          "F2: s1 re-registered with other keys is still refused [" + r.message + "]");
    check(h.mb.registerStreamSchema(schema1(false)).ok(),
          "F2: s1 with the keys its rows were merged under registers again");
  }
}

// ---- the pure plan, directly --------------------------------------------------
void testPlan() {
  std::printf("P. planKeyedMerge\n");
  using T = dc::KeyTuple;
  const std::vector<T> held{{1}, {3}, {5}};
  const std::vector<std::int64_t> hw{10, 10, 10};
  auto p = dc::planKeyedMerge(held, hw, {{3}, {3}, {6}, {0}}, {9, 11, 1, 1});
  check(p.rewrites.size() == 1 && p.rewrites[0].heldRow == 1 && p.rewrites[0].record == 1 &&
            p.inserts == std::vector<std::size_t>{3, 2} && !p.insertsAtTail &&
            p.superseded == 1,
        "lower loses, higher wins, new keys sorted; a key before the head is not a tail");
  p = dc::planKeyedMerge(held, hw, {{5}, {7}}, {10, 0});
  check(p.rewrites.empty() && p.inserts == std::vector<std::size_t>{1} && p.insertsAtTail &&
            p.superseded == 1,
        "an equal watermark rewrites nothing; a key after the head is a tail insert");
}

}  // namespace

int main() {
  testPlan();
  testAcceptance();
  testInterleave();
  testOrderIndependence();
  testColumns();
  testBinding();
  testReviewFindings();
  std::printf("%s (%d failure%s)\n", g_fail ? "FAIL" : "OK", g_fail, g_fail == 1 ? "" : "s");
  return g_fail ? 1 : 0;
}
