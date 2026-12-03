// dc_engine_host.cpp — ENC-506 (P6.5) Emscripten/emdawnwebgpu binding that
// packages the WASM `dc` core + ingest + the FULL Dawn renderer behind an
// EngineHost-shaped surface, so @repo/dc-wasm can present the SAME public API as
// @repo/engine-host and customer-layer can swap to it (ENC-507) with near-zero
// change.
//
// This is the C++ half of @repo/dc-wasm. It exposes ONE stateful Embind class,
// DcEngineHost, that owns:
//   * a Scene + ResourceRegistry + CommandProcessor   (control plane: applyControl)
//   * an IngestProcessor                              (data plane: applyDataBatch)
//   * a CpuBufferStore                                (the render-side buffer bytes)
//   * a lazily-created DawnSceneRenderer              (render + pick)
//
// The TS EngineHost wrapper (packages/dc-wasm/src/EngineHost.ts) routes its
// public methods to this object:
//   init(canvas)            -> renderer brought up lazily on first render (the
//                              browser canvas is bound JS-side; see below)
//   applyControl(jsonOrObj) -> applyControl(jsonText)  (CommandProcessor)
//   applyDataBatch(buffer)  -> applyDataBatch(bytes)   (IngestProcessor)
//   render()                -> render(w,h) -> framebuffer readback (blit to canvas)
//   pick(x,y)               -> pick(w,h,x,y,cell x0,y0,x1,y1 — ENC-1859)
//                              -> drawItemId (0 == miss), then
//                              pickInstanceIndex() / pickRowId() (ENC-1881)
//   stats                   -> the per-frame counters below
//
// CANVAS BINDING (browser): emdawnwebgpu's DawnDevice renders into an OFFSCREEN
// RGBA8 target and reads it back (readFramebufferRGBA) — exactly the proven,
// pixel-validated path from ENC-504 (dc_webgpu_all). The caller-provided
// <canvas> is bound on the JS side: the TS EngineHost holds the HTMLCanvasElement
// from init(canvas), and after each render() it blits the framebuffer bytes onto
// that canvas's 2D context via putImageData (the same blit dc_webgpu_all.html
// does). This targets an EXTERNAL canvas (the one customer-layer mounts) without
// the WASM module creating its own — the canvas selector is owned by JS, not C++.
// (A native WebGPU surface-from-canvas swapchain is a later optimization, ENC-497-
// style; the offscreen+blit path is what is validated today and keeps the device
// code identical to the headless tests.)
//
// Gated on Emscripten like dc_wasm / dc_webgpu_all; never affects the native build.

#include <emscripten/bind.h>
#include <emscripten/val.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include <cstring>
#include <map>

#include "dc/scene/Scene.hpp"
#include "dc/scene/ResourceRegistry.hpp"
#include "dc/commands/CommandProcessor.hpp"
#include "dc/ingest/IngestProcessor.hpp"
#include "dc/render/CpuBufferStore.hpp"
#include "dc/render/GpuDevice.hpp"
#include "dc/gpu/DawnSceneRenderer.hpp"
#include "dc/gpu/DawnTexturedQuadBackend.hpp"
#include "dc/text/GlyphAtlas.hpp"
#include "dc/text/TextLayout.hpp"
#include "dc/scene/Geometry.hpp"
#include "dc/debug/Stats.hpp"
#include "dc/debug/WallClockMs.hpp"
#include "dc/document/SceneExport.hpp"
#include "dc/manifest/Catalogue.hpp"
#include "dc/manifest/Instruction.hpp"
#include "dc/manifest/ManifestSceneBinding.hpp"

namespace {

// ENC-532 (T3.6) — in-memory TextureSource for the WASM EngineHost. The
// texturedQuad@1 pipeline (heatmap/spectrogram/weather colormaps) needs CPU
// pixels for a logical textureId; the browser uploads them via
// DcEngineHost::setTexturePixels and they are cached here keyed by textureId.
// The DawnTexturedQuadBackend pulls them on first use (lazily) and uploads to a
// wgpu::Texture. Mirrors core/tests/d36_1_dawn_texquad.cpp's MemTextureSource.
class MemTextureSource final : public dc::TextureSource {
public:
  struct Tex {
    std::vector<std::uint8_t> pixels;
    std::uint32_t w{0};
    std::uint32_t h{0};
    dc::TextureFormat format{dc::TextureFormat::RGBA8};
  };

  void set(std::uint32_t id, std::vector<std::uint8_t> pixels, std::uint32_t w,
           std::uint32_t h, dc::TextureFormat fmt) {
    Tex& t = textures_[id];
    t = Tex{std::move(pixels), w, h, fmt};
    // ENC-568: bump the version so the texturedQuad backend re-uploads. This is
    // what makes an ANIMATED texture track (repeated setTexturePixels for the
    // same id) actually swap the rendered texture instead of staying frozen.
    ++versions_[id];
  }

  bool getTexturePixels(std::uint32_t id, const std::uint8_t** outData,
                        std::uint32_t* outW, std::uint32_t* outH,
                        dc::TextureFormat* outFmt) const override {
    auto it = textures_.find(id);
    if (it == textures_.end()) return false;
    *outData = it->second.pixels.data();
    *outW = it->second.w;
    *outH = it->second.h;
    *outFmt = it->second.format;
    return true;
  }

  std::uint64_t getTextureVersion(std::uint32_t id) const override {
    auto it = versions_.find(id);
    return it == versions_.end() ? 0 : it->second;
  }

private:
  std::map<std::uint32_t, Tex> textures_;
  std::map<std::uint32_t, std::uint64_t> versions_;
};

// Result of applyControl — mirrors the TS EngineHost.applyControl return shape
// ({ ok } | { ok:false, error }). Marshalled to a plain JS object via Embind.
struct DcControlResult {
  bool ok{true};
  std::string error;
};

// ENC-1695 — result of ingestFrame: { ok, error } plus what this call ingested
// and dropped, and the cumulative drop counters (counted, never guessed).
struct DcFrameResult {
  bool ok{true};
  std::string error;
  double ingestedRecords{0};
  double droppedFrames{0};
  double droppedUnregisteredFrames{0};
  double droppedUnboundFrames{0};
  // ENC-1890 — per KEYED stream, each declared key's [min, max] over the
  // records this call took in, as JSON (ManifestSceneBinding::extentsJson):
  // [{"stream":"…","ranges":[protojson KeyRange…]}…], INT64 as decimal strings.
  std::string extents{"[]"};
};

// ENC-1718 — result of ingestRegion: { ok, error } plus the region records
// ingested (per bound source) and the held rows they superseded.
struct DcRegionResult {
  bool ok{true};
  std::string error;
  double ingestedRecords{0};
  // ENC-1929: records parsed from this call's payload, before the per-source
  // fan-out (ingestedRecords = parsedRecords × bound sources). Sum it over a
  // reply's chunks to check RegionEnd.count.
  double parsedRecords{0};
  double replacedRows{0};
  // ENC-1916: the call named its requests and none is open: ignored.
  bool stale{false};
};

// Per-frame + cumulative stats — mirrors the TS EngineStats fields the dc-wasm
// EngineHost re-exposes (renderCpuMs, drawCalls, ingestedBytesThisFrame, ...).
// The TS wrapper fills queued/dropped batch counters (a JS-queue concern).
//
// ENC-1265 — the two timings are DIFFERENT, NAMED quantities, and neither is a
// frame budget:
//   renderCpuMs  CPU wall-clock inside DawnSceneRenderer::render (scene walk +
//                draw encode + submit). See dc/debug/Stats.hpp.
//   readbackMs   CPU wall-clock of readFramebufferRGBA — pulling the whole
//                offscreen RGBA8 target back to the heap so the TS wrapper can
//                putImageData it onto the <canvas>.
// They are split because the browser badge reported a single undecomposed "ms"
// that was in fact `1000 / fps`, and the register (PERF-CLAIMS C3) named the
// missing decomposition — GPU vs CPU vs readback — as the reason a re-measure
// would have confirmed the wrong quantity. Their sum is still NOT the frame
// time: it excludes GPU execution, the JS-side blit and everything else on the
// main thread between rAF ticks.
struct DcEngineStats {
  double renderCpuMs{0};
  double readbackMs{0};
  int drawCalls{0};
  int culledDrawCalls{0};
  double ingestedBytesThisFrame{0};
  double uploadedBytesThisFrame{0};
  int activeBuffers{0};
};

// DcEngineHost — the WASM EngineHost. One per chart canvas (mirrors the TS
// EngineHost lifecycle: construct, init, drive, dispose).
class DcEngineHost {
public:
  DcEngineHost() : cp_(scene_, reg_) {
    // The command processor needs the ingest processor so buffer-creating
    // commands (createBuffer/byteLength) and inline buffer data land in ingest_
    // (the same wiring JsonHost does), keeping the render store in sync.
    cp_.setIngestProcessor(&ingest_);
    // ENC-1680 — re-mirror a buffer into the render store whenever a command
    // (not a data batch) changes its ingest bytes: a deleted buffer, or one cut
    // by bufferKeepLast/EvictFront/SetMaxBytes. syncAllBuffers() copies only
    // NON-empty ingest buffers, so without this an emptied or deleted buffer's
    // old bytes stayed in store_ and a recreated scene drew the previous one's
    // data. setCpuData (never an erase) bumps the store version, which is what
    // invalidates the backends' per-geometry GPU caches.
    cp_.setBufferBytesChangedHook([this](dc::Id id) {
      const auto* data = ingest_.getBufferData(id);
      auto size = ingest_.getBufferSize(id);
      if (data && size > 0)
        store_.setCpuData(id, data, size);
      else
        store_.setCpuData(id, nullptr, 0);
    });
    // ENC-589 (P0.1) — attach the glyph atlas so the control-plane `ensureGlyphs`
    // command (CommandProcessor::cmdEnsureGlyphs) can rasterize glyphs into it,
    // mirroring JsonHost/AnnotationRenderer. The atlas size + glyph pixel height
    // are the proven defaults from the d3_3 textSDF test.
    // ENC-1810: 1024, the GlyphAtlas default. Each glyph cell now carries an
    // SDF margin of kSdfSpreadTexels (8) atlas px a side, and full ASCII of Liberation
    // Sans already fills 83% of a 512 atlas, leaving no room past ASCII.
    atlas_.setAtlasSize(1024);
    atlas_.setGlyphPx(48);
    cp_.setGlyphAtlas(&atlas_);
    // ENC-1696 — manifest guides (axis labels/titles) lay their text out with
    // this same atlas, so the textSDF@1 backend uploads one atlas for both.
    manifest_.setGlyphAtlas(&atlas_);
  }

