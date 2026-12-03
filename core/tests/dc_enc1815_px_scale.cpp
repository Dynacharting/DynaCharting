// ENC-1815 — the candle wick and a per-row point size follow the device pixel
// ratio, drawn and picked.
//
// ENC-1813 made ManifestSceneBinding::setPixelRatio scale every pixel-sized
// draw-item FIELD. Two pixel widths are not fields and were left at device px,
// so at ratio 2 they drew at half their physical size (LIMITATIONS.md
// DC-L-1696, the ENC-1813 amendment): instancedCandle@1's wick, a constant 2 px
// inside the backend, and instancedPointColor@1's per-row size, pixels packed
// into the vertex bytes. Both now multiply by DrawItem::pxScale, which the
// manifest binding sets to its ratio.
//
// What it proves, measured on the rendered frame (every lit pixel), not on a
// field:
//   A. A manifest candle (no layout): the wick is W1 px wide at ratio 1 and
//      2 x W1 at ratio 2; the body does not move; the frame is identical after
//      returning to ratio 1. The pick footprint equals the drawn footprint at
//      ratio 2 (every pixel of the frame picked).
//   B. A raw instancedPointColor@1 dot, size 6 px in its vertex bytes: its lit
//      span is S1 at pxScale 1 and 2 x S1 at pxScale 2; same footprint check.
//      (No manifest mark compiles to instancedPointColor@1 — DC-L-1696 — so the
//      scale is set on the draw item directly, exactly as the binding sets it.)
//
// Without the fix A and B's ratio-2 widths equal the ratio-1 widths and fail.
// No adapter, or Dawn's Null backend (ENC-1432), is exit 3, never a pass.
//
// Headless: force lavapipe if no HW adapter:
//   VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.x86_64.json
#include "dc/commands/CommandProcessor.hpp"
#include "dc/gpu/DawnSceneRenderer.hpp"
#include "dc/manifest/ManifestSceneBinding.hpp"
#include "dc/render/CpuBufferStore.hpp"
#include "dc/scene/ResourceRegistry.hpp"
#include "dc/scene/Scene.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {

int g_fail = 0;
void check(bool cond, const std::string& msg) {
  std::printf("  %s: %s\n", cond ? "PASS" : "FAIL", msg.c_str());
  if (!cond) ++g_fail;
}

constexpr int W = 64;
constexpr int H = 64;

// Clip y -> readback row (DC-L05: row = (1 + clipY)/2 * H).
int row(float cy) { return static_cast<int>((1.0f + cy) * 0.5f * H); }

using Frame = std::vector<std::uint8_t>;  // W*H RGBA, top-down readback

Frame grab(dc::DawnSceneRenderer& r, const dc::Scene& s, dc::CpuBufferStore& st) {
  r.render(s, st, W, H);
  Frame f(static_cast<std::size_t>(W) * H * 4);
  std::uint32_t w = 0, hh = 0;
  if (!r.device().readFramebufferRGBA(f.data(), f.size(), &w, &hh) ||
      w != static_cast<std::uint32_t>(W) || hh != static_cast<std::uint32_t>(H))
    f.clear();
  return f;
}

bool litAt(const Frame& f, int x, int y) {
  if (f.empty() || x < 0 || y < 0 || x >= W || y >= H) return false;
  const std::uint8_t* p = &f[(static_cast<std::size_t>(y) * W + x) * 4];
  return p[0] > 80 || p[1] > 80 || p[2] > 80;
}

// Lit pixels on readback row y.
int litInRow(const Frame& f, int y) {
  int n = 0;
  for (int x = 0; x < W; ++x) n += litAt(f, x, y) ? 1 : 0;
  return n;
}

// Lit pixels in column x.
int litInCol(const Frame& f, int x) {
  int n = 0;
  for (int y = 0; y < H; ++y) n += litAt(f, x, y) ? 1 : 0;
  return n;
}

