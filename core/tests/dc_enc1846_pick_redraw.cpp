// ENC-1846 — the Dawn pick pass hit-tests a mark's CURRENT rows, not its first.
//
// DawnPickBackend::ensureGeoBuffers cached each geometry's pick buffers by
// geometry id forever and never compared CpuBufferStore::getCpuDataVersion — the
// bug ENC-569 fixed in the line2d / triSolid / triGradient backends and ENC-1830
// fixed in DawnPointsBackend. So a mark whose rows were rewritten in place (a
// latestPerBucket rewrite, a keyed per-key merge, a play.frames@1 frame change)
// was DRAWN at its new position and PICKED at its first one. The fix mirrors
// DawnLine2dBackend: pick buffers are stamped with the versions they were built
// from and rebuilt on a bump.
//
// What it proves:
//   A. Through the real manifest path (ManifestSceneBinding -> render store ->
//      DawnSceneRenderer::renderPick): a KEYED mark.rect (instancedRect@1 — the
//      instanced pick path, with its per-instance second pass) is picked once
//      (warming the cache), then one key is rewritten in place by a higher
//      watermark (ENC-1784): same row count, same buffer size, new bytes, new
//      version. The SAME renderer must then hit at the new position and miss at
//      the old one, and agree with a cold renderer and with what the visible
//      pass draws. ENC-1858: the hit is the mark's FULL id (0x70000000+, past
//      the pick pixel's 24 bits) and the hit ROW's instance index, and the
//      GeometryClicked event carries that id.
//   B. The flat pick path (triSolid@1 / line2d@1 / points@1 share it): a triSolid
//      draw item's vertex buffer is rewritten in place in the store; the warm
//      pick must hit the new triangle and miss the old one.
//   C. The instanced path's per-instance index pass (ENC-628) on a small-id
//      instancedRect@1 rewritten in place: the hit resolves to the moved
//      instance at its new position, and the unmoved one keeps its index.
//   Controls (the check can fail): before the rewrite the old position hits and
//   the new one misses, so "hit new / miss old" is not true of both frames.
//
// No adapter, or Dawn's Null backend (accepts every command, draws nothing —
// ENC-1432), is exit 3, never a pass.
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

constexpr int W = 96;
constexpr int H = 96;

// Clip -> readback pixel. Row = (1 + clipY)/2 * H (DC-L05: higher clip y lands at
// a LARGER readback row); the pick pass uses the same convention as the visible.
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

// One KEYED stream: key t (int64, compact 1000 + 10n); fields x0,x1,y0,y1 (f32)
// are the rect's corners in clip units.
const char* kSchema = R"JSON({"name":"s1","fields":[
  {"name":"x0","dtype":"STREAM_FIELD_DTYPE_FLOAT32"},{"name":"x1","dtype":"STREAM_FIELD_DTYPE_FLOAT32"},
  {"name":"y0","dtype":"STREAM_FIELD_DTYPE_FLOAT32"},{"name":"y1","dtype":"STREAM_FIELD_DTYPE_FLOAT32"}],
 "live":false,"bufferId":7,"recordLayout":"STREAM_RECORD_LAYOUT_KEYED",
 "keys":[{"name":"t","dtype":"STREAM_KEY_DTYPE_INT64","kind":"STREAM_KEY_KIND_ORDERED",
   "encoding":{"compact":{"base":{"int64Value":"1000"},"step":{"int64Value":"10"},
     "countDtype":"STREAM_KEY_COUNT_DTYPE_INT32"}}}]})JSON";

// One mark.rect, identity scales (x literal [-1,1] -> [-1,1]; y fixed -1..1 onto
// [-1,1]), so every expected pixel follows from the data alone.
const char* kManifest = R"({"version":"dc-manifest/1","id":"boxes",
"data":{"sources":[{"id":"d","type":"stream","stream":"s1","keys":["t"],
  "fields":["x0","x1","y0","y1"],"consume":"latestPerBucket","keyForm":{"t":"compact"}}]},
"scales":[{"id":"sx","type":"linear","domain":[-1,1],"range":[-1,1]},
  {"id":"sy","type":"linear","range":[-1,1]}],
"marks":[{"id":"r","type":"rect","from":"d",
  "encoding":{"x":{"scale":"sx","field":"x0"},"x2":{"scale":"sx","field":"x1"},
              "y":{"scale":"sy","field":"y0"},"y2":{"scale":"sy","field":"y1"}}}],
"fit":[{"type":"fit.fixed@1","scale":"sy","min":-1,"max":1}]})";