  ~DcEngineHost() { dispose(); }

  // ---- control plane: applyControl(json) -> CommandProcessor -------------
  // Apply one JSON command (string). Mirrors EngineHost.applyControl: returns
  // { ok } on success or { ok:false, error } on failure. The TS wrapper accepts
  // string | object and JSON.stringifies objects before calling this.
  DcControlResult applyControl(const std::string& jsonText) {
    dc::CmdResult r = cp_.applyJsonText(jsonText);
    DcControlResult out;
    out.ok = r.ok;
    if (!r.ok) {
      out.error = r.err.code.empty() ? r.err.message
                                     : (r.err.code + ": " + r.err.message);
    }
    return out;
  }

  // ---- data plane: applyDataBatch(bytes) -> IngestProcessor --------------
  // Ingest one binary DcCommand[] batch (the ENC-505 wire format). The batch
  // crosses the JS boundary as a Uint8Array (emscripten::val); we copy its bytes
  // verbatim (NOT via std::string, which would UTF-8-mangle them). Touched
  // buffers are mirrored into the render store so the next render() sees the
  // new bytes. Accumulates ingestedBytesThisFrame for stats (cleared each frame).
  void applyDataBatch(emscripten::val batch) {
    std::vector<std::uint8_t> bytes =
        emscripten::convertJSArrayToNumberVector<std::uint8_t>(batch);
    dc::IngestResult r = ingest_.processBatch(
        bytes.data(), static_cast<std::uint32_t>(bytes.size()));
    ingestedBytesAccum_ += r.payloadBytes;
    droppedBytesAccum_ += r.droppedBytes;
    // Mirror touched buffers into the CpuBufferStore (the render-side bytes),
    // exactly like JsonHost::syncTouchedBuffersToGpu.
    for (dc::Id id : r.touchedBufferIds) {
      const auto* data = ingest_.getBufferData(id);
      auto size = ingest_.getBufferSize(id);
      if (data && size > 0)
        store_.setCpuData(id, data, size);
      else
        store_.setCpuData(id, nullptr, 0);
    }
  }

  // ---- textures: setTexturePixels(...) -> TextureSource -----------------
  // ENC-532 (T3.6) — upload CPU pixels for a logical textureId so the
  // texturedQuad@1 pipeline can sample them (heatmap/spectrogram/weather
  // colormaps). The pixels cross the JS boundary as a Uint8Array
  // (emscripten::val); we copy their raw bytes verbatim (NOT via std::string,
  // which would UTF-8-mangle them) — the SAME marshalling applyDataBatch uses.
  // `format` is a dc::TextureFormat code (0 = R8, 1 = RGBA8); anything other
  // than R8 is treated as RGBA8. The DawnTexturedQuadBackend uploads these into
  // a wgpu::Texture lazily on first use, so updating a textureId between renders
  // is picked up on the next draw of any DrawItem bound to it via
  // setDrawItemTexture (the texture cache keys on textureId).
  void setTexturePixels(std::uint32_t textureId, emscripten::val pixels,
                        std::uint32_t w, std::uint32_t h, std::uint32_t format) {
    std::vector<std::uint8_t> bytes =
        emscripten::convertJSArrayToNumberVector<std::uint8_t>(pixels);
    dc::TextureFormat fmt = (format == 0) ? dc::TextureFormat::R8
                                          : dc::TextureFormat::RGBA8;
    textureSource_.set(textureId, std::move(bytes), w, h, fmt);
  }

  // ---- text (textSDF@1): loadFont / setTextGeometry ---------------------
  // ENC-589 (P0.1) — wire the SDF glyph atlas into the WASM host so a caller can
  // actually render positioned text. The textSDF@1 pipeline + DawnTextSdfBackend +
  // GlyphAtlas all exist, but the host never supplied an atlas (ensureRenderer
  // passed atlas=nullptr, so textSDF@1 was skipped) and there was no host path to
  // turn a string into the Glyph8 instance geometry the backend consumes. These
  // two methods close that gap; everything else (scene structure: pane/layer/
  // drawItem/buffer/geometry(glyph8)/bind textSDF@1/color) goes through the
  // existing applyControl command plane, exactly as the d3_3 textSDF test drives
  // the backend directly.

  // Load a TTF/OTF font into the glyph atlas from a JS Uint8Array. The bytes
  // cross the boundary the SAME way applyDataBatch/setTexturePixels marshal
  // binary (convertJSArrayToNumberVector — NOT std::string, which UTF-8-mangles
  // raw bytes). Must be called once before setTextGeometry. Returns true on a
  // successful font load; false (ENC-1796) for bytes the atlas refuses, in which
  // case the font already loaded, if any, stays loaded and usable.
  bool loadFont(emscripten::val fontBytes) {
    std::vector<std::uint8_t> bytes =
        emscripten::convertJSArrayToNumberVector<std::uint8_t>(fontBytes);
    if (bytes.empty()) return false;
    const bool ok =
        atlas_.loadFont(bytes.data(), static_cast<std::uint32_t>(bytes.size()));
    if (ok) fontLoaded_ = true;
    return ok;
  }

  // Lay out `text` at clip-space (clipX, clipY) baseline and write the resulting
  // Glyph8 instance records (x0,y0,x1,y1,u0,v0,u1,v1 per glyph) into the render
  // buffer `bufferId`, then set geometry `geometryId`'s vertexCount to the glyph
  // count so the textSDF@1 DrawItem bound to it renders. The caller has already
  // created the buffer (createBuffer) + geometry (createGeometry format:"glyph8")
  // + drawItem (bindDrawItem textSDF@1) via applyControl; this fills the geometry.
  //
  // Steps mirror the d3_3 textSDF test + AxisRecipe/TooltipRecipe: rasterize the
  // string's glyphs into the atlas (ensureGlyphs — marks it dirty so the backend
  // re-uploads the R8 SDF texture), layout via dc::layoutText (the shared Glyph8
  // layout helper), push the bytes straight into the render store (NOT ingest:
  // these are CPU-computed instances, like the test's store.setCpuData), and set
  // the vertex count. Returns the number of visible glyph instances written, or
  // -1 if no font has been loaded.
  int setTextGeometry(double bufferId, double geometryId, const std::string& text,
                      double clipX, double clipY, double fontSize) {
    return setTextGeometryX(bufferId, geometryId, text, clipX, clipY, fontSize, 1.0);
  }

