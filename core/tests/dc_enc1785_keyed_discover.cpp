// ENC-1785 — discovered space and region requests over N key dimensions
// (specs/2026-12-01-chart-fill/SPEC.md D-s (i), (ii); D-l; treaty ENC-1759's
// KeyRange). A KEYED source is discovered along the ONE key its marks place x
// by, in that key's compact steps (the keyed form of a bar ordinal); a request
// names that key's range, inclusive, in its own units, and leaves every other
// key out — which asks for all of it.
//
// What it proves:
//   A. (acceptance) A two-key view (time x price) that pans into undiscovered
//      time requests ONE region whose ranges are exactly the time range of the
//      uncovered steps — lo/hi = base + n * step, int64 nanoseconds, as protojson
//      strings — and nothing over price (the full price range). Answered EMPTY,
//      that space is discovered-and-empty: panning over it again, away and back,
//      asks for nothing (SPEC D-s (ii)). Control: the same pan on a fresh binding
//      that never got the reply re-asks nothing while in flight, and a reply
//      that does NOT cover all of price (a price range) discovers nothing, so
//      its space IS asked again — the check can see re-asking.
//   B. A reply with records merges them (the per-key merge) and discovers its
//      range; a record outside the region's ranges refuses the whole call with
//      nothing changed; the region keeps per-key merge state consistent.
//   C. Exactness: a FLOAT64 discover key with an inexact step (0.1) round-trips
//      request -> ranges -> ingest to exactly the requested steps.
//   D. discover.bound@1 on a keyed source evicts rows outside the bound and its
//      merge state with them (a later record for a kept key still obeys the
//      watermark; an evicted key comes back as new).
//   E. Refusals, by name and with nothing changed: [x0, x1) on a keyed stream;
//      ranges on an [x][fields] stream; malformed ranges (unknown key, key named
//      twice, lo > hi, wrong scalar arm, categorical key); a discovered key held
//      as its full value; a discovered key with no compact form; marks placing x
//      by a field.
#include "dc/commands/CommandProcessor.hpp"
#include "dc/manifest/KeyedRecords.hpp"
#include "dc/manifest/ManifestSceneBinding.hpp"
#include "dc/manifest/StreamSchema.hpp"
#include "dc/render/CpuBufferStore.hpp"
#include "dc/scene/ResourceRegistry.hpp"
#include "dc/scene/Scene.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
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

struct Host {
  dc::Scene scene;
  dc::ResourceRegistry reg;
  dc::CommandProcessor cp{scene, reg};
  dc::CpuBufferStore store;
  dc::ManifestSceneBinding mb{cp, scene, store};
};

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
std::vector<std::uint8_t> frame(std::uint32_t bufferId, const std::vector<std::uint8_t>& p) {
  W w;
  w.u(1, 1);
  w.u(bufferId, 4);
  w.u(0, 4);
  w.u(p.size(), 4);
  w.b.insert(w.b.end(), p.begin(), p.end());
  return w.b;
}

