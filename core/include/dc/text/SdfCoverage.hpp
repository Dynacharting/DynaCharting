#pragma once
// ENC-1810 — the textSDF@1 coverage rule and the SDF encoding it reads,
// single-sourced between GlyphAtlas (which writes the field), the WGSL fragment
// in DawnTextSdfBackend.cpp (which reads it) and the default-build test that
// pins both (dc_enc1810_sdf_text_aa).
//
// THE ENCODING. Each atlas texel holds the exact Euclidean distance to the
// glyph outline (stbtt_GetGlyphSDF): 128/255 on the outline, inside higher, and
// DC_TEXTSDF_SPREAD texels to full scale either side, so the field changes by
// kSdfValuePerTexel per texel everywhere except on a stroke's centre ridge and
// in the clamped far field. Every glyph cell carries DC_TEXTSDF_SPREAD texels
// of margin around the ink (GlyphInfo::pad).
//
// THE RULE. An SDF sample `val` becomes coverage by a linear ramp exactly ONE
// SCREEN PIXEL wide, centred on the outline:
//
//     coverage = clamp((val - 0.5) / (kSdfValuePerTexel * texelsPerPx) + 0.5, 0, 1)
//
// (val - 0.5) / (kSdfValuePerTexel * texelsPerPx) is the signed distance to the
// outline in screen px, and a box-filtered straight edge covers 0.5 + d of the
// pixel. texelsPerPx is how many atlas texels one screen pixel spans, from the
// screen-space derivatives of the atlas UV (isotropic RMS of the two axes;
// glyph quads are similarities since ENC-1253's xScale). The width therefore
// follows the text's on-screen size and the atlas glyphPx on its own.
//
// WHY NOT dpdx/dpdy OF THE SAMPLE. That is the textbook fwidth(val) form, and
// it was tried first here: across a stroke about one pixel wide the 2x2-quad
// difference straddles the centre ridge and cancels, the width collapses to
// ~0, and the stroke draws hard-edged — '1' and the stem of 'P' at 13 px. The
// UV derivative has no ridge; the field's slope is a constant of the encoding.
//
// WHAT IT REPLACED. smoothstep(0.45, 0.55, val): a FIXED band in field units,
// i.e. a fixed number of ATLAS px, so on screen it shrank with the text — ~0.65
// px at 13 px, under one pixel, which is a hard edge with almost no partial-
// coverage pixels: "Price" drew as "Pricc". `legacySdfCoverage` keeps it for
// the test's negative control only.
#include <algorithm>

#define DC_TEXTSDF_SPREAD 8
#define DC_TEXTSDF_STR2(x) #x
#define DC_TEXTSDF_STR(x) DC_TEXTSDF_STR2(x)

// The WGSL body: `val` (f32), `uv` (vec2<f32>) and `u_atlas` in scope ->
// `let a : f32` coverage.
#define DC_TEXTSDF_COVERAGE_WGSL                                                     \
  "  let texel = uv * vec2<f32>(textureDimensions(u_atlas));\n"                      \
  "  let tdx = dpdx(texel);\n"                                                       \
  "  let tdy = dpdy(texel);\n"                                                       \
  "  let texelsPerPx = sqrt(0.5 * (dot(tdx, tdx) + dot(tdy, tdy)));\n"               \
  "  let perPx = max((127.0 / 255.0 / " DC_TEXTSDF_STR(DC_TEXTSDF_SPREAD) ".0) * "   \
  "texelsPerPx, 1e-6);\n"                                                            \
  "  let a = clamp((val - 128.0 / 255.0) / perPx + 0.5, 0.0, 1.0);\n"

namespace dc {

constexpr unsigned kSdfSpreadTexels = DC_TEXTSDF_SPREAD;
constexpr float kSdfEdgeValue = 128.0f / 255.0f;
constexpr float kSdfValuePerTexel = 127.0f / 255.0f / static_cast<float>(DC_TEXTSDF_SPREAD);

// C++ mirror of DC_TEXTSDF_COVERAGE_WGSL.
inline float sdfCoverage(float val, float texelsPerPx) {
  const float perPx = std::max(kSdfValuePerTexel * texelsPerPx, 1e-6f);
  return std::clamp((val - kSdfEdgeValue) / perPx + 0.5f, 0.0f, 1.0f);
}

// The pre-ENC-1810 band, for negative controls only.
inline float legacySdfCoverage(float val) {
  const float t = std::clamp((val - 0.45f) / 0.1f, 0.0f, 1.0f);
  return t * t * (3.0f - 2.0f * t);
}

}  // namespace dc
