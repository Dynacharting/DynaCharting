// ENC-1838 — a FULL-form int64 event-time key column stays exact (chart-fill
// SPEC specs/2026-12-01-chart-fill/SPEC.md D-m: event time is int64 ns by
// default; LIMITATIONS.md DC-L-1838).
//
// Found by ENC-1836: krn sends the event-time key as full int64 nanoseconds and
// the column held it narrowed to f32, a 2^37 ns (137 s) grid at today's epoch —
// 120 one-minute bars landed on 53 distinct positions and neighbouring candles
// overlapped. The column now holds the key RELATIVE TO A BASE taken from the
// data (the first value the stream delivers for that key), in units of the
// key's declared grid (1 ns with none). The clock carries the base, so the time
// axis and viewportState().time still read wall-clock time.
//
// What it proves:
//   A. 120 one-minute bars at 2026 epoch ns: 120 distinct column values, exactly
//      one grid step apart; the clock maps every one back to its bar's exact
//      millisecond; the candles' encoded x are 120 distinct, evenly spaced
//      positions that do not overlap. (Before the fix: 53 positions.)
//   B. The same at a 1 s grid.
//   C. Nanosecond-precision keys far from the epoch (no grid, 1 ns apart, near
//      INT64_MAX): 120 distinct values exactly 1 ns apart.
//   D. Base plus steps on the wire (COMPACT), preferred `full`: the same.
//   E. Merge and regions: a rewrite (higher watermark) keeps its position; a
//      region reply BEFORE the base lands at exact negative offsets, and the
//      base does not move.
//   F. play.frames@1 over the key, its column held full: the shown frame's key
//      is at its exact offset.
//   G. The pure clock: full form carries the base and the grid.
#include "dc/commands/CommandProcessor.hpp"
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
#include <limits>
#include <regex>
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
std::string str(double v) {
  char b[48];
  std::snprintf(b, sizeof b, "%.17g", v);
  return b;
}

// 2026-11-30 14:03:00 UTC.
constexpr std::int64_t kBaseMs = 1796047380000LL;
constexpr std::int64_t kBaseNs = kBaseMs * 1000000LL;
constexpr std::int64_t kMinNs = 60LL * 1000000000LL;
constexpr std::int64_t kSecNs = 1000000000LL;

// A keyed bars stream: key `time` (event time, int64 ns). `gridNs` 0 declares
// no grid. `compactOnWire` puts base + n * step on the wire (base kBaseNs, step
// gridNs); `offerCompact` offers that form while the records carry FULL.
std::string schema(std::int64_t gridNs, bool compactOnWire = false, bool offerCompact = false,
                   bool live = false) {
  std::string enc = "{}";
  if (compactOnWire || offerCompact) {
    enc = std::string("{") +
          (compactOnWire ? R"("form":"STREAM_KEY_ENCODING_FORM_COMPACT",)" : "") +
          R"("compact":{"base":{"int64Value":")" + std::to_string(kBaseNs) +
          R"("},"step":{"int64Value":")" + std::to_string(gridNs) +
          R"("},"countDtype":"STREAM_KEY_COUNT_DTYPE_INT32"}})";
  }
  return std::string(R"JSON({"name":"bars","kind":"ohlc-bars","fields":[
  {"name":"o","dtype":"STREAM_FIELD_DTYPE_FLOAT32"},{"name":"h","dtype":"STREAM_FIELD_DTYPE_FLOAT32"},
  {"name":"l","dtype":"STREAM_FIELD_DTYPE_FLOAT32"},{"name":"c","dtype":"STREAM_FIELD_DTYPE_FLOAT32"}],
 "recordLayout":"STREAM_RECORD_LAYOUT_KEYED",
 "keys":[{"name":"time","dtype":"STREAM_KEY_DTYPE_INT64","kind":"STREAM_KEY_KIND_ORDERED","eventTime":true,)JSON") +
         (gridNs > 0 ? R"("grid":{"int64Value":")" + std::to_string(gridNs) + R"("},)"
                     : std::string()) +
         R"("encoding":)" + enc + R"(}],
 "live":)" + (live ? "true" : "false") + R"(,"bufferId":7})";
}

