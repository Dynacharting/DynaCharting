// ENC-495 (P3.3) — DawnPickBackend implementation. See header.
//
// Renders each pickable DrawItem's walk ordinal (encoded RGB; ENC-1858) into the
// offscreen pick target, reads back the probed pixel and maps the ordinal back to
// the DrawItem's id. The pick pipelines
// reuse the visible backends' vertex GEOMETRY but a FLAT-id fragment color, so
// the rendered pick buffer is a map of pixel -> DrawItem id (the GL D29.3 design).
#include "dc/gpu/DawnPickBackend.hpp"

#include "dc/render/BarSizing.hpp"
#include "dc/render/CandleBodyFloor.hpp"
#include "dc/render/CpuBufferStore.hpp"
#include "dc/render/LineAAQuad.hpp"
#include "dc/render/PixelScale.hpp"
#include "dc/scene/Scene.hpp"
#include "dc/scene/Geometry.hpp"
#include "dc/scene/Types.hpp"

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace dc {

namespace {

const float kIdentityMat3[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};

const float* resolveTransform(const DrawItem& di, const Scene& scene) {
  if (!di.transformId) return kIdentityMat3;
  const Transform* t = scene.getTransform(di.transformId);
  return t ? t->mat3 : kIdentityMat3;
}

// ENC-653 (C2c): the 2nd pick pass numbers instances in GATHERED (draw) order. For
// a D26-indexed instanced geometry the gather repacks records (scratch[i] ==
// record[index[i]]), so a gathered index must be mapped back THROUGH the index
// buffer to the ORIGINAL record index before it indexes the PickInstanceTable —
// whose ids are EncodeResult::instanceRowIds, in record/emit order. Non-indexed
// geometry (the EncodePass path) is the identity, so this is a no-op there.
std::int32_t toOriginalInstanceIndex(const Scene& scene, CpuBufferStore& gpu,
                                     const DrawItem& di,
                                     std::int32_t gatheredIdx) {
  if (gatheredIdx < 0) return gatheredIdx;
  const Geometry* geo = scene.getGeometry(di.geometryId);
  if (!geo || geo->indexBufferId == 0 || geo->indexCount == 0) return gatheredIdx;
  if (static_cast<std::uint32_t>(gatheredIdx) >= geo->indexCount) return gatheredIdx;
  const std::uint8_t* idx = gpu.getCpuData(geo->indexBufferId);
  const std::uint32_t idxBytes = gpu.getCpuDataSize(geo->indexBufferId);
  if (!idx) return gatheredIdx;
  const std::size_t off = static_cast<std::size_t>(gatheredIdx) * 4u;
  if (off + 4u > idxBytes) return gatheredIdx;
  return static_cast<std::int32_t>(
      reinterpret_cast<const std::uint32_t*>(idx)[gatheredIdx]);
}

// True for the non-instanced "flat" pick pipelines (pos2 geometry, always with
// the id color). Mirrors GL drawPick's first branch.
bool isFlatPipeline(const std::string& p) {
  return p == "triSolid@1" || p == "line2d@1" || p == "points@1" ||
         p == "triAA@1" || p == "triGradient@1";
}

// ENC-1859: the topology the VISIBLE backend draws a flat pipeline with, so the
// pick footprint is the drawn footprint (the ENC-1257 rule). line2d@1 is a
// LineList and points@1 a PointList (DawnLine2dBackend / DawnPointsBackend), each
// 1 px wide on Dawn (DC-L-1830 item 2); the rest are TriangleLists. Filling them
// all as triangles hit-tested every three vertices of a line or dot chart as the
// triangle between them (LIMITATIONS.md DC-L-1846 item 3).
PrimitiveTopology flatTopologyOf(const std::string& p) {
  if (p == "line2d@1") return PrimitiveTopology::Lines;
  if (p == "points@1") return PrimitiveTopology::Points;
  return PrimitiveTopology::Triangles;
}

// ---- Pick WGSL shaders (flat id color; mirror the GL kPick* shaders) --------
//
// All return u.color (the encoded id at float index 12 of the shared uniform
// block — see DawnDevice::createBindGroup). Y is negated to match the other Dawn
// backends' GL-parity orientation. No AA / gradient / rounding / candle split:
// pick is a solid id-color fill of the geometry.

// pickFlat: tight pos2 vertices (the gather repacks any source stride to 8B), so
// the pipeline's vertex layout is a single Float32x2 @ location 0, stride 8.
const char* kPickFlatWgsl = R"WGSL(
struct U { c0:vec4<f32>, c1:vec4<f32>, c2:vec4<f32>, color:vec4<f32>, };
@group(0) @binding(0) var<uniform> u : U;
@vertex
fn vs_main(@location(0) a_pos : vec2<f32>) -> @builtin(position) vec4<f32> {
  let m = mat3x3<f32>(u.c0.xyz, u.c1.xyz, u.c2.xyz);
  let p = m * vec3<f32>(a_pos, 1.0);
  return vec4<f32>(p.x, -p.y, 0.0, 1.0);
}
@fragment
fn fs_main() -> @location(0) vec4<f32> { return u.color; }
)WGSL";

// pickInstRect: per-instance rect4 (x0,y0,x1,y1), unit quad from vertex_index%6.
// Used for instancedRect@1 and texturedQuad@1 (whose Pos2Uv4 record's first 4
// floats are the quad min/max, same as GL's pick reuse).
const char* kPickInstRectWgsl = R"WGSL(
struct U { c0:vec4<f32>, c1:vec4<f32>, c2:vec4<f32>, color:vec4<f32>, };
@group(0) @binding(0) var<uniform> u : U;
@vertex
fn vs_main(@builtin(vertex_index) vid : u32,
           @location(0) a_rect : vec4<f32>) -> @builtin(position) vec4<f32> {
  let v = vid % 6u;
  var uv : vec2<f32>;
  if (v == 0u)      { uv = vec2<f32>(0.0, 0.0); }
  else if (v == 1u) { uv = vec2<f32>(1.0, 0.0); }
  else if (v == 2u) { uv = vec2<f32>(0.0, 1.0); }
  else if (v == 3u) { uv = vec2<f32>(0.0, 1.0); }
  else if (v == 4u) { uv = vec2<f32>(1.0, 0.0); }
  else              { uv = vec2<f32>(1.0, 1.0); }
  let x = mix(a_rect.x, a_rect.z, uv.x);
  let y = mix(a_rect.y, a_rect.w, uv.y);
  let m = mat3x3<f32>(u.c0.xyz, u.c1.xyz, u.c2.xyz);
  let p = m * vec3<f32>(x, y, 1.0);
  return vec4<f32>(p.x, -p.y, 0.0, 1.0);
}
@fragment
fn fs_main() -> @location(0) vec4<f32> { return u.color; }
)WGSL";

