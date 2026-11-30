// ENC-1697 — the fit units against known data (manifest-view-plan SPEC D5, D10,
// §5 Q8).
//
//   A. fit.visibleX@1 ignores extremes outside the X window (an explicit window,
//      and the x scale's own domain as the default window; a timestamp x).
//   B. fit.lifetime@1 keeps them, and keeps growing O(Δ) as rows arrive.
//   C. fit.fixed@1 ignores the data.
//   D. fit.includeZero@1 composes with each policy (positive and negative data).
//   E. NO DEFAULT: a Y scale with no fit, or with only fit.includeZero@1, fails
//      Manifest::load AND ManifestValidator, naming fit.*; and every composition
//      error names what it refused.
//   F. The fit reaches the view as a TRANSFORM (D10): encoded y mapped through
//      FitState::transform equals the fitted scale's map, row by row.
//   G. Through ManifestSceneBinding: a window change rewrites only the transform
//      (vertex-buffer version unchanged); zooming past kFitMaxRatio re-anchors
//      (one re-encode) and the transform returns to identity.
#include "dc/commands/CommandProcessor.hpp"
#include "dc/ingest/IngestProcessor.hpp"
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

int g_pass = 0, g_fail = 0;
void check(bool cond, const std::string& msg) {
  std::printf("  %s: %s\n", cond ? "PASS" : "FAIL", msg.c_str());
  (cond ? g_pass : g_fail)++;
}
bool near(double a, double b, double tol = 1e-9) { return std::fabs(a - b) <= tol; }
bool has(const std::string& s, const std::string& needle) {
  return s.find(needle) != std::string::npos;
}

// x = 0..9; y has its extremes OUTSIDE [2, 7]: a dip at x=0 and a spike at x=9.
const std::vector<float> kX = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
const std::vector<float> kY = {-500, 11, 12, 15, 13, 18, 14, 16, 17, 1000};
// Inside x in [2, 7]: y in {12, 15, 13, 18, 14, 16} -> [12, 18].

void appendF32(dc::IngestProcessor& ing, dc::Id buf, const std::vector<float>& v) {
  const std::uint32_t off = ing.getBufferSize(buf);
  const std::uint32_t n = static_cast<std::uint32_t>(v.size() * 4);
  std::vector<std::uint8_t> rec(13 + n);
  rec[0] = 1;  // append
  std::memcpy(&rec[1], &buf, 4);
  std::memcpy(&rec[5], &off, 4);
  std::memcpy(&rec[9], &n, 4);
  std::memcpy(&rec[13], v.data(), n);
  ing.processBatch(rec.data(), static_cast<std::uint32_t>(rec.size()));
}

// A point chart over (x, y) with the given x scale and fit nodes.
std::string pointManifest(const std::string& xScale, const std::string& fits) {
  return R"({"version":"dc-manifest/1","id":"t",
"data":{"sources":[{"id":"d","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"scales":[)" + xScale + R"(,{"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"y"}}}],
"fit":[)" + fits + "]}";
}
const std::string kXAuto =
    R"({"id":"sx","type":"linear","domainFrom":{"data":"d","field":"x"},"range":"width"})";
const std::string kXWin =
    R"({"id":"sx","type":"linear","domain":[2,7],"range":"width"})";

struct Loaded {
  dc::Manifest m;
  dc::IngestProcessor ing;
  dc::BufferByteSource src = dc::makeBufferByteSource(ing);
  dc::ManifestResult lr;
  explicit Loaded(const std::string& json) { lr = m.load(json); }
  void feed(const std::vector<float>& x, const std::vector<float>& y) {
    appendF32(ing, *m.columnBufferId("d", "x"), x);
    appendF32(ing, *m.columnBufferId("d", "y"), y);
  }
};

// Load, feed kX/kY, build; return the fit of sy.
const dc::FitState* fitOf(Loaded& L) {
  if (!L.lr.ok()) {
    std::printf("    load: %s\n", L.lr.message.c_str());
    return nullptr;
  }
  L.feed(kX, kY);
  auto br = L.m.build(L.src);
  if (!br.ok()) {
    std::printf("    build: %s\n", br.message.c_str());
    return nullptr;
  }
  return L.m.fit("sy");
}

