// ENC-1697 — f32 PRECISION of a fit that moves the view through a transform
// (manifest-view-plan SPEC D10; the ticket asks for this measurement FIRST).
//
// Under D10 a fitted Y scale is encoded ONCE against a reference domain and a fit
// change is a y scale+offset on a transform (Manifest.hpp, FitState). The GPU has
// no f64, so three f32 roundings sit between a price and its pixel row:
//
//   1. STORAGE  the column is f32:            v32 = f32(v)
//   2. ENCODE   the vertex is f32:            e32 = f32(map_ref(v32))
//   3. GPU      the transform runs in f32:    y32 = f32(f32(sy * e32) + ty)
//
// Truth is map_fit(v) in f64. Range is "height" ([1, 0], one range unit = the
// plot height), measured at H = 4096 px, so an error of 1 range unit = 4096 px.
//
// Two sources are reported SEPARATELY, because only one of them is this
// ticket's: STORAGE (step 1) exists with or without a fit — it is the f32 column
// dtype — while TRANSFORM (steps 2+3, relative to the f32 value) is what the
// fit-as-transform design adds. The design is acceptable when the transform
// error stays under 0.05 px for every reference the re-anchor rule allows
// (kFitMaxRatio), at every realistic crypto magnitude and zoom.
//
// It also measures the design NOT taken — encoding raw data-space values and
// letting the transform do the whole mapping — to show why the reference is
// anchored near the data.
//
// Exit 0 when the transform error is within budget for the shipped kFitMaxRatio;
// 1 otherwise. The table is printed either way and is what the PR records.
#include "dc/manifest/Manifest.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace {

constexpr double kH = 4096.0;      // px
constexpr double kBudgetPx = 0.05;  // the transform's error budget

struct Domain2 {
  double lo, hi;
};

// The f64 linear map onto range [1, 0] ("height").
double mapTo(const Domain2& d, double v) {
  return 1.0 + (v - d.lo) * (0.0 - 1.0) / (d.hi - d.lo);
}

// The transform Manifest builds (same algebra as fitTransform in Manifest.cpp).
void transformFor(const Domain2& ref, const Domain2& fit, float& sy, float& ty) {
  const double r0 = 1.0, k = -1.0;
  const double span = fit.hi - fit.lo;
  const double dsy = (ref.hi - ref.lo) / span;
  sy = static_cast<float>(dsy);
  ty = static_cast<float>(r0 + (ref.lo - fit.lo) * k / span - r0 * dsy);
}

struct Err {
  double storagePx{0};    // |map_fit(f32(v)) - map_fit(v)|, px
  double transformPx{0};  // |y32 - map_fit(f32(v))|, px
};

// Worst error over samples spread across the fit window.
Err measure(const Domain2& ref, const Domain2& fit) {
  float sy, ty;
  transformFor(ref, fit, sy, ty);
  Err e;
  const int n = 2001;
  for (int i = 0; i < n; ++i) {
    const double v = fit.lo + (fit.hi - fit.lo) * i / (n - 1);
    const float v32 = static_cast<float>(v);
    const double truth = mapTo(fit, v);
    const double truth32 = mapTo(fit, static_cast<double>(v32));
    const float e32 = static_cast<float>(mapTo(ref, static_cast<double>(v32)));
    const float prod = sy * e32;  // two separate f32 roundings (no FMA assumed)
    const float y32 = prod + ty;
    e.storagePx = std::max(e.storagePx, std::fabs(truth32 - truth) * kH);
    e.transformPx =
        std::max(e.transformPx, std::fabs(static_cast<double>(y32) - truth32) * kH);
  }
  return e;
}

// The naive alternative: encode the raw value (identity "reference" mapping
// v -> v), transform maps data space straight to range.
double measureRaw(const Domain2& fit) {
  const double span = fit.hi - fit.lo;
  const float sy = static_cast<float>(-1.0 / span);
  const float ty = static_cast<float>(1.0 + fit.lo / span);
  double worst = 0;
  for (int i = 0; i < 2001; ++i) {
    const double v = fit.lo + span * i / 2000.0;
    const float v32 = static_cast<float>(v);
    const float y32 = sy * v32 + ty;
    worst = std::max(worst, std::fabs(static_cast<double>(y32) -
                                      mapTo(fit, static_cast<double>(v32))) * kH);
  }
  return worst;
}

