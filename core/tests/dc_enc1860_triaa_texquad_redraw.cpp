// ENC-1860 — triAA@1 and texturedQuad@1 redraw a vertex buffer rewritten in place.
//
// DawnTriAABackend and DawnTexturedQuadBackend uploaded a geometry's buffers ONCE
// and cached them by geometry id forever: unlike every other visible backend
// (ENC-558 / ENC-569 / ENC-1830) and the pick backend (ENC-1846) they never
// compared CpuBufferStore::getCpuDataVersion, so a draw item whose bytes were
// rewritten kept drawing its first bytes. Found by ENC-1846 (LIMITATIONS.md
// DC-L-1846 item 4). No manifest mark unit reaches either pipeline today, so the
// path proved here is the command path a recipe uses
// (CommandProcessor -> CpuBufferStore -> DawnSceneRenderer -> readback).
//
// Each part, on ONE warm renderer that has already drawn frame 1:
//   A. triAA@1: a triangle's vertex buffer (pos2_alpha) is rewritten in place,
//      same size, moving it from the left half to the right half.
//   B. texturedQuad@1, non-indexed: the pos2_uv4 instance record is rewritten in
//      place, moving the quad from the left half to the right half.
//   C. texturedQuad@1, D26 indexed gather: only the INDEX buffer is rewritten,
//      selecting the right-hand record instead of the left-hand one.
//   D. triAA@1, indexed: only the INDEX buffer is rewritten, drawing the
//      right-hand triangle instead of the left-hand one.
// and requires:
//   * ACCEPTANCE: the warm renderer's redraw equals a cold renderer's draw (fresh
//     device, empty caches) of the same scene, and is not frame 1 again;
//   * known answer: the lit pixels left the left half and landed in the right;
//   * CONTROL (the check can fail): the cold draw of the new bytes differs from
//     frame 1, so "redraw equals cold" is not two identical frames agreeing.
//
// No adapter, or Dawn's Null backend (it accepts every command and draws
// nothing — ENC-1432), is exit 3, never a pass.
//
// Headless: force lavapipe if no HW adapter:
//   VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.x86_64.json
#include "dc/commands/CommandProcessor.hpp"
#include "dc/gpu/DawnSceneRenderer.hpp"
#include "dc/gpu/DawnTexturedQuadBackend.hpp"
#include "dc/render/CpuBufferStore.hpp"
#include "dc/scene/ResourceRegistry.hpp"
#include "dc/scene/Scene.hpp"

#include <cstdint>
#include <cstdio>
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

// A 1x1 opaque white texture: every sampled texel is white, so the quad's
// pixels are its colour and its footprint is exactly its rect.
class WhiteTexture final : public dc::TextureSource {
 public:
  bool getTexturePixels(std::uint32_t id, const std::uint8_t** outData,
                        std::uint32_t* outW, std::uint32_t* outH,
                        dc::TextureFormat* outFmt) const override {
    if (id != 1) return false;
    *outData = px_;
    *outW = 1;
    *outH = 1;
    *outFmt = dc::TextureFormat::RGBA8;
    return true;
  }

 private:
  std::uint8_t px_[4] = {255, 255, 255, 255};
};

WhiteTexture g_tex;

struct Host {
  dc::Scene scene;
  dc::ResourceRegistry reg;
  dc::CommandProcessor cp{scene, reg};
  dc::CpuBufferStore store;
  bool cmd(const char* json) { return cp.applyJsonText(json).ok; }
};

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
  const std::uint8_t* p = &f[(static_cast<std::size_t>(y) * W + x) * 4];
  return p[0] > 80 || p[1] > 80 || p[2] > 80;
}

// Lit pixels in the left half and in the right half.
struct Halves {
  std::size_t left = 0, right = 0;
};
Halves halves(const Frame& f) {
  Halves s;
  if (f.empty()) return s;
  for (int y = 0; y < H; ++y)
    for (int x = 0; x < W; ++x)
      if (litAt(f, x, y)) (x < W / 2 ? s.left : s.right) += 1;
  return s;
}

std::unique_ptr<dc::DawnSceneRenderer> makeRenderer() {
  auto r = std::make_unique<dc::DawnSceneRenderer>(nullptr, &g_tex);
  if (!r->init()) return nullptr;
  return r;
}