// ---- the two-key stream: time (event time, int64 ns, COMPACT on the wire,
// base kBase, step one minute) x price (float64, FULL, grid 0.25). One field.
constexpr std::int64_t kBase = 1764460800000000000LL;
constexpr std::int64_t kStep = 60000000000LL;
std::string schemaTP(const char* priceExtra = "") {
  return std::string(R"JSON({"name":"tp","kind":"depth-heatmap",
 "fields":[{"name":"size","dtype":"STREAM_FIELD_DTYPE_FLOAT32"}],
 "live":true,"bufferId":9,"recordLayout":"STREAM_RECORD_LAYOUT_KEYED",
 "keys":[{"name":"time","dtype":"STREAM_KEY_DTYPE_INT64","kind":"STREAM_KEY_KIND_ORDERED",
   "grid":{"int64Value":"60000000000"},"eventTime":true,
   "encoding":{"form":"STREAM_KEY_ENCODING_FORM_COMPACT","compact":{
     "base":{"int64Value":"1764460800000000000"},"step":{"int64Value":"60000000000"},
     "countDtype":"STREAM_KEY_COUNT_DTYPE_INT32"}}},
  {"name":"price","dtype":"STREAM_KEY_DTYPE_FLOAT64","kind":"STREAM_KEY_KIND_ORDERED",
   "grid":{"float64Value":0.25},"encoding":{)JSON") +
         priceExtra + R"JSON(}},
  {"name":"side","dtype":"STREAM_KEY_DTYPE_INT64","kind":"STREAM_KEY_KIND_CATEGORICAL",
   "encoding":{},"labels":["bid","ask"]}]})JSON";
}
// x = `xKey`, y = price, on a literal 50-step X domain, following live.
std::string manifestTP(const std::string& discover, const std::string& xKey = "time",
                       const std::string& keyForm = "") {
  std::string m = R"({"version":"dc-manifest/1","id":"enc1785",
"data":{"sources":[{"id":"d","type":"stream","stream":"tp","keys":["time","price","side"],
  "fields":["size"],"consume":"latestPerBucket")" +
                  (keyForm.empty() ? std::string() : R"(,"keyForm":)" + keyForm) + R"(}]},
"scales":[{"id":"sx","type":"linear","domain":[0,50],"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"m","type":"line","from":"d","pipeline":"line2d@1",
  "encoding":{"x":{"scale":"sx","field":")" + xKey + R"("},"y":{"scale":"sy","field":"price"}}}],
"fit":[{"type":"fit.fixed@1","scale":"sy","min":90,"max":110}],
"follow":{"type":"follow.live@1"})";
  if (!discover.empty()) m += R"(,"discover":)" + discover;
  return m + "}";
}
const std::string kOnEnter = R"([{"type":"discover.onEnter@1","source":"d"}])";

struct Rec {
  std::int32_t n;  // time step
  double price;
  std::int64_t side;
  float size;
  std::int64_t wm;
};
std::vector<std::uint8_t> recs(const std::vector<Rec>& rs) {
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
bool live(Host& h, const std::vector<Rec>& rs) {
  const auto f = frame(9, recs(rs));
  return h.mb.ingestFrame(f.data(), f.size()).result.ok();
}
// Live steps [from, to), two price levels each.
std::vector<Rec> grid(int from, int to, std::int64_t wm = 10) {
  std::vector<Rec> out;
  for (int n = from; n < to; ++n) {
    out.push_back({n, 100.0, 0, 1.0f + static_cast<float>(n % 7), wm});
    out.push_back({n, 100.25, 1, 2.0f + static_cast<float>(n % 5), wm});
  }
  return out;
}
dc::ManifestResult pan(Host& h, double dx) {
  dc::ViewportInput in;
  in.op = dc::ViewportInput::Op::Pan;
  in.dx = dx;
  return h.mb.setViewportInput(in);
}
dc::ManifestResult reset(Host& h) {
  dc::ViewportInput in;
  in.op = dc::ViewportInput::Op::Reset;
  return h.mb.setViewportInput(in);
}
std::string fmt(const std::vector<dc::ManifestSceneBinding::XInterval>& e) {
  std::string s;
  for (const auto& iv : e) {
    char buf[96];
    std::snprintf(buf, sizeof buf, "[%g,%g)", iv.x0, iv.x1);
    s += buf;
  }
  return s.empty() ? "(none)" : s;
}
std::vector<float> column(const Host& h, const char* col) {
  const auto id = h.mb.manifest()->columnBufferId("d", col);
  if (!id) return {};
  const auto cs = h.mb.columnSource();
  const std::size_t n = cs.size(*id) / 4;
  std::vector<float> out(n);
  if (n) std::memcpy(out.data(), cs.data(*id), 4 * n);
  return out;
}
std::string i64s(std::int64_t v) { return std::to_string(v); }

// Answer every queued request EMPTY, with the ranges it carried (the follow
// window's first look asks for the space between the view edge and the data).
std::size_t drainEmpty(Host& h, const std::string& stream) {
  std::size_t n = 0;
  for (const auto& q : h.mb.takeRegionRequests())
    if (h.mb.ingestRegionRanges(stream, dc::keyRangesJson(q.ranges), nullptr, 0).result.ok()) ++n;
  return n;
}

bool setupTP(Host& h, const std::string& discover = kOnEnter) {
  return h.mb.registerStreamSchema(schemaTP()).ok() && h.mb.load(manifestTP(discover)).ok();
}

// ===========================================================================
void testAcceptance() {
  std::printf("A. a two-key view requests a time range with the full price range\n");
  Host h;
  check(setupTP(h), "schema + manifest (time x price, discover.onEnter@1) load");
  check(live(h, grid(100, 120)), "live steps 100..119 ingest");
  check(drainEmpty(h, "tp") == 1, "the follow window first asked for the space before the data");
  {
    Host p;  // before any reply: the live steps alone
    setupTP(p);
    live(p, grid(100, 120));
    check(fmt(p.mb.discoveredExtents("d")) == "[100,120)",
          "live keyed records discover their steps: " + fmt(p.mb.discoveredExtents("d")));
  }
  check(h.mb.discoveredExtents("d").size() == 1 && h.mb.discoveredExtents("d")[0].x0 < 100.0 &&
            h.mb.discoveredExtents("d")[0].x1 == 120.0,
        "the empty answer joins them, discovered-and-empty: " + fmt(h.mb.discoveredExtents("d")));

  check(pan(h, -1.0).ok(), "pan one window back, into undiscovered time");
  const std::string json = h.mb.takeRegionRequestsJson();
  // Re-derive the queue's content from a fresh pan on a twin for the struct form.
  Host t;
  setupTP(t);
  live(t, grid(100, 120));
  drainEmpty(t, "tp");
  pan(t, -1.0);
  const auto q = t.mb.takeRegionRequests();
  check(q.size() == 1, "exactly one request (" + std::to_string(q.size()) + ")");
  if (q.size() != 1) return;
  const auto& r = q[0];
  check(r.source == "d" && r.stream == "tp", "for source d / stream tp");
  check(r.x1 <= 100.0 && r.x0 < r.x1, "steps [" + std::to_string(r.x0) + ", " +
                                         std::to_string(r.x1) + ") lie before the live data");
  check(r.ranges.size() == 1, "ONE range: the discover key's (no price, no side)");
  if (r.ranges.size() != 1) return;
  const auto& kr = r.ranges[0];
  const std::int64_t lo = kBase + static_cast<std::int64_t>(r.x0) * kStep;
  const std::int64_t hi = kBase + (static_cast<std::int64_t>(r.x1) - 1) * kStep;
  check(kr.name == "time" && kr.dtype == dc::StreamKey::Dtype::Int64,
        "the range is over 'time' (int64)");
  check(kr.lo.i == lo && kr.hi.i == hi,
        "lo/hi are the first and last uncovered steps' times, inclusive, in ns: " +
            i64s(kr.lo.i) + ".." + i64s(kr.hi.i));
  const std::string want = R"("ranges":[{"key":"time","lo":{"int64Value":")" + i64s(lo) +
                           R"("},"hi":{"int64Value":")" + i64s(hi) + R"("}}])";
  check(has(json, want), "JSON carries protojson KeyRange with int64 strings: " + json);
  check(!has(json, "price") && !has(json, "side"),
        "JSON names no other key: price and side are asked for whole");

  // Answer it EMPTY (never-ingested history, SPEC D-s (ii)) with the very
  // ranges the request carried.
  const std::string ranges = R"([{"key":"time","lo":{"int64Value":")" + i64s(lo) +
                             R"("},"hi":{"int64Value":")" + i64s(hi) + R"("}}])";
  auto rr = h.mb.ingestRegionRanges("tp", ranges, nullptr, 0);
  check(rr.result.ok() && rr.ingestedRecords == 0,
        "an empty reply is accepted" + (rr.result.ok() ? std::string() : ": " + rr.result.message));
  check(h.mb.regionsInFlight("d").empty(), "the request is retired");
  check(h.mb.discoveredExtents("d").size() == 1 &&
            h.mb.discoveredExtents("d")[0].x0 <= r.x0 &&
            h.mb.discoveredExtents("d")[0].x1 == 120.0,
        "its steps are discovered-and-empty, joined to the live data: " +
            fmt(h.mb.discoveredExtents("d")));
  check(h.mb.queuedRegionRequests() == 0, "nothing queued after the reply");
  pan(h, 0.3);
  pan(h, -0.3);
  check(h.mb.queuedRegionRequests() == 0, "panning over it again asks for nothing");
  reset(h);
  pan(h, -1.0);
  check(h.mb.queuedRegionRequests() == 0, "away and back again: still nothing");
  check(h.mb.rowCount("d") == 40, "and no row was added (40 held)");

  // Control 1: a request still in flight is not repeated.
  pan(t, 0.2);
  pan(t, -0.2);
  check(t.mb.queuedRegionRequests() == 0, "control: in flight, the same space is not re-asked");

  // Control 2: a reply over a PRICE sub-range covers part of the space only, so
  // it discovers nothing and the request it overlapped is asked again — the
  // check above could see re-asking.
  const std::string partial = R"([{"key":"time","lo":{"int64Value":")" + i64s(lo) +
                              R"("},"hi":{"int64Value":")" + i64s(hi) +
                              R"("}},{"key":"price","lo":{"float64Value":100},"hi":{"float64Value":100}}])";
  const std::string tBefore = fmt(t.mb.discoveredExtents("d"));
  rr = t.mb.ingestRegionRanges("tp", partial, nullptr, 0);
  check(rr.result.ok(), "control: a price-restricted empty reply is accepted");
  check(fmt(t.mb.discoveredExtents("d")) == tBefore,
        "control: it discovers nothing: " + fmt(t.mb.discoveredExtents("d")));
  const auto again = t.mb.takeRegionRequests();
  check(again.size() == 1 && again[0].x0 == r.x0 && again[0].x1 == r.x1,
        "control: so the same steps are asked for again");
}

