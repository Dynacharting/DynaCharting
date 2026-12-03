// ENC-1696 — `axis.x@1` / `axis.y@1`: optional axes placed in the layout gutter
// (manifest-view-plan SPEC specs/2026-11-30-manifest-view-plan/SPEC.md D6, D3).
//
// Acceptance (the ticket), natively — validate-node.mjs repeats the first two
// against the shipped wasm:
//   * a manifest with axis.y@1 yields tick (lineAA@1) and label (textSDF@1) draw
//     items INSIDE the left gutter, and a plot box inset by it;
//   * the same manifest without it yields zero axis draw items and plot box ==
//     pane;
//   * catalogue entries generated (the drift test covers the committed file;
//     here: both units are registered, documented, and their examples load).
//
// Also: ticks land where the data at that value lands (through the fit), and
// follow a fit change; the y title takes its own top band; x time labels use the
// ISO grammar, promoted to date-time across a UTC day; high-DPI (pixel ratio 2)
// doubles gutters and glyphs in device px; no font draws ticks and says so, then
// recovers when one arrives; a label wider than its gutter is dropped and
// reported; bad params and a missing layout are refused by name; the validator
// agrees; replacing the manifest removes every axis object.
#include "dc/commands/CommandProcessor.hpp"
#include "dc/manifest/Guide.hpp"
#include "dc/manifest/Instruction.hpp"
#include "dc/manifest/LayoutBox.hpp"
#include "dc/manifest/Manifest.hpp"
#include "dc/manifest/ManifestSceneBinding.hpp"
#include "dc/manifest/ManifestValidator.hpp"
#include "dc/math/NiceTicks.hpp"
#include "dc/render/CpuBufferStore.hpp"
#include "dc/scene/ResourceRegistry.hpp"
#include "dc/scene/Scene.hpp"
#include "dc/text/GlyphAtlas.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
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

bool near(double a, double b, double eps = 1e-5) { return std::fabs(a - b) <= eps; }
std::string str(double v) {
  char b[48];
  std::snprintf(b, sizeof b, "%.9g", v);
  return b;
}

constexpr int W = 800;
constexpr int H = 600;
constexpr dc::Id kBase = dc::ManifestSceneBinding::kIdBase;

// A line over (t, v). `xType` is "linear" (t f32) or "time" (t timestamp).
// `layout` / `axes` are spliced in when non-empty.
std::string manifestWith(const std::string& layout, const std::string& axes,
                         const std::string& xType = "linear",
                         const std::string& fit = R"([{"type":"lifetime","scale":"y"}])") {
  const char* tdtype = xType == "time" ? "timestamp" : "f32";
  std::string m = R"({"version":"dc-manifest/1","id":"axes-test",
  "data":{"sources":[{"id":"s","columns":{"t":{"dtype":")" + std::string(tdtype) +
                  R"("},"v":{"dtype":"f32"}}}]},)";
  if (!layout.empty()) m += R"("layout":)" + layout + ",";
  m += R"("scales":[
    {"id":"x","type":")" + xType + R"(","domainFrom":{"data":"s","field":"t"},"range":[-1,1]},
    {"id":"y","type":"linear","range":[-1,1]}],
  "marks":[{"id":"ln","type":"line","from":"s",
     "encoding":{"x":{"scale":"x","field":"t"},"y":{"scale":"y","field":"v"}}}],
  "fit":)" + fit;
  if (!axes.empty()) m += R"(,"axes":)" + axes;
  return m + "}";
}

using Cols = std::vector<dc::ManifestSceneBinding::ColumnValues>;
// n rows; t starts at t0 and steps dt; v is a slow wave around `mid`.
Cols rows(int n, double t0 = 0.0, double dt = 1.0, double mid = 50.0, double amp = 10.0) {
  Cols c{{"t", {}}, {"v", {}}};
  for (int i = 0; i < n; ++i) {
    c[0].values.push_back(t0 + dt * i);
    c[1].values.push_back(mid + amp * std::sin(0.37 * i));
  }
  return c;
}

struct Host {
  dc::Scene scene;
  dc::ResourceRegistry reg;
  dc::CommandProcessor cp{scene, reg};
  dc::CpuBufferStore store;
  dc::GlyphAtlas atlas;
  dc::ManifestSceneBinding mb{cp, scene, store};
  explicit Host(bool font = true, double ratio = 1.0) {
    atlas.setAtlasSize(512);
    atlas.setGlyphPx(48);
    if (font && !atlas.loadFontFile(FONT_PATH)) {
      std::printf("  FAIL: cannot load the test font %s\n", FONT_PATH);
      ++g_fail;
    }
    mb.setGlyphAtlas(&atlas);
    mb.setPixelRatio(ratio);
    mb.setSurfaceSize(W, H);
  }
};

struct Item {
  dc::Id id;
  std::string pipeline;
  std::vector<float> data;  // the bound geometry's buffer as floats
  std::uint32_t count;
};