// pickInstCandle: per-instance candle6, body+wick (12 verts). Mirrors GL
// kPickInstCandleVert (fixed-pixel wick via u_wickHalf clip half-width).
const char* kPickInstCandleWgsl = R"WGSL(
struct U {
  c0:vec4<f32>, c1:vec4<f32>, c2:vec4<f32>,
  color:vec4<f32>,     // float 12 (the id color)
  _colorDown:vec4<f32>,// float 16 (unused for pick)
  wickHalf:vec4<f32>,  // float 20 (.x = wick half, .y = body half,
                       //            .z = min body height; all clip)
};
@group(0) @binding(0) var<uniform> u : U;
@vertex
fn vs_main(@builtin(vertex_index) vid : u32,
           @location(0) a_c0 : vec4<f32>,
           @location(1) a_c1 : vec2<f32>) -> @builtin(position) vec4<f32> {
  let cx=a_c0.x; let open=a_c0.y; let high=a_c0.z; let low=a_c0.w;
  let close=a_c1.x; let hw=a_c1.y;
  let body0 = min(open, close);
  let body1 = max(open, close);
  let v = vid % 12u;
  let isWick = v >= 6u;
  let lid = select(v, v - 6u, isWick);
  var uv : vec2<f32>;
  if (lid == 0u)      { uv = vec2<f32>(0.0, 0.0); }
  else if (lid == 1u) { uv = vec2<f32>(1.0, 0.0); }
  else if (lid == 2u) { uv = vec2<f32>(0.0, 1.0); }
  else if (lid == 3u) { uv = vec2<f32>(0.0, 1.0); }
  else if (lid == 4u) { uv = vec2<f32>(1.0, 0.0); }
  else                { uv = vec2<f32>(1.0, 1.0); }
  let m = mat3x3<f32>(u.c0.xyz, u.c1.xyz, u.c2.xyz);
  var clip : vec2<f32>;
  if (isWick) {
    let y = mix(low, high, uv.y);
    let center = m * vec3<f32>(cx, y, 1.0);
    let hwc = u.wickHalf.x;
    clip = vec2<f32>(center.x + mix(-hwc, hwc, uv.x), center.y);
  } else {
    // ENC-1257: mirror the visible backend — when the host resolved a body
    // half-width from the bar pitch (wickHalf.y > 0) the pick footprint is that,
    // not the authored halfWidth.
    // ENC-1251: mirror it again for the doji floor — same shared WGSL
    // function (dc/render/CandleBodyFloor.hpp), so a doji's body is pickable
    // exactly where it is now drawn instead of only on the wick's column.
    let bodyEnds = dcCandleBodyFloor(m, cx, body0, body1, low, high,
                                     u.wickHalf.z);
    let by = mix(bodyEnds.x, bodyEnds.y, uv.y);
    let bodyHalf = u.wickHalf.y;
    if (bodyHalf > 0.0) {
      let center = m * vec3<f32>(cx, body0, 1.0);
      clip = vec2<f32>(center.x + mix(-bodyHalf, bodyHalf, uv.x), by);
    } else {
      let p = m * vec3<f32>(mix(cx - hw, cx + hw, uv.x), mix(body0, body1, uv.y), 1.0);
      clip = vec2<f32>(p.x, by);
    }
  }
  return vec4<f32>(clip.x, -clip.y, 0.0, 1.0);
}
@fragment
fn fs_main() -> @location(0) vec4<f32> { return u.color; }
)WGSL";

// pickLineAA: per-instance segment (x0,y0,x1,y1) expanded to a thick quad.
// Shares the ENC-981 pixel-space quad expansion with the VISIBLE lineAA shader
// (dc/render/LineAAQuad.hpp) so the pick footprint stays exactly the drawn
// footprint on a non-square viewport too. lineWidth/aaWidth are PIXELS.
const char* kPickLineAAWgsl = R"WGSL(
struct U {
  c0:vec4<f32>, c1:vec4<f32>, c2:vec4<f32>,
  color:vec4<f32>,         // float 12 (the id color)
  viewport:vec2<f32>,      // float 16 (pixel width/height)
  _pad0:f32,               // float 18
  lineWidth:f32,           // float 19 (PIXELS)
  aaWidth:f32,             // float 20 (PIXELS)
};
@group(0) @binding(0) var<uniform> u : U;
@vertex
fn vs_main(@builtin(vertex_index) vid : u32,
           @location(0) a_rect : vec4<f32>) -> @builtin(position) vec4<f32> {
  let p0 = a_rect.xy;
  let p1 = a_rect.zw;
  let m = mat3x3<f32>(u.c0.xyz, u.c1.xyz, u.c2.xyz);
  let c0 = (m * vec3<f32>(p0, 1.0)).xy;
  let c1 = (m * vec3<f32>(p1, 1.0)).xy;
  let halfWidthPx = u.lineWidth * 0.5 + u.aaWidth;
  let vpHalf = max(u.viewport, vec2<f32>(1.0, 1.0)) * 0.5;
  let v = vid % 6u;
  var uv : vec2<f32>;
  if (v == 0u)      { uv = vec2<f32>(0.0, -1.0); }
  else if (v == 1u) { uv = vec2<f32>(1.0, -1.0); }
  else if (v == 2u) { uv = vec2<f32>(0.0,  1.0); }
  else if (v == 3u) { uv = vec2<f32>(0.0,  1.0); }
  else if (v == 4u) { uv = vec2<f32>(1.0, -1.0); }
  else              { uv = vec2<f32>(1.0,  1.0); }
)WGSL"
// ENC-981 shared pixel-space quad expansion -> pos2. Here c0/c1 are y-UP clip
// (the visible shader flips first); negating y of the finished quad is an
// isometry, so both shaders cover exactly the same pixels.
DC_LINEAA_QUAD_EXPAND_WGSL
R"WGSL(
  return vec4<f32>(pos2.x, -pos2.y, 0.0, 1.0);
}
@fragment
fn fs_main() -> @location(0) vec4<f32> { return u.color; }
)WGSL";

// pickInstPointColor: per-instance Point4Color (16B = pos2 8 + rgba8 4 + size 4).
// Mirrors DawnInstancedPointColorBackend's vertex stage — a fixed-PIXEL quad
// centered on the transformed point (offset ±size/2 px via the viewport) — but
// drops the per-instance color (loc 1) and writes the flat id color instead, so
// the pick footprint matches the visible dot exactly. The color/RGBA8 lane (the
// record's bytes 8..11) is simply not read: a_pos is loc 0 @0, a_size is loc 1 @12.
const char* kPickInstPointColorWgsl = R"WGSL(
struct U {
  c0:vec4<f32>, c1:vec4<f32>, c2:vec4<f32>,
  color:vec4<f32>,     // float 12 (the id color)
  viewport:vec2<f32>,  // float 16 (pixel width/height, for the dot's pixel size)
  _pad:vec2<f32>,
};
@group(0) @binding(0) var<uniform> u : U;
@vertex
fn vs_main(@builtin(vertex_index) vid : u32,
           @location(0) a_pos : vec2<f32>,
           @location(1) a_size : f32) -> @builtin(position) vec4<f32> {
  let v = vid % 6u;
  var uv : vec2<f32>;
  if (v == 0u)      { uv = vec2<f32>(0.0, 0.0); }
  else if (v == 1u) { uv = vec2<f32>(1.0, 0.0); }
  else if (v == 2u) { uv = vec2<f32>(0.0, 1.0); }
  else if (v == 3u) { uv = vec2<f32>(0.0, 1.0); }
  else if (v == 4u) { uv = vec2<f32>(1.0, 0.0); }
  else              { uv = vec2<f32>(1.0, 1.0); }
  let m = mat3x3<f32>(u.c0.xyz, u.c1.xyz, u.c2.xyz);
  let c = m * vec3<f32>(a_pos, 1.0);
  // ±size/2 pixels -> clip units (clip spans 2 across `viewport` px). Matches the
  // visible point shader so the pickable footprint is the same fixed-pixel dot.
  let offsetClip = (uv - vec2<f32>(0.5)) * a_size * 2.0 / u.viewport;
  return vec4<f32>(c.x + offsetClip.x, -(c.y) + offsetClip.y, 0.0, 1.0);
}
@fragment
fn fs_main() -> @location(0) vec4<f32> { return u.color; }
)WGSL";

