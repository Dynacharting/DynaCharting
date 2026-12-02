// ENC-1805 — scale.time@1 over a KEYED stream's event-time key, read from the
// key's declared encoding (chart-fill SPEC specs/2026-12-01-chart-fill/SPEC.md
// D-m, D-h; treaty StreamKey, ENC-1758).
//
// A keyed schema has no timeBasis (treaty forbids one). The clock of a key
// column is what the schema declares for the key: the event-time key is int64
// nanoseconds of event time, and the column holds either the exact compact
// step count n (t = base + n * step) or the full value — held, since ENC-1838,
// as whole grid steps from the first value seen (t = base + v * grid).
// streamColumnClock derives both from the declaration; nothing here is
// shape-specific.
//
// What it proves (validate-node.mjs repeats A and B against the shipped wasm):
//   A. COMPACT: a keyed bars stream (compact on the wire, base 00:03, 1-minute
//      step) under scale.time@1 on its key: loads, ingests, and its x ticks are
//      wall-clock times — on the clock grid, never on a round step count, every
//      tick segment at n = (T - base) / step, the 01:15 tick pinned at n = 72,
//      and viewportJson's time window is base + n * step.
//   B. FULL: the same bars as int64 nanoseconds on the wire (10-minute bars):
//      ticks on the clock grid, each segment at v = (T - first) / grid
//      (ENC-1838: grid steps from the first value seen).
//   C. The keyForm preference picks the clock: a FULL-on-wire schema offering
//      a compact form, preferred `compact`, gets the step-count clock (A's
//      ticks); a COMPACT-on-wire schema preferred `full` gets the full-form
//      clock (ENC-1838: grid steps from the first value seen).
//   D. No clock is refused by name, in either order: a key that is not the
//      event-time key (no declared unit); a manifest loaded first makes that
//      schema's registration fail.
//   E. One scale maps one column's clock: two sources of one stream preferring
//      different forms of the key, on one scale, are refused at load.
//   F. A time axis over a key before its schema arrives draws no ticks and
//      says why; registering the schema draws them.
//   G. The pure clock: streamColumnClock's numbers, the x-lane basis unchanged.
#include "dc/commands/CommandProcessor.hpp"
#include "dc/manifest/Guide.hpp"
#include "dc/manifest/Manifest.hpp"
#include "dc/manifest/ManifestSceneBinding.hpp"
#include "dc/manifest/StreamSchema.hpp"
#include "dc/render/CpuBufferStore.hpp"
#include "dc/scene/ResourceRegistry.hpp"
#include "dc/scene/Scene.hpp"
#include "dc/text/GlyphAtlas.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <regex>
#include <string>
#include <vector>

#ifndef FONT_PATH
#error "FONT_PATH must name the test font"
#endif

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

constexpr int W = 800;
constexpr int H = 600;
// 2025-11-30 00:03:00 UTC: three minutes past a grid line, so a tick on a
// clock boundary is never on a round step count.
constexpr std::int64_t kBaseNs = 1764460980000LL * 1000000LL;
constexpr std::int64_t kMinNs = 60000LL * 1000000LL;
constexpr double kBaseMs = 1764460980000.0;

enum class Wire { Compact, Full };