void testRecords() {
  std::printf("B. a reply with records merges them and discovers its range\n");
  Host h;
  setupTP(h);
  live(h, grid(100, 120));
  drainEmpty(h, "tp");
  pan(h, -1.0);
  const auto q = h.mb.takeRegionRequests();
  check(q.size() == 1 && q[0].ranges.size() == 1, "one request");
  if (q.size() != 1 || q[0].ranges.size() != 1) return;
  const int n0 = static_cast<int>(q[0].x0), n1 = static_cast<int>(q[0].x1);
  const std::string ranges = dc::keyRangesJson(q[0].ranges);

  // A record one step past the region: refused whole, nothing changed.
  auto bad = grid(n0, n1, 5);
  bad.push_back({n1, 100.0, 0, 9.0f, 5});
  auto p = recs(bad);
  const std::string before = fmt(h.mb.discoveredExtents("d"));
  auto rr = h.mb.ingestRegionRanges("tp", ranges, p.data(), p.size());
  check(!rr.result.ok() && has(rr.result.message, "outside the region"),
        "a record outside the ranges is refused: " + rr.result.message);
  check(h.mb.rowCount("d") == 40, "nothing was merged (40 rows)");
  check(fmt(h.mb.discoveredExtents("d")) == before, "nothing was discovered");
  check(h.mb.regionsInFlight("d").size() == 1 && h.mb.queuedRegionRequests() == 1,
        "but the overlapped request is retired and asked again AT ONCE (review F3)");
  pan(h, 0.001);
  const auto again = h.mb.takeRegionRequests();
  check(again.size() == 1 && again[0].x0 <= n0 + 1 && again[0].x1 == n1,
        "and asked again on the next change");

  // The real reply: every step of it, two prices each.
  p = recs(grid(n0, n1, 5));
  rr = h.mb.ingestRegionRanges("tp", ranges, p.data(), p.size());
  check(rr.result.ok() && rr.ingestedRecords == 2u * static_cast<unsigned>(n1 - n0),
        "the reply merges" + (rr.result.ok() ? std::string() : ": " + rr.result.message));
  check(h.mb.rowCount("d") == 40u + 2u * static_cast<unsigned>(n1 - n0), "its rows are held");
  const auto t = column(h, "time");
  bool sorted = true;
  for (std::size_t i = 1; i < t.size(); ++i) sorted = sorted && t[i - 1] <= t[i];
  check(sorted && !t.empty() && t.front() == static_cast<float>(n0),
        "rows sorted by key, starting at the region's first step");
  check(fmt(h.mb.discoveredExtents("d")) ==
            "[" + std::to_string(n0) + ",120)",
        "discovered: " + fmt(h.mb.discoveredExtents("d")));
  // The merge state is consistent: a lower watermark for a region key loses.
  p = recs({{n0, 100.0, 0, 77.0f, 4}});
  check(live(h, {{n0, 100.0, 0, 77.0f, 4}}) && column(h, "size").front() != 77.0f,
        "a lower watermark for a region key changes nothing");
  check(live(h, {{n0, 100.0, 0, 77.0f, 6}}) && column(h, "size").front() == 77.0f,
        "a higher one replaces it");
}