// ---- ENC-628 (C2b): instance-INDEX shaders ---------------------------------
//
// Same vertex geometry as the matching pick shader, but the fragment emits
// (instance_index + 1) as 24-bit RGB (R=low byte) instead of the DrawItem id
// color. The +1 keeps instance 0 distinct from the cleared-to-zero background, so
// a readback of 0 decodes to "no instance" (-1) and N>0 decodes to instance N-1.
// The transform uniform is the only one rects/quads need; points also need the
// viewport to reproduce the fixed-pixel dot footprint.

// idxInstRect: per-instance rect4 (shared by the 16B instancedRect/texturedQuad
// and, with a 24B stride, the Rect4Color path). Mirrors kPickInstRectWgsl's vs.
const char* kIdxInstRectWgsl = R"WGSL(
struct U { c0:vec4<f32>, c1:vec4<f32>, c2:vec4<f32>, };
@group(0) @binding(0) var<uniform> u : U;
struct VsOut {
  @builtin(position) pos : vec4<f32>,
  @location(0) @interpolate(flat) idx1 : u32,
};
@vertex
fn vs_main(@builtin(vertex_index) vid : u32,
           @builtin(instance_index) iid : u32,
           @location(0) a_rect : vec4<f32>) -> VsOut {
  let v = vid % 6u;
  var uv : vec2<f32>;
  if (v == 0u)      { uv = vec2<f32>(0.0, 0.0); }
  else if (v == 1u) { uv = vec2<f32>(1.0, 0.0); }
  else if (v == 2u) { uv = vec2<f32>(0.0, 1.0); }
  else if (v == 3u) { uv = vec2<f32>(0.0, 1.0); }
  else if (v == 4u) { uv = vec2<f32>(1.0, 0.0); }
  else              { uv = vec2<f32>(1.0, 1.0); }
  let x = mix(a_rect.x, a_rect.z, uv.x);
  let y = mix(a_rect.y, a_rect.w, uv.y);
  let m = mat3x3<f32>(u.c0.xyz, u.c1.xyz, u.c2.xyz);
  let p = m * vec3<f32>(x, y, 1.0);
  var out : VsOut;
  out.pos = vec4<f32>(p.x, -p.y, 0.0, 1.0);
  out.idx1 = iid + 1u;
  return out;
}
@fragment
fn fs_main(@location(0) @interpolate(flat) idx1 : u32) -> @location(0) vec4<f32> {
  return vec4<f32>(f32(idx1 & 0xFFu) / 255.0,
                   f32((idx1 >> 8u) & 0xFFu) / 255.0,
                   f32((idx1 >> 16u) & 0xFFu) / 255.0, 1.0);
}
)WGSL";

// idxInstPointColor: Point4Color fixed-pixel dot (mirrors kPickInstPointColorWgsl)
// emitting the instance index. a_pos @0, a_size @12; the color lane @8 is skipped.
const char* kIdxInstPointColorWgsl = R"WGSL(
struct U {
  c0:vec4<f32>, c1:vec4<f32>, c2:vec4<f32>,
  _color:vec4<f32>,    // unused here; kept so u_viewportSize lands at float 16
  viewport:vec2<f32>,
  _pad:vec2<f32>,
};
@group(0) @binding(0) var<uniform> u : U;
struct VsOut {
  @builtin(position) pos : vec4<f32>,
  @location(0) @interpolate(flat) idx1 : u32,
};
@vertex
fn vs_main(@builtin(vertex_index) vid : u32,
           @builtin(instance_index) iid : u32,
           @location(0) a_pos : vec2<f32>,
           @location(1) a_size : f32) -> VsOut {
  let v = vid % 6u;
  var uv : vec2<f32>;
  if (v == 0u)      { uv = vec2<f32>(0.0, 0.0); }
  else if (v == 1u) { uv = vec2<f32>(1.0, 0.0); }
  else if (v == 2u) { uv = vec2<f32>(0.0, 1.0); }
  else if (v == 3u) { uv = vec2<f32>(0.0, 1.0); }
  else if (v == 4u) { uv = vec2<f32>(1.0, 0.0); }
  else              { uv = vec2<f32>(1.0, 1.0); }
  let m = mat3x3<f32>(u.c0.xyz, u.c1.xyz, u.c2.xyz);
  let c = m * vec3<f32>(a_pos, 1.0);
  let offsetClip = (uv - vec2<f32>(0.5)) * a_size * 2.0 / u.viewport;
  var out : VsOut;
  out.pos = vec4<f32>(c.x + offsetClip.x, -(c.y) + offsetClip.y, 0.0, 1.0);
  out.idx1 = iid + 1u;
  return out;
}
@fragment
fn fs_main(@location(0) @interpolate(flat) idx1 : u32) -> @location(0) vec4<f32> {
  return vec4<f32>(f32(idx1 & 0xFFu) / 255.0,
                   f32((idx1 >> 8u) & 0xFFu) / 255.0,
                   f32((idx1 >> 16u) & 0xFFu) / 255.0, 1.0);
}
)WGSL";

PipelineHandle makeFlatPipeline(GpuDevice& device, const char* wgsl,
                                const char* name, PrimitiveTopology topology) {
  VertexAttribute attr;
  attr.location = 0;
  attr.componentCount = 2;
  attr.type = VertexComponentType::Float32;
  attr.offsetBytes = 0;
  VertexBufferLayout layout;
  layout.strideBytes = 8;  // tight pos2 (gather repacks to this)
  layout.stepInstance = false;
  layout.attributes = &attr;
  layout.attributeCount = 1;
  PipelineDesc desc;
  desc.debugName = name;
  desc.vertexSource = wgsl;
  desc.vertexBuffers = &layout;
  desc.vertexBufferCount = 1;
  desc.topology = topology;
  desc.blend = DeviceBlendMode::Normal;
  desc.clip = ClipMode::None;
  return device.createPipeline(desc);
}

PipelineHandle makeRect4Pipeline(GpuDevice& device, const char* wgsl,
                                 const char* name, std::size_t uniformBytes,
                                 std::uint32_t strideBytes = 16) {
  VertexAttribute attr;
  attr.location = 0;
  attr.componentCount = 4;
  attr.type = VertexComponentType::Float32;
  attr.offsetBytes = 0;
  VertexBufferLayout layout;
  // rect4 (16B), first 16B of pos2uv4 (16B), or the rect4 lane of a wider
  // Rect4Color record (24B) — only the leading vec4 is read either way.
  layout.strideBytes = strideBytes;
  layout.stepInstance = true;
  layout.attributes = &attr;
  layout.attributeCount = 1;
  PipelineDesc desc;
  desc.debugName = name;
  desc.vertexSource = wgsl;
  desc.vertexBuffers = &layout;
  desc.vertexBufferCount = 1;
  desc.topology = PrimitiveTopology::Triangles;
  desc.blend = DeviceBlendMode::Normal;
  desc.clip = ClipMode::None;
  desc.uniformBytes = uniformBytes;
  return device.createPipeline(desc);
}

}  // namespace

// ENC-1859: the 1 px pipelines (both flat topologies flatTopologyOf keeps).
bool isHairlinePipeline(const std::string& p) {
  return flatTopologyOf(p) != PrimitiveTopology::Triangles;
}

