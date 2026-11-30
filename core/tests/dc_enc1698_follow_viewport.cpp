// ENC-1698 — follow.live@1 / follow.holdOnPan@1 and local pan/zoom via the view
// window (manifest-view-plan SPEC D5, D10; §5 Q8).
//
//   A. The follow units are registered (category follow, policies, no params).
//   B. NO DEFAULT: a manifest drawing from a LIVE source with no follow policy
//      fails Manifest::load AND ManifestValidator, naming follow.* and both
//      units. A non-live manifest needs none. (Liveness is set by the unit that
//      binds a source to a stream schema — ENC-1695; here a test-only unit.)
//   C. follow.live@1: appending a row moves the X window (its right edge is the
//      newest x). A pan moves the view WITHOUT re-encoding (vertex buffer version
//      and bytes unchanged) and stops following; the next append re-pins.
//   D. follow.holdOnPan@1: a pan freezes the window; further appends do not move
//      it; a reset resumes following.
//   E. The window is clamped to discovered space.
//   F. Zoom: within kFitMaxRatio a transform write; past it one re-encode, after
//      which the view transform is back to identity.
//   G. The view transform is exact: every row's encoded x through it lands where
//      an X scale with the window as its domain would put it.
//   H. fit.visibleX@1 fits Y to the VIEW window (closes ENC-1697's note).
//   I. A v0 manifest (no follow) pans too; refusals name what they refused.
//   J. A follow policy needs one continuous X scale on every mark: refused by
//      name otherwise (LIMITATIONS.md DC-L-1698).
//   K. Composition with layout.pane@1: the base transform carries L∘V.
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

int g_pass = 0, g_fail = 0;
void check(bool cond, const std::string& msg) {
  std::printf("  %s: %s\n", cond ? "PASS" : "FAIL", msg.c_str());
  (cond ? g_pass : g_fail)++;
}
bool near(double a, double b, double tol = 1e-9) { return std::fabs(a - b) <= tol; }
bool has(const std::string& s, const std::string& needle) {
  return s.find(needle) != std::string::npos;
}

// A point chart: x scale `xScale`, y fitted by `fit`, optional extra sections.
std::string manifest(const std::string& xScale, const std::string& extra,
                     const std::string& fit = R"({"type":"fit.visibleX@1","scale":"sy"})") {
  return R"({"version":"dc-manifest/1","id":"t",
"data":{"sources":[{"id":"d","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"scales":[)" + xScale + R"(,{"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"y"}}}],
"fit":[)" + fit + "]" + extra + "}";
}
// A literal X domain 10 wide: the window a follow policy pins to the newest row.
const std::string kX10 = R"({"id":"sx","type":"linear","domain":[0,10],"range":"width"})";
const std::string kXAuto =
    R"({"id":"sx","type":"linear","domainFrom":{"data":"d","field":"x"},"range":"width"})";
const std::string kLive = R"(,"follow":{"type":"follow.live@1"})";
const std::string kHold = R"(,"follow":{"type":"holdOnPan"})";

struct Harness {
  dc::Scene scene;
  dc::ResourceRegistry reg;
  dc::CommandProcessor cp{scene, reg};
  dc::CpuBufferStore store;
  dc::ManifestSceneBinding mb{cp, scene, store};
  double nextX = 0.0;

  dc::ManifestResult append(int n) {
    std::vector<double> xs, ys;
    for (int i = 0; i < n; ++i) {
      xs.push_back(nextX);
      ys.push_back(100.0 + nextX);
      nextX += 1.0;
    }
    return mb.ingestColumns("d", {{"x", xs}, {"y", ys}});
  }
  const dc::ViewState& view() const { return mb.manifest()->view(); }
  dc::Id vb() const {
    if (mb.drawItemIds().empty()) return 0;
    const dc::DrawItem* di = scene.getDrawItem(mb.drawItemIds()[0]);
    const dc::Geometry* g = di ? scene.getGeometry(di->geometryId) : nullptr;
    return g ? g->vertexBufferId : 0;
  }
  std::vector<std::uint8_t> bytes() const {
    const dc::Id b = vb();
    const std::uint8_t* p = store.getCpuData(b);
    return p ? std::vector<std::uint8_t>(p, p + store.getCpuDataSize(b))
             : std::vector<std::uint8_t>{};
  }
  std::uint64_t version() const { return store.getCpuDataVersion(vb()); }
  const dc::Transform* itemTransform() const {
    if (mb.drawItemIds().empty()) return nullptr;
    const dc::DrawItem* di = scene.getDrawItem(mb.drawItemIds()[0]);
    return di ? scene.getTransform(di->transformId) : nullptr;
  }
};

