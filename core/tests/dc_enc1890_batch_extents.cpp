// ENC-1890 — ingestFrame reports, per KEYED stream, the min and max of each
// declared key over the records the call took in (chart-fill SPEC
// specs/2026-12-01-chart-fill/SPEC.md D-g "history = live", D-m declared key
// encodings; ENC-1838 full int64). Needed by customer-layer ENC-1889: a live
// batch that lands in a stretch remembered as never-ingested must clear it, and
// only the engine's own decode reads the records (no second reader).
//
// What it proves:
//   A. A time-only batch, FULL on the wire: int64 epoch-ns keys past 2^53 are
//      reported exact (odd nanoseconds survive), whatever the arrival order.
//   B. The same batch carried COMPACT (base + steps): reported decoded, in the
//      key's own units, equal to A's — the form on the wire never shows.
//   C. A time-plus-price batch, both keys FULL and both COMPACT: one range per
//      key, schema order; the float64 price exact.
//   D. Several frames of one stream in one call fold into one extent; two
//      streams in one call give two, first-seen order.
//   E. Merge: a batch whose records all LOSE the per-key merge (lower
//      watermark) still reports its keys (they have data); a rewrite and a new
//      key together report the batch's span, not the held rows'.
//   F. Nothing is reported for a refused call, an unregistered or unbound
//      frame, or an [x][fields] stream; a CATEGORICAL key is folded too.
//   G. extentsJson is the protojson KeyRange form parseKeyRanges reads back
//      exactly (the consumer's type), and a stream name is escaped.
//   H. The pure fold (foldKeyExtents), including -0.0 reported as 0.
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
#include <string>
#include <vector>

namespace {

int g_fail = 0;
void check(bool cond, const std::string& msg) {
  std::printf("  %s: %s\n", cond ? "PASS" : "FAIL", msg.c_str());
  if (!cond) ++g_fail;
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
std::vector<std::uint8_t> cat(std::vector<std::uint8_t> a, const std::vector<std::uint8_t>& b) {
  a.insert(a.end(), b.begin(), b.end());
  return a;
}

// 2026-11-30T00:00:00Z in ns (> 2^60: far past a double's 2^53), and a minute.
constexpr std::int64_t kBase = 1764460800000000000LL;
constexpr std::int64_t kStep = 60000000000LL;
constexpr double kPBase = 100.5, kPStep = 0.25;

std::string timeKey(bool compact) {
  return std::string(R"({"name":"time","dtype":"STREAM_KEY_DTYPE_INT64",)"
                     R"("kind":"STREAM_KEY_KIND_ORDERED","eventTime":true,"encoding":{)") +
         (compact ? R"("form":"STREAM_KEY_ENCODING_FORM_COMPACT",)" : "") +
         R"("compact":{"base":{"int64Value":")" + std::to_string(kBase) +
         R"("},"step":{"int64Value":")" + std::to_string(kStep) +
         R"("},"countDtype":"STREAM_KEY_COUNT_DTYPE_INT32"}}})";
}
std::string priceKey(bool compact) {
  return std::string(R"({"name":"price","dtype":"STREAM_KEY_DTYPE_FLOAT64",)"
                     R"("kind":"STREAM_KEY_KIND_ORDERED","encoding":{)") +
         (compact ? R"("form":"STREAM_KEY_ENCODING_FORM_COMPACT",)" : "") +
         R"("compact":{"base":{"float64Value":100.5},"step":{"float64Value":0.25},)"
         R"("countDtype":"STREAM_KEY_COUNT_DTYPE_INT32"}}})";
}
std::string sideKey() {
  return R"({"name":"side","dtype":"STREAM_KEY_DTYPE_INT64","kind":"STREAM_KEY_KIND_CATEGORICAL","encoding":{},"labels":["bid","ask","mid"]})";
}
std::string schema(const std::string& name, std::uint32_t bufferId,
                   const std::vector<std::string>& keys) {
  std::string s = R"({"name":")" + name + R"(","bufferId":)" + std::to_string(bufferId) +
                  R"(,"recordLayout":"STREAM_RECORD_LAYOUT_KEYED",)"
                  R"("fields":[{"name":"v","dtype":"STREAM_FIELD_DTYPE_FLOAT32"}],"keys":[)";
  for (std::size_t i = 0; i < keys.size(); ++i) s += (i ? "," : "") + keys[i];
  return s + "]}";
}
// One source per stream, x by time (step count when the time key is compact).
std::string manifest(const std::vector<std::pair<std::string, std::vector<std::string>>>& srcs,
                     bool compactTime) {
  std::string sources, marks, scales;
  for (std::size_t i = 0; i < srcs.size(); ++i) {
    const std::string id = "d" + std::to_string(i);
    std::string keys;
    for (std::size_t k = 0; k < srcs[i].second.size(); ++k)
      keys += (k ? "," : "") + std::string("\"") + srcs[i].second[k] + "\"";
    sources += (i ? "," : "") + std::string(R"({"id":")") + id +
               R"(","type":"stream","stream":")" + srcs[i].first + R"(","keys":[)" + keys +
               R"(],"fields":["v"],"consume":"latestPerBucket","keyForm":{"time":")" +
               (compactTime ? "compact" : "full") + R"("}})";
    scales += (i ? "," : "") + std::string(R"({"id":"sx)") + id +
              R"(","type":"linear","domainFrom":{"data":")" + id +
              R"(","field":"time"},"range":"width"})";
    marks += (i ? "," : "") + std::string(R"({"id":"m)") + id + R"(","type":"line","from":")" +
             id + R"(","pipeline":"line2d@1","encoding":{"x":{"scale":"sx)" + id +
             R"(","field":"time"},"y":{"scale":"sy","field":"v"}}})";
  }
  return R"({"version":"dc-manifest/1","id":"enc1890","data":{"sources":[)" + sources +
         R"(]},"scales":[)" + scales + R"(,{"id":"sy","type":"linear","range":"height"}],)" +
         R"("marks":[)" + marks +
         R"(],"fit":[{"type":"fit.fixed@1","scale":"sy","min":0,"max":100}]})";
}

