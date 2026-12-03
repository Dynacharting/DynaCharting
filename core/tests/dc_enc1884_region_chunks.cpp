// ENC-1884 — a region reply in parts: records per chunk, then the answer
// (specs/2026-12-01-chart-fill/SPEC.md D-q "the region streams in
// progressively", D-s, §2.2 I4). addRegionRecords merges a chunk per key and
// draws it, discovering nothing and retiring nothing; answerRegion discovers
// the region's ranges and retires the requests they overlap, adding nothing.
//
// What it proves:
//   A. (acceptance) Records added before the answer are held and drawn (the
//      source's columns and its line's render bytes carry them), while the
//      request stays in flight and its space undiscovered — panning away and
//      back asks for nothing. Only the answer retires it and discovers the
//      space; after it, nothing is asked for again.
//   B. (acceptance) Records added and never answered (the reply failed): the
//      space stays undiscovered and the request in flight, so the host asks
//      it again; the re-sent reply's records merge per key (no duplicate rows,
//      the higher watermark wins) and its answer retires the request.
//      Control: a refused chunk retires nothing, unlike a refused
//      ingestRegionRanges, which retires and re-asks at once (ENC-1785).
//   C. (acceptance) ingestRegionRanges(records) == addRegionRecords(records)
//      then answerRegion: same rows, same merged state, same discovered and
//      in-flight space, same render bytes, same requests queued afterwards —
//      for a reply with records and an empty (not-ingested) one; and several
//      chunks equal one.
//   D. Refusals, by name and with nothing changed: answerRegion with no
//      manifest, an [x][fields] stream, a malformed range; addRegionRecords of a
//      record outside the ranges. answerRegion reports 0 records.
//   F. (ENC-1929) With two sources bound to one stream, every chunk call's
//      parsedRecords is the records on the wire, counted once — ingestedRecords
//      is twice that (the per-source fan-out) — and summed over a reply's
//      chunks it equals the reply's record count. answerRegion, a refused chunk
//      and a stale (ENC-1916) chunk report 0. Control: one source, the two agree.
#include "dc/commands/CommandProcessor.hpp"
#include "dc/manifest/KeyedRecords.hpp"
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

// The two-key stream of ENC-1785's test: time (int64 ns, COMPACT, one-minute
// step) x price (float64, FULL) x side (categorical). One field.
const std::string kSchema = R"JSON({"name":"tp","kind":"depth-heatmap",
 "fields":[{"name":"size","dtype":"STREAM_FIELD_DTYPE_FLOAT32"}],
 "live":true,"bufferId":9,"recordLayout":"STREAM_RECORD_LAYOUT_KEYED",
 "keys":[{"name":"time","dtype":"STREAM_KEY_DTYPE_INT64","kind":"STREAM_KEY_KIND_ORDERED",
   "grid":{"int64Value":"60000000000"},"eventTime":true,
   "encoding":{"form":"STREAM_KEY_ENCODING_FORM_COMPACT","compact":{
     "base":{"int64Value":"1764460800000000000"},"step":{"int64Value":"60000000000"},
     "countDtype":"STREAM_KEY_COUNT_DTYPE_INT32"}}},
  {"name":"price","dtype":"STREAM_KEY_DTYPE_FLOAT64","kind":"STREAM_KEY_KIND_ORDERED",
   "grid":{"float64Value":0.25},"encoding":{}},
  {"name":"side","dtype":"STREAM_KEY_DTYPE_INT64","kind":"STREAM_KEY_KIND_CATEGORICAL",
   "encoding":{},"labels":["bid","ask"]}]})JSON";
const std::string kManifest = R"({"version":"dc-manifest/1","id":"enc1884",
"data":{"sources":[{"id":"d","type":"stream","stream":"tp","keys":["time","price","side"],
  "fields":["size"],"consume":"latestPerBucket"}]},
"scales":[{"id":"sx","type":"linear","domain":[0,50],"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"m","type":"line","from":"d","pipeline":"line2d@1",
  "encoding":{"x":{"scale":"sx","field":"time"},"y":{"scale":"sy","field":"price"}}}],