// A test-only data unit: a LIVE source {x, y} (what source.stream@1 will set
// from a stream schema, ENC-1695).
dc::InstructionDef liveSourceUnit() {
  dc::InstructionDef d;
  d.name = "source.testLive";
  d.major = 1;
  d.category = dc::InstructionCategory::Data;
  d.params = {dc::ParamSpec::of("id", dc::kParamString, "id").reqId()};
  d.doc = "test-only live source";
  d.apply = [](const dc::InstructionNode& n, dc::ManifestModel& m) {
    dc::ManifestModel::Source s;
    s.id = n.json["id"].GetString();
    s.live = true;
    s.tableId = m.nextTableId++;
    m.tables.defineTable(s.tableId, s.id);
    dc::Id buf = s.tableId * 1000 + 1;
    for (const char* c : {"x", "y"}) {
      dc::ManifestModel::Column col;
      col.name = c;
      col.dtype = dc::DType::F32;
      col.bufferId = buf++;
      m.tables.addColumn(s.tableId, col.name, col.dtype, col.bufferId);
      s.columnByName[col.name] = s.columns.size();
      s.columns.push_back(col);
    }
    m.addSource(std::move(s));
    return dc::ManifestResult{};
  };
  return d;
}

std::string liveManifest(const std::string& extra) {
  return R"({"version":"dc-manifest/1","id":"live",
"data":{"sources":[{"id":"bars","type":"testLive"}]},
"scales":[)" + kX10 + R"(,{"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"p","type":"point","from":"bars",
  "encoding":{"x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"y"}}}],
"fit":[{"type":"fit.visibleX@1","scale":"sy"}])" + extra + "}";
}

}  // namespace