  // As setTextGeometry, with an explicit horizontal scale — ENC-1253.
  //
  // Clip space is not square: one clip unit is `w/2` pixels across and `h/2`
  // down, so laying glyphs out with a single isotropic scale (which is all
  // setTextGeometry could express) renders every string stretched by the
  // canvas's aspect ratio. Pass `xScale = height/width` for glyphs with the
  // font's own proportions. `setTextGeometry` is this with `xScale = 1`, so no
  // existing caller's output moves.
  int setTextGeometryX(double bufferId, double geometryId, const std::string& text,
                       double clipX, double clipY, double fontSize, double xScale) {
    if (!fontLoaded_) return -1;

    // Rasterize/pack any not-yet-present glyphs (marks the atlas dirty so the
    // textSDF backend re-uploads the R8 SDF texture on the next render).
    std::vector<std::uint32_t> cps;
    cps.reserve(text.size());
    for (unsigned char ch : text) cps.push_back(static_cast<std::uint32_t>(ch));
    if (!cps.empty()) atlas_.ensureGlyphs(cps.data(),
                                          static_cast<std::uint32_t>(cps.size()));

    // Layout the string into Glyph8 instances at the clip-space baseline.
    dc::TextLayoutResult layout = dc::layoutText(
        atlas_, text.c_str(), static_cast<float>(clipX),
        static_cast<float>(clipY), static_cast<float>(fontSize),
        static_cast<float>(atlas_.glyphPx()), static_cast<float>(xScale));

    // Write the instance bytes into the render store (the bytes the
    // DawnTextSdfBackend gathers per-glyph). Mirrors the d3_3 test's
    // store.setCpuData; these are CPU-computed, so they bypass ingest. Because
    // the buffer carries no ingest data, syncAllBuffers() leaves it untouched.
    const auto id = static_cast<dc::Id>(bufferId);
    if (layout.glyphCount > 0) {
      store_.setCpuData(
          id, layout.glyphInstances.data(),
          static_cast<std::uint32_t>(layout.glyphInstances.size() *
                                     sizeof(float)));
    } else {
      store_.setCpuData(id, nullptr, 0);
    }

    // Drive the geometry's vertexCount through the control plane (the textSDF
    // backend uses geo->vertexCount as the instance count for the non-indexed
    // path), keeping all scene mutation in CommandProcessor.
    cp_.applyJsonText(
        std::string(R"({"cmd":"setGeometryVertexCount","geometryId":)") +
        std::to_string(static_cast<long long>(geometryId)) +
        R"(,"vertexCount":)" + std::to_string(layout.glyphCount) + "}");

    return layout.glyphCount;
  }

  // Measure `text` at `fontSize` WITHOUT drawing it — ENC-1253.
  //
  // WHY THIS EXISTS. `setTextGeometry` lays a string out from a baseline ORIGIN
  // and returns only a glyph COUNT, and the glyph quads it writes go into the
  // render store (`store_.setCpuData`), which `getBufferBytes` — an ingest-store
  // reader — cannot see. So before this binding the browser could draw text and
  // had no way to learn how wide it was. Every alignment an axis needs is a
  // measurement: a price label RIGHT-aligned against the plot box's left edge, a
  // time label CENTRED on its tick, and D1's tier-1 assertion that label
  // bounding boxes are disjoint and inside the frame. Estimating the width from
  // the glyph count is how you get a chart whose labels overlap at some strings
  // and not others.
  //
  // It is the same loop `dc::layoutText` runs (TextLayout.hpp) at startX = 0,
  // baselineY = 0 — deliberately not an approximation of it — so
  // `measureText(s, f).advanceWidth` is exactly the cursor advance
  // `setTextGeometry(_, _, s, x, y, f)` would apply, and `inkMinX..inkMaxY` are
  // exactly the union of the glyphs' ink boxes, relative to (x, y) (the quads are wider by the SDF margin, ENC-1810).
  //
  // UNITS. `fontSize` is the text's ascent-to-descent height in CLIP units
  // (the atlas rasterizes at `glyphPx`, so the em box is exactly `glyphPx`
  // atlas pixels and every metric is scaled by `fontSize / glyphPx`); on an
  // `h`-tall target, `fontSize = 2 * wantedPx / h`. `xScale` matches
  // `setTextGeometryX` — pass `h / w` for glyphs with the font's own
  // proportions, 1 for the historical isotropic behaviour. `glyphPx` is
  // returned so a caller can check that arithmetic rather than assume it.
  //
  // Returns an object; `glyphCount` is -1 with no font loaded (mirroring
  // setTextGeometry) and every other field is then 0.
  emscripten::val measureText(const std::string& text, double fontSize,
                              double xScale) {
    emscripten::val out = emscripten::val::object();
    out.set("glyphPx", static_cast<double>(atlas_.glyphPx()));
    if (!fontLoaded_) {
      out.set("glyphCount", -1);
      out.set("advanceWidth", 0.0);
      out.set("inkMinX", 0.0);
      out.set("inkMaxX", 0.0);
      out.set("inkMinY", 0.0);
      out.set("inkMaxY", 0.0);
      return out;
    }

    std::vector<std::uint32_t> cps;
    cps.reserve(text.size());
    for (unsigned char ch : text) cps.push_back(static_cast<std::uint32_t>(ch));
    if (!cps.empty()) atlas_.ensureGlyphs(cps.data(),
                                          static_cast<std::uint32_t>(cps.size()));

    dc::TextLayoutResult layout = dc::layoutText(
        atlas_, text.c_str(), 0.0f, 0.0f, static_cast<float>(fontSize),
        static_cast<float>(atlas_.glyphPx()), static_cast<float>(xScale));

    // ENC-1810 — the union of the glyphs' INK boxes. The quads it would emit
    // are wider by each glyph's SDF margin (room for the AA ramp), which is
    // not text extent.
    float minX = 0.0f, maxX = 0.0f, minY = 0.0f, maxY = 0.0f;
    if (layout.glyphCount > 0) {
      minX = layout.inkMinX; maxX = layout.inkMaxX;
      minY = layout.inkMinY; maxY = layout.inkMaxY;
    }

    out.set("glyphCount", static_cast<int>(layout.glyphCount));
    out.set("advanceWidth", static_cast<double>(layout.advanceWidth));
    out.set("inkMinX", static_cast<double>(minX));
    out.set("inkMaxX", static_cast<double>(maxX));
    out.set("inkMinY", static_cast<double>(minY));
    out.set("inkMaxY", static_cast<double>(maxY));
    return out;
  }

