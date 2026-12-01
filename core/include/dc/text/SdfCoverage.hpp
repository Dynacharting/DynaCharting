#pragma once
// ENC-1810 — the textSDF@1 coverage rule, single-sourced between the WGSL
// fragment (DawnTextSdfBackend.cpp) and the default-build test that pins it
// (dc_enc1810_sdf_text_aa).
//
// THE RULE. An SDF sample `val` (0..1, 0.5 on the outline) becomes coverage by
// a linear ramp exactly ONE SCREEN PIXEL wide, centred on the outline:
//
//     coverage = clamp((val - 0.5) / |grad val| + 0.5, 0, 1)
//
// where |grad val| is the field's change per screen pixel — in the shader
// length(vec2(dpdx(val), dpdy(val))). (val - 0.5) / |grad| is then the signed
// distance to the edge in screen px, and a box-filtered straight edge covers
// 0.5 + d of the pixel. The width follows the text's on-screen size, the atlas
// glyphPx and the SDF spread on its own, so no size is privileged.
//
// WHAT IT REPLACED. smoothstep(0.45, 0.55, val): a FIXED band in field units.
// With the 48 px atlas that band is a fixed number of ATLAS px, so on screen it
// shrinks with the text — ~0.65 px at 13 px, under one pixel, which is a hard
// edge with almost no partial-coverage pixels: "Price" drew as "Pricc".
// `kLegacyBandLo/Hi` keep the old band for the test's negative control.
//
// The gradient floor only avoids a divide by zero where the field is flat (a
// stroke's ridge, or the clamped far field); there the sample is far from 0.5
// and the clamp decides.
#include <algorithm>

#define DC_TEXTSDF_EDGE 0.5
#define DC_TEXTSDF_MIN_GRAD 1e-4
#define DC_TEXTSDF_STR2(x) #x
#define DC_TEXTSDF_STR(x) DC_TEXTSDF_STR2(x)

// The WGSL body: `val` (f32) in scope -> `let a : f32` coverage.
#define DC_TEXTSDF_COVERAGE_WGSL                                                  \
  "  let grad = length(vec2<f32>(dpdx(val), dpdy(val)));\n"                       \
  "  let a = clamp((val - " DC_TEXTSDF_STR(DC_TEXTSDF_EDGE) ") / max(grad, "      \
  DC_TEXTSDF_STR(DC_TEXTSDF_MIN_GRAD) ") + 0.5, 0.0, 1.0);\n"

namespace dc {

// C++ mirror of DC_TEXTSDF_COVERAGE_WGSL; `gradPerPx` is |grad val| per screen px.
inline float sdfCoverage(float val, float gradPerPx) {
  const float g = std::max(gradPerPx, static_cast<float>(DC_TEXTSDF_MIN_GRAD));
  return std::clamp((val - static_cast<float>(DC_TEXTSDF_EDGE)) / g + 0.5f, 0.0f, 1.0f);
}

// The pre-ENC-1810 band, for negative controls only.
constexpr float kLegacyBandLo = 0.45f;
constexpr float kLegacyBandHi = 0.55f;
inline float legacySdfCoverage(float val) {
  const float t = std::clamp((val - kLegacyBandLo) / (kLegacyBandHi - kLegacyBandLo), 0.0f, 1.0f);
  return t * t * (3.0f - 2.0f * t);
}

}  // namespace dc