bool DawnPickBackend::init(GpuDevice& device) {
  pickFlat_ = makeFlatPipeline(device, kPickFlatWgsl, "pickFlat",
                               PrimitiveTopology::Triangles);
  // ENC-1859: line2d@1 / points@1 keep their visible topology (flatTopologyOf).
  pickFlatLines_ = makeFlatPipeline(device, kPickFlatWgsl, "pickFlatLines",
                                    PrimitiveTopology::Lines);
  pickFlatPoints_ = makeFlatPipeline(device, kPickFlatWgsl, "pickFlatPoints",
                                     PrimitiveTopology::Points);

  pickInstRect_ = makeRect4Pipeline(device, kPickInstRectWgsl, "pickInstRect",
                                    /*uniformBytes*/ 64);

  // ENC-652 (C2a): instancedRectColor@1 reuses the rect pick shader (only the
  // leading rect4 vec4 is read) but with the 24B Rect4Color stride so the color +
  // reserved lanes are stepped over.
  pickInstRectColor_ = makeRect4Pipeline(device, kPickInstRectWgsl,
                                         "pickInstRectColor",
                                         /*uniformBytes*/ 64, /*stride*/ 24);

  // pickLineAA: rect4-strided instance (segment endpoints); 96-byte uniform
  // block (reuses the lineAA tail layout for lineWidth/aaWidth).
  pickLineAA_ = makeRect4Pipeline(device, kPickLineAAWgsl, "pickLineAA",
                                  /*uniformBytes*/ 96);

  // pickInstCandle: two per-instance attributes (a_c0 vec4 @0, a_c1 vec2 @16),
  // candle6 stride 24, 96-byte uniform block.
  {
    VertexAttribute attrs[2];
    attrs[0].location = 0;
    attrs[0].componentCount = 4;
    attrs[0].type = VertexComponentType::Float32;
    attrs[0].offsetBytes = 0;
    attrs[1].location = 1;
    attrs[1].componentCount = 2;
    attrs[1].type = VertexComponentType::Float32;
    attrs[1].offsetBytes = 16;
    VertexBufferLayout layout;
    layout.strideBytes = 24;  // candle6
    layout.stepInstance = true;
    layout.attributes = attrs;
    layout.attributeCount = 2;
    PipelineDesc desc;
    desc.debugName = "pickInstCandle";
    static const std::string kPickInstCandleSource =
        std::string(kCandleBodyFloorWgsl) + kPickInstCandleWgsl;
    desc.vertexSource = kPickInstCandleSource.c_str();
    desc.vertexBuffers = &layout;
    desc.vertexBufferCount = 1;
    desc.topology = PrimitiveTopology::Triangles;
    desc.blend = DeviceBlendMode::Normal;
    desc.clip = ClipMode::None;
    desc.uniformBytes = 96;
    pickInstCandle_ = device.createPipeline(desc);
  }

  // ENC-652 (C2a): instancedPointColor@1 — Point4Color (16B), two attributes
  // (a_pos vec2 @0, a_size f32 @12; the RGBA8 color lane @8 is skipped). 80-byte
  // uniform block (mat3 + id color + viewport, matching the visible point shader).
  {
    VertexAttribute attrs[2];
    attrs[0].location = 0;
    attrs[0].componentCount = 2;
    attrs[0].type = VertexComponentType::Float32;
    attrs[0].offsetBytes = 0;
    attrs[1].location = 1;
    attrs[1].componentCount = 1;
    attrs[1].type = VertexComponentType::Float32;
    attrs[1].offsetBytes = 12;
    VertexBufferLayout layout;
    layout.strideBytes = 16;  // Point4Color
    layout.stepInstance = true;
    layout.attributes = attrs;
    layout.attributeCount = 2;
    PipelineDesc desc;
    desc.debugName = "pickInstPointColor";
    desc.vertexSource = kPickInstPointColorWgsl;
    desc.vertexBuffers = &layout;
    desc.vertexBufferCount = 1;
    desc.topology = PrimitiveTopology::Triangles;
    desc.blend = DeviceBlendMode::Normal;
    desc.clip = ClipMode::None;
    desc.uniformBytes = 80;
    pickInstPointColor_ = device.createPipeline(desc);
  }

  // ENC-628 (C2b): instance-index pipelines. The rect index shader serves both the
  // 16B (instancedRect/texturedQuad) and 24B (instancedRectColor) strides; the
  // uniform is transform-only (48B).
  idxInstRect_ = makeRect4Pipeline(device, kIdxInstRectWgsl, "idxInstRect",
                                   /*uniformBytes*/ 48, /*stride*/ 16);
  idxInstRectColor_ = makeRect4Pipeline(device, kIdxInstRectWgsl, "idxInstRectColor",
                                        /*uniformBytes*/ 48, /*stride*/ 24);
  {
    // idxInstPointColor: Point4Color (a_pos vec2 @0, a_size f32 @12), viewport
    // needed for the dot footprint -> 80B uniform (matches the point pick block).
    VertexAttribute attrs[2];
    attrs[0].location = 0;
    attrs[0].componentCount = 2;
    attrs[0].type = VertexComponentType::Float32;
    attrs[0].offsetBytes = 0;
    attrs[1].location = 1;
    attrs[1].componentCount = 1;
    attrs[1].type = VertexComponentType::Float32;
    attrs[1].offsetBytes = 12;
    VertexBufferLayout layout;
    layout.strideBytes = 16;
    layout.stepInstance = true;
    layout.attributes = attrs;
    layout.attributeCount = 2;
    PipelineDesc desc;
    desc.debugName = "idxInstPointColor";
    desc.vertexSource = kIdxInstPointColorWgsl;
    desc.vertexBuffers = &layout;
    desc.vertexBufferCount = 1;
    desc.topology = PrimitiveTopology::Triangles;
    desc.blend = DeviceBlendMode::Normal;
    desc.clip = ClipMode::None;
    desc.uniformBytes = 80;
    idxInstPointColor_ = device.createPipeline(desc);
  }

  return pickFlat_.valid() && pickFlatLines_.valid() &&
         pickFlatPoints_.valid() && pickInstRect_.valid() &&
         pickInstCandle_.valid() && pickLineAA_.valid() &&
         pickInstRectColor_.valid() && pickInstPointColor_.valid() &&
         idxInstRect_.valid() && idxInstRectColor_.valid() &&
         idxInstPointColor_.valid();
}

namespace {

// ENC-1846: the draw counts the VISIBLE backend for `pipeline` uses, so the pick
// footprint is the drawn footprint (the ENC-1257 rule) after a rewrite or a
// regrow too. line2d / points / triSolid / triGradient (ENC-569, ENC-1830) and
// lineAA count what the CURRENT bytes hold; the rest count the geometry's
// declared vertexCount / indexCount. Always clamped to what the bytes hold, so
// a declared count larger than the buffer never reads past it.
std::uint32_t pickVertexCount(const std::string& pipeline, const Geometry& geo,
                              std::uint32_t bytes, std::uint32_t stride) {
  const std::uint32_t held = stride > 0 ? bytes / stride : 0;
  const bool fromBytes = pipeline == "line2d@1" || pipeline == "points@1" ||
                         pipeline == "triSolid@1" || pipeline == "triGradient@1" ||
                         pipeline == "lineAA@1";
  return fromBytes ? held : std::min(geo.vertexCount, held);
}
std::uint32_t pickIndexCount(const std::string& pipeline, const Geometry& geo,
                             std::uint32_t idxBytes) {
  const std::uint32_t held = idxBytes / static_cast<std::uint32_t>(sizeof(std::uint32_t));
  const bool fromBytes = pipeline == "line2d@1" || pipeline == "points@1" ||
                         pipeline == "triSolid@1" || pipeline == "triGradient@1" ||
                         pipeline == "lineAA@1";
  return fromBytes ? held : std::min(geo.indexCount, held);
}

}  // namespace

