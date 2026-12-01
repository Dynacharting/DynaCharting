// ENC-1786 — a manifest-declared starting range, so a view asks before data
// arrives (specs/2026-12-01-chart-fill/SPEC.md D-s (iv); LIMITATIONS.md
// DC-L-1718 item 3, DC-L-1786).
//
// `discover.start@1 {source, lo, hi}` declares the first and last value,
// inclusive, along the axis the source is discovered along (a bar ordinal on
// the [x][fields] layout; on a KEYED source, the key its marks place x by, in
// its own units). As soon as the stream's schema is known the engine queues
// region requests for the steps in it, before any data.
//
// What it proves:
//   A. (acceptance) A keyed view loaded with NO live data queues exactly one
//      region request, for exactly the declared time range snapped to whole
//      steps, as protojson int64 strings, naming no other key. Control: the
//      same manifest without the unit queues nothing (DC-L-1718 (3)). Whichever
//      of schema and manifest arrives second, the request appears then.
//   B. The reply to it lands with no live data at all: records answered are
//      held, the range is discovered, and nothing is asked again. Answered
//      EMPTY, it is discovered-and-empty and not re-asked.
//   C. [x][fields] layout: bars [ceil(lo), floor(hi)] are asked; live data and
//      discover.onEnter@1 never ask for the in-flight starting range again;
//      reloading the manifest asks for it anew; a partial reply is not
//      re-asked by this unit alone (asked once per load).
//   D. discover.bound@1 does not clip a starting range asked before data
//      (its window is the scale's placeholder then).
//   E. Refusals, by name, whichever of schema and manifest arrives second:
//      lo > hi; a string bound on a bar ordinal; an INT64 bound that is not an
//      integer, or past 2^53 as a JSON number; a malformed decimal; a range
//      holding no requestable step; no bar ordinal in [lo, hi]; the unit
//      twice on one source; a missing bound.
#include "dc/commands/CommandProcessor.hpp"
#include "dc/manifest/ManifestSceneBinding.hpp"
#include "dc/manifest/StreamSchema.hpp"
#include "dc/render/CpuBufferStore.hpp"
#include "dc/scene/ResourceRegistry.hpp"
#include "dc/scene/Scene.hpp"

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
std::string i64s(std::int64_t v) { return std::to_string(v); }
std::string fmt(const std::vector<dc::ManifestSceneBinding::XInterval>& e) {
  std::string s;
  for (const auto& iv : e) {
    char buf[96];
    std::snprintf(buf, sizeof buf, "[%g,%g)", iv.x0, iv.x1);
    s += buf;
  }
  return s.empty() ? "(none)" : s;
}
std::string fmtq(const std::vector<dc::ManifestSceneBinding::RegionRequest>& q) {
  std::string s;
  for (const auto& r : q) {
    char buf[160];
    std::snprintf(buf, sizeof buf, "{%s [%g,%g)}", r.source.c_str(), r.x0, r.x1);
    s += buf;
  }
  return s.empty() ? "(none)" : s;
}

// ===== KEYED: time (int64 ns, COMPACT, base kBase, one-minute step) x price ==
constexpr std::int64_t kBase = 1764460800000000000LL;
constexpr std::int64_t kStep = 60000000000LL;
std::int64_t at(std::int64_t n) { return kBase + n * kStep; }
const std::string kSchemaTP = R"JSON({"name":"tp","kind":"depth-heatmap",
 "fields":[{"name":"size","dtype":"STREAM_FIELD_DTYPE_FLOAT32"}],
 "live":true,"bufferId":9,"recordLayout":"STREAM_RECORD_LAYOUT_KEYED",
 "keys":[{"name":"time","dtype":"STREAM_KEY_DTYPE_INT64","kind":"STREAM_KEY_KIND_ORDERED",
   "grid":{"int64Value":"60000000000"},"eventTime":true,
   "encoding":{"form":"STREAM_KEY_ENCODING_FORM_COMPACT","compact":{
     "base":{"int64Value":"1764460800000000000"},"step":{"int64Value":"60000000000"},
     "countDtype":"STREAM_KEY_COUNT_DTYPE_INT32"}}},
  {"name":"price","dtype":"STREAM_KEY_DTYPE_FLOAT64","kind":"STREAM_KEY_KIND_ORDERED",
   "grid":{"float64Value":0.25},"encoding":{}}]})JSON";