struct Rec {
  std::int64_t t;
  float x0, x1, y0, y1;
  std::int64_t wm;
};
bool live(Host& h, const std::vector<Rec>& rs) {
  Bytes p;
  for (const auto& r : rs) {
    p.i64(r.t);
    p.f32(r.x0);
    p.f32(r.x1);
    p.f32(r.y0);
    p.f32(r.y1);
    p.i64(r.wm);
  }
  Bytes f;
  f.u(1, 1);
  f.u(7, 4);
  f.u(0, 4);
  f.u(p.b.size(), 4);
  f.b.insert(f.b.end(), p.b.begin(), p.b.end());
  return h.mb.ingestFrame(f.b.data(), f.b.size()).result.ok();
}

bool litAt(dc::DawnSceneRenderer& r, const dc::Scene& s, dc::CpuBufferStore& st,
           int x, int y) {
  r.render(s, st, W, H);
  std::vector<std::uint8_t> f(static_cast<std::size_t>(W) * H * 4);
  std::uint32_t w = 0, hh = 0;
  if (!r.device().readFramebufferRGBA(f.data(), f.size(), &w, &hh)) return false;
  const std::uint8_t* p = &f[(static_cast<std::size_t>(y) * W + x) * 4];
  return p[0] > 80 || p[1] > 80 || p[2] > 80;
}

std::string pr(const dc::DawnPickResult& r) {
  return "id=" + std::to_string(r.drawItemId) + " instance=" +
         std::to_string(r.instanceIndex);
}

std::unique_ptr<dc::DawnSceneRenderer> makeRenderer(int& rc) {
  auto r = std::make_unique<dc::DawnSceneRenderer>();
  if (!r->init()) {
    std::fprintf(stderr, "CANNOT RUN: no Dawn adapter: %s\n", r->errorMessage().c_str());
    rc = 3;
    return nullptr;
  }
  const std::string backend = r->device().backendName();
  if (backend.empty() || backend == "Null" || backend == "null") {
    std::fprintf(stderr, "CANNOT RUN: Dawn fell back to its Null backend (draws nothing)\n");
    rc = 3;
    return nullptr;
  }
  return r;
}

// A. The manifest mark.rect, instanced pick path.
void partA(dc::DawnSceneRenderer& warm) {
  std::printf("-- A: keyed mark.rect (instancedRect@1) rewritten in place --\n");
  Host h;
  check(h.mb.registerStreamSchema(kSchema).ok(), "keyed schema registers");
  const auto lr = h.mb.load(kManifest);
  check(lr.ok(), "mark.rect manifest loads [" + lr.message + "]");
  check(h.mb.setSurfaceSize(W, H).ok(), "surface size set");

  // Key 1000 (row 0): low-left box. Key 1010 (row 1): high-right box, never moves.
  check(live(h, {{1000, -0.8f, -0.4f, -0.8f, -0.4f, 1}, {1010, 0.4f, 0.8f, 0.4f, 0.8f, 1}}),
        "frame 1 rows land");
  const auto* m = h.mb.manifest() ? h.mb.manifest()->compiledMark("r") : nullptr;
  check(m && m->pipeline == "instancedRect@1", "the mark draws on instancedRect@1");
  if (!m) return;
  // A manifest's ids start at ManifestSceneBinding::kIdBase (0x70000000), past
  // the 24 bits a pick pixel holds. ENC-1858: the pick still returns the FULL id
  // (it encodes the item's ordinal in the pass and maps it back), so the
  // per-instance pass runs and names the hit ROW, and GeometryClicked carries the
  // mark's real id. Before ENC-1858 this decoded 0x70000011 as 17, instance -1.
  const dc::Id diId = m->result.drawItem.id;
  const dc::Id pickId = diId;
  std::printf("  mark draw item id=0x%llx\n", static_cast<unsigned long long>(diId));
  check(diId > 0xFFFFFFu, "the mark's id does not fit 24 bits (the case under test)");
  const dc::Id vbuf = m->result.geometry.vertexBufferId;
  const int px = col(-0.6f), oldY = row(-0.6f), newY = row(0.6f);
  const int stayX = col(0.6f), stayY = row(0.6f);

  // Warm the pick cache on frame 1 — the bug needs a cached first frame.
  dc::EventBus bus;
  dc::Id clicked = 0;
  int clicks = 0;
  bus.subscribe(dc::EventType::GeometryClicked, [&](const dc::EventData& e) {
    clicked = e.targetId;
    ++clicks;
  });
  const auto o1 = warm.renderPick(h.scene, h.store, W, H, px, oldY, &bus);
  const auto n1 = warm.renderPick(h.scene, h.store, W, H, px, newY);
  std::printf("  frame 1: old pos %s, new pos %s\n", pr(o1).c_str(), pr(n1).c_str());
  check(pickId != 0 && o1.drawItemId == pickId,
        "CONTROL: frame 1 hits the mark at the OLD position");
  check(o1.instanceIndex == 0, "ENC-1858: the hit names row 0 (key 1000) [" + pr(o1) + "]");
  check(clicks == 1 && clicked == diId,
        "ENC-1858: GeometryClicked carries the mark's full id (got " + std::to_string(clicked) +
            ")");
  check(n1.drawItemId == 0, "CONTROL: frame 1 misses at the NEW position");

  const auto bytes1 = h.store.getCpuDataSize(vbuf);
  const auto ver1 = h.store.getCpuDataVersion(vbuf);
  // Rewrite key 1000 in place: the box moves straight up. Higher watermark wins.
  check(live(h, {{1000, -0.8f, -0.4f, 0.4f, 0.8f, 2}}), "the rewrite lands");
  check(h.mb.rowCount("d") == 2, "still two rows (a rewrite, not an append)");
  const auto bytes2 = h.store.getCpuDataSize(vbuf);
  const auto ver2 = h.store.getCpuDataVersion(vbuf);
  check(bytes2 == bytes1 && ver2 != ver1,
        "the render store rewrote the same-size buffer (version " + std::to_string(ver1) +
            " -> " + std::to_string(ver2) + ")");

  // The screen shows the new rows (the visible backend already re-uploads).
  check(litAt(warm, h.scene, h.store, px, newY) && !litAt(warm, h.scene, h.store, px, oldY),
        "the visible pass draws the box at its NEW position only");

  const auto n2 = warm.renderPick(h.scene, h.store, W, H, px, newY);
  const auto o2 = warm.renderPick(h.scene, h.store, W, H, px, oldY);
  const auto s2 = warm.renderPick(h.scene, h.store, W, H, stayX, stayY);
  std::printf("  rewrite: new pos %s, old pos %s, unmoved row %s\n", pr(n2).c_str(),
              pr(o2).c_str(), pr(s2).c_str());
  check(n2.drawItemId == pickId && n2.instanceIndex == 0,
        "ACCEPTANCE: the warm pick HITS the mark's row 0 at the new position");
  check(o2.drawItemId == 0 && o2.instanceIndex == -1,
        "ACCEPTANCE: the warm pick MISSES at the old position");
  check(s2.drawItemId == pickId && s2.instanceIndex == 1,
        "the unmoved row still picks, as row 1 (key 1010)");

  int rc = 0;
  auto cold = makeRenderer(rc);
  check(cold != nullptr, "cold renderer comes up");
  if (cold) {
    const auto nc = cold->renderPick(h.scene, h.store, W, H, px, newY);
    const auto oc = cold->renderPick(h.scene, h.store, W, H, px, oldY);
    check(nc.drawItemId == n2.drawItemId && nc.instanceIndex == n2.instanceIndex &&
              oc.drawItemId == o2.drawItemId,
          "the warm pick equals a cold renderer's pick (" + pr(nc) + " / " + pr(oc) + ")");
  }
}