// ---- C: a FLOAT64 discover key with an inexact step -------------------------
std::string schemaP() {
  return R"JSON({"name":"pv","fields":[{"name":"v","dtype":"STREAM_FIELD_DTYPE_FLOAT32"}],
 "live":true,"bufferId":11,"recordLayout":"STREAM_RECORD_LAYOUT_KEYED",
 "keys":[{"name":"p","dtype":"STREAM_KEY_DTYPE_FLOAT64","kind":"STREAM_KEY_KIND_ORDERED",
   "encoding":{"form":"STREAM_KEY_ENCODING_FORM_COMPACT","compact":{
     "base":{"float64Value":0.1},"step":{"float64Value":0.1},
     "countDtype":"STREAM_KEY_COUNT_DTYPE_INT32"}}}]})JSON";
}
void testFloatExact() {
  std::printf("C. a FLOAT64 key with an inexact step round-trips exactly\n");
  Host h;
  const std::string m = R"({"version":"dc-manifest/1","id":"enc1785p",
"data":{"sources":[{"id":"d","type":"stream","stream":"pv","keys":["p"],"fields":["v"],
  "consume":"latestPerBucket"}]},
"scales":[{"id":"sx","type":"linear","domain":[0,50],"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"m","type":"line","from":"d","pipeline":"line2d@1",
  "encoding":{"x":{"scale":"sx","field":"p"},"y":{"scale":"sy","field":"v"}}}],
"fit":[{"type":"fit.fixed@1","scale":"sy","min":0,"max":10}],
"follow":{"type":"follow.live@1"},
"discover":[{"type":"discover.onEnter@1","source":"d"}]})";
  check(h.mb.registerStreamSchema(schemaP()).ok() && h.mb.load(m).ok(), "load");
  W w;
  for (int n = 1000; n < 1020; ++n) {
    w.i32(n);
    w.f32(1.0f);
    w.i64(1);
  }
  const auto f = frame(11, w.b);
  check(h.mb.ingestFrame(f.data(), f.size()).result.ok(), "live steps 1000..1019");
  drainEmpty(h, "pv");
  int asked = 0, exact = 0;
  for (int i = 0; i < 7; ++i) {
    pan(h, -0.37);
    for (const auto& q : h.mb.takeRegionRequests()) {
      ++asked;
      const auto before = h.mb.discoveredExtents("d");
      auto rr = h.mb.ingestRegionRanges("pv", dc::keyRangesJson(q.ranges), nullptr, 0);
      // Discovered must grow by exactly [x0, x1): the extent's new low edge.
      const auto after = h.mb.discoveredExtents("d");
      if (rr.result.ok() && !after.empty() && after.front().x0 == q.x0 &&
          after.front().x1 == 1020.0 && h.mb.regionsInFlight("d").empty())
        ++exact;
      (void)before;
    }
  }
  check(asked >= 3, "several requests were made (" + std::to_string(asked) + ")");
  check(exact == asked, "each reply discovered exactly its requested steps (" +
                            std::to_string(exact) + "/" + std::to_string(asked) + ")");
}