std::string manifestTP(const std::string& discover) {
  std::string m = R"({"version":"dc-manifest/1","id":"enc1786k",
"data":{"sources":[{"id":"d","type":"stream","stream":"tp","keys":["time","price"],
  "fields":["size"],"consume":"latestPerBucket"}]},
"scales":[{"id":"sx","type":"linear","domain":[0,50],"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"m","type":"line","from":"d","pipeline":"line2d@1",
  "encoding":{"x":{"scale":"sx","field":"time"},"y":{"scale":"sy","field":"price"}}}],
"fit":[{"type":"fit.fixed@1","scale":"sy","min":90,"max":110}],
"follow":{"type":"follow.live@1"})";
  if (!discover.empty()) m += R"(,"discover":)" + discover;
  return m + "}";
}
std::string startTP(const std::string& lo, const std::string& hi, const std::string& more = "") {
  return R"([{"type":"discover.start@1","source":"d","lo":)" + lo + R"(,"hi":)" + hi + "}" +
         more + "]";
}
std::string q(std::int64_t v) { return "\"" + i64s(v) + "\""; }  // a decimal-string bound
std::vector<std::uint8_t> recsTP(int from, int to, std::int64_t wm = 10) {
  W w;
  for (int n = from; n < to; ++n) {
    w.i32(n);
    w.f64(100.0);
    w.f32(1.0f + static_cast<float>(n % 7));
    w.i64(wm);
  }
  return w.b;
}
std::string rangesTP(std::int64_t lo, std::int64_t hi) {
  return R"([{"key":"time","lo":{"int64Value":")" + i64s(lo) + R"("},"hi":{"int64Value":")" +
         i64s(hi) + R"("}}])";
}

// ===== [x][fields]: bars, bar ordinal x, with a time basis ==================
const std::string kSchemaBars = R"JSON({"name":"bars","kind":"ohlc-bars","fields":[
  {"name":"o","dtype":"STREAM_FIELD_DTYPE_FLOAT32"},{"name":"h","dtype":"STREAM_FIELD_DTYPE_FLOAT32"},
  {"name":"l","dtype":"STREAM_FIELD_DTYPE_FLOAT32"},{"name":"c","dtype":"STREAM_FIELD_DTYPE_FLOAT32"}],
  "timeBasis":{"baseMs":"1764460800000","periodMs":"60000","epochKnown":true},
  "live":true,"bufferId":7})JSON";
std::string manifestBars(const std::string& discover) {
  std::string m = R"({"version":"dc-manifest/1","id":"enc1786b",
"data":{"sources":[{"id":"bars","type":"stream","stream":"bars","fields":["o","h","l","c"],
  "consume":"append"}]},
"scales":[{"id":"sx","type":"linear","domain":[0,50],"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"candles","type":"candle","from":"bars","pipeline":"instancedCandle@1",
  "encoding":{"x":{"scale":"sx","field":"x"},
    "yOpen":{"scale":"sy","field":"o"},"yClose":{"scale":"sy","field":"c"},
    "yHigh":{"scale":"sy","field":"h"},"yLow":{"scale":"sy","field":"l"},"width":{"value":0.002}}}],
"fit":[{"type":"fit.fixed@1","scale":"sy","min":0,"max":200}],
"follow":{"type":"follow.live@1"})";
  if (!discover.empty()) m += R"(,"discover":)" + discover;
  return m + "}";
}
std::vector<std::uint8_t> recsBars(int from, int to) {
  W w;
  for (int i = from; i < to; ++i) {
    w.f32(static_cast<float>(i));
    for (float v : {100.0f, 102.0f, 99.0f, 101.0f}) w.f32(v);
  }
  return w.b;
}
bool liveBars(Host& h, int from, int to) {
  const auto f = frame(7, recsBars(from, to));
  return h.mb.ingestFrame(f.data(), f.size()).result.ok();
}
dc::ManifestResult pan(Host& h, double dx) {
  dc::ViewportInput in;
  in.op = dc::ViewportInput::Op::Pan;
  in.dx = dx;
  return h.mb.setViewportInput(in);
}
bool overlaps(const std::vector<dc::ManifestSceneBinding::RegionRequest>& qs, double x0,
              double x1) {
  for (const auto& r : qs)
    if (r.x0 < x1 && x0 < r.x1) return true;
  return false;
}