  // ---- render: render(w,h) -> framebuffer readback ----------------------
  // Render the live scene into an offscreen RGBA8 target at (w,h) and read it
  // back so the TS wrapper can blit it onto the bound <canvas>. Brings up the
  // DawnSceneRenderer lazily on first call (device acquisition SUSPENDS via
  // ASYNCIFY). Returns 1 on success, negative on failure (renderMessage()
  // carries the reason). After a successful render the framebuffer is available
  // via framebuffer()/framebufferWidth()/framebufferHeight().
  int render(int w, int h) {
    renderMessage_.clear();
    if (w <= 0 || h <= 0) {
      renderMessage_ = "render: invalid size";
      return -1;
    }
    // ENC-1711 — a manifest's layout box resolves its pixel gutters against the
    // surface it is drawn on. O(1) when the size is unchanged or no `layout` is
    // declared; a refusal (an open beginFrame) leaves the last box and is retried
    // on the next render. ENC-1696: recorded BEFORE the renderer is required, so
    // the size a caller renders at is known to the layout (and the axes drawn
    // into it) even where no WebGPU adapter exists — node, a headless check.
    manifest_.setSurfaceSize(w, h);

    if (!ensureRenderer()) return -2;  // renderMessage_ set by ensureRenderer

    // Re-sync ALL non-empty ingest buffers into the store before the walk, in
    // case control commands (createBuffer with inline data) populated ingest_
    // without going through applyDataBatch. Cheap (setCpuData over a handful of
    // buffers); guarantees the render store mirrors ingest state.
    syncAllBuffers();

    dc::Stats s = renderer_->render(scene_, store_, w, h);
    lastWidth_ = w;
    lastHeight_ = h;

    // Capture per-frame stats and reset the per-frame accumulators.
    stats_.renderCpuMs = s.renderCpuMs;
    stats_.drawCalls = static_cast<int>(s.drawCalls);
    stats_.culledDrawCalls = static_cast<int>(s.culledDrawCalls);
    stats_.uploadedBytesThisFrame = static_cast<double>(s.uploadedBytesThisFrame);
    stats_.ingestedBytesThisFrame = static_cast<double>(ingestedBytesAccum_);
    stats_.activeBuffers = static_cast<int>(scene_.bufferIds().size());
    ingestedBytesAccum_ = 0;
    droppedBytesAccum_ = 0;

    // Read back the full framebuffer for the canvas blit (same as dc_webgpu_all).
    // ENC-1265 — timed separately from renderCpuMs. On the browser path this is
    // a full-target RGBA8 copy per frame and is expected to dominate at large
    // canvas sizes; folding it into one "ms" number is what made the old badge
    // undiagnosable.
    framebuffer_.assign(static_cast<std::size_t>(w) * h * 4u, 0);
    std::uint32_t gotW = 0, gotH = 0;
    const dc::WallClockMs readbackClock;
    bool fbOk = renderer_->device().readFramebufferRGBA(
        framebuffer_.data(), framebuffer_.size(), &gotW, &gotH);
    stats_.readbackMs = readbackClock.elapsedMs();
    fbW_ = gotW;
    fbH_ = gotH;
    if (!fbOk) {
      renderMessage_ = "render: framebuffer readback failed";
      return -3;
    }
    renderMessage_ = "rendered " + std::to_string(s.drawCalls) +
                     " draw calls on backend=" + renderer_->device().backendName();
    return 1;
  }

  // ---- ENC-591 (P0.3 — DE-RISK SPIKE): WebGPU compute self-test ---------
  // The gating question for the GPU-compute half of the GPU-Native Streaming
  // Grammar of Graphics project (Phases 4 & 6): does a WebGPU compute shader run
  // end-to-end through DynaCharting's WASM/browser path (emdawnwebgpu), not just
  // natively? This drives the SAME DawnDevice compute scaffolding the native
  // dc_uce_compute test does (createStorageBuffer + createComputePipeline +
  // dispatchCompute + readBuffer), but through the emdawnwebgpu device the
  // EngineHost already owns — so a headless-Chrome harness can call it and prove
  // compute reaches the browser GPU. Returns:
  //    n  : SUCCESS — every one of the `n` f32 elements was exactly doubled by a
  //         @compute @workgroup_size(64) kernel running on the browser's WebGPU.
  //    0  : the n<=0 no-op case.
  //   -1  : renderer/device bring-up failed (renderMessage() carries why).
  //   -2  : createComputePipeline failed (WGSL did not compile / pipeline build).
  //   -3  : dispatchCompute failed.
  //   -4  : readBuffer (map-pump readback) failed.
  //   -5  : a result element did not equal 2x its input (compute ran but wrong).
  // The kernel + correctness bar are byte-identical to the native test.
  int selfTestCompute(int n) {
    if (n <= 0) return 0;
    renderMessage_.clear();
    if (!ensureRenderer()) return -1;  // renderMessage_ set by ensureRenderer
    dc::DawnDevice& dev = renderer_->device();

    const std::uint32_t kN = static_cast<std::uint32_t>(n);
    std::vector<float> input(kN);
    for (std::uint32_t i = 0; i < kN; ++i) {
      input[i] = (static_cast<float>(i) - 500.0f) * 0.25f;
    }
    const std::size_t kBytes = static_cast<std::size_t>(kN) * sizeof(float);

    dc::BufferHandle storage =
        dev.createStorageBuffer(kBytes, input.data(), kBytes);
    if (!storage.valid()) {
      renderMessage_ = "selfTestCompute: createStorageBuffer failed";
      return -1;
    }

    // The trivial de-risk kernel: data[i] *= 2.0 (workgroup_size 64, <= the 256
    // WebGPU cap). Identical to core/tests/uce_compute_roundtrip.cpp.
    static const char* kWgsl =
        "@group(0) @binding(0) var<storage, read_write> data : array<f32>;\n"
        "@compute @workgroup_size(64)\n"
        "fn main(@builtin(global_invocation_id) gid : vec3<u32>) {\n"
        "  let i = gid.x;\n"
        "  if (i < arrayLength(&data)) { data[i] = data[i] * 2.0; }\n"
        "}\n";
    dc::ComputePipelineHandle pipe = dev.createComputePipeline(kWgsl, "main");
    if (!pipe.valid()) {
      renderMessage_ = "selfTestCompute: createComputePipeline failed";
      return -2;
    }

    const std::uint32_t kWgSize = 64;
    const std::uint32_t kGroups = (kN + kWgSize - 1) / kWgSize;
    if (!dev.dispatchCompute(pipe, {storage}, kGroups)) {
      renderMessage_ = "selfTestCompute: dispatchCompute failed";
      return -3;
    }

    std::vector<float> result(kN, -123.0f);
    if (!dev.readBuffer(storage, 0, kBytes,
                        reinterpret_cast<std::uint8_t*>(result.data()))) {
      renderMessage_ = "selfTestCompute: readBuffer failed";
      return -4;
    }

    for (std::uint32_t i = 0; i < kN; ++i) {
      if (result[i] != input[i] * 2.0f) {
        renderMessage_ = "selfTestCompute: element " + std::to_string(i) +
                         " not doubled (want " +
                         std::to_string(input[i] * 2.0f) + ", got " +
                         std::to_string(result[i]) + ")";
        return -5;
      }
    }
    renderMessage_ = "selfTestCompute: " + std::to_string(kN) +
                     " f32s doubled by WebGPU compute on backend=" +
                     dev.backendName();
    return static_cast<int>(kN);
  }

  // ---- pick: pick(w,h,x,y) -> drawItemId (0 == miss) --------------------
  // GPU color-ID pick at pixel (x,y) over the scene rendered at (w,h). Mirrors
  // EngineHost.pick (which returns { drawItemId, instanceIndex, rowId } | null);
  // the TS wrapper maps 0 -> null. Brings up the renderer lazily like render().
  //
  // ENC-1881: the rest of the DawnPickResult — the hit instance (for a manifest
  // mark, the row in its source's shown, sorted rows) and the durable row id —
  // is kept from the last pick and read with pickInstanceIndex()/pickRowId(),
  // which do not suspend. Every pick overwrites all three, a miss included, so
  // the caller reads them right after `pick` resolves, before another call can
  // enter (EngineHost.pickAsync holds its single-flight gate across both).
  //
  // ENC-1859: (x0, y0)-(x1, y1), inclusive and in the same (readback)
  // coordinates as (x, y), is the pointer's cell — the canvas pixels one CSS
  // pixel covers. A 1 px mark (points@1 / line2d@1) lit anywhere in it is hit;
  // every other mark only at (x, y). Pass x, y, x, y for an exact-pixel pick.
  double pick(int w, int h, int x, int y, int x0, int y0, int x1, int y1) {
    lastPick_ = dc::DawnPickResult{};
    if (w <= 0 || h <= 0) return 0;
    if (!ensureRenderer()) return 0;
    syncAllBuffers();
    lastPick_ = renderer_->renderPick(scene_, store_, w, h, x, y,
                                      dc::DawnPickCell{x0, y0, x1, y1}, nullptr);
    return static_cast<double>(lastPick_.drawItemId);
  }

  // DawnPickResult::instanceIndex of the last pick (-1 == none: a miss, or a
  // pipeline with no per-instance pass — lines, candles, points@1).
  int pickInstanceIndex() const { return lastPick_.instanceIndex; }
  // DawnPickResult::rowId of the last pick (-1 == none; a manifest mark
  // registers no PickInstanceTable rows, so it is -1 there — DC-L-1846).
  int pickRowId() const { return lastPick_.rowId; }

  // ---- lifecycle: dispose ------------------------------------------------
  // Tear down the renderer (frees the WebGPU device + pipelines). The scene /
  // ingest / store are plain CPU state freed with the object. Mirrors
  // EngineHost.shutdown/dispose.
  void dispose() {
    renderer_.reset();
    lastPick_ = dc::DawnPickResult{};
    framebuffer_.clear();
    fbW_ = fbH_ = 0;
  }