std::vector<Item> guideItems(Host& h) {
  std::vector<Item> out;
  for (dc::Id id : h.mb.guideDrawItemIds()) {
    const dc::DrawItem* di = h.scene.getDrawItem(id);
    if (!di) continue;
    const dc::Geometry* g = h.scene.getGeometry(di->geometryId);
    if (!g) continue;
    Item it{id, di->pipeline, {}, g->vertexCount};
    const auto* p = h.store.getCpuData(g->vertexBufferId);
    const auto n = h.store.getCpuDataSize(g->vertexBufferId);
    it.data.resize(n / 4);
    if (p && n) std::memcpy(it.data.data(), p, n);
    out.push_back(std::move(it));
  }
  return out;
}

const Item* find(const std::vector<Item>& v, const char* pipeline) {
  for (const auto& i : v)
    if (i.pipeline == pipeline) return &i;
  return nullptr;
}

// Every rect4 segment / glyph8 quad (x0, y0, x1, y1 at stride) inside `r`.
// ENC-1810 — a glyph8 quad is the glyph's INK box grown by its SDF margin
// (GlyphInfo::pad atlas px; transparent field the edge's AA ramp runs into).
// Undo the margin with the quad's own UV rect, which spans ink + 2*pad texels
// of the Host's 512 atlas, so placement is judged on the ink.
double inkCorner(const Item& it, std::size_t i, int k) {
  if (it.data.size() < i + 8) return it.data[i + k];
  static const double pad = dc::GlyphAtlas().sdfRange();
  const bool isX = (k % 2) == 0;
  const double lo = it.data[i + (isX ? 0 : 1)], hi = it.data[i + (isX ? 2 : 3)];
  const double texels = std::abs(it.data[i + (isX ? 6 : 7)] - it.data[i + (isX ? 4 : 5)]) * 512.0;
  if (texels <= 2 * pad) return it.data[i + k];
  const double inset = (hi - lo) * pad / texels;
  return k < 2 ? it.data[i + k] + inset : it.data[i + k] - inset;
}

bool allInside(const Item& it, std::size_t stride, const dc::ClipRect& r, std::string* why) {
  for (std::size_t i = 0; i + 3 < it.data.size(); i += stride) {
    for (int k = 0; k < 4; k += 2) {
      const double x = stride == 8 ? inkCorner(it, i, k) : it.data[i + k];
      const double y = stride == 8 ? inkCorner(it, i, k + 1) : it.data[i + k + 1];
      if (!r.contains(x, y, 1e-5)) {
        if (why) *why = "(" + str(x) + ", " + str(y) + ") outside [" + str(r.xMin) + ", " +
                        str(r.xMax) + "] x [" + str(r.yMin) + ", " + str(r.yMax) + "]";
        return false;
      }
    }
  }
  return true;
}

// Sum of quad heights / count, in clip units (glyph8).
double meanGlyphHeight(const Item& it) {
  double s = 0;
  int n = 0;
  for (std::size_t i = 0; i + 7 < it.data.size(); i += 8, ++n) s += it.data[i + 3] - it.data[i + 1];
  return n ? s / n : 0.0;
}

const dc::Pane* manifestPane(Host& h) { return h.scene.getPane(h.mb.paneId()); }

// Drive a guide's generate step directly, with a fixed-width fake measure, to
// read back the label strings (the scene holds glyphs, not text).
std::vector<dc::GuideText> labelsOf(const dc::Manifest& m, const dc::PlotBox& box) {
  dc::GuideMeasure measure = [](const std::string& t, double fontPx, double& w, double& h) {
    w = t.size() * fontPx * 0.6 * 2.0 / W;
    h = fontPx * 2.0 / H;
    return true;
  };
  dc::GuideContext ctx{m, m.model().layout, box, measure};
  std::vector<dc::GuideText> out;
  for (const auto& g : m.model().guides) {
    dc::GuideOutput o;
    g.generate(ctx, o);
    out.insert(out.end(), o.texts.begin(), o.texts.end());
  }
  return out;
}

}  // namespace