// ===========================================================================
void testAcceptance() {
  std::printf("A. a keyed view with no live data asks for its declared starting range\n");
  // lo is one ns past step 99, hi one ns past step 149: the steps whose times
  // lie in [lo, hi] are exactly 100..149.
  const std::string disc = startTP(q(at(99) + 1), q(at(149) + 1));
  Host h;
  check(h.mb.registerStreamSchema(kSchemaTP).ok(), "schema registers");
  const auto lr = h.mb.load(manifestTP(disc));
  check(lr.ok(), "manifest with discover.start@1 loads [" + lr.message + "]");
  check(h.mb.rowCount("d") == 0, "no live data: the source holds no rows");
  const std::string json = h.mb.takeRegionRequestsJson();
  Host t;  // the struct form, from a twin
  t.mb.registerStreamSchema(kSchemaTP);
  t.mb.load(manifestTP(disc));
  const auto qs = t.mb.takeRegionRequests();
  check(qs.size() == 1, "exactly one region request at load: " + fmtq(qs));
  if (qs.size() == 1) {
    const auto& r = qs[0];
    check(r.source == "d" && r.stream == "tp", "for source d / stream tp");
    check(r.x0 == 100.0 && r.x1 == 150.0, "steps [100, 150): " + fmtq(qs));
    check(r.ranges.size() == 1 && r.ranges[0].name == "time" && r.ranges[0].lo.i == at(100) &&
              r.ranges[0].hi.i == at(149),
          "its range is time [step 100, step 149], inclusive, in ns");
  }
  const std::string want = R"("ranges":[{"key":"time","lo":{"int64Value":")" + i64s(at(100)) +
                           R"("},"hi":{"int64Value":")" + i64s(at(149)) + R"("}}])";
  check(has(json, want), "JSON carries the protojson KeyRange: " + json);
  check(!has(json, "price"), "no other key is named: price is asked for whole");
  check(t.mb.takeRegionRequests().empty(), "taking the queue empties it");

  // Control: without the unit nothing is asked before data (DC-L-1718 (3)).
  Host c;
  c.mb.registerStreamSchema(kSchemaTP);
  c.mb.load(manifestTP(R"([{"type":"discover.onEnter@1","source":"d"}])"));
  check(c.mb.queuedRegionRequests() == 0,
        "control: discover.onEnter@1 alone asks nothing before data");

  // Manifest first, schema second: asked when the schema arrives.
  Host m;
  check(m.mb.load(manifestTP(disc)).ok(), "manifest first (no schema yet) loads");
  check(m.mb.queuedRegionRequests() == 0, "no schema yet: nothing can be asked");
  check(m.mb.registerStreamSchema(kSchemaTP).ok(), "the schema arrives second");
  const auto mq = m.mb.takeRegionRequests();
  check(mq.size() == 1 && mq[0].x0 == 100.0 && mq[0].x1 == 150.0,
        "the starting range is asked when the schema arrives: " + fmtq(mq));
  // A re-registered (identical) schema does not ask again: once per load.
  m.mb.registerStreamSchema(kSchemaTP);
  check(m.mb.queuedRegionRequests() == 0, "re-registering the schema does not ask again");
}

void testReply() {
  std::printf("B. the reply lands with no live data, and is not asked again\n");
  const std::string disc =
      startTP(q(at(100)), q(at(149)), R"(,{"type":"discover.onEnter@1","source":"d"})");
  Host h;
  h.mb.registerStreamSchema(kSchemaTP);
  check(h.mb.load(manifestTP(disc)).ok(), "loads (start + onEnter)");
  auto qs = h.mb.takeRegionRequests();
  check(qs.size() == 1, "one request: " + fmtq(qs));
  const auto recs = recsTP(100, 150);
  auto rr = h.mb.ingestRegionRanges("tp", rangesTP(at(100), at(149)), recs.data(), recs.size());
  check(rr.result.ok() && rr.ingestedRecords == 50,
        "the reply's 50 records are accepted [" + rr.result.message + "]");
  check(h.mb.rowCount("d") == 50, "held with no live data: " + std::to_string(h.mb.rowCount("d")));
  check(fmt(h.mb.discoveredExtents("d")) == "[100,150)",
        "the starting range is discovered: " + fmt(h.mb.discoveredExtents("d")));
  {
    bool clear = true;
    for (const auto& iv : h.mb.regionsInFlight("d"))
      if (iv.x0 < 150 && 100 < iv.x1) clear = false;
    check(clear, "none of it is in flight any more (onEnter may ask for the follow window "
                 "around it): " + fmt(h.mb.regionsInFlight("d")));
  }
  // Whatever the view now asks for, it is never the starting range again.
  pan(h, -0.5);
  const auto after = h.mb.takeRegionRequests();
  check(!overlaps(after, 100, 150), "a later step never re-asks it: " + fmtq(after));

  Host e;  // answered EMPTY: discovered-and-empty (SPEC D-s (ii))
  e.mb.registerStreamSchema(kSchemaTP);
  e.mb.load(manifestTP(disc));
  e.mb.takeRegionRequests();
  auto er = e.mb.ingestRegionRanges("tp", rangesTP(at(100), at(149)), nullptr, 0);
  check(er.result.ok() && fmt(e.mb.discoveredExtents("d")) == "[100,150)",
        "an empty reply discovers the range: " + fmt(e.mb.discoveredExtents("d")));
  const auto eq = e.mb.takeRegionRequests();
  check(!overlaps(eq, 100, 150), "and it is not asked again: " + fmtq(eq));
}

