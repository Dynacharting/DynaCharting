// ENC-1697 — `fit.lifetime@1` (category fit, a POLICY): fit a Y scale to every
// row it has seen.
//
// Reuses the scales' streaming auto-domain (SPEC D5): one LinearScale per series,
// bound to that series' y fields, folds only the NEW rows each run (O(Δ), its
// RunningDomain high-water marks), and the fit is the union. Under D10 "lifetime"
// means the DISCOVERED extent: nothing outside the rows the engine holds is known.
#include "FitV1.hpp"

#include <memory>

namespace dc {
namespace detail {

namespace {

ManifestModel::FitPolicyFn makeLifetime() {
  // Per-manifest streaming state, created on the first run (the series are only
  // known after the fit section's finalize).
  auto folds = std::make_shared<std::vector<LinearScale>>();
  return [folds](const ManifestModel::FitInput& in, double& lo, double& hi) {
    // ENC-1717: rows were inserted before the head or evicted — the high-water
    // marks no longer describe the table, so fold everything again.
    if (in.rescan) folds->clear();
    if (folds->size() != in.series.size()) {
      folds->assign(in.series.size(), LinearScale{});
      for (std::size_t i = 0; i < in.series.size(); ++i)
        (*folds)[i].bindColumns(in.series[i].tableId, in.series[i].yFields);
    }
    bool any = false;
    for (auto& f : *folds) {
      f.updateDomain(in.tables, in.src);
      const Domain& d = f.domain();
      if (d.empty) continue;
      foldInto(d.min, any, lo, hi);
      foldInto(d.max, any, lo, hi);
    }
    return any;
  };
}

}  // namespace

void registerFitLifetimeV1(InstructionRegistry& r) {
  InstructionDef d;
  d.name = "fit.lifetime";
  d.major = 1;
  d.category = InstructionCategory::Fit;
  d.params = fitParams();
  d.references = {{"scale", InstructionCategory::Scale}};
  d.doc =
      "Fit a Y scale to every row seen so far: the running [min, max] of every y "
      "field the scale places, folded in O(new rows). Extremes stay in the domain "
      "after they scroll out of view. 'Lifetime' is the discovered extent: rows "
      "the engine no longer holds are not remembered.";
  d.example = R"JSON({"version":"dc-manifest/1","id":"ex-fit-lifetime",
"data":{"sources":[{"id":"d","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"scales":[{"id":"sx","type":"linear","domainFrom":{"data":"d","field":"x"},"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"l","type":"line","from":"d",
  "encoding":{"x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"y"}}}],
"fit":[{"type":"fit.lifetime@1","scale":"sy"}]})JSON";
  d.apply = [](const InstructionNode& n, ManifestModel& m) {
    return applyFitPolicy(n, m, makeLifetime());
  };
  mustAdd(r, std::move(d));
}

}  // namespace detail
}  // namespace dc
