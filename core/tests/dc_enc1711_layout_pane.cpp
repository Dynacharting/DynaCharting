// ENC-1711 — `layout.pane@1`: the pane layout box, a plot box plus gutters
// (manifest-view-plan SPEC §3 (e), D6).
//
// Acceptance (the ticket):
//   * a pane with no reservations has plot box == pane rect;
//   * a 40px left reservation insets the plot box by exactly 40px, and mark
//     output stays inside it;
//   * the catalogue entry is generated (dc_enc1692_catalogue's drift test covers
//     the committed file; here: the unit is registered, documented and its
//     example loads).
//
// The reservation comes from `guide.testGutter@1` (dc_enc1711_test_gutter_unit.cpp),
// a test-only unit nothing in core/src names — standing in for the axis units
// (ENC-1696), and proving a reservation needs no edit to the layout unit.
//
// Also covered: reservations stack; a too-narrow surface refuses visibly (marks
// not drawn, refusal names the gutters) and recovers; an unknown surface size
// with a reservation waits; a resize moves the transform without re-encoding; no
// `layout` is v0 byte for byte (no transform, no pane-region change), including
// after a layout manifest is replaced; a reservation without a layout is an
// error naming layout.pane@1; bad params are refused by name; the validator
// (the data-free front-end) agrees with load.
#include "dc/commands/CommandProcessor.hpp"
#include "dc/manifest/Instruction.hpp"
#include "dc/manifest/LayoutBox.hpp"
#include "dc/manifest/Manifest.hpp"
#include "dc/manifest/ManifestSceneBinding.hpp"
#include "dc/manifest/ManifestValidator.hpp"
#include "dc/render/CpuBufferStore.hpp"
#include "dc/scene/ResourceRegistry.hpp"
#include "dc/scene/Scene.hpp"

#include <cmath>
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

bool near(double a, double b, double eps = 1e-6) { return std::fabs(a - b) <= eps; }

// A point + line + candle view whose x and y scales span pane-local clip
// [-1, 1] for the points/line (so the data extremes land exactly on the plot
// box edges), and [-0.9, 0.9] for the candles (so a body's half-width stays in
// the pane). `layoutJson` / `guidesJson` are spliced in (empty => absent).
// ENC-1697: y and yc are fit.lifetime@1 scales, so after the first ingest their
// marks carry the FIT transform composed with the plot-box one — every extent
// check below measures through that composition.
std::string manifestWith(const std::string& layoutJson, const std::string& guidesJson) {
  std::string m = R"({"version":"dc-manifest/1","id":"layout-test",
  "data":{"sources":[{"id":"s","columns":{
    "t":{"dtype":"f32"},"v":{"dtype":"f32"},
    "o":{"dtype":"f32"},"h":{"dtype":"f32"},"l":{"dtype":"f32"},"c":{"dtype":"f32"}}}]},)";
  if (!layoutJson.empty()) m += R"("layout":)" + layoutJson + ",";
  m += R"("scales":[
    {"id":"x","type":"linear","domainFrom":{"data":"s","field":"t"},"range":[-1,1]},
    {"id":"y","type":"linear","range":[-1,1]},
    {"id":"xc","type":"linear","domainFrom":{"data":"s","field":"t"},"range":[-0.9,0.9]},
    {"id":"yc","type":"linear","range":[-0.9,0.9]}],
  "marks":[
    {"id":"pts","type":"point","from":"s","pipeline":"points@1",
     "encoding":{"x":{"scale":"x","field":"t"},"y":{"scale":"y","field":"v"}}},
    {"id":"ln","type":"line","from":"s","pipeline":"line2d@1",
     "encoding":{"x":{"scale":"x","field":"t"},"y":{"scale":"y","field":"v"}}},
    {"id":"cd","type":"candle","from":"s","pipeline":"instancedCandle@1",
     "encoding":{"x":{"scale":"xc","field":"t"},
       "yOpen":{"scale":"yc","field":"o"},"yClose":{"scale":"yc","field":"c"},
       "yHigh":{"scale":"yc","field":"h"},"yLow":{"scale":"yc","field":"l"},
       "width":{"value":0.02}}}],
  "fit":[{"type":"lifetime","scale":"y"},{"type":"lifetime","scale":"yc"}])";
  if (!guidesJson.empty()) m += R"(,"testGuides":)" + guidesJson;
  m += "}";
  return m;
}

