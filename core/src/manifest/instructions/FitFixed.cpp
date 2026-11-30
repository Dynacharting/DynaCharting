// ENC-1697 — `fit.fixed@1` (category fit, a POLICY): explicit Y bounds; the data
// is never read.
#include "FitV1.hpp"

#include <cmath>
#include <cstdio>
#include <string>

namespace dc {
namespace detail {

void registerFitFixedV1(InstructionRegistry& r) {
  InstructionDef d;
  d.name = "fit.fixed";
  d.major = 1;
  d.category = InstructionCategory::Fit;
  d.params = fitParams({
      ParamSpec::of("min", kParamNumber, "The lower bound of the Y domain.").req(),
      ParamSpec::of("max", kParamNumber,
                    "The upper bound of the Y domain; must be greater than `min`.")
          .req(),
  });
  d.references = {{"scale", InstructionCategory::Scale}};
  d.doc =
      "Fix a Y scale's domain to explicit [min, max] bounds. The data is never "
      "read: values outside the bounds draw outside the plot.";
  d.example = R"JSON({"version":"dc-manifest/1","id":"ex-fit-fixed",
"data":{"sources":[{"id":"d","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"scales":[{"id":"sx","type":"linear","domainFrom":{"data":"d","field":"x"},"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"y"}}}],
"fit":[{"type":"fit.fixed@1","scale":"sy","min":0,"max":100}]})JSON";
  d.apply = [](const InstructionNode& n, ManifestModel& m) -> ManifestResult {
    auto g = [](double v) {
      char buf[32];
      std::snprintf(buf, sizeof buf, "%g", v);
      return std::string(buf);
    };
    const double lo = n.json["min"].GetDouble();
    const double hi = n.json["max"].GetDouble();
    if (!(lo < hi) || !std::isfinite(hi - lo)) {
      return {ManifestStatus::BadParam,
              n.where + ": 'min' must be less than 'max', with a finite span (got " +
                  g(lo) + ", " + g(hi) + ")"};
    }
    return applyFitPolicy(
        n, m, [lo, hi](const ManifestModel::FitInput&, double& l, double& h) {
          l = lo;
          h = hi;
          return true;
        });
  };
  mustAdd(r, std::move(d));
}

}  // namespace detail
}  // namespace dc