  // ---- framebuffer accessors (do not suspend) ---------------------------
  // typed_memory_view into the WASM heap; the JS caller slice()s it into a
  // standalone Uint8Array before the next render can realloc it.
  emscripten::val framebuffer() const {
    return emscripten::val(emscripten::typed_memory_view(
        framebuffer_.size(), framebuffer_.data()));
  }
  int framebufferWidth() const { return static_cast<int>(fbW_); }
  int framebufferHeight() const { return static_cast<int>(fbH_); }
  std::string renderMessage() const { return renderMessage_; }
  std::string backend() const {
    return renderer_ ? renderer_->device().backendName() : std::string();
  }

  // ---- stats -------------------------------------------------------------
  DcEngineStats stats() const { return stats_; }

  // ---- scene readback (diagnostics, mirrors DcCore) ---------------------
  int paneCount() const { return static_cast<int>(scene_.paneIds().size()); }
  int layerCount() const { return static_cast<int>(scene_.layerIds().size()); }
  int drawItemCount() const { return static_cast<int>(scene_.drawItemIds().size()); }
  int bufferCount() const { return static_cast<int>(scene_.bufferIds().size()); }
  int geometryCount() const { return static_cast<int>(scene_.geometryIds().size()); }
  std::string listResources() const { return cp_.listResourcesJson(); }

  // Read back a buffer's CPU bytes (lets node validation assert ingest results
  // byte-for-byte, reusing the ENC-505 pattern).
  emscripten::val getBufferBytes(double bufferId) const {
    auto id = static_cast<dc::Id>(bufferId);
    const std::uint8_t* data = ingest_.getBufferData(id);
    std::uint32_t size = ingest_.getBufferSize(id);
    return emscripten::val(emscripten::typed_memory_view(size, data));
  }
  double bufferSize(double bufferId) const {
    return static_cast<double>(
        ingest_.getBufferSize(static_cast<dc::Id>(bufferId)));
  }

  // ---- ENC-984: getSceneDocument(compact) -> SceneDocument JSON -----------
  // Export the LIVE scene as a SceneDocument JSON string — the structural half
  // of a save/snapshot. dc::serializeSceneDocument has existed and been
  // round-trip tested since D77 (d77_1/d79_1/d80_1) but had exactly one
  // non-test caller, the Dawn-gated gallery demo, and was never bound here: the
  // browser could build a chart and never read its structure back. This is that
  // binding, plus the Scene -> SceneDocument extraction it needs (this host
  // owns a Scene, not a document — see dc/document/SceneExport.hpp).
  //
  // RETURN SHAPE — a std::string, i.e. a COPIED JS string, deliberately NOT a
  // typed_memory_view like framebuffer()/getBufferBytes(). Those two return a
  // live view into the WASM heap that the very next render()/applyDataBatch()
  // invalidates, which is why both their callers must copy immediately (see the
  // Uint8Array.from in EngineHost.getBufferBytes). For a document that tradeoff
  // is backwards: it is kilobytes, read at save time rather than per frame, and
  // its whole purpose is to be HELD (stringified, stored, sent) across exactly
  // the operations that would dangle a view. Embind copies std::string into a
  // JS string at the call, so the result is owned by the caller and safe
  // forever; the caller also gets JSON.parse directly instead of having to
  // slice + TextDecode a byte view.
  //
  // The bytes behind the buffers are NOT inlined: the document carries each
  // buffer's byteLength, and the caller reads the contents with the existing
  // getBufferBytes(id). Structure here, bytes there.
  //
  // viewport width/height come from the last successful render() (0 before the
  // first one), which is the only place this host learns the surface size.
  std::string getSceneDocument(bool compact) const {
    dc::SceneDocument doc;
    dc::sceneToDocument(scene_, doc);
    doc.viewportWidth = lastWidth_;
    doc.viewportHeight = lastHeight_;
    return dc::serializeSceneDocument(doc, compact);
  }

  // ---- ENC-1693: the manifest layer (manifest-view-plan SPEC §3 (c), D1/D8) --
  // Three exports put the C++ view planner (Manifest v0 on the instruction
  // registry, EncodePass, TableStore, the scales) in the browser module. Before
  // them none of core/src/manifest, encode, data or scale contributed a single
  // function to this artifact (DC-L-1112). All three are thin marshalling over
  // dc::ManifestSceneBinding, whose logic is ctest-covered natively
  // (dc_enc1693_manifest_scene); this file is EMSCRIPTEN-gated.
  //
  // The manifest's scene objects live in a reserved id range
  // (ManifestSceneBinding::kIdBase, 0x70000000…) in this host's one Scene, so the
  // existing render()/pick() draw them with no change, and nothing the control
  // path (applyControl / applyDataBatch) created is touched (D7).

  // The instruction catalogue, generated from the registry the engine actually
  // dispatches through — byte-identical to docs/manifest/catalogue.json, which
  // validate-node.mjs asserts. Returned as a copied JS string (like
  // getSceneDocument). "" only if generation failed, which the native drift test
  // dc_enc1692_catalogue would already have caught.
  std::string manifestCatalogue() const {
    dc::CatalogueResult r = dc::catalogueJson(dc::InstructionRegistry::global());
    return r.ok ? r.text : std::string();
  }

  // Load a `dc-manifest/1` document. { ok } or { ok:false, error } where error
  // is "<Status>: <message>" and names the offending instruction / param / key /
  // ref (D8: unknown is an error, never ignored). A rejected manifest changes
  // nothing; an accepted one replaces the previous manifest view and its data.
  DcControlResult loadManifest(const std::string& jsonText) {
    return toControlResult(manifest_.load(jsonText));
  }

  // Append rows to the loaded manifest's data source `sourceId`. `columns` is a
  // plain JS object { columnName: ArrayLike<number> } (a typed array or an
  // array) naming EVERY declared column of the source, all the same length.
  // Values are numbers: f32/i32 as such, `timestamp` as integral epoch-ms (exact
  // to 2^53). The view is recompiled and its draw items replaced, so the next
  // render() draws the new rows. Full rebuild per call — O(Δ) append is ENC-1710.
  DcControlResult ingestColumns(const std::string& sourceId,
                                emscripten::val columns) {
    std::vector<dc::ManifestSceneBinding::ColumnValues> cols;
    if (columns.isNull() || columns.isUndefined() ||
        columns.typeOf().as<std::string>() != "object") {
      DcControlResult out;
      out.ok = false;
      out.error = "BadParam: ingestColumns: columns must be an object "
                  "{ name: ArrayLike<number> }";
      return out;
    }
    emscripten::val keys =
        emscripten::val::global("Object").call<emscripten::val>("keys", columns);
    const unsigned n = keys["length"].as<unsigned>();
    cols.reserve(n);
    for (unsigned i = 0; i < n; ++i) {
      dc::ManifestSceneBinding::ColumnValues c;
      c.name = keys[i].as<std::string>();
      emscripten::val v = columns[c.name];
      // Only a numeric typed array or an array of numbers. convertJSArrayTo-
      // NumberVector would otherwise coerce: a string becomes one row per
      // character, null becomes 0, "x" becomes NaN, and a BigInt64Array throws a
      // JS TypeError instead of returning { ok:false }.
      std::string bad = checkNumericColumn(v);
      if (!bad.empty()) {
        DcControlResult out;
        out.ok = false;
        out.error = "BadParam: ingestColumns: column '" + c.name + "' " + bad;
        return out;
      }
      c.values = emscripten::convertJSArrayToNumberVector<double>(v);
      cols.push_back(std::move(c));
    }
    return toControlResult(manifest_.ingestColumns(sourceId, cols));
  }

  // ENC-1696 — device px per layout px (pass window.devicePixelRatio). A
  // manifest's gutters, axis fonts and line widths are layout px, so its axes
  // keep their size on a high-DPI canvas. Default 1. { ok } or { ok:false,
  // error } for a ratio outside (0, 16].
  DcControlResult setPixelRatio(double ratio) {
    return toControlResult(manifest_.setPixelRatio(ratio));
  }

