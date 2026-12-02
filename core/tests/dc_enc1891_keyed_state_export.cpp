// ENC-1891 — DIAGNOSTIC / TEST ONLY: a read-only export of the merged keyed
// state (ManifestSceneBinding::diagnosticKeyedState), for ENC-1791's Monte Carlo
// sweep (chart-fill SPEC specs/2026-12-01-chart-fill/SPEC.md D-g per-key merge,
// D-n sweep). After every step the export must equal an independent reference
// model of the merge rule (per exact key tuple, the strictly higher watermark
// wins; arrival order never decides).
//
// What it proves:
//   A. An insert into an empty source: every key tuple exact (an INT64 key past
//      2^53 with an odd value, a FLOAT64 key, a compact time key decoded to ns),
//      the watermark, the field; rows in tuple order.
//   B. A replace by a HIGHER watermark takes the new field and watermark.
//   C. A LOWER watermark, and an EQUAL one, change nothing.
//   D. Region ingest (ingestRegionRanges) merges the same way: a new key, a
//      higher-watermark replace, and a lower-watermark loser in one reply.
//   E. A refused call leaves the export as it was (only committed state).
//   F. Reading changes nothing: the drawn columns, the render store and the
//      export itself are identical before and after repeated reads.
//   G. A played source (play.frames@1) reports every frame's rows, not just
//      the frame shown; two sources of one stream report each; no manifest, an
//      unknown stream, a source holding nothing.
//   H. The JSON form: exact decimal strings for INT64 keys and watermarks,
//      float64 / f32 numbers that round-trip, names escaped.
//   I. Anti-vacuity: a falsified reference (arrival order wins) DISAGREES with
//      the export after step C, so the comparison can fail.
#include "dc/commands/CommandProcessor.hpp"
#include "dc/ingest/IngestProcessor.hpp"
#include "dc/manifest/KeyedRecords.hpp"
#include "dc/manifest/Manifest.hpp"
#include "dc/manifest/ManifestSceneBinding.hpp"
#include "dc/manifest/StreamSchema.hpp"
#include "dc/render/CpuBufferStore.hpp"
#include "dc/scene/ResourceRegistry.hpp"
#include "dc/scene/Scene.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <tuple>
#include <vector>

namespace {

int g_fail = 0;
void check(bool cond, const std::string& msg) {
  std::printf("  %s: %s\n", cond ? "PASS" : "FAIL", msg.c_str());
  if (!cond) ++g_fail;
}
bool has(const std::string& s, const std::string& sub) { return s.find(sub) != std::string::npos; }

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
std::vector<std::uint8_t> frameBytes(std::uint32_t bufferId, const std::vector<std::uint8_t>& p) {
  W w;
  w.u(1, 1);
  w.u(bufferId, 4);
  w.u(0, 4);
  w.u(p.size(), 4);
  w.b.insert(w.b.end(), p.begin(), p.end());
  return w.b;
}

// The stream: time (event time, int64 ns, COMPACT on the wire), price (float64,
// FULL), level (int64 ordered, FULL — exact past 2^53 only as int64). One field.
constexpr std::int64_t kBase = 1764460800000000000LL;
constexpr std::int64_t kStep = 100000000LL;
const std::int64_t kBig = (std::int64_t{1} << 60) + 1;  // odd: not a double
std::string schema() {
  return R"JSON({"name":"depth","kind":"depth-frames",
 "fields":[{"name":"size","dtype":"STREAM_FIELD_DTYPE_FLOAT32"}],
 "live":true,"bufferId":11,"recordLayout":"STREAM_RECORD_LAYOUT_KEYED",
 "keys":[{"name":"time","dtype":"STREAM_KEY_DTYPE_INT64","kind":"STREAM_KEY_KIND_ORDERED",
   "grid":{"int64Value":"100000000"},"eventTime":true,"encoding":{"form":"STREAM_KEY_ENCODING_FORM_COMPACT","compact":{
     "base":{"int64Value":"1764460800000000000"},"step":{"int64Value":"100000000"},
     "countDtype":"STREAM_KEY_COUNT_DTYPE_INT32"}}},
  {"name":"price","dtype":"STREAM_KEY_DTYPE_FLOAT64","kind":"STREAM_KEY_KIND_ORDERED",
   "encoding":{}},
  {"name":"level","dtype":"STREAM_KEY_DTYPE_INT64","kind":"STREAM_KEY_KIND_ORDERED",
   "encoding":{}}]})JSON";
}
// `sources`: the data sources' JSON; `play`: a play unit or "".
std::string manifest(const std::string& sources, const std::string& play = "") {
  std::string m = R"({"version":"dc-manifest/1","id":"enc1891",
"data":{"sources":[)" + sources + R"(]},
"scales":[{"id":"sx","type":"linear","domain":[99,101],"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"pts","type":"point","from":"book",
   "encoding":{"x":{"scale":"sx","field":"price"},"y":{"scale":"sy","field":"size"}}}],
"fit":[{"type":"fit.fixed@1","scale":"sy","min":0,"max":20}],
"follow":{"type":"follow.live@1"})";
  if (!play.empty()) m += R"(,"play":)" + play;
  return m + "}";
}
const std::string kBook =
    R"({"id":"book","type":"stream","stream":"depth","keys":["time","price","level"],"fields":["size"],"consume":"latestPerBucket"})";