// A keyed bars stream: key `time` (event time, ns), fields o h l c. The compact
// form (base 00:03, step `stepNs`) is offered; `wire` says which the records
// carry. `eventTime` false makes `time` a plain ordered key (no clock).
std::string schema(Wire wire, std::int64_t stepNs = kMinNs, bool eventTime = true,
                   bool live = true) {
  return std::string(R"JSON({"name":"bars","kind":"ohlc-bars","fields":[
  {"name":"o","dtype":"STREAM_FIELD_DTYPE_FLOAT32"},{"name":"h","dtype":"STREAM_FIELD_DTYPE_FLOAT32"},
  {"name":"l","dtype":"STREAM_FIELD_DTYPE_FLOAT32"},{"name":"c","dtype":"STREAM_FIELD_DTYPE_FLOAT32"}],
 "recordLayout":"STREAM_RECORD_LAYOUT_KEYED",
 "keys":[{"name":"time","dtype":"STREAM_KEY_DTYPE_INT64","kind":"STREAM_KEY_KIND_ORDERED",)JSON") +
         (eventTime ? R"("eventTime":true,)" : "") + R"("grid":{"int64Value":")" +
         std::to_string(stepNs) + R"("},
   "encoding":{)" +
         (wire == Wire::Compact ? R"("form":"STREAM_KEY_ENCODING_FORM_COMPACT",)" : "") +
         R"("compact":{"base":{"int64Value":")" + std::to_string(kBaseNs) +
         R"("},"step":{"int64Value":")" + std::to_string(stepNs) +
         R"("},"countDtype":"STREAM_KEY_COUNT_DTYPE_INT32"}}}],
 "live":)" + (live ? "true" : "false") + R"(,"bufferId":7})";
}

// A candle chart on scale.time over the key `time`. `xScale` replaces the x
// scale's declaration; `keyForm` ("" for none) is the source's preference.
std::string manifest(const std::string& xScale, const std::string& keyForm = "",
                     bool follow = true) {
  return R"({"version":"dc-manifest/1","id":"enc1805",
"data":{"sources":[{"id":"bars","type":"stream","stream":"bars","keys":["time"],
  "fields":["o","h","l","c"],"consume":"latestPerBucket")" +
         (keyForm.empty() ? std::string() : R"(,"keyForm":{"time":")" + keyForm + R"("})") +
         R"(}]},
"layout":{"type":"pane"},
"scales":[)" + xScale + R"(,
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"candles","type":"candle","from":"bars","pipeline":"instancedCandle@1",
  "encoding":{"x":{"scale":"xt","field":"time"},
    "yOpen":{"scale":"sy","field":"o"},"yClose":{"scale":"sy","field":"c"},
    "yHigh":{"scale":"sy","field":"h"},"yLow":{"scale":"sy","field":"l"},"width":{"value":0.004}}}],
"fit":[{"type":"fit.visibleX@1","scale":"sy"}],)" +
         (follow ? R"("follow":{"type":"follow.live@1"},)" : "") +
         R"("axes":[{"type":"x","scale":"xt"}]})";
}
const char* kWindow = R"({"id":"xt","type":"time","domain":[0,60],"range":[-1,1]})";
const char* kAuto =
    R"({"id":"xt","type":"time","domainFrom":{"data":"bars","field":"time"},"range":[-1,1]})";

