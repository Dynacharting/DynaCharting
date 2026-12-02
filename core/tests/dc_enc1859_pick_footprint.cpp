// ENC-1859 — a 1 px point or line is picked on the pixels it draws, and nowhere else.
//
// DawnPickBackend drew every flat pipeline (triSolid / triAA / triGradient AND
// line2d@1 / points@1) through ONE pick pipeline created with a TriangleList
// topology, while the visible backends draw line2d@1 as a LineList and points@1 as
// a PointList. So the pick pass filled every three vertices of a line or a dot
// chart as a triangle: a click in the empty space between three dots hit the mark
// (LIMITATIONS.md DC-L-1846 item 3). A polyline's LineList (p0 p1 p1 p2 p2 p3 ...)
// is the opposite case: every triple shares a vertex, so every triangle is
// degenerate and covers NO pixel — a manifest line2d@1 mark could not be picked
// even on its own drawn pixels.
//
// The footprint decided here is the drawn footprint, exactly (the ENC-1257 rule):
// the pick pass uses the visible backend's topology, so a 1 px dot or line (Dawn
// has no point size or line width, DC-L-1830 item 2) is hit on the pixels it
// lights. No tolerance is added: a wider hit area would be a different footprint.
//
// What it proves, for each scene, over EVERY pixel of the frame: the pick names
// the mark exactly where the visible frame is lit and nowhere else.
//   A. A manifest mark.point (points@1), three non-collinear keyed rows. The
//      dots' centroid — inside the triangle between them, off every drawn pixel —
//      must miss; each drawn dot must hit.
//   B. A manifest mark.line pinned to line2d@1, the same rows. The drawn polyline
//      must hit (it did not at all before); the vertices' centroid must miss.
//   C. A raw line2d@1 DrawItem whose six vertices are three disjoint segments, so
//      vertices 0..2 span a real triangle. A probe inside it must miss.
//      CONTROL: the same bytes bound to triSolid@1 HIT at that probe, so the probe
//      is inside the triangle a triangle-fill would have covered.
//
// No adapter, or Dawn's Null backend (it accepts every command and draws nothing
// — ENC-1432), is exit 3, never a pass.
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

constexpr int W = 48;
constexpr int H = 48;

// Clip -> readback pixel. Row = (1 + clipY)/2 * H (DC-L05).
int col(float cx) { return static_cast<int>((1.0f + cx) * 0.5f * W); }
int row(float cy) { return static_cast<int>((1.0f + cy) * 0.5f * H); }

struct Host {
  dc::Scene scene;
  dc::ResourceRegistry reg;
  dc::CommandProcessor cp{scene, reg};
  dc::CpuBufferStore store;
  dc::ManifestSceneBinding mb{cp, scene, store};
};

struct Bytes {
  std::vector<std::uint8_t> b;
  void u(std::uint64_t v, int n) {
    for (int i = 0; i < n; ++i) b.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
  }
  void i64(std::int64_t v) { u(static_cast<std::uint64_t>(v), 8); }
  void f32(float f) {
    std::uint32_t x;
    std::memcpy(&x, &f, 4);
    u(x, 4);
  }
};

// One KEYED stream: key t (int64, compact 1000 + 10n), field v (f32).
const char* kSchema = R"JSON({"name":"s1","fields":[{"name":"v","dtype":"STREAM_FIELD_DTYPE_FLOAT32"}],
 "live":false,"bufferId":7,"recordLayout":"STREAM_RECORD_LAYOUT_KEYED",
 "keys":[{"name":"t","dtype":"STREAM_KEY_DTYPE_INT64","kind":"STREAM_KEY_KIND_ORDERED",
   "encoding":{"compact":{"base":{"int64Value":"1000"},"step":{"int64Value":"10"},
     "countDtype":"STREAM_KEY_COUNT_DTYPE_INT32"}}}]})JSON";

// x by key step (steps 0,1,2 -> clip x -0.5, 0, +0.5), y by v under a fixed 0..20
// fit onto clip [-1, 1]. `mark` is a point, or a line pinned to line2d@1.
std::string manifest(const std::string& mark) {
  return R"({"version":"dc-manifest/1","id":"m",
"data":{"sources":[{"id":"d","type":"stream","stream":"s1","keys":["t"],"fields":["v"],
  "consume":"latestPerBucket","keyForm":{"t":"compact"}}]},
"scales":[{"id":"sx","type":"linear","domain":[-1,3],"range":[-1,1]},
  {"id":"sy","type":"linear","range":[-1,1]}],
"marks":[{"id":"k",)" +
         mark + R"(,"from":"d",
  "encoding":{"x":{"scale":"sx","field":"t"},"y":{"scale":"sy","field":"v"}}}],