// ENC-1846: (re)build gb from the geometry's CURRENT CPU bytes — the mirror of
// DawnLine2dBackend::buildGeoBuffers (ENC-569). Destroys what it replaces and
// records the source versions it was built from.
void DawnPickBackend::buildGeoBuffers(GpuDevice& device, const Scene& scene,
                                      CpuBufferStore& gpu, const DrawItem& di,
                                      GeoBuffers& gb) {
  if (gb.vertexBuffer.valid()) device.destroyBuffer(gb.vertexBuffer);
  if (gb.indexBuffer.valid()) device.destroyBuffer(gb.indexBuffer);
  gb = GeoBuffers{};

  const Geometry* geo = scene.getGeometry(di.geometryId);
  gb.vtxVersion = geo ? gpu.getCpuDataVersion(geo->vertexBufferId) : 0;
  gb.idxVersion = geo ? gpu.getCpuDataVersion(geo->indexBufferId) : 0;
  gb.built = true;
  if (geo) {
    const std::uint8_t* vtx = gpu.getCpuData(geo->vertexBufferId);
    const std::uint32_t vtxBytes = gpu.getCpuDataSize(geo->vertexBufferId);
    const std::uint8_t* idx =
        (geo->indexBufferId != 0) ? gpu.getCpuData(geo->indexBufferId) : nullptr;
    const std::uint32_t idxCount =
        idx ? pickIndexCount(di.pipeline, *geo,
                             gpu.getCpuDataSize(geo->indexBufferId))
            : 0;
    const bool indexed =
        (geo->indexBufferId != 0 && geo->indexCount > 0 && idx != nullptr);

    if (isFlatPipeline(di.pipeline)) {
      // Repack the source vertices into a TIGHT pos2 (8B) buffer so the single
      // pickFlat pipeline (fixed 8B stride) handles every source stride
      // (triSolid 8, triAA 12, triGradient 24). Indexed draws are expanded into
      // a flat vertex list here (no GPU index buffer needed for pick).
      const std::uint32_t srcStride = strideOf(geo->format);
      std::vector<float> pos;
      if (vtx && srcStride >= 8) {
        auto pushVertex = [&](std::uint32_t vi) {
          const std::uint32_t off = vi * srcStride;
          if (off + 8 <= vtxBytes) {
            const float* fp = reinterpret_cast<const float*>(vtx + off);
            pos.push_back(fp[0]);
            pos.push_back(fp[1]);
          }
        };
        if (indexed) {
          const auto* indices = reinterpret_cast<const std::uint32_t*>(idx);
          for (std::uint32_t i = 0; i < idxCount; ++i) pushVertex(indices[i]);
        } else {
          const std::uint32_t n =
              pickVertexCount(di.pipeline, *geo, vtxBytes, srcStride);
          for (std::uint32_t i = 0; i < n; ++i) pushVertex(i);
        }
      }
      if (!pos.empty()) {
        const std::size_t bytes = pos.size() * sizeof(float);
        gb.vertexBuffer = device.createBuffer(bytes, pos.data(), bytes);
        gb.vertexCount = static_cast<std::uint32_t>(pos.size() / 2);
      }
    } else {
      // Instanced pick (instancedRect / texturedQuad / instancedCandle / lineAA).
      // Gather the per-instance records, honouring the D26 index buffer (the
      // index holds u32 instance indices into the record buffer), exactly like
      // the visible backends.
      std::uint32_t recStride = 16;  // rect4 / pos2uv4 first 16B / lineAA segment
      if (di.pipeline == "instancedCandle@1") recStride = 24;  // candle6
      // ENC-652 (C2a): the per-instance-color records carry extra lanes; gather the
      // FULL record (the pick pipeline's stride steps over color/reserved/size).
      else if (di.pipeline == "instancedRectColor@1") recStride = 24;   // Rect4Color
      else if (di.pipeline == "instancedPointColor@1") recStride = 16;  // Point4Color

      if (indexed) {
        const std::uint32_t count = idxCount;
        const auto* indices = reinterpret_cast<const std::uint32_t*>(idx);
        std::vector<std::uint8_t> scratch(
            static_cast<std::size_t>(count) * recStride, 0);
        if (vtx) {
          for (std::uint32_t i = 0; i < count; ++i) {
            const std::uint32_t off = indices[i] * recStride;
            if (off + recStride <= vtxBytes) {
              std::memcpy(scratch.data() + static_cast<std::size_t>(i) * recStride,
                          vtx + off, recStride);
            }
          }
        }
        if (!scratch.empty()) {
          gb.vertexBuffer =
              device.createBuffer(scratch.size(), scratch.data(), scratch.size());
          gb.instanceCount = count;
          if (recStride == 24 && di.pipeline == "instancedCandle@1") {
            gb.pitchData =
                barPitchFromRecords(scratch.data(), scratch.size(), 24, 0);
            gb.nominalHalfData =
                medianRecordField(scratch.data(), scratch.size(), 24, 20);
          }
        }
      } else if (vtx && vtxBytes >= recStride) {
        // Non-indexed: the record buffer is already tightly packed. texturedQuad
        // uses Pos2Uv4 (16B) whose first 16B == the quad min/max, so a direct
        // upload + 16B instance stride reads the rect correctly.
        gb.vertexBuffer = device.createBuffer(vtxBytes, vtx, vtxBytes);
        gb.instanceCount = pickVertexCount(di.pipeline, *geo, vtxBytes, recStride);
        if (recStride == 24 && di.pipeline == "instancedCandle@1") {
          const std::size_t drawnBytes = std::min<std::size_t>(
              vtxBytes, static_cast<std::size_t>(gb.instanceCount) * 24);
          gb.pitchData = barPitchFromRecords(vtx, drawnBytes, 24, 0);
          gb.nominalHalfData = medianRecordField(vtx, drawnBytes, 24, 20);
        }
      }
    }
  }
}

DawnPickBackend::GeoBuffers& DawnPickBackend::ensureGeoBuffers(
    GpuDevice& device, const Scene& scene, CpuBufferStore& gpu,
    const DrawItem& di) {
  GeoBuffers* gb = nullptr;
  for (auto& kv : geoBuffers_) {
    if (kv.first == di.geometryId) { gb = &kv.second; break; }
  }
  if (!gb) {
    geoBuffers_.emplace_back(di.geometryId, GeoBuffers{});
    gb = &geoBuffers_.back().second;
  }

  // ENC-1846: rebuild when the source bytes moved (DawnLine2dBackend's rule).
  const Geometry* geo = scene.getGeometry(di.geometryId);
  const std::uint64_t vtxVer =
      geo ? gpu.getCpuDataVersion(geo->vertexBufferId) : 0;
  const std::uint64_t idxVer =
      geo ? gpu.getCpuDataVersion(geo->indexBufferId) : 0;
  if (!gb->built || vtxVer != gb->vtxVersion || idxVer != gb->idxVersion) {
    buildGeoBuffers(device, scene, gpu, di, *gb);
  }
  return *gb;
}