// Both front-ends refuse `json`, with `status`, naming every needle.
void refusedByBoth(const std::string& json, dc::ManifestStatus status,
                   const std::vector<std::string>& needles, const std::string& what) {
  dc::Manifest m;
  auto r = m.load(json);
  dc::ManifestValidator V;
  auto rep = V.validate(json);
  bool named = true;
  for (const auto& n : needles) named = named && has(r.message, n);
  check(!r.ok() && r.status == status && named && !rep.valid(),
        what + " [" + dc::toString(r.status) + ": " + r.message + "]");
}

}  // namespace

int main() {
  std::printf("=== ENC-1697 fit policies ===\n");

  // ===== A. fit.visibleX@1 ================================================
  {
    Loaded L(pointManifest(kXAuto, R"({"type":"visibleX","scale":"sy"})"));
    const dc::FitState* f = fitOf(L);
    check(f && f->fitted && near(f->lo, -500) && near(f->hi, 1000),
          "A: visibleX with no window set and an auto x domain sees every row");
    L.m.setVisibleXWindow(2, 7);
    L.m.refit(L.src);
    f = L.m.fit("sy");
    check(near(f->lo, 12) && near(f->hi, 18),
          "A: visibleX over window [2,7] ignores the out-of-window dip and spike -> [12,18]");
    L.m.setVisibleXWindow(9, 9);
    L.m.refit(L.src);
    check(near(L.m.fit("sy")->lo, 1000 - 10) && near(L.m.fit("sy")->hi, 1000 + 10),
          "A: a one-row window opens the zero span (+-1% of the value)");
    L.m.setVisibleXWindow(100, 200);
    L.m.refit(L.src);
    check(near(L.m.fit("sy")->lo, 990) && near(L.m.fit("sy")->hi, 1010),
          "A: an EMPTY window holds the last fit");
    L.m.clearVisibleXWindow();
    L.m.refit(L.src);
    check(near(L.m.fit("sy")->lo, -500), "A: clearing the window returns to the x domain");
  }
  {
    // The default window is the x scale's own domain: a literal [2,7].
    Loaded L(pointManifest(kXWin, R"({"type":"fit.visibleX@1","scale":"sy"})"));
    const dc::FitState* f = fitOf(L);
    check(f && near(f->lo, 12) && near(f->hi, 18),
          "A: the default window is the x scale's domain ([2,7] literal) -> [12,18]");
  }
  {
    // A timestamp x through a time scale; window in epoch-ms.
    const char* ts = R"({"version":"dc-manifest/1","id":"ts",
"data":{"sources":[{"id":"d","columns":{"t":{"dtype":"timestamp"},"y":{"dtype":"f32"}}}]},
"scales":[{"id":"xt","type":"time","domainFrom":{"data":"d","field":"t"},"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"l","type":"line","from":"d",
  "encoding":{"x":{"scale":"xt","field":"t"},"y":{"scale":"sy","field":"y"}}}],
"fit":[{"type":"visibleX","scale":"sy"}]})";
    dc::Manifest m;
    check(m.load(ts).ok(), "A: a timestamp-x manifest with visibleX loads");
    dc::IngestProcessor ing;
    auto src = dc::makeBufferByteSource(ing);
    const double t0 = 1.8e12;
    std::vector<std::int64_t> t;
    for (int i = 0; i < 10; ++i) t.push_back(static_cast<std::int64_t>(t0 + 60000.0 * i));
    {
      const dc::Id buf = *m.columnBufferId("d", "t");
      const std::uint32_t n = static_cast<std::uint32_t>(t.size() * 8), off = 0;
      std::vector<std::uint8_t> rec(13 + n);
      rec[0] = 1;
      std::memcpy(&rec[1], &buf, 4);
      std::memcpy(&rec[5], &off, 4);
      std::memcpy(&rec[9], &n, 4);
      std::memcpy(&rec[13], t.data(), n);
      ing.processBatch(rec.data(), static_cast<std::uint32_t>(rec.size()));
    }
    appendF32(ing, *m.columnBufferId("d", "y"), kY);
    m.setVisibleXWindow(t0 + 2 * 60000.0, t0 + 7 * 60000.0);
    check(m.build(src).ok() && near(m.fit("sy")->lo, 12) && near(m.fit("sy")->hi, 18),
          "A: visibleX over an epoch-ms window on a timestamp column -> [12,18]");
  }

  // ===== B. fit.lifetime@1 ================================================
  {
    Loaded L(pointManifest(kXWin, R"({"type":"lifetime","scale":"sy"})"));
    const dc::FitState* f = fitOf(L);
    check(f && near(f->lo, -500) && near(f->hi, 1000),
          "B: lifetime keeps the out-of-window extremes (x domain [2,7] is ignored)");
    L.m.setVisibleXWindow(2, 7);
    L.m.refit(L.src);
    check(near(L.m.fit("sy")->lo, -500) && near(L.m.fit("sy")->hi, 1000),
          "B: lifetime ignores the visible window entirely");
    L.feed({10, 11}, {-700, 20});
    check(L.m.build(L.src).ok() && near(L.m.fit("sy")->lo, -700) &&
              near(L.m.fit("sy")->hi, 1000),
          "B: new rows extend the lifetime fit (O(new rows)) and the old spike stays");
  }

  // ===== C. fit.fixed@1 ===================================================
  {
    Loaded L(pointManifest(kXAuto, R"({"type":"fixed","scale":"sy","min":0,"max":100})"));
    const dc::FitState* f = fitOf(L);
    check(f && near(f->lo, 0) && near(f->hi, 100),
          "C: fixed is [0,100] whatever the data (which spans [-500,1000])");
    Loaded E(pointManifest(kXAuto, R"({"type":"fixed","scale":"sy","min":-1,"max":1})"));
    check(E.lr.ok() && E.m.build(E.src).ok() && E.m.fit("sy")->fitted &&
              near(E.m.fit("sy")->lo, -1),
          "C: fixed fits before any row arrives (it never reads data)");
  }

  // ===== D. fit.includeZero@1 composes with each policy ====================
  {
    const std::string iz = R"(,{"type":"includeZero","scale":"sy"})";
    Loaded V(pointManifest(kXWin, R"({"type":"visibleX","scale":"sy"})" + iz));
    const dc::FitState* f = fitOf(V);
    check(f && near(f->lo, 0) && near(f->hi, 18),
          "D: visibleX [12,18] + includeZero -> [0,18]");
    Loaded Lf(pointManifest(kXWin, R"({"type":"lifetime","scale":"sy"})" + iz));
    f = fitOf(Lf);
    check(f && near(f->lo, -500) && near(f->hi, 1000),
          "D: lifetime [-500,1000] already contains 0 -> unchanged");
    Loaded F(pointManifest(kXWin, R"({"type":"fixed","scale":"sy","min":10,"max":20})" + iz));
    f = fitOf(F);
    check(f && near(f->lo, 0) && near(f->hi, 20), "D: fixed [10,20] + includeZero -> [0,20]");
    Loaded N(pointManifest(kXWin, R"({"type":"fixed","scale":"sy","min":-20,"max":-10})" + iz));
    f = fitOf(N);
    check(f && near(f->lo, -20) && near(f->hi, 0),
          "D: an all-negative domain [-20,-10] + includeZero -> [-20,0]");
    // Order in the section does not matter: the modifier applies after the policy.
    Loaded R(pointManifest(kXWin, R"({"type":"includeZero","scale":"sy"},{"type":"visibleX","scale":"sy"})"));
    f = fitOf(R);
    check(f && near(f->lo, 0) && near(f->hi, 18),
          "D: a modifier listed before its policy still composes after it");
  }

  // ===== E. no default; composition errors =================================
  {
    const std::string noFit = R"({"version":"dc-manifest/1","id":"t",
"data":{"sources":[{"id":"d","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"scales":[{"id":"sx","type":"linear","domain":[0,1],"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"y"}}}]})";
    refusedByBoth(noFit, dc::ManifestStatus::MissingSection,
                  {"sy", "fit.*", "fit.visibleX@1", "fit.lifetime@1", "fit.fixed@1"},
                  "E: a Y scale with no fit fails, naming the scale and the fit.* policies");
    refusedByBoth(pointManifest(kXAuto, R"({"type":"includeZero","scale":"sy"})"),
                  dc::ManifestStatus::MissingSection,
                  {"sy", "fit.includeZero@1", "fit.*", "modifier"},
                  "E: a manifest with ONLY fit.includeZero@1 fails: a modifier is no policy");
    refusedByBoth(pointManifest(kXAuto, R"({"type":"lifetime","scale":"sy"},{"type":"fixed","scale":"sy","min":0,"max":1})"),
                  dc::ManifestStatus::BadParam, {"fit.lifetime@1", "exactly one policy"},
                  "E: two policies on one scale fail");
    refusedByBoth(pointManifest(kXAuto, R"({"type":"lifetime","scale":"sy"},{"type":"includeZero","scale":"sy"},{"type":"includeZero","scale":"sy"})"),
                  dc::ManifestStatus::DuplicateId, {"fit.includeZero@1"},
                  "E: a repeated modifier fails");
    refusedByBoth(pointManifest(kXAuto, R"({"type":"lifetime","scale":"nope"})"),
                  dc::ManifestStatus::DanglingRef, {"nope"},
                  "E: a fit naming an undeclared scale is DanglingRef");
    refusedByBoth(pointManifest(kXWin, R"({"type":"lifetime","scale":"sy"},{"type":"lifetime","scale":"sx"})"),
                  dc::ManifestStatus::BadParam, {"sx", "domain"},
                  "E: a fit on a scale that declares a domain fails (the fit owns it)");
    refusedByBoth(pointManifest(R"({"id":"sx","type":"linear","range":"width"})",
                                R"({"type":"lifetime","scale":"sy"},{"type":"lifetime","scale":"sx"})"),
                  dc::ManifestStatus::BadParam, {"sx", "channel 'x'"},
                  "E: a fit on an x scale fails, naming the channel");
    refusedByBoth(pointManifest(kXAuto, R"({"type":"fixed","scale":"sy","min":5,"max":5})"),
                  dc::ManifestStatus::BadParam, {"min", "max"},
                  "E: fixed with min >= max fails");
    refusedByBoth(pointManifest(kXAuto, R"({"type":"fixed","scale":"sy","min":0})"),
                  dc::ManifestStatus::MissingSection, {"max"},
                  "E: fixed without max fails naming it");
    refusedByBoth(pointManifest(kXAuto, R"({"type":"lifetime","scale":"sy","pad":0.1})"),
                  dc::ManifestStatus::UnknownParam, {"pad"},
                  "E: an unknown fit param fails naming it");
    refusedByBoth(pointManifest(kXAuto, R"({"type":"fit.sliding@1","scale":"sy"})"),
                  dc::ManifestStatus::UnknownInstruction, {"fit.sliding@1"},
                  "E: an unknown fit unit fails naming it (no sliding window, D10)");
    // A rect whose y2 is a constant beside a fitted y: one transform cannot move
    // both correctly, so it is refused (LIMITATIONS.md DC-L-1697).
    const char* mixed = R"({"version":"dc-manifest/1","id":"m",