struct Rec {
  std::int32_t n;
  double price;
  std::int64_t level;
  float size;
  std::int64_t wm;
};
std::vector<std::uint8_t> recs(const std::vector<Rec>& rs) {
  W w;
  for (const auto& r : rs) {
    w.i32(r.n);
    w.f64(r.price);
    w.i64(r.level);
    w.f32(r.size);
    w.i64(r.wm);
  }
  return w.b;
}
dc::ManifestResult live(Host& h, const std::vector<Rec>& rs) {
  const auto f = frameBytes(11, recs(rs));
  return h.mb.ingestFrame(f.data(), f.size()).result;
}
dc::ManifestResult region(Host& h, const std::vector<Rec>& rs, const std::string& ranges = "[]") {
  const auto b = recs(rs);
  return h.mb.ingestRegionRanges("depth", ranges, b.data(), b.size()).result;
}

// The reference model, independent of the binding: per (time ns, price, level),
// the record with the HIGHEST watermark (the first on a tie). `arrival`: the
// falsified rule — the latest arrival wins.
struct Ref {
  bool arrival{false};
  std::map<std::tuple<std::int64_t, double, std::int64_t>, std::pair<std::int64_t, float>> m;
  void add(const std::vector<Rec>& rs) {
    for (const auto& r : rs) {
      const auto k = std::make_tuple(kBase + r.n * kStep, r.price, r.level);
      auto it = m.find(k);
      if (it == m.end() || arrival || r.wm > it->second.first) m[k] = {r.wm, r.size};
    }
  }
};

// "" when source `src` of the export equals `ref` exactly (std::map's order is
// the tuple order the export must follow: int64 then double then int64).
std::string diff(const dc::ManifestSceneBinding::KeyedStateExport& e, const std::string& src,
                 const Ref& ref) {
  const dc::ManifestSceneBinding::KeyedStateExport::Source* s = nullptr;
  for (const auto& x : e.sources)
    if (x.source == src) s = &x;
  if (!s) return "no source " + src;
  if (!s->error.empty()) return "error: " + s->error;
  if (s->keys.size() != 3 || s->keys[0].name != "time" || s->keys[1].name != "price" ||
      s->keys[2].name != "level" || s->keys[1].dtype != dc::StreamKey::Dtype::Float64 ||
      s->keys[0].dtype != dc::StreamKey::Dtype::Int64)
    return "keys are not time, price, level";
  if (s->fields != std::vector<std::string>{"size"}) return "fields are not [size]";
  if (s->rows.size() != ref.m.size())
    return std::to_string(s->rows.size()) + " rows, reference " + std::to_string(ref.m.size());
  std::size_t i = 0;
  for (const auto& [k, v] : ref.m) {
    const auto& r = s->rows[i];
    const std::string at = "row " + std::to_string(i) + ": ";
    if (r.key.size() != 3) return at + "key arity";
    if (r.key[0].i != std::get<0>(k)) return at + "time " + std::to_string(r.key[0].i);
    if (r.key[1].f != std::get<1>(k)) return at + "price";
    if (r.key[2].i != std::get<2>(k)) return at + "level " + std::to_string(r.key[2].i);
    if (r.watermark != v.first) return at + "watermark " + std::to_string(r.watermark);
    if (r.fields.size() != 1 || r.fields[0] != v.second) return at + "size";
    ++i;
  }
  return "";
}