"fit":[{"type":"fit.fixed@1","scale":"sy","min":90,"max":110}],
"follow":{"type":"follow.live@1"},
"discover":[{"type":"discover.onEnter@1","source":"d"}]})";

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
// Steps [from, to), two price levels each.
std::vector<Rec> grid(int from, int to, std::int64_t wm = 10, float add = 0.0f) {
  std::vector<Rec> out;
  for (int n = from; n < to; ++n) {
    out.push_back({n, 100.0, 0, add + 1.0f + static_cast<float>(n % 7), wm});
    out.push_back({n, 100.25, 1, add + 2.0f + static_cast<float>(n % 5), wm});
  }
  return out;
}
bool live(Host& h, const std::vector<Rec>& rs) {
  const auto f = frame(9, recs(rs));
  return h.mb.ingestFrame(f.data(), f.size()).result.ok();
}
dc::ManifestResult pan(Host& h, double dx) {
  dc::ViewportInput in;
  in.op = dc::ViewportInput::Op::Pan;
  in.dx = dx;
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
std::vector<std::uint8_t> columnBytes(const Host& h, const char* col) {
  const auto id = h.mb.manifest()->columnBufferId("d", col);
  if (!id) return {};
  const auto cs = h.mb.columnSource();
  const std::uint8_t* p = cs.data(*id);
  return p ? std::vector<std::uint8_t>(p, p + cs.size(*id)) : std::vector<std::uint8_t>{};
}
// Every render-store buffer's bytes, in id order: what the line draws from.
std::string renderBytes(const Host& h) {
  std::string out;
  const dc::Id base = dc::ManifestSceneBinding::kIdBase;
  for (dc::Id id = base; id < base + 200000; ++id) {
    const std::uint32_t n = h.store.getCpuDataSize(id);
    if (!n) continue;
    out += std::to_string(id) + ":" + std::to_string(n) + ":";
    out.append(reinterpret_cast<const char*>(h.store.getCpuData(id)), n);
  }
  return out;
}
std::string stateJson(const Host& h) {
  return dc::ManifestSceneBinding::diagnosticKeyedStateJson(h.mb.diagnosticKeyedState("tp"));
}

// Answer every queued request EMPTY with the ranges it carried.
void drainEmpty(Host& h) {
  for (const auto& q : h.mb.takeRegionRequests())
    (void)h.mb.ingestRegionRanges("tp", dc::keyRangesJson(q.ranges), nullptr, 0);
}

// Live steps 100..119, the first look answered empty, then one window back:
// exactly one request in flight, over steps [n0, n1).
struct Asked {
  int n0{0}, n1{0};
  std::string ranges;
  bool ok{false};
};
Asked setupAsked(Host& h, const std::string& manifest = kManifest) {
  Asked a;
  if (!h.mb.registerStreamSchema(kSchema).ok() || !h.mb.load(manifest).ok()) return a;
  if (!live(h, grid(100, 120))) return a;
  drainEmpty(h);
  if (!pan(h, -1.0).ok()) return a;
  const auto q = h.mb.takeRegionRequests();
  if (q.size() != 1 || q[0].ranges.size() != 1) return a;
  a.n0 = static_cast<int>(q[0].x0);
  a.n1 = static_cast<int>(q[0].x1);
  a.ranges = dc::keyRangesJson(q[0].ranges);
  a.ok = a.n1 - a.n0 >= 4;
  return a;
}

// ===========================================================================
void testDrawnBeforeAnswer() {
  std::printf("A. records added before the answer are drawn; only the answer retires\n");
  Host h;
  const Asked a = setupAsked(h);
  check(a.ok, "one request in flight, one window before the live data");
  if (!a.ok) return;
  const int mid = (a.n0 + a.n1) / 2;
  const std::string discovered = fmt(h.mb.discoveredExtents("d"));
  const std::string render0 = renderBytes(h);
  const std::size_t rows0 = h.mb.rowCount("d");

  auto p = recs(grid(a.n0, mid, 5));
  auto r = h.mb.addRegionRecords("tp", a.ranges, p.data(), p.size());
  check(r.result.ok() && r.ingestedRecords == 2u * static_cast<unsigned>(mid - a.n0),
        "the first chunk merges" + (r.result.ok() ? std::string() : ": " + r.result.message));
  check(h.mb.rowCount("d") == rows0 + 2u * static_cast<unsigned>(mid - a.n0),
        "its rows are held: " + std::to_string(h.mb.rowCount("d")));
  std::vector<float> t(columnBytes(h, "time").size() / 4);
  std::memcpy(t.data(), columnBytes(h, "time").data(), 4 * t.size());
  check(!t.empty() && t.front() == static_cast<float>(a.n0),
        "the source's first row is the chunk's first step");
  check(renderBytes(h) != render0, "and the line's render bytes moved: the chunk is drawn");
  check(h.mb.regionsInFlight("d").size() == 1, "the request is still in flight");
  check(fmt(h.mb.discoveredExtents("d")) == discovered,
        "and its space is NOT discovered: " + fmt(h.mb.discoveredExtents("d")));
  check(h.mb.queuedRegionRequests() == 0, "nothing is asked");
  pan(h, 0.3);
  pan(h, -0.3);
  check(h.mb.queuedRegionRequests() == 0, "panning away and back asks for nothing (in flight)");

  p = recs(grid(mid, a.n1, 5));
  r = h.mb.addRegionRecords("tp", a.ranges, p.data(), p.size());
  check(r.result.ok(), "the second chunk merges");
  check(h.mb.rowCount("d") == 40u + 2u * static_cast<unsigned>(a.n1 - a.n0),
        "every step of the region is held");
  check(h.mb.regionsInFlight("d").size() == 1, "still in flight after the last chunk");

  r = h.mb.answerRegion("tp", a.ranges);
  check(r.result.ok() && r.ingestedRecords == 0,
        "the answer is accepted and adds nothing" +
            (r.result.ok() ? std::string() : ": " + r.result.message));
  check(h.mb.regionsInFlight("d").empty(), "the answer retires the request");
  check(fmt(h.mb.discoveredExtents("d")) == "[" + std::to_string(a.n0) + ",120)",
        "and discovers its space: " + fmt(h.mb.discoveredExtents("d")));
  pan(h, 0.3);
  pan(h, -0.3);
  check(h.mb.queuedRegionRequests() == 0, "after it nothing is asked for again");
}

void testFailedReply() {
  std::printf("B. records added and never answered: the space is asked again\n");
  Host h;
  const Asked a = setupAsked(h);
  check(a.ok, "one request in flight");
  if (!a.ok) return;
  const std::string discovered = fmt(h.mb.discoveredExtents("d"));
  const int mid = (a.n0 + a.n1) / 2;
  auto p = recs(grid(a.n0, mid, 5));
  check(h.mb.addRegionRecords("tp", a.ranges, p.data(), p.size()).result.ok(),
        "a chunk merges; then the reply fails (no answer)");
  check(fmt(h.mb.discoveredExtents("d")) == discovered,
        "the space stays undiscovered: " + fmt(h.mb.discoveredExtents("d")));
  const auto fl = h.mb.regionsInFlight("d");
  check(fl.size() == 1 && fl[0].x0 == a.n0 && fl[0].x1 == a.n1,
        "and the request stays in flight, whole, for the host to ask again: " + fmt(fl));
  const std::size_t held = h.mb.rowCount("d");

  // The host asks again; the new reply re-sends every record (the first ones at
  // a higher watermark), then answers.
  p = recs(grid(a.n0, a.n1, 6, 100.0f));
  auto r = h.mb.addRegionRecords("tp", a.ranges, p.data(), p.size());
  check(r.result.ok() && r.replacedRows == 2u * static_cast<unsigned>(mid - a.n0),
        "the re-sent reply merges per key: the earlier chunk's rows are replaced, not doubled");
  check(h.mb.rowCount("d") == held + 2u * static_cast<unsigned>(a.n1 - mid),
        "one row per key tuple: " + std::to_string(h.mb.rowCount("d")));
  check(has(stateJson(h), "\"watermark\":\"6\"") && !has(stateJson(h), "\"watermark\":\"5\""),
        "the higher watermark won every key");
  check(h.mb.answerRegion("tp", a.ranges).result.ok() && h.mb.regionsInFlight("d").empty(),
        "its answer retires the request");

  // Control: a refused chunk retires nothing (it is part of a reply that has
  // not ended), unlike a refused whole reply (ENC-1785 review F3).
  Host c;
  const Asked b = setupAsked(c);
  auto bad = grid(b.n0, b.n1, 5);
  bad.push_back({b.n1, 100.0, 0, 9.0f, 5});
  p = recs(bad);
  r = c.mb.addRegionRecords("tp", b.ranges, p.data(), p.size());
  check(!r.result.ok() && has(r.result.message, "addRegionRecords") &&
            has(r.result.message, "outside the region"),
        "control: a chunk with a record outside the ranges is refused: " + r.result.message);
  check(c.mb.rowCount("d") == 40 && c.mb.regionsInFlight("d").size() == 1 &&
            c.mb.queuedRegionRequests() == 0,
        "control: nothing merged, the request still in flight, nothing re-asked");
  r = c.mb.ingestRegionRanges("tp", b.ranges, p.data(), p.size());
  check(!r.result.ok() && c.mb.regionsInFlight("d").size() == 1 &&
            c.mb.queuedRegionRequests() == 1,
        "control: the same records as one reply retire it and ask again at once");
}

struct Snap {
  std::size_t rows;
  std::string time, price, size, state, discovered, inFlight, render, asked;
};
Snap snap(Host& h) {
  Snap s;
  s.rows = h.mb.rowCount("d");
  auto str = [](const std::vector<std::uint8_t>& v) { return std::string(v.begin(), v.end()); };
  s.time = str(columnBytes(h, "time"));
  s.price = str(columnBytes(h, "price"));
  s.size = str(columnBytes(h, "size"));
  s.state = stateJson(h);
  s.discovered = fmt(h.mb.discoveredExtents("d"));
  s.inFlight = fmt(h.mb.regionsInFlight("d"));
  s.render = renderBytes(h);
  pan(h, -1.0);  // and what each asks next, one more window back
  s.asked = h.mb.takeRegionRequestsJson();
  return s;
}
bool same(const Snap& x, const Snap& y, std::string& why) {
  why.clear();
  if (x.rows != y.rows) why += " rows";
  if (x.time != y.time || x.price != y.price || x.size != y.size) why += " columns";
  if (x.state != y.state) why += " merged-state";
  if (x.discovered != y.discovered) why += " discovered(" + x.discovered + "|" + y.discovered + ")";
  if (x.inFlight != y.inFlight) why += " in-flight";
  if (x.render != y.render) why += " render-bytes";
  if (x.asked != y.asked) why += " next-requests(" + x.asked + "|" + y.asked + ")";
  return why.empty();
}

void testEquivalence() {
  std::printf("C. ingestRegionRanges == addRegionRecords then answerRegion\n");
  for (int mode = 0; mode < 3; ++mode) {
    const char* what = mode == 0 ? "a reply with records" : mode == 1 ? "an empty reply"
                                                                       : "three chunks";
    Host one, two;
    const Asked a = setupAsked(one);
    const Asked b = setupAsked(two);
    check(a.ok && b.ok && a.ranges == b.ranges, std::string(what) + ": two identical views");
    if (!a.ok || !b.ok) continue;
    std::vector<Rec> rs = mode == 1 ? std::vector<Rec>{} : grid(a.n0, a.n1, 5);
    const auto p = recs(rs);
    auto r1 = one.mb.ingestRegionRanges("tp", a.ranges, p.empty() ? nullptr : p.data(), p.size());
    check(r1.result.ok(), std::string(what) + ": ingestRegionRanges accepted");
    if (mode == 2) {
      const std::size_t stride = p.size() / rs.size();
      const std::size_t k = rs.size();
      const std::size_t cuts[4] = {0, k / 3, 2 * k / 3, k};
      for (int c = 0; c < 3; ++c) {
        auto r = two.mb.addRegionRecords("tp", b.ranges, p.data() + cuts[c] * stride,
                                         (cuts[c + 1] - cuts[c]) * stride);
        check(r.result.ok(), std::string(what) + ": chunk " + std::to_string(c) + " merges");
      }
    } else {
      auto r2 = two.mb.addRegionRecords("tp", b.ranges, p.empty() ? nullptr : p.data(), p.size());
      check(r2.result.ok() && r2.ingestedRecords == r1.ingestedRecords,
            std::string(what) + ": addRegionRecords takes the same records");
    }
    check(two.mb.answerRegion("tp", b.ranges).result.ok(), std::string(what) + ": answered");
    std::string why;
    const Snap s1 = snap(one), s2 = snap(two);
    check(same(s1, s2, why), std::string(what) + ": the same end state" + why);
  }
  // Control: the comparison can see a difference — records added and NOT
  // answered do not equal the whole reply.
  Host one, two;
  const Asked a = setupAsked(one);
  const Asked b = setupAsked(two);
  const auto p = recs(grid(a.n0, a.n1, 5));
  (void)one.mb.ingestRegionRanges("tp", a.ranges, p.data(), p.size());
  (void)two.mb.addRegionRecords("tp", b.ranges, p.data(), p.size());
  std::string why;
  const Snap s1 = snap(one), s2 = snap(two);
  const bool equal = same(s1, s2, why);
  check(!equal && has(why, "discovered") && has(why, "in-flight") &&
            !has(why, "columns") && !has(why, "merged-state"),
        "control: unanswered, the same rows but not the same space:" + why);
}

void testRefusals() {
  std::printf("D. refusals, by name, with nothing changed\n");
  {
    Host h;
    auto r = h.mb.answerRegion("tp", std::vector<dc::KeyRange>{});
    check(!r.result.ok() && has(r.result.message, "answerRegion") &&
              has(r.result.message, "no manifest"),
          "answerRegion with no manifest: " + r.result.message);
  }
  Host h;
  const Asked a = setupAsked(h);
  check(a.ok, "one request in flight");
  auto r = h.mb.answerRegion("tp", R"([{"key":"nope","lo":{"int64Value":"1"},"hi":{"int64Value":"2"}}])");
  check(!r.result.ok() && has(r.result.message, "answerRegion"),
        "a range over no key is refused: " + r.result.message);
  check(h.mb.regionsInFlight("d").size() == 1, "and retired nothing");
  r = h.mb.answerRegion("bars", "[]");
  check(!r.result.ok() && has(r.result.message, "answerRegion"),
        "an unknown stream is refused: " + r.result.message);
  r = h.mb.addRegionRecords("tp", "not json", nullptr, 0);
  check(!r.result.ok() && has(r.result.message, "addRegionRecords"),
        "addRegionRecords with malformed ranges is refused: " + r.result.message);

  Host x;  // an [x][fields] stream has no keys to range over
  const std::string bars = R"({"name":"bars","kind":"ohlc","fields":[{"name":"c",
    "dtype":"STREAM_FIELD_DTYPE_FLOAT32"}],"live":true,"bufferId":7,
    "timeBasis":{"baseMs":"0","periodMs":"60000"}})";
  const std::string m = R"({"version":"dc-manifest/1","id":"x","data":{"sources":[{"id":"b",
    "type":"stream","stream":"bars","fields":["c"],"consume":"append"}]},"scales":[{"id":"sx","type":"linear",
    "domain":[0,10],"range":"width"},{"id":"sy","type":"linear","range":"height"}],
    "marks":[{"id":"m","type":"line","from":"b","pipeline":"line2d@1","encoding":{
    "x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"c"}}}],
    "fit":[{"type":"fit.fixed@1","scale":"sy","min":0,"max":200}],
    "follow":{"type":"follow.live@1"}})";
  const auto rs = x.mb.registerStreamSchema(bars);
  const auto lm = rs.ok() ? x.mb.load(m) : rs;
  check(lm.ok(), "an [x][fields] view loads" + (lm.ok() ? std::string() : ": " + lm.message));
  r = x.mb.answerRegion("bars", std::vector<dc::KeyRange>{});
  check(!r.result.ok() && has(r.result.message, "[x][fields]"),
        "answerRegion on an [x][fields] stream is refused: " + r.result.message);
  r = x.mb.addRegionRecords("bars", std::vector<dc::KeyRange>{}, nullptr, 0);
  check(!r.result.ok() && has(r.result.message, "[x][fields]"),
        "and so is addRegionRecords: " + r.result.message);

  // ENC-1929 (review): the [x][fields] ingestRegion reports parsedRecords too,
  // before the fan-out — two sources of the bars stream.
  Host y;
  std::string m2 = m;
  const std::string src = R"("consume":"append"}]})";
  const auto at = m2.find(src);
  check(at != std::string::npos, "F[x]: the bars manifest has a source to add a second beside");
  if (at == std::string::npos) return;
  m2.replace(at, src.size(),
             R"("consume":"append"},{"id":"b2","type":"stream","stream":"bars","fields":["c"],"consume":"append"}]})");
  const auto ry = y.mb.registerStreamSchema(bars);
  const auto ly = ry.ok() ? y.mb.load(m2) : ry;
  check(ly.ok(), "F[x]: two sources of an [x][fields] stream load" +
                     (ly.ok() ? std::string() : ": " + ly.message));
  W xs;
  for (int i = 0; i < 3; ++i) {
    xs.f32(static_cast<float>(i));
    xs.f32(100.0f + i);
  }
  r = y.mb.ingestRegion("bars", 0.0, 3.0, xs.b.data(), xs.b.size());
  check(r.result.ok() && r.parsedRecords == 3 && r.ingestedRecords == 6,
        "F[x]: ingestRegion([x][fields]) parsed " + std::to_string(r.parsedRecords) +
            " of 3 wire records, ingested " + std::to_string(r.ingestedRecords) +
            (r.result.ok() ? std::string() : ": " + r.result.message));
}