  // ENC-1696 — what the last manifest guide (axis) redraw reported, as a JSON
  // array of strings: a tick label that did not fit its gutter and was not
  // drawn, or no font loaded (labels and titles wait for loadFont). "[]" when
  // all is well. Furniture never fails an ingest; this is where it says so.
  std::string guideWarnings() const {
    std::string out = "[";
    bool first = true;
    for (const auto& w : manifest_.guideWarnings()) {
      if (!first) out += ",";
      first = false;
      out += "\"";
      for (char c : w) {
        if (c == '"' || c == '\\') { out += '\\'; out += c; }
        else if (static_cast<unsigned char>(c) < 0x20) out += ' ';
        else out += c;
      }
      out += "\"";
    }
    return out + "]";
  }

  // ENC-1796 — the font the loaded manifest declares (`font.resource@1`'s
  // `src`), "" when none. The engine never fetches it: EngineHost resolves it
  // after an accepted loadManifest and loads the bytes with loadFont.
  std::string manifestFont() const { return manifest_.fontRequest(); }

  // ENC-1698 — move the manifest view's X window locally (SPEC D5, D10; §5 Q5):
  // {"op":"pan","dx":f} | {"op":"zoom","factor":k,"anchor":a} | {"op":"reset"},
  // fractions of the current window (a drag of p px over a w px plot box is
  // dx = -p / w). Over discovered space this rewrites transforms only — no
  // re-encode — and the camera never leaves the client.
  DcControlResult setViewportInput(const std::string& json) {
    return toControlResult(manifest_.setViewportInput(json));
  }

  // ENC-1743 — remove the manifest view: every scene object the manifest made,
  // the manifest itself, its registered stream schemas and the drop counters
  // (ManifestSceneBinding::clear). The recipe/control path's objects are not
  // touched (D7). The browser calls it on embassy's
  // {"type":"view-manifest-cleared"} frame (a manifest DELETE, ENC-1701).
  // Refused, changing nothing, while a beginFrame transaction is open — like
  // every other manifest call: clear()'s deletes would join the caller's frame
  // while its store/flag resets cannot be rolled back with it.
  DcControlResult clearManifest() {
    if (cp_.inFrame()) {
      DcControlResult r;
      r.ok = false;
      r.error = "BadParam: clearManifest: a beginFrame transaction is open; call it after commitFrame";
      return r;
    }
    manifest_.clear();
    DcControlResult r;
    r.ok = true;
    return r;
  }

  // ENC-1698 — the view window as JSON (copied string): {loaded, xScale,
  // active, following, x0, x1, extent, transform:{sx,tx}}.
  std::string viewportState() const { return manifest_.viewportJson(); }

  // ENC-1795 — play frames along a declared key (play.frames@1, chart-fill
  // SPEC D-z): {"op":"seek","frame":n} | {"op":"step","by":k} |
  // {"op":"live"}. The engine reads no clock: the host steps at its own pace
  // to play, and seeks to scrub.
  DcControlResult setPlayInput(const std::string& json) {
    return toControlResult(manifest_.setPlayInput(json));
  }
  // The play state as JSON (copied string; ManifestSceneBinding::playJson).
  std::string playState() const { return manifest_.playJson(); }
  // ENC-1891 — DIAGNOSTIC / TEST ONLY: a read-only copy of the merged keyed
  // state of every KEYED source of `stream` (key tuples exact, watermarks,
  // field values), as ManifestSceneBinding::diagnosticKeyedStateJson. Changes
  // nothing and renders nothing; for conformance checks (ENC-1791), never for
  // drawing.
  std::string diagnosticKeyedState(const std::string& stream) const {
    return dc::ManifestSceneBinding::diagnosticKeyedStateJson(
        manifest_.diagnosticKeyedState(stream));
  }

  // ENC-1698 — read a RENDER-store buffer (what the renderer draws), and its
  // content version. getBufferBytes() reads the ingest store, which never holds
  // compiled bytes (the manifest's vertex buffers, setTextGeometry's glyphs), so
  // without these "a pan does not re-encode" could not be checked against the
  // shipped module. A live view like getBufferBytes(): copy it before the next
  // call into the module. The version moves on every write, equal bytes or not.
  emscripten::val getRenderBufferBytes(double bufferId) const {
    const auto id = static_cast<dc::Id>(bufferId);
    return emscripten::val(
        emscripten::typed_memory_view(store_.getCpuDataSize(id), store_.getCpuData(id)));
  }
  double renderBufferVersion(double bufferId) const {
    return static_cast<double>(store_.getCpuDataVersion(static_cast<dc::Id>(bufferId)));
  }

  // ---- ENC-1695: streams bound by bufferId (SPEC D2, D3, D9) --------------
  // Thin marshalling over ManifestSceneBinding::registerStreamSchema /
  // ingestFrame (ctest: dc_enc1695_source_stream).

  // Register one StreamSchema: the `schema` object of the agent's
  // {"type":"stream-schema","schema":…} text frame, passed as a JSON string.
  // { ok } or { ok:false, error } naming what was refused.
  DcControlResult registerStreamSchema(const std::string& jsonText) {
    return toControlResult(manifest_.registerStreamSchema(jsonText));
  }

  // Ingest one binary dataplane frame (a Uint8Array of one or more 13-byte-
  // header records). Records on a bufferId bound by a schema are de-interleaved
  // into the manifest's source.stream@1 columns; a frame on an unregistered
  // bufferId is counted and dropped (droppedFrames / the cumulative counters),
  // never guessed. These bytes never enter the control path's IngestProcessor.
  DcFrameResult ingestFrame(emscripten::val bytes) {
    DcFrameResult out;
    if (!bytes.instanceof(emscripten::val::global("Uint8Array"))) {
      out.ok = false;
      out.error = "BadParam: ingestFrame: pass the frame as a Uint8Array";
      return out;
    }
    const std::vector<std::uint8_t> buf =
        emscripten::convertJSArrayToNumberVector<std::uint8_t>(bytes);
    const dc::ManifestSceneBinding::FrameResult r =
        manifest_.ingestFrame(buf.data(), buf.size());
    out.ok = r.result.ok();
    if (!out.ok)
      out.error = std::string(dc::toString(r.result.status)) + ": " + r.result.message;
    else
      ingestedBytesAccum_ += r.ingestedBytes;
    out.ingestedRecords = static_cast<double>(r.ingestedRecords);
    out.droppedFrames = static_cast<double>(r.droppedFrames);
    out.droppedUnregisteredFrames = static_cast<double>(manifest_.droppedUnregisteredFrames());
    out.droppedUnboundFrames = static_cast<double>(manifest_.droppedUnboundFrames());
    out.extents = dc::ManifestSceneBinding::extentsJson(r.extents);
    return out;
  }

  // ---- ENC-1718: discover.* — rediscovery (SPEC D10, §2.3) ----------------
  // Transport-agnostic: the host polls for region requests and answers each
  // with ingestRegion. Nothing on the wire calls these yet (SPEC §5 Q10/Q11).

  // Take (and clear) the queued region requests, as a JSON array (a copied
  // string): [{"id":n,"source":"…","stream":"…","x0":a,"x1":b}, …], x in bar
  // ordinals, half-open. Queued when the view enters a source's undiscovered
  // space under discover.onEnter@1; a request in flight is not repeated.
  // ENC-1785: a KEYED source's request adds "ranges" (protojson KeyRange over
  // its discover key, inclusive, own units; x0/x1 are then its step counts),
  // answered with ingestRegionRanges.
  std::string takeRegionRequests() { return manifest_.takeRegionRequestsJson(); }

  // Ingest region [x0, x1) of stream `stream`: `records` is a Uint8Array of
  // whole D9 records [x][fields…] (f32 LE, no 13-byte frame header). An empty
  // array marks the region discovered-and-empty. { ok, error, ingestedRecords,
  // replacedRows }.
  DcRegionResult ingestRegion(const std::string& stream, double x0, double x1,
                              emscripten::val records) {
    DcRegionResult out;
    if (!records.instanceof(emscripten::val::global("Uint8Array"))) {
      out.ok = false;
      out.error = "BadParam: ingestRegion: pass the records as a Uint8Array";
      return out;
    }
    const std::vector<std::uint8_t> buf =
        emscripten::convertJSArrayToNumberVector<std::uint8_t>(records);
    const dc::ManifestSceneBinding::RegionResult r =
        manifest_.ingestRegion(stream, x0, x1, buf.data(), buf.size());
    out.ok = r.result.ok();
    if (!out.ok)
      out.error = std::string(dc::toString(r.result.status)) + ": " + r.result.message;
    else
      ingestedBytesAccum_ += buf.size();
    out.ingestedRecords = static_cast<double>(r.ingestedRecords);
    out.replacedRows = static_cast<double>(r.replacedRows);
    out.parsedRecords = static_cast<double>(r.parsedRecords);
    return out;
  }

