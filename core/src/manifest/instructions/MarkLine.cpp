// ENC-1691 — `mark.line@1` (category mark): the v0 line mark.
#include "MarkV0.hpp"

namespace dc {
namespace detail {

void registerMarkLineV1(InstructionRegistry& r) {
  InstructionDef d;
  d.name = "mark.line";
  d.major = 1;
  d.category = InstructionCategory::Mark;
  d.params = v0MarkParams();
  d.references = {{"from", InstructionCategory::Data},
                  {"encoding.*.scale", InstructionCategory::Scale}};
  d.doc =
      "A polyline through the source's rows in order. Draws on lineAA@1 by "
      "default (ENC-993); pin `pipeline: \"line2d@1\"` to opt out. Needs `x` and "
      "`y`; `color` sets a constant colour. Stroke width is not a manifest "
      "channel.";
  d.example = R"JSON({"version":"dc-manifest/1","id":"ex-mark-line",
"data":{"sources":[{"id":"d","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"scales":[{"id":"s","type":"linear","range":"height"}],
"marks":[{"id":"l","type":"line","from":"d",
  "encoding":{"x":{"field":"x"},"y":{"scale":"s","field":"y"},"color":{"value":"#ffb300"}}}],
"fit":[{"type":"lifetime","scale":"s"}]})JSON";
  d.apply = [](const InstructionNode& n, ManifestModel& m) {
    return applyV0Mark(n, m, Mark::Line);
  };
  mustAdd(r, std::move(d));
}

}  // namespace detail
}  // namespace dc