"fit":[{"type":"fit.fixed@1","scale":"sy","min":0,"max":20}]})";
}

bool live(Host& h) {
  // v 4, 16, 4 -> clip y -0.6, +0.6, -0.6: three dots, a wide triangle between them.
  const float vs[3] = {4.f, 16.f, 4.f};
  Bytes p;
  for (int i = 0; i < 3; ++i) {
    p.i64(1000 + 10 * i);
    p.f32(vs[i]);
    p.i64(1);
  }
  Bytes f;
  f.u(1, 1);
  f.u(7, 4);
  f.u(0, 4);
  f.u(p.b.size(), 4);
  f.b.insert(f.b.end(), p.b.begin(), p.b.end());
  return h.mb.ingestFrame(f.b.data(), f.b.size()).result.ok();
}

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

// No lit pixel within `r` of (x, y): the probe is off every drawn pixel.
bool clearAround(const Frame& f, int x, int y, int r) {
  for (int dy = -r; dy <= r; ++dy)
    for (int dx = -r; dx <= r; ++dx)
      if (litAt(f, x + dx, y + dy)) return false;
  return true;
}

struct Footprint {
  int lit = 0;          // pixels the visible frame lights
  int hitOnLit = 0;     // ... that the pick names as the mark
  int hitOffLit = 0;    // pixels the pick names as the mark that are NOT drawn
  std::string firstOff, firstMissed;
};

// Pick every pixel of the frame and compare the hit set with the drawn set.
Footprint footprint(dc::DawnSceneRenderer& r, const dc::Scene& s, dc::CpuBufferStore& st,
                    const Frame& f, dc::Id mark) {
  Footprint fp;
  for (int y = 0; y < H; ++y)
    for (int x = 0; x < W; ++x) {
      const bool lit = litAt(f, x, y);
      const bool hit = r.renderPick(s, st, W, H, x, y).drawItemId == mark;
      const std::string at = "(" + std::to_string(x) + "," + std::to_string(y) + ")";
      if (lit) {
        ++fp.lit;
        if (hit) ++fp.hitOnLit;
        else if (fp.firstMissed.empty()) fp.firstMissed = at;
      } else if (hit) {
        ++fp.hitOffLit;
        if (fp.firstOff.empty()) fp.firstOff = at;
      }
    }
  return fp;
}

// ENC-1859 cells: a pointer names a CSS pixel, a d x d block of canvas pixels at
// device pixel ratio d. Tile the frame into aligned 2x2 cells (d = 2), pick each
// with its cell and the exact pixel at one corner, and require: the mark is hit
// iff the visible frame lights any pixel of that cell. So every drawn pixel is
// reachable from its cell, and a cell next to the mark (one CSS pixel beside a
// line, or between dots) misses.
struct CellPrint {
  int cells = 0, litCells = 0, hitLit = 0, hitUnlit = 0;
  std::string firstBad;
};
CellPrint cellFootprint(dc::DawnSceneRenderer& r, const dc::Scene& s, dc::CpuBufferStore& st,
                        const Frame& f, dc::Id mark) {
  CellPrint cp;
  for (int y = 0; y + 1 < H; y += 2)
    for (int x = 0; x + 1 < W; x += 2) {
      const bool lit = litAt(f, x, y) || litAt(f, x + 1, y) || litAt(f, x, y + 1) ||
                       litAt(f, x + 1, y + 1);
      // Exact pixel at the cell's top readback row (as EngineHost passes it).
      const bool hit =
          r.renderPick(s, st, W, H, x, y + 1, dc::DawnPickCell{x, y, x + 1, y + 1}).drawItemId ==
          mark;
      ++cp.cells;
      if (lit) {
        ++cp.litCells;
        if (hit) ++cp.hitLit;
      } else if (hit) {
        ++cp.hitUnlit;
      }
      if (hit != lit && cp.firstBad.empty())
        cp.firstBad = "(" + std::to_string(x) + "," + std::to_string(y) + ")";
    }
  return cp;
}