void testBars() {
  std::printf("C. [x][fields]: bars in [lo, hi]; live data and onEnter never re-ask it\n");
  Host h;
  h.mb.registerStreamSchema(kSchemaBars);
  const std::string disc =
      R"([{"type":"discover.start@1","source":"bars","lo":9.5,"hi":29.5},
          {"type":"discover.onEnter@1","source":"bars"}])";
  const auto lr = h.mb.load(manifestBars(disc));
  check(lr.ok(), "loads [" + lr.message + "]");
  auto qs = h.mb.takeRegionRequests();
  check(qs.size() == 1 && qs[0].x0 == 10.0 && qs[0].x1 == 30.0 && qs[0].ranges.empty(),
        "bars 10..29 (ceil(9.5)..floor(29.5)), no ranges on this layout: " + fmtq(qs));
  // Live data arrives before the reply; the follow window [-, 41) then asks
  // only for what is neither live nor the in-flight starting range.
  check(liveBars(h, 25, 41), "live bars 25..40 ingest");
  qs = h.mb.takeRegionRequests();
  check(!overlaps(qs, 10, 25), "the in-flight starting range is not asked again: " + fmtq(qs));
  check(fmt(h.mb.regionsInFlight("bars")).find("[10,30)") != std::string::npos ||
            fmt(h.mb.regionsInFlight("bars")).find("[10,25)") != std::string::npos,
        "it is still in flight (less what live discovered): " + fmt(h.mb.regionsInFlight("bars")));

  // A partial reply retires it; this unit does not ask again (once per load).
  Host p;
  p.mb.registerStreamSchema(kSchemaBars);
  p.mb.load(manifestBars(R"([{"type":"discover.start@1","source":"bars","lo":10,"hi":29}])"));
  p.mb.takeRegionRequests();
  const auto half = recsBars(10, 20);
  auto rr = p.mb.ingestRegion("bars", 10, 20, half.data(), half.size());
  check(rr.result.ok() && p.mb.rowCount("bars") == 10, "a partial reply (bars 10..19) lands");
  check(p.mb.queuedRegionRequests() == 0,
        "the rest is not re-asked by discover.start@1 alone (it asks once per load)");
  // Reloading the manifest is a new load: asked anew (less nothing: rows went).
  check(p.mb.load(manifestBars(R"([{"type":"discover.start@1","source":"bars","lo":10,"hi":29}])"))
            .ok(),
        "the manifest reloads");
  qs = p.mb.takeRegionRequests();
  check(qs.size() == 1 && qs[0].x0 == 10.0 && qs[0].x1 == 30.0,
        "a new load asks for the starting range anew: " + fmtq(qs));
}

void testBound() {
  std::printf("D. discover.bound@1 does not clip a starting range asked before data\n");
  Host h;
  h.mb.registerStreamSchema(kSchemaTP);
  const std::string disc = startTP(q(at(1000)), q(at(1999)),
                                   R"(,{"type":"discover.onEnter@1","source":"d"},
      {"type":"discover.bound@1","source":"d","extent":60})");
  check(h.mb.load(manifestTP(disc)).ok(), "loads (start + onEnter + bound 60)");
  check(fmt(h.mb.regionsInFlight("d")) == "[1000,2000)",
        "the whole starting range stays in flight: " + fmt(h.mb.regionsInFlight("d")));
  const auto qs = h.mb.takeRegionRequests();
  check(qs.size() == 1 && qs[0].x0 == 1000.0 && qs[0].x1 == 2000.0, "and was asked: " + fmtq(qs));
}

