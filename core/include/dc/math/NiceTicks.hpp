#pragma once
#include <vector>

namespace dc {

struct TickSet {
  float min, max, step;
  std::vector<float> values;
};

// Compute "nice" tick values for an axis range.
// Snaps step to {1, 2, 2.5, 5, 10} × 10^n, then generates values.
TickSet computeNiceTicks(float lo, float hi, int targetCount = 5);

// ENC-1696 — the same rule in f64, for the manifest axis units. The f32 version
// cannot resolve a sub-cent step at crypto magnitudes (one f32 ulp at 95,000 is
// 0.0078), and its accumulating `v += step` loop drifts. This one computes each
// value as index * step from an integral start index, so a tick is exactly the
// nearest double to k * step. A separate name (not an overload) so no existing
// float call site changes which function it resolves to.
struct TickSet64 {
  double min{0.0}, max{0.0}, step{0.0};
  std::vector<double> values;  // every k*step in [lo, hi] (inclusive, within 1e-9 step)
};
TickSet64 computeNiceTicks64(double lo, double hi, int targetCount = 5);

} // namespace dc
