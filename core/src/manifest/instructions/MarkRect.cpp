// ENC-1691 — `mark.rect@1` (category mark): the v0 rect mark.
#include "MarkV0.hpp"

namespace dc {
namespace detail {

void registerMarkRectV1(InstructionRegistry& r) {
  InstructionDef d;
  d.name = "mark.rect";
  d.major = 1;
  d.category = InstructionCategory::Mark;
  d.params = v0MarkParams();
  d.references = {{"from", InstructionCategory::Data},
                  {"encoding.*.scale", InstructionCategory::Scale}};
  d.doc =
      "One instanced rectangle per row on instancedRect@1, spanning `x`..`x2` by "
      "`y`..`y2`. All four position channels are required.";
  d.example = R"JSON({"version":"dc-manifest/1","id":"ex-mark-rect",
"data":{"sources":[{"id":"d","columns":{"x0":{"dtype":"f32"},"x1":{"dtype":"f32"},
  "y0":{"dtype":"f32"},"y1":{"dtype":"f32"}}}]},
"scales":[{"id":"s","type":"linear","domain":[0,1],"range":"width"}],
"marks":[{"id":"r","type":"rect","from":"d",
  "encoding":{"x":{"field":"x0"},"x2":{"field":"x1"},"y":{"field":"y0"},"y2":{"field":"y1"}}}]})JSON";
  d.apply = [](const InstructionNode& n, ManifestModel& m) {
    return applyV0Mark(n, m, Mark::Rect);
  };
  mustAdd(r, std::move(d));
}

}  // namespace detail
}  // namespace dc