void reportCells(const char* what, const CellPrint& cp) {
  std::printf("  %s cells (2x2): %d cells, %d hold a drawn pixel, %d of those hit, %d empty "
              "cells hit%s%s\n",
              what, cp.cells, cp.litCells, cp.hitLit, cp.hitUnlit,
              cp.firstBad.empty() ? "" : " first-bad=", cp.firstBad.c_str());
  check(cp.litCells > 0 && cp.hitLit == cp.litCells,
        std::string("ACCEPTANCE: ") + what + ": every cell holding a drawn pixel picks the mark");
  check(cp.hitUnlit == 0,
        std::string("ACCEPTANCE: ") + what + ": no cell without a drawn pixel picks the mark");
}

void reportFootprint(const char* what, const Footprint& fp) {
  std::printf("  %s footprint: drawn=%d picked-on-drawn=%d picked-off-drawn=%d%s%s%s%s\n",
              what, fp.lit, fp.hitOnLit, fp.hitOffLit,
              fp.firstOff.empty() ? "" : " first-off=", fp.firstOff.c_str(),
              fp.firstMissed.empty() ? "" : " first-missed=", fp.firstMissed.c_str());
  check(fp.lit > 0, std::string(what) + ": the visible pass draws something");
  check(fp.hitOnLit == fp.lit,
        std::string("ACCEPTANCE: ") + what + ": every drawn pixel picks the mark");
  check(fp.hitOffLit == 0,
        std::string("ACCEPTANCE: ") + what + ": no undrawn pixel picks the mark");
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

// A / B: a manifest mark over the three keyed rows.
void manifestPart(dc::DawnSceneRenderer& r, const char* label, const std::string& mark,
                  const char* pipeline) {
  std::printf("-- %s --\n", label);
  Host h;
  check(h.mb.registerStreamSchema(kSchema).ok(), "keyed schema registers");
  const auto lr = h.mb.load(manifest(mark));
  check(lr.ok(), "manifest loads [" + lr.message + "]");
  check(h.mb.setSurfaceSize(W, H).ok(), "surface size set");
  check(live(h), "three rows land");
  const auto* m = h.mb.manifest() ? h.mb.manifest()->compiledMark("k") : nullptr;
  check(m && m->pipeline == pipeline, std::string("the mark draws on ") + pipeline);
  if (!m) return;
  const dc::Id id = m->result.drawItem.id;

  const Frame f = grab(r, h.scene, h.store);
  check(!f.empty(), "frame read back");

  // The three vertices' clip positions: (-0.5,-0.6), (0,+0.6), (+0.5,-0.6). Their
  // centroid (0, -0.2) is inside the triangle and off every drawn pixel (the
  // polyline passes it at |dx| = 1/6 clip, 4 px here).
  const int cx = col(0.0f), cy = row(-0.2f);
  check(clearAround(f, cx, cy, 2), "the probe is off every drawn pixel (none within 2 px)");
  const auto probe = r.renderPick(h.scene, h.store, W, H, cx, cy);
  std::printf("  probe (%d,%d) inside the triangle between the vertices -> id=%llu\n", cx, cy,
              static_cast<unsigned long long>(probe.drawItemId));
  check(probe.drawItemId == 0,
        "ACCEPTANCE: a pick inside the triangle between the vertices MISSES");

  reportFootprint(pipeline, footprint(r, h.scene, h.store, f, id));
  reportCells(pipeline, cellFootprint(r, h.scene, h.store, f, id));
}

// C: a raw line2d@1 whose vertices 0..2 span a real (non-degenerate) triangle.
void rawLine2d(dc::DawnSceneRenderer& r) {
  std::printf("-- C: raw line2d@1, three disjoint segments --\n");
  // Segment a-b along the bottom, c-d along the top right, e-f a stub on the left.
  // Triangle (a, b, c) holds the probe (0, -0.2), far from every segment.
  const float segs[] = {-0.8f, -0.6f, 0.8f, -0.6f,   // a b
                        0.0f,  0.8f,  0.8f, 0.8f,    // c d
                        -0.8f, 0.2f,  -0.6f, 0.2f};  // e f
  const int px = col(0.0f), py = row(-0.2f);

  // Both scenes hold the SAME bytes under the same ids, so the pick cache (keyed
  // by geometry id + version, see main) serving the second from the first is
  // harmless here: only the bound pipeline, hence the topology, differs.
  for (const char* pipe : {"triSolid@1", "line2d@1"}) {
    dc::Scene scene;
    dc::ResourceRegistry reg;
    dc::CommandProcessor cp{scene, reg};
    dc::CpuBufferStore store;
    bool ok = cp.applyJsonText(R"({"cmd":"createPane","id":1,"name":"P"})").ok &&
              cp.applyJsonText(R"({"cmd":"createLayer","id":2,"paneId":1})").ok &&
              cp.applyJsonText(R"({"cmd":"createDrawItem","id":5,"layerId":2})").ok &&
              cp.applyJsonText(R"({"cmd":"createBuffer","id":10,"byteLength":48})").ok;
    store.setCpuData(10, segs, sizeof(segs));
    ok = ok &&
         cp.applyJsonText(
               R"({"cmd":"createGeometry","id":100,"vertexBufferId":10,"vertexCount":6,"format":"pos2_clip"})")
             .ok &&
         cp.applyJsonText(std::string(R"({"cmd":"bindDrawItem","drawItemId":5,"pipeline":")") +
                          pipe + R"(","geometryId":100})")
             .ok;
    check(ok, std::string(pipe) + " scene builds");
    const auto hit = r.renderPick(scene, store, W, H, px, py);
    if (std::string(pipe) == "triSolid@1") {
      check(hit.drawItemId == 5,
            "CONTROL: the same bytes as triSolid@1 HIT at the probe, so it lies inside the "
            "triangle a triangle-fill covers (id=" + std::to_string(hit.drawItemId) + ")");
      continue;
    }
    const Frame f = grab(r, scene, store);
    check(!f.empty(), "frame read back");
    check(clearAround(f, px, py, 2), "the probe is off every drawn pixel (none within 2 px)");
    std::printf("  probe (%d,%d) -> id=%llu\n", px, py,
                static_cast<unsigned long long>(hit.drawItemId));
    check(hit.drawItemId == 0,
          "ACCEPTANCE: a pick inside the triangle between line2d vertices MISSES");
    reportFootprint("raw line2d@1", footprint(r, scene, store, f, 5));
    reportCells("raw line2d@1", cellFootprint(r, scene, store, f, 5));
  }
}