void DawnPickBackend::drawPickItem(GpuDevice& device, const Scene& scene,
                                   CpuBufferStore& gpu, const DrawItem& di,
                                   int viewW, int viewH, const float idColor[4]) {
  const Geometry* geo = scene.getGeometry(di.geometryId);
  if (!geo) return;

  GeoBuffers& gb = ensureGeoBuffers(device, scene, gpu, di);
  const float* xform = resolveTransform(di, scene);

  if (isFlatPipeline(di.pipeline)) {
    if (!gb.vertexBuffer.valid() || gb.vertexCount == 0) return;
    UniformBinding uniforms[2];
    uniforms[0].kind = UniformBinding::Kind::Mat3;
    uniforms[0].name = "u_transform";
    uniforms[0].data = xform;
    uniforms[1].kind = UniformBinding::Kind::Vec4;
    uniforms[1].name = "u_color";
    uniforms[1].data = idColor;

    // ENC-1859: the visible backend's topology, so the footprint is the drawn one.
    const PrimitiveTopology topo = flatTopologyOf(di.pipeline);
    const PipelineHandle pipe = topo == PrimitiveTopology::Lines    ? pickFlatLines_
                                : topo == PrimitiveTopology::Points ? pickFlatPoints_
                                                                    : pickFlat_;
    BindGroupDesc bg;
    bg.pipeline = pipe;
    bg.vertexBuffers = &gb.vertexBuffer;
    bg.vertexBufferCount = 1;
    bg.uniforms = uniforms;
    bg.uniformCount = 2;
    BindGroupHandle group = device.createBindGroup(bg);
    if (!group.valid()) return;
    device.bindPipeline(pipe);
    DrawParams params;
    params.vertexCount = gb.vertexCount;
    device.draw(group, params);
    return;
  }

  if (di.pipeline == "instancedRect@1" || di.pipeline == "texturedQuad@1") {
    if (!gb.vertexBuffer.valid() || gb.instanceCount == 0) return;
    UniformBinding uniforms[2];
    uniforms[0].kind = UniformBinding::Kind::Mat3;
    uniforms[0].name = "u_transform";
    uniforms[0].data = xform;
    uniforms[1].kind = UniformBinding::Kind::Vec4;
    uniforms[1].name = "u_color";
    uniforms[1].data = idColor;

    BindGroupDesc bg;
    bg.pipeline = pickInstRect_;
    bg.vertexBuffers = &gb.vertexBuffer;
    bg.vertexBufferCount = 1;
    bg.uniforms = uniforms;
    bg.uniformCount = 2;
    BindGroupHandle group = device.createBindGroup(bg);
    if (!group.valid()) return;
    device.bindPipeline(pickInstRect_);
    DrawInstancedParams params;
    params.vertexCountPerInstance = 6;
    params.instanceCount = gb.instanceCount;
    device.drawInstanced(group, params);
    return;
  }

  // ENC-652 (C2a): instancedRectColor@1 — same rect pick draw as instancedRect@1,
  // but the 24B-stride pipeline (color/reserved lanes skipped). One id-colored
  // instanced draw of the gathered Rect4Color records.
  if (di.pipeline == "instancedRectColor@1") {
    if (!gb.vertexBuffer.valid() || gb.instanceCount == 0) return;
    UniformBinding uniforms[2];
    uniforms[0].kind = UniformBinding::Kind::Mat3;
    uniforms[0].name = "u_transform";
    uniforms[0].data = xform;
    uniforms[1].kind = UniformBinding::Kind::Vec4;
    uniforms[1].name = "u_color";
    uniforms[1].data = idColor;

    BindGroupDesc bg;
    bg.pipeline = pickInstRectColor_;
    bg.vertexBuffers = &gb.vertexBuffer;
    bg.vertexBufferCount = 1;
    bg.uniforms = uniforms;
    bg.uniformCount = 2;
    BindGroupHandle group = device.createBindGroup(bg);
    if (!group.valid()) return;
    device.bindPipeline(pickInstRectColor_);
    DrawInstancedParams params;
    params.vertexCountPerInstance = 6;
    params.instanceCount = gb.instanceCount;
    device.drawInstanced(group, params);
    return;
  }

  // ENC-652 (C2a): instancedPointColor@1 — fixed-pixel dot footprint (needs the
  // viewport to size the quad, exactly like the visible point shader), flat id
  // color. The per-instance color lane is skipped by the pick vertex layout.
  if (di.pipeline == "instancedPointColor@1") {
    if (!gb.vertexBuffer.valid() || gb.instanceCount == 0) return;
    // ENC-1815: the drawn dot's viewport (layout px), so the footprint matches.
    float viewport[2];
    pointViewportLayoutPx(viewW, viewH, di.pxScale, viewport);
    UniformBinding uniforms[3];
    uniforms[0].kind = UniformBinding::Kind::Mat3;
    uniforms[0].name = "u_transform";
    uniforms[0].data = xform;
    uniforms[1].kind = UniformBinding::Kind::Vec4;
    uniforms[1].name = "u_color";
    uniforms[1].data = idColor;
    uniforms[2].kind = UniformBinding::Kind::Vec2;
    uniforms[2].name = "u_viewportSize";
    uniforms[2].data = viewport;

    BindGroupDesc bg;
    bg.pipeline = pickInstPointColor_;
    bg.vertexBuffers = &gb.vertexBuffer;
    bg.vertexBufferCount = 1;
    bg.uniforms = uniforms;
    bg.uniformCount = 3;
    BindGroupHandle group = device.createBindGroup(bg);
    if (!group.valid()) return;
    device.bindPipeline(pickInstPointColor_);
    DrawInstancedParams params;
    params.vertexCountPerInstance = 6;
    params.instanceCount = gb.instanceCount;
    device.drawInstanced(group, params);
    return;
  }

  if (di.pipeline == "instancedCandle@1") {
    if (!gb.vertexBuffer.valid() || gb.instanceCount == 0) return;
    // ENC-1257 — identical resolution to the visible backend, so the pick
    // footprint is the drawn footprint.
    const CandleBodyResolution body = resolveCandleBodyClip(
        gb.pitchData, gb.nominalHalfData, xform[0], viewW);
    const float bodyHalfClip = body.apply ? body.halfWidthClip : 0.0f;
    float wickHalfClip = candleWickHalfClip(viewW, di.pxScale);  // ENC-1815
    if (body.apply && body.maxMarkHalfClip < wickHalfClip) {
      wickHalfClip = body.maxMarkHalfClip;
    }
    const float bodyMinHeightClip = candleBodyMinHeightClip(viewH);
    UniformBinding uniforms[5];
    uniforms[0].kind = UniformBinding::Kind::Mat3;
    uniforms[0].name = "u_transform";
    uniforms[0].data = xform;
    uniforms[1].kind = UniformBinding::Kind::Vec4;
    uniforms[1].name = "u_color";  // float 12 -> the id color
    uniforms[1].data = idColor;
    uniforms[2].kind = UniformBinding::Kind::Float;
    uniforms[2].name = "u_wickHalf";
    uniforms[2].data = &wickHalfClip;
    uniforms[3].kind = UniformBinding::Kind::Float;
    uniforms[3].name = "u_bodyHalf";
    uniforms[3].data = &bodyHalfClip;
    uniforms[4].kind = UniformBinding::Kind::Float;
    uniforms[4].name = "u_bodyMinH";
    uniforms[4].data = &bodyMinHeightClip;

    BindGroupDesc bg;
    bg.pipeline = pickInstCandle_;
    bg.vertexBuffers = &gb.vertexBuffer;
    bg.vertexBufferCount = 1;
    bg.uniforms = uniforms;
    bg.uniformCount = 5;
    BindGroupHandle group = device.createBindGroup(bg);
    if (!group.valid()) return;
    device.bindPipeline(pickInstCandle_);
    DrawInstancedParams params;
    params.vertexCountPerInstance = 12;
    params.instanceCount = gb.instanceCount;
    device.drawInstanced(group, params);
    return;
  }

  if (di.pipeline == "lineAA@1") {
    if (!gb.vertexBuffer.valid() || gb.instanceCount == 0) return;
    // ENC-981: PIXELS, matching the visible lineAA path exactly.
    const LineAAParams lp = lineAAParams(di.lineWidth);
    const float lineWidthPx = lp.lineWidthPx;
    const float aaWidthPx = lp.aaWidthPx;
    const float viewport[2] = {static_cast<float>(viewW),
                               static_cast<float>(viewH)};
    UniformBinding uniforms[4];
    uniforms[0].kind = UniformBinding::Kind::Mat3;
    uniforms[0].name = "u_transform";
    uniforms[0].data = xform;
    uniforms[1].kind = UniformBinding::Kind::Vec4;
    uniforms[1].name = "u_color";
    uniforms[1].data = idColor;
    uniforms[2].kind = UniformBinding::Kind::Vec2;
    uniforms[2].name = "u_viewportSize";
    uniforms[2].data = viewport;
    uniforms[3].kind = UniformBinding::Kind::Float;
    uniforms[3].name = "u_lineWidth";
    uniforms[3].data = &lineWidthPx;
    // aaWidth shares float index 20 (u_aaWidth) in the shared block.
    UniformBinding aa;
    aa.kind = UniformBinding::Kind::Float;
    aa.name = "u_aaWidth";
    aa.data = &aaWidthPx;
    UniformBinding all[5] = {uniforms[0], uniforms[1], uniforms[2], uniforms[3], aa};

    BindGroupDesc bg;
    bg.pipeline = pickLineAA_;
    bg.vertexBuffers = &gb.vertexBuffer;
    bg.vertexBufferCount = 1;
    bg.uniforms = all;
    bg.uniformCount = 5;
    BindGroupHandle group = device.createBindGroup(bg);
    if (!group.valid()) return;
    device.bindPipeline(pickLineAA_);
    DrawInstancedParams params;
    params.vertexCountPerInstance = 6;
    params.instanceCount = gb.instanceCount;
    device.drawInstanced(group, params);
    return;
  }

  // textSDF@1 and anything else: not pickable (matches GL).
}

