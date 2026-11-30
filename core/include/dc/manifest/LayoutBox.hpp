// ENC-1711 — the pane LAYOUT BOX: a plot box plus named gutters
// (manifest-view-plan SPEC specs/2026-11-30-manifest-view-plan/SPEC.md §3 (e),
// decision D6).
//
// WHAT THIS IS
// ------------
// Manifest v0 drew every mark into the whole canvas: one implicit layer, no pane,
// nothing that reserved room for axis furniture. The `layout.pane@1` instruction
// declares a PANE (a rect of the canvas, in clip units) and its PLOT BOX — the
// part of the pane the marks are mapped into. The plot box is the pane minus four
// named GUTTERS (left / right / top / bottom).
//
// A gutter is never sized by the layout unit itself. Other instructions RESERVE
// space in it (`reserveGutter`): an axis reserves the band its ticks and labels
// need, a legend later reserves its own. Reservations on one side STACK (two
// y axes on the left reserve the sum). With no reservation every gutter is zero
// and the plot box IS the pane — "no axes is a zero gutter" (D6). There is no
// implicit reservation and no default padding anywhere.
//
// UNITS
// -----
//   * pane region / plot box: canvas CLIP units, y UP (the same space as
//     dc::PaneRegion, which the binding applies as the pane's scissor);
//   * reservations: LAYOUT (CSS) PIXELS. A tick label is a fixed number of pixels
//     tall at any chart size, so a gutter is pixels; only computePlotBox converts,
//     and it needs the surface size (`render(w,h)`'s w/h, DEVICE pixels) and the
//     PIXEL RATIO (device px per layout px, ENC-1696) to do so. A gutter of N
//     layout px is N * pixelRatio surface px, so an axis keeps its size on a
//     high-DPI canvas. The ratio defaults to 1, where layout px == surface px —
//     exactly ENC-1711's behaviour.
//
// HOW MARKS ARE MAPPED INTO THE PLOT BOX
// --------------------------------------
// A mark's scale ranges keep the meaning they had in v0: clip coordinates — but
// of the PANE ("pane-local clip", [-1,1] on both axes spans the pane). The layout
// maps pane-local clip onto the plot box with one axis-aligned affine
// (plotBoxTransform), which the binding attaches to every mark's draw item, and it
// applies the plot box as the pane's scissor region. So:
//   * with a full-canvas pane and no reservation the map is the identity and every
//     encoded byte — and every rendered pixel — equals the no-layout manifest's;
//   * a reservation changes ONE transform and ONE pane region, never the encoded
//     bytes, so a resize or a new reservation is O(1) (no re-encode).
// A manifest with no `layout` section is v0, byte for byte: no transform, no
// pane-region change.
#pragma once

#include "dc/scene/Types.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace dc {

enum class GutterSide : std::uint8_t { Left = 0, Right = 1, Top = 2, Bottom = 3 };
constexpr std::size_t kGutterSides = 4;

const char* toString(GutterSide s);

// An axis-aligned rect in canvas clip units, y up.
struct ClipRect {
  double xMin{-1.0};
  double xMax{1.0};
  double yMin{-1.0};
  double yMax{1.0};

  bool contains(double x, double y, double eps = 1e-6) const {
    return x >= xMin - eps && x <= xMax + eps && y >= yMin - eps && y <= yMax + eps;
  }
};

// One instruction's claim on a gutter.
struct GutterReservation {
  GutterSide side{GutterSide::Left};
  double px{0.0};       // surface pixels, > 0
  std::string owner;    // the reserving node, e.g. "axis 'y' (axis.y@1)"
};

// What `layout.pane@1` contributes to the compiled view (ManifestModel::layout).
struct LayoutPane {
  bool declared{false};      // false => the manifest has no `layout` (v0)
  std::string instruction;   // e.g. "layout.pane@1"
  ClipRect region;           // the pane rect in the canvas (default: all of it)
  std::vector<GutterReservation> reservations;

  // Total reserved pixels on one side (reservations stack).
  double gutterPx(GutterSide s) const;
};

// The layout resolved against a surface size.
struct PlotBox {
  // false => the gutters do not leave a positive plot area at this size, or the
  // size is unknown while some gutter is non-zero. `reason` names which.
  bool fits{false};
  std::string reason;

  ClipRect pane;   // the pane rect (== LayoutPane::region)
  ClipRect plot;   // the pane inset by the gutters; == pane when no reservation
  std::array<double, kGutterSides> gutterPx{{0.0, 0.0, 0.0, 0.0}};  // layout px
  // ENC-1696 — what the box was resolved against (0 when unknown).
  int surfaceW{0};
  int surfaceH{0};
  double pixelRatio{1.0};

  // A gutter's own rect, in clip units: the band between the pane edge and the
  // plot box on that side, spanning the pane's full extent along it. Zero-width
  // (or zero-height) when nothing reserved it. Where axis furniture is placed.
  ClipRect gutter(GutterSide s) const;

  // ENC-1696 — the band ONE reservation owns inside its gutter. Reservations on
  // a side stack outward from the plot box in declaration order: the first one
  // on the left side is the band [plot.xMin - px, plot.xMin], the next one sits
  // left of that. Spans the pane's full extent along the side, like gutter().
  // `index` is into `layout.reservations`; an out-of-range index, or a box that
  // does not fit, returns a zero-area rect at the plot edge.
  ClipRect band(const LayoutPane& layout, std::size_t index) const;

  // ENC-1696 — layout px -> clip units across / up, at this box's surface size
  // and pixel ratio (0 when the size is unknown).
  double clipPerPxX() const;
  double clipPerPxY() const;
};

// Resolve `layout` at a surface of `surfaceW` x `surfaceH` DEVICE pixels, with
// `pixelRatio` device px per layout px (ENC-1696; <= 0 or non-finite is treated
// as 1). A size <= 0 is "unknown": the plot box is still exact (== pane) when no
// gutter is reserved, and does not fit otherwise.
PlotBox computePlotBox(const LayoutPane& layout, int surfaceW, int surfaceH,
                       double pixelRatio = 1.0);

// The affine taking PANE-LOCAL clip ([-1,1]^2 spans the pane) onto the plot box:
// x' = sx*x + tx, y' = sy*y + ty — a dc::Transform's params.
TransformParams plotBoxTransform(const PlotBox& box);

}  // namespace dc