// D: the cell widens ONLY hairlines, and the topmost candidate wins.
//   D1. A triSolid@1 triangle: a cell whose exact pixel is off the triangle but
//       holds a covered pixel MISSES (a fill's footprint is its drawn extent).
//   D2. A dot drawn ABOVE a full-frame fill: a cell whose exact pixel is the
//       fill and that holds the dot picks the DOT.
//   D3. The same dot drawn BELOW the fill (hidden): that cell picks the FILL.
//   Scene order follows both insertion and id here (fill 5 / dot 6 / fill 7).

struct Raw {
  dc::Scene scene;
  dc::ResourceRegistry reg;
  dc::CommandProcessor cp{scene, reg};
  dc::CpuBufferStore store;
  bool ok = true;
  void cmd(const std::string& j) { ok = cp.applyJsonText(j).ok && ok; }
  // One flat DrawItem `di` on layer 2 over pos2 floats.
  void item(int di, int geo, int buf, const char* pipe, const std::vector<float>& v) {
    cmd(R"({"cmd":"createDrawItem","id":)" + std::to_string(di) + R"(,"layerId":2})");
    cmd(R"({"cmd":"createBuffer","id":)" + std::to_string(buf) + R"(,"byteLength":)" +
        std::to_string(v.size() * 4) + "}");
    store.setCpuData(buf, v.data(), static_cast<std::uint32_t>(v.size() * 4));
    cmd(R"({"cmd":"createGeometry","id":)" + std::to_string(geo) + R"(,"vertexBufferId":)" +
        std::to_string(buf) + R"(,"vertexCount":)" + std::to_string(v.size() / 2) +
        R"(,"format":"pos2_clip"})");
    cmd(R"({"cmd":"bindDrawItem","drawItemId":)" + std::to_string(di) + R"(,"pipeline":")" +
        pipe + R"(","geometryId":)" + std::to_string(geo) + "}");
  }
  Raw() {
    cmd(R"({"cmd":"createPane","id":1,"name":"P"})");
    cmd(R"({"cmd":"createLayer","id":2,"paneId":1})");
  }
};

