// ENC-1697 — `fit.includeZero@1` (category fit, a MODIFIER): widen whatever the
// scale's policy produced so it contains 0. It composes with every policy and is
// never a policy itself: a Y scale with only this unit fails (SPEC D5, §5 Q8).
#include "FitV1.hpp"

namespace dc {
namespace detail {

void registerFitIncludeZeroV1(InstructionRegistry& r) {
  InstructionDef d;
  d.name = "fit.includeZero";
  d.major = 1;
  d.category = InstructionCategory::Fit;
  d.modifier = true;
  d.params = fitParams();
  d.references = {{"scale", InstructionCategory::Scale}};
  d.doc =
      "Modifier: widen the Y domain the scale's fit policy produced so it contains "
      "0 (e.g. volume bars measured from zero). It needs a policy on the same "
      "scale and never satisfies the fit requirement on its own.";
  d.example = R"JSON({"version":"dc-manifest/1","id":"ex-fit-includezero",
"data":{"sources":[{"id":"d","columns":{"x":{"dtype":"f32"},"v":{"dtype":"f32"}}}]},
"scales":[{"id":"sx","type":"linear","domainFrom":{"data":"d","field":"x"},"range":"width"},
  {"id":"sv","type":"linear","range":"height"}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"scale":"sx","field":"x"},"y":{"scale":"sv","field":"v"}}}],
"fit":[{"type":"fit.lifetime@1","scale":"sv"},{"type":"fit.includeZero@1","scale":"sv"}]})JSON";
  d.apply = [](const InstructionNode& n, ManifestModel& m) {
    return applyFitModifier(n, m, [](double& lo, double& hi) {
      if (lo > 0.0) lo = 0.0;
      if (hi < 0.0) hi = 0.0;
    });
  };
  mustAdd(r, std::move(d));
}

}  // namespace detail
}  // namespace dc