// B. The flat pick path (triSolid@1; line2d@1 and points@1 share it).
void partB(dc::DawnSceneRenderer& warm) {
  std::printf("-- B: triSolid@1 vertex buffer rewritten in place (flat pick path) --\n");
  dc::Scene scene;
  dc::ResourceRegistry reg;
  dc::CommandProcessor cp{scene, reg};
  dc::CpuBufferStore store;
  bool ok = cp.applyJsonText(R"({"cmd":"createPane","id":1,"name":"P"})").ok &&
            cp.applyJsonText(R"({"cmd":"createLayer","id":2,"paneId":1})").ok &&
            cp.applyJsonText(R"({"cmd":"createDrawItem","id":5,"layerId":2})").ok &&
            cp.applyJsonText(R"({"cmd":"createBuffer","id":10,"byteLength":24})").ok;
  // A triangle in the LEFT half around clip (-0.5, 0).
  const float left[] = {-0.8f, -0.4f, -0.2f, -0.4f, -0.5f, 0.4f};
  store.setCpuData(10, left, sizeof(left));
  ok = ok &&
       cp.applyJsonText(
             R"({"cmd":"createGeometry","id":100,"vertexBufferId":10,"vertexCount":3,"format":"pos2_clip"})")
           .ok &&
       cp.applyJsonText(
             R"({"cmd":"bindDrawItem","drawItemId":5,"pipeline":"triSolid@1","geometryId":100})")
           .ok;
  check(ok, "triSolid scene builds");

  const int oldX = col(-0.5f), newX = col(0.5f), y = row(-0.1f);
  const auto o1 = warm.renderPick(scene, store, W, H, oldX, y);
  const auto n1 = warm.renderPick(scene, store, W, H, newX, y);
  check(o1.drawItemId == 5 && n1.drawItemId == 0,
        "CONTROL: frame 1 hits the left triangle and misses the right (" + pr(o1) + " / " +
            pr(n1) + ")");

  // Same size, new bytes: the triangle moves to the RIGHT half.
  const auto ver1 = store.getCpuDataVersion(10);
  const float right[] = {0.2f, -0.4f, 0.8f, -0.4f, 0.5f, 0.4f};
  store.setCpuData(10, right, sizeof(right));
  check(store.getCpuDataVersion(10) != ver1, "the store bumped the buffer's version");

  const auto n2 = warm.renderPick(scene, store, W, H, newX, y);
  const auto o2 = warm.renderPick(scene, store, W, H, oldX, y);
  std::printf("  rewrite: new pos %s, old pos %s\n", pr(n2).c_str(), pr(o2).c_str());
  check(n2.drawItemId == 5, "ACCEPTANCE: the warm flat pick HITS at the new position");
  check(o2.drawItemId == 0, "ACCEPTANCE: the warm flat pick MISSES at the old position");
}