// The shared acceptance: frame 1 drawn warm, the rewrite applied by `rewrite`,
// then the warm redraw against a cold renderer's draw.
template <typename Rewrite>
void prove(const char* name, dc::DawnSceneRenderer& warm, Host& h, dc::Id buf,
           Rewrite rewrite) {
  const Frame f1 = grab(warm, h);
  check(!f1.empty(), std::string(name) + ": frame 1 read back");
  const Halves h1 = halves(f1);
  std::printf("  frame 1: left=%zu right=%zu\n", h1.left, h1.right);
  check(h1.left > 0 && h1.right == 0, std::string(name) + ": frame 1 draws in the left half only");

  const auto size1 = h.store.getCpuDataSize(buf);
  const auto ver1 = h.store.getCpuDataVersion(buf);
  rewrite();
  check(h.store.getCpuDataSize(buf) == size1 && h.store.getCpuDataVersion(buf) != ver1,
        std::string(name) + ": the buffer was rewritten in place (same size, version " +
            std::to_string(ver1) + " -> " + std::to_string(h.store.getCpuDataVersion(buf)) +
            ")");

  const Frame f2 = grab(warm, h);  // the SAME renderer: its caches are warm
  auto cold = makeRenderer();
  check(cold != nullptr, std::string(name) + ": cold renderer comes up");
  const Frame fc = cold ? grab(*cold, h) : Frame{};
  const Halves h2 = halves(f2), hc = halves(fc);
  std::printf("  redraw : left=%zu right=%zu\n", h2.left, h2.right);
  std::printf("  cold   : left=%zu right=%zu\n", hc.left, hc.right);

  check(!fc.empty() && fc != f1,
        std::string(name) + ": CONTROL: the new bytes draw differently from frame 1");
  check(!f2.empty() && f2 == fc,
        std::string(name) + ": ACCEPTANCE: the warm redraw equals a cold renderer's draw");
  check(f2 != f1, std::string(name) + ": ACCEPTANCE: the redraw is not frame 1 again");
  check(h2.left == 0 && h2.right > 0,
        std::string(name) + ": known answer: the redraw draws in the right half only");
}

bool scaffold(Host& h, int diId) {
  return h.cmd(R"({"cmd":"createPane","id":1,"name":"P"})") &&
         h.cmd(R"({"cmd":"createLayer","id":2,"paneId":1})") &&
         h.cmd(("{\"cmd\":\"createDrawItem\",\"id\":" + std::to_string(diId) +
                ",\"layerId\":2}")
                   .c_str()) &&
         h.cmd(("{\"cmd\":\"setDrawItemColor\",\"drawItemId\":" + std::to_string(diId) +
                ",\"r\":1,\"g\":1,\"b\":1,\"a\":1}")
                   .c_str());
}

// A. triAA@1 vertex rewrite. Alpha 1 at every vertex: a solid triangle.
void partA(dc::DawnSceneRenderer& warm) {
  std::printf("-- A: triAA@1 vertex buffer rewritten in place --\n");
  Host h;
  bool ok = scaffold(h, 5) && h.cmd(R"({"cmd":"createBuffer","id":10,"byteLength":36})");
  const float left[] = {-0.8f, -0.5f, 1.f, -0.2f, -0.5f, 1.f, -0.5f, 0.5f, 1.f};
  h.store.setCpuData(10, left, sizeof(left));
  ok = ok &&
       h.cmd(R"({"cmd":"createGeometry","id":100,"vertexBufferId":10,"vertexCount":3,"format":"pos2_alpha"})") &&
       h.cmd(R"({"cmd":"bindDrawItem","drawItemId":5,"pipeline":"triAA@1","geometryId":100})");
  check(ok, "A: triAA scene builds");
  prove("A", warm, h, 10, [&] {
    const float right[] = {0.2f, -0.5f, 1.f, 0.8f, -0.5f, 1.f, 0.5f, 0.5f, 1.f};
    h.store.setCpuData(10, right, sizeof(right));
  });
}

// B. texturedQuad@1, non-indexed: the one pos2_uv4 instance record is rewritten.
void partB(dc::DawnSceneRenderer& warm) {
  std::printf("-- B: texturedQuad@1 instance record rewritten in place --\n");
  Host h;
  bool ok = scaffold(h, 6) && h.cmd(R"({"cmd":"createBuffer","id":20,"byteLength":16})");
  const float left[] = {-0.8f, -0.5f, -0.2f, 0.5f};
  h.store.setCpuData(20, left, sizeof(left));
  ok = ok &&
       h.cmd(R"({"cmd":"createGeometry","id":200,"vertexBufferId":20,"vertexCount":1,"format":"pos2_uv4"})") &&
       h.cmd(R"({"cmd":"bindDrawItem","drawItemId":6,"pipeline":"texturedQuad@1","geometryId":200})") &&
       h.cmd(R"({"cmd":"setDrawItemTexture","drawItemId":6,"textureId":1})");
  check(ok, "B: texturedQuad scene builds");
  prove("B", warm, h, 20, [&] {
    const float right[] = {0.2f, -0.5f, 0.8f, 0.5f};
    h.store.setCpuData(20, right, sizeof(right));
  });
}