void testRefusals() {
  std::printf("E. refusals, by name, whichever of schema and manifest arrives second\n");
  auto both = [](const std::string& schema, const std::string& manifest, const std::string& needle,
                 const std::string& what) {
    {
      Host h;
      h.mb.registerStreamSchema(schema);
      const auto r = h.mb.load(manifest);
      check(!r.ok() && has(r.message, needle) && h.mb.queuedRegionRequests() == 0,
            what + " (manifest second) [" + r.message + "]");
    }
    {
      Host h;
      const auto l = h.mb.load(manifest);
      if (!l.ok()) {  // refused at load on its own: nothing to bind
        check(has(l.message, needle), what + " (refused at load) [" + l.message + "]");
        return;
      }
      const auto r = h.mb.registerStreamSchema(schema);
      check(!r.ok() && has(r.message, needle) && h.mb.queuedRegionRequests() == 0,
            what + " (schema second) [" + r.message + "]");
    }
  };
  both(kSchemaTP, manifestTP(startTP(q(at(200)), q(at(100)))), "lo is greater than hi",
       "lo > hi");
  both(kSchemaBars,
       manifestBars(R"([{"type":"discover.start@1","source":"bars","lo":"10","hi":20}])"),
       "a bar ordinal is a JSON number", "a string bound on a bar ordinal");
  both(kSchemaTP, manifestTP(startTP("100.5", q(at(100)))), "is not an integer",
       "an INT64 bound that is not an integer");
  both(kSchemaTP, manifestTP(startTP("1.7644608e18", q(at(100)))), "past 2^53",
       "an INT64 bound past 2^53 written with an exponent");
  both(kSchemaTP, manifestTP(startTP("\"17644608e9\"", q(at(100)))), "is not a decimal int64",
       "a malformed decimal string");
  both(kSchemaTP, manifestTP(startTP(q(at(0) + 1), q(at(1) - 1))), "no requestable step",
       "a range between two steps holds no step");
  both(kSchemaTP, manifestTP(startTP(q(at(20000000)), q(at(20000001)))), "no requestable step",
       "a range past the requestable steps (|n| > 2^24)");
  both(kSchemaBars,
       manifestBars(R"([{"type":"discover.start@1","source":"bars","lo":1.2,"hi":1.8}])"),
       "no holdable bar ordinal", "no bar ordinal in [lo, hi]");
  both(kSchemaBars,
       manifestBars(R"([{"type":"discover.start@1","source":"bars","lo":1e17,"hi":1e17}])"),
       "no holdable bar ordinal", "a bar ordinal past 2^24 (the f32 x lane cannot hold it)");
  both(kSchemaTP,
       manifestTP(startTP(q(at(1)), q(at(2)),
                          R"(,{"type":"discover.start@1","source":"d","lo":"0","hi":"1"})")),
       "already has discover.start@1", "the unit twice on one source");
  both(kSchemaTP, manifestTP(R"([{"type":"discover.start@1","source":"d","lo":"0"}])"), "hi",
       "a missing bound");
}

// A FLOAT64 key: compact, base 0, step 0.1 (so step 14 is 1.4000000000000001).
const std::string kSchemaFP = R"JSON({"name":"fp","kind":"depth-heatmap",
 "fields":[{"name":"size","dtype":"STREAM_FIELD_DTYPE_FLOAT32"}],
 "live":true,"bufferId":11,"recordLayout":"STREAM_RECORD_LAYOUT_KEYED",
 "keys":[{"name":"p","dtype":"STREAM_KEY_DTYPE_FLOAT64","kind":"STREAM_KEY_KIND_ORDERED",
   "grid":{"float64Value":0.1},
   "encoding":{"form":"STREAM_KEY_ENCODING_FORM_COMPACT","compact":{
     "base":{"float64Value":0},"step":{"float64Value":0.1},
     "countDtype":"STREAM_KEY_COUNT_DTYPE_INT32"}}}]})JSON";