// krn's default bar view (forum ENC-1836's shape): candles on scale.time over
// the key, the X domain from the data.
std::string manifest(const std::string& keyForm = "", const std::string& play = "") {
  return R"({"version":"dc-manifest/1","id":"enc1838",
"data":{"sources":[{"id":"bars","type":"stream","stream":"bars","keys":["time"],
  "fields":["o","h","l","c"],"consume":"latestPerBucket")" +
         (keyForm.empty() ? std::string() : R"(,"keyForm":{"time":")" + keyForm + R"("})") +
         R"(}]},
"layout":{"type":"pane"},
"scales":[{"id":"xt","type":"time","domainFrom":{"data":"bars","field":"time"},"range":[-1,1]},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"candles","type":"candle","from":"bars","pipeline":"instancedCandle@1",
  "encoding":{"x":{"scale":"xt","field":"time"},
    "yOpen":{"scale":"sy","field":"o"},"yClose":{"scale":"sy","field":"c"},
    "yHigh":{"scale":"sy","field":"h"},"yLow":{"scale":"sy","field":"l"},"width":{"value":0.004}}}],
"fit":[{"type":"fit.fixed@1","scale":"sy","min":0,"max":200}])" +
         (play.empty() ? std::string() : R"(,"play":)" + play) + "}";
}

struct Host {
  dc::Scene scene;
  dc::ResourceRegistry reg;
  dc::CommandProcessor cp{scene, reg};
  dc::CpuBufferStore store;
  dc::ManifestSceneBinding mb{cp, scene, store};
  Host() { mb.setSurfaceSize(800, 600); }
};

struct Wr {
  std::vector<std::uint8_t> b;
  void u(std::uint64_t v, int n) {
    for (int i = 0; i < n; ++i) b.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
  }
  void f32(float f) {
    std::uint32_t x;
    std::memcpy(&x, &f, 4);
    u(x, 4);
  }
};
struct Bar {
  std::int64_t key;  // full ns, or the step count when on the wire compact
  float c;
  std::int64_t wm;
};
std::vector<std::uint8_t> records(const std::vector<Bar>& bars, bool compact) {
  Wr rec;
  for (const Bar& b : bars) {
    if (compact)
      rec.u(static_cast<std::uint32_t>(static_cast<std::int32_t>(b.key)), 4);
    else
      rec.u(static_cast<std::uint64_t>(b.key), 8);
    for (float v : {b.c, b.c + 1.0f, b.c - 1.0f, b.c}) rec.f32(v);
    rec.u(static_cast<std::uint64_t>(b.wm), 8);
  }
  return rec.b;
}
std::vector<std::uint8_t> frame(const std::vector<std::uint8_t>& recs) {
  Wr f;
  f.u(1, 1);
  f.u(7, 4);
  f.u(0, 4);
  f.u(recs.size(), 4);
  f.b.insert(f.b.end(), recs.begin(), recs.end());
  return f.b;
}
// n bars from `first`, `stepNs` apart, as full ns.
std::vector<Bar> bars(std::int64_t first, std::int64_t stepNs, int n, std::int64_t wm = 1) {
  std::vector<Bar> out;
  for (int i = 0; i < n; ++i)
    out.push_back({first + i * stepNs, 100.0f + static_cast<float>(i % 7), wm});
  return out;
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

// The candle instances' encoded x and half width (candle6: x o h l c hw).
void candles(Host& h, std::vector<float>& xs, float& halfWidth) {
  xs.clear();
  halfWidth = 0.f;
  for (dc::Id id : h.mb.drawItemIds()) {
    const dc::DrawItem* di = h.scene.getDrawItem(id);
    if (!di || di->pipeline != "instancedCandle@1") continue;
    const dc::Geometry* g = h.scene.getGeometry(di->geometryId);
    if (!g) continue;
    const auto* p = h.store.getCpuData(g->vertexBufferId);
    const auto n = h.store.getCpuDataSize(g->vertexBufferId) / 24;
    for (std::size_t i = 0; i < n; ++i) {
      float r[6];
      std::memcpy(r, p + 24 * i, 24);
      xs.push_back(r[0]);
      halfWidth = r[5];
    }
  }
}

// The column holds `count` bars, `stepUnits` column units apart starting at
// `firstUnit`, exactly; the clock maps each back to `firstMs + i * stepMs`.
void checkExact(Host& h, const std::string& tag, int count, double firstUnit, double stepUnits,
                double firstMs, double stepMs) {
  const auto col = column(h, "bars", "time");
  std::set<float> distinct(col.begin(), col.end());
  check(static_cast<int>(col.size()) == count && static_cast<int>(distinct.size()) == count,
        tag + ": " + std::to_string(distinct.size()) + " distinct key positions of " +
            std::to_string(col.size()) + " rows (want " + std::to_string(count) + ")");
  bool exact = static_cast<int>(col.size()) == count;
  for (int i = 0; exact && i < count; ++i)
    exact = static_cast<double>(col[i]) == firstUnit + i * stepUnits;
  check(exact, tag + ": row i holds exactly " + str(firstUnit) + " + i * " + str(stepUnits) +
                   " (first " + (col.empty() ? "-" : str(col.front())) + ", last " +
                   (col.empty() ? "-" : str(col.back())) + ")");
  double b = 0, p = 0;
  const bool clock = h.mb.scaleClock("xt", b, p);
  bool times = clock && exact;
  for (int i = 0; times && i < count; ++i) times = b + col[i] * p == firstMs + i * stepMs;
  check(times, tag + ": the clock (baseMs " + str(b) + ", periodMs " + str(p) +
                   ") maps row i to its bar's exact ms");
}

void checkCandles(Host& h, const std::string& tag, int count) {
  std::vector<float> xs;
  float hw = 0.f;
  candles(h, xs, hw);
  std::set<float> distinct(xs.begin(), xs.end());
  check(static_cast<int>(xs.size()) == count && static_cast<int>(distinct.size()) == count,
        tag + ": " + std::to_string(distinct.size()) + " distinct candle x of " +
            std::to_string(xs.size()));
  std::vector<float> s(xs);
  std::sort(s.begin(), s.end());
  double lo = 1e9, hi = 0;
  for (std::size_t i = 1; i < s.size(); ++i) {
    lo = std::min<double>(lo, s[i] - s[i - 1]);
    hi = std::max<double>(hi, s[i] - s[i - 1]);
  }
  check(s.size() > 1 && hi - lo <= 1e-5 * hi,
        tag + ": candle x evenly spaced (gap " + str(lo) + " .. " + str(hi) + ")");
  check(s.size() > 1 && lo > 2.0 * hw,
        tag + ": neighbouring candles do not overlap (gap " + str(lo) + " > width " +
            str(2.0 * hw) + ")");
}

}  // namespace