"data":{"sources":[{"id":"d","columns":{"x":{"dtype":"f32"},"x2":{"dtype":"f32"},"v":{"dtype":"f32"}}}]},
"scales":[{"id":"sv","type":"linear","range":"height"}],
"marks":[{"id":"vol","type":"rect","from":"d",
  "encoding":{"x":{"field":"x"},"x2":{"field":"x2"},"y":{"value":1},"y2":{"scale":"sv","field":"v"}}}],
"fit":[{"type":"lifetime","scale":"sv"},{"type":"includeZero","scale":"sv"}]})";
    refusedByBoth(mixed, dc::ManifestStatus::BadParam, {"vol", "y", "DC-L-1697"},
                  "E: a constant y channel beside a fitted one is refused by name");
    // A scale on y with no mark using a scale on y (identity y) needs no fit.
    const char* identityY = R"({"version":"dc-manifest/1","id":"i",
"data":{"sources":[{"id":"d","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"scales":[{"id":"sx","type":"linear","domain":[0,1],"range":"width"}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"scale":"sx","field":"x"},"y":{"field":"y"}}}]})";
    dc::Manifest m;
    check(m.load(identityY).ok(), "E: no Y scale (identity y) needs no fit");
  }

  // ===== F. the transform equals the fitted scale's map =====================
  {
    Loaded L(pointManifest(kXAuto, R"({"type":"visibleX","scale":"sy"})"));
    fitOf(L);  // reference = [-500, 1000]
    L.m.setVisibleXWindow(2, 7);
    const bool reanchor = L.m.refit(L.src);  // fit [12,18]: 250x narrower -> re-anchor
    check(reanchor, "F: a 250x zoom (past kFitMaxRatio) asks for a re-encode");
    check(L.m.build(L.src).ok(), "F: rebuild after the re-anchor");
    const dc::FitState* f = L.m.fit("sy");
    check(near(f->refLo, 12) && near(f->refHi, 18) && near(f->transform.sy, 1.0) &&
              near(f->transform.ty, 0.0),
          "F: after re-anchoring, reference == fit and the transform is identity");
    L.m.setVisibleXWindow(3, 6);  // [13,18]: within the reference's reach
    check(!L.m.refit(L.src), "F: a small change keeps the reference (no re-encode)");
    f = L.m.fit("sy");
    dc::LinearScale want(dc::Domain{f->lo, f->hi, false}, L.m.scale("sy")->range());
    const auto& bytes = L.m.compiledMark("p")->result.bytes;  // points@1: (x, y) f32
    bool all = true;
    for (std::size_t i = 0; i < kY.size(); ++i) {
      float e;
      std::memcpy(&e, bytes.data() + i * 8 + 4, 4);
      const double got = f->transform.sy * e + f->transform.ty;
      if (std::fabs(got - want.map(kY[i])) > 1e-4) all = false;
    }
    check(near(f->lo, 13) && all,
          "F: every row's encoded y through the fit transform lands where the "
          "fitted scale maps it (within 1e-4)");
  }

  // ===== G. through the scene binding: a window change is a transform write ===
  {
    dc::Scene scene;
    dc::ResourceRegistry reg;
    dc::CommandProcessor cp{scene, reg};
    dc::CpuBufferStore store;
    dc::ManifestSceneBinding mb{cp, scene, store};
    auto r = mb.load(pointManifest(kXAuto, R"({"type":"visibleX","scale":"sy"})"));
    check(r.ok(), "G: binding loads a fitted manifest [" + r.message + "]");
    std::vector<double> xs(kX.begin(), kX.end());
    std::vector<double> ys(kY.begin(), kY.end());
    r = mb.ingestColumns("d", {{"x", xs}, {"y", ys}});
    check(r.ok(), "G: ingest [" + r.message + "]");
    const dc::Id tid = mb.fitTransformId("sy");
    const dc::Id di = mb.drawItemIds().empty() ? 0 : mb.drawItemIds()[0];
    const dc::DrawItem* item = scene.getDrawItem(di);
    check(tid != 0 && item && item->transformId == tid,
          "G: the fitted mark's draw item carries the fit transform");
    const dc::Geometry* g = item ? scene.getGeometry(item->geometryId) : nullptr;
    const dc::Id vb = g ? g->vertexBufferId : 0;
    const auto v0 = store.getCpuDataVersion(vb);
    const std::vector<std::uint8_t> b0(store.getCpuData(vb),
                                       store.getCpuData(vb) + store.getCpuDataSize(vb));
    // Narrow within kFitMaxRatio: [-500,1000] (span 1500) -> rows 1..9 [11,1000].
    r = mb.setVisibleXWindow(1, 9);
    const dc::Transform* t = scene.getTransform(tid);
    const std::vector<std::uint8_t> b1(store.getCpuData(vb),
                                       store.getCpuData(vb) + store.getCpuDataSize(vb));
    check(r.ok() && store.getCpuDataVersion(vb) == v0 && b0 == b1,
          "G: a window change re-encodes nothing (vertex buffer version + bytes unchanged)");
    const dc::FitState* f = mb.manifest()->fit("sy");
    check(t && near(f->lo, 11) && std::fabs(t->params.sy - f->transform.sy) < 1e-6 &&
              std::fabs(t->params.ty - f->transform.ty) < 1e-6 && t->params.sy > 1.0f,
          "G: ...and the scene transform now carries the new fit (sy > 1: zoomed in)");
    // Zoom far past the ratio: the binding re-anchors and re-encodes once.
    r = mb.setVisibleXWindow(2, 7);
    t = scene.getTransform(mb.fitTransformId("sy"));
    check(r.ok() && t && near(t->params.sy, 1.0, 1e-6) && near(t->params.ty, 0.0, 1e-6) &&
              near(mb.manifest()->scale("sy")->domain().min, 12),
          "G: a 250x zoom re-anchors: re-encoded against [12,18], identity transform");
    // An ingest keeps the window.
    r = mb.ingestColumns("d", {{"x", {4.5}}, {"y", {30.0}}});
    check(r.ok() && near(mb.manifest()->fit("sy")->hi, 30),
          "G: an ingest keeps the window and refits ([12,30])");
    mb.clear();
    check(!scene.hasTransform(tid), "G: clear() deletes the fit transform");
  }

  // ===== I. review fixes =====================================================
  {
    // A control-path object squatting on a fit's reserved transform id is
    // refused at load, by name — of any kind — and is never adopted or deleted.
    for (const char* squat : {"createTransform", "createBuffer"}) {
      dc::Scene scene;
      dc::ResourceRegistry reg;
      dc::CommandProcessor cp{scene, reg};
      dc::CpuBufferStore store;
      dc::ManifestSceneBinding mb{cp, scene, store};
      const dc::Id tid = dc::ManifestSceneBinding::kIdBase +
                         dc::ManifestSceneBinding::kTransformOffset;
      std::string cmd = std::string(R"({"cmd":")") + squat + R"(","id":)" +
                        std::to_string(tid) +
                        (std::string(squat) == "createBuffer" ? R"(,"byteLength":4})" : "}");
      check(cp.applyJsonText(cmd).ok, std::string("I: control path took the fit id (") + squat + ")");
      auto r = mb.load(pointManifest(kXAuto, R"({"type":"lifetime","scale":"sy"})"));
      check(!r.ok() && has(r.message, "fit transform id") && has(r.message, "'sy'"),
            std::string("I: load refuses a fit-id squatter (") + squat + ") [" + r.message + "]");
      mb.clear();
      if (std::string(squat) == "createTransform")
        check(scene.hasTransform(tid), "I: ...and clear() leaves the squatter's transform alone");
    }
    // fixed bounds whose span overflows f64 are refused at load.
    refusedByBoth(pointManifest(kXAuto, R"({"type":"fixed","scale":"sy","min":-1e308,"max":1e308})"),
                  dc::ManifestStatus::BadParam, {"finite span"},
                  "I: fit.fixed@1 with an overflowing span is refused");
    // A control-path delete of a fit transform is repaired by the next render's
    // setSurfaceSize (no dangling transformId left).
    dc::Scene scene;
    dc::ResourceRegistry reg;
    dc::CommandProcessor cp{scene, reg};
    dc::CpuBufferStore store;
    dc::ManifestSceneBinding mb{cp, scene, store};
    mb.load(pointManifest(kXAuto, R"({"type":"lifetime","scale":"sy"})"));
    std::vector<double> xs(kX.begin(), kX.end()), ys(kY.begin(), kY.end());
    mb.ingestColumns("d", {{"x", xs}, {"y", ys}});
    const dc::Id tid = mb.fitTransformId("sy");
    cp.applyJsonText(R"({"cmd":"delete","id":)" + std::to_string(tid) + "}");
    check(!scene.hasTransform(tid), "I: the control path deleted the fit transform");
    check(mb.setSurfaceSize(800, 600).ok() && scene.hasTransform(tid) &&
              scene.getDrawItem(mb.drawItemIds()[0])->transformId == tid,
          "I: the next setSurfaceSize recreates and reattaches it");
  }
  {
    // A NaN x is never inside the window (Manifest with an external byte source).
    Loaded L(pointManifest(kXAuto, R"({"type":"visibleX","scale":"sy"})"));
    L.feed({1, 2, std::nanf("")}, {10, 11, 9999});
    L.m.setVisibleXWindow(0, 3);
    check(L.m.build(L.src).ok() && near(L.m.fit("sy")->hi, 11),
          "I: visibleX skips a row whose x is NaN");
  }

  // ===== H. composed with the layout box (ENC-1711): L after F, never F alone ==
  {
    dc::Scene scene;
    dc::ResourceRegistry reg;
    dc::CommandProcessor cp{scene, reg};
    dc::CpuBufferStore store;
    dc::ManifestSceneBinding mb{cp, scene, store};
    std::string json = pointManifest(kXAuto, R"({"type":"visibleX","scale":"sy"})");
    json.insert(json.find("\"scales\""),
                R"("layout":{"type":"pane","region":{"clipXMin":-0.5,"clipXMax":0.9,"clipYMin":-0.8,"clipYMax":0.2}},)");
    auto r = mb.load(json);
    check(r.ok(), "H: a fitted manifest with a layout.pane@1 region loads [" + r.message + "]");
    mb.setSurfaceSize(800, 600);
    std::vector<double> xs(kX.begin(), kX.end()), ys(kY.begin(), kY.end());
    check(mb.ingestColumns("d", {{"x", xs}, {"y", ys}}).ok(), "H: ingest");
    check(mb.setVisibleXWindow(1, 9).ok(), "H: narrow the window (F not identity)");
    const dc::PlotBox& box = mb.plotBox();
    const dc::TransformParams L = dc::plotBoxTransform(box);
    const dc::FitState* f = mb.manifest()->fit("sy");
    const dc::DrawItem* di = scene.getDrawItem(mb.drawItemIds()[0]);
    const dc::Transform* t = di ? scene.getTransform(di->transformId) : nullptr;
    dc::LinearScale want(dc::Domain{f->lo, f->hi, false}, mb.manifest()->scale("sy")->range());
    const auto* bytes = store.getCpuData(scene.getGeometry(di->geometryId)->vertexBufferId);
    bool ok = t && di->transformId == mb.fitTransformId("sy") && L.sy != 1.0f &&
              f->transform.sy != 1.0f && near(t->params.sx, L.sx, 1e-6) &&
              near(t->params.tx, L.tx, 1e-6);
    for (std::size_t i = 0; ok && i < kY.size(); ++i) {
      float e;
      std::memcpy(&e, bytes + i * 8 + 4, 4);
      const double got = t->params.sy * e + t->params.ty;
      const double expect = L.sy * want.map(kY[i]) + L.ty;  // fitted, then into the box
      if (std::fabs(got - expect) > 1e-4) ok = false;
    }
    check(ok, "H: the scene transform is the plot box composed with the fit: every row "
              "lands at L(fittedScale(v)), x half = L's");
    mb.setSurfaceSize(400, 300);
    t = scene.getTransform(mb.fitTransformId("sy"));
    check(t && near(t->params.sx, dc::plotBoxTransform(mb.plotBox()).sx, 1e-6),
          "H: a resize re-composes the fit transform with the new box");
  }

  std::printf("=== ENC-1697 fit policies: %d passed, %d failed ===\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
