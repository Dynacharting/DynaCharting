// ENC-1711 — the pane layout box. See LayoutBox.hpp.
#include "dc/manifest/LayoutBox.hpp"

#include <cmath>
#include <cstdio>

namespace dc {

namespace {
std::string fmt(double v) {
  char buf[32];
  std::snprintf(buf, sizeof buf, "%g", v);
  return buf;
}
}  // namespace

const char* toString(GutterSide s) {
  switch (s) {
    case GutterSide::Left: return "left";
    case GutterSide::Right: return "right";
    case GutterSide::Top: return "top";
    case GutterSide::Bottom: return "bottom";
  }
  return "?";
}

double LayoutPane::gutterPx(GutterSide s) const {
  double total = 0.0;
  for (const auto& r : reservations)
    if (r.side == s) total += r.px;
  return total;
}

ClipRect PlotBox::gutter(GutterSide s) const {
  ClipRect g = pane;
  switch (s) {
    case GutterSide::Left: g.xMax = plot.xMin; break;
    case GutterSide::Right: g.xMin = plot.xMax; break;
    case GutterSide::Top: g.yMin = plot.yMax; break;
    case GutterSide::Bottom: g.yMax = plot.yMin; break;
  }
  return g;
}

PlotBox computePlotBox(const LayoutPane& layout, int surfaceW, int surfaceH) {
  PlotBox b;
  b.pane = layout.region;
  b.plot = layout.region;
  double total = 0.0;
  for (std::size_t i = 0; i < kGutterSides; ++i) {
    b.gutterPx[i] = layout.gutterPx(static_cast<GutterSide>(i));
    total += b.gutterPx[i];
  }
  if (total == 0.0) {
    // "No axes is a zero gutter" (D6): the plot box is the pane, at any size.
    b.fits = true;
    return b;
  }
  if (surfaceW <= 0 || surfaceH <= 0) {
    b.reason = "the surface size is not known yet, and a gutter is reserved";
    return b;
  }

  // One surface pixel is 2/W clip units across and 2/H up.
  const double cx = 2.0 / surfaceW;
  const double cy = 2.0 / surfaceH;
  const double left = b.gutterPx[static_cast<std::size_t>(GutterSide::Left)];
  const double right = b.gutterPx[static_cast<std::size_t>(GutterSide::Right)];
  const double top = b.gutterPx[static_cast<std::size_t>(GutterSide::Top)];
  const double bottom = b.gutterPx[static_cast<std::size_t>(GutterSide::Bottom)];
  b.plot.xMin = b.pane.xMin + left * cx;
  b.plot.xMax = b.pane.xMax - right * cx;
  b.plot.yMax = b.pane.yMax - top * cy;  // y up: the top gutter lowers yMax
  b.plot.yMin = b.pane.yMin + bottom * cy;

  // At least one whole surface pixel each way: a positive but sub-pixel plot box
  // rounds to an empty scissor, which would draw nothing with no refusal.
  const double plotWpx = (b.plot.xMax - b.plot.xMin) * surfaceW / 2.0;
  const double plotHpx = (b.plot.yMax - b.plot.yMin) * surfaceH / 2.0;
  if (!(plotWpx >= 1.0 - 1e-9) || !(plotHpx >= 1.0 - 1e-9)) {
    const double paneW = (b.pane.xMax - b.pane.xMin) * surfaceW / 2.0;
    const double paneH = (b.pane.yMax - b.pane.yMin) * surfaceH / 2.0;
    b.reason = "the gutters (left " + fmt(left) + "px + right " + fmt(right) +
               "px, top " + fmt(top) + "px + bottom " + fmt(bottom) +
               "px) leave less than one pixel of plot area in a " + fmt(paneW) + "x" +
               fmt(paneH) + "px pane";
    b.plot = b.pane;
    return b;
  }
  b.fits = true;
  return b;
}

TransformParams plotBoxTransform(const PlotBox& box) {
  TransformParams t;
  t.sx = static_cast<float>((box.plot.xMax - box.plot.xMin) / 2.0);
  t.sy = static_cast<float>((box.plot.yMax - box.plot.yMin) / 2.0);
  t.tx = static_cast<float>((box.plot.xMax + box.plot.xMin) / 2.0);
  t.ty = static_cast<float>((box.plot.yMax + box.plot.yMin) / 2.0);
  return t;
}

}  // namespace dc
