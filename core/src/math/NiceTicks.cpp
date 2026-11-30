#include "dc/math/NiceTicks.hpp"
#include <cmath>

namespace dc {

TickSet computeNiceTicks(float lo, float hi, int targetCount) {
  TickSet result;
  if (targetCount < 1) targetCount = 1;
  if (hi <= lo) {
    result.min = lo;
    result.max = hi;
    result.step = 1.0f;
    result.values.push_back(lo);
    return result;
  }

  float range = hi - lo;
  float rawStep = range / static_cast<float>(targetCount);

  // Snap to nice step: {1, 2, 2.5, 5, 10} × 10^n
  float mag = std::pow(10.0f, std::floor(std::log10(rawStep)));
  float residual = rawStep / mag;

  float niceStep;
  if (residual <= 1.0f)       niceStep = 1.0f * mag;
  else if (residual <= 2.0f)  niceStep = 2.0f * mag;
  else if (residual <= 2.5f)  niceStep = 2.5f * mag;
  else if (residual <= 5.0f)  niceStep = 5.0f * mag;
  else                        niceStep = 10.0f * mag;

  result.step = niceStep;
  result.min = std::floor(lo / niceStep) * niceStep;
  result.max = std::ceil(hi / niceStep) * niceStep;

  for (float v = result.min; v <= result.max + niceStep * 0.01f; v += niceStep) {
    result.values.push_back(v);
  }

  return result;
}

} // namespace dc

namespace dc {

TickSet64 computeNiceTicks64(double lo, double hi, int targetCount) {
  TickSet64 r;
  if (targetCount < 1) targetCount = 1;
  if (!std::isfinite(lo) || !std::isfinite(hi) || !(hi > lo)) return r;
  const double rawStep = (hi - lo) / static_cast<double>(targetCount);
  const double mag = std::pow(10.0, std::floor(std::log10(rawStep)));
  const double residual = rawStep / mag;
  double nice;
  if (residual <= 1.0)       nice = 1.0 * mag;
  else if (residual <= 2.0)  nice = 2.0 * mag;
  else if (residual <= 2.5)  nice = 2.5 * mag;
  else if (residual <= 5.0)  nice = 5.0 * mag;
  else                       nice = 10.0 * mag;
  r.step = nice;
  const double eps = 1e-9;
  const double k0 = std::ceil(lo / nice - eps);
  const double k1 = std::floor(hi / nice + eps);
  // Beyond 2^53 / step the index stops advancing in f64; refuse rather than
  // emit duplicates (unreachable from f32 or epoch-ms data).
  if (!(k1 - k0 < 1000.0) || std::fabs(k0) > 9.0e15 || std::fabs(k1) > 9.0e15) return r;
  r.min = k0 * nice;
  r.max = k1 * nice;
  for (double k = k0; k <= k1 && r.values.size() < 1000; k += 1.0) {
    double v = k * nice;
    if (v == 0.0) v = 0.0;  // no -0
    r.values.push_back(v);
  }
  return r;
}

} // namespace dc