void testDroppedBeforeAnswer() {
  std::printf("E. rows dropped between a chunk and its answer are not discovered (review)\n");
  {
    // Reload between the chunks and the answer: the first chunk's rows are
    // gone. Without the fix the answer marked [n0, n1) discovered with only the
    // second chunk held — discovered-and-empty, never asked again.
    Host h;
    const Asked a = setupAsked(h);
    check(a.ok, "reload: one request in flight");
    if (!a.ok) return;
    const int mid = (a.n0 + a.n1) / 2;
    auto p = recs(grid(a.n0, mid, 5));
    check(h.mb.addRegionRecords("tp", a.ranges, p.data(), p.size()).result.ok(), "reload: chunk 1");
    check(h.mb.load(kManifest).ok() && live(h, grid(100, 120)), "reload: the view is reloaded");
    (void)h.mb.takeRegionRequests();  // the reloaded view's own asks
    const std::size_t rows = h.mb.rowCount("d");
    p = recs(grid(mid, a.n1, 5));
    check(h.mb.addRegionRecords("tp", a.ranges, p.data(), p.size()).result.ok(), "reload: chunk 2");
    check(h.mb.rowCount("d") == rows + 2u * static_cast<unsigned>(a.n1 - mid),
          "reload: only chunk 2's rows are held");
    check(h.mb.answerRegion("tp", a.ranges).result.ok(), "reload: the answer is accepted");
    bool hole = false;
    for (const auto& e : h.mb.discoveredExtents("d"))
      hole = hole || (e.x0 < mid && a.n0 < e.x1);
    check(!hole, "reload: chunk 1's lost steps are NOT discovered: " +
                     fmt(h.mb.discoveredExtents("d")));
    // A re-send nobody asked for still discovers nothing there (it may be the
    // stale reply's own tail)...
    p = recs(grid(a.n0, a.n1, 6));
    check(h.mb.addRegionRecords("tp", a.ranges, p.data(), p.size()).result.ok() &&
              h.mb.answerRegion("tp", a.ranges).result.ok(),
          "reload: an unasked re-send is accepted");
    hole = false;
    for (const auto& e : h.mb.discoveredExtents("d")) hole = hole || (e.x0 < mid && a.n0 < e.x1);
    check(!hole, "reload: and discovers none of the lost steps");
    // ...but once the view asks for that space again, its answer discovers it.
    check(pan(h, -1.0).ok(), "reload: pan back into the lost space");
    const auto q = h.mb.takeRegionRequests();
    bool asked = false;
    for (const auto& r : q) {
      asked = asked || (r.x0 <= a.n0 && r.x1 >= mid);
      (void)h.mb.answerRegion("tp", dc::keyRangesJson(r.ranges));
    }
    check(asked, "reload: the lost steps are asked again");
    bool covered = false;
    for (const auto& e : h.mb.discoveredExtents("d"))
      covered = covered || (e.x0 <= a.n0 && e.x1 >= a.n1);
    check(covered, "reload: and that answer discovers them: " + fmt(h.mb.discoveredExtents("d")));
  }
  {
    // Review (2nd pass): a stale chunk from before a load must not swallow the
    // answer to a request issued after it. A discover.start@1 view with no live
    // data asks its starting range ONCE per load: swallowing that answer left
    // it undiscovered for good.
    Host h;
    const Asked a = setupAsked(h);
    check(a.ok, "start: one request in flight");
    if (!a.ok) return;
    auto p = recs(grid(a.n0, a.n1, 5));
    check(h.mb.addRegionRecords("tp", a.ranges, p.data(), p.size()).result.ok(),
          "start: a chunk, never answered");
    const std::int64_t base = 1764460800000000000LL, step = 60000000000LL;
    const std::string onEnter = R"([{"type":"discover.onEnter@1","source":"d"}])";
    std::string startManifest = kManifest;
    startManifest.replace(startManifest.find(onEnter), onEnter.size(),
                          R"([{"type":"discover.start@1","source":"d","lo":")" +
                              std::to_string(base + a.n0 * step) + R"(","hi":")" +
                              std::to_string(base + (a.n1 - 1) * step) + R"("}])");
    const auto ld = h.mb.load(startManifest);
    check(ld.ok(), "start: a discover.start@1 view over the same steps loads" +
                       (ld.ok() ? std::string() : ": " + ld.message));
    const auto q = h.mb.takeRegionRequests();
    check(q.size() == 1, "start: it asks its starting range");
    if (q.size() != 1) return;
    p = recs(grid(a.n0, a.n1, 6));
    const std::string r = dc::keyRangesJson(q[0].ranges);
    check(h.mb.addRegionRecords("tp", r, p.data(), p.size()).result.ok() &&
              h.mb.answerRegion("tp", r).result.ok(),
          "start: answered with records");
    bool covered = false;
    for (const auto& e : h.mb.discoveredExtents("d"))
      covered = covered || (e.x0 <= q[0].x0 && e.x1 >= q[0].x1);
    check(covered, "start: its range IS discovered: " + fmt(h.mb.discoveredExtents("d")));
  }
  {
    // evictOutside between the chunks and the answer drops the region's rows.
    Host h;
    const Asked a = setupAsked(h);
    check(a.ok, "evict: one request in flight");
    if (!a.ok) return;
    auto p = recs(grid(a.n0, a.n1, 5));
    check(h.mb.addRegionRecords("tp", a.ranges, p.data(), p.size()).result.ok(), "evict: chunk");
    const int keepFrom = (a.n0 + a.n1) / 2;
    check(h.mb.evictOutside("d", keepFrom, 200).result.ok(), "evict: rows before the middle dropped");
    check(h.mb.answerRegion("tp", a.ranges).result.ok(), "evict: the answer is accepted");
    const auto again = h.mb.takeRegionRequests();
    check(again.size() == 1 && again[0].x0 <= a.n0 + 1 && again[0].x1 == keepFrom,
          "evict: it retired the request, and the dropped steps are asked again at once");
    bool hole = false, kept = false;
    for (const auto& e : h.mb.discoveredExtents("d")) {
      hole = hole || (e.x0 < keepFrom && a.n0 < e.x1);
      kept = kept || (e.x0 <= keepFrom && e.x1 >= a.n1);
    }
    check(!hole && kept, "evict: only the steps whose rows survived are discovered: " +
                             fmt(h.mb.discoveredExtents("d")));
    // Control: the same with no eviction discovers the whole region (A), and a
    // plain answer with no chunk added is untouched by this bookkeeping.
    Host c;
    const Asked b = setupAsked(c);
    check(c.mb.evictOutside("d", keepFrom, 200).result.ok() &&
              c.mb.answerRegion("tp", b.ranges).result.ok(),
          "evict control: no chunk added, evict, then answer");
    bool whole = false;
    for (const auto& e : c.mb.discoveredExtents("d")) whole = whole || (e.x0 <= b.n0 && e.x1 >= b.n1);
    check(whole, "evict control: an answer with no chunks discovers its whole range: " +
                     fmt(c.mb.discoveredExtents("d")));
  }
}

