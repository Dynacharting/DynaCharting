// ENC-495 (P3.3) — Dawn/WebGPU GPU color-ID picking (D29.3).
//
// The Dawn mirror of GL's renderPick/drawPick + the kPick* shaders
// (core/src/gl/Renderer.cpp). Pixel-perfect hit testing: each pickable DrawItem
// is encoded as a unique 24-bit RGB color — since ENC-1858 its 1-based ORDINAL in
// the pass's walk, n (R=n&0xFF, G=(n>>8)&0xFF, B=(n>>16)&0xFF, each /255), not
// its 64-bit id — and rendered into a SEPARATE offscreen pick target
// (RenderTargetHandle id 1, via the DawnDevice multi-target support). The pixel
// under the cursor is read back, decoded to n, and mapped back to the DrawItem's
// id through the pass's ordinal table; 0 == no hit.
//
// PICK-PIPELINE APPROACH (mirrors GL's dedicated pick shaders, one class):
// GL uses four dedicated pick programs (pickFlat, pickInstRect, pickInstCandle,
// pickLineAA) — the SAME geometry as the visible draw, but a FLAT-id fragment
// color (no AA fringe, no gradient, no rounding, no candle up/down split). This
// backend reproduces that on Dawn as one class owning four pick pipelines built
// on the (Normal blend, no clip) variant: id writes are OPAQUE, so no blend, and
// picking never clips. The id color is supplied per-DrawItem via the existing
// `u_color` uniform (float index 12 in the shared uniform block — see
// DawnDevice::createBindGroup), so no scene state is mutated.
//
// PICKABLE PIPELINES (matches the GL pickable set exactly):
//   pickFlat       — triSolid@1, triAA@1, triGradient@1   (TriangleList)
//   pickFlatLines  — line2d@1                              (LineList)
//   pickFlatPoints — points@1                              (PointList)
//     ENC-1859: the three flat pipelines share one shader and differ only in
//     topology, which is the VISIBLE backend's — so a 1 px line or dot lands in
//     the pick target on exactly the pixels it draws (the ENC-1257 rule). They
//     used to share one TriangleList pipeline, which filled every three vertices
//     of a line or dot chart as a triangle (LIMITATIONS.md DC-L-1846 item 3).
//     Its pick footprint is then that drawn pixel set widened to the pointer's
//     cell — one CSS pixel (DawnPickCell) — so a mark 1 canvas px wide can be
//     clicked at any device pixel ratio. No hover / snap tolerance is added.
//   pickInstRect   — instancedRect@1, texturedQuad@1
//   pickInstCandle — instancedCandle@1
//   pickLineAA     — lineAA@1
//   textSDF@1 is NOT pickable (matches GL — text has no pick variant).
//
// ENC-652 (C2a) adds the per-instance-color marks (the ones that need picking most
// — a treemap/correlation grid or a scatter is one DrawItem of many instances):
//   pickInstRectColor  — instancedRectColor@1   (Rect4Color, 24B; rect4 lane only)
//   pickInstPointColor — instancedPointColor@1  (Point4Color, 16B; pos2 + size)
//
// The geometry gather mirrors each visible backend (D26 indexed-instance gather
// into a scratch buffer for the instanced pipelines; per-vertex stride skipping
// for the flat pos2 attribute of triAA/triGradient).
#pragma once

#include "dc/render/GpuDevice.hpp"
#include "dc/event/EventBus.hpp"
#include "dc/ids/Id.hpp"
#include "dc/render/PickInstanceTable.hpp"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace dc {

class Scene;
class CpuBufferStore;
struct DrawItem;

/// PickResult mirrors dc::PickResult in the GL Renderer: the decoded DrawItem id
/// under the probed pixel (0 == no hit / background).
///
/// ENC-627 (C1): per-instance fields. `instanceIndex` is the hit instance within
/// the DrawItem (-1 = unknown; the ENC-628 shader change supplies it for instanced
/// marks), and `rowId` is the durable source row id resolved from the
/// PickInstanceTable (-1 = none). Until ENC-628 both stay -1 and picking behaves
/// exactly as before (DrawItem-level only).
///
/// ENC-1858: `drawItemId` is the FULL id. The pick pixel holds 24 bits, so the
/// pass writes each pickable item's 1-based ordinal in its walk and maps the
/// decoded ordinal back to the id — a manifest mark (ids from 0x70000000) used to
/// decode as its low 24 bits, which named no DrawItem.
struct DawnPickResult {
  Id drawItemId{0};
  std::int32_t instanceIndex{-1};
  std::int32_t rowId{-1};
};