struct Host {
  dc::Scene scene;
  dc::ResourceRegistry reg;
  dc::CommandProcessor cp{scene, reg};
  dc::CpuBufferStore store;
  dc::GlyphAtlas atlas;
  dc::ManifestSceneBinding mb{cp, scene, store};
  Host() {
    atlas.setAtlasSize(512);
    atlas.setGlyphPx(48);
    if (!atlas.loadFontFile(FONT_PATH)) {
      std::printf("  FAIL: cannot load the test font %s\n", FONT_PATH);
      ++g_fail;
    }
    mb.setGlyphAtlas(&atlas);
    mb.setSurfaceSize(W, H);
  }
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
// One APPEND frame on buffer 7 carrying bars n = [from, to): the key as a
// compact int32 step count or as full int64 ns (base + n * stepNs), then
// o h l c, then a watermark.
std::vector<std::uint8_t> frame(Wire wire, int from, int to, std::int64_t stepNs = kMinNs) {
  Wr rec;
  for (int i = from; i < to; ++i) {
    if (wire == Wire::Compact)
      rec.u(static_cast<std::uint32_t>(i), 4);
    else
      rec.u(static_cast<std::uint64_t>(kBaseNs + i * stepNs), 8);
    const float base = 100.0f + 20.0f * std::sin(0.13f * static_cast<float>(i));
    const float o = base, c = base + ((i % 2) ? 1.5f : -1.25f);
    for (float v : {o, std::max(o, c) + 1.0f, std::min(o, c) - 1.0f, c}) rec.f32(v);
    rec.u(1, 8);
  }
  Wr f;
  f.u(1, 1);
  f.u(7, 4);
  f.u(0, 4);
  f.u(rec.b.size(), 4);
  f.b.insert(f.b.end(), rec.b.begin(), rec.b.end());
  return f.b;
}

std::vector<float> guideSegments(Host& h) {
  std::vector<float> out;
  for (dc::Id id : h.mb.guideDrawItemIds()) {
    const dc::DrawItem* di = h.scene.getDrawItem(id);
    if (!di || di->pipeline != "lineAA@1") continue;
    const dc::Geometry* g = h.scene.getGeometry(di->geometryId);
    if (!g) continue;
    const auto* p = h.store.getCpuData(g->vertexBufferId);
    const auto n = h.store.getCpuDataSize(g->vertexBufferId);
    const std::size_t at = out.size();
    out.resize(at + n / 4);
    if (p && n) std::memcpy(out.data() + at, p, n);
  }
  return out;
}

// The binding's own clock lookup — the one its guides use (by scale id).
dc::GuideContext context(Host& h, const dc::GuideMeasure& measure) {
  const dc::Manifest& m = *h.mb.manifest();
  dc::GuideContext ctx{m, m.model().layout, h.mb.plotBox(), measure};
  ctx.streamTimeBasis = [&h](const std::string& scaleId, double& b, double& p) {
    return h.mb.scaleClock(scaleId, b, p);
  };
  return ctx;
}

std::vector<dc::GuideText> labelsOf(Host& h, std::vector<std::string>* warnings = nullptr) {
  dc::GuideMeasure measure = [](const std::string& t, double fontPx, double& w, double& hh) {
    w = t.size() * fontPx * 0.6 * 2.0 / W;
    hh = fontPx * 2.0 / H;
    return true;
  };
  const dc::GuideContext ctx = context(h, measure);
  std::vector<dc::GuideText> out;
  for (const auto& g : h.mb.manifest()->model().guides) {
    dc::GuideOutput o;
    g.generate(ctx, o);
    out.insert(out.end(), o.texts.begin(), o.texts.end());
    if (warnings) warnings->insert(warnings->end(), o.warnings.begin(), o.warnings.end());
  }
  return out;
}

// "HH:MM" on 2025-11-30 (UTC) -> epoch-ms.
double clockMs(const std::string& hhmm) {
  const int hh = std::atoi(hhmm.substr(0, 2).c_str());
  const int mm = std::atoi(hhmm.substr(3, 2).c_str());
  return 1764460800000.0 + hh * 3600000.0 + mm * 60000.0;
}

// The labels as clock times; every label must be HH:MM.
std::vector<double> clockTicks(const std::vector<dc::GuideText>& labels, std::string& seen) {
  static const std::regex hhmm("^[0-2][0-9]:[0-5][0-9]$");
  std::vector<double> ts;
  for (const auto& l : labels) {
    seen += l.text + " ";
    if (!std::regex_match(l.text, hhmm)) return {};
    ts.push_back(clockMs(l.text));
  }
  return ts;
}

// Every tick time T has a vertical tick segment at the scale value
// (T - baseMs) / periodMs — the column's own units.
int placedAt(Host& h, const std::vector<double>& ts, double baseMs, double periodMs) {
  dc::GuideMeasure none = [](const std::string&, double, double&, double&) { return false; };
  const dc::GuideContext ctx = context(h, none);
  const auto segs = guideSegments(h);
  int placed = 0;
  for (double t : ts) {
    double p = 0.0;
    if (!ctx.toPane("xt", dc::GuideDir::X, (t - baseMs) / periodMs, p)) continue;
    const double cx = ctx.paneToClipX(p);
    for (std::size_t i = 0; i + 3 < segs.size(); i += 4)
      if (segs[i] == segs[i + 2] && std::fabs(segs[i] - cx) < 1e-5) {
        ++placed;
        break;
      }
  }
  return placed;
}

// A: compact ticks (also C's preferred-compact case).
void checkCompactTicks(Host& h, const std::string& tag) {
  const auto labels = labelsOf(h);
  std::string seen;
  const auto ts = clockTicks(labels, seen);
  check(ts.size() >= 3, tag + ": >= 3 tick labels, all HH:MM [" + seen + "]");
  const double step = ts.size() >= 2 ? ts[1] - ts[0] : 0.0;
  bool onClock = step > 0.0, offSteps = step > 0.0;
  for (double t : ts) {
    if (std::fmod(t, step) != 0.0) onClock = false;
    if (std::fmod((t - kBaseMs) / 60000.0, step / 60000.0) == 0.0) offSteps = false;
  }
  check(onClock, tag + ": every tick is a whole multiple of the " + str(step / 60000.0) +
                     "-minute step in CLOCK time");
  check(offSteps, tag + ": ...and none is on a round step count (the base is 00:03)");
  check(placedAt(h, ts, kBaseMs, 60000.0) == static_cast<int>(ts.size()),
        tag + ": every tick segment sits at n = (T - base) / step");
  bool pinned = false;
  for (const auto& l : labels)
    if (l.text == "01:15") pinned = (clockMs("01:15") - kBaseMs) / 60000.0 == 72.0;
  check(pinned && placedAt(h, {clockMs("01:15")}, kBaseMs, 60000.0) == 1,
        tag + ": the '01:15' tick is at step count 72 = (01:15 - 00:03) / 1 min");
}

// B: full-ns ticks (also C's preferred-full case).
void checkFullTicks(Host& h, const std::string& tag) {
  std::vector<std::string> warns;
  const auto labels = labelsOf(h, &warns);
  std::string seen;
  const auto ts = clockTicks(labels, seen);
  check(ts.size() >= 3 && warns.empty(),
        tag + ": >= 3 tick labels, all HH:MM, no warning [" + seen + "]");
  const double step = ts.size() >= 2 ? ts[1] - ts[0] : 0.0;
  bool onClock = step > 0.0;
  for (double t : ts)
    if (std::fmod(t, step) != 0.0) onClock = false;
  check(onClock, tag + ": every tick is a whole multiple of the " + str(step / 60000.0) +
                     "-minute step in CLOCK time");
  // In the column's units (ENC-1838: 10-minute grid steps from the first bar,
  // 00:03): the tick for T sits at v = (T - 00:03) / 10 min.
  double b = 0, p = 0;
  check(h.mb.scaleClock("xt", b, p) && b == kBaseMs && p == 600000.0,
        tag + ": the clock is the first bar's ms plus grid steps [" + str(b) + ", " + str(p) +
            "]");
  check(placedAt(h, ts, kBaseMs, 600000.0) == static_cast<int>(ts.size()),
        tag + ": every tick segment sits at v = (T - first) / grid");
}

std::string loadMsg(Host& h, const std::string& m) { return h.mb.load(m).message; }

}  // namespace