using Cols = std::vector<dc::ManifestSceneBinding::ColumnValues>;
Cols rows(int n) {
  Cols c{{"t", {}}, {"v", {}}, {"o", {}}, {"h", {}}, {"l", {}}, {"c", {}}};
  for (int i = 0; i < n; ++i) {
    const double b = 50.0 + 10.0 * std::sin(0.7 * i);
    c[0].values.push_back(i);
    c[1].values.push_back(b);
    c[2].values.push_back(b - 1);
    c[3].values.push_back(b + 3);
    c[4].values.push_back(b - 3);
    c[5].values.push_back(b + 1);
  }
  return c;
}

struct Host {
  dc::Scene scene;
  dc::ResourceRegistry reg;
  dc::CommandProcessor cp{scene, reg};
  dc::CpuBufferStore store;
  dc::ManifestSceneBinding mb{cp, scene, store};
};

// The draw item's transform applied to a point (identity when none).
void xform(const dc::Scene& scene, const dc::DrawItem& di, double& x, double& y) {
  if (!di.transformId) return;
  const dc::Transform* t = scene.getTransform(di.transformId);
  if (!t) return;
  x = t->params.sx * x + t->params.tx;
  y = t->params.sy * y + t->params.ty;
}

// ENC-1697 — every wired mark here binds a fitted y scale ('y' or 'yc'), so its
// draw item carries that scale's FIT transform, which the binding composes with
// the plot-box transform L (L.x, L.sy * F.y). With an identity L — no layout, or
// a plot box equal to the pane — the scene transform is the fit's own.
bool itemsCarryFit(Host& h, bool identityLayout) {
  if (h.mb.drawItemIds().empty()) return false;
  for (dc::Id id : h.mb.drawItemIds()) {
    const dc::DrawItem* di = h.scene.getDrawItem(id);
    if (!di || di->transformId == 0) return false;
    const bool isFit = di->transformId == h.mb.fitTransformId("y") ||
                       di->transformId == h.mb.fitTransformId("yc");
    if (!isFit) return false;
    if (!identityLayout) continue;
    const dc::Transform* t = h.scene.getTransform(di->transformId);
    const dc::FitState* f = h.mb.manifest()->fit(
        di->transformId == h.mb.fitTransformId("y") ? "y" : "yc");
    if (!t || !f || t->params.sx != 1.0f || t->params.tx != 0.0f ||
        std::fabs(t->params.sy - f->transform.sy) > 1e-6f ||
        std::fabs(t->params.ty - f->transform.ty) > 1e-6f)
      return false;
  }
  return true;
}

struct Extent {
  double xMin{1e9}, xMax{-1e9}, yMin{1e9}, yMax{-1e9};
  void add(double x, double y) {
    xMin = std::min(xMin, x); xMax = std::max(xMax, x);
    yMin = std::min(yMin, y); yMax = std::max(yMax, y);
  }
};

// Every rendered position of every wired mark, through the scene (the bytes in
// the render store + the draw item's transform) — what the renderer sees. Points
// and line vertices are pos2 (8 B); a candle is candle6 (cx, open, high, low,
// close, halfWidth), whose body/wick span cx +- hw, low..high.
bool sceneExtent(Host& h, Extent& e, int* marksSeen) {
  *marksSeen = 0;
  for (dc::Id diId : h.mb.drawItemIds()) {
    const dc::DrawItem* di = h.scene.getDrawItem(diId);
    const dc::Geometry* g = di ? h.scene.getGeometry(di->geometryId) : nullptr;
    if (!g) return false;
    const auto* bytes = h.store.getCpuData(g->vertexBufferId);
    const auto size = h.store.getCpuDataSize(g->vertexBufferId);
    if (!bytes || g->vertexCount == 0) return false;
    const std::size_t stride = size / g->vertexCount;
    std::vector<float> f(size / 4);
    std::memcpy(f.data(), bytes, f.size() * 4);
    for (std::uint32_t i = 0; i < g->vertexCount; ++i) {
      const float* v = f.data() + i * (stride / 4);
      if (di->pipeline == "instancedCandle@1") {
        if (stride != 24) return false;
        for (double cx : {v[0] - v[5], v[0] + v[5]})
          for (double cy : {double(v[2]), double(v[3])}) {
            double x = cx, y = cy;
            xform(h.scene, *di, x, y);
            e.add(x, y);
          }
      } else {
        if (stride != 8) return false;
        double x = v[0], y = v[1];
        xform(h.scene, *di, x, y);
        e.add(x, y);
      }
    }
    ++*marksSeen;
  }
  return true;
}

