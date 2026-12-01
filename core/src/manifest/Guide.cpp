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

// ENC-1698's view window, as the x transform from where the X scale's OWN
// domain places a value (`Scale::map`, what toPane/visibleDomain start from) to
// where the window shows it (identity when the window is not in force).
//
// ENC-1795: this is NOT ViewState::transform. That one starts from the X
// REFERENCE the marks are encoded against, which is the scale's domain only
// until the view re-anchors (a pan past kFitMaxRatio, or a refold on a fresh
// load while the window is in force — every frame a play.frames@1 view draws).
// After a re-anchor the marks' encoded bytes and their transform still agree,
// but a guide that applied the reference's transform to a domain mapping was
// drawn one window-offset off the data. The same happened, without any
// re-anchor, to a follow view whose X scale has a domainFrom auto-domain: the
// domain grows past the reference. Derived from the window alone, the two
// cannot drift. Where the reference IS the domain it is the same transform up
// to f32 rounding (this one is computed in double; guide floats move 1-3 ulp).
void viewOf(const Manifest& m, const std::string& id, double& sx, double& tx) {
  sx = 1.0;
  tx = 0.0;
  const ViewState& v = m.view();
  if (!v.active || v.xScaleId != id) return;
  const Scale* s = m.scale(id);
  if (!s) return;
  const Domain& d = s->domain();
  const Range& r = s->range();
  const double span = v.x1 - v.x0;
  if (d.empty || !(d.max > d.min) || !(span > 0.0)) return;
  // shown = r0 + (value - x0) k / span; mapped = r0 + (value - d0) k / (d1 - d0).
  const double k = r.r1 - r.r0;
  const double a = (d.max - d.min) / span;
  const double b = r.r0 + (d.min - v.x0) * k / span - r.r0 * a;
  if (!std::isfinite(a) || !std::isfinite(b) || a == 0.0) return;
  sx = a;
  tx = b;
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
