// ENC-1895 — the VIEW manifest declares a compact base for a gridded FULL key
// (Nick, 2026-12-02 15:16Z call; amends specs/2026-12-01-chart-fill/SPEC.md
// D-m; LIMITATIONS.md DC-L-1895). krn's manifest says how to compute, not what
// to show, so krn sends its event-time key FULL (int64 ns) with a grid (the
// bucket period) and no compact form. The view declares where step 0 is:
//
//   "keyForm": {"time": {"form": "compact", "base": "<int64 ns>"}}
//
// and the binding treats the key as offering that compact form (step = the
// schema's grid), carried FULL: records are converted to step counts on ingest,
// and region requests stay in the key's own units.
//
// What it proves (every section fails before ENC-1895: the manifest's object
// form of keyForm was refused as "must be string"):
//   A. The declaration binds; the schema in effect offers base + grid; the
//      registered (wire) schema is unchanged; a manifest without it reverts.
//   B. 120 one-minute bars in 2026 land on 120 distinct, exact step positions.
//      Control: a base at the epoch puts them past 2^24 steps and they are
//      refused, by name — the base is what makes them holdable.
//   C. discover.start@1: asked before data, in steps from the declared base,
//      the request's range in ns (the key's own units).
//   D. discover.onEnter@1: panning back requests history in ns, and the
//      reply (FULL ns records) is drawn at its steps.
//   E. play.frames@1 plays along the declared key: one grid step is one frame,
//      and playState reports base + n * grid in ns.
//   F. The time axis: scale.time@1's clock is the declared base and the grid.
//   G. Refusals, by name, in either order: a schema that offers its own compact
//      form; a key with no grid; a CATEGORICAL key; an unreadable base; two
//      sources on one stream declaring different bases (the same base binds);
//      a plain `compact` with no base on such a key, whose message now says how
//      to declare one. A record off the declared lattice is refused at ingest.
//   H. The schema-declared compact path is unchanged.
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
#include <limits>
#include <set>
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
std::string i64s(std::int64_t v) { return std::to_string(v); }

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

// 2026-10-22 00:00:00 UTC, the declared base; one-minute grid (krn's bucket
// period). 14:30 is step 870.
constexpr std::int64_t kBase = 1792627200LL * 1000000000LL;
constexpr std::int64_t kMin = 60LL * 1000000000LL;
std::int64_t at(std::int64_t n) { return kBase + n * kMin; }

// krn's shape: time is event time, int64 ns, FULL, with a one-minute grid and
// NO compact form. price is a second ordered key (FLOAT64, FULL).
std::string schema(const std::string& timeExtra = "", const std::string& timeEnc = "{}",
                   bool grid = true, bool categorical = false) {
  return std::string(R"JSON({"name":"tp","kind":"trades",
 "fields":[{"name":"size","dtype":"STREAM_FIELD_DTYPE_FLOAT32"}],
 "live":true,"bufferId":9,"recordLayout":"STREAM_RECORD_LAYOUT_KEYED",
 "keys":[{"name":"time","dtype":"STREAM_KEY_DTYPE_INT64",)JSON") +
         (categorical ? R"("kind":"STREAM_KEY_KIND_CATEGORICAL","labels":["a"],)"
                      : R"("kind":"STREAM_KEY_KIND_ORDERED","eventTime":true,)") +
         (grid ? R"("grid":{"int64Value":"60000000000"},)" : "") + timeExtra +
         R"("encoding":)" + timeEnc + R"JSON(},
  {"name":"price","dtype":"STREAM_KEY_DTYPE_FLOAT64","kind":"STREAM_KEY_KIND_ORDERED",
   "grid":{"float64Value":0.25},"encoding":{}}]})JSON";
}
// The same key, offering its OWN compact form (the schema-declared path).
const std::string kCompactEnc = R"({"form":"STREAM_KEY_ENCODING_FORM_COMPACT","compact":{
  "base":{"int64Value":"1792627200000000000"},"step":{"int64Value":"60000000000"},
  "countDtype":"STREAM_KEY_COUNT_DTYPE_INT32"}})";