struct Rec {
  std::int64_t t;   // full ns
  double p{0};      // full price
  std::int64_t side{0};
  float v{1.0f};
  std::int64_t wm{1};
};
// Encode `rs` for a stream with keys in `keys` order ("time" / "price" /
// "side"), each FULL or COMPACT as `compact` says.
std::vector<std::uint8_t> recs(const std::vector<Rec>& rs, const std::vector<std::string>& keys,
                               bool compact) {
  W w;
  for (const Rec& r : rs) {
    for (const auto& k : keys) {
      if (k == "time") {
        if (compact)
          w.i32(static_cast<std::int32_t>((r.t - kBase) / kStep));
        else
          w.i64(r.t);
      } else if (k == "price") {
        if (compact)
          w.i32(static_cast<std::int32_t>((r.p - kPBase) / kPStep));
        else
          w.f64(r.p);
      } else {
        w.i64(r.side);
      }
    }
    w.f32(r.v);
    w.i64(r.wm);
  }
  return w.b;
}

std::string i64s(std::int64_t v) { return std::to_string(v); }
const dc::KeyRange* range(const dc::ManifestSceneBinding::StreamExtent& e, const char* key) {
  for (const auto& r : e.ranges)
    if (r.name == key) return &r;
  return nullptr;
}
bool spanI(const dc::ManifestSceneBinding::StreamExtent& e, const char* key, std::int64_t lo,
           std::int64_t hi) {
  const auto* r = range(e, key);
  return r && r->dtype == dc::StreamKey::Dtype::Int64 && r->lo.i == lo && r->hi.i == hi;
}
bool spanF(const dc::ManifestSceneBinding::StreamExtent& e, const char* key, double lo,
           double hi) {
  const auto* r = range(e, key);
  return r && r->dtype == dc::StreamKey::Dtype::Float64 && r->lo.f == lo && r->hi.f == hi;
}

// Times with odd nanoseconds: exact only as int64 (adjacent doubles near
// 1.76e18 are 256 ns apart). On the minute grid for the compact form.
const std::int64_t t0 = kBase + 3 * kStep, t1 = kBase + 9 * kStep, t2 = kBase + 5 * kStep;

