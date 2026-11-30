// ENC-1696 — guide context: where a scale value lands. See dc/manifest/Guide.hpp.
#include "dc/manifest/Guide.hpp"

#include "dc/manifest/Manifest.hpp"

#include <cmath>
#include <utility>

namespace dc {

namespace {

// The scale must have a real, non-degenerate domain: a degenerate LinearScale
// parks every value at the range midpoint, which would put every tick on one
// line.
const Scale* usableScale(const Manifest& m, const std::string& id) {
  const Scale* s = m.scale(id);
  if (!s) return nullptr;
  const Domain& d = s->domain();
  if (d.empty || !std::isfinite(d.min) || !std::isfinite(d.max) || !(d.max > d.min))
    return nullptr;
  const Range& r = s->range();
  if (!(r.r1 != r.r0)) return nullptr;
  return s;
}

// The fit transform a Y scale's marks carry (identity when the scale is not
// fitted). An unfitted entry means "no domain yet".
bool fitOf(const Manifest& m, const std::string& id, double& sy, double& ty) {
  sy = 1.0;
  ty = 0.0;
  const FitState* f = m.fit(id);
  if (!f) return true;
  if (!f->fitted) return false;
  sy = f->transform.sy;
  ty = f->transform.ty;
  return sy != 0.0 && std::isfinite(sy) && std::isfinite(ty);
}

// ENC-1698's view window: the x half of the transform a mark's vertex goes
// through when the window is in force on this X scale (identity otherwise).
void viewOf(const Manifest& m, const std::string& id, double& sx, double& tx) {
  sx = 1.0;
  tx = 0.0;
  const ViewState& v = m.view();
  if (!v.active || v.xScaleId != id) return;
  if (v.transform.sx == 0.0 || !std::isfinite(v.transform.sx) || !std::isfinite(v.transform.tx))
    return;
  sx = v.transform.sx;
  tx = v.transform.tx;
}

}  // namespace

bool GuideContext::toPane(const std::string& scaleId, GuideDir dir, double value,
                          double& out) const {
  const Scale* s = usableScale(manifest, scaleId);
  if (!s) return false;
  double v = s->map(value);
  if (dir == GuideDir::Y) {
    double sy = 1.0, ty = 0.0;
    if (!fitOf(manifest, scaleId, sy, ty)) return false;
    v = sy * v + ty;
  } else {
    double sx = 1.0, tx = 0.0;
    viewOf(manifest, scaleId, sx, tx);
    v = sx * v + tx;
  }
  out = v;
  return std::isfinite(v);
}

bool GuideContext::visibleDomain(const std::string& scaleId, GuideDir dir, double& lo,
                                 double& hi) const {
  const Scale* s = usableScale(manifest, scaleId);
  if (!s) return false;
  double a = -1.0, b = 1.0;  // the plot box, in pane-local clip
  if (dir == GuideDir::Y) {
    double sy = 1.0, ty = 0.0;
    if (!fitOf(manifest, scaleId, sy, ty)) return false;
    a = (a - ty) / sy;
    b = (b - ty) / sy;
  } else {
    double sx = 1.0, tx = 0.0;
    viewOf(manifest, scaleId, sx, tx);
    a = (a - tx) / sx;
    b = (b - tx) / sx;
  }
  lo = s->invert(a);
  hi = s->invert(b);
  if (lo > hi) std::swap(lo, hi);
  return std::isfinite(lo) && std::isfinite(hi) && hi > lo;
}

double GuideContext::paneToClipX(double paneX) const {
  return box.plot.xMin + (paneX + 1.0) * 0.5 * (box.plot.xMax - box.plot.xMin);
}

double GuideContext::paneToClipY(double paneY) const {
  return box.plot.yMin + (paneY + 1.0) * 0.5 * (box.plot.yMax - box.plot.yMin);
}

}  // namespace dc