std::string decl(const std::string& base) {
  return R"({"time":{"form":"compact","base":)" + base + "}}";
}
std::string q(std::int64_t v) { return "\"" + i64s(v) + "\""; }  // decimal string

// x = time (linear over steps unless `xScale` replaces it), y = price.
std::string manifest(const std::string& keyForm, const std::string& discover = "",
                     const std::string& extra = "", const std::string& xScale = "",
                     const std::string& more = "") {
  std::string m = R"({"version":"dc-manifest/1","id":"enc1895",
"data":{"sources":[{"id":"d","type":"stream","stream":"tp","keys":["time","price"],
  "fields":["size"],"consume":"latestPerBucket")" +
                  (keyForm.empty() ? std::string() : R"(,"keyForm":)" + keyForm) + "}" + more +
                  R"(]},
"scales":[)" + (xScale.empty() ? R"({"id":"sx","type":"linear","domain":[0,50],"range":"width"})"
                               : xScale) +
                  R"(,
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"m","type":"line","from":"d","pipeline":"line2d@1",
  "encoding":{"x":{"scale":"sx","field":"time"},"y":{"scale":"sy","field":"price"}}}],
"fit":[{"type":"fit.fixed@1","scale":"sy","min":90,"max":110}],
"follow":{"type":"follow.live@1"})";
  if (!discover.empty()) m += R"(,"discover":)" + discover;
  return m + extra + "}";
}

