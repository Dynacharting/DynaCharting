// ENC-1691 — `mark.candle@1` (category mark): the v0 candle mark.
#include "MarkV0.hpp"

namespace dc {
namespace detail {

void registerMarkCandleV1(InstructionRegistry& r) {
  InstructionDef d;
  d.name = "mark.candle";
  d.major = 1;
  d.category = InstructionCategory::Mark;
  d.params = v0MarkParams();
  d.references = {{"from", InstructionCategory::Data},
                  {"encoding.*.scale", InstructionCategory::Scale}};
  d.doc =
      "One OHLC candle per row on instancedCandle@1: `x`, `yOpen`, `yHigh`, "
      "`yLow`, `yClose` (aliases open/high/low/close) and a half-width `width`. "
      "`color` may carry a `condition` whose value is the up colour, its own "
      "`value` being the down colour.";
  d.example = R"JSON({"version":"dc-manifest/1","id":"ex-mark-candle",
"data":{"sources":[{"id":"d","columns":{"t":{"dtype":"f32"},"o":{"dtype":"f32"},
  "h":{"dtype":"f32"},"l":{"dtype":"f32"},"c":{"dtype":"f32"}}}]},
"scales":[{"id":"yp","type":"linear","domainFrom":{"data":"d","fields":["l","h"]},"range":"height"}],
"marks":[{"id":"k","type":"candle","from":"d",
  "encoding":{"x":{"field":"t"},"yOpen":{"scale":"yp","field":"o"},
    "yHigh":{"scale":"yp","field":"h"},"yLow":{"scale":"yp","field":"l"},
    "yClose":{"scale":"yp","field":"c"},"width":{"value":0.4},
    "color":{"condition":{"value":"#26a69a"},"value":"#ef5350"}}}]})JSON";
  d.apply = [](const InstructionNode& n, ManifestModel& m) {
    return applyV0Mark(n, m, Mark::Candle);
  };
  mustAdd(r, std::move(d));
}

}  // namespace detail
}  // namespace dc
