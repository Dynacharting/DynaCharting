// ENC-486 (P2.3) — DawnPointsBackend implementation. See header.
//
// The Dawn mirror of the GL `points@1` path (Renderer::drawPos2, GL_POINTS). It
// owns the points render pipeline (PointList topology), uploads the geometry's
// vertex/index data into Dawn buffers (re-uploaded on a CpuBufferStore version
// bump, ENC-1830), builds a per-draw bind group with
// the packed transform+color uniform, and issues the indexed-or-arrays PointList
// draw through GpuDevice.
//
// Structure is intentionally identical to DawnTriSolidBackend — the ONLY
// differences are PrimitiveTopology::Points and the debug name. The pos2 WGSL
// module (vec2 pos -> mat3 transform -> color, with NDC y-flip) is reused
// verbatim from triSolid: points share the exact same vertex layout, uniforms,
// and shader, differing only in primitive assembly. No gl_PointSize equivalent
// exists in WebGPU, so the shader needs no points-specific tweak.
//
// 1px LIMITATION: WebGPU's PointList renders 1px points with no size control;
// the GL path's gl_PointSize = di.pointSize has no native equivalent.
// di.pointSize is deliberately ignored here — sized points need quad/instanced
// expansion, deferred to ENC-490. See the TODO in renderDrawItem.
#include "dc/gpu/DawnPointsBackend.hpp"

#include "dc/render/CpuBufferStore.hpp"
#include "dc/scene/Scene.hpp"
#include "dc/scene/Geometry.hpp"
#include "dc/scene/Types.hpp"

namespace dc {

namespace {

const float kIdentityMat3[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};

const float* resolveTransform(const DrawItem& di, const Scene& scene) {
  if (!di.transformId) return kIdentityMat3;
  const Transform* t = scene.getTransform(di.transformId);
  return t ? t->mat3 : kIdentityMat3;
}

// pos2 WGSL — identical to DawnTriSolidBackend's kTriSolidWgsl. One module, two
// entry points (vs_main / fs_main). vec2 pos -> mat3 transform -> color, with
// the NDC y-flip so the WebGPU top-left framebuffer matches the GL bottom-left
// readback. Reused verbatim: points differ from triSolid ONLY in topology
// (PointList). WebGPU has no gl_PointSize, so no points-specific shader tweak is
// needed or possible — sized points are deferred to ENC-490 (quad expansion).
const char* kPos2Wgsl = R"WGSL(
struct Uniforms {
  c0    : vec4<f32>,   // transform column 0 (xyz)
  c1    : vec4<f32>,   // transform column 1 (xyz)
  c2    : vec4<f32>,   // transform column 2 (xyz)
  color : vec4<f32>,
};
@group(0) @binding(0) var<uniform> u : Uniforms;

@vertex
fn vs_main(@location(0) a_pos : vec2<f32>) -> @builtin(position) vec4<f32> {
  let m = mat3x3<f32>(u.c0.xyz, u.c1.xyz, u.c2.xyz);
  let p = m * vec3<f32>(a_pos, 1.0);
  // Negate y: GL clip-space y-up read back bottom-left == WebGPU framebuffer
  // top-left after this flip, so the geometry matches the GL baseline.
  return vec4<f32>(p.x, -p.y, 0.0, 1.0);
}

@fragment
fn fs_main() -> @location(0) vec4<f32> {
  return u.color;
}
)WGSL";

}  // namespace

bool DawnPointsBackend::init(GpuDevice& device) {
  // One Float32x2 attribute (a_pos) at location 0; stride = 8 bytes (pos2).
  VertexAttribute attr;
  attr.location = 0;
  attr.componentCount = 2;
  attr.type = VertexComponentType::Float32;
  attr.offsetBytes = 0;

  VertexBufferLayout layout;
  layout.strideBytes = 8;  // strideOf(VertexFormat::Pos2_Clip)
  layout.stepInstance = false;
  layout.attributes = &attr;
  layout.attributeCount = 1;

  PipelineDesc desc;
  desc.debugName = "points@1";
  desc.vertexSource = kPos2Wgsl;
  desc.fragmentSource = nullptr;
  desc.vertexBuffers = &layout;
  desc.vertexBufferCount = 1;
  // PointList: GL_POINTS equivalent. 1px points (no size control in WebGPU).
  desc.topology = PrimitiveTopology::Points;
  desc.blend = DeviceBlendMode::Normal;
  desc.clip = ClipMode::None;

  pipeline_ = device.createPipeline(desc);
  return pipeline_.valid();
}