int main() {
  std::printf("=== ENC-1696 axis.x@1 / axis.y@1 ===\n");
  const std::string kLayout = R"({"type":"pane"})";
  const double px = 2.0 / W, py = 2.0 / H;

  // ===== A. catalogue: registered, documented, examples load =================
  {
    auto& reg = dc::InstructionRegistry::global();
    for (const char* name : {"axis.x", "axis.y"}) {
      const dc::InstructionDef* d = reg.find(name, 1);
      check(d && d->category == dc::InstructionCategory::Guide && !d->doc.empty() &&
                !d->example.empty(),
            std::string("A: ") + name + "@1 is a documented guide unit");
      if (!d) continue;
      dc::Manifest m;
      auto r = m.load(d->example);
      check(r.ok(), std::string("A: ") + name + "@1's example loads [" + r.message + "]");
      dc::ManifestValidator v;
      check(v.validate(d->example).valid(), std::string("A: ") + name +
                                             "@1's example passes the validator");
    }
    const dc::SectionDef* sec = reg.section("axes");
    check(sec && !sec->required && sec->category == dc::InstructionCategory::Guide,
          "A: the optional `axes` section is registered");
  }

  // ===== B. no axis: zero axis draw items, plot box == pane ==================
  {
    Host h;
    auto r = h.mb.load(manifestWith(kLayout, ""));
    check(r.ok(), "B: layout, no axes: loads [" + r.message + "]");
    check(h.mb.ingestColumns("s", rows(40)).ok(), "B: ingest");
    const dc::PlotBox& b = h.mb.plotBox();
    check(b.fits && near(b.plot.xMin, -1) && near(b.plot.xMax, 1) && near(b.plot.yMin, -1) &&
              near(b.plot.yMax, 1),
          "B: plot box == pane == the canvas");
    check(h.mb.guideDrawItemIds().empty(), "B: zero axis draw items");
    check(!h.scene.getPane(h.mb.guidePaneId()), "B: no guide pane");
    check(!h.mb.drawItemIds().empty(), "B: the mark is drawn");
  }

  // ===== C. axis.y@1 (left): ticks + labels inside the left gutter ===========
  {
    Host h;
    auto r = h.mb.load(manifestWith(kLayout, R"([{"type":"y","scale":"y"}])"));
    check(r.ok(), "C: axis.y@1 loads [" + r.message + "]");
    check(h.mb.ingestColumns("s", rows(40)).ok(), "C: ingest");
    const dc::PlotBox& b = h.mb.plotBox();
    check(b.fits && near(b.plot.xMin, -1 + 64 * px) && near(b.plot.xMax, 1) &&
              near(b.plot.yMin, -1) && near(b.plot.yMax, 1),
          "C: the plot box is inset by exactly the 64px left gutter (xMin " + str(b.plot.xMin) +
              ")");
    const dc::Pane* mp = manifestPane(h);
    check(mp && near(mp->region.clipXMin, b.plot.xMin) && near(mp->region.clipXMax, 1),
          "C: the data pane's region (scissor) is the plot box");
    const auto items = guideItems(h);
    const Item* lines = find(items, "lineAA@1");
    const Item* text = find(items, "textSDF@1");
    check(items.size() == 2 && lines && text, "C: one lineAA@1 + one textSDF@1 axis draw item");
    const dc::ClipRect gutter = b.gutter(dc::GutterSide::Left);
    std::string why;
    if (lines) {
      check(lines->count >= 3 && lines->count * 4 == lines->data.size(),
            "C: spine + ticks are rect4 segments (" + std::to_string(lines->count) + ")");
      check(allInside(*lines, 4, gutter, &why), "C: every tick/spine segment is in the left gutter " + why);
    }
    if (text) {
      check(text->count >= 2 && text->count * 8 == text->data.size(),
            "C: labels are glyph8 quads (" + std::to_string(text->count) + ")");
      why.clear();
      check(allInside(*text, 8, gutter, &why), "C: every label glyph is in the left gutter " + why);
    }
    check(h.scene.getPane(h.mb.guidePaneId()) != nullptr, "C: the guide pane exists");
    const dc::Pane* gp = h.scene.getPane(h.mb.guidePaneId());
    check(gp && !gp->hasClearColor && near(gp->region.clipXMin, -1) && near(gp->region.clipXMax, 1),
          "C: the guide pane spans the layout pane and never clears");
    check(h.mb.guideWarnings().empty(), "C: no warnings");

    // Ticks land where the data at that value lands: the fit maps [lo, hi] onto
    // the scale range [-1, 1], which the plot box shows. Independently: nice
    // values of [lo, hi], placed linearly in the plot box's y extent.
    const dc::FitState* f = h.mb.manifest()->fit("y");
    if (f && lines) {
      const auto want = dc::computeNiceTicks64(f->lo, f->hi, 5);
      std::vector<double> got;
      for (std::size_t i = 4; i + 3 < lines->data.size(); i += 4) got.push_back(lines->data[i + 1]);
      std::vector<double> exp;
      for (double v : want.values) {
        const double y = b.plot.yMin + (v - f->lo) / (f->hi - f->lo) * (b.plot.yMax - b.plot.yMin);
        if (y >= -1 - 1e-9 && y <= 1 + 1e-9) exp.push_back(y);
      }
      bool same = got.size() == exp.size();
      for (std::size_t i = 0; same && i < got.size(); ++i) same = near(got[i], exp[i], 1e-5);
      check(same, "C: " + std::to_string(got.size()) + " ticks at the nice values of the fit [" +
                      str(f->lo) + ", " + str(f->hi) + "] (expected " +
                      std::to_string(exp.size()) + ")");
      // Tick marks point OUT of the plot box, 5 px long.
      check(near(lines->data[4], b.plot.xMin) && near(lines->data[6], b.plot.xMin - 5 * px),
            "C: a tick runs 5px outward from the plot edge");
    }
  }

  // ===== C2. the axis follows a fit change (visibleX) ========================
  {
    Host h;
    auto r = h.mb.load(manifestWith(kLayout, R"([{"type":"y","scale":"y"}])", "linear",
                                    R"([{"type":"visibleX","scale":"y"}])"));
    check(r.ok(), "C2: visibleX + axis.y loads [" + r.message + "]");
    h.mb.ingestColumns("s", rows(200, 0, 1, 1000, 400));
    auto before = guideItems(h);
    const dc::FitState* f = h.mb.manifest()->fit("y");
    const double span0 = f ? f->hi - f->lo : 0;
    check(h.mb.setVisibleXWindow(10, 12).ok(), "C2: narrow the visible window");
    f = h.mb.manifest()->fit("y");
    const double span1 = f ? f->hi - f->lo : 0;
    auto after = guideItems(h);
    const Item* l0 = find(before, "lineAA@1");
    const Item* l1 = find(after, "lineAA@1");
    check(span1 < span0 && l0 && l1 && l0->data != l1->data,
          "C2: the fit narrowed (" + str(span0) + " -> " + str(span1) + ") and the ticks moved");
    if (f && l1) {
      const auto want = dc::computeNiceTicks64(f->lo, f->hi, 5);
      std::size_t inPlot = 0;
      for (double v : want.values)
        if (v >= f->lo - 1e-9 && v <= f->hi + 1e-9) ++inPlot;
      check(l1->count == 1 + inPlot, "C2: the new ticks are the new fit's nice values (" +
                                         std::to_string(l1->count - 1) + " vs " +
                                         std::to_string(inPlot) + ")");
    }
  }

  // ===== C3. an inverted range ("height" = [1, 0]) labels every tick =========
  {
    auto labelGlyphs = [&](const std::string& yRange) {
      Host h;
      std::string m = manifestWith(kLayout, R"([{"type":"y","scale":"y"}])");
      const std::string from = R"({"id":"y","type":"linear","range":[-1,1]})";
      m.replace(m.find(from), from.size(), R"({"id":"y","type":"linear","range":)" + yRange + "}");
      if (!h.mb.load(m).ok()) return -1;
      h.mb.ingestColumns("s", rows(40));
      const auto items = guideItems(h);
      const Item* t = find(items, "textSDF@1");
      return t ? static_cast<int>(t->count) : 0;
    };
    const int up = labelGlyphs("[-1,1]"), height = labelGlyphs(R"("height")"),
              down = labelGlyphs("[1,-1]");
    check(up >= 4 && height == up && down == up,
          "C3: every tick is labelled whatever the range direction ([-1,1] " + std::to_string(up) +
              ", \"height\" " + std::to_string(height) + ", [1,-1] " + std::to_string(down) +
              " glyphs)");
  }

  // ===== C4. a y title never sits between the plot and a top x axis ==========
  {
    Host h;
    auto r = h.mb.load(manifestWith(
        kLayout, R"([{"type":"y","scale":"y","title":"P"},{"type":"x","scale":"x","side":"top"}])"));
    check(r.ok(), "C4: titled y + top x loads [" + r.message + "]");
    h.mb.ingestColumns("s", rows(40));
    const auto items = guideItems(h);
    // The x axis is the second guide: its lineAA item's first segment is its spine.
    const Item* xl = nullptr;
    int n = 0;
    for (const auto& it : items)
      if (it.pipeline == "lineAA@1" && ++n == 2) xl = &it;
    check(xl && near(xl->data[1], h.mb.plotBox().plot.yMax),
          "C4: the top x axis's spine is ON the plot box's top edge (" +
              str(xl ? xl->data[1] : 0) + " vs " + str(h.mb.plotBox().plot.yMax) + ")");
  }

  // ===== C5. the x axis follows a pan / zoom (ENC-1698's view window) =======
  {
    Host h;
    auto r = h.mb.load(manifestWith(kLayout, R"([{"type":"x","scale":"x"}])"));
    check(r.ok(), "C5: axis.x@1 loads [" + r.message + "]");
    h.mb.ingestColumns("s", rows(100));
    const auto before = guideItems(h);
    dc::ViewportInput zin;
    zin.op = dc::ViewportInput::Op::Zoom;
    zin.factor = 4.0;
    zin.anchor = 0.5;
    check(h.mb.setViewportInput(zin).ok(), "C5: zoom in 4x");
    dc::ViewportInput pan;
    pan.op = dc::ViewportInput::Op::Pan;
    pan.dx = -0.5;
    check(h.mb.setViewportInput(pan).ok(), "C5: pan half a window back");
    const dc::ViewState& v = h.mb.manifest()->view();
    const auto after = guideItems(h);
    const Item* l0 = find(before, "lineAA@1");
    const Item* l1 = find(after, "lineAA@1");
    check(v.active && l0 && l1 && l0->data != l1->data, "C5: the view window is in force and the ticks moved");
    if (l1 && v.active) {
      // Independently: the nice values of the window [x0, x1], placed linearly
      // across the plot box's x extent — where the data at that x is drawn.
      const dc::PlotBox& b = h.mb.plotBox();
      const auto want = dc::computeNiceTicks64(v.x0, v.x1, 5);
      std::vector<double> exp, got;
      for (double x : want.values) {
        const double c = b.plot.xMin + (x - v.x0) / (v.x1 - v.x0) * (b.plot.xMax - b.plot.xMin);
        if (c >= b.plot.xMin - 1e-9 && c <= b.plot.xMax + 1e-9) exp.push_back(c);
      }
      for (std::size_t i = 4; i + 3 < l1->data.size(); i += 4) got.push_back(l1->data[i]);
      bool same = got.size() == exp.size() && !got.empty();
      for (std::size_t i = 0; same && i < got.size(); ++i) same = near(got[i], exp[i], 1e-5);
      check(same, "C5: " + std::to_string(got.size()) + " x ticks at the nice values of the window [" +
                      str(v.x0) + ", " + str(v.x1) + "] (expected " + std::to_string(exp.size()) + ")");
    }
  }

  // ===== D. a y title takes its own top band ================================
  {
    Host h;
    h.mb.load(manifestWith(kLayout, R"J([{"type":"y","scale":"y","title":"Price (USD)"}])J"));
    h.mb.ingestColumns("s", rows(40));
    const dc::PlotBox& b = h.mb.plotBox();
    const double band = std::ceil(11 * 1.3) + 3;  // one label line + pad
    check(near(b.plot.yMax, 1 - band * py), "D: the title reserves an " + str(band) +
                                                "px top band (plot yMax " + str(b.plot.yMax) + ")");
    const auto items = guideItems(h);
    const Item* text = find(items, "textSDF@1");
    int inTop = 0;
    if (text)
      for (std::size_t i = 0; i + 7 < text->data.size(); i += 8)
        if (text->data[i + 1] >= b.plot.yMax - 1e-6) ++inTop;
    check(inTop >= 5, "D: the title's glyphs sit in the top gutter (" + std::to_string(inTop) + ")");
  }

  // ===== D2. ENC-1811: titleInset moves the y title, never the plot box =======
  // Acceptance: a manifest can put the y title >= N layout px from the canvas
  // edge without changing the plot box; the default is the historical 3 px.
  {
    struct Case {
      const char* side;
      const char* inset;  // "" = default
      double wantPx;      // expected distance from the pane edge, layout px
      double ratio;
    };
    const std::vector<Case> cases = {
        {"left", "", 3, 1.0},    {"left", "40", 40, 1.0},  {"right", "", 3, 1.0},
        {"right", "40", 40, 1.0}, {"left", "40", 40, 2.0}, {"left", "0", 0, 1.0},
    };
    for (const auto& c : cases) {
      Host h(true, c.ratio);
      std::string ax = std::string(R"([{"type":"y","scale":"y","title":"Price","side":")") +
                       c.side + "\"";
      if (*c.inset) ax += std::string(R"(,"titleInset":)") + c.inset;
      ax += "}]";
      const std::string name = std::string("D2 ") + c.side + " inset " +
                               (*c.inset ? c.inset : "default") + " @" + str(c.ratio) + "x";
      auto r = h.mb.load(manifestWith(kLayout, ax));
      check(r.ok(), name + ": loads [" + r.message + "]");
      dc::ManifestValidator v;
      check(v.validate(manifestWith(kLayout, ax)).valid(), name + ": the validator accepts it");
      h.mb.ingestColumns("s", rows(40));
      const dc::PlotBox& b = h.mb.plotBox();
      const bool left = std::string(c.side) == "left";
      // The reference: the same axis with no titleInset, same pixel ratio.
      Host ref(true, c.ratio);
      ref.mb.load(manifestWith(kLayout, std::string(R"([{"type":"y","scale":"y","title":"Price","side":")") +
                                            c.side + "\"}]"));
      ref.mb.ingestColumns("s", rows(40));
      const dc::PlotBox& d0 = ref.mb.plotBox();
      check(near(b.plot.xMin, d0.plot.xMin, 0) && near(b.plot.xMax, d0.plot.xMax, 0) &&
                near(b.plot.yMin, d0.plot.yMin, 0) && near(b.plot.yMax, d0.plot.yMax, 0),
            name + ": the plot box is exactly the default-inset one");
      const double dpx = b.clipPerPxX();  // one layout px in clip x, ratio included
      check(near(dpx, 2.0 * c.ratio / W), name + ": one layout px is " + str(c.ratio) +
                                              " surface px");
      const auto labels = labelsOf(*h.mb.manifest(), b);
      const dc::GuideText* t = nullptr;
      for (const auto& l : labels)
        if (l.text == "Price") t = &l;
      const double dist = !t ? -1 : left ? (t->x - (-1.0)) / dpx : (1.0 - t->x) / dpx;
      check(t && near(dist, c.wantPx, 1e-6) &&
                t->alignH == (left ? dc::TextAlignH::Left : dc::TextAlignH::Right),
            name + ": the title's anchor is " + str(dist) + " layout px from the " + c.side +
                " canvas edge (want " + str(c.wantPx) + ")");
      // And on the real glyphs: the title's ink starts >= the inset from the edge.
      const auto items = guideItems(h);
      const Item* text = find(items, "textSDF@1");
      double edgeInk = 1e9;
      if (text)
        for (std::size_t i = 0; i + 7 < text->data.size(); i += 8)
          if (text->data[i + 1] >= b.plot.yMax - 1e-6)  // a glyph in the top band
            edgeInk = std::min(edgeInk, left ? inkCorner(*text, i, 0) + 1.0
                                             : 1.0 - inkCorner(*text, i, 2));
      check(text && edgeInk / dpx >= c.wantPx - 1e-3,
            name + ": the title's drawn ink is " + str(edgeInk / dpx) + " layout px from the edge");
    }
    // Explicit 3 is the default, byte for byte.
    {
      Host a, b2;
      a.mb.load(manifestWith(kLayout, R"([{"type":"y","scale":"y","title":"Price"}])"));
      b2.mb.load(manifestWith(kLayout, R"([{"type":"y","scale":"y","title":"Price","titleInset":3}])"));
      a.mb.ingestColumns("s", rows(40));
      b2.mb.ingestColumns("s", rows(40));
      const auto ia = guideItems(a), ib = guideItems(b2);
      bool same = !ia.empty() && ia.size() == ib.size();
      for (std::size_t i = 0; same && i < ia.size(); ++i)
        same = ia[i].pipeline == ib[i].pipeline && ia[i].data == ib[i].data;
      check(same, "D2: titleInset 3 draws byte-identically to the default");
    }
  }

  // ===== E. axis.x@1 on a time scale: bottom gutter, ISO labels ==============
  {
    Host h;
    // 2026-11-30 09:00 UTC, one bar a minute for 90 minutes.
    const double t0 = 1795942800000.0;
    auto r = h.mb.load(manifestWith(kLayout, R"J([{"type":"x","scale":"x","title":"Time (UTC)"}])J",
                                    "time"));
    check(r.ok(), "E: axis.x@1 on scale.time loads [" + r.message + "]");
    h.mb.ingestColumns("s", rows(90, t0, 60000.0));
    const dc::PlotBox& b = h.mb.plotBox();
    const double xBand = 5 + 3 + std::ceil(11 * 1.3) + 3 + std::ceil(11 * 1.3) + 3;
    check(near(b.plot.yMin, -1 + xBand * py) && near(b.plot.xMin, -1),
          "E: the plot box is inset by the " + str(xBand) + "px bottom band");
    const auto items = guideItems(h);
    const dc::ClipRect g = b.gutter(dc::GutterSide::Bottom);
    std::string why;
    const Item* lines = find(items, "lineAA@1");
    const Item* text = find(items, "textSDF@1");
    check(lines && allInside(*lines, 4, g, &why), "E: ticks in the bottom gutter " + why);
    why.clear();
    check(text && allInside(*text, 8, g, &why), "E: labels + title in the bottom gutter " + why);
    const auto labels = labelsOf(*h.mb.manifest(), b);
    const std::regex hhmm("^[0-2][0-9]:[0-5][0-9]$");
    int ok = 0, total = 0;
    std::string seen;
    for (const auto& l : labels) {
      if (l.text == "Time (UTC)") continue;
      ++total;
      seen += l.text + " ";
      if (std::regex_match(l.text, hhmm)) ++ok;
    }
    check(total >= 3 && ok == total, "E: minute-grid labels read HH:MM [" + seen + "]");
  }

  // ===== E2. across a UTC day: date-time labels (DC-L-1391's rule) ===========
  {
    Host h;
    const double t0 = 1795996800000.0 - 3 * 3600000.0;  // 21:00 the day before midnight
    h.mb.load(manifestWith(kLayout, R"([{"type":"x","scale":"x"}])", "time"));
    h.mb.ingestColumns("s", rows(60, t0, 6 * 60000.0));  // 6 hours
    const auto labels = labelsOf(*h.mb.manifest(), h.mb.plotBox());
    const std::regex dt("^[0-9]{4}-[0-9]{2}-[0-9]{2} [0-2][0-9]:[0-5][0-9]$");
    int ok = 0;
    std::string seen;
    for (const auto& l : labels) {
      seen += l.text + " | ";
      if (std::regex_match(l.text, dt)) ++ok;
    }
    check(!labels.empty() && ok == static_cast<int>(labels.size()),
          "E2: a grid crossing midnight is labelled YYYY-MM-DD HH:MM [" + seen + "]");
  }

  // ===== E3. numeric labels: f64 ticks, decimals from the step ===============
  {
    const auto t = dc::computeNiceTicks64(95000.11, 95000.19, 5);
    bool exact = t.values.size() >= 3;
    for (double v : t.values) exact = exact && near(v / t.step, std::round(v / t.step), 1e-9);
    check(near(t.step, 0.02, 1e-12) && exact,
          "E3: computeNiceTicks64 resolves a 0.02 step at 95,000 (" +
              std::to_string(t.values.size()) + " ticks)");
    Host h;
    h.mb.load(manifestWith(kLayout, R"([{"type":"y","scale":"y"}])", "linear",
                           R"([{"type":"fixed","scale":"y","min":95000.11,"max":95000.19}])"));
    h.mb.ingestColumns("s", rows(10, 0, 1, 95000.15, 0.03));
    const auto labels = labelsOf(*h.mb.manifest(), h.mb.plotBox());
    std::string seen;
    bool good = !labels.empty();
    for (const auto& l : labels) {
      seen += l.text + " ";
      good = good && std::regex_match(l.text, std::regex("^95000\\.[0-9]{2}$"));
    }
    check(good, "E3: sub-cent labels at BTC magnitude read 95000.xx [" + seen + "]");
  }

  // ===== F. high-DPI: gutter and glyphs scale with the pixel ratio ===========
  {
    Host h1(true, 1.0), h2(true, 2.0);
    const std::string m = manifestWith(kLayout, R"([{"type":"y","scale":"y"}])");
    h1.mb.load(m);
    h2.mb.load(m);
    h1.mb.ingestColumns("s", rows(40));
    h2.mb.ingestColumns("s", rows(40));
    check(near(h2.mb.plotBox().plot.xMin, -1 + 2 * 64 * px),
          "F: ratio 2: the 64px gutter is 128 device px (xMin " + str(h2.mb.plotBox().plot.xMin) + ")");
    const auto i1 = guideItems(h1), i2 = guideItems(h2);
    const Item* t1 = find(i1, "textSDF@1");
    const Item* t2 = find(i2, "textSDF@1");
    const double g1 = t1 ? meanGlyphHeight(*t1) : 0, g2 = t2 ? meanGlyphHeight(*t2) : 0;
    check(g1 > 0 && near(g2 / g1, 2.0, 0.02), "F: ratio 2: glyphs are twice as tall (" + str(g2 / g1) + "x)");
    const dc::DrawItem* l2 = nullptr;
    for (const auto& it : guideItems(h2))
      if (it.pipeline == "lineAA@1") l2 = h2.scene.getDrawItem(it.id);
    check(l2 && near(l2->lineWidth, 2.0), "F: ratio 2: a 1px axis line is 2 device px wide");
    // Changing the ratio on a live view re-lays it out.
    check(h1.mb.setPixelRatio(2.0).ok() && near(h1.mb.plotBox().plot.xMin, h2.mb.plotBox().plot.xMin),
          "F: setPixelRatio on a live view moves the plot box");
    check(!h1.mb.setPixelRatio(0).ok() && !h1.mb.setPixelRatio(NAN).ok() && !h1.mb.setPixelRatio(17).ok(),
          "F: a ratio outside (0, 16] is refused");
  }

  // ===== F2 (ENC-1813). the DATA mark's line width scales too ================
  // The mark's lineWidth is layout px; at ratio 2 it is twice the device px. A
  // live ratio change restyles it in place: the encoded bytes do not move. With
  // and without a layout box (the no-layout path returns before relayout).
  for (const std::string& layout : {std::string(kLayout), std::string()}) {
    const std::string tag = layout.empty() ? " (no layout)" : " (layout)";
    Host h1(true, 1.0), h2(true, 2.0);
    const std::string m = manifestWith(layout, "");
    check(h1.mb.load(m).ok() && h2.mb.load(m).ok(), "F2: load" + tag);
    h1.mb.ingestColumns("s", rows(40));
    h2.mb.ingestColumns("s", rows(40));
    auto markLine = [](Host& h) -> const dc::DrawItem* {
      for (dc::Id id : h.mb.drawItemIds())
        if (const dc::DrawItem* d = h.scene.getDrawItem(id); d && d->pipeline == "lineAA@1") return d;
      return nullptr;
    };
    const dc::DrawItem* d1 = markLine(h1);
    const dc::DrawItem* d2 = markLine(h2);
    check(d1 && d2, "F2: both hosts wired the data line" + tag);
    if (!d1 || !d2) continue;
    check(d1->lineWidth == 1.0f, "F2: ratio 1: the data line is the compiled 1 px" + tag);
    check(d2->lineWidth == 2.0f * d1->lineWidth,
          "F2: ratio 2: the data line is twice the device px (" + str(d2->lineWidth) + ")" + tag);
    // ENC-1815: and the scale the backends apply to the pixel sizes that are not
    // fields (candle wick, per-row point size) rides the same path.
    check(d1->pxScale == 1.0f && d2->pxScale == 2.0f,
          "F2 (ENC-1815): pxScale is the ratio (1 / " + str(d2->pxScale) + ")" + tag);
    // Live change: restyled, not re-encoded.
    const dc::Geometry* g = h1.scene.getGeometry(d1->geometryId);
    const auto ver = g ? h1.store.getCpuDataVersion(g->vertexBufferId) : 0;
    check(h1.mb.setPixelRatio(2.0).ok() && markLine(h1) && markLine(h1)->lineWidth == 2.0f,
          "F2: setPixelRatio(2) on a live view restyles the data line" + tag);
    check(g && h1.store.getCpuDataVersion(g->vertexBufferId) == ver,
          "F2: ...without re-encoding it (render bytes untouched)" + tag);
    // A later ingest re-applies the compiled style: still scaled, not doubled again.
    h1.mb.ingestColumns("s", rows(41));
    check(markLine(h1) && markLine(h1)->lineWidth == 2.0f && markLine(h1)->pxScale == 2.0f,
          "F2: an ingest after the change keeps 2 px (scaled once)" + tag);
    check(h1.mb.setPixelRatio(1.0).ok() && markLine(h1) && markLine(h1)->lineWidth == 1.0f &&
              markLine(h1)->pxScale == 1.0f,
          "F2: back to ratio 1 is back to 1 px" + tag);
  }

  // ===== F3 (ENC-1813 review). a squatter on a mark's id is not restyled =====
  {
    Host h;
    h.mb.load(manifestWith(kLayout, ""));
    h.mb.ingestColumns("s", rows(40));
    const dc::Id di = h.mb.drawItemIds().empty() ? 0 : h.mb.drawItemIds().front();
    const std::string sid = std::to_string(di);
    h.cp.applyJsonText(R"({"cmd":"delete","id":)" + sid + "}");
    h.cp.applyJsonText(R"({"cmd":"createPane","id":6100})");
    h.cp.applyJsonText(R"({"cmd":"createLayer","id":6101,"paneId":6100})");
    h.cp.applyJsonText(R"({"cmd":"createDrawItem","id":)" + sid + R"(,"layerId":6101})");
    h.cp.applyJsonText(R"({"cmd":"setDrawItemStyle","drawItemId":)" + sid + R"(,"lineWidth":5})");
    const dc::DrawItem* sq = h.scene.getDrawItem(di);
    check(di && sq && sq->layerId == 6101 && sq->lineWidth == 5.0f, "F3: the squatter is in place");
    h.mb.setPixelRatio(2.0);
    sq = h.scene.getDrawItem(di);
    check(sq && sq->lineWidth == 5.0f, "F3: setPixelRatio leaves a control-path draw item alone");
  }

  // ===== G. no font: ticks, no text, a warning; text when a font arrives ======
  {
    Host h(false);
    h.mb.load(manifestWith(kLayout, R"([{"type":"y","scale":"y","title":"P"}])"));
    h.mb.ingestColumns("s", rows(40));
    auto items = guideItems(h);
    check(find(items, "lineAA@1") && !find(items, "textSDF@1"), "G: no font: ticks, no text");
    bool warned = false;
    for (const auto& w : h.mb.guideWarnings()) warned = warned || w.find("no font") != std::string::npos;
    check(warned, "G: ...and it says so (guideWarnings)");
    h.atlas.loadFontFile(FONT_PATH);
    h.mb.setSurfaceSize(W, H);  // the next render
    items = guideItems(h);
    check(find(items, "textSDF@1") && h.mb.guideWarnings().empty(),
          "G: the first render after loadFont draws the labels");
  }

  // ===== H. a label wider than its gutter is dropped and reported ============
  {
    Host h;
    h.mb.load(manifestWith(kLayout, R"([{"type":"y","scale":"y","size":12}])"));
    h.mb.ingestColumns("s", rows(40, 0, 1, 123456, 1000));
    const auto hItems = guideItems(h);
    check(!find(hItems, "textSDF@1"), "H: no label fits a 12px gutter, none is drawn");
    bool named = false;
    for (const auto& w : h.mb.guideWarnings())
      named = named || (w.find("did not fit") != std::string::npos && w.find("size") != std::string::npos);
    check(named, "H: the warning names the misfit and `size`");
  }

  // ===== I. refusals, by name; the validator agrees ==========================
  {
    struct Bad {
      const char* what;
      std::string json;
      const char* mustName;
    };
    const std::vector<Bad> bad = {
        {"no layout", manifestWith("", R"([{"type":"y","scale":"y"}])"), "layout.pane@1"},
        {"dangling scale", manifestWith(kLayout, R"([{"type":"y","scale":"nope"}])"), "'nope'"},
        {"y axis on the x scale", manifestWith(kLayout, R"([{"type":"y","scale":"x"}])"), "y channel"},
        {"x axis on the y scale", manifestWith(kLayout, R"([{"type":"x","scale":"y"}])"), "x channel"},
        {"wrong side", manifestWith(kLayout, R"([{"type":"y","scale":"y","side":"bottom"}])"), "side"},
        {"unknown param", manifestWith(kLayout, R"([{"type":"y","scale":"y","rotate":90}])"), "rotate"},
        {"bad colour", manifestWith(kLayout, R"([{"type":"y","scale":"y","tickColor":"red"}])"), "tickColor"},
        {"unknown axis", manifestWith(kLayout, R"([{"type":"z","scale":"y"}])"), "axis.z"},
        {"size out of range", manifestWith(kLayout, R"([{"type":"y","scale":"y","size":0}])"), "size"},
        {"negative titleInset", manifestWith(kLayout, R"([{"type":"y","scale":"y","title":"P","titleInset":-1}])"), "titleInset"},
        {"titleInset on axis.x", manifestWith(kLayout, R"([{"type":"x","scale":"x","titleInset":8}])"), "titleInset"},
        {"non-ASCII title",manifestWith(kLayout, "[{\"type\":\"y\",\"scale\":\"y\",\"title\":\"Pr\u00e9\"}]"), "ASCII"},
    };
    for (const auto& b : bad) {
      dc::Manifest m;
      auto r = m.load(b.json);
      check(!r.ok() && r.message.find(b.mustName) != std::string::npos,
            std::string("I: ") + b.what + " refused naming " + b.mustName + " [" + r.message + "]");
      dc::ManifestValidator v;
      check(!v.validate(b.json).valid(), std::string("I: ...and the validator refuses it too"));
    }
  }

  // ===== J. replacing the manifest removes every axis object =================
  {
    Host h;
    h.mb.load(manifestWith(kLayout, R"([{"type":"y","scale":"y"},{"type":"x","scale":"x"}])"));
    h.mb.ingestColumns("s", rows(40));
    check(guideItems(h).size() == 4, "J: two axes -> four draw items");
    h.mb.load(manifestWith(kLayout, ""));
    h.mb.ingestColumns("s", rows(40));
    check(h.mb.guideDrawItemIds().empty() && !h.scene.getPane(h.mb.guidePaneId()),
          "J: no axes after the replacement, and no guide pane");
    check(h.mb.plotBox().fits && near(h.mb.plotBox().plot.xMin, -1) && near(h.mb.plotBox().plot.yMin, -1),
          "J: plot box == pane again");
    h.mb.clear();
    check(!h.scene.getPane(h.mb.guidePaneId()), "J: clear() leaves nothing");
  }

  std::printf("%s (%d failure%s)\n", g_fail ? "FAILED" : "PASSED", g_fail, g_fail == 1 ? "" : "s");
  return g_fail ? 1 : 0;
}