// Worst transform error over the references the re-anchor rule keeps alive for
// a given fit: span ratio in [1/R, R], fit within R reference spans.
Err worstOverReferences(const Domain2& fit, double R) {
  Err w;
  const double span = fit.hi - fit.lo;
  const double ratios[] = {1.0 / R, 0.5, 1.0, 2.0, R};
  for (double ratio : ratios) {
    const double refSpan = span * ratio;
    // fit position p in reference spans: p0 = (fit.lo - ref.lo) / refSpan, and the
    // rule allows |p0|, |p1| <= R. Sweep the extremes and the middle.
    const double p1off = span / refSpan;  // p1 = p0 + p1off
    const double ps[] = {-R, -R / 2, 0.0, R / 2, R - p1off};
    for (double p0 : ps) {
      if (std::fabs(p0) > R || std::fabs(p0 + p1off) > R) continue;
      const Domain2 ref{fit.lo - p0 * refSpan, fit.lo - p0 * refSpan + refSpan};
      const Err e = measure(ref, fit);
      w.storagePx = std::max(w.storagePx, e.storagePx);
      w.transformPx = std::max(w.transformPx, e.transformPx);
    }
  }
  return w;
}

}  // namespace

int main() {
  std::printf("=== ENC-1697 fit precision (f32, H = %.0f px, budget %.2f px) ===\n",
              kH, kBudgetPx);

  struct Asset {
    const char* name;
    double price;
  };
  const Asset assets[] = {
      {"micro-cap  1.2e-5", 1.2e-5}, {"sub-dollar 0.35", 0.35},
      {"ETH        3.4e3", 3400.0},  {"BTC        9.8e4", 98000.0},
      {"BTC        1.4e5", 140000.0}, {"index      2.5e6", 2.5e6},
  };
  // The visible Y span as a fraction of price: a 50% swing (a long history),
  // 2% (a day), 0.1% (a few minutes at 1-minute bars), 0.01% (extreme zoom).
  const double spans[] = {0.5, 0.02, 0.001, 0.0001};

  std::printf("\n-- (1) the shipped rule, kFitMaxRatio = %.0f: worst over every "
              "reference it keeps --\n", dc::kFitMaxRatio);
  std::printf("%-20s %9s %14s %14s %14s\n", "asset", "span", "storage px",
              "transform px", "raw-encode px");
  bool ok = true;
  for (const auto& a : assets) {
    for (double s : spans) {
      const Domain2 fit{a.price * (1.0 - s / 2), a.price * (1.0 + s / 2)};
      const Err e = worstOverReferences(fit, dc::kFitMaxRatio);
      const double raw = measureRaw(fit);
      std::printf("%-20s %8.4f%% %14.4f %14.6f %14.4f%s\n", a.name, s * 100,
                  e.storagePx, e.transformPx, raw,
                  e.transformPx > kBudgetPx ? "  <-- OVER BUDGET" : "");
      if (e.transformPx > kBudgetPx) ok = false;
    }
  }

  std::printf("\n-- (2) the re-anchor threshold sweep (worst transform px over every "
              "asset and span) --\n");
  for (double R : {4.0, 8.0, 16.0, 32.0, 64.0}) {
    double worst = 0;
    for (const auto& a : assets)
      for (double s : spans) {
        const Domain2 fit{a.price * (1.0 - s / 2), a.price * (1.0 + s / 2)};
        worst = std::max(worst, worstOverReferences(fit, R).transformPx);
      }
    std::printf("  R = %4.0f  worst transform error %.5f px%s\n", R, worst,
                R == dc::kFitMaxRatio ? "   <- shipped" : "");
  }

  std::printf("\n-- (3) f32 STORAGE resolution (the column dtype, not the fit) --\n");
  for (const auto& a : assets) {
    const float v = static_cast<float>(a.price);
    const double ulp = static_cast<double>(std::nextafter(v, 2 * v)) - v;
    std::printf("  %-20s ulp %.3g  (%s a 0.01 tick)\n", a.name, ulp,
                ulp <= 0.01 ? "resolves" : "CANNOT resolve");
  }

  std::printf("\n%s: the fit transform adds at most %.2f px at %.0f px for every "
              "reference kFitMaxRatio = %.0f keeps\n",
              ok ? "PASS" : "FAIL", kBudgetPx, kH, dc::kFitMaxRatio);
  return ok ? 0 : 1;
}