// FULL-on-wire records: time as int64 ns, price, size, watermark.
struct Rec {
  std::int64_t t;
  double price;
  float size;
  std::int64_t wm;
};
std::vector<std::uint8_t> recs(const std::vector<Rec>& rs) {
  W w;
  for (const auto& r : rs) {
    w.i64(r.t);
    w.f64(r.price);
    w.f32(r.size);
    w.i64(r.wm);
  }
  return w.b;
}
std::vector<Rec> minutes(int from, int to, std::int64_t wm = 10) {
  std::vector<Rec> out;
  for (int n = from; n < to; ++n) out.push_back({at(n), 100.0, 1.0f + (n % 7), wm});
  return out;
}
dc::ManifestSceneBinding::FrameResult live(Host& h, const std::vector<Rec>& rs) {
  const auto f = frame(9, recs(rs));
  return h.mb.ingestFrame(f.data(), f.size());
}
std::vector<float> column(const Host& h, const char* col) {
  if (!h.mb.manifest()) return {};  // refused at load: nothing held
  const auto id = h.mb.manifest()->columnBufferId("d", col);
  if (!id) return {};
  const auto cs = h.mb.columnSource();
  const std::size_t n = cs.size(*id) / 4;
  std::vector<float> out(n);
  if (n) std::memcpy(out.data(), cs.data(*id), 4 * n);
  return out;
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
std::string fmtq(const std::vector<dc::ManifestSceneBinding::RegionRequest>& qs) {
  std::string s;
  for (const auto& r : qs) {
    char buf[96];
    std::snprintf(buf, sizeof buf, "{[%g,%g) ", r.x0, r.x1);
    s += buf + dc::keyRangesJson(r.ranges) + "}";
  }
  return s.empty() ? "(none)" : s;
}
dc::ManifestResult pan(Host& h, double dx) {
  dc::ViewportInput in;
  in.op = dc::ViewportInput::Op::Pan;
  in.dx = dx;
  return h.mb.setViewportInput(in);
}

// ===========================================================================
void testBinds() {
  std::printf("A. the declared base binds, and the schema in effect offers it\n");
  Host h;
  check(h.mb.registerStreamSchema(schema()).ok(), "krn-shaped schema (FULL, grid, no compact)");
  const auto lr = h.mb.load(manifest(decl(q(kBase))));
  check(lr.ok(), "a manifest declaring time's compact base loads [" + lr.message + "]");
  const dc::StreamSchema* s = h.mb.streamSchemaByName("tp");
  check(s && s->keys[0].compactOffered && s->keys[0].compactBase.i == kBase &&
            s->keys[0].compactStep.i == kMin && !s->keys[0].compactOnWire,
        "in effect: time offers compact base = declared, step = the grid, carried FULL");
  check(s && !s->keys[1].compactOffered, "price is untouched");
  check(s && s->strideBytes() == 8 + 8 + 4 + 8, "the wire stride is unchanged (FULL time)");

  // Back to a manifest that declares nothing: the registered schema again.
  check(h.mb.load(manifest(R"({"time":"full"})")).ok(), "a manifest with no base loads");
  s = h.mb.streamSchemaByName("tp");
  check(s && !s->keys[0].compactOffered, "and the key offers no compact form again");

  // Manifest first, schema second.
  Host m;
  check(m.mb.load(manifest(decl(i64s(kBase)))).ok(), "manifest first (base as an int literal)");
  check(m.mb.registerStreamSchema(schema()).ok(), "schema second binds");
  s = m.mb.streamSchemaByName("tp");
  check(s && s->keys[0].compactOffered && s->keys[0].compactBase.i == kBase,
        "an integer-literal base is exact past 2^53");
  check(m.mb.registerStreamSchema(schema()).ok(), "re-registering the same schema is a replay");
}

void testDistinct() {
  std::printf("B. 120 one-minute bars in 2026 land on distinct positions\n");
  Host h;
  h.mb.registerStreamSchema(schema());
  h.mb.load(manifest(decl(q(kBase))));
  const auto r = live(h, minutes(870, 990));  // 14:30 .. 16:29
  check(r.result.ok() && r.ingestedRecords == 120,
        "120 FULL ns records ingest [" + r.result.message + "]");
  const auto xs = column(h, "time");
  bool exact = xs.size() == 120;
  std::set<float> distinct(xs.begin(), xs.end());
  for (std::size_t i = 0; exact && i < xs.size(); ++i)
    exact = xs[i] == static_cast<float>(870 + i);
  check(distinct.size() == 120, std::to_string(distinct.size()) + " distinct positions of " +
                                    std::to_string(xs.size()));
  check(exact, "each is its exact step from the declared base: 870..989");

  // Control: a base at the epoch puts 2026 ~29.5M minutes out, past the f32
  // column's 2^24 exact steps: refused by name, nothing held.
  Host e;
  e.mb.registerStreamSchema(schema());
  check(e.mb.load(manifest(decl("0"))).ok(), "control: base 0 (the epoch) loads");
  const auto er = live(e, minutes(870, 990));
  check(!er.result.ok() && has(er.result.message, "2^24") && e.mb.rowCount("d") == 0,
        "control: the same bars are refused past 2^24 steps [" + er.result.message + "]");
}

void testStart() {
  std::printf("C. discover.start@1 asks before data, in the key's own units\n");
  Host h;
  h.mb.registerStreamSchema(schema());
  const std::string disc = R"([{"type":"discover.start@1","source":"d","lo":)" + q(at(870)) +
                           R"(,"hi":)" + q(at(930)) + "}]";
  const auto lr = h.mb.load(manifest(decl(q(kBase)), disc));
  check(lr.ok(), "loads [" + lr.message + "]");
  const auto qs = h.mb.takeRegionRequests();
  check(qs.size() == 1 && qs[0].x0 == 870.0 && qs[0].x1 == 931.0,
        "one request, steps [870, 931) from the declared base: " + fmtq(qs));
  if (qs.size() != 1) return;
  check(qs[0].ranges.size() == 1 && qs[0].ranges[0].name == "time" &&
            qs[0].ranges[0].lo.i == at(870) && qs[0].ranges[0].hi.i == at(930),
        "its range is time [14:30, 15:30] in ns, inclusive (61 one-minute buckets)");
  // The reply, FULL ns records, lands at its steps with no live data.
  const auto rs = recs(minutes(870, 931));
  auto rr = h.mb.ingestRegionRanges("tp", dc::keyRangesJson(qs[0].ranges), rs.data(), rs.size());
  check(rr.result.ok() && h.mb.rowCount("d") == 61,
        "the 61-bucket reply is held [" + rr.result.message + "]");
  check(fmt(h.mb.discoveredExtents("d")) == "[870,931)",
        "and discovered: " + fmt(h.mb.discoveredExtents("d")));
}

void testPanBack() {
  std::printf("D. panning back requests history in ns and draws the reply\n");
  Host h;
  h.mb.registerStreamSchema(schema());
  check(h.mb.load(manifest(decl(q(kBase)), R"([{"type":"discover.onEnter@1","source":"d"}])"))
            .ok(),
        "loads with discover.onEnter@1");
  check(live(h, minutes(900, 920)).result.ok(), "live 15:00..15:19 ingests");
  for (const auto& r : h.mb.takeRegionRequests())  // the follow window's first look
    h.mb.ingestRegionRanges("tp", dc::keyRangesJson(r.ranges), nullptr, 0);
  const auto before = h.mb.discoveredExtents("d");
  check(!before.empty() && before.back().x1 == 920.0, "discovered up to 920: " + fmt(before));
  const double edge = before.empty() ? 900.0 : before.front().x0;
  check(pan(h, -1.0).ok(), "pan one window back");
  const auto qs = h.mb.takeRegionRequests();
  check(qs.size() == 1 && qs[0].x1 <= edge && qs[0].x0 < qs[0].x1,
        "one request for history before what is discovered: " + fmtq(qs));
  if (qs.size() != 1 || qs[0].ranges.size() != 1) return;
  const auto& kr = qs[0].ranges[0];
  const auto n0 = static_cast<std::int64_t>(qs[0].x0), n1 = static_cast<std::int64_t>(qs[0].x1);
  check(kr.name == "time" && kr.lo.i == at(n0) && kr.hi.i == at(n1 - 1),
        "its range is base + n * grid in ns: " + i64s(kr.lo.i) + ".." + i64s(kr.hi.i));
  check(!has(dc::keyRangesJson(qs[0].ranges), "price"), "price is asked for whole");
  const std::size_t heldBefore = h.mb.rowCount("d");
  const auto rs = recs(minutes(static_cast<int>(n0), static_cast<int>(n1), 5));
  auto rr = h.mb.ingestRegionRanges("tp", dc::keyRangesJson(qs[0].ranges), rs.data(), rs.size());
  check(rr.result.ok() && h.mb.rowCount("d") == heldBefore + static_cast<std::size_t>(n1 - n0),
        "the history reply is held [" + rr.result.message + "]");
  const auto xs = column(h, "time");
  check(!xs.empty() && xs.front() == static_cast<float>(n0),
        "drawn at its steps: the first row is step " + i64s(n0));
  check(!h.mb.drawItemIds().empty(), "the mark is drawn");
}

void testPlay() {
  std::printf("E. play.frames@1 plays along the declared key\n");
  const std::string m = manifest(decl(q(kBase)), "",
                                 R"(,"play":{"type":"play.frames@1","source":"d","key":"time"})");
  Host h;
  h.mb.registerStreamSchema(schema());
  const auto lr = h.mb.load(m);
  check(lr.ok(), "play.frames@1 on the declared key loads [" + lr.message + "]");
  std::vector<Rec> rs;
  for (int n = 870; n < 875; ++n)
    for (double p : {100.0, 100.25, 100.5}) rs.push_back({at(n), p, 1.0f, 10});
  check(live(h, rs).result.ok(), "5 frames x 3 prices ingest (FULL ns)");
  const std::string ps = h.mb.playJson();
  check(has(ps, R"("frame":874)") && has(ps, "\"value\":\"" + i64s(at(874)) + "\"") &&
            has(ps, R"("held":[870,874])") && has(ps, R"("rows":3,"heldRows":15)"),
        "following frame 874 = base + 874 * grid, 3 of 15 rows shown — " + ps);
  const bool sought = h.mb.setPlayInput(R"({"op":"seek","frame":871})").ok();
  const std::string ps2 = h.mb.playJson();
  check(sought && has(ps2, R"("frame":871)") && has(ps2, "\"value\":\"" + i64s(at(871)) + "\""),
        "seek 871 shows 14:31 — " + ps2);
  // Without the base the same play is refused, and says how to declare one.
  Host r;
  r.mb.registerStreamSchema(schema());
  const auto rr = r.mb.load(manifest("", "", R"(,"play":{"type":"play.frames@1","source":"d","key":"time"})"));
  check(!rr.ok() && has(rr.message, "declares no compact form") &&
            has(rr.message, R"("form": "compact", "base")"),
        "control: no base, no frames; the refusal names the declaration [" + rr.message + "]");
}

void testAxis() {
  std::printf("F. scale.time@1's clock is the declared base and the grid\n");
  const std::string xt = R"({"id":"sx","type":"time","domain":[870,930],"range":[-1,1]})";
  Host h;
  h.mb.registerStreamSchema(schema());
  const auto lr = h.mb.load(manifest(decl(q(kBase)), "", "", xt));
  check(lr.ok(), "scale.time@1 over the declared key loads [" + lr.message + "]");
  double b = 0, p = 0;
  const bool clocked = h.mb.scaleClock("sx", b, p);
  check(clocked && b == 1792627200000.0 && p == 60000.0,
        "clock: baseMs = the declared base, periodMs = the grid (" + std::to_string(b) + ", " +
            std::to_string(p) + ")");
}

void testRefusals() {
  std::printf("G. refusals, by name, in either order\n");
  auto both = [](const std::string& sch, const std::string& man, const std::string& needle,
                 const std::string& what) {
    {
      Host h;
      h.mb.registerStreamSchema(sch);
      const auto r = h.mb.load(man);
      check(!r.ok() && has(r.message, needle), what + " (manifest second) [" + r.message + "]");
    }
    {
      Host h;
      const auto l = h.mb.load(man);
      if (!l.ok()) {
        check(has(l.message, needle), what + " (refused at load) [" + l.message + "]");
        return;
      }
      const auto r = h.mb.registerStreamSchema(sch);
      check(!r.ok() && has(r.message, needle) && h.mb.streamSchemaCount() == 0,
            what + " (schema second) [" + r.message + "]");
    }
  };
  both(schema("", kCompactEnc), manifest(decl(q(kBase))), "its own compact form",
       "a schema offering its own compact form is never overridden");
  both(schema("", "{}", false), manifest(decl(q(kBase))), "declares no grid",
       "a key with no grid has no step");
  both(schema("", "{}", false, true), manifest(decl(q(kBase))), "CATEGORICAL",
       "a CATEGORICAL key");
  both(schema(), manifest(decl(R"("17926e14")")), "is not a decimal int64",
       "an unreadable base");
  both(schema(), manifest(decl("1.5")), "is not an integer", "a fractional INT64 base");
  const std::string second = R"(,{"id":"e","type":"stream","stream":"tp","keys":["time","price"],
  "fields":["size"],"consume":"latestPerBucket","keyForm":)";
  both(schema(), manifest(decl(q(kBase)), "", "", "", second + decl(q(kBase + kMin)) + "}"),
       "declares a different base", "two sources, two bases for one key of one stream");
  {
    Host h;
    h.mb.registerStreamSchema(schema());
    const auto r = h.mb.load(manifest(decl(q(kBase)), "", "", "", second + decl(q(kBase)) + "}"));
    check(r.ok(), "two sources declaring the SAME base bind [" + r.message + "]");
  }
  both(schema(), manifest(R"({"time":"compact"})"), R"("form": "compact", "base")",
       "plain `compact` with no base names how to declare one");
  check(true, "(object keyForm with form 'full' is not a declaration:)");
  {
    Host h;
    const auto r = h.mb.load(manifest(R"({"time":{"form":"full","base":"0"}})"));
    check(!r.ok() && has(r.message, "expected one of: compact"), "refused [" + r.message + "]");
    const auto r2 = h.mb.load(manifest(R"({"time":{"form":"compact"}})"));
    check(!r2.ok() && has(r2.message, "base"), "a declaration without base [" + r2.message + "]");
  }
  {
    // Review finding: a base 10 steps below INT64_MAX; step 16 wraps to a value
    // near INT64_MIN. That value is not base + 16 * grid on the key's line, so it
    // is refused — it was accepted at step 16 (a wrapping difference checked by a
    // wrapping decode), held beside step 2 in non-monotone order.
    const std::int64_t edge = std::numeric_limits<std::int64_t>::max() - 10 * kMin;
    const auto wrapped = static_cast<std::int64_t>(static_cast<std::uint64_t>(edge) +
                                                   16 * static_cast<std::uint64_t>(kMin));
    Host w;
    w.mb.registerStreamSchema(schema());
    check(w.mb.load(manifest(decl(q(edge)))).ok(), "a base near INT64_MAX loads");
    check(live(w, {{edge + 2 * kMin, 100.0, 1.0f, 1}}).result.ok() && w.mb.rowCount("d") == 1,
          "step 2 from it ingests");
    const auto wr = live(w, {{wrapped, 100.0, 1.0f, 1}});
    check(!wr.result.ok() && has(wr.result.message, "not base + n * step") &&
              w.mb.rowCount("d") == 1,
          "a value that only wraps to base + 16 * grid is refused [" + wr.result.message + "]");
  }
  // A record off the declared lattice (30 s past a grid line) is refused.
  Host h;
  h.mb.registerStreamSchema(schema());
  h.mb.load(manifest(decl(q(kBase))));
  const auto r = live(h, {{at(870) + 30000000000LL, 100.0, 1.0f, 1}});
  check(!r.result.ok() && has(r.result.message, "not base + n * step") && h.mb.rowCount("d") == 0,
        "a value off base + n * grid is refused [" + r.result.message + "]");
}