  // ENC-1785 — answer a region of a KEYED stream (chart-fill SPEC D-l, D-s):
  // `rangesJson` is a JSON array of protojson KeyRange (treaty dataplane.v1),
  // exactly the `ranges` the request carried; a key not named is unbounded.
  // `records` is a Uint8Array of whole KEYED records (no frame header). An
  // empty array marks the region discovered-and-empty: it is not asked again.
  DcRegionResult ingestRegionRanges(const std::string& stream, const std::string& rangesJson,
                                    emscripten::val records) {
    DcRegionResult out;
    if (!records.instanceof(emscripten::val::global("Uint8Array"))) {
      out.ok = false;
      out.error = "BadParam: ingestRegionRanges: pass the records as a Uint8Array";
      return out;
    }
    const std::vector<std::uint8_t> buf =
        emscripten::convertJSArrayToNumberVector<std::uint8_t>(records);
    const dc::ManifestSceneBinding::RegionResult r =
        manifest_.ingestRegionRanges(stream, rangesJson, buf.data(), buf.size());
    out.ok = r.result.ok();
    if (!out.ok)
      out.error = std::string(dc::toString(r.result.status)) + ": " + r.result.message;
    else
      ingestedBytesAccum_ += buf.size();
    out.ingestedRecords = static_cast<double>(r.ingestedRecords);
    out.replacedRows = static_cast<double>(r.replacedRows);
    out.parsedRecords = static_cast<double>(r.parsedRecords);
    return out;
  }

  // ENC-1884 — the same reply in parts (chart-fill SPEC D-q: the region fills
  // in as it streams). addRegionRecords merges one chunk of a KEYED region's
  // records (held to `rangesJson`, the reply header's ranges) and draws it; it
  // discovers nothing and retires no request. answerRegion ends the reply:
  // its ranges are discovered (empty where no record came) and every request
  // they overlap is retired; it adds no records. ingestRegionRanges(records)
  // == addRegionRecords(records) then answerRegion.
  DcRegionResult addRegionRecords(const std::string& stream, const std::string& rangesJson,
                                  emscripten::val records) {
    DcRegionResult out;
    if (!records.instanceof(emscripten::val::global("Uint8Array"))) {
      out.ok = false;
      out.error = "BadParam: addRegionRecords: pass the records as a Uint8Array";
      return out;
    }
    const std::vector<std::uint8_t> buf =
        emscripten::convertJSArrayToNumberVector<std::uint8_t>(records);
    const dc::ManifestSceneBinding::RegionResult r =
        manifest_.addRegionRecords(stream, rangesJson, buf.data(), buf.size());
    out.ok = r.result.ok();
    if (!out.ok)
      out.error = std::string(dc::toString(r.result.status)) + ": " + r.result.message;
    else
      ingestedBytesAccum_ += buf.size();
    out.ingestedRecords = static_cast<double>(r.ingestedRecords);
    out.replacedRows = static_cast<double>(r.replacedRows);
    out.parsedRecords = static_cast<double>(r.parsedRecords);
    return out;
  }

  DcRegionResult answerRegion(const std::string& stream, const std::string& rangesJson) {
    return regionOut(manifest_.answerRegion(stream, rangesJson), 0);
  }

  // ENC-1916 — the same three calls naming the requests they answer:
  // `idsJson` is a JSON array of the `id`s takeRegionRequests gave (one, or
  // several the host merged into one ask). A chunk or answer whose requests
  // are all closed (answered, or superseded by a reload, a clear or a changed
  // discover key) is ignored and reports `stale: true`. Bound under the same
  // names as the forms without ids (Embind overloads by argument count).
  DcRegionResult ingestRegionRangesFor(const std::string& stream, const std::string& rangesJson,
                                       emscripten::val records, const std::string& idsJson) {
    std::vector<std::uint8_t> buf;
    if (!recordsOf(records, "ingestRegionRanges", buf)) return badRecords("ingestRegionRanges");
    return regionOut(manifest_.ingestRegionRanges(stream, rangesJson, buf.data(), buf.size(), idsJson),
                     buf.size());
  }
  DcRegionResult addRegionRecordsFor(const std::string& stream, const std::string& rangesJson,
                                     emscripten::val records, const std::string& idsJson) {
    std::vector<std::uint8_t> buf;
    if (!recordsOf(records, "addRegionRecords", buf)) return badRecords("addRegionRecords");
    return regionOut(manifest_.addRegionRecords(stream, rangesJson, buf.data(), buf.size(), idsJson),
                     buf.size());
  }
  DcRegionResult answerRegionFor(const std::string& stream, const std::string& rangesJson,
                                 const std::string& idsJson) {
    return regionOut(manifest_.answerRegion(stream, rangesJson, idsJson), 0);
  }

private:
  static bool recordsOf(const emscripten::val& records, const char*, std::vector<std::uint8_t>& buf) {
    if (!records.instanceof(emscripten::val::global("Uint8Array"))) return false;
    buf = emscripten::convertJSArrayToNumberVector<std::uint8_t>(records);
    return true;
  }
  static DcRegionResult badRecords(const char* who) {
    DcRegionResult out;
    out.ok = false;
    out.error = std::string("BadParam: ") + who + ": pass the records as a Uint8Array";
    return out;
  }
  // A stale call merged nothing, so its bytes are not counted as ingested.
  DcRegionResult regionOut(const dc::ManifestSceneBinding::RegionResult& r, std::size_t bytes) {
    DcRegionResult out;
    out.ok = r.result.ok();
    if (!out.ok)
      out.error = std::string(dc::toString(r.result.status)) + ": " + r.result.message;
    else if (!r.stale)
      ingestedBytesAccum_ += bytes;
    out.ingestedRecords = static_cast<double>(r.ingestedRecords);
    out.replacedRows = static_cast<double>(r.replacedRows);
    out.parsedRecords = static_cast<double>(r.parsedRecords);
    out.stale = r.stale;
    return out;
  }

public:

private:
  // "" when `v` is a numeric typed array (not BigInt) or an Array whose every
  // element is a JS number; otherwise why it is not.
  static std::string checkNumericColumn(const emscripten::val& v) {
    using emscripten::val;
    if (val::global("ArrayBuffer").call<bool>("isView", v)) {
      const std::string ctor = v["constructor"]["name"].as<std::string>();
      if (ctor == "BigInt64Array" || ctor == "BigUint64Array")
        return "is a " + ctor + "; pass numbers (epoch-ms timestamps are exact to 2^53)";
      if (ctor == "DataView") return "is a DataView; pass a typed array or an array";
      return "";
    }
    if (!val::global("Array").call<bool>("isArray", v))
      return "must be a typed array or an array of numbers";
    const unsigned len = v["length"].as<unsigned>();
    for (unsigned i = 0; i < len; ++i) {
      if (v[i].typeOf().as<std::string>() != "number")
        return "row " + std::to_string(i) + " is not a number";
    }
    return "";
  }

  static DcControlResult toControlResult(const dc::ManifestResult& r) {
    DcControlResult out;
    out.ok = r.ok();
    if (!r.ok()) out.error = std::string(dc::toString(r.status)) + ": " + r.message;
    return out;
  }

  // Bring up the DawnSceneRenderer on first use (device acquisition SUSPENDS via
  // ASYNCIFY in the browser). No atlas / textures supplied, so textSDF@1 /
  // texturedQuad@1 are skipped (the other 8 pipelines register) — identical to
  // dc_webgpu_all. Returns false (renderMessage_ set) if device/pipeline init
  // fails.
  bool ensureRenderer() {
    if (renderer_) return true;
    // ENC-532: supply the in-memory TextureSource so texturedQuad@1 registers
    // and can sample browser-uploaded colormap pixels (setTexturePixels).
    // ENC-589: ALSO supply the glyph atlas so textSDF@1 registers and the
    // DawnTextSdfBackend uploads the R8 SDF atlas + renders the Glyph8 instances
    // produced by setTextGeometry. Both resources are owned by this host and
    // outlive the renderer; the backends hold them non-owning.
    renderer_ = std::make_unique<dc::DawnSceneRenderer>(&atlas_, &textureSource_);
    if (!renderer_->init()) {
      renderMessage_ =
          "DawnSceneRenderer::init failed: " + renderer_->errorMessage();
      renderer_.reset();
      return false;
    }
    return true;
  }