std::string manifestFP(const std::string& lo, const std::string& hi) {
  return R"({"version":"dc-manifest/1","id":"enc1786f",
"data":{"sources":[{"id":"d","type":"stream","stream":"fp","keys":["p"],
  "fields":["size"],"consume":"latestPerBucket"}]},
"scales":[{"id":"sx","type":"linear","domain":[0,50],"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"m","type":"line","from":"d","pipeline":"line2d@1",
  "encoding":{"x":{"scale":"sx","field":"p"},"y":{"scale":"sy","field":"size"}}}],
"fit":[{"type":"fit.fixed@1","scale":"sy","min":0,"max":10}],
"follow":{"type":"follow.live@1"},
"discover":[{"type":"discover.start@1","source":"d","lo":)" + lo + R"(,"hi":)" + hi + "}]}";
}
// The TP schema with its time key's compact base moved to step 50's time.
std::string schemaTPRebased() {
  std::string s = kSchemaTP;
  const std::string from = R"("base":{"int64Value":"1764460800000000000"})";
  const std::string to = R"("base":{"int64Value":")" + i64s(at(50)) + R"("})";
  s.replace(s.find(from), from.size(), to);
  return s;
}

void testReviewFindings() {
  std::printf("F. review findings: exact bounds, a re-encoded key, the bar cap\n");
  {
    // F1: an inclusive hi written exactly as a FLOAT64 key value (%.17g) keeps
    // that step: the manifest is parsed at full precision.
    Host h;
    check(h.mb.registerStreamSchema(kSchemaFP).ok(), "FLOAT64 compact key schema registers");
    const auto lr = h.mb.load(manifestFP("1", "1.4000000000000001"));
    check(lr.ok(), "loads [" + lr.message + "]");
    const auto qs = h.mb.takeRegionRequests();
    check(qs.size() == 1 && qs[0].x0 == 10.0 && qs[0].x1 == 15.0,
          "hi = step 14's exact value keeps step 14: " + fmtq(qs));
  }
  {
    // F2: an integer literal past 2^53 is exact (2^53 + 1 is not 2^53).
    Host h;
    h.mb.registerStreamSchema(kSchemaTP);
    const auto lr = h.mb.load(manifestTP(startTP(i64s(at(100)), i64s(at(149)))));
    check(lr.ok(), "ns integer literals load [" + lr.message + "]");
    const auto qs = h.mb.takeRegionRequests();
    check(qs.size() == 1 && qs[0].x0 == 100.0 && qs[0].x1 == 150.0,
          "integer literals are exact: steps [100,150): " + fmtq(qs));
    Host g;  // one ns past step 100 as a literal: step 100 is NOT in [lo, hi]
    g.mb.registerStreamSchema(kSchemaTP);
    g.mb.load(manifestTP(startTP(i64s(at(100) + 1), i64s(at(149)))));
    const auto gq = g.mb.takeRegionRequests();
    check(gq.size() == 1 && gq[0].x0 == 101.0,
          "a literal one ns past a step excludes it (no rounding through a double): " + fmtq(gq));
  }
  {
    // F3: a re-registered schema that moves the discover key's steps before
    // any data: the old-step request is dropped and the range asked anew.
    Host h;
    h.mb.registerStreamSchema(kSchemaTP);
    h.mb.load(manifestTP(startTP(q(at(100)), q(at(149)))));
    check(h.mb.queuedRegionRequests() == 1, "asked under the first encoding");
    const auto rr = h.mb.registerStreamSchema(schemaTPRebased());
    check(rr.ok(), "the re-based schema registers (no rows held) [" + rr.message + "]");
    const auto qs = h.mb.takeRegionRequests();
    check(qs.size() == 1 && qs[0].x0 == 50.0 && qs[0].x1 == 100.0 &&
              qs[0].ranges.size() == 1 && qs[0].ranges[0].lo.i == at(100) &&
              qs[0].ranges[0].hi.i == at(149),
          "only the new-step request remains, for the same times: " + fmtq(qs));
    check(fmt(h.mb.regionsInFlight("d")) == "[50,100)",
          "nothing in flight under the old steps: " + fmt(h.mb.regionsInFlight("d")));
  }
  {
    // F5: a bar range is capped at the holdable ordinals.
    Host h;
    h.mb.registerStreamSchema(kSchemaBars);
    h.mb.load(manifestBars(R"([{"type":"discover.start@1","source":"bars","lo":0,"hi":1e15}])"));
    const auto qs = h.mb.takeRegionRequests();
    check(qs.size() == 1 && qs[0].x0 == 0.0 && qs[0].x1 == 16777217.0,
          "lo 0, hi 1e15 asks bars [0, 2^24 + 1) only: " + fmtq(qs));
  }
}

}  // namespace

int main() {
  testAcceptance();
  testReply();
  testBars();
  testBound();
  testRefusals();
  testReviewFindings();
  std::printf("\n%s (%d failed)\n", g_fail ? "FAIL" : "PASS", g_fail);
  return g_fail ? 1 : 0;
}