bool DawnPickBackend::drawInstanceIndexItem(GpuDevice& device, const Scene& scene,
                                            CpuBufferStore& gpu, const DrawItem& di,
                                            int viewW, int viewH) {
  const Geometry* geo = scene.getGeometry(di.geometryId);
  if (!geo) return false;

  // Reuse the SAME gathered instance buffer the id pass built (ensureGeoBuffers is
  // keyed by geometryId and cached), so the instance ordering the index shader sees
  // is identical to the visible/id draw. For the encode path the geometry is
  // non-indexed, so instance_index == record index == EncodeResult::instanceRowIds
  // index (the C1 table key). (Manual D26-indexed geometry repacks the order; that
  // lockstep is handled in ENC-653.)
  GeoBuffers& gb = ensureGeoBuffers(device, scene, gpu, di);
  if (!gb.vertexBuffer.valid() || gb.instanceCount == 0) return false;

  const float* xform = resolveTransform(di, scene);

  // rect-family (16B instancedRect/texturedQuad, 24B instancedRectColor): a
  // transform-only uniform; the index pipeline differs only by vertex stride.
  PipelineHandle rectPipe{};
  if (di.pipeline == "instancedRect@1" || di.pipeline == "texturedQuad@1") {
    rectPipe = idxInstRect_;
  } else if (di.pipeline == "instancedRectColor@1") {
    rectPipe = idxInstRectColor_;
  }
  if (rectPipe.valid()) {
    UniformBinding uniforms[1];
    uniforms[0].kind = UniformBinding::Kind::Mat3;
    uniforms[0].name = "u_transform";
    uniforms[0].data = xform;
    BindGroupDesc bg;
    bg.pipeline = rectPipe;
    bg.vertexBuffers = &gb.vertexBuffer;
    bg.vertexBufferCount = 1;
    bg.uniforms = uniforms;
    bg.uniformCount = 1;
    BindGroupHandle group = device.createBindGroup(bg);
    if (!group.valid()) return false;
    device.bindPipeline(rectPipe);
    DrawInstancedParams params;
    params.vertexCountPerInstance = 6;
    params.instanceCount = gb.instanceCount;
    device.drawInstanced(group, params);
    return true;
  }

  if (di.pipeline == "instancedPointColor@1") {
    // ENC-1815: the drawn dot's viewport (layout px), so the footprint matches.
    float viewport[2];
    pointViewportLayoutPx(viewW, viewH, di.pxScale, viewport);
    UniformBinding uniforms[2];
    uniforms[0].kind = UniformBinding::Kind::Mat3;
    uniforms[0].name = "u_transform";
    uniforms[0].data = xform;
    uniforms[1].kind = UniformBinding::Kind::Vec2;
    uniforms[1].name = "u_viewportSize";
    uniforms[1].data = viewport;
    BindGroupDesc bg;
    bg.pipeline = idxInstPointColor_;
    bg.vertexBuffers = &gb.vertexBuffer;
    bg.vertexBufferCount = 1;
    bg.uniforms = uniforms;
    bg.uniformCount = 2;
    BindGroupHandle group = device.createBindGroup(bg);
    if (!group.valid()) return false;
    device.bindPipeline(idxInstPointColor_);
    DrawInstancedParams params;
    params.vertexCountPerInstance = 6;
    params.instanceCount = gb.instanceCount;
    device.drawInstanced(group, params);
    return true;
  }

  // instancedCandle@1 / lineAA@1 and non-instanced pipelines: no per-instance index
  // pass yet — instanceIndex stays -1 (DrawItem-level pick only).
  return false;
}

DawnPickResult DawnPickBackend::renderPick(GpuDevice& device, const Scene& scene,
                                           CpuBufferStore& gpu, int viewW,
                                           int viewH, int pickX, int pickY,
                                           EventBus* bus) {
  return renderPick(device, scene, gpu, viewW, viewH, pickX, pickY,
                    DawnPickCell{pickX, pickY, pickX, pickY}, bus);
}