// Every pixel picked: the mark is hit exactly where the frame is lit.
void footprint(dc::DawnSceneRenderer& r, const dc::Scene& s, dc::CpuBufferStore& st,
               const Frame& f, dc::Id mark, const std::string& what) {
  int lit = 0, hitOn = 0, hitOff = 0;
  for (int y = 0; y < H; ++y)
    for (int x = 0; x < W; ++x) {
      const bool l = litAt(f, x, y);
      const bool hit = r.renderPick(s, st, W, H, x, y).drawItemId == mark;
      if (l) {
        ++lit;
        if (hit) ++hitOn;
      } else if (hit) {
        ++hitOff;
      }
    }
  std::printf("  %s footprint: drawn=%d picked-on-drawn=%d picked-off-drawn=%d\n", what.c_str(),
              lit, hitOn, hitOff);
  check(lit > 0 && hitOn == lit && hitOff == 0,
        "ACCEPTANCE: " + what + ": the pick footprint is the drawn footprint");
}

std::unique_ptr<dc::DawnSceneRenderer> makeRenderer(int& rc) {
  auto r = std::make_unique<dc::DawnSceneRenderer>();
  if (!r->init()) {
    std::fprintf(stderr, "CANNOT RUN: no Dawn adapter: %s\n", r->errorMessage().c_str());
    rc = 3;
    return nullptr;
  }
  const std::string backend = r->device().backendName();
  std::printf("Dawn backend=%s adapter=\"%s\"\n", backend.c_str(),
              r->device().adapterName().c_str());
  if (backend.empty() || backend == "Null" || backend == "null") {
    std::fprintf(stderr, "CANNOT RUN: Dawn fell back to its Null backend (draws nothing)\n");
    rc = 3;
    return nullptr;
  }
  return r;
}

// One candle at x = 2 (clip 0): open 8, close 12, high 18, low 2 over a fixed
// 0..20 y fit onto clip [-1, 1] — body clip y -0.2..0.2, wick -0.8..0.8.
const char* kCandle = R"JSON({"version":"dc-manifest/1","id":"wick",
"data":{"sources":[{"id":"o","columns":{"x":{"dtype":"f32"},"open":{"dtype":"f32"},
  "high":{"dtype":"f32"},"low":{"dtype":"f32"},"close":{"dtype":"f32"}}}]},
"scales":[{"id":"sx","type":"linear","domain":[0,4],"range":[-1,1]},
  {"id":"sy","type":"linear","range":[-1,1]}],
"marks":[{"id":"c","type":"candle","from":"o","pipeline":"instancedCandle@1",
  "encoding":{"x":{"scale":"sx","field":"x"},
    "yOpen":{"scale":"sy","field":"open"},"yClose":{"scale":"sy","field":"close"},
    "yHigh":{"scale":"sy","field":"high"},"yLow":{"scale":"sy","field":"low"},
    "width":{"value":0.4},"color":{"value":"#26a69a"}}}],
"fit":[{"type":"fit.fixed@1","scale":"sy","min":0,"max":20}]})JSON";

struct Host {
  dc::Scene scene;
  dc::ResourceRegistry reg;
  dc::CommandProcessor cp{scene, reg};
  dc::CpuBufferStore store;
  dc::ManifestSceneBinding mb{cp, scene, store};
};

void partA() {
  std::printf("-- A: manifest candle wick at ratio 1 and 2 --\n");
  int rc = 0;
  auto r = makeRenderer(rc);
  if (!r) std::exit(rc);
  Host h;
  const auto lr = h.mb.load(kCandle);
  check(lr.ok(), "candle manifest loads [" + lr.message + "]");
  using CV = dc::ManifestSceneBinding::ColumnValues;
  const auto ir = h.mb.ingestColumns(
      "o", {CV{"x", {2}}, CV{"open", {8}}, CV{"high", {18}}, CV{"low", {2}}, CV{"close", {12}}});
  check(ir.ok(), "one candle ingests [" + ir.message + "]");
  dc::Id mark = 0;
  for (dc::Id id : h.scene.drawItemIds()) {
    const dc::DrawItem* di = h.scene.getDrawItem(id);
    if (di && di->pipeline == "instancedCandle@1") mark = id;
  }
  check(mark != 0, "the candle draw item exists");

  const int wickRow = row(0.6f);   // value 16: wick only
  const int bodyRow = row(0.0f);   // value 10: body
  const Frame f1 = grab(*r, h.scene, h.store);
  const int wick1 = litInRow(f1, wickRow), body1 = litInRow(f1, bodyRow);
  check(h.mb.setPixelRatio(2.0).ok(), "setPixelRatio(2)");
  const Frame f2 = grab(*r, h.scene, h.store);
  const int wick2 = litInRow(f2, wickRow), body2 = litInRow(f2, bodyRow);
  std::printf("  wick row %d: %d px at ratio 1, %d px at ratio 2; body row %d: %d -> %d px\n",
              wickRow, wick1, wick2, bodyRow, body1, body2);
  check(wick1 == 2, "ratio 1: the wick is the pre-ENC-1815 2 px");
  check(wick2 == 2 * wick1, "ACCEPTANCE: ratio 2: the wick is twice its ratio-1 width");
  check(body1 > wick2 && body2 == body1, "the body (data units) does not move with the ratio");
  footprint(*r, h.scene, h.store, f2, mark, "ratio-2 candle");

  check(h.mb.setPixelRatio(1.0).ok(), "setPixelRatio(1)");
  const Frame f3 = grab(*r, h.scene, h.store);
  check(!f1.empty() && f3 == f1, "back to ratio 1 is the ratio-1 frame, byte for byte");
}

