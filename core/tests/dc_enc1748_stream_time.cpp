// ENC-1748 — scale.time@1 over a stream's ordinal x, through the stream schema's
// time basis: real clock time on a streamed bar chart (manifest-view-plan SPEC
// specs/2026-11-30-manifest-view-plan/SPEC.md D4, D9, D10).
//
// A source.stream@1 source's time lane is its f32 bar ordinal `x`. The schema's
// timeBasis gives each bar its wall-clock time, t = baseMs + x * periodMs.
//
// What it proves (validate-node.mjs repeats A, B and D against the shipped wasm):
//   A. A manifest with source.stream@1 + scale.time@1 on x, loaded after a
//      schema with a timeBasis, ingests frames: nothing dropped, draw items > 0.
//   B. The x axis ticks are wall-clock times: every label is a whole multiple of
//      the tick step in CLOCK time while its bar number is not (the basis starts
//      3 minutes past the hour), and each tick segment the binding drew sits at
//      the bar (T - baseMs) / periodMs — pinned for the 01:15 tick at bar 72.
//      viewportJson's time window is baseMs + x * periodMs.
//   C. The same manifest with domainFrom on the stream's x (no literal domain)
//      auto-domains in bars.
//   D. No timeBasis is refused by name, in either order: a schema without one
//      registered first makes load fail; a manifest loaded first makes the
//      schema's registration fail; nothing is changed either way.
//   E. dtype refusals stay named: scale.time on a non-stream f32 column, on a
//      stream's non-x field, and on a stream's x plus a timestamp column.
//   F. Control: the same chart on scale.linear@1 labels bar numbers, and a time
//      axis with no schema registered yet draws no ticks and says why.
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
// 2025-11-30 00:03:00 UTC: three minutes past a ten-minute grid line, so a
// tick on a clock boundary is never on a round bar number.
constexpr double kBaseMs = 1764460800000.0 + 3 * 60000.0;
constexpr double kPeriodMs = 60000.0;

std::string schema(bool timeBasis = true) {
  return std::string(R"JSON({"name":"bars","kind":"ohlc-bars","fields":[
  {"name":"o","dtype":"STREAM_FIELD_DTYPE_FLOAT32"},{"name":"h","dtype":"STREAM_FIELD_DTYPE_FLOAT32"},
  {"name":"l","dtype":"STREAM_FIELD_DTYPE_FLOAT32"},{"name":"c","dtype":"STREAM_FIELD_DTYPE_FLOAT32"}],)JSON") +
         (timeBasis ? R"("timeBasis":{"baseMs":"1764460980000","periodMs":"60000","epochKnown":true},)"
                    : "") +
         R"("live":true,"bufferId":7})";
}

// A candle chart on scale.time over the stream's x: a 60-bar window following
// live, with an x axis. `xScale` replaces the x scale's declaration.
std::string manifest(const std::string& xScale =
                         R"({"id":"xt","type":"time","domain":[0,60],"range":[-1,1]})",
                     const std::string& xAxisScale = "xt") {
  return R"({"version":"dc-manifest/1","id":"enc1748",
"data":{"sources":[{"id":"bars","type":"stream","stream":"bars","fields":["o","h","l","c"],
  "consume":"latestPerBucket"}]},
"layout":{"type":"pane"},
"scales":[)" + xScale + R"(,
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"candles","type":"candle","from":"bars","pipeline":"instancedCandle@1",
  "encoding":{"x":{"scale":")" + xAxisScale + R"(","field":"x"},
    "yOpen":{"scale":"sy","field":"o"},"yClose":{"scale":"sy","field":"c"},
    "yHigh":{"scale":"sy","field":"h"},"yLow":{"scale":"sy","field":"l"},"width":{"value":0.004}}}],
"fit":[{"type":"fit.visibleX@1","scale":"sy"}],
"follow":{"type":"follow.live@1"},
"axes":[{"type":"x","scale":")" + xAxisScale + R"("}]})";
}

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

void putF32(std::vector<std::uint8_t>& b, float f) {
  std::uint8_t raw[4];
  std::memcpy(raw, &f, 4);
  b.insert(b.end(), raw, raw + 4);
}
// One APPEND frame on buffer 7 carrying bars [from, to).
std::vector<std::uint8_t> frame(int from, int to) {
  std::vector<std::uint8_t> rec;
  for (int i = from; i < to; ++i) {
    const float base = 100.0f + 20.0f * std::sin(0.13f * static_cast<float>(i));
    const float o = base, c = base + ((i % 2) ? 1.5f : -1.25f);
    for (float v : {static_cast<float>(i), o, std::max(o, c) + 1.0f, std::min(o, c) - 1.0f, c})
      putF32(rec, v);
  }
  std::vector<std::uint8_t> f{1};
  for (std::uint32_t v : {7u, 0u, static_cast<std::uint32_t>(rec.size())})
    for (int i = 0; i < 4; ++i) f.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
  f.insert(f.end(), rec.begin(), rec.end());
  return f;
}

