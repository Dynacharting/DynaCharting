// ENC-1830 — a manifest mark.point view whose rows are rewritten redraws them.
//
// DawnPointsBackend used to upload a geometry's vertex buffer ONCE and cache it by
// geometry id forever: unlike line2d / lineAA / the instanced backends it never
// compared CpuBufferStore::getCpuDataVersion, so a mark.point whose rows changed
// in place (a latestPerBucket rewrite, a keyed per-key merge, a play.frames@1
// frame change) kept drawing its first bytes. Found proving ENC-1795 in Chrome:
// the render store's bytes and version changed between frames 20 and 80 while the
// canvas showed identical points. The fix mirrors DawnLine2dBackend (ENC-569).
//
// What it proves, through the real path a browser frame takes
// (ManifestSceneBinding -> render store -> DawnSceneRenderer -> readback):
//   A. A KEYED stream (ENC-1784) drawn as mark.point; a record with a higher
//      watermark rewrites one row IN PLACE (same row count, same buffer, new
//      bytes, new version). The SAME renderer, rendering again, must produce
//      exactly the frame a COLD renderer (fresh device, empty caches) draws from
//      the same scene. Before the fix it reproduced frame 1 instead.
//   B. Known answer: the rewritten key's point leaves its old row and lands on
//      the row its new value maps to (row = (1 + clipY)/2 * H, DC-L05), in the
//      direction the value moved; the two keys not rewritten stay put.
//   C. Negative control (the check can fail): frame 1 and the cold redraw differ,
//      so "redraw equals cold" is not satisfied by two identical frames.
//
// No adapter, or Dawn's Null backend (it accepts every command and draws
// nothing — ENC-1432), is exit 3, never a pass.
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

// A dot chart: x by key step (steps 0,1,2 -> clip x -0.5, 0, +0.5), y by v under
// a fixed 0..20 fit onto clip [-1, 1]. Literal clip ranges, so the expected
// pixels follow from the data alone.
const char* kManifest = R"({"version":"dc-manifest/1","id":"dots",
"data":{"sources":[{"id":"d","type":"stream","stream":"s1","keys":["t"],"fields":["v"],
  "consume":"latestPerBucket","keyForm":{"t":"compact"}}]},
"scales":[{"id":"sx","type":"linear","domain":[-1,3],"range":[-1,1]},
  {"id":"sy","type":"linear","range":[-1,1]}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"scale":"sx","field":"t"},"y":{"scale":"sy","field":"v"}}}],
"fit":[{"type":"fit.fixed@1","scale":"sy","min":0,"max":20}]})";

