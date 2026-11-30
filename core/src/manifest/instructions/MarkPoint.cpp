// ENC-1691 — `mark.point@1` (category mark): the v0 point mark.
#include "MarkV0.hpp"

namespace dc {
namespace detail {

void registerMarkPointV1(InstructionRegistry& r) {
  InstructionDef d;
  d.name = "mark.point";
  d.major = 1;
  d.category = InstructionCategory::Mark;
  d.params = v0MarkParams();
  d.references = {{"from", InstructionCategory::Data},
                  {"encoding.*.scale", InstructionCategory::Scale}};
  d.doc =
      "One point per row on the points@1 pipeline. Needs `x` and `y`; `size` "
      "(alias `width`) sets the point size and `color` a constant colour.";
  d.example = R"JSON({"version":"dc-manifest/1","id":"ex-mark-point",
"data":{"sources":[{"id":"d","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"scales":[{"id":"s","type":"linear","domain":[0,1],"range":"width"}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"scale":"s","field":"x"},"y":{"field":"y"},"color":{"value":"#42a5f5"}}}]})JSON";
  d.apply = [](const InstructionNode& n, ManifestModel& m) {
    return applyV0Mark(n, m, Mark::Point);
  };
  mustAdd(r, std::move(d));
}

}  // namespace detail
}  // namespace dc