int main() {
  std::printf("=== ENC-1698 follow.* + setViewportInput ===\n");

  // ===== A. the units =======================================================
  {
    const auto& reg = dc::InstructionRegistry::global();
    const auto units = reg.inCategory(dc::InstructionCategory::Follow);
    std::string keys;
    for (const auto* u : units) keys += u->key() + " ";
    check(units.size() == 2 && reg.find("follow.live", 1) &&
              reg.find("follow.holdOnPan", 1),
          "A: follow.live@1 and follow.holdOnPan@1 are the follow units [" + keys + "]");
    bool policies = true;
    for (const auto* u : units) policies = policies && !u->modifier && u->params.empty();
    check(policies, "A: both are policies (not modifiers) with no params");
  }

  // ===== B. a live source needs a follow policy; no default ================
  {
    dc::InstructionRegistry reg = dc::InstructionRegistry::withBuiltins();
    std::string err;
    check(reg.add(liveSourceUnit(), &err), "B: register the test live-source unit " + err);
    dc::Manifest m;
    dc::ManifestResult r = m.load(liveManifest(""), reg);
    check(!r.ok() && r.status == dc::ManifestStatus::MissingSection &&
              has(r.message, "follow.*") && has(r.message, "follow.live@1") &&
              has(r.message, "follow.holdOnPan@1") && has(r.message, "'bars'"),
          "B: a live-stream manifest without follow.* fails naming follow.* [" +
              r.message + "]");
    dc::ManifestValidator v(reg);
    dc::ValidationReport rep = v.validate(liveManifest(""));
    check(!rep.valid() && !rep.issues.empty() && has(rep.issues[0].message, "follow.*"),
          "B: ManifestValidator refuses it the same way [" +
              (rep.issues.empty() ? std::string() : rep.issues[0].message) + "]");
    r = m.load(liveManifest(kLive), reg);
    check(r.ok(), "B: ...and accepts it with follow.live@1 [" + r.message + "]");
    r = m.load(liveManifest(kHold), reg);
    check(r.ok(), "B: ...or with follow.holdOnPan@1 [" + r.message + "]");
    r = m.load(manifest(kX10, ""));
    check(r.ok(), "B: a non-live manifest needs no follow policy [" + r.message + "]");
    r = m.load(manifest(kX10, R"(,"follow":{"type":"follow.sideways@1"})"));
    check(!r.ok() && has(r.message, "follow.sideways"),
          "B: an unknown follow unit is refused by name [" + r.message + "]");
    r = m.load(manifest(kX10, R"(,"follow":{"type":"live","speed":2})"));
    check(!r.ok() && has(r.message, "speed"),
          "B: an unknown follow param is refused by name [" + r.message + "]");
  }

  // ===== C. follow.live@1 =================================================
  {
    Harness h;
    auto r = h.mb.load(manifest(kX10, kLive));
    check(r.ok(), "C: load follow.live@1 [" + r.message + "]");
    r = h.append(21);  // x = 0..20
    check(r.ok(), "C: ingest 21 rows [" + r.message + "]");
    check(h.view().active && h.view().following && near(h.view().x1, 20) &&
              near(h.view().x0, 10),
          "C: the window is pinned to the newest row: [10, 20]");
    const auto v0 = h.version();
    r = h.append(1);  // x = 21
    const dc::Transform* t1 = h.itemTransform();
    check(r.ok() && near(h.view().x0, 11) && near(h.view().x1, 21),
          "C: appending a bucket moves the X window to [11, 21]");
    check(h.version() != v0,
          "C: (instrument) an append DOES re-encode: the buffer version moves");
    const dc::CompiledMark* cm = h.mb.manifest()->compiledMark("p");
    check(cm && !cm->repacked && cm->packedFromRow == 21,
          "C: ...as an O(delta) tail write (ENC-1710): following keeps the X "
          "reference, so the mark is not repacked");
    // A pan: no re-encode, the view moves, following stops.
    const auto v1 = h.version();
    const auto b1 = h.bytes();
    const float sx1 = t1 ? t1->params.sx : 0.f, tx1 = t1 ? t1->params.tx : 0.f;
    r = h.mb.setViewportInput(R"({"op":"pan","dx":-0.5})");
    const dc::Transform* t2 = h.itemTransform();
    check(r.ok() && near(h.view().x0, 6) && near(h.view().x1, 16) && !h.view().following,
          "C: a pan of -0.5 windows moves the view to [6, 16] and stops following [" +
              r.message + "]");
    check(h.version() == v1 && h.bytes() == b1 && !b1.empty(),
          "C: a pan does not re-encode (vertex buffer version + bytes unchanged)");
    check(t2 && t2->params.tx != tx1 && near(t2->params.sx, sx1, 1e-6),
          "C: ...it rewrites the transform's x offset only");
    r = h.append(1);  // x = 22
    check(r.ok() && h.view().following && near(h.view().x1, 22) && near(h.view().x0, 12),
          "C: follow.live@1: the next append re-pins to the newest row [12, 22]");
  }

  // ===== D. follow.holdOnPan@1 ============================================
  {
    Harness h;
    auto r = h.mb.load(manifest(kX10, kHold));
    check(r.ok(), "D: load follow.holdOnPan@1 [" + r.message + "]");
    h.append(21);
    r = h.append(1);  // x = 21
    check(h.view().following && near(h.view().x1, 21),
          "D: before a pan it follows like live: [11, 21]");
    r = h.mb.setViewportInput(R"({"op":"pan","dx":-0.5})");
    check(r.ok() && !h.view().following && near(h.view().x0, 6),
          "D: a pan freezes the window at [6, 16]");
    r = h.append(3);  // x = 22..24
    check(r.ok() && !h.view().following && near(h.view().x0, 6) && near(h.view().x1, 16),
          "D: further appends do not move it");
    const auto v = h.version();
    r = h.mb.setViewportInput(R"({"op":"reset"})");
    check(r.ok() && h.view().following && near(h.view().x0, 14) && near(h.view().x1, 24),
          "D: reset resumes following: [14, 24] [" + r.message + "]");
    check(h.version() == v, "D: ...and reset re-encodes nothing either");
    r = h.mb.setViewportInput(R"({"op":"zoom","factor":2})");
    check(r.ok() && h.view().following && near(h.view().x1, 24) && near(h.view().x0, 19),
          "D: a zoom does not stop following; the pinned window zooms about the "
          "newest row: [19, 24]");
  }

  // ===== E. clamped to discovered space ===================================
  {
    Harness h;
    h.mb.load(manifest(kX10, kHold));
    h.append(31);  // x = 0..30, window [20, 30]
    auto r = h.mb.setViewportInput(R"({"op":"pan","dx":-100})");
    check(r.ok() && near(h.view().x0, 0) && near(h.view().x1, 10),
          "E: a pan past the oldest row stops at discovered space: [0, 10]");
    r = h.mb.setViewportInput(R"({"op":"pan","dx":100})");
    check(r.ok() && near(h.view().x0, 20) && near(h.view().x1, 30),
          "E: a pan past the newest row stops at it: [20, 30]");
    check(h.view().hasExtent && near(h.view().extentLo, 0) && near(h.view().extentHi, 30),
          "E: discovered space is the x range of the loaded rows [0, 30]");
  }

  // ===== F. zoom: transform within the f32 reach, one re-encode past it ====
  {
    Harness h;
    h.mb.load(manifest(kX10, kHold));
    h.append(101);  // x = 0..100, window [90, 100]
    h.mb.setViewportInput(R"({"op":"pan","dx":-5})");  // hold at [40, 50]
    const auto v = h.version();
    auto r = h.mb.setViewportInput(R"({"op":"zoom","factor":4,"anchor":0})");
    check(r.ok() && near(h.view().x0, 40) && near(h.view().x1, 42.5) && h.version() == v,
          "F: zoom x4 anchored left: [40, 42.5], no re-encode");
    r = h.mb.setViewportInput(R"({"op":"zoom","factor":4,"anchor":0})");
    check(r.ok() && h.version() != v && near(h.view().ref0, 40) &&
              near(h.view().ref1, 40.625) && near(h.view().transform.sx, 1.0, 1e-6),
          "F: zoom x16 total passes kFitMaxRatio: one re-encode, re-anchored, "
          "identity transform");
    r = h.mb.setViewportInput(R"({"op":"zoom","factor":0})");
    check(!r.ok() && has(r.message, "factor"), "F: zoom factor 0 refused [" + r.message + "]");
    r = h.mb.setViewportInput(R"({"op":"zoom","factor":2,"anchor":1.5})");
    check(!r.ok() && has(r.message, "anchor"), "F: anchor outside [0,1] refused");
  }

  // ===== G. the view transform is exact (Manifest level) ===================
  {
    Harness h;
    h.mb.load(manifest(kX10, kHold));
    h.append(41);
    h.mb.setViewportInput(R"({"op":"pan","dx":-1.3})");
    h.mb.setViewportInput(R"({"op":"zoom","factor":1.7,"anchor":0.3})");
    const dc::ViewState& v = h.view();
    const dc::Transform* t = h.itemTransform();
    const auto bytes = h.bytes();
    dc::LinearScale want(dc::Domain{v.x0, v.x1, false}, dc::Range{0.0, 1.0});
    bool all = !bytes.empty() && t;
    const std::size_t n = bytes.size() / 8;
    for (std::size_t i = 0; i < n && all; ++i) {
      float e;
      std::memcpy(&e, bytes.data() + i * 8, 4);
      const double got = static_cast<double>(t->params.sx) * e + t->params.tx;
      if (std::fabs(got - want.map(static_cast<double>(i))) > 1e-4) all = false;
    }
    check(all && n == 41, "G: every row's encoded x through the draw item's transform "
                          "lands where a scale over the window maps it (1e-4)");
  }

  // ===== H. fit.visibleX@1 fits the view window ==========================
  {
    Harness h;
    h.mb.load(manifest(kXAuto, ""));
    h.append(50);  // y = 100 + x
    auto r = h.mb.setViewportInput(R"({"op":"zoom","factor":5,"anchor":0})");
    const dc::FitState* f = h.mb.manifest()->fit("sy");
    // Window [0, 9.8]: y over the rows inside it is [100, 109].
    check(r.ok() && f && near(f->lo, 100) && near(f->hi, 109),
          "H: fit.visibleX@1 fits Y to the rows inside the view window [100, 109] (got " +
              (f ? std::to_string(f->lo) + ", " + std::to_string(f->hi) : "none") + ")");
  }

  // ===== I. a v0 manifest pans; refusals ====================================
  {
    Harness h;
    h.mb.load(manifest(kXAuto, ""));
    h.append(20);
    check(!h.view().active && !h.scene.getTransform(h.mb.transformId()),
          "I: no follow, no input: the view is the X domain and no base transform exists");
    const auto v = h.version();
    const auto b = h.bytes();
    auto r = h.mb.setViewportInput(R"({"op":"pan","dx":0.25})");
    const dc::Transform* bt = h.scene.getTransform(h.mb.transformId());
    check(r.ok() && h.view().active && near(h.view().x0, 0) && h.version() == v &&
              h.bytes() == b,
          "I: a pan on a v0 manifest is clamped at the newest row (the window is all "
          "data) and re-encodes nothing");
    r = h.mb.setViewportInput(R"({"op":"zoom","factor":2,"anchor":1})");
    r = h.mb.setViewportInput(R"({"op":"pan","dx":-0.5})");
    bt = h.scene.getTransform(h.mb.transformId());
    const dc::DrawItem* di = h.scene.getDrawItem(h.mb.drawItemIds()[0]);
    check(r.ok() && near(h.view().x0, 4.75) && near(h.view().x1, 14.25) && bt &&
              di && (di->transformId == h.mb.transformId() ||
                     di->transformId == h.mb.fitTransformId("sy")),
          "I: zoom + pan: [4.75, 14.25], carried by a manifest transform");
    for (const char* bad : {R"({"op":"spin"})", R"({"op":"pan"})",
                            R"({"op":"pan","dx":1,"dy":2})", R"({"op":"pan","dx":"1"})",
                            R"([1])", R"({"op":"pan","dx":1,"dx":2})"}) {
      r = h.mb.setViewportInput(std::string(bad));
      check(!r.ok(), std::string("I: refused ") + bad + " [" + r.message + "]");
    }
    r = h.mb.setViewportInput(R"({"op":"reset"})");
    check(r.ok() && !h.view().active, "I: reset: the view is the X domain again");
    const dc::Transform* after = h.scene.getTransform(h.mb.transformId());
    check(after && near(after->params.sx, 1, 1e-6) && near(after->params.tx, 0, 1e-6),
          "I: ...and the base transform is back to the identity");
    dc::Scene s2;
    dc::ResourceRegistry r2;
    dc::CommandProcessor cp2{s2, r2};
    dc::CpuBufferStore st2;
    dc::ManifestSceneBinding empty{cp2, s2, st2};
    r = empty.setViewportInput(R"({"op":"reset"})");
    check(!r.ok() && has(r.message, "no manifest"), "I: no manifest loaded is refused");
  }

  // ===== J. a view needs one continuous X scale on every mark =============
  {
    dc::Manifest m;
    const std::string twoScales = R"({"version":"dc-manifest/1","id":"t",
"data":{"sources":[{"id":"d","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"scales":[{"id":"sx","type":"linear","domain":[0,10],"range":"width"},
  {"id":"sx2","type":"linear","domain":[0,5],"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"y"}}},
  {"id":"q","type":"point","from":"d",
  "encoding":{"x":{"scale":"sx2","field":"x"},"y":{"scale":"sy","field":"y"}}}],
"fit":[{"type":"fit.visibleX@1","scale":"sy"}])";
    auto r = m.load(twoScales + kLive + "}");
    check(!r.ok() && has(r.message, "follow.live@1") && has(r.message, "sx2") &&
              has(r.message, "DC-L-1698"),
          "J: follow over two X scales is refused naming both [" + r.message + "]");
    Harness h;
    r = h.mb.load(twoScales + "}");
    check(r.ok(), "J: without follow it loads [" + r.message + "]");
    h.append(5);
    r = h.mb.setViewportInput(R"({"op":"pan","dx":0.1})");
    check(!r.ok() && has(r.message, "sx2"),
          "J: ...and a pan is refused naming why [" + r.message + "]");
    const std::string constantX = R"({"version":"dc-manifest/1","id":"t",
"data":{"sources":[{"id":"d","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"scales":[{"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"value":0.5},"y":{"scale":"sy","field":"y"}}}],
"fit":[{"type":"fit.visibleX@1","scale":"sy"}])";
    r = m.load(constantX + kLive + "}");
    check(!r.ok() && has(r.message, "constant x"),
          "J: follow over a constant-x mark is refused by name [" + r.message + "]");
    r = m.load(manifest(kX10, kLive));
    check(r.ok(), "J: the single-scale manifest loads with follow [" + r.message + "]");
  }

  // ===== K. composition with layout.pane@1 =================================
  {
    Harness h;
    auto r = h.mb.load(manifest(kX10, R"(,"layout":{"type":"pane"})" + kHold));
    check(r.ok(), "K: layout.pane@1 + follow load [" + r.message + "]");
    h.mb.setSurfaceSize(800, 600);
    h.append(21);
    h.mb.setViewportInput(R"({"op":"pan","dx":-0.5})");
    const dc::Transform* base = h.scene.getTransform(h.mb.transformId());
    const dc::Transform* fit = h.scene.getTransform(h.mb.fitTransformId("sy"));
    const dc::TransformParams L = dc::plotBoxTransform(h.mb.plotBox());
    const dc::TransformParams& V = h.view().transform;
    check(base && near(base->params.sx, L.sx * V.sx, 1e-6) &&
              near(base->params.tx, L.sx * V.tx + L.tx, 1e-6) &&
              near(base->params.sy, L.sy, 1e-6),
          "K: the base transform is L∘V");
    check(fit && near(fit->params.sx, base->params.sx, 1e-6) &&
              near(fit->params.tx, base->params.tx, 1e-6),
          "K: the fit transform carries the same x half");
  }

  // ===== L. independent-review fixes =======================================
  {
    // L1: a reset after the X reference re-anchored must not leave the marks
    // drawn against that reference: rows land where the scale's own domain
    // puts them. (fit.fixed@1, so no y re-anchor masks it.)
    Harness h;
    auto r = h.mb.load(manifest(kX10, "", R"({"type":"fit.fixed@1","scale":"sy","min":0,"max":200})"));
    h.append(50);
    h.mb.setViewportInput(R"({"op":"zoom","factor":10,"anchor":0})");  // re-anchors to [0,1]
    r = h.mb.setViewportInput(R"({"op":"reset"})");
    const dc::Transform* t = h.itemTransform();
    const auto bytes = h.bytes();
    float e5 = 0;
    if (bytes.size() >= 6 * 8) std::memcpy(&e5, bytes.data() + 5 * 8, 4);
    const double shown = t ? static_cast<double>(t->params.sx) * e5 + t->params.tx : e5;
    check(r.ok() && near(shown, 0.5, 1e-5),
          "L1: after a re-anchoring zoom and a reset, row x=5 is shown at 0.5 on "
          "domain [0,10] (got " + std::to_string(shown) + ")");

    // L2: an append to a SMALLER source re-pins follow.live@1.
    const std::string two = R"({"version":"dc-manifest/1","id":"t",
"data":{"sources":[{"id":"d","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}},
  {"id":"e","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"scales":[)" + kX10 + R"(,{"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"y"}}},
  {"id":"q","type":"point","from":"e",
  "encoding":{"x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"y"}}}],
"fit":[{"type":"fit.fixed@1","scale":"sy","min":0,"max":200}])" + kLive + "}";
    Harness g;
    r = g.mb.load(two);
    check(r.ok(), "L2: two sources + follow.live@1 load [" + r.message + "]");
    g.append(50);  // d: x 0..49
    g.mb.ingestColumns("e", {{"x", {0, 1}}, {"y", {1, 2}}});
    g.mb.setViewportInput(R"({"op":"pan","dx":-2})");
    check(!g.view().following, "L2: a pan back stops following");
    r = g.mb.ingestColumns("e", {{"x", {60}}, {"y", {3}}});
    check(r.ok() && g.view().following && near(g.view().x1, 60) && near(g.view().x0, 50),
          "L2: an append to the smaller source re-pins to [50, 60]");

    // L3: no-op and rightward pans at the newest edge keep following.
    g.mb.setViewportInput(R"({"op":"pan","dx":0})");
    check(g.view().following, "L3: a pan of 0 (a click) keeps following");
    g.mb.setViewportInput(R"({"op":"pan","dx":1})");
    check(g.view().following && near(g.view().x1, 60),
          "L3: a rightward pan while pinned keeps following");

    // L4: liveness flows through a transform.
    dc::InstructionRegistry reg = dc::InstructionRegistry::withBuiltins();
    reg.add(liveSourceUnit());
    const std::string derived = R"({"version":"dc-manifest/1","id":"live",
"data":{"sources":[{"id":"bars","type":"testLive"}]},
"transforms":[{"id":"pos","in":"bars","op":"filter","filter":{"expr":"y > 0"}}],
"scales":[)" + kX10 + R"(,{"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"p","type":"point","from":"pos",
  "encoding":{"x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"y"}}}],
"fit":[{"type":"fit.visibleX@1","scale":"sy"}]})";
    dc::Manifest m;
    r = m.load(derived, reg);
    check(!r.ok() && has(r.message, "follow.*") && has(r.message, "'pos'"),
          "L4: a mark drawing from a transform of a live source needs follow.* [" +
              r.message + "]");
  }

  // ===== M. the STREAM SCHEMA says a stream is live (ENC-1695) ==============
  {
    auto schema = [](bool live) {
      return std::string(R"({"name":"bars","kind":"ohlc-bars",
"fields":[{"name":"o","dtype":"STREAM_FIELD_DTYPE_FLOAT32"}],
"timeBasis":{"baseMs":"0","periodMs":"60000","epochKnown":true},
"retentionRecords":1000,"live":)") + (live ? "true" : "false") + R"(,"bufferId":7})";
    };
    auto view = [](const std::string& follow) {
      return R"({"version":"dc-manifest/1","id":"s",
"data":{"sources":[{"id":"bars","type":"stream","consume":"append","stream":"bars","fields":["o"]}]},
"scales":[)" + kX10 + R"(,{"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"p","type":"point","from":"bars",
  "encoding":{"x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"o"}}}],
"fit":[{"type":"fit.visibleX@1","scale":"sy"}])" + follow + "}";
    };
    Harness a;
    auto r = a.mb.registerStreamSchema(schema(true));
    check(r.ok(), "M: a live schema registers [" + r.message + "]");
    r = a.mb.load(view(""));
    check(!r.ok() && has(r.message, "follow.*") && has(r.message, "follow.live@1") &&
              has(r.message, "follow.holdOnPan@1") && has(r.message, "live"),
          "M: schema first: a manifest on the live stream without follow.* fails "
          "naming follow.* [" + r.message + "]");
    r = a.mb.load(view(kHold));
    check(r.ok(), "M: ...and loads with follow.holdOnPan@1 [" + r.message + "]");
    Harness b;
    r = b.mb.load(view(""));
    check(r.ok(), "M: manifest first, no schema yet: loads [" + r.message + "]");
    r = b.mb.registerStreamSchema(schema(true));
    check(!r.ok() && has(r.message, "follow.*"),
          "M: ...the live schema arriving second is refused naming follow.* [" +
              r.message + "]");
    r = b.mb.registerStreamSchema(schema(false));
    check(r.ok(), "M: a NON-live schema needs no follow policy [" + r.message + "]");
  }

  std::printf("=== ENC-1698 Results: %d passed, %d failed ===\n", g_pass, g_fail);
  return g_fail == 0 ? 0 : 1;
}