void testBound() {
  std::printf("D. discover.bound@1 evicts keyed rows and their merge state\n");
  Host h;
  const std::string disc = R"([{"type":"discover.onEnter@1","source":"d"},
    {"type":"discover.bound@1","source":"d","extent":60}])";
  check(setupTP(h, disc), "load with a 60-step bound");
  check(live(h, grid(0, 200)), "live steps 0..199");
  const auto t = column(h, "time");
  check(!t.empty() && t.front() >= 100.0f, "old steps were evicted (first held step " +
                                               (t.empty() ? std::string("-") : std::to_string(t.front())) + ")");
  check(h.mb.rowCount("d") == t.size() && t.size() < 400, "row count agrees (" +
                                                              std::to_string(t.size()) + ")");
  check(!h.mb.discoveredExtents("d").empty() && h.mb.discoveredExtents("d").front().x0 >= 100.0,
        "discovered space clipped: " + fmt(h.mb.discoveredExtents("d")));
  // A kept key still obeys its watermark (10): 9 loses, 11 wins.
  const int k = 199;
  const std::size_t before = h.mb.rowCount("d");
  live(h, {{k, 100.0, 0, 55.0f, 9}});
  auto sz = column(h, "size");
  auto tt = column(h, "time");
  std::size_t at = 0;
  for (std::size_t i = 0; i < tt.size(); ++i)
    if (tt[i] == static_cast<float>(k)) {
      at = i;
      break;
    }
  check(h.mb.rowCount("d") == before && sz[at] != 55.0f, "kept key: a lower watermark loses");
  live(h, {{k, 100.0, 0, 55.0f, 11}});
  sz = column(h, "size");
  check(h.mb.rowCount("d") == before && sz[at] == 55.0f, "kept key: a higher one wins in place");
}