// C. texturedQuad@1, D26 indexed gather: two records (left, right); the index
// buffer selects one. Only the INDEX buffer is rewritten.
void partC(dc::DawnSceneRenderer& warm) {
  std::printf("-- C: texturedQuad@1 index buffer rewritten in place (D26 gather) --\n");
  Host h;
  bool ok = scaffold(h, 7) && h.cmd(R"({"cmd":"createBuffer","id":30,"byteLength":32})") &&
            h.cmd(R"({"cmd":"createBuffer","id":31,"byteLength":4})");
  const float recs[] = {-0.8f, -0.5f, -0.2f, 0.5f, 0.2f, -0.5f, 0.8f, 0.5f};
  h.store.setCpuData(30, recs, sizeof(recs));
  const std::uint32_t pickLeft[] = {0};
  h.store.setCpuData(31, pickLeft, sizeof(pickLeft));
  ok = ok &&
       h.cmd(R"({"cmd":"createGeometry","id":300,"vertexBufferId":30,"vertexCount":2,"format":"pos2_uv4","indexBufferId":31,"indexCount":1})") &&
       h.cmd(R"({"cmd":"bindDrawItem","drawItemId":7,"pipeline":"texturedQuad@1","geometryId":300})") &&
       h.cmd(R"({"cmd":"setDrawItemTexture","drawItemId":7,"textureId":1})");
  check(ok, "C: indexed texturedQuad scene builds");
  prove("C", warm, h, 31, [&] {
    const std::uint32_t pickRight[] = {1};
    h.store.setCpuData(31, pickRight, sizeof(pickRight));
  });
}

// D. triAA@1, indexed: two triangles (left, right) in one vertex buffer; the
// index buffer draws one. Only the INDEX buffer is rewritten.
void partD(dc::DawnSceneRenderer& warm) {
  std::printf("-- D: triAA@1 index buffer rewritten in place --\n");
  Host h;
  bool ok = scaffold(h, 8) && h.cmd(R"({"cmd":"createBuffer","id":40,"byteLength":72})") &&
            h.cmd(R"({"cmd":"createBuffer","id":41,"byteLength":12})");
  const float tris[] = {-0.8f, -0.5f, 1.f, -0.2f, -0.5f, 1.f, -0.5f, 0.5f, 1.f,
                        0.2f,  -0.5f, 1.f, 0.8f,  -0.5f, 1.f, 0.5f,  0.5f, 1.f};
  h.store.setCpuData(40, tris, sizeof(tris));
  const std::uint32_t drawLeft[] = {0, 1, 2};
  h.store.setCpuData(41, drawLeft, sizeof(drawLeft));
  ok = ok &&
       h.cmd(R"({"cmd":"createGeometry","id":400,"vertexBufferId":40,"vertexCount":6,"format":"pos2_alpha","indexBufferId":41,"indexCount":3})") &&
       h.cmd(R"({"cmd":"bindDrawItem","drawItemId":8,"pipeline":"triAA@1","geometryId":400})");
  check(ok, "D: indexed triAA scene builds");
  prove("D", warm, h, 41, [&] {
    const std::uint32_t drawRight[] = {3, 4, 5};
    h.store.setCpuData(41, drawRight, sizeof(drawRight));
  });
}

}  // namespace

int main() {
  std::printf("=== ENC-1860 triAA@1 / texturedQuad@1 redraw a rewritten buffer ===\n");

  auto warm = makeRenderer();
  if (!warm) {
    std::fprintf(stderr, "CANNOT RUN: no Dawn adapter\n");
    return 3;
  }
  const std::string backend = warm->device().backendName();
  std::printf("Dawn backend=%s adapter=\"%s\"\n", backend.c_str(),
              warm->device().adapterName().c_str());
  if (backend.empty() || backend == "Null" || backend == "null") {
    std::fprintf(stderr, "CANNOT RUN: Dawn fell back to its Null backend (draws nothing)\n");
    return 3;
  }

  // One warm renderer across all three parts, as a long-lived host would be.
  partA(*warm);
  partB(*warm);
  partC(*warm);
  partD(*warm);

  std::printf("=== ENC-1860: %s ===\n", g_fail ? "FAILED" : "all passed");
  return g_fail ? 1 : 0;
}