/// ENC-1859: the pixels a pointer position addresses, inclusive, in the pick
/// target's (readback) coordinates. A pointer reports positions in CSS pixels,
/// so at a device pixel ratio d one position covers a d x d block of canvas
/// pixels; the host passes that block. A hairline mark (points@1 / line2d@1,
/// drawn 1 px wide — isHairlinePipeline) is hit if it lights ANY pixel of the
/// cell; every other mark only at the exact pick pixel. Of the candidates the
/// topmost (latest in scene order) wins. A cell of one pixel is the old pick.
struct DawnPickCell {
  int x0{0}, y0{0}, x1{0}, y1{0};
};

/// ENC-1859: pipelines drawn 1 px wide on Dawn (no point size / line width,
/// DC-L-1830 item 2), whose pick widens to the pointer's cell (DawnPickCell).
bool isHairlinePipeline(const std::string& pipeline);

class DawnPickBackend {
 public:
  /// Build the pick pipelines (flat triangles / lines / points, instRect,
  /// instCandle, lineAA, and the colour/index variants) on the (Normal, None)
  /// variant. Returns false if any pipeline failed to compile.
  bool init(GpuDevice& device);

  /// ENC-627 (C1): the per-DrawItem row-id side table. Register a DrawItem's
  /// EncodeResult::instanceRowIds here so a per-instance pick (ENC-628) resolves
  /// to a durable source row id. Borrowed/owned here; the caller updates it when
  /// it (re)compiles a mark.
  PickInstanceTable& instanceTable() { return instanceTable_; }
  const PickInstanceTable& instanceTable() const { return instanceTable_; }
  void setInstanceRowIds(Id drawItemId, std::vector<std::int32_t> rowIds) {
    instanceTable_.setInstanceRowIds(drawItemId, std::move(rowIds));
  }

  /// Walk the scene, render every pickable DrawItem's walk ordinal as RGB into
  /// the pick target, read back the pixel at (pickX, pickY) and map the decoded
  /// ordinal back to the DrawItem's id (ENC-1858). Mirrors
  /// GL Renderer::renderPick: a dedicated render pass into RenderTargetHandle 1
  /// (the pick buffer), cleared to transparent/black so unhit pixels decode to 0.
  /// When `bus` is non-null and a hit is found, emits a GeometryClicked event
  /// (targetId = id, payload[0/1] = pickX/pickY), matching GL's D42 behaviour.
  DawnPickResult renderPick(GpuDevice& device, const Scene& scene,
                            CpuBufferStore& gpu, int viewW, int viewH,
                            int pickX, int pickY, EventBus* bus = nullptr);

  /// ENC-1859: the same pick, with the pointer's cell (DawnPickCell): a hairline
  /// mark lit anywhere in `cell` is hit too. The cell is intersected with the
  /// view; if it does not contain (pickX, pickY) it is ignored (an exact pick);
  /// then it is capped at kMaxPickCellSide per side, keeping the pick pixel. It
  /// is read with one readback (GpuDevice::readPixelRect), and only when the
  /// pass drew a hairline.
  DawnPickResult renderPick(GpuDevice& device, const Scene& scene,
                            CpuBufferStore& gpu, int viewW, int viewH,
                            int pickX, int pickY, const DawnPickCell& cell,
                            EventBus* bus = nullptr);

  /// A cell side longer than this is clipped to it (keeping the pick pixel); no
  /// real device pixel ratio comes near it.
  static constexpr int kMaxPickCellSide = 8;

 private:
  // The pick render-target id (distinct from the main target 0). Reused so the
  // pick pass never clobbers the visible framebuffer.
  static constexpr std::uint32_t kPickTargetId = 1;

  // ENC-1858: the id pass's ordinal -> DrawItem id table, rebuilt every pass.
  // pickOrder_[n-1] is the id of the n-th item the walk encoded; the pixel's 24
  // bits hold n (0 == background), so at most kMaxPickOrdinal items per pass.
  static constexpr std::uint32_t kMaxPickOrdinal = 0xFFFFFFu;
  std::vector<Id> pickOrder_;

  // Draw one DrawItem's geometry with the supplied flat id color into the
  // currently-active (pick) render pass. Dispatches on di.pipeline to the right
  // pick pipeline; skips textSDF@1 and unknown pipelines (no-op).
  void drawPickItem(GpuDevice& device, const Scene& scene, CpuBufferStore& gpu,
                    const DrawItem& di, int viewW, int viewH,
                    const float idColor[4]);