// ENC-1929: two sources bound to one stream. ingestedRecords counts each
// record once per bound source; parsedRecords counts the wire records once.
void testParsedCount() {
  std::printf("F. parsedRecords is the wire record count, before the per-source fan-out\n");
  std::string twoSources = kManifest;
  const std::string first = R"("consume":"latestPerBucket"}]})";
  const auto at = twoSources.find(first);
  check(at != std::string::npos, "F: the manifest has one source to add a second beside");
  if (at == std::string::npos) return;
  twoSources.replace(at, first.size(),
                     R"("consume":"latestPerBucket"},{"id":"e","type":"stream","stream":"tp",)"
                     R"("keys":["time","price","side"],"fields":["size"],"consume":"latestPerBucket"}]})");

  Host h;
  const Asked a = setupAsked(h, twoSources);
  check(a.ok, "F: two sources of one stream load; one request in flight");
  if (!a.ok) return;
  check(h.mb.rowCount("e") == h.mb.rowCount("d") && h.mb.rowCount("e") == 40,
        "F: the live frame fanned out to both sources");

  const int mid = (a.n0 + a.n1) / 2;
  const auto c1 = grid(a.n0, mid, 5), c2 = grid(mid, a.n1, 5);
  const std::size_t wire = c1.size() + c2.size();
  auto p = recs(c1);
  auto r = h.mb.addRegionRecords("tp", a.ranges, p.data(), p.size());
  check(r.result.ok() && r.parsedRecords == c1.size() && r.ingestedRecords == 2 * c1.size(),
        "F: chunk 1 parsed " + std::to_string(r.parsedRecords) + " of " +
            std::to_string(c1.size()) + " wire records (ingested " +
            std::to_string(r.ingestedRecords) + ", fanned out to 2 sources)");
  std::size_t sum = r.parsedRecords;
  p = recs(c2);
  r = h.mb.addRegionRecords("tp", a.ranges, p.data(), p.size());
  check(r.result.ok() && r.parsedRecords == c2.size() && r.ingestedRecords == 2 * c2.size(),
        "F: chunk 2 parsed its own wire records, once");
  sum += r.parsedRecords;
  r = h.mb.answerRegion("tp", a.ranges);
  check(r.result.ok() && r.parsedRecords == 0, "F: the answer parses nothing");
  sum += r.parsedRecords;
  check(sum == wire, "F: summed over the reply, parsedRecords is the reply's record count: " +
                         std::to_string(sum) + " == " + std::to_string(wire));
  check(h.mb.rowCount("d") == h.mb.rowCount("e") && h.mb.rowCount("d") == 40 + wire,
        "F: and both sources hold every record");

  // The whole-reply form and the named (ENC-1916) forms report the same.
  {
    Host w;
    const Asked b = setupAsked(w, twoSources);
    p = recs(grid(b.n0, b.n1, 5));
    const std::size_t k = p.size() / (4 + 8 + 8 + 4 + 8);
    r = w.mb.ingestRegionRanges("tp", b.ranges, p.data(), p.size());
    check(b.ok && r.result.ok() && r.parsedRecords == k && r.ingestedRecords == 2 * k,
          "F: ingestRegionRanges parses " + std::to_string(r.parsedRecords) + " == " +
              std::to_string(k));
  }
  {
    Host n;
    if (!n.mb.registerStreamSchema(kSchema).ok() || !n.mb.load(twoSources).ok() ||
        !live(n, grid(100, 120))) {
      check(false, "F: named: setup");
      return;
    }
    drainEmpty(n);
    (void)pan(n, -1.0);
    const auto q = n.mb.takeRegionRequests();
    check(q.size() == 1, "F: named: one request");
    if (q.size() != 1) return;
    const std::string rg = dc::keyRangesJson(q[0].ranges);
    const std::string ids = "[" + std::to_string(q[0].id) + "]";
    const auto rs = grid(static_cast<int>(q[0].x0), static_cast<int>(q[0].x1), 5);
    p = recs(rs);
    r = n.mb.addRegionRecords("tp", rg, p.data(), p.size(), ids);
    check(r.result.ok() && !r.stale && r.parsedRecords == rs.size() &&
              r.ingestedRecords == 2 * rs.size(),
          "F: named: a chunk parses its wire records once");
    r = n.mb.answerRegion("tp", rg, ids);
    check(r.result.ok() && !r.stale && r.parsedRecords == 0, "F: named: the answer parses none");
    r = n.mb.addRegionRecords("tp", rg, p.data(), p.size(), ids);
    check(r.result.ok() && r.stale && r.parsedRecords == 0 && r.ingestedRecords == 0,
          "F: named: a stale chunk is not parsed (0)");
  }
  // Refused: nothing parsed is reported, even though the payload decoded.
  {
    Host c;
    const Asked b = setupAsked(c, twoSources);
    auto bad = grid(b.n0, b.n1, 5);
    bad.push_back({b.n1, 100.0, 0, 9.0f, 5});
    p = recs(bad);
    r = c.mb.addRegionRecords("tp", b.ranges, p.data(), p.size());
    check(b.ok && !r.result.ok() && r.parsedRecords == 0, "F: a refused chunk reports 0 parsed");
  }
  // Control: with ONE source the two counts agree, so the two-source split is
  // what the check above observes, not a different counting rule.
  {
    Host o;
    const Asked b = setupAsked(o);
    p = recs(grid(b.n0, b.n1, 5));
    r = o.mb.addRegionRecords("tp", b.ranges, p.data(), p.size());
    check(b.ok && r.result.ok() && r.parsedRecords == r.ingestedRecords && r.parsedRecords > 0,
          "F control: one source: parsed == ingested == " + std::to_string(r.parsedRecords));
  }
}

}  // namespace

int main() {
  testDrawnBeforeAnswer();
  testFailedReply();
  testEquivalence();
  testRefusals();
  testDroppedBeforeAnswer();
  testParsedCount();
  std::printf("%s (%d failure%s)\n", g_fail ? "FAILED" : "OK", g_fail, g_fail == 1 ? "" : "s");
  return g_fail ? 1 : 0;
}