// ENC-1830: (re)upload gb's vertex/index buffers from the geometry's CURRENT CPU
// bytes — the mirror of DawnLine2dBackend::buildGeoBuffers (ENC-569). The DRAW
// vertex count is derived from the current buffer size (vtxBytes /
// strideOf(pos2_clip=8B)) so a rewritten or regrown points buffer draws what it
// now holds instead of the first frame's bytes and count.
void DawnPointsBackend::buildGeoBuffers(GpuDevice& device, const Scene& scene,
                                        CpuBufferStore& gpu,
                                        std::uint32_t geometryId,
                                        GeoBuffers& gb) {
  if (gb.vertexBuffer.valid()) {
    device.destroyBuffer(gb.vertexBuffer);
    gb.vertexBuffer = {};
  }
  if (gb.indexBuffer.valid()) {
    device.destroyBuffer(gb.indexBuffer);
    gb.indexBuffer = {};
  }
  gb.vertexCount = 0;
  gb.indexCount = 0;

  const Geometry* geo = scene.getGeometry(geometryId);
  gb.vtxVersion = geo ? gpu.getCpuDataVersion(geo->vertexBufferId) : 0;
  gb.idxVersion = geo ? gpu.getCpuDataVersion(geo->indexBufferId) : 0;
  gb.built = true;
  if (!geo) return;

  const std::uint8_t* vtx = gpu.getCpuData(geo->vertexBufferId);
  const std::uint32_t vtxBytes = gpu.getCpuDataSize(geo->vertexBufferId);
  if (vtx && vtxBytes > 0) {
    gb.vertexBuffer = device.createBuffer(vtxBytes, vtx, vtxBytes);
    const std::uint32_t stride = strideOf(geo->format);
    gb.vertexCount = stride > 0 ? (vtxBytes / stride) : geo->vertexCount;
  }

  if (geo->indexBufferId != 0 && geo->indexCount > 0) {
    const std::uint8_t* idx = gpu.getCpuData(geo->indexBufferId);
    const std::uint32_t idxBytes = gpu.getCpuDataSize(geo->indexBufferId);
    if (idx && idxBytes > 0) {
      gb.indexBuffer = device.createBuffer(idxBytes, idx, idxBytes);
      gb.indexCount = idxBytes / sizeof(std::uint32_t);
    }
  }
}

DawnPointsBackend::GeoBuffers& DawnPointsBackend::ensureGeoBuffers(
    GpuDevice& device, const Scene& scene, CpuBufferStore& gpu,
    std::uint32_t geometryId) {
  GeoBuffers* gb = nullptr;
  for (auto& kv : geoBuffers_) {
    if (kv.first == geometryId) { gb = &kv.second; break; }
  }
  if (!gb) {
    geoBuffers_.emplace_back(geometryId, GeoBuffers{});
    gb = &geoBuffers_.back().second;
  }

  const Geometry* geo = scene.getGeometry(geometryId);
  const std::uint64_t vtxVer =
      geo ? gpu.getCpuDataVersion(geo->vertexBufferId) : 0;
  const std::uint64_t idxVer =
      geo ? gpu.getCpuDataVersion(geo->indexBufferId) : 0;
  if (!gb->built || vtxVer != gb->vtxVersion || idxVer != gb->idxVersion) {
    buildGeoBuffers(device, scene, gpu, geometryId, *gb);
  }
  return *gb;
}

BackendStats DawnPointsBackend::renderDrawItem(GpuDevice& device,
                                               const Scene& scene,
                                               CpuBufferStore& gpu,
                                               const DrawItem& di,
                                               int /*viewW*/, int /*viewH*/) {
  BackendStats stats{};
  if (!pipeline_.valid()) return stats;

  const Geometry* geo = scene.getGeometry(di.geometryId);
  if (!geo) return stats;

  GeoBuffers& gb = ensureGeoBuffers(device, scene, gpu, di.geometryId);
  if (!gb.vertexBuffer.valid()) return stats;

  // Per-draw uniforms: mat3 transform + vec4 color (mirrors the GL pos2 path's
  // u_transform / u_color).
  //
  // TODO(ENC-490): di.pointSize is intentionally ignored. WebGPU's PointList has
  // no point-size control (always 1px); the GL path's gl_PointSize =
  // di.pointSize has no native equivalent. Sizes > 1 require quad/instanced
  // expansion, which lands with the quad-expansion machinery in ENC-490.
  const float* xform = resolveTransform(di, scene);
  UniformBinding uniforms[2];
  uniforms[0].kind = UniformBinding::Kind::Mat3;
  uniforms[0].name = "u_transform";
  uniforms[0].data = xform;
  uniforms[1].kind = UniformBinding::Kind::Vec4;
  uniforms[1].name = "u_color";
  uniforms[1].data = di.color;

  BindGroupDesc bgDesc;
  bgDesc.pipeline = pipeline_;
  bgDesc.vertexBuffers = &gb.vertexBuffer;
  bgDesc.vertexBufferCount = 1;
  bgDesc.indexBuffer = gb.indexBuffer;  // invalid() => non-indexed
  bgDesc.indexFormat = IndexFormat::Uint32;
  bgDesc.uniforms = uniforms;
  bgDesc.uniformCount = 2;

  BindGroupHandle group = device.createBindGroup(bgDesc);
  if (!group.valid()) return stats;

  device.bindPipeline(pipeline_);

  DrawParams params;
  params.vertexCount = gb.vertexCount;
  params.indexCount = gb.indexBuffer.valid() ? gb.indexCount : 0u;
  params.firstVertex = 0;

  DeviceDrawStats ds = device.draw(group, params);

  // NOTE(ENC-485): the per-draw bind group + uniform buffer are held by the
  // render pass until submit and reclaimed at device teardown (same as triSolid).

  stats.drawCalls = ds.drawCalls;
  stats.verticesSubmitted = ds.verticesSubmitted;
  return stats;
}

}  // namespace dc