int main() {
  std::printf("=== ENC-1805 scale.time@1 over a keyed event-time key ===\n");

  // ===== A. COMPACT on the wire ==============================================
  {
    std::printf("A. compact form: t = base + n * step\n");
    Host h;
    auto r = h.mb.registerStreamSchema(schema(Wire::Compact));
    check(r.ok(), "A: the keyed schema (compact on the wire) registers [" + r.message + "]");
    r = h.mb.load(manifest(kWindow));
    check(r.ok(), "A: scale.time@1 on key 'time' loads [" + r.message + "]");
    const auto f = frame(Wire::Compact, 0, 120);
    const auto fr = h.mb.ingestFrame(f.data(), f.size());
    check(fr.result.ok() && fr.ingestedRecords == 120,
          "A: 120 keyed bars ingest [" + fr.result.message + "]");
    check(!h.mb.drawItemIds().empty() && h.mb.guideWarnings().empty(),
          "A: draw items, no guide warning");
    checkCompactTicks(h, "A");
    const std::string vj = h.mb.viewportJson();
    std::smatch mx0, mt0, mx1, mt1;
    const bool got = std::regex_search(vj, mx0, std::regex(R"("x0":([-0-9.e+]+))")) &&
                     std::regex_search(vj, mt0, std::regex(R"("t0":([-0-9.e+]+))")) &&
                     std::regex_search(vj, mx1, std::regex(R"("x1":([-0-9.e+]+))")) &&
                     std::regex_search(vj, mt1, std::regex(R"("t1":([-0-9.e+]+))"));
    check(got && std::stod(mt0[1]) == kBaseMs + std::stod(mx0[1]) * 60000.0 &&
              std::stod(mt1[1]) == kBaseMs + std::stod(mx1[1]) * 60000.0,
          "A: viewportJson time window is base + n * step [" + vj + "]");
  }

  // ===== B. FULL on the wire (int64 ns) =====================================
  {
    std::printf("B. full form: the value is event time in ns\n");
    const std::int64_t tenMin = 10 * kMinNs;
    Host h;
    auto r = h.mb.registerStreamSchema(schema(Wire::Full, tenMin, true, false));
    check(r.ok(), "B: the keyed schema (full on the wire) registers [" + r.message + "]");
    r = h.mb.load(manifest(kAuto, "", false));
    check(r.ok(), "B: scale.time@1 (domainFrom the key) loads [" + r.message + "]");
    const auto f = frame(Wire::Full, 0, 114, tenMin);  // 00:03 .. 18:53
    const auto fr = h.mb.ingestFrame(f.data(), f.size());
    check(fr.result.ok() && fr.ingestedRecords == 114,
          "B: 114 keyed bars ingest [" + fr.result.message + "]");
    check(!h.mb.drawItemIds().empty() && h.mb.guideWarnings().empty(),
          "B: draw items, no guide warning");
    checkFullTicks(h, "B");
    // viewportJson's window: since ENC-1838 the column holds exact grid steps
    // from the first bar, so t0 IS the first bar's time (it was up to 68.72 s
    // off when the column held the ns narrowed to f32).
    const std::string vj = h.mb.viewportJson();
    std::smatch mt0;
    const bool got = std::regex_search(vj, mt0, std::regex(R"("t0":([-0-9.e+]+))"));
    check(got && std::stod(mt0[1]) == kBaseMs,
          "B: viewportJson time.t0 is the first bar's exact clock time [" + vj + "]");
  }

  // ===== C. the keyForm preference picks the clock ==========================
  {
    std::printf("C. keyForm preference\n");
    Host h;
    h.mb.registerStreamSchema(schema(Wire::Full));
    auto r = h.mb.load(manifest(kWindow, "compact"));
    check(r.ok(), "C: full on the wire, keyForm compact, loads [" + r.message + "]");
    std::vector<std::uint8_t> f = frame(Wire::Full, 0, 120);
    auto fr = h.mb.ingestFrame(f.data(), f.size());
    check(fr.result.ok() && fr.ingestedRecords == 120,
          "C: 120 bars ingest [" + fr.result.message + "]");
    checkCompactTicks(h, "C compact");

    Host g;
    g.mb.registerStreamSchema(schema(Wire::Compact, 10 * kMinNs, true, false));
    r = g.mb.load(manifest(kAuto, "full", false));
    check(r.ok(), "C: compact on the wire, keyForm full, loads [" + r.message + "]");
    f = frame(Wire::Compact, 0, 114);
    fr = g.mb.ingestFrame(f.data(), f.size());
    check(fr.result.ok() && fr.ingestedRecords == 114,
          "C: 114 bars ingest [" + fr.result.message + "]");
    checkFullTicks(g, "C full");
  }

  // ===== D. no clock: refused by name, in either order ======================
  {
    std::printf("D. a key with no declared clock is refused\n");
    Host h;
    h.mb.registerStreamSchema(schema(Wire::Compact, kMinNs, /*eventTime=*/false));
    const std::string m = loadMsg(h, manifest(kWindow));
    check(!m.empty() && has(m, "scale 'xt'") && has(m, "key 'time'") &&
              has(m, "not the schema's event-time key") && !h.mb.manifest(),
          "D: a non-event-time key, schema first: load fails by name [" + m + "]");
    Host g;
    check(g.mb.load(manifest(kWindow)).ok(), "D: the manifest alone loads");
    const auto r = g.mb.registerStreamSchema(schema(Wire::Compact, kMinNs, false));
    check(!r.ok() && has(r.message, "not the schema's event-time key") &&
              !g.mb.streamSchemaByName("bars"),
          "D: ...then that schema's registration fails, nothing registered [" + r.message + "]");
    // A linear scale over the same key is still fine (the control).
    Host c;
    c.mb.registerStreamSchema(schema(Wire::Compact, kMinNs, false));
    std::string lin = manifest(R"({"id":"xt","type":"linear","domain":[0,60],"range":[-1,1]})");
    check(c.mb.load(lin).ok(), "D: control: scale.linear@1 over that key loads");
  }

  // ===== E. one scale maps one column's clock ===============================
  // Judged on the form IN EFFECT (review finding): no preference and
  // `compact` hold the same column on a compact-on-wire stream.
  {
    std::printf("E. two sources of one key on one scale\n");
    auto two = [](const std::string& fa, const std::string& fb) {
      auto pref = [](const std::string& f) {
        return f.empty() ? std::string() : R"(,"keyForm":{"time":")" + f + R"("})";
      };
      return R"({"version":"dc-manifest/1","id":"e",
"data":{"sources":[
  {"id":"a","type":"stream","stream":"bars","keys":["time"],"fields":["c"],"consume":"latestPerBucket")" +
             pref(fa) + R"(},
  {"id":"b","type":"stream","stream":"bars","keys":["time"],"fields":["c"],"consume":"latestPerBucket")" +
             pref(fb) + R"(}]},
"scales":[{"id":"xt","type":"time","domain":[0,60],"range":[-1,1]},{"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"ma","type":"line","from":"a","pipeline":"line2d@1","encoding":{"x":{"scale":"xt","field":"time"},"y":{"scale":"sy","field":"c"}}},
  {"id":"mb","type":"line","from":"b","pipeline":"line2d@1","encoding":{"x":{"scale":"xt","field":"time"},"y":{"scale":"sy","field":"c"}}}],
"fit":[{"type":"fit.fixed@1","scale":"sy","min":0,"max":1}],"follow":{"type":"follow.live@1"}})";
    };
    {
      Host h;
      h.mb.registerStreamSchema(schema(Wire::Compact));
      const auto r = h.mb.load(two("", "compact"));
      check(r.ok(), "E: no preference + `compact` on a compact-on-wire stream: one form, loads [" +
                        r.message + "]");
      double b = 0, p = 0;
      check(h.mb.scaleClock("xt", b, p) && b == kBaseMs && p == 60000.0,
            "E: ...and its clock is the step-count clock");
    }
    {
      Host h;
      h.mb.registerStreamSchema(schema(Wire::Compact));
      const std::string m = loadMsg(h, two("compact", "full"));
      check(!m.empty() && has(m, "different forms") && has(m, "scale 'xt'"),
            "E: `compact` + `full` hold two forms: refused by name [" + m + "]");
    }
    {
      Host h;  // manifest first: no preference + `full` resolves only with the schema
      check(h.mb.load(two("", "full")).ok(), "E: no preference + `full`, no schema yet: loads");
      const auto r = h.mb.registerStreamSchema(schema(Wire::Compact));
      check(!r.ok() && has(r.message, "different forms"),
            "E: ...then a compact-on-wire schema makes them two forms: refused [" + r.message +
                "]");
    }
  }

  // ===== F. schema after the manifest ========================================
  {
    std::printf("F. the axis waits for the schema\n");
    Host h;
    check(h.mb.load(manifest(kWindow)).ok(), "F: the manifest loads before any schema");
    std::vector<std::string> warns;
    const auto none = labelsOf(h, &warns);
    bool said = false;
    for (const auto& w : warns) said = said || has(w, "an event-time key 'time'");
    check(none.empty() && said, "F: no ticks, and the axis says why");
    check(h.mb.registerStreamSchema(schema(Wire::Compact)).ok(), "F: the schema registers");
    const auto f = frame(Wire::Compact, 0, 120);
    h.mb.ingestFrame(f.data(), f.size());
    checkCompactTicks(h, "F");
  }

  // ===== G. the pure clock ==================================================
  {
    std::printf("G. streamColumnClock\n");
    dc::StreamSchema s;
    check(dc::parseStreamSchema(schema(Wire::Compact), s).ok(), "G: schema parses");
    double b = 0, p = 0;
    bool ok = dc::streamColumnClock(s, "time", true, b, p);
    check(ok && b == kBaseMs && p == 60000.0,
          "G: compact: baseMs " + str(b) + ", periodMs " + str(p));
    // ENC-1838: full form is held from a base (none given: 0) in grid units.
    ok = dc::streamColumnClock(s, "time", false, b, p);
    check(ok && b == 0.0 && p == 60000.0,
          "G: full: baseMs " + str(b) + ", periodMs " + str(p) + " (the grid)");
    std::string why;
    ok = dc::streamColumnClock(s, "", false, b, p, &why);
    check(!ok && has(why, "no x lane"), "G: a keyed stream's x lane has no clock [" + why + "]");
    ok = dc::streamColumnClock(s, "price", false, b, p, &why);
    check(!ok && has(why, "no key 'price'"), "G: an undeclared key has no clock [" + why + "]");
    dc::StreamSchema x;
    check(dc::parseStreamSchema(
              R"({"name":"bars","fields":[{"name":"c","dtype":"STREAM_FIELD_DTYPE_FLOAT32"}],"timeBasis":{"baseMs":"1764460980000","periodMs":"60000"},"bufferId":3})",
              x)
                  .ok() &&
              dc::streamColumnClock(x, "", false, b, p) && b == kBaseMs && p == 60000.0,
          "G: the x lane's timeBasis is unchanged");
    // Sub-millisecond bases stay exact to the ns (the remainder adds once).
    dc::StreamSchema n;
    dc::parseStreamSchema(
        R"({"name":"t","fields":[{"name":"c","dtype":"STREAM_FIELD_DTYPE_FLOAT32"}],"recordLayout":"STREAM_RECORD_LAYOUT_KEYED","keys":[{"name":"time","dtype":"STREAM_KEY_DTYPE_INT64","kind":"STREAM_KEY_KIND_ORDERED","eventTime":true,"encoding":{"compact":{"base":{"int64Value":"-1500000"},"step":{"int64Value":"250000"},"countDtype":"STREAM_KEY_COUNT_DTYPE_INT32"}}}],"bufferId":4})",
        n);
    ok = dc::streamColumnClock(n, "time", true, b, p);
    check(ok && b == -1.5 && p == 0.25,
          "G: base -1.5 ms, step 0.25 ms (negative and sub-ms) [" + str(b) + ", " + str(p) + "]");
  }

  std::printf(g_fail ? "FAILED: %d\n" : "ALL PASSED\n", g_fail);
  return g_fail ? 1 : 0;
}