int main() {
  std::printf("=== ENC-1838 full-form int64 key columns stay exact ===\n");

  // ===== A. 120 one-minute bars at 2026 epoch ns ===========================
  {
    std::printf("A. 120 one-minute bars, full int64 ns, grid 60 s\n");
    Host h;
    auto r = h.mb.registerStreamSchema(schema(kMinNs));
    check(r.ok(), "A: schema registers [" + r.message + "]");
    r = h.mb.load(manifest());
    check(r.ok(), "A: krn's default bar view loads [" + r.message + "]");
    const auto f = frame(records(bars(kBaseNs, kMinNs, 120), false));
    const auto fr = h.mb.ingestFrame(f.data(), f.size());
    check(fr.result.ok() && fr.ingestedRecords == 120, "A: 120 bars ingest [" + fr.result.message + "]");
    checkExact(h, "A", 120, 0.0, 1.0, kBaseMs, 60000.0);
    checkCandles(h, "A", 120);
    const std::string vj = h.mb.viewportJson();
    std::smatch mt0;
    check(std::regex_search(vj, mt0, std::regex(R"("t0":([-0-9.e+]+))")) &&
              std::stod(mt0[1]) == static_cast<double>(kBaseMs),
          "A: viewportJson time.t0 is the first bar's exact ms [" + vj + "]");
  }

  // ===== B. a 1 s grid ======================================================
  {
    std::printf("B. 120 one-second bars, grid 1 s\n");
    Host h;
    h.mb.registerStreamSchema(schema(kSecNs));
    check(h.mb.load(manifest()).ok(), "B: loads");
    const auto f = frame(records(bars(kBaseNs, kSecNs, 120), false));
    const auto fr = h.mb.ingestFrame(f.data(), f.size());
    check(fr.result.ok() && fr.ingestedRecords == 120, "B: 120 bars ingest");
    checkExact(h, "B", 120, 0.0, 1.0, kBaseMs, 1000.0);
    checkCandles(h, "B", 120);
  }

  // ===== C. ns-precision keys far from the epoch ============================
  {
    std::printf("C. ns keys near INT64_MAX, 1 ns apart, no grid\n");
    Host h;
    h.mb.registerStreamSchema(schema(0));
    check(h.mb.load(manifest()).ok(), "C: loads");
    const std::int64_t far = std::numeric_limits<std::int64_t>::max() - 1000;
    const auto f = frame(records(bars(far, 1, 120), false));
    const auto fr = h.mb.ingestFrame(f.data(), f.size());
    check(fr.result.ok() && fr.ingestedRecords == 120, "C: 120 bars ingest");
    const auto col = column(h, "bars", "time");
    std::set<float> distinct(col.begin(), col.end());
    bool exact = col.size() == 120;
    for (int i = 0; exact && i < 120; ++i) exact = col[i] == static_cast<float>(i);
    check(distinct.size() == 120 && exact,
          "C: 120 distinct positions, exactly 1 ns apart (" + std::to_string(distinct.size()) + ")");
    double b = 0, p = 0;
    check(h.mb.scaleClock("xt", b, p) && p == 1e-6, "C: the clock's period is 1 ns");
    checkCandles(h, "C", 120);
    // A grid at 1 ns the far side of zero: the most negative values.
    Host g;
    g.mb.registerStreamSchema(schema(0));
    g.mb.load(manifest());
    const std::int64_t neg = std::numeric_limits<std::int64_t>::min() + 5;
    const auto fn = frame(records(bars(neg, 1, 120), false));
    check(g.mb.ingestFrame(fn.data(), fn.size()).result.ok(), "C: 120 bars near INT64_MIN ingest");
    const auto cn = column(g, "bars", "time");
    bool exactN = cn.size() == 120;
    for (int i = 0; exactN && i < 120; ++i) exactN = cn[i] == static_cast<float>(i);
    check(exactN, "C: ...exactly 1 ns apart too");
  }

  // ===== D. base plus steps on the wire, preferred full ====================
  {
    std::printf("D. compact on the wire, keyForm full\n");
    Host h;
    h.mb.registerStreamSchema(schema(kMinNs, /*compactOnWire=*/true));
    check(h.mb.load(manifest("full")).ok(), "D: loads");
    std::vector<Bar> bs;
    for (int i = 0; i < 120; ++i) bs.push_back({i, 100.0f, 1});
    const auto f = frame(records(bs, true));
    const auto fr = h.mb.ingestFrame(f.data(), f.size());
    check(fr.result.ok() && fr.ingestedRecords == 120, "D: 120 bars ingest [" + fr.result.message + "]");
    checkExact(h, "D", 120, 0.0, 1.0, kBaseMs, 60000.0);
    checkCandles(h, "D", 120);
    // And preferred compact: unchanged, the step count itself.
    Host c;
    c.mb.registerStreamSchema(schema(kMinNs, true));
    check(c.mb.load(manifest("compact")).ok(), "D: keyForm compact loads");
    check(c.mb.ingestFrame(f.data(), f.size()).result.ok(), "D: compact ingests");
    checkExact(c, "D compact", 120, 0.0, 1.0, kBaseMs, 60000.0);
  }

  // ===== E. merge and regions ===============================================
  {
    std::printf("E. a rewrite, and a region before the base\n");
    Host h;
    h.mb.registerStreamSchema(schema(kMinNs));
    check(h.mb.load(manifest()).ok(), "E: loads");
    const std::int64_t first = kBaseNs + 60 * kMinNs;  // the live edge: 15:03
    auto f = frame(records(bars(first, kMinNs, 60, 5), false));
    check(h.mb.ingestFrame(f.data(), f.size()).result.ok(), "E: 60 live bars ingest");
    checkExact(h, "E live", 60, 0.0, 1.0, kBaseMs + 60 * 60000.0, 60000.0);
    // A rewrite of bar 10 with a higher watermark: same position, new value.
    f = frame(records({{first + 10 * kMinNs, 150.0f, 9}}, false));
    auto fr = h.mb.ingestFrame(f.data(), f.size());
    const auto c = column(h, "bars", "c");
    check(fr.result.ok() && c.size() == 60 && c[10] == 150.0f, "E: the rewrite wins");
    checkExact(h, "E rewrite", 60, 0.0, 1.0, kBaseMs + 60 * 60000.0, 60000.0);
    // A region reply for the hour before the live edge (14:03 .. 15:02).
    const std::string ranges = R"([{"key":"time","lo":{"int64Value":")" +
                               std::to_string(kBaseNs) + R"("},"hi":{"int64Value":")" +
                               std::to_string(first - 1) + R"("}}])";
    const auto rec = records(bars(kBaseNs, kMinNs, 60, 3), false);
    const auto rr = h.mb.ingestRegionRanges("bars", ranges, rec.data(), rec.size());
    check(rr.result.ok() && rr.ingestedRecords == 60,
          "E: the region merges [" + rr.result.message + "]");
    // The base stays at the first value seen (15:03): earlier bars are negative.
    checkExact(h, "E region", 120, -60.0, 1.0, kBaseMs, 60000.0);
    checkCandles(h, "E", 120);
  }

  // ===== F. play.frames@1 ==================================================
  {
    std::printf("F. play.frames over the key, held full\n");
    Host h;
    h.mb.registerStreamSchema(schema(kMinNs, false, /*offerCompact=*/true, /*live=*/true));
    const std::string m = manifest("", R"({"type":"play.frames@1","source":"bars","key":"time"})");
    const std::string withFollow = m.substr(0, m.size() - 1) + R"(,"follow":{"type":"follow.live@1"}})";
    auto r = h.mb.load(withFollow);
    check(r.ok(), "F: play over a full-held key loads [" + r.message + "]");
    const auto f = frame(records(bars(kBaseNs + 7 * kMinNs, kMinNs, 20), false));
    const auto fr = h.mb.ingestFrame(f.data(), f.size());
    check(fr.result.ok(), "F: 20 frames ingest [" + fr.result.message + "]");
    auto col = column(h, "bars", "time");
    check(col.size() == 1 && col[0] == 19.0f,
          "F: following the newest frame, its key is at offset 19 from the first seen (" +
              (col.empty() ? std::string("none") : str(col[0])) + ")");
    check(h.mb.setPlayInput(R"({"op":"seek","frame":10})").ok(), "F: seek to frame 10");
    col = column(h, "bars", "time");
    check(col.size() == 1 && col[0] == 3.0f,
          "F: frame 10 (base + 10 steps) is offset 3 from the first seen 7 (" +
              (col.empty() ? std::string("none") : str(col[0])) + ")");
  }

  // ===== G. the pure clock =================================================
  {
    std::printf("G. streamColumnClock, full form\n");
    dc::StreamSchema s;
    check(dc::parseStreamSchema(schema(kMinNs), s).ok(), "G: schema parses");
    double b = 0, p = 0;
    bool ok = dc::streamColumnClock(s, "time", false, b, p, nullptr, kBaseNs);
    check(ok && b == static_cast<double>(kBaseMs) && p == 60000.0,
          "G: full, grid 60 s: baseMs is the base, periodMs the grid [" + str(b) + ", " +
              str(p) + "]");
    dc::StreamSchema n;
    dc::parseStreamSchema(schema(0), n);
    ok = dc::streamColumnClock(n, "time", false, b, p, nullptr, -1500000);
    check(ok && b == -1.5 && p == 1e-6,
          "G: full, no grid: 1 ns units, a negative sub-ms base [" + str(b) + ", " + str(p) +
              "]");
    check(dc::keyColumnUnit(s.keys[0]) == kMinNs && dc::keyColumnUnit(n.keys[0]) == 1,
          "G: keyColumnUnit is the grid, else 1");
  }

  // ===== H. an off-grid first value (review finding) ======================
  {
    std::printf("H. the base is floored to the grid\n");
    Host h;
    h.mb.registerStreamSchema(schema(kMinNs));
    check(h.mb.load(manifest()).ok(), "H: loads");
    // First a record 30 s past the 14:03 grid line, then on-grid bars.
    std::vector<Bar> bs{{kBaseNs + 30 * kSecNs, 100.0f, 1}};
    for (const Bar& b : bars(kBaseNs + kMinNs, kMinNs, 3)) bs.push_back(b);
    const auto f = frame(records(bs, false));
    check(h.mb.ingestFrame(f.data(), f.size()).result.ok(), "H: ingests");
    const auto col = column(h, "bars", "time");
    check(col == std::vector<float>{0.5f, 1.f, 2.f, 3.f},
          "H: base floored to 14:03, so on-grid bars are whole steps (0.5 1 2 3) [" +
              (col.size() == 4 ? str(col[0]) + " " + str(col[1]) : std::string("?")) + "]");
    double b = 0, p = 0;
    check(h.mb.scaleClock("xt", b, p) && b == static_cast<double>(kBaseMs),
          "H: the clock's base is the floored 14:03");
    check(dc::keyColumnBase(dc::StreamKey{}, std::numeric_limits<std::int64_t>::min()) ==
              std::numeric_limits<std::int64_t>::min(),
          "H: keyColumnBase at INT64_MIN with unit 1 is the value");
    dc::StreamSchema s;
    dc::parseStreamSchema(schema(kMinNs), s);
    check(dc::keyColumnBase(s.keys[0], -kMinNs - 1) == -2 * kMinNs &&
              dc::keyColumnBase(s.keys[0], std::numeric_limits<std::int64_t>::min() + 5) ==
                  std::numeric_limits<std::int64_t>::min() + 5,
          "H: negative values floor down; a floor past INT64_MIN keeps the value");
  }

  std::printf(g_fail ? "FAILED: %d\n" : "ALL PASSED\n", g_fail);
  return g_fail ? 1 : 0;
}
