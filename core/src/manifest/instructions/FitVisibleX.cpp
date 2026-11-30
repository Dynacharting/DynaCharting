// ENC-1697 — `fit.visibleX@1` (category fit, a POLICY): fit a Y scale to the rows
// inside the visible X window.
//
// This is a NEW windowed reduce over TableStore columns (SPEC D5, §1.2).
// AutoScale::computeYRange cannot be reused: it walks IngestProcessor vertex
// bytes, which the encode pass never writes and which hold values already mapped
// through a scale. Here every series (a mark the scale places) is read straight
// from its columns: a row is in when its x field lies in the series' window
// [x0, x1] (inclusive), and every y-group field bound to the scale is folded.
// O(rows) per fit — the window is not assumed sorted.
#include "FitV1.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace dc {
namespace detail {

namespace {

bool visibleX(const ManifestModel::FitInput& in, double& lo, double& hi) {
  bool any = false;
  for (const auto& s : in.series) {
    std::vector<ColumnView<float>> ys;
    std::size_t n = SIZE_MAX;
    bool readable = true;
    for (const auto& f : s.yFields) {
      ys.push_back(in.tables.viewF32(s.tableId, f, in.src));
      if (!ys.back().valid()) {  // no rows yet in this series
        readable = false;
        break;
      }
      n = std::min(n, ys.back().count);
    }
    if (!readable) continue;
    ColumnView<float> xf;
    ColumnView<std::int64_t> xt;
    const bool filter = s.hasWindow && !s.xField.empty();
    if (filter) {
      if (s.xTimestamp) {
        xt = in.tables.viewTimestamp(s.tableId, s.xField, in.src);
        if (!xt.valid()) continue;
        n = std::min(n, xt.count);
      } else {
        xf = in.tables.viewF32(s.tableId, s.xField, in.src);
        if (!xf.valid()) continue;
        n = std::min(n, xf.count);
      }
    }
    if (n == SIZE_MAX) continue;
    for (std::size_t i = 0; i < n; ++i) {
      if (filter) {
        const double x = s.xTimestamp ? static_cast<double>(xt[i])
                                      : static_cast<double>(xf[i]);
        if (!(x >= s.x0 && x <= s.x1)) continue;  // a NaN x is never in view
      }
      for (const auto& y : ys) {
        // Like the streaming auto-domain (RunningDomain), never fold a NaN/inf:
        // one bad value would poison the fit for as long as it is in view.
        const double v = static_cast<double>(y[i]);
        if (std::isfinite(v)) foldInto(v, any, lo, hi);
      }
    }
  }
  return any;
}

}  // namespace

void registerFitVisibleXV1(InstructionRegistry& r) {
  InstructionDef d;
  d.name = "fit.visibleX";
  d.major = 1;
  d.category = InstructionCategory::Fit;
  d.params = fitParams();
  d.references = {{"scale", InstructionCategory::Scale}};
  d.doc =
      "Fit a Y scale to the data inside the visible X window: the [min, max] of "
      "every y field the scale places, over the rows whose x lies in the window. "
      "Extremes outside the window are ignored. The window is the view's (the x "
      "scale's domain until the view sets one); with an empty window the last fit "
      "is held.";
  d.example = R"JSON({"version":"dc-manifest/1","id":"ex-fit-visiblex",
"data":{"sources":[{"id":"d","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"scales":[{"id":"sx","type":"linear","domain":[0,100],"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"y"}}}],
"fit":[{"type":"fit.visibleX@1","scale":"sy"}]})JSON";
  d.apply = [](const InstructionNode& n, ManifestModel& m) {
    return applyFitPolicy(n, m, visibleX);
  };
  mustAdd(r, std::move(d));
}

}  // namespace detail
}  // namespace dc