// C. The instanced pick path's SECOND pass (per-instance index, ENC-628) on a
// small-id instancedRect@1 whose records are rewritten in place: the index pass
// reuses the id pass's buffers, so it must see the rewrite too.
void partC(dc::DawnSceneRenderer& warm) {
  std::printf("-- C: instancedRect@1 records rewritten in place (instance index) --\n");
  dc::Scene scene;
  dc::ResourceRegistry reg;
  dc::CommandProcessor cp{scene, reg};
  dc::CpuBufferStore store;
  bool ok = cp.applyJsonText(R"({"cmd":"createPane","id":1,"name":"P"})").ok &&
            cp.applyJsonText(R"({"cmd":"createLayer","id":2,"paneId":1})").ok &&
            cp.applyJsonText(R"({"cmd":"createDrawItem","id":6,"layerId":2})").ok &&
            cp.applyJsonText(R"({"cmd":"createBuffer","id":20,"byteLength":32})").ok;
  // Instance 0 low-left, instance 1 high-right (rect4 = x0,y0,x1,y1).
  const float before[] = {-0.8f, -0.8f, -0.4f, -0.4f, 0.4f, 0.4f, 0.8f, 0.8f};
  store.setCpuData(20, before, sizeof(before));
  ok = ok &&
       cp.applyJsonText(
             R"({"cmd":"createGeometry","id":200,"vertexBufferId":20,"vertexCount":2,"format":"rect4"})")
           .ok &&
       cp.applyJsonText(
             R"({"cmd":"bindDrawItem","drawItemId":6,"pipeline":"instancedRect@1","geometryId":200})")
           .ok;
  check(ok, "instancedRect scene builds");

  const int px = col(-0.6f), oldY = row(-0.6f), newY = row(0.6f);
  const auto o1 = warm.renderPick(scene, store, W, H, px, oldY);
  const auto n1 = warm.renderPick(scene, store, W, H, px, newY);
  check(o1.drawItemId == 6 && o1.instanceIndex == 0 && n1.drawItemId == 0,
        "CONTROL: frame 1 hits instance 0 at the old position, misses the new (" + pr(o1) +
            " / " + pr(n1) + ")");

  // Instance 0 moves straight up; instance 1 is unchanged. Same size.
  const float after[] = {-0.8f, 0.4f, -0.4f, 0.8f, 0.4f, 0.4f, 0.8f, 0.8f};
  store.setCpuData(20, after, sizeof(after));
  const auto n2 = warm.renderPick(scene, store, W, H, px, newY);
  const auto o2 = warm.renderPick(scene, store, W, H, px, oldY);
  const auto s2 = warm.renderPick(scene, store, W, H, col(0.6f), row(0.6f));
  std::printf("  rewrite: new pos %s, old pos %s, unmoved %s\n", pr(n2).c_str(),
              pr(o2).c_str(), pr(s2).c_str());
  check(n2.drawItemId == 6 && n2.instanceIndex == 0,
        "ACCEPTANCE: the warm pick HITS instance 0 at its new position");
  check(o2.drawItemId == 0 && o2.instanceIndex == -1,
        "ACCEPTANCE: the warm pick MISSES at its old position");
  check(s2.drawItemId == 6 && s2.instanceIndex == 1, "the unmoved instance 1 still picks as 1");
}

}  // namespace

int main() {
  std::printf("=== ENC-1846 the Dawn pick pass sees a rewritten mark ===\n");
  int rc = 0;
  auto warm = makeRenderer(rc);
  if (!warm) return rc;
  std::printf("Dawn backend=%s adapter=\"%s\"\n", warm->device().backendName().c_str(),
              warm->device().adapterName().c_str());

  partA(*warm);
  partB(*warm);
  partC(*warm);

  std::printf("=== ENC-1846: %s ===\n", g_fail ? "FAILED" : "all passed");
  return g_fail ? 1 : 0;
}
