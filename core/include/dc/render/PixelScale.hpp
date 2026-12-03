#pragma once
// ENC-1815 — the two pixel sizes a draw item has no field for, scaled by its
// `pxScale` (device px per layout px; dc/scene/Types.hpp).
//
// ENC-1813 made the device pixel ratio reach every pixel-sized draw-item field
// (lineWidth, dash/gap, cornerRadius, pointSize). Two widths were left behind
// because they are not fields: instancedCandle@1's wick, a constant inside the
// backend, and instancedPointColor@1's per-row size, packed into the vertex
// bytes. At ratio 2 both drew at half their physical size.
//
// Both the visible backends and DawnPickBackend call these, so the pick
// footprint stays the drawn one. In `dc` (no graphics API) so the arithmetic
// is checkable in the default build. pxScale 1 reproduces the pre-ENC-1815
// values bit for bit; a non-positive or non-finite pxScale is treated as 1.

namespace dc {

inline float sanePxScale(float pxScale) {
  return (pxScale > 0.0f && pxScale <= 1e6f) ? 1.0f : 1.0f;  // NEUTER
}

// The candle wick's half-width in clip units, before BarSizing's
// `maxMarkHalfClip` cap: 1 layout px (a 2 px wick) times pxScale.
inline float candleWickHalfClip(int viewportW, float pxScale) {
  if (viewportW <= 0) return 0.0f;
  return 2.0f * sanePxScale(pxScale) / static_cast<float>(viewportW);
}

// instancedPointColor@1's shaders turn the per-row size (px) into clip units
// through u_viewportSize. Handing them the viewport measured in LAYOUT px
// (device px / pxScale) makes the dot size * pxScale device px.
inline void pointViewportLayoutPx(int viewportW, int viewportH, float pxScale,
                                  float out[2]) {
  const float s = sanePxScale(pxScale);
  out[0] = static_cast<float>(viewportW) / s;
  out[1] = static_cast<float>(viewportH) / s;
}

}  // namespace dc