  // ENC-628 (C2b): draw ONLY `di`'s instances into the active (2nd pick) pass with
  // each fragment emitting (instance_index + 1) as 24-bit RGB. Dispatches on
  // di.pipeline to the matching idx* pipeline; a no-op for non-instanced or
  // not-yet-supported pipelines (instanceIndex then stays -1, DrawItem-level pick
  // only). Returns true if it issued an instance-index draw.
  bool drawInstanceIndexItem(GpuDevice& device, const Scene& scene,
                             CpuBufferStore& gpu, const DrawItem& di, int viewW,
                             int viewH);

  // One pick pipeline per geometry kind (see header comment).
  PipelineHandle pickFlat_{};        // TriangleList
  PipelineHandle pickFlatLines_{};   // LineList  (line2d@1, ENC-1859)
  PipelineHandle pickFlatPoints_{};  // PointList (points@1, ENC-1859)
  PipelineHandle pickInstRect_{};
  PipelineHandle pickInstCandle_{};
  PipelineHandle pickLineAA_{};
  // ENC-652 (C2a): per-instance-color marks (treemap/correlation rects, scatter
  // points). Same geometry as pickInstRect_/the point scatter but a 24B Rect4Color
  // / 16B Point4Color instance stride (the color + reserved lanes are skipped), so
  // they need their own pipelines (distinct vertex strides) even though the rect
  // pick shader is shared with pickInstRect_.
  PipelineHandle pickInstRectColor_{};
  PipelineHandle pickInstPointColor_{};

  // ENC-628 (C2b): per-instance-INDEX pipelines. Same vertex geometry as the
  // matching pick pipeline above, but the fragment emits the (instance_index + 1)
  // encoded as 24-bit RGB instead of the DrawItem id color. A second pick pass
  // renders ONLY the hit DrawItem's instances through these, so reading the same
  // pixel decodes the hit instance index (the +1 keeps instance 0 distinct from the
  // cleared-to-zero background). rect16 serves instancedRect@1 / texturedQuad@1;
  // rect24 serves instancedRectColor@1; point serves instancedPointColor@1.
  PipelineHandle idxInstRect_{};       // stride 16 (rect4 / pos2uv4 lead)
  PipelineHandle idxInstRectColor_{};  // stride 24 (Rect4Color)
  PipelineHandle idxInstPointColor_{}; // stride 16 (Point4Color: pos2 + size)

  // Per-geometry scratch GPU buffers for the pick draw, keyed by geometryId.
  // The flat path uploads the raw pos2-strided vertex buffer; the instanced
  // paths upload the gathered (D26) instance subset. Created lazily and reused
  // while the source bytes are unchanged.
  //
  // ENC-1846: stamped with the CpuBufferStore versions they were built from and
  // rebuilt on a bump — DawnLine2dBackend's ENC-569 rule. Before it they were
  // cached forever, so a mark whose rows were rewritten in place (a
  // latestPerBucket rewrite, a keyed per-key merge, a play.frames@1 frame) was
  // drawn at its new rows and hit-tested at its first ones.
  struct GeoBuffers {
    BufferHandle vertexBuffer{};   // flat: pos2 vertices; inst: instance records
    BufferHandle indexBuffer{};    // flat indexed draw only (instanced gathers CPU-side)
    std::uint32_t vertexCount{0};
    std::uint32_t indexCount{0};
    std::uint32_t instanceCount{0};
    // ENC-1257 — the pick footprint must be the DRAWN footprint. The visible
    // instancedCandle backend resolves the body width from the bar pitch, so
    // picking has to resolve it the same way or a click beside a candle selects
    // it (nominal 47px vs a drawn 24px on the live capture). Measured off the
    // same gathered records, same as DawnInstancedCandleBackend::GeoBuffers.
    float pitchData{0.0f};
    float nominalHalfData{0.0f};
    // ENC-1846: the source versions these buffers were built from.
    std::uint64_t vtxVersion{0};
    std::uint64_t idxVersion{0};
    bool built{false};
  };
  std::vector<std::pair<Id, GeoBuffers>> geoBuffers_;
  void buildGeoBuffers(GpuDevice& device, const Scene& scene,
                       CpuBufferStore& gpu, const DrawItem& di, GeoBuffers& gb);
  GeoBuffers& ensureGeoBuffers(GpuDevice& device, const Scene& scene,
                               CpuBufferStore& gpu, const DrawItem& di);

  // ENC-627 (C1): per-DrawItem instance row ids, for per-instance pick resolution.
  PickInstanceTable instanceTable_;
};

}  // namespace dc