void partD() {
  std::printf("-- D: the cell widens only hairlines; the topmost candidate wins --\n");
  int rc = 0;
  {  // D1
    auto r = makeRenderer(rc);
    if (!r) { check(false, "renderer for D1"); return; }
    Raw s;
    s.item(5, 100, 10, "triSolid@1", {-0.8f, -0.7f, 0.6f, -0.7f, -0.3f, 0.75f});
    // A dot far from the triangle, so the pass holds a hairline and the cell IS
    // scanned (with none, the pick reads only the exact pixel and D1 would hold
    // for the wrong reason).
    s.item(6, 101, 11, "points@1", {-0.95f, 0.95f});
    check(s.ok, "D1 triSolid + far dot scene builds");
    const Frame f = grab(*r, s.scene, s.store);
    // A cell straddling the triangle's edge: exact pixel off, another pixel on.
    int found = 0, wrongly = 0, dotCells = 0;
    for (int y = 0; y + 1 < H; y += 2)
      for (int x = 0; x + 1 < W; x += 2) {
        const int ex = x, ey = y + 1;
        const bool exactLit = litAt(f, ex, ey);
        const bool anyLit = litAt(f, x, y) || litAt(f, x + 1, y) || litAt(f, x + 1, y + 1);
        if (exactLit || !anyLit) continue;
        const auto got =
            r->renderPick(s.scene, s.store, W, H, ex, ey, dc::DawnPickCell{x, y, x + 1, y + 1})
                .drawItemId;
        if (got == 6) {  // the far dot's own cell: a hairline, rightly hit
          ++dotCells;
          continue;
        }
        ++found;
        if (got == 5) ++wrongly;
      }
    std::printf("  D1: %d edge cells (exact pixel off, another pixel on); %d picked the fill\n",
                found, wrongly);
    check(found > 0, "D1: the triangle has edge cells to test");
    // CONTROL: the cell scan really runs in this scene. Find the far dot's pixel
    // within 2 px of where clip (-0.95, 0.95) lands (readback row (1+y)/2*H,
    // DC-L05), then pick its horizontal neighbour in the same aligned 2x2 cell:
    // only the scan reaches it.
    int fx = -1, fy = -1;
    for (int y = row(0.95f) - 2; y <= row(0.95f) + 2 && fx < 0; ++y)
      for (int x = col(-0.95f) - 2; x <= col(-0.95f) + 2; ++x)
        if (litAt(f, x, y)) { fx = x; fy = y; break; }
    const dc::DawnPickCell dotCell{fx & ~1, fy & ~1, (fx & ~1) + 1, (fy & ~1) + 1};
    const auto viaCell = fx < 0 ? dc::DawnPickResult{}
                                : r->renderPick(s.scene, s.store, W, H, fx ^ 1, fy, dotCell);
    std::printf("  D1: far dot at (%d,%d); %d cells hit it off its pixel; its neighbour (%d,%d) "
                "with the cell -> %llu\n",
                fx, fy, dotCells, fx ^ 1, fy, static_cast<unsigned long long>(viaCell.drawItemId));
    check(fx >= 0 && viaCell.drawItemId == 6,
          "CONTROL: D1: the cell scan runs — the far dot is hit from its cell, off its pixel");
    check(wrongly == 0, "ACCEPTANCE: a fill is not widened to the cell (exact pixel only)");
  }
  const std::vector<float> fill = {-1, -1, 1, -1, -1, 1, -1, 1, 1, -1, 1, 1};
  const std::vector<float> dot = {0.1f, 0.1f};
  int dx = -1, dy = -1;
  {  // where the dot lands, alone
    auto r = makeRenderer(rc);
    if (!r) { check(false, "renderer for D2"); return; }
    Raw s;
    s.item(6, 101, 11, "points@1", dot);
    const Frame f = grab(*r, s.scene, s.store);
    for (int y = 0; y < H && dx < 0; ++y)
      for (int x = 0; x < W; ++x)
        if (litAt(f, x, y)) { dx = x; dy = y; break; }
    check(dx >= 0, "the dot is drawn at (" + std::to_string(dx) + "," + std::to_string(dy) + ")");
  }
  if (dx < 0) return;
  const int x0 = dx & ~1, y0 = dy & ~1;
  const dc::DawnPickCell cell{x0, y0, x0 + 1, y0 + 1};
  const int ex = dx ^ 1, ey = dy;  // the exact pixel: in the cell, not the dot
  for (int order = 0; order < 2; ++order) {
    auto r = makeRenderer(rc);
    if (!r) { check(false, "renderer for D2/D3"); return; }
    Raw s;
    const dc::Id fillId = order == 0 ? 5 : 7;
    if (order == 0) { s.item(5, 100, 10, "triSolid@1", fill); s.item(6, 101, 11, "points@1", dot); }
    else            { s.item(6, 101, 11, "points@1", dot); s.item(7, 100, 10, "triSolid@1", fill); }
    check(s.ok, "D2/D3 scene builds");
    const auto exact = r->renderPick(s.scene, s.store, W, H, ex, ey);
    const auto onDot = r->renderPick(s.scene, s.store, W, H, dx, dy);
    const auto inCell = r->renderPick(s.scene, s.store, W, H, ex, ey, cell);
    std::printf("  %s: exact pixel (%d,%d) -> %llu, the dot's pixel -> %llu, with the cell -> %llu\n",
                order == 0 ? "D2 dot above fill" : "D3 dot below fill", ex, ey,
                static_cast<unsigned long long>(exact.drawItemId),
                static_cast<unsigned long long>(onDot.drawItemId),
                static_cast<unsigned long long>(inCell.drawItemId));
    check(exact.drawItemId == fillId, "CONTROL: the exact pixel alone is the fill");
    if (order == 0) {
      check(onDot.drawItemId == 6, "CONTROL: D2: the dot is on top at its own pixel");
      check(inCell.drawItemId == 6, "ACCEPTANCE: D2: the dot above the fill wins its cell");
      // A cell that does not contain the pick pixel is not the pointer's cell:
      // it is ignored, so a pick far away does not reach the dot through it.
      const auto far = r->renderPick(s.scene, s.store, W, H, 0, 0, cell);
      check(far.drawItemId == 5,
            "a cell not holding the pick pixel is ignored (got " +
                std::to_string(far.drawItemId) + ")");
      // An oversized cell is capped at kMaxPickCellSide around the pick pixel:
      // the dot, more than 8 px from (0, 0), is out of reach.
      const auto big = r->renderPick(s.scene, s.store, W, H, 0, 0,
                                     dc::DawnPickCell{0, 0, W - 1, H - 1});
      check(dx >= dc::DawnPickBackend::kMaxPickCellSide && big.drawItemId == 5,
            "an oversized cell is capped at kMaxPickCellSide (got " +
                std::to_string(big.drawItemId) + ")");
    } else {
      check(onDot.drawItemId == fillId, "CONTROL: D3: the fill covers the dot's pixel");
      check(inCell.drawItemId == fillId, "ACCEPTANCE: D3: a hidden dot does not steal its cell");
    }
  }
}

}  // namespace

int main() {
  std::printf("=== ENC-1859 a 1 px point / line is picked where it is drawn ===\n");
  // One renderer PER PART. Each part builds its own Scene + CpuBufferStore, and
  // the two manifests hand out the same geometry / buffer ids at the same buffer
  // versions — while every Dawn backend's cache (the pick's included) is keyed by
  // (geometry id, buffer version), not by store. A renderer shared across parts
  // would pick part B with part A's cached three-vertex buffer.
  int rc = 0;
  auto ra = makeRenderer(rc);
  if (!ra) return rc;
  manifestPart(*ra, "A: manifest mark.point (points@1)", R"("type":"point")", "points@1");
  auto rb = makeRenderer(rc);
  if (!rb) return rc;
  manifestPart(*rb, "B: manifest mark.line pinned to line2d@1",
               R"("type":"line","pipeline":"line2d@1")", "line2d@1");
  auto rcR = makeRenderer(rc);
  if (!rcR) return rc;
  rawLine2d(*rcR);
  partD();

  std::printf("=== ENC-1859: %s ===\n", g_fail ? "FAILED" : "all passed");
  return g_fail ? 1 : 0;
}