bool insideRect(const Extent& e, const dc::ClipRect& r, double eps = 1e-5) {
  return e.xMin >= r.xMin - eps && e.xMax <= r.xMax + eps && e.yMin >= r.yMin - eps &&
         e.yMax <= r.yMax + eps;
}

bool paneRegionIs(const Host& h, const dc::ClipRect& r, double eps = 1e-6) {
  const dc::Pane* p = h.scene.getPane(h.mb.paneId());
  return p && near(p->region.clipXMin, r.xMin, eps) && near(p->region.clipXMax, r.xMax, eps) &&
         near(p->region.clipYMin, r.yMin, eps) && near(p->region.clipYMax, r.yMax, eps);
}

// Snapshot of every compiled mark's bytes (to prove layout never touches them).
std::vector<std::vector<std::uint8_t>> compiledBytes(const dc::Manifest& m) {
  std::vector<std::vector<std::uint8_t>> out;
  for (const auto& cm : m.compiledMarks()) out.push_back(cm.result.bytes);
  return out;
}

std::string leftGuide(double px) {
  return R"([{"id":"g","type":"testGutter","side":"left","px":)" + std::to_string(px) + "}]";
}

}  // namespace

int main() {
  std::printf("=== ENC-1711 layout.pane@1 ===\n");

  // The test-only guides section (no built-in guide section exists yet). Applied
  // after scales/marks, like an axis that names a scale.
  {
    dc::SectionDef g;
    g.key = "testGuides";
    g.shape = dc::SectionShape::List;
    g.category = dc::InstructionCategory::Guide;
    g.prefix = "guide";
    g.order = 50;
    std::string err;
    check(dc::InstructionRegistry::global().addSection(std::move(g), &err),
          "setup: test guides section registered " + err);
  }

  // ---- 1) the unit is registered, documented, and its example loads ----------
  {
    const auto& reg = dc::InstructionRegistry::global();
    const dc::InstructionDef* d = reg.find("layout.pane", 1);
    check(d && d->category == dc::InstructionCategory::Layout,
          "registry: layout.pane@1 is a layout instruction");
    const dc::SectionDef* s = reg.section("layout");
    const dc::SectionDef* coords = reg.section("coords");
    const dc::SectionDef* scales = reg.section("scales");
    check(s && s->shape == dc::SectionShape::Single && !s->required && coords && scales &&
              s->order > coords->order && s->order < scales->order,
          "registry: optional single `layout` section, applied before scales/guides");
    check(d && !d->doc.empty() && dc::Manifest().load(d->example).ok(),
          "registry: layout.pane@1 has a doc and its example loads");
    // A pass of this file's other checks is explained only by the registered
    // unit: the built-in registry (no test units) loads the example too.
    dc::Manifest m;
    check(d && m.load(d->example, dc::InstructionRegistry::withBuiltins()).ok() &&
              m.model().layout.declared && m.model().layout.instruction == "layout.pane@1",
          "registry: built-ins alone load it and record the layout");
  }

  // ---- 2) computePlotBox: no reservation => plot box == pane ------------------
  {
    dc::LayoutPane full;
    full.declared = true;
    for (auto [w, hgt] : {std::pair{0, 0}, std::pair{800, 600}, std::pair{1, 1}}) {
      const dc::PlotBox b = dc::computePlotBox(full, w, hgt);
      check(b.fits && near(b.plot.xMin, -1) && near(b.plot.xMax, 1) && near(b.plot.yMin, -1) &&
                near(b.plot.yMax, 1),
            "no reservation: plot box == full pane at " + std::to_string(w) + "x" +
                std::to_string(hgt));
    }
    dc::LayoutPane sub = full;
    sub.region = {-0.5, 0.75, -0.25, 1.0};
    const dc::PlotBox b = dc::computePlotBox(sub, 800, 600);
    check(b.fits && near(b.plot.xMin, -0.5) && near(b.plot.xMax, 0.75) &&
              near(b.plot.yMin, -0.25) && near(b.plot.yMax, 1.0),
          "no reservation: plot box == a sub-canvas pane rect");
    const dc::TransformParams t = dc::plotBoxTransform(dc::computePlotBox(full, 800, 600));
    check(t.sx == 1.0f && t.sy == 1.0f && t.tx == 0.0f && t.ty == 0.0f,
          "no reservation, full pane: the plot-box transform is the identity");
    for (int i = 0; i < 4; ++i) {
      const dc::ClipRect g = b.gutter(static_cast<dc::GutterSide>(i));
      const bool zero = (i < 2) ? near(g.xMin, g.xMax) : near(g.yMin, g.yMax);
      check(zero, std::string("no reservation: the ") +
                      dc::toString(static_cast<dc::GutterSide>(i)) + " gutter is zero");
    }
  }

  // ---- 3) computePlotBox: a 40px left reservation insets by exactly 40px ------
  {
    dc::LayoutPane p;
    p.declared = true;
    p.reservations.push_back({dc::GutterSide::Left, 40.0, "test"});
    const dc::PlotBox b = dc::computePlotBox(p, 800, 600);
    const double insetPx = (b.plot.xMin - b.pane.xMin) * 800 / 2.0;
    check(b.fits && near(insetPx, 40.0) && near(b.plot.xMin, -0.9) && near(b.plot.xMax, 1) &&
              near(b.plot.yMin, -1) && near(b.plot.yMax, 1),
          "40px left: plot box inset by exactly 40px on the left only (xMin -0.9)");
    const dc::ClipRect g = b.gutter(dc::GutterSide::Left);
    check(near(g.xMin, -1) && near(g.xMax, -0.9) && near(g.yMin, -1) && near(g.yMax, 1),
          "40px left: the left gutter rect is the 40px band beside the plot box");
    // Stacking and the other sides.
    p.reservations.push_back({dc::GutterSide::Left, 20.0, "test2"});
    p.reservations.push_back({dc::GutterSide::Top, 30.0, "t"});
    p.reservations.push_back({dc::GutterSide::Bottom, 60.0, "b"});
    p.reservations.push_back({dc::GutterSide::Right, 8.0, "r"});
    const dc::PlotBox s = dc::computePlotBox(p, 800, 600);
    check(s.fits && near((s.plot.xMin + 1) * 400, 60) && near((1 - s.plot.xMax) * 400, 8) &&
              near((1 - s.plot.yMax) * 300, 30) && near((s.plot.yMin + 1) * 300, 60),
          "reservations stack (40+20 left) and each side insets its own edge (top lowers yMax)");
    // A sub-pane: the inset is measured from the pane's own edge.
    dc::LayoutPane q;
    q.declared = true;
    q.region = {0.0, 1.0, -1.0, 1.0};
    q.reservations.push_back({dc::GutterSide::Left, 40.0, "test"});
    const dc::PlotBox qb = dc::computePlotBox(q, 800, 600);
    check(qb.fits && near(qb.plot.xMin, 0.1) && near(qb.plot.xMax, 1.0),
          "40px left in a right-half pane: inset from the pane's left edge (0 -> 0.1)");
    // Unknown size / too narrow.
    const dc::PlotBox unk = dc::computePlotBox(q, 0, 0);
    check(!unk.fits && unk.reason.find("not known") != std::string::npos,
          "a reservation with an unknown surface size does not fit, and says why");
    const dc::PlotBox narrow = dc::computePlotBox(q, 70, 600);  // pane is 35px wide
    check(!narrow.fits && narrow.reason.find("left 40") != std::string::npos,
          "gutters wider than the pane do not fit, naming them [" + narrow.reason + "]");
  }

  // ---- 4) the binding: no reservation => plot box == pane, bytes == v0 --------
  {
    Host v0, lay;
    v0.mb.setSurfaceSize(800, 600);
    lay.mb.setSurfaceSize(800, 600);
    check(v0.mb.load(manifestWith("", "")).ok(), "binding: v0 manifest (no layout) loads");
    check(lay.mb.load(manifestWith(R"({"type":"pane"})", "")).ok(),
          "binding: the same manifest + layout.pane@1 loads");
    check(v0.mb.ingestColumns("s", rows(12)).ok() && lay.mb.ingestColumns("s", rows(12)).ok(),
          "binding: 12 rows ingested into both");
    check(compiledBytes(*v0.mb.manifest()) == compiledBytes(*lay.mb.manifest()),
          "no reservation: every encoded byte equals the no-layout manifest's");
    check(lay.mb.hasLayout() && lay.mb.plotBox().fits &&
              paneRegionIs(lay, {-1, 1, -1, 1}),
          "no reservation: plot box == pane, and the pane region is the full canvas");
    const dc::Transform* t = lay.scene.getTransform(lay.mb.transformId());
    check(itemsCarryFit(lay, true) && t && t->params.sx == 1.0f && t->params.sy == 1.0f &&
              t->params.tx == 0.0f && t->params.ty == 0.0f,
          "no reservation: the plot-box transform is the identity, so every mark's "
          "(fit-composed, ENC-1697) transform is its fit's own");
    check(itemsCarryFit(v0, true) && !v0.scene.getTransform(v0.mb.transformId()) &&
              v0.scene.transformIds().size() == 2 && paneRegionIs(v0, {-1, 1, -1, 1}) &&
              !v0.mb.hasLayout(),
          "no layout section: no plot-box transform, full pane region; the only "
          "transforms are the two fits' (ENC-1697)");
    Extent e;
    int n = 0;
    check(sceneExtent(lay, e, &n) && n == 3 && insideRect(e, {-1, 1, -1, 1}) &&
              near(e.xMin, -1, 1e-5) && near(e.xMax, 1, 1e-5),
          "no reservation: the marks span the whole pane");
  }

  // ---- 5) the binding: a 40px left reservation -------------------------------
  {
    Host h;
    h.mb.setSurfaceSize(800, 600);
    auto r = h.mb.load(manifestWith(R"({"type":"pane"})", leftGuide(40)));
    if (!r.ok()) std::printf("    load: %s\n", r.message.c_str());
    check(r.ok(), "binding: layout + a 40px left reservation (guide.testGutter@1) loads");
    check(h.mb.ingestColumns("s", rows(12)).ok(), "binding: 12 rows ingested");
    const dc::PlotBox& b = h.mb.plotBox();
    check(b.fits && near((b.plot.xMin - b.pane.xMin) * 400, 40) && near(b.plot.xMax, 1) &&
              near(b.plot.yMin, -1) && near(b.plot.yMax, 1),
          "binding: plot box inset by exactly 40px on the left");
    check(paneRegionIs(h, b.plot),
          "binding: the pane's scissor region IS the plot box (nothing draws in the gutter)");
    Extent e;
    int n = 0;
    const bool got = sceneExtent(h, e, &n);
    check(got && n == 3 && insideRect(e, b.plot),
          "binding: every mark's rendered output lies inside the plot box");
    check(got && near(e.xMin, -0.9, 1e-5) && near(e.xMax, 1.0, 1e-5),
          "binding: the leftmost datum lands exactly on the plot box's left edge (40px in)");
    check(got && e.xMin > b.gutter(dc::GutterSide::Left).xMax - 1e-5,
          "binding: no mark output enters the left gutter");

    // The same manifest with no layout reaches -1: the inset is the layout's doing.
    Host v0;
    v0.mb.setSurfaceSize(800, 600);
    v0.mb.load(manifestWith("", ""));
    v0.mb.ingestColumns("s", rows(12));
    Extent e0;
    check(sceneExtent(v0, e0, &n) && near(e0.xMin, -1.0, 1e-5),
          "control: without layout the leftmost datum is at the canvas edge (-1)");
    check(compiledBytes(*v0.mb.manifest()) == compiledBytes(*h.mb.manifest()),
          "binding: the reservation changed no encoded byte (one transform + one region)");

    // ---- 6) resize: O(1), the inset stays 40px --------------------------------
    const std::vector<dc::Id> before = h.mb.drawItemIds();
    check(h.mb.setSurfaceSize(400, 300).ok(), "resize: 800x600 -> 400x300 accepted");
    const dc::PlotBox& b2 = h.mb.plotBox();
    Extent e2;
    check(b2.fits && near(b2.plot.xMin, -0.8) && near((b2.plot.xMin + 1) * 200, 40) &&
              paneRegionIs(h, b2.plot) && sceneExtent(h, e2, &n) && near(e2.xMin, -0.8, 1e-5) &&
              insideRect(e2, b2.plot),
          "resize: still exactly 40px (now -0.8 in clip), marks follow, region follows");
    check(h.mb.drawItemIds() == before,
          "resize: the same draw items (the transform moved, nothing was re-wired)");

    // ---- 7) too narrow: refuse visibly, then recover ---------------------------
    check(h.mb.setSurfaceSize(30, 300).ok(), "narrow: 30px wide surface accepted");
    check(!h.mb.plotBox().fits && h.mb.drawItemIds().empty() &&
              h.mb.layoutRefusal().find("left 40") != std::string::npos,
          "narrow: 40px gutter in a 30px pane draws no marks and names the gutter [" +
              h.mb.layoutRefusal() + "]");
    check(h.mb.setSurfaceSize(800, 600).ok() && h.mb.plotBox().fits &&
              h.mb.drawItemIds().size() == 3 && h.mb.layoutRefusal().empty(),
          "narrow: back to 800px, the 3 marks are wired again");

    // ---- 8) a frame transaction is not joined ---------------------------------
    check(h.cp.applyJsonText(R"({"cmd":"beginFrame"})").ok, "frame: beginFrame");
    auto fr = h.mb.setSurfaceSize(400, 300);
    check(!fr.ok() && fr.message.find("beginFrame") != std::string::npos &&
              near(h.mb.plotBox().plot.xMin, -0.9),
          "frame: a resize inside an open frame is refused, the box unchanged");
    check(h.cp.applyJsonText(R"({"cmd":"commitFrame"})").ok &&
              h.mb.setSurfaceSize(400, 300).ok() && near(h.mb.plotBox().plot.xMin, -0.8),
          "frame: after commitFrame the same resize goes through");

    // ---- 9) replaced by a v0 manifest: the layout is undone -------------------
    check(h.mb.load(manifestWith("", "")).ok() && h.mb.ingestColumns("s", rows(4)).ok(),
          "replace: a no-layout manifest loads over the layout one");
    check(itemsCarryFit(h, true) && !h.scene.getTransform(h.mb.transformId()) &&
              paneRegionIs(h, {-1, 1, -1, 1}) && h.mb.layoutRefusal().empty(),
          "replace: plot-box transform deleted, pane region back to the full canvas, "
          "items carry only their fit transforms");

    // ---- 10) clear(): no layout object survives --------------------------------
    h.mb.load(manifestWith(R"({"type":"pane"})", leftGuide(40)));
    h.mb.clear();
    check(h.scene.transformIds().empty() && h.scene.paneIds().empty(),
          "clear: the plot-box transform and the pane are gone");
  }

  // ---- 5b) vertical gutters + a sub-pane: the y half of the map (review) ------
  {
    Host h;
    h.mb.setSurfaceSize(800, 600);
    const std::string guides =
        R"([{"id":"t","type":"testGutter","side":"top","px":30},)"
        R"({"id":"b","type":"testGutter","side":"bottom","px":60}])";
    // A pane in the upper-right quarter-ish: x [0, 1], y [-0.5, 1].
    auto r = h.mb.load(manifestWith(
        R"({"type":"pane","region":{"clipXMin":0,"clipXMax":1,"clipYMin":-0.5,"clipYMax":1}})",
        guides));
    if (!r.ok()) std::printf("    load: %s\n", r.message.c_str());
    check(r.ok() && h.mb.ingestColumns("s", rows(12)).ok(),
          "vertical: sub-pane + 30px top + 60px bottom loads and ingests");
    const dc::PlotBox& b = h.mb.plotBox();
    // 1px = 2/600 clip units vertically: top 30px -> 0.1, bottom 60px -> 0.2.
    check(b.fits && near(b.plot.yMax, 0.9) && near(b.plot.yMin, -0.3) &&
              near(b.plot.xMin, 0.0) && near(b.plot.xMax, 1.0) && paneRegionIs(h, b.plot),
          "vertical: plot box y [-0.3, 0.9] (top lowers yMax by 30px, bottom raises yMin "
          "by 60px), x == the pane, region == plot box");
    const dc::Transform* t = h.scene.getTransform(h.mb.transformId());
    check(t && near(t->params.sy, 0.6) && near(t->params.ty, 0.3) && near(t->params.sx, 0.5) &&
              near(t->params.tx, 0.5),
          "vertical: transform sy 0.6 / ty 0.3 / sx 0.5 / tx 0.5");
    Extent e;
    int n = 0;
    check(sceneExtent(h, e, &n) && n == 3 && insideRect(e, b.plot) &&
              near(e.yMax, 0.9, 1e-5) && near(e.yMin, -0.3, 1e-5) && near(e.xMin, 0.0, 1e-5),
          "vertical: the data's y extremes land exactly on the plot box's top and bottom");
  }

  // ---- 5c) the control path deletes the transform / the pane (review) --------
  {
    Host h;
    h.mb.setSurfaceSize(800, 600);
    check(h.mb.load(manifestWith(R"({"type":"pane"})", leftGuide(40))).ok() &&
              h.mb.ingestColumns("s", rows(12)).ok(),
          "repair: layout manifest loaded with rows");
    const std::string delT =
        R"({"cmd":"delete","id":)" + std::to_string(h.mb.transformId()) + "}";
    check(h.cp.applyJsonText(delT).ok && !h.scene.getTransform(h.mb.transformId()),
          "repair: control path deleted the plot-box transform");
    Extent e;
    int n = 0;
    check(h.mb.setSurfaceSize(800, 600).ok() && h.scene.getTransform(h.mb.transformId()) &&
              sceneExtent(h, e, &n) && n == 3 && near(e.xMin, -0.9, 1e-5),
          "repair: the next same-size setSurfaceSize restores it; marks mapped again");
    const std::string delP = R"({"cmd":"delete","id":)" + std::to_string(h.mb.paneId()) + "}";
    check(h.cp.applyJsonText(delP).ok && !h.scene.getPane(h.mb.paneId()),
          "repair: control path deleted the manifest pane (and its draw items)");
    Extent e2;
    check(h.mb.setSurfaceSize(800, 600).ok() && h.scene.getPane(h.mb.paneId()) &&
              h.mb.drawItemIds().size() == 3 && sceneExtent(h, e2, &n) && n == 3 &&
              paneRegionIs(h, h.mb.plotBox().plot),
          "repair: the next setSurfaceSize recreates the pane and re-wires the 3 marks");
  }

  // ---- 5d) a sub-pixel plot box is refused, not drawn as an empty scissor -----
  {
    dc::LayoutPane p;
    p.declared = true;
    p.reservations.push_back({dc::GutterSide::Left, 799.6, "test"});
    const dc::PlotBox b = dc::computePlotBox(p, 800, 600);
    check(!b.fits && b.reason.find("left 799.6px") != std::string::npos,
          "sub-pixel: 0.4px of plot width does not fit, named [" + b.reason + "]");
    p.reservations[0].px = 799.0;
    check(dc::computePlotBox(p, 800, 600).fits, "sub-pixel: exactly 1px of plot width fits");
  }

  // ---- 11) a reservation before the size is known waits -----------------------
  {
    Host h;
    check(h.mb.load(manifestWith(R"({"type":"pane"})", leftGuide(40))).ok() &&
              h.mb.ingestColumns("s", rows(6)).ok(),
          "unknown size: loads and ingests");
    check(h.mb.drawItemIds().empty() &&
              h.mb.layoutRefusal().find("not known") != std::string::npos,
          "unknown size: no marks drawn yet, and the refusal says the size is unknown");
    Extent e;
    int n = 0;
    check(h.mb.setSurfaceSize(800, 600).ok() && h.mb.drawItemIds().size() == 3 &&
              sceneExtent(h, e, &n) && insideRect(e, h.mb.plotBox().plot),
          "unknown size: the first size wires the marks inside the plot box");
  }

  // ---- 12) refusals, by name, in both front-ends -------------------------------
  {
    struct Case {
      const char* what;
      std::string json;
      dc::ManifestStatus status;
      const char* needle;
    };
    const std::vector<Case> cases = {
        {"reservation without layout.pane@1", manifestWith("", leftGuide(40)),
         dc::ManifestStatus::MissingSection, "layout.pane@1"},
        {"region edge outside [-1, 1]",
         manifestWith(R"({"type":"pane","region":{"clipXMin":-2,"clipXMax":1,"clipYMin":-1,"clipYMax":1}})", ""),
         dc::ManifestStatus::BadParam, "[-1, 1]"},
        {"region with xMax <= xMin",
         manifestWith(R"({"type":"pane","region":{"clipXMin":0.5,"clipXMax":0.5,"clipYMin":-1,"clipYMax":1}})", ""),
         dc::ManifestStatus::BadParam, "clipXMax > clipXMin"},
        {"region missing an edge",
         manifestWith(R"({"type":"pane","region":{"clipXMin":-1,"clipXMax":1,"clipYMin":-1}})", ""),
         dc::ManifestStatus::MissingSection, "clipYMax"},
        {"unknown layout param", manifestWith(R"({"type":"pane","padding":4})", ""),
         dc::ManifestStatus::UnknownParam, "padding"},
        {"unknown layout instruction", manifestWith(R"({"type":"grid"})", ""),
         dc::ManifestStatus::UnknownInstruction, "layout.grid@1"},
        {"unknown layout major", manifestWith(R"({"type":"pane@2"})", ""),
         dc::ManifestStatus::UnknownMajor, "layout.pane@2"},
        {"layout without a type", manifestWith(R"({})", ""),
         dc::ManifestStatus::UnknownInstruction, "missing 'type'"},
        {"layout as an array", manifestWith(R"([{"type":"pane"}])", ""),
         dc::ManifestStatus::MissingSection, "must be an object"},
        {"zero-pixel reservation", manifestWith(R"({"type":"pane"})", leftGuide(0)),
         dc::ManifestStatus::BadParam, "> 0"},
    };
    dc::ManifestValidator validator;
    for (const auto& c : cases) {
      dc::Manifest m;
      const dc::ManifestResult r = m.load(c.json);
      const bool ok = !r.ok() && r.status == c.status &&
                      r.message.find(c.needle) != std::string::npos;
      if (!ok)
        std::printf("    %s -> %s: %s\n", c.what, dc::toString(r.status), r.message.c_str());
      check(ok, std::string("refused: ") + c.what);
      check(!validator.validate(c.json).valid(),
            std::string("validator agrees: ") + c.what);
    }
    check(validator.validate(manifestWith(R"({"type":"pane"})", leftGuide(40))).valid(),
          "validator: layout + a reservation is valid");
  }

  if (g_fail) {
    std::printf("ENC-1711 FAILED (%d)\n", g_fail);
    return 1;
  }
  std::printf("ENC-1711 PASS\n");
  return 0;
}