void testRefusals() {
  std::printf("E. refusals, by name, with nothing changed\n");
  {
    Host h;
    setupTP(h);
    live(h, grid(100, 110));
    const auto p = recs({{100, 100.0, 0, 1.0f, 99}});
    auto rr = h.mb.ingestRegion("tp", 0.0, 1.0, p.data(), p.size());
    check(!rr.result.ok() && has(rr.result.message, "ingestRegionRanges"),
          "[x0, x1) on a KEYED stream is refused, naming the ranges form: " + rr.result.message);
    auto bad = [&](const std::string& ranges, const std::string& needle) {
      auto r = h.mb.ingestRegionRanges("tp", ranges, p.data(), p.size());
      check(!r.result.ok() && has(r.result.message, needle),
            "refused (" + needle + "): " + r.result.message);
    };
    bad(R"([{"key":"nope","lo":{"int64Value":"0"},"hi":{"int64Value":"1"}}])", "not a key");
    bad(R"([{"key":"side","lo":{"int64Value":"0"},"hi":{"int64Value":"1"}}])", "CATEGORICAL");
    bad(R"([{"key":"time","lo":{"int64Value":"5"},"hi":{"int64Value":"1"}}])", "lo > hi");
    bad(R"([{"key":"time","lo":{"float64Value":1},"hi":{"int64Value":"1"}}])", "int64Value");
    bad(R"([{"key":"time","lo":{"int64Value":"0"},"hi":{"int64Value":"1"}},
            {"key":"time","lo":{"int64Value":"0"},"hi":{"int64Value":"1"}}])", "named twice");
    bad(R"([{"key":"time","lo":{"int64Value":"0"}}])", "both required");
    bad(R"([{"key":"time","lo":{"int64Value":"0"},"hi":{"int64Value":"1"},"x":1}])",
        "unknown field");
    bad(R"({"key":"time"})", "array");
    check(h.mb.rowCount("d") == 20, "nothing was merged by any of them");
  }
  {
    // ranges on an [x][fields] stream
    Host h;
    h.mb.registerStreamSchema(R"({"name":"bars","fields":[{"name":"c","dtype":"STREAM_FIELD_DTYPE_FLOAT32"}],
      "timeBasis":{"baseMs":"0","periodMs":"60000"},"bufferId":3})");
    auto rr = h.mb.ingestRegionRanges("bars", "[]", nullptr, 0);
    check(!rr.result.ok() && has(rr.result.message, "[x][fields]"),
          "ranges on an [x][fields] stream are refused: " + rr.result.message);
  }
  {
    // the discovered key held as its FULL value (keyForm prefers full)
    Host h;
    h.mb.registerStreamSchema(schemaTP());
    auto r = h.mb.load(manifestTP(kOnEnter, "time", R"({"time":"full"})"));
    check(!r.ok() && has(r.message, "holds the full value") && has(r.message, "compact"),
          "a discovered key held as its full value is refused: " + r.message);
  }
  {
    // discovered along price, which declares no compact form
    Host h;
    h.mb.registerStreamSchema(schemaTP());
    auto r = h.mb.load(manifestTP(kOnEnter, "price"));
    check(!r.ok() && has(r.message, "no compact form"),
          "a discovered key with no compact form is refused: " + r.message);
    // ...and with one offered but not preferred, the message says how to prefer it
    Host g;
    g.mb.registerStreamSchema(schemaTP(R"("compact":{"base":{"float64Value":0},
      "step":{"float64Value":0.25},"countDtype":"STREAM_KEY_COUNT_DTYPE_INT32"})"));
    r = g.mb.load(manifestTP(kOnEnter, "price"));
    check(!r.ok() && has(r.message, "keyForm"), "offered but not in effect: says keyForm: " +
                                                     r.message);
    r = g.mb.load(manifestTP(kOnEnter, "price", R"({"price":"compact"})"));
    check(r.ok(), "preferring compact, price is discoverable" +
                      (r.ok() ? std::string() : ": " + r.message));
  }
  {
    // a mark placing x by a field
    Host h;
    h.mb.registerStreamSchema(schemaTP());
    auto r = h.mb.load(manifestTP(kOnEnter, "size"));
    check(!r.ok() && has(r.message, "not one of its `keys`"),
          "marks placing x by a field are refused: " + r.message);
  }
}