DawnPickResult DawnPickBackend::renderPick(GpuDevice& device, const Scene& scene,
                                           CpuBufferStore& gpu, int viewW,
                                           int viewH, int pickX, int pickY,
                                           const DawnPickCell& cellIn,
                                           EventBus* bus) {
  DawnPickResult result;

  // Dedicated pass into the pick target (id 1), cleared to transparent black so
  // every unhit pixel decodes to id 0. No stencil clip in the pick pass.
  RenderPassDesc pass;
  pass.target.id = kPickTargetId;
  pass.viewportWidth = static_cast<std::uint32_t>(viewW);
  pass.viewportHeight = static_cast<std::uint32_t>(viewH);
  pass.clear = true;
  pass.clearColor[0] = 0.0f;
  pass.clearColor[1] = 0.0f;
  pass.clearColor[2] = 0.0f;
  pass.clearColor[3] = 0.0f;
  pass.clearStencil = true;
  device.beginRenderPass(pass);

  // Pick writes opaque id colors and never clips: force the (Normal, None)
  // pipeline variant regardless of any blend/clip state a prior pass left set,
  // so bindPipeline selects the base pick pipeline.
  device.setBlendMode(DeviceBlendMode::Normal);
  device.setClipState(ClipMode::None);

  // Walk panes -> layers -> draw items in scene order (later draws win, matching
  // GL's topmost-wins overlap semantics — the last id written under the pixel
  // is what reads back).
  //
  // ENC-1858: the colour is the item's 1-based ORDINAL in this walk, not its id.
  // A pixel holds 24 bits and an Id is 64 (a manifest's start at 0x70000000), so
  // encoding the raw id decoded a manifest mark as its low 24 bits — an id that
  // names no DrawItem. pickOrder_ maps the ordinal back after the readback.
  pickOrder_.clear();
  bool drewHairline = false;  // ENC-1859: no hairline drawn -> no cell to scan
  for (Id paneId : scene.paneIds()) {
    const Pane* pane = scene.getPane(paneId);
    if (!pane) continue;
    for (Id layerId : scene.layerIds()) {
      const Layer* layer = scene.getLayer(layerId);
      if (!layer || layer->paneId != paneId) continue;
      for (Id diId : scene.drawItemIds()) {
        const DrawItem* di = scene.getDrawItem(diId);
        if (!di || di->layerId != layerId) continue;
        if (di->pipeline.empty() || !di->visible) continue;
        if (di->isClipSource) continue;  // clip sources write no color (GL parity)

        // Past 2^24-1 pickable items an ordinal no longer fits the pixel; such
        // an item is not drawn into the pick pass (cannot be hit) rather than
        // aliasing another one.
        if (pickOrder_.size() >= kMaxPickOrdinal) continue;
        pickOrder_.push_back(di->id);
        if (isHairlinePipeline(di->pipeline)) drewHairline = true;
        const std::uint32_t ordinal = static_cast<std::uint32_t>(pickOrder_.size());

        // Encode the ordinal as R8G8B8 in [0,1] (the GL D29.3 byte layout).
        const float idColor[4] = {
            static_cast<float>(ordinal & 0xFF) / 255.0f,
            static_cast<float>((ordinal >> 8) & 0xFF) / 255.0f,
            static_cast<float>((ordinal >> 16) & 0xFF) / 255.0f,
            1.0f,
        };
        drawPickItem(device, scene, gpu, *di, viewW, viewH, idColor);
      }
    }
  }

  device.endRenderPass();

  // Read back the probed pixel from the pick target, decode the ordinal and map
  // it back to the DrawItem id (ENC-1858). 0 is background; an ordinal outside
  // the table (cannot happen for a pixel this pass wrote) is treated as a miss.
  if (pickX >= 0 && pickX < viewW && pickY >= 0 && pickY < viewH) {
    // ENC-1859: the pointer's cell. A hairline mark (points@1 / line2d@1, 1 px
    // wide) lit at ANY pixel of the cell is a candidate too — a pointer cannot
    // address one canvas pixel of a CSS pixel, so at a device pixel ratio of 2 an
    // exact-pixel pick could not reach three dots in four. Every other mark
    // still needs the exact pixel (its footprint is its drawn extent). The
    // topmost candidate — the highest ordinal, i.e. latest in scene order —
    // wins, as an exact-pixel pick does.
    //
    // The cell is intersected with the view; one that does not contain the pick
    // pixel is not the pointer's cell and is ignored (the pick is exact). It is
    // then capped at kMaxPickCellSide per side, keeping the pick pixel. With no
    // hairline in the pass there is nothing to widen, so only the pick pixel is
    // read. Either way it is ONE readback of the rectangle (readPixelRect).
    const auto side = [](int lo, int hi, int at, int limit) {
      lo = std::max(lo, 0);
      hi = std::min(hi, limit - 1);
      if (lo > at || hi < at) return std::pair<int, int>{at, at};
      lo = std::max(lo, at - (kMaxPickCellSide - 1));
      hi = std::min(hi, lo + kMaxPickCellSide - 1);
      return std::pair<int, int>{lo, hi};
    };
    auto [cx0, cx1] = side(cellIn.x0, cellIn.x1, pickX, viewW);
    auto [cy0, cy1] = side(cellIn.y0, cellIn.y1, pickY, viewH);
    if (!drewHairline) cx0 = cx1 = pickX, cy0 = cy1 = pickY;
    const int cw = cx1 - cx0 + 1, ch = cy1 - cy0 + 1;
    std::vector<std::uint8_t> cell(static_cast<std::size_t>(cw) * ch * 4, 0);
    device.readPixelRect(cx0, cy0, cw, ch, cell.data());
    const auto ordinalAt = [&](int x, int y) {
      const std::uint8_t* p =
          &cell[(static_cast<std::size_t>(y - cy0) * cw + (x - cx0)) * 4];
      const std::uint32_t o = static_cast<std::uint32_t>(p[0]) |
                              (static_cast<std::uint32_t>(p[1]) << 8) |
                              (static_cast<std::uint32_t>(p[2]) << 16);
      return o <= pickOrder_.size() ? o : 0u;
    };
    const auto hairline = [&](std::uint32_t o) {
      if (o == 0) return false;
      const DrawItem* d = scene.getDrawItem(pickOrder_[o - 1]);
      return d && isHairlinePipeline(d->pipeline);
    };

    std::uint32_t ordinal = ordinalAt(pickX, pickY);
    // The pixel the hit was read at: the instance pass below reads it again.
    int hitX = pickX, hitY = pickY;
    for (int y = cy0; y <= cy1; ++y) {
      for (int x = cx0; x <= cx1; ++x) {
        const std::uint32_t o = ordinalAt(x, y);
        if (o > ordinal && hairline(o)) {
          ordinal = o;
          hitX = x;
          hitY = y;
        }
      }
    }

    const Id id = ordinal != 0 ? pickOrder_[ordinal - 1] : Id{0};
    result.drawItemId = id;

    // ENC-628 (C2b): a SECOND pass resolves WHICH instance of the hit DrawItem was
    // touched. Re-render only that DrawItem's instances into the same pick target,
    // each fragment emitting (instance_index + 1) as 24-bit RGB, then read the SAME
    // pixel. Decoding 0 == background (instance stays -1); N>0 == instance N-1.
    if (id != 0) {
      const DrawItem* hit = scene.getDrawItem(id);
      if (hit && hit->visible && !hit->isClipSource) {
        RenderPassDesc ipass;
        ipass.target.id = kPickTargetId;
        ipass.viewportWidth = static_cast<std::uint32_t>(viewW);
        ipass.viewportHeight = static_cast<std::uint32_t>(viewH);
        ipass.clear = true;
        ipass.clearColor[0] = 0.0f;
        ipass.clearColor[1] = 0.0f;
        ipass.clearColor[2] = 0.0f;
        ipass.clearColor[3] = 0.0f;
        ipass.clearStencil = true;
        device.beginRenderPass(ipass);
        device.setBlendMode(DeviceBlendMode::Normal);
        device.setClipState(ClipMode::None);
        const bool drew =
            drawInstanceIndexItem(device, scene, gpu, *hit, viewW, viewH);
        device.endRenderPass();

        if (drew) {
          std::uint8_t ipx[4] = {0, 0, 0, 0};
          // Where the id pass hit; one pixel, not the whole target (ENC-1859).
          device.readPixelRect(hitX, hitY, 1, 1, ipx);
          const std::uint32_t enc = static_cast<std::uint32_t>(ipx[0]) |
                                    (static_cast<std::uint32_t>(ipx[1]) << 8) |
                                    (static_cast<std::uint32_t>(ipx[2]) << 16);
          if (enc != 0) {
            // enc-1 is the GATHERED (draw-order) instance; map it back to the
            // original record index so it indexes the C1 table consistently
            // (ENC-653 — identity for the non-indexed EncodePass path).
            const std::int32_t gathered = static_cast<std::int32_t>(enc) - 1;
            result.instanceIndex =
                toOriginalInstanceIndex(scene, gpu, *hit, gathered);
          }
        }
      }
    }

    // ENC-627 (C1): resolve the durable source row id from the side table now that
    // the per-instance index is known (ENC-628 above). -1 instanceIndex (or an
    // unregistered DrawItem) yields -1 — DrawItem-level pick only.
    result.rowId = instanceTable_.rowIdForInstance(id, result.instanceIndex);

    if (id != 0 && bus) {
      EventData ev;
      ev.type = EventType::GeometryClicked;
      ev.targetId = id;
      ev.payload[0] = static_cast<double>(pickX);
      ev.payload[1] = static_cast<double>(pickY);
      bus->emit(ev);
    }
  }

  return result;
}

}  // namespace dc