// The binding's guide lineAA@1 segments (rect4, canvas clip).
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

dc::GuideContext context(Host& h, const dc::GuideMeasure& measure) {
  const dc::Manifest& m = *h.mb.manifest();
  dc::GuideContext ctx{m, m.model().layout, h.mb.plotBox(), measure};
  // ENC-1805: the lookup is by scale id (the scale names its stream column).
  ctx.streamTimeBasis = [&h, &m](const std::string& scaleId, double& b, double& p) {
    const dc::ManifestModel::ScaleEntry* e = m.model().scaleEntry(scaleId);
    if (!e || e->ordinalStream.empty()) return false;
    const dc::StreamSchema* sch = h.mb.streamSchemaByName(e->ordinalStream);
    if (!sch || !sch->hasTimeBasis) return false;
    b = static_cast<double>(sch->baseMs);
    p = static_cast<double>(sch->periodMs);
    return true;
  };
  return ctx;
}

// The axis labels (the scene holds glyphs, not text), via the guide's generate
// step with a fixed-width fake measure and the same basis lookup the binding uses.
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

}  // namespace

int main() {
  std::printf("=== ENC-1748 scale.time@1 over a stream's ordinal x ===\n");
  const std::regex hhmm("^[0-2][0-9]:[0-5][0-9]$");

  // ===== A. load after a schema with a timeBasis, ingest frames ==============
  Host h;
  {
    auto r = h.mb.registerStreamSchema(schema());
    check(r.ok(), "A: the schema with a timeBasis registers [" + r.message + "]");
    r = h.mb.load(manifest());
    check(r.ok(), "A: source.stream@1 + scale.time@1 on x loads [" + r.message + "]");
    const auto f = frame(0, 120);
    const auto fr = h.mb.ingestFrame(f.data(), f.size());
    check(fr.result.ok() && fr.ingestedRecords == 120,
          "A: 120 bars ingest [" + fr.result.message + "]");
    check(h.mb.droppedUnboundFrames() == 0 && h.mb.droppedUnregisteredFrames() == 0,
          "A: no frame dropped (unbound " + std::to_string(h.mb.droppedUnboundFrames()) + ")");
    check(!h.mb.drawItemIds().empty(),
          "A: draw items exist (" + std::to_string(h.mb.drawItemIds().size()) + ")");
    check(h.mb.guideWarnings().empty(),
          "A: no guide warning [" +
              (h.mb.guideWarnings().empty() ? std::string() : h.mb.guideWarnings()[0]) + "]");
  }

  // ===== B. ticks are wall-clock times ======================================
  {
    const auto labels = labelsOf(h);
    std::vector<double> ts;
    std::string seen;
    bool allClock = !labels.empty();
    for (const auto& l : labels) {
      seen += l.text + " ";
      if (!std::regex_match(l.text, hhmm)) allClock = false;
      else ts.push_back(clockMs(l.text));
    }
    check(allClock && ts.size() >= 3, "B: >= 3 tick labels, all HH:MM [" + seen + "]");
    const double step = ts.size() >= 2 ? ts[1] - ts[0] : 0.0;
    bool onClockGrid = step > 0.0, offBarGrid = step > 0.0;
    for (double t : ts) {
      if (std::fmod(t, step) != 0.0) onClockGrid = false;
      const double bar = (t - kBaseMs) / kPeriodMs;
      if (std::fmod(bar, step / kPeriodMs) == 0.0) offBarGrid = false;
    }
    check(onClockGrid, "B: every tick is a whole multiple of the " + str(step / 60000.0) +
                           "-minute step in CLOCK time");
    check(offBarGrid, "B: ...and none is on a round bar number (the basis starts at 00:03)");

    // The tick segments the binding drew sit at bar (T - baseMs) / periodMs.
    dc::GuideMeasure none = [](const std::string&, double, double&, double&) { return false; };
    const dc::GuideContext ctx = context(h, none);
    const auto segs = guideSegments(h);
    auto tickAt = [&](double clipX) {
      for (std::size_t i = 0; i + 3 < segs.size(); i += 4)
        if (segs[i] == segs[i + 2] && std::fabs(segs[i] - clipX) < 1e-5) return true;
      return false;
    };
    int placed = 0;
    for (double t : ts) {
      double p = 0.0;
      if (ctx.toPane("xt", dc::GuideDir::X, (t - kBaseMs) / kPeriodMs, p) &&
          tickAt(ctx.paneToClipX(p)))
        ++placed;
    }
    check(placed == static_cast<int>(ts.size()),
          "B: every labelled tick segment sits at bar (T - baseMs) / periodMs (" +
              std::to_string(placed) + "/" + std::to_string(ts.size()) + ")");
    // The pin: 01:15 UTC is bar 72 under baseMs 00:03, periodMs 60000.
    bool pinned = false;
    for (const auto& l : labels) {
      if (l.text != "01:15") continue;
      const double bar = (clockMs("01:15") - kBaseMs) / kPeriodMs;
      double p = 0.0;
      pinned = bar == 72.0 && ctx.toPane("xt", dc::GuideDir::X, 72.0, p) &&
               tickAt(ctx.paneToClipX(p)) &&
               std::fabs(l.x - ctx.paneToClipX(p)) < 1e-9;
    }
    check(pinned, "B: the '01:15' label and its tick are at bar 72 = (01:15 - 00:03) / 1 min");

    // viewportJson reports the window in wall-clock too.
    const std::string vj = h.mb.viewportJson();
    std::smatch mx0, mt0;
    const bool got = std::regex_search(vj, mx0, std::regex(R"("x0":([-0-9.e+]+))")) &&
                     std::regex_search(vj, mt0, std::regex(R"("t0":([-0-9.e+]+))"));
    check(got && std::stod(mt0[1]) == kBaseMs + std::stod(mx0[1]) * kPeriodMs,
          "B: viewportJson time.t0 == baseMs + x0 * periodMs [" + vj + "]");
  }

  // ===== C. domainFrom on the stream's x: an auto-domain in bars ============
  {
    Host c;
    c.mb.registerStreamSchema(schema());
    auto r = c.mb.load(manifest(
        R"({"id":"xt","type":"time","domainFrom":{"data":"bars","field":"x"},"range":[-1,1]})"));
    check(r.ok(), "C: domainFrom {bars, x} on scale.time@1 loads [" + r.message + "]");
    const auto f = frame(10, 50);
    c.mb.ingestFrame(f.data(), f.size());
    const auto* e = c.mb.manifest()->model().scaleEntry("xt");
    check(e && !e->scale->domain().empty && e->scale->domain().min == 10.0 &&
              e->scale->domain().max == 49.0,
          "C: the auto-domain is the bars held, [10, 49]");
    check(!c.mb.drawItemIds().empty() && c.mb.guideWarnings().empty(),
          "C: it draws, with no guide warning");
  }

  // ===== D. no timeBasis: refused by name, in either order ===================
  {
    Host d;
    d.mb.registerStreamSchema(schema(/*timeBasis=*/false));
    const auto r = d.mb.load(manifest());
    check(!r.ok() && r.status == dc::ManifestStatus::BadParam && has(r.message, "no timeBasis") &&
              has(r.message, "scale 'xt'") && r.path == "scales['xt']",
          "D: a schema without a timeBasis, then the manifest: load fails by name [" +
              r.message + "]");
    check(!d.mb.loaded(), "D: ...and nothing is loaded");
  }
  {
    Host d;
    auto r = d.mb.load(manifest());
    check(r.ok(), "D: the manifest alone loads (no schema yet) [" + r.message + "]");
    r = d.mb.registerStreamSchema(schema(/*timeBasis=*/false));
    check(!r.ok() && r.status == dc::ManifestStatus::BadParam && has(r.message, "no timeBasis") &&
              has(r.message, "scale 'xt'"),
          "D: the manifest, then a schema without a timeBasis: registration fails [" +
              r.message + "]");
    check(d.mb.streamSchemaCount() == 0, "D: ...and no schema is registered");
    // A frame on the unregistered buffer is counted and dropped, never drawn.
    const auto f = frame(0, 5);
    d.mb.ingestFrame(f.data(), f.size());
    check(d.mb.droppedUnregisteredFrames() == 1, "D: its frames are dropped, not guessed");
  }

  // ===== E. dtype refusals stay named =======================================
  {
    auto refuse = [](const std::string& json, const std::string& needle, const char* what) {
      Host e;
      const auto r = e.mb.load(json);
      check(!r.ok() && r.status == dc::ManifestStatus::DTypeMismatch && has(r.message, needle),
            std::string("E: ") + what + " [" + r.message + "]");
    };
    refuse(R"({"version":"dc-manifest/1","id":"e1",
"data":{"sources":[{"id":"d","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"scales":[{"id":"xt","type":"time","range":"width"}],
"marks":[{"id":"l","type":"line","from":"d","encoding":{"x":{"scale":"xt","field":"x"},"y":{"field":"y"}}}]})",
           "ordinal `x` lane of a source.stream@1", "scale.time on a plain f32 column");
    std::string onField = manifest();
    onField.replace(onField.find(R"("x":{"scale":"xt","field":"x"})"),
                    std::strlen(R"("x":{"scale":"xt","field":"x"})"),
                    R"("x":{"scale":"xt","field":"o"})");
    refuse(onField, "rejects field 'o' of dtype 'f32'", "scale.time on a stream's non-x field");
    refuse(R"({"version":"dc-manifest/1","id":"e3",
"data":{"sources":[{"id":"bars","type":"stream","stream":"bars","fields":["c"],"consume":"append"},
  {"id":"d","columns":{"t":{"dtype":"timestamp"},"y":{"dtype":"f32"}}}]},
"scales":[{"id":"xt","type":"time","domainFrom":{"data":"d","field":"t"},"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"l","type":"line","from":"bars","encoding":{"x":{"scale":"xt","field":"x"},"y":{"scale":"sy","field":"c"}}}],
"fit":[{"type":"fit.lifetime@1","scale":"sy"}],"follow":{"type":"follow.live@1"}})",
           "one kind of time value", "one scale on a timestamp column and a stream's x");
  }

  // ===== F. controls =========================================================
  {
    // scale.linear on the same lane labels bar numbers, not clock times.
    Host f;
    f.mb.registerStreamSchema(schema());
    auto r = f.mb.load(
        manifest(R"({"id":"xl","type":"linear","domain":[0,60],"range":[-1,1]})", "xl"));
    const auto fr = frame(0, 120);
    f.mb.ingestFrame(fr.data(), fr.size());
    const auto labels = labelsOf(f);
    bool numeric = !labels.empty();
    std::string seen;
    for (const auto& l : labels) {
      seen += l.text + " ";
      if (std::regex_match(l.text, hhmm) || std::fmod(std::atof(l.text.c_str()), 10.0) != 0.0)
        numeric = false;
    }
    check(r.ok() && numeric, "F: scale.linear on x labels round bar numbers [" + seen + "]");
  }
  {
    // A time axis over a stream with no schema yet draws no ticks and says so.
    Host g;
    g.mb.load(manifest());
    std::vector<std::string> warns;
    const auto labels = labelsOf(g, &warns);
    bool said = false;
    for (const auto& w : warns) said = said || has(w, "no registered schema with a timeBasis");
    check(labels.empty() && said, "F: no schema yet: no time ticks, and a warning names why");
  }

  // ===== G. a schema registered inside a frame: the next render redraws ====
  // (review fix) Guides are scene edits, so registerStreamSchema does not
  // redraw them inside a caller's frame; the next setSurfaceSize (which the
  // host calls every render) must, even at an unchanged size with no ingest.
  {
    Host g;
    g.mb.load(manifest());
    const auto ticksOnly = [&g] { return guideSegments(g).size() / 4; };
    const std::size_t before = ticksOnly();  // the spine only: no basis yet
    check(g.cp.applyJsonText(R"({"cmd":"beginFrame"})").ok, "G: beginFrame");
    check(g.mb.registerStreamSchema(schema()).ok(), "G: the schema registers inside the frame");
    check(g.cp.applyJsonText(R"({"cmd":"commitFrame"})").ok, "G: commitFrame");
    check(g.mb.setSurfaceSize(W, H).ok(), "G: the next render's setSurfaceSize (same size)");
    bool stale = false;
    for (const auto& w : g.mb.guideWarnings()) stale = stale || has(w, "no registered schema");
    check(!stale && ticksOnly() > before,
          "G: ...redraws the axis with the basis (segments " + std::to_string(before) + " -> " +
              std::to_string(ticksOnly()) + ", no stale warning)");
  }

  std::printf("%s (%d failure%s)\n", g_fail ? "FAILED" : "OK", g_fail, g_fail == 1 ? "" : "s");
  return g_fail ? 1 : 0;
}