// ---- F: the independent review's findings, as regressions ------------------
void testReview() {
  std::printf("F. review findings\n");
  {
    // F1: one live frame mixing a late correction (step 10) with the new step
    // 120 discovers step 10 and 120 — never the gap 11..99 between them.
    Host h;
    setupTP(h);
    live(h, grid(100, 120));
    check(live(h, {{10, 100.0, 0, 3.0f, 20}, {120, 100.0, 0, 3.0f, 10}}),
          "F1: a frame with a correction behind the live end and the new step");
    check(fmt(h.mb.discoveredExtents("d")) == "[10,11)[100,121)",
          "F1: only the correction's own step and the live edge are discovered: " +
              fmt(h.mb.discoveredExtents("d")));
  }
  {
    // A FLOAT64 bound written %.17g reads back bit-exact (rapidjson's default
    // parse does not: -2.0999999999999986e+307 came back ...83, so a request's
    // own echo discovered nothing — found while fixing F2).
    dc::StreamSchema s;
    dc::parseStreamSchema(R"JSON({"name":"q","fields":[{"name":"v","dtype":"STREAM_FIELD_DTYPE_FLOAT32"}],
 "bufferId":13,"recordLayout":"STREAM_RECORD_LAYOUT_KEYED",
 "keys":[{"name":"k","dtype":"STREAM_KEY_DTYPE_FLOAT64","kind":"STREAM_KEY_KIND_ORDERED","encoding":{}}]})JSON",
                          s);
    int exact = 0;
    const double vals[] = {-2.0999999999999986e+307, 0.1 + 0.2, 1e-310, -1.7976931348623157e308,
                           123456.78901234567};
    for (double v : vals) {
      dc::KeyRange kr;
      kr.key = 0;
      kr.name = "k";
      kr.dtype = dc::StreamKey::Dtype::Float64;
      kr.lo.f = kr.hi.f = v;
      std::vector<dc::KeyRange> back;
      if (dc::parseKeyRanges(dc::keyRangesJson({kr}), s, back).ok() && back.size() == 1 &&
          std::memcmp(&back[0].lo.f, &v, 8) == 0 && std::memcmp(&back[0].hi.f, &v, 8) == 0)
        ++exact;
    }
    check(exact == 5, "FLOAT64 bounds round-trip bit-exact through JSON (" +
                          std::to_string(exact) + "/5)");
  }
  auto schemaWith = [](const char* dtype, const char* base, const char* step) {
    return std::string(R"JSON({"name":"g","fields":[{"name":"v","dtype":"STREAM_FIELD_DTYPE_FLOAT32"}],
 "live":true,"bufferId":12,"recordLayout":"STREAM_RECORD_LAYOUT_KEYED",
 "keys":[{"name":"k","dtype":")JSON") + dtype + R"JSON(","kind":"STREAM_KEY_KIND_ORDERED",
   "encoding":{"form":"STREAM_KEY_ENCODING_FORM_COMPACT","compact":{"base":)JSON" + base +
           R"JSON(,"step":)JSON" + step + R"JSON(,"countDtype":"STREAM_KEY_COUNT_DTYPE_INT32"}}}]})JSON";
  };
  const std::string mg = R"({"version":"dc-manifest/1","id":"enc1785g",
"data":{"sources":[{"id":"d","type":"stream","stream":"g","keys":["k"],"fields":["v"],
  "consume":"latestPerBucket"}]},
"scales":[{"id":"sx","type":"linear","domain":[0,20],"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"m","type":"line","from":"d","pipeline":"line2d@1",
  "encoding":{"x":{"scale":"sx","field":"k"},"y":{"scale":"sy","field":"v"}}}],
"fit":[{"type":"fit.fixed@1","scale":"sy","min":0,"max":10}],
"follow":{"type":"follow.live@1"},
"discover":[{"type":"discover.onEnter@1","source":"d"}]})";
  auto liveG = [](Host& h, int from, int to) {
    W w;
    for (int n = from; n < to; ++n) {
      w.i32(n);
      w.f32(1.0f);
      w.i64(1);
    }
    const auto f = frame(12, w.b);
    return h.mb.ingestFrame(f.data(), f.size()).result.ok();
  };
  // The follow window's first look covers steps whose values are NOT real
  // points of the key (an int64 wrap, an infinite float). Every request must be
  // answerable (lo <= hi, finite JSON) and stay inside the real steps, and
  // echoing it must retire it; the unreal steps are never asked for.
  auto probe = [&](Host& h, const char* tag, double gapLo, double gapHi) {
    const std::string json = h.mb.takeRegionRequestsJson();
    check(json.find("inf") == std::string::npos && json.find("nan") == std::string::npos,
          std::string(tag) + ": no non-finite bound in a request: " + json);
    int asked = 0, good = 0;
    std::size_t at = 0;
    while ((at = json.find("\"ranges\":", at)) != std::string::npos) {
      at += 9;
      int depth = 0;
      std::size_t end = at;
      for (; end < json.size(); ++end) {
        if (json[end] == '[') ++depth;
        if (json[end] == ']' && --depth == 0) break;
      }
      ++asked;
      // Echo each request's `ranges` back, exactly as a forwarder would.
      if (h.mb.ingestRegionRanges("g", json.substr(at, end + 1 - at), nullptr, 0).result.ok())
        ++good;
    }
    check(asked >= 1 && good == asked, std::string(tag) + ": every request is answerable (" +
                                           std::to_string(good) + "/" +
                                           std::to_string(asked) + ")");
    check(h.mb.regionsInFlight("d").empty() && h.mb.queuedRegionRequests() == 0,
          std::string(tag) + ": nothing is left in flight, nothing re-asked");
    bool clear = true;
    for (const auto& e : h.mb.discoveredExtents("d"))
      if (e.x0 < gapHi && gapLo < e.x1) clear = false;
    check(clear, std::string(tag) + ": the unreal steps [" + std::to_string(gapLo) + ", " +
                     std::to_string(gapHi) + ") are never discovered: " +
                     fmt(h.mb.discoveredExtents("d")));
  };
  {
    // F2 int64: an ns HOURLY grid wraps int64 after step 2071919. Live records
    // past it decode (the compact count is exact); the window before them
    // reaches back over the wrap.
    Host h;
    check(h.mb.registerStreamSchema(schemaWith("STREAM_KEY_DTYPE_INT64",
                                               R"({"int64Value":"1764460800000000000"})",
                                               R"({"int64Value":"3600000000000"})"))
                  .ok() &&
              h.mb.load(mg).ok(),
          "F2 int64: ns hourly grid loads");
    check(liveG(h, 2071930, 2071936), "F2 int64: live steps 2071930..2071935");
    probe(h, "F2 int64", 2071920.0, 2071930.0);
  }
  {
    // F2 float64: base -1.7e308, step 1e306 — value(n) is -inf below n = -9.
    Host h;
    check(h.mb.registerStreamSchema(schemaWith("STREAM_KEY_DTYPE_FLOAT64",
                                               R"({"float64Value":-1.7e308})",
                                               R"({"float64Value":1e306})"))
                  .ok() &&
              h.mb.load(mg).ok(),
          "F2 float64: overflowing grid loads");
    check(liveG(h, -5, 1), "F2 float64: live steps -5..0");
    probe(h, "F2 float64", -30.0, -9.0);
  }
}

}  // namespace

int main() {
  std::printf("dc_enc1785_keyed_discover\n");
  testAcceptance();
  testRecords();
  testFloatExact();
  testBound();
  testRefusals();
  testReview();
  std::printf("%s (%d failure%s)\n", g_fail ? "FAILED" : "OK", g_fail, g_fail == 1 ? "" : "s");
  return g_fail ? 1 : 0;
}