  // Push every non-empty ingest buffer's current bytes into the render store.
  void syncAllBuffers() {
    for (dc::Id id : scene_.bufferIds()) {
      const auto* data = ingest_.getBufferData(id);
      auto size = ingest_.getBufferSize(id);
      if (data && size > 0) store_.setCpuData(id, data, size);
    }
  }

  dc::Scene scene_{};
  dc::ResourceRegistry reg_{};
  dc::CommandProcessor cp_;
  dc::IngestProcessor ingest_{};
  dc::CpuBufferStore store_{};
  // ENC-532: CPU pixels for texturedQuad@1, keyed by textureId. Owned here so it
  // outlives renderer_ (the backend references it non-owning). Declared BEFORE
  // renderer_ so it is destroyed AFTER it.
  MemTextureSource textureSource_{};
  // ENC-589: the SDF glyph atlas for textSDF@1. Owned here so it outlives
  // renderer_ (the DawnTextSdfBackend references it non-owning). Declared BEFORE
  // renderer_ so it is destroyed AFTER it, same lifetime rule as textureSource_.
  dc::GlyphAtlas atlas_{};
  bool fontLoaded_{false};
  std::unique_ptr<dc::DawnSceneRenderer> renderer_;

  std::vector<std::uint8_t> framebuffer_;
  std::uint32_t fbW_{0};
  std::uint32_t fbH_{0};
  int lastWidth_{0};
  int lastHeight_{0};
  std::string renderMessage_;
  dc::DawnPickResult lastPick_;  // ENC-1881: the last pick's full result

  DcEngineStats stats_{};
  std::uint64_t ingestedBytesAccum_{0};
  std::uint64_t droppedBytesAccum_{0};

  // ENC-1693 — declared LAST: it holds references to cp_, scene_ and store_,
  // and is destroyed first.
  dc::ManifestSceneBinding manifest_{cp_, scene_, store_};
};

}  // namespace

EMSCRIPTEN_BINDINGS(dc_engine_host) {
  namespace em = emscripten;

  em::value_object<DcControlResult>("DcControlResult")
      .field("ok", &DcControlResult::ok)
      .field("error", &DcControlResult::error);

  em::value_object<DcFrameResult>("DcFrameResult")
      .field("ok", &DcFrameResult::ok)
      .field("error", &DcFrameResult::error)
      .field("ingestedRecords", &DcFrameResult::ingestedRecords)
      .field("droppedFrames", &DcFrameResult::droppedFrames)
      .field("droppedUnregisteredFrames", &DcFrameResult::droppedUnregisteredFrames)
      .field("droppedUnboundFrames", &DcFrameResult::droppedUnboundFrames)
      .field("extents", &DcFrameResult::extents);

  em::value_object<DcRegionResult>("DcRegionResult")
      .field("ok", &DcRegionResult::ok)
      .field("error", &DcRegionResult::error)
      .field("ingestedRecords", &DcRegionResult::ingestedRecords)
      .field("replacedRows", &DcRegionResult::replacedRows)
      .field("parsedRecords", &DcRegionResult::parsedRecords)
      .field("stale", &DcRegionResult::stale);

  em::value_object<DcEngineStats>("DcEngineStats")
      .field("renderCpuMs", &DcEngineStats::renderCpuMs)
      .field("readbackMs", &DcEngineStats::readbackMs)
      .field("drawCalls", &DcEngineStats::drawCalls)
      .field("culledDrawCalls", &DcEngineStats::culledDrawCalls)
      .field("ingestedBytesThisFrame", &DcEngineStats::ingestedBytesThisFrame)
      .field("uploadedBytesThisFrame", &DcEngineStats::uploadedBytesThisFrame)
      .field("activeBuffers", &DcEngineStats::activeBuffers);

  em::class_<DcEngineHost>("DcEngineHost")
      .constructor<>()
      .function("applyControl", &DcEngineHost::applyControl)
      .function("applyDataBatch", &DcEngineHost::applyDataBatch)
      .function("setTexturePixels", &DcEngineHost::setTexturePixels)
      .function("loadFont", &DcEngineHost::loadFont)
      .function("setTextGeometry", &DcEngineHost::setTextGeometry)
      .function("setTextGeometryX", &DcEngineHost::setTextGeometryX)
      .function("measureText", &DcEngineHost::measureText)
      .function("render", &DcEngineHost::render)
      .function("selfTestCompute", &DcEngineHost::selfTestCompute)
      .function("pick", &DcEngineHost::pick)
      .function("pickInstanceIndex", &DcEngineHost::pickInstanceIndex)
      .function("pickRowId", &DcEngineHost::pickRowId)
      .function("dispose", &DcEngineHost::dispose)
      .function("framebuffer", &DcEngineHost::framebuffer)
      .function("framebufferWidth", &DcEngineHost::framebufferWidth)
      .function("framebufferHeight", &DcEngineHost::framebufferHeight)
      .function("renderMessage", &DcEngineHost::renderMessage)
      .function("backend", &DcEngineHost::backend)
      .function("stats", &DcEngineHost::stats)
      .function("paneCount", &DcEngineHost::paneCount)
      .function("layerCount", &DcEngineHost::layerCount)
      .function("drawItemCount", &DcEngineHost::drawItemCount)
      .function("bufferCount", &DcEngineHost::bufferCount)
      .function("geometryCount", &DcEngineHost::geometryCount)
      .function("listResources", &DcEngineHost::listResources)
      .function("getBufferBytes", &DcEngineHost::getBufferBytes)
      .function("bufferSize", &DcEngineHost::bufferSize)
      .function("getSceneDocument", &DcEngineHost::getSceneDocument)
      // ENC-1693 — the manifest layer.
      .function("manifestCatalogue", &DcEngineHost::manifestCatalogue)
      .function("loadManifest", &DcEngineHost::loadManifest)
      .function("ingestColumns", &DcEngineHost::ingestColumns)
      // ENC-1696 — manifest axes: high-DPI sizing, and what they could not draw.
      .function("setPixelRatio", &DcEngineHost::setPixelRatio)
      .function("guideWarnings", &DcEngineHost::guideWarnings)
      // ENC-1796 — the font the manifest declares, for the host to resolve.
      .function("manifestFont", &DcEngineHost::manifestFont)
      // ENC-1695 — streams bound by bufferId.
      .function("registerStreamSchema", &DcEngineHost::registerStreamSchema)
      .function("ingestFrame", &DcEngineHost::ingestFrame)
      // ENC-1743 — remove the manifest view (manifest DELETE).
      .function("clearManifest", &DcEngineHost::clearManifest)
      // ENC-1698 — local pan / zoom / reset of the manifest view.
      .function("setViewportInput", &DcEngineHost::setViewportInput)
      .function("viewportState", &DcEngineHost::viewportState)
      // ENC-1795 — play / scrub the frames of a play.frames@1 view.
      .function("setPlayInput", &DcEngineHost::setPlayInput)
      .function("playState", &DcEngineHost::playState)
      // ENC-1891 — diagnostic/test only: the merged keyed state, read-only.
      .function("diagnosticKeyedState", &DcEngineHost::diagnosticKeyedState)
      .function("getRenderBufferBytes", &DcEngineHost::getRenderBufferBytes)
      .function("renderBufferVersion", &DcEngineHost::renderBufferVersion)
      // ENC-1718 — discover.*: region requests out, region records in.
      .function("takeRegionRequests", &DcEngineHost::takeRegionRequests)
      .function("ingestRegion", &DcEngineHost::ingestRegion)
      .function("ingestRegionRanges", &DcEngineHost::ingestRegionRanges)
      // ENC-1884 — a region reply in parts: records per chunk, then the answer.
      .function("addRegionRecords", &DcEngineHost::addRegionRecords)
      .function("answerRegion", &DcEngineHost::answerRegion)
      // ENC-1916: the same, naming their requests (one more argument).
      .function("ingestRegionRanges", &DcEngineHost::ingestRegionRangesFor)
      .function("addRegionRecords", &DcEngineHost::addRegionRecordsFor)
      .function("answerRegion", &DcEngineHost::answerRegionFor);
}