void testSchemaCompact() {
  std::printf("H. the schema-declared compact path is unchanged\n");
  Host h;
  check(h.mb.registerStreamSchema(schema("", kCompactEnc)).ok(), "COMPACT-offering schema");
  const auto lr = h.mb.load(manifest(R"({"time":"compact"})",
                                     R"([{"type":"discover.start@1","source":"d","lo":)" +
                                         q(at(870)) + R"(,"hi":)" + q(at(879)) + "}]"));
  check(lr.ok(), "prefers its compact form, as before [" + lr.message + "]");
  const auto qs = h.mb.takeRegionRequests();
  check(qs.size() == 1 && qs[0].x0 == 870.0 && qs[0].x1 == 880.0, "asks steps [870, 880): " + fmtq(qs));
  W w;  // COMPACT on the wire: an int32 step count
  for (int n = 870; n < 880; ++n) {
    w.i32(n);
    w.f64(100.0);
    w.f32(1.0f);
    w.i64(1);
  }
  const auto f = frame(9, w.b);
  check(h.mb.ingestFrame(f.data(), f.size()).result.ok() && h.mb.rowCount("d") == 10,
        "its COMPACT records ingest");
}

}  // namespace

int main() {
  std::printf("ENC-1895 — a view-declared compact base for a gridded FULL key\n");
  testBinds();
  testDistinct();
  testStart();
  testPanBack();
  testPlay();
  testAxis();
  testRefusals();
  testSchemaCompact();
  std::printf("\n%s (%d failed)\n", g_fail ? "FAIL" : "PASS", g_fail);
  return g_fail ? 1 : 0;
}