struct Rec {
  std::int64_t t;
  float v;
  std::int64_t wm;
};
bool live(Host& h, const std::vector<Rec>& rs) {
  Bytes p;
  for (const auto& r : rs) {
    p.i64(r.t);
    p.f32(r.v);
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

using Frame = std::vector<std::uint8_t>;  // W*H RGBA, top-down readback

Frame grab(dc::DawnSceneRenderer& r, Host& h) {
  r.render(h.scene, h.store, W, H);
  Frame f(static_cast<std::size_t>(W) * H * 4);
  std::uint32_t w = 0, hh = 0;
  if (!r.device().readFramebufferRGBA(f.data(), f.size(), &w, &hh) ||
      w != static_cast<std::uint32_t>(W) || hh != static_cast<std::uint32_t>(H))
    f.clear();
  return f;
}

bool litAt(const Frame& f, int x, int y) {
  if (x < 0 || y < 0 || x >= W || y >= H) return false;
  const std::uint8_t* p = &f[(static_cast<std::size_t>(y) * W + x) * 4];
  return p[0] > 80 || p[1] > 80 || p[2] > 80;
}

// The lit rows in columns [x0, x1] (a 1px point may land a pixel either side).
std::vector<int> litRows(const Frame& f, int x0, int x1) {
  std::vector<int> rows;
  for (int y = 0; y < H; ++y)
    for (int x = x0; x <= x1; ++x)
      if (litAt(f, x, y)) {
        rows.push_back(y);
        break;
      }
  return rows;
}

std::size_t litCount(const Frame& f) {
  std::size_t n = 0;
  for (int y = 0; y < H; ++y)
    for (int x = 0; x < W; ++x) n += litAt(f, x, y) ? 1 : 0;
  return n;
}

std::string litStr(const Frame& f) {
  std::string s;
  for (int y = 0; y < H; ++y)
    for (int x = 0; x < W; ++x)
      if (litAt(f, x, y)) s += "(" + std::to_string(x) + "," + std::to_string(y) + ")";
  return s;
}

std::string rowsStr(const std::vector<int>& r) {
  std::string s = "[";
  for (std::size_t i = 0; i < r.size(); ++i) s += (i ? "," : "") + std::to_string(r[i]);
  return s + "]";
}

}  // namespace

int main() {
  std::printf("=== ENC-1830 points@1 redraws a rewritten mark.point ===\n");

  auto warm = std::make_unique<dc::DawnSceneRenderer>();
  if (!warm->init()) {
    std::fprintf(stderr, "CANNOT RUN: no Dawn adapter: %s\n", warm->errorMessage().c_str());
    return 3;
  }
  const std::string backend = warm->device().backendName();
  std::printf("Dawn backend=%s adapter=\"%s\"\n", backend.c_str(),
              warm->device().adapterName().c_str());
  if (backend.empty() || backend == "Null" || backend == "null") {
    std::fprintf(stderr, "CANNOT RUN: Dawn fell back to its Null backend (draws nothing)\n");
    return 3;
  }

  Host h;
  check(h.mb.registerStreamSchema(kSchema).ok(), "keyed schema registers");
  const auto lr = h.mb.load(kManifest);
  check(lr.ok(), "mark.point manifest loads [" + lr.message + "]");
  check(h.mb.setSurfaceSize(W, H).ok(), "surface size set");

  // Three keys at steps 0,1,2 -> clip x -0.5, 0, +0.5. The middle one is the probe.
  check(live(h, {{1000, 4.f, 1}, {1010, 5.f, 1}, {1020, 4.f, 1}}), "frame 1 rows land");
  const auto* p = h.mb.manifest() ? h.mb.manifest()->compiledMark("p") : nullptr;
  check(p && p->pipeline == "points@1", "the mark draws on points@1");
  const dc::Id vbuf = p ? p->result.geometry.vertexBufferId : 0;
  const auto bytes1 = h.store.getCpuDataSize(vbuf);
  const auto ver1 = h.store.getCpuDataVersion(vbuf);

  const Frame f1 = grab(*warm, h);
  check(!f1.empty(), "frame 1 read back");
  const int mid0 = W / 2 - 2, mid1 = W / 2 + 1;
  const auto rows1 = litRows(f1, mid0, mid1);
  std::printf("  frame 1: lit=%zu middle-column rows=%s %s\n", litCount(f1),
              rowsStr(rows1).c_str(), litStr(f1).c_str());
  check(rows1.size() == 1, "frame 1: exactly one point in the middle column");

  // Rewrite the middle key in place: a higher watermark wins (ENC-1784).
  check(live(h, {{1010, 15.f, 2}}), "the rewrite lands");
  check(h.mb.rowCount("d") == 3, "still three rows (a rewrite, not an append)");
  const auto bytes2 = h.store.getCpuDataSize(vbuf);
  const auto ver2 = h.store.getCpuDataVersion(vbuf);
  check(bytes2 == bytes1 && ver2 != ver1,
        "the render store rewrote the same-size buffer (version " + std::to_string(ver1) +
            " -> " + std::to_string(ver2) + ")");

  const Frame f2 = grab(*warm, h);  // the SAME renderer: its caches are warm
  auto cold = std::make_unique<dc::DawnSceneRenderer>();
  check(cold->init(), "cold renderer comes up");
  const Frame fc = grab(*cold, h);  // fresh device, nothing cached

  const auto rows2 = litRows(f2, mid0, mid1);
  const auto rowsC = litRows(fc, mid0, mid1);
  std::printf("  redraw : lit=%zu middle-column rows=%s %s\n", litCount(f2),
              rowsStr(rows2).c_str(), litStr(f2).c_str());
  std::printf("  cold   : lit=%zu middle-column rows=%s\n", litCount(fc), rowsStr(rowsC).c_str());

  // C. The check can fail: the cold draw of the new data is not frame 1.
  check(!fc.empty() && fc != f1, "CONTROL: the new data draws differently from frame 1");

  // A. Acceptance.
  check(!f2.empty() && f2 == fc,
        "ACCEPTANCE: the warm renderer's redraw equals a cold renderer's draw");
  check(f2 != f1, "ACCEPTANCE: the redraw is not frame 1 again");

  // B. Known answer. v 5 -> 15 under 0..20: clip y -0.5 -> +0.5; readback row =
  // (1 + clipY)/2 * H (DC-L05), so the point moves DOWN the readback by H/2.
  if (rows1.size() == 1 && rows2.size() == 1) {
    const int expect1 = H / 4, expect2 = 3 * H / 4;
    check(rows1[0] >= expect1 - 2 && rows1[0] <= expect1 + 1,
          "frame 1 middle point at readback row ~" + std::to_string(expect1) + " (got " +
              std::to_string(rows1[0]) + ")");
    check(rows2[0] >= expect2 - 2 && rows2[0] <= expect2 + 1,
          "redraw middle point at readback row ~" + std::to_string(expect2) + " (got " +
              std::to_string(rows2[0]) + ")");
  } else {
    check(false, "known answer: one point in the middle column on both frames");
  }
  // The keys not rewritten are drawn identically (outside the middle columns).
  bool othersSame = !f1.empty() && !f2.empty();
  for (int y = 0; othersSame && y < H; ++y)
    for (int x = 0; x < W; ++x)
      if ((x < mid0 || x > mid1) && litAt(f1, x, y) != litAt(f2, x, y)) {
        othersSame = false;
        break;
      }
  check(othersSame, "the two keys not rewritten stay where they were");

  std::printf("=== ENC-1830: %s ===\n", g_fail ? "FAILED" : "all passed");
  return g_fail ? 1 : 0;
}