// Point4Color record: pos2 f32 + RGBA8 + size f32 (px).
void pushPoint(std::vector<std::uint8_t>& out, float x, float y, std::uint32_t rgba,
               float size) {
  auto put = [&](const void* p) {
    const auto* b = static_cast<const std::uint8_t*>(p);
    out.insert(out.end(), b, b + 4);
  };
  put(&x);
  put(&y);
  put(&rgba);
  put(&size);
}

void partB() {
  std::printf("-- B: instancedPointColor@1 per-row size at pxScale 1 and 2 --\n");
  int rc = 0;
  auto r = makeRenderer(rc);
  if (!r) std::exit(rc);
  dc::Scene scene;
  dc::ResourceRegistry reg;
  dc::CommandProcessor cp{scene, reg};
  dc::CpuBufferStore store;
  std::vector<std::uint8_t> v;
  pushPoint(v, 0.0f, 0.0f, 0xFF00FFFFu, 6.0f);  // yellow, 6 px, at the centre
  bool ok = cp.applyJsonText(R"({"cmd":"createPane","id":1,"name":"P"})").ok &&
            cp.applyJsonText(R"({"cmd":"createLayer","id":2,"paneId":1})").ok &&
            cp.applyJsonText(R"({"cmd":"createDrawItem","id":3,"layerId":2})").ok &&
            cp.applyJsonText(R"({"cmd":"createBuffer","id":10,"byteLength":16})").ok;
  store.setCpuData(10, v.data(), static_cast<std::uint32_t>(v.size()));
  ok = ok &&
       cp.applyJsonText(
             R"({"cmd":"createGeometry","id":100,"vertexBufferId":10,"vertexCount":1,"format":"point4_color"})")
           .ok &&
       cp.applyJsonText(
             R"({"cmd":"bindDrawItem","drawItemId":3,"pipeline":"instancedPointColor@1","geometryId":100})")
           .ok;
  check(ok, "point scene builds");
  dc::DrawItem* di = scene.getDrawItemMutable(3);
  check(di && di->pxScale == 1.0f, "a control-path draw item defaults to pxScale 1");
  if (!di) return;

  const Frame f1 = grab(*r, scene, store);
  const int w1 = litInRow(f1, H / 2), h1 = litInCol(f1, W / 2);
  di->pxScale = 2.0f;
  const Frame f2 = grab(*r, scene, store);
  const int w2 = litInRow(f2, H / 2), h2 = litInCol(f2, W / 2);
  std::printf("  dot: %dx%d px at pxScale 1, %dx%d px at pxScale 2\n", w1, h1, w2, h2);
  check(w1 == 6 && h1 == 6, "pxScale 1: the dot is its 6 px row size");
  check(w2 == 2 * w1 && h2 == 2 * h1,
        "ACCEPTANCE: pxScale 2: the dot is twice its pxScale-1 size");
  footprint(*r, scene, store, f2, 3, "pxScale-2 dot");
}

}  // namespace

int main() {
  std::printf("=== ENC-1815: wick + per-row point size follow the pixel ratio ===\n");
  partA();
  partB();
  std::printf("%s (%d failure(s))\n", g_fail ? "FAILED" : "PASSED", g_fail);
  return g_fail ? 1 : 0;
}