std::vector<std::uint8_t> bytesOf(const Host& h, dc::Id id) {
  const auto cs = h.mb.columnSource();
  const auto n = cs.size(id);
  const auto* p = cs.data(id);
  return p ? std::vector<std::uint8_t>(p, p + n) : std::vector<std::uint8_t>{};
}
// Everything a read could disturb: every source column, every compiled mark's
// render-store bytes, the row count, the play state.
std::string snapshot(const Host& h) {
  std::string s;
  for (const char* col : {"time", "price", "level", "size"})
    if (auto id = h.mb.manifest()->columnBufferId("book", col)) {
      const auto b = bytesOf(h, *id);
      s.append(reinterpret_cast<const char*>(b.data()), b.size());
      s += "|";
    }
  for (const auto& cm : h.mb.manifest()->compiledMarks()) {
    const dc::Id id = cm.result.geometry.vertexBufferId;
    const auto n = h.store.getCpuDataSize(id);
    if (n) s.append(reinterpret_cast<const char*>(h.store.getCpuData(id)), n);
    s += "|" + std::to_string(n) + "|";
  }
  return s + std::to_string(h.mb.rowCount("book")) + h.mb.playJson();
}

}  // namespace

int main() {
  std::printf("=== ENC-1891: diagnostic export of the merged keyed state ===\n");
  using Ex = dc::ManifestSceneBinding;

  Host h;
  {
    const auto rs = h.mb.registerStreamSchema(schema());
    const auto rl = h.mb.load(manifest(kBook));
    check(rs.ok() && rl.ok(), "schema + manifest load " + rs.message + rl.message);
  }
  Ref ref, arrival;
  arrival.arrival = true;
  {
    const auto e = h.mb.diagnosticKeyedState("depth");
    check(e.sources.size() == 1 && e.sources[0].rows.empty() &&
              e.sources[0].keys.size() == 3 && e.sources[0].error.empty(),
          "before data: one source, no rows, keys from the registered schema");
  }

  std::printf("A. insert\n");
  const std::vector<Rec> a{{2, 100.25, 7, 3.5f, 10},
                           {1, 99.5, kBig, 1.25f, 10},
                           {1, -0.0, -kBig, 2.0f, 11},
                           {2, 100.25, 5, 4.0f, 10}};
  check(live(h, a).ok(), "A: live frame ingested");
  ref.add(a);
  arrival.add(a);
  check(diff(h.mb.diagnosticKeyedState("depth"), "book", ref).empty(),
        "A: export equals the reference " + diff(h.mb.diagnosticKeyedState("depth"), "book", ref));
  {
    const auto e = h.mb.diagnosticKeyedState("depth");
    const auto& rows = e.sources[0].rows;
    check(rows.size() == 4 && rows[1].key[2].i == kBig && rows[0].key[2].i == -kBig &&
              static_cast<std::int64_t>(static_cast<double>(kBig)) != kBig,
          "A: level 2^60+1 exact (and, control, not representable as a double)");
    check(rows.size() == 4 && rows[0].key[0].i == kBase + kStep,
          "A: compact time decoded to ns, base + n * step");
    check(rows.size() == 4 && rows[0].key[1].f == 0.0 && !std::signbit(rows[0].key[1].f),
          "A: -0.0 price held as +0 (one key)");
  }

  std::printf("B. replace by a higher watermark\n");
  const std::vector<Rec> b{{2, 100.25, 7, 9.0f, 20}};
  check(live(h, b).ok(), "B: live frame ingested");
  ref.add(b);
  arrival.add(b);
  check(diff(h.mb.diagnosticKeyedState("depth"), "book", ref).empty(),
        "B: export equals the reference " + diff(h.mb.diagnosticKeyedState("depth"), "book", ref));

  std::printf("C. lower and equal watermarks change nothing\n");
  const std::string beforeC = Ex::diagnosticKeyedStateJson(h.mb.diagnosticKeyedState("depth"));
  const std::vector<Rec> c{{2, 100.25, 7, 1.0f, 19}, {1, 99.5, kBig, 6.0f, 10}};
  check(live(h, c).ok(), "C: live frame ingested");
  ref.add(c);
  arrival.add(c);
  check(diff(h.mb.diagnosticKeyedState("depth"), "book", ref).empty(),
        "C: export equals the reference " + diff(h.mb.diagnosticKeyedState("depth"), "book", ref));
  check(Ex::diagnosticKeyedStateJson(h.mb.diagnosticKeyedState("depth")) == beforeC,
        "C: the export is unchanged");
  std::printf("I. anti-vacuity\n");
  check(!diff(h.mb.diagnosticKeyedState("depth"), "book", arrival).empty(),
        "I: an arrival-order reference disagrees with the export (the comparison can fail)");

  std::printf("D. region ingest\n");
  const std::vector<Rec> d{{0, 101.0, 1, 8.0f, 5},          // new key, below the held ones
                           {2, 100.25, 5, 12.0f, 30},       // higher: replaces
                           {1, 99.5, kBig, 0.5f, 9},        // lower: loses
                           {3, 99.75, 2, 6.5f, 1}};         // new key, after
  check(region(h, d).ok(), "D: region ingested");
  ref.add(d);
  check(diff(h.mb.diagnosticKeyedState("depth"), "book", ref).empty(),
        "D: export equals the reference " + diff(h.mb.diagnosticKeyedState("depth"), "book", ref));
  const std::vector<Rec> d2{{3, 99.75, 2, 7.5f, 2}};
  const std::string ranges = R"([{"key":"time","lo":{"int64Value":")" +
                             std::to_string(kBase + 3 * kStep) + R"("},"hi":{"int64Value":")" +
                             std::to_string(kBase + 3 * kStep) + R"("}}])";
  check(region(h, d2, ranges).ok(), "D: a region over a time range ingested");
  ref.add(d2);
  check(diff(h.mb.diagnosticKeyedState("depth"), "book", ref).empty(),
        "D: export equals the reference after a ranged region");

  std::printf("E. a refused call leaves the export as it was\n");
  {
    const std::string before = Ex::diagnosticKeyedStateJson(h.mb.diagnosticKeyedState("depth"));
    // A record outside the region's range is refused, with nothing merged.
    const std::vector<Rec> bad{{3, 99.75, 2, 1.0f, 99}, {9, 99.75, 2, 1.0f, 99}};
    check(!region(h, bad, ranges).ok(), "E: an out-of-range record refuses the region");
    auto torn = recs({{4, 99.0, 1, 1.0f, 99}});
    torn.pop_back();
    const auto f = frameBytes(11, torn);
    check(!h.mb.ingestFrame(f.data(), f.size()).result.ok(), "E: a torn live record is refused");
    check(Ex::diagnosticKeyedStateJson(h.mb.diagnosticKeyedState("depth")) == before,
          "E: the export is unchanged");
  }

  std::printf("F. reading changes nothing\n");
  {
    const std::string before = snapshot(h);
    const std::string j1 = Ex::diagnosticKeyedStateJson(h.mb.diagnosticKeyedState("depth"));
    for (int i = 0; i < 3; ++i) (void)h.mb.diagnosticKeyedState("depth");
    const std::string j2 = Ex::diagnosticKeyedStateJson(h.mb.diagnosticKeyedState("depth"));
    check(snapshot(h) == before, "F: columns, render store, rows and play state unchanged");
    check(j1 == j2, "F: repeated reads agree");
  }

  std::printf("G. played source, two sources, absent state\n");
  {
    Host p;
    const std::string play = R"({"type":"play.frames@1","source":"book","key":"time"})";
    check(p.mb.registerStreamSchema(schema()).ok() && p.mb.load(manifest(kBook, play)).ok(),
          "G: played manifest loads");
    Ref pr;
    std::vector<Rec> all;
    for (int n = 0; n < 4; ++n)
      for (int l = 0; l < 2; ++l) all.push_back({n, 99.5, l, 1.0f + n + 0.5f * l, 1});
    check(live(p, all).ok(), "G: four frames ingested");
    pr.add(all);
    check(p.mb.rowCount("book") == 2, "G: only the shown frame is drawn (2 rows)");
    check(diff(p.mb.diagnosticKeyedState("depth"), "book", pr).empty(),
          "G: the export holds every frame's rows " +
              diff(p.mb.diagnosticKeyedState("depth"), "book", pr));
    check(p.mb.setPlayInput(R"({"op":"seek","frame":1})").ok() &&
              diff(p.mb.diagnosticKeyedState("depth"), "book", pr).empty(),
          "G: seeking another frame does not change the export");

    Host two;
    const std::string second =
        R"({"id":"thin","type":"stream","stream":"depth","keys":["time","price","level"],"fields":["size"],"consume":"latestPerBucket"})";
    check(two.mb.registerStreamSchema(schema()).ok() &&
              two.mb.load(manifest(kBook + "," + second)).ok(),
          "G: two sources of one stream load");
    check(live(two, a).ok(), "G: frame ingested");
    Ref r2;
    r2.add(a);
    const auto e = two.mb.diagnosticKeyedState("depth");
    check(e.sources.size() == 2 && e.sources[0].source == "book" &&
              e.sources[1].source == "thin" && diff(e, "book", r2).empty() &&
              diff(e, "thin", r2).empty(),
          "G: each source reports its own merged state");

    Host none;
    check(none.mb.diagnosticKeyedState("depth").sources.empty(), "G: no manifest: no sources");
    check(h.mb.diagnosticKeyedState("nope").sources.empty(), "G: unknown stream: no sources");
  }

  std::printf("H. JSON form\n");
  {
    Host j;
    check(j.mb.registerStreamSchema(schema()).ok() && j.mb.load(manifest(kBook)).ok(), "H: load");
    check(live(j, {{1, 99.5, kBig, 1.1f, -3}, {2, 100.25, -1, 2.5f, kBig}}).ok(), "H: ingest");
    const std::string js = Ex::diagnosticKeyedStateJson(j.mb.diagnosticKeyedState("depth"));
    const std::string want =
        R"({"stream":"depth","sources":[{"source":"book","keys":[{"name":"time","dtype":"INT64"},)"
        R"({"name":"price","dtype":"FLOAT64"},{"name":"level","dtype":"INT64"}],"fields":["size"],)"
        R"("rows":[{"key":[")" + std::to_string(kBase + kStep) + R"(",99.5,")" +
        std::to_string(kBig) + R"("],"watermark":"-3","fields":[1.1000000238418579]},)"
        R"({"key":[")" + std::to_string(kBase + 2 * kStep) + R"(",100.25,"-1"],"watermark":")" +
        std::to_string(kBig) + R"(","fields":[2.5]}]}]})";
    check(js == want, "H: exact form: " + js);
    // 1.1f printed at 17 digits parses back to the same float.
    check(static_cast<float>(1.1000000238418579) == 1.1f, "H: the field round-trips to its f32");
    Ex::KeyedStateExport e;
    e.stream = "a\"b\n";
    e.sources.push_back({});
    e.sources[0].source = "s\\";
    e.sources[0].error = "x\"";
    const std::string esc = Ex::diagnosticKeyedStateJson(e);
    check(esc == R"({"stream":"a\"b\u000a","sources":[{"source":"s\\","keys":[],"fields":[],"rows":[],"error":"x\""}]})",
          "H: names and error escaped: " + esc);
  }

  std::printf(g_fail ? "FAILED: %d\n" : "ALL PASS\n", g_fail);
  return g_fail ? 1 : 0;
}