bool loadOk(Host& h, const std::string& m) {
  auto r = h.mb.load(m);
  if (!r.ok()) std::printf("    load: %s\n", r.message.c_str());
  return r.ok();
}
dc::ManifestSceneBinding::FrameResult ingest(Host& h, const std::vector<std::uint8_t>& f) {
  return h.mb.ingestFrame(f.data(), f.size());
}

}  // namespace

int main() {
  std::printf("=== ENC-1890: ingestFrame reports each batch's per-key range ===\n");
  const std::vector<std::string> T{"time"}, TP{"time", "price"};

  std::printf("A. time-only batch, FULL on the wire (exact int64)\n");
  {
    Host h;
    check(h.mb.registerStreamSchema(schema("s", 7, {timeKey(false)})).ok() &&
              loadOk(h, manifest({{"s", T}}, false)),
          "A: schema + manifest load");
    const std::int64_t a = kBase + 7, b = kBase + 120 * kStep + 1, c = kBase + 60 * kStep + 3;
    const auto r = ingest(h, frame(7, recs({{c}, {b}, {a}}, T, false)));
    check(r.result.ok() && r.ingestedRecords == 3, "A: 3 records ingested");
    check(r.extents.size() == 1 && r.extents[0].stream == "s" &&
              r.extents[0].ranges.size() == 1 && spanI(r.extents[0], "time", a, b),
          "A: time [" + i64s(a) + ", " + i64s(b) + "] exact, arrival order ignored");
    // Anti-vacuity: the same span through a double is NOT exact.
    check(static_cast<std::int64_t>(static_cast<double>(a)) != a,
          "A: (control) the low bound is not representable as a double");
    const std::string js = dc::ManifestSceneBinding::extentsJson(r.extents);
    check(js == R"([{"stream":"s","ranges":[{"key":"time","lo":{"int64Value":")" + i64s(a) +
                    R"("},"hi":{"int64Value":")" + i64s(b) + R"("}}]}])",
          "A: JSON carries the bounds as exact decimal strings: " + js);
  }

  std::printf("B. the same batch carried COMPACT (base + steps)\n");
  {
    Host full, comp;
    check(full.mb.registerStreamSchema(schema("s", 7, {timeKey(false)})).ok() &&
              loadOk(full, manifest({{"s", T}}, true)) &&
              comp.mb.registerStreamSchema(schema("s", 7, {timeKey(true)})).ok() &&
              loadOk(comp, manifest({{"s", T}}, true)),
          "B: both hosts load (column held compact in both)");
    const std::vector<Rec> rs{{t0}, {t1}, {t2}};
    const auto rf = ingest(full, frame(7, recs(rs, T, false)));
    const auto rc = ingest(comp, frame(7, recs(rs, T, true)));
    check(rc.result.ok() && rc.extents.size() == 1 && spanI(rc.extents[0], "time", t0, t1),
          "B: compact reports decoded ns [" + i64s(t0) + ", " + i64s(t1) + "]");
    check(rf.result.ok() && dc::ManifestSceneBinding::extentsJson(rf.extents) ==
                                dc::ManifestSceneBinding::extentsJson(rc.extents),
          "B: compact and full on the wire report the same extent");
    // A compact key held FULL in the column (keyForm full) reports the same.
    Host cf;
    check(cf.mb.registerStreamSchema(schema("s", 7, {timeKey(true)})).ok() &&
              loadOk(cf, manifest({{"s", T}}, false)),
          "B: compact wire, keyForm full loads");
    const auto rcf = ingest(cf, frame(7, recs(rs, T, true)));
    check(rcf.result.ok() && rcf.extents.size() == 1 && spanI(rcf.extents[0], "time", t0, t1),
          "B: the column's form does not change the report");
  }

  std::printf("C. time-plus-price batch, FULL and COMPACT\n");
  for (bool compact : {false, true}) {
    const std::string tag = compact ? "C(compact): " : "C(full): ";
    Host h;
    check(h.mb.registerStreamSchema(schema("q", 9, {timeKey(compact), priceKey(compact)}))
                  .ok() &&
              loadOk(h, manifest({{"q", TP}}, true)),
          tag + "schema + manifest load");
    const std::vector<Rec> rs{{t1, 101.0}, {t0, 103.25}, {t2, 100.75}, {t0, 100.5}};
    const auto r = ingest(h, frame(9, recs(rs, TP, compact)));
    check(r.result.ok() && r.ingestedRecords == 4, tag + "4 records");
    check(r.extents.size() == 1 && r.extents[0].ranges.size() == 2 &&
              r.extents[0].ranges[0].name == "time" && r.extents[0].ranges[1].name == "price",
          tag + "one range per key, schema order");
    check(r.extents.size() == 1 && spanI(r.extents[0], "time", t0, t1) &&
              spanF(r.extents[0], "price", 100.5, 103.25),
          tag + "time [t0, t1], price [100.5, 103.25]");
    const std::string js = dc::ManifestSceneBinding::extentsJson(r.extents);
    check(js.find(R"({"key":"price","lo":{"float64Value":100.5},"hi":{"float64Value":103.25}})") !=
              std::string::npos,
          tag + "price as float64Value: " + js);
  }

  std::printf("D. several frames, several streams, one call\n");
  {
    Host h;
    check(h.mb.registerStreamSchema(schema("s", 7, {timeKey(false)})).ok() &&
              h.mb.registerStreamSchema(schema("q", 9, {timeKey(false), priceKey(false)}))
                  .ok() &&
              loadOk(h, manifest({{"s", T}, {"q", TP}}, false)),
          "D: two streams load");
    auto bytes = cat(frame(9, recs({{t2, 104.0}}, TP, false)),
                     frame(7, recs({{t1}}, T, false)));
    bytes = cat(bytes, frame(9, recs({{t0, 99.0}, {t1, 101.0}}, TP, false)));
    bytes = cat(bytes, frame(7, recs({{t2}}, T, false)));
    const auto r = ingest(h, bytes);
    check(r.result.ok() && r.ingestedRecords == 5, "D: 5 records");
    check(r.extents.size() == 2 && r.extents[0].stream == "q" && r.extents[1].stream == "s",
          "D: two extents, first-seen order (q then s)");
    check(r.extents.size() == 2 && spanI(r.extents[0], "time", t0, t1) &&
              spanF(r.extents[0], "price", 99.0, 104.0) &&
              spanI(r.extents[1], "time", t2, t1),
          "D: each stream's frames fold into one extent");
    // Each call reports itself only.
    const auto r2 = ingest(h, frame(7, recs({{t0}}, T, false)));
    check(r2.extents.size() == 1 && r2.extents[0].stream == "s" &&
              spanI(r2.extents[0], "time", t0, t0),
          "D: the next call reports its own batch, not a running total");
  }

  std::printf("E. merge: losing and rewriting records\n");
  {
    Host h;
    check(h.mb.registerStreamSchema(schema("s", 7, {timeKey(true)})).ok() &&
              loadOk(h, manifest({{"s", T}}, true)),
          "E: load");
    check(ingest(h, frame(7, recs({{t0, 0, 0, 1.0f, 50}, {t1, 0, 0, 2.0f, 50}}, T, true)))
              .result.ok(),
          "E: held rows at t0, t1 with watermark 50");
    const auto lose = ingest(h, frame(7, recs({{t0, 0, 0, 9.0f, 10}, {t2, 0, 0, 9.0f, 10}}, T,
                                               true)));
    // t2 is new (inserts), t0 loses: the batch spans [t0, t2] regardless.
    check(lose.result.ok() && lose.extents.size() == 1 &&
              spanI(lose.extents[0], "time", t0, t2),
          "E: a batch with a losing record reports its whole span [t0, t2]");
    const auto allLose = ingest(h, frame(7, recs({{t1, 0, 0, 9.0f, 1}}, T, true)));
    check(allLose.result.ok() && allLose.extents.size() == 1 &&
              spanI(allLose.extents[0], "time", t1, t1),
          "E: a batch whose every record loses still reports it (its key has data)");
    const std::int64_t t3 = kBase + 20 * kStep;
    const auto rw = ingest(h, frame(7, recs({{t1, 0, 0, 3.0f, 99}, {t3, 0, 0, 3.0f, 99}}, T,
                                             true)));
    check(rw.result.ok() && rw.extents.size() == 1 && spanI(rw.extents[0], "time", t1, t3),
          "E: a rewrite plus a new key reports the batch [t1, t3], not the held [t0, t3]");
  }

  std::printf("F. nothing reported where nothing keyed was taken in\n");
  {
    Host h;
    check(h.mb.registerStreamSchema(schema("s", 7, {timeKey(false)})).ok() &&
              h.mb.registerStreamSchema(schema("u", 11, {timeKey(false)})).ok() &&
              loadOk(h, manifest({{"s", T}}, false)),
          "F: load (stream u registered, bound by nothing)");
    const auto good = frame(7, recs({{t0}}, T, false));
    auto bad = good;
    bad.pop_back();  // trailing bytes: not a whole frame
    const auto refused = ingest(h, cat(good, bad));
    check(!refused.result.ok() && refused.extents.empty(),
          "F: a refused call reports nothing (its good first frame included)");
    const auto unreg = ingest(h, frame(42, recs({{t0}}, T, false)));
    check(unreg.result.ok() && unreg.droppedFrames == 1 && unreg.extents.empty(),
          "F: an unregistered frame reports nothing");
    const auto unbound = ingest(h, frame(11, recs({{t0}}, T, false)));
    check(unbound.result.ok() && unbound.droppedFrames == 1 && unbound.extents.empty(),
          "F: an unbound stream's frame reports nothing");
    const auto empty = ingest(h, frame(7, {}));
    check(empty.result.ok() && empty.extents.empty(), "F: an empty frame reports nothing");
    check(dc::ManifestSceneBinding::extentsJson(empty.extents) == "[]", "F: and its JSON is []");

    // [x][fields]: no declared keys, so nothing to report.
    Host x;
    check(x.mb.registerStreamSchema(
                  R"({"name":"bars","fields":[{"name":"v","dtype":"STREAM_FIELD_DTYPE_FLOAT32"}],"bufferId":3})")
                  .ok() &&
              x.mb.load(R"({"version":"dc-manifest/1","id":"x","data":{"sources":[{"id":"b","type":"stream","stream":"bars","fields":["v"],"consume":"append"}]},
"scales":[{"id":"sx","type":"linear","domainFrom":{"data":"b","field":"x"},"range":"width"},{"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"m","type":"line","from":"b","pipeline":"line2d@1","encoding":{"x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"v"}}}],
"fit":[{"type":"fit.fixed@1","scale":"sy","min":0,"max":10}]})")
                  .ok(),
          "F: an [x][fields] view loads");
    W w;
    w.f32(0.0f);
    w.f32(1.0f);
    const auto xr = ingest(x, frame(3, w.b));
    check(xr.result.ok() && xr.ingestedRecords == 1 && xr.extents.empty(),
          "F: an [x][fields] batch reports no key extents");

    // A CATEGORICAL key is a declared key: folded over its label indices.
    Host c;
    const std::vector<std::string> TS{"time", "side"};
    check(c.mb.registerStreamSchema(schema("c", 5, {timeKey(false), sideKey()})).ok() &&
              loadOk(c, manifest({{"c", TS}}, false)),
          "F: time + categorical side loads");
    const auto cr = ingest(c, frame(5, recs({{t0, 0, 2}, {t1, 0, 1}}, TS, false)));
    check(cr.result.ok() && cr.extents.size() == 1 && cr.extents[0].ranges.size() == 2 &&
              spanI(cr.extents[0], "time", t0, t1) && spanI(cr.extents[0], "side", 1, 2),
          "F: the categorical key reports [1, 2]");
  }

  std::printf("G. the JSON is the consumer's KeyRange form, read back exactly\n");
  {
    dc::StreamSchema s;
    check(dc::parseStreamSchema(schema("q", 9, {timeKey(false), priceKey(false)}), s).ok(),
          "G: schema parses");
    dc::ManifestSceneBinding::StreamExtent e{"q", {}};
    dc::KeyedColumns kc;
    const auto bytes = recs({{kBase + 1, 0.1}, {kBase + 3, 1e-9}}, TP, false);
    check(dc::decodeKeyedRecords(s, bytes.data(), bytes.size(), kc).ok(), "G: decode");
    dc::foldKeyExtents(s, kc, e.ranges);
    const std::string js = dc::ManifestSceneBinding::extentsJson({e});
    const std::string prefix = R"([{"stream":"q","ranges":)";
    std::vector<dc::KeyRange> back;
    check(js.compare(0, prefix.size(), prefix) == 0 &&
              dc::parseKeyRanges(js.substr(prefix.size(), js.size() - prefix.size() - 2), s,
                                 back)
                  .ok(),
          "G: ranges parse back with parseKeyRanges");
    check(back.size() == 2 && back[0].lo.i == kBase + 1 && back[0].hi.i == kBase + 3 &&
              back[1].lo.f == 1e-9 && back[1].hi.f == 0.1,
          "G: bit-exact round trip (int64 past 2^53, float64 at 17 digits)");
    dc::ManifestSceneBinding::StreamExtent q{"a\"b\\c\n", {}};
    check(dc::ManifestSceneBinding::extentsJson({q}) ==
              R"([{"stream":"a\"b\\c\u000a","ranges":[]}])",
          "G: a stream name is escaped");
    // Review finding: a schema accepts a key name with control characters, and
    // the JSON must still be valid (they were emitted raw).
    dc::KeyRange kr;
    kr.name = std::string("a\x07") + "b\n\"";
    kr.dtype = dc::StreamKey::Dtype::Int64;
    kr.lo.i = kr.hi.i = 1;
    const std::string kj = dc::ManifestSceneBinding::extentsJson({{"s", {kr}}});
    check(kj == R"([{"stream":"s","ranges":[{"key":"a\u0007b\u000a\"","lo":{"int64Value":"1"},"hi":{"int64Value":"1"}}]}])",
          "G: a key name's control characters are escaped: " + kj);
    bool raw = false;
    for (unsigned char ch : kj) raw = raw || ch < 0x20;
    check(!raw, "G: no raw control character in the JSON");
  }

  std::printf("H. the pure fold\n");
  {
    dc::StreamSchema s;
    check(dc::parseStreamSchema(schema("q", 9, {timeKey(false), priceKey(false)}), s).ok(),
          "H: schema parses");
    std::vector<dc::KeyRange> io;
    dc::KeyedColumns none;
    none.keys.resize(2);
    dc::foldKeyExtents(s, none, io);
    check(io.empty(), "H: no records leave an empty extent empty");
    dc::KeyedColumns kc;
    auto b1 = recs({{kBase + 5, -0.0}}, TP, false);
    check(dc::decodeKeyedRecords(s, b1.data(), b1.size(), kc).ok(), "H: decode -0.0");
    dc::foldKeyExtents(s, kc, io);
    check(io.size() == 2 && !std::signbit(io[1].lo.f) && !std::signbit(io[1].hi.f),
          "H: -0.0 is reported as 0");
    auto b2 = recs({{kBase - 5, -2.5}, {kBase + 9, 7.0}}, TP, false);
    check(dc::decodeKeyedRecords(s, b2.data(), b2.size(), kc).ok(), "H: decode 2 more");
    dc::foldKeyExtents(s, kc, io);
    check(io[0].lo.i == kBase - 5 && io[0].hi.i == kBase + 9 && io[1].lo.f == -2.5 &&
              io[1].hi.f == 7.0,
          "H: a second fold widens the extent");
    dc::foldKeyExtents(s, none, io);
    check(io[0].lo.i == kBase - 5 && io[1].hi.f == 7.0, "H: an empty fold changes nothing");
  }

  std::printf("%s (%d failure%s)\n", g_fail ? "FAILED" : "ALL PASS", g_fail,
              g_fail == 1 ? "" : "s");
  return g_fail ? 1 : 0;
}
