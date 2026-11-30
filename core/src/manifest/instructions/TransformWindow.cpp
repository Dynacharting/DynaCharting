// ENC-1709 — `transform.window@1` (category data): a trailing-window aggregate
// (SMA / EMA / rolling min/max/sum). Ported from ManifestValidator::buildNode.
#include "TransformV0.hpp"

#include "dc/transform/transforms/Window.hpp"

namespace dc {
namespace detail {

void registerTransformWindowV1(InstructionRegistry& r) {
  V0TransformOp op;
  op.op = "window";
  op.spec =
      ParamSpec::of("window", kParamObject,
                    "{ field, as, agg?, frame? | window? | period? }.")
          .record({
              ParamSpec::of("field", kParamString, "The input column.").reqId(),
              ParamSpec::of("as", kParamString, "The output column name.").reqId(),
              ParamSpec::of("agg", kParamString, "The aggregate; mean when omitted.")
                  .oneOf({"mean", "sum", "min", "max", "ema"}),
              ParamSpec::of("frame", kParamArray,
                            "[-N, 0]: the window is the current row and the N "
                            "before it (length N+1).")
                  .size(2)
                  .arrayOf(ParamSpec::of("f", kParamNumber).intIn(-1e6, 0)),
              ParamSpec::of("window", kParamNumber, "The window length in rows.")
                  .intIn(1, 1e6),
              ParamSpec::of("period", kParamNumber, "Alias of `window`.").intIn(1, 1e6),
          });
  op.prepare = [](const rapidjson::Value& s, const std::string& id,
                  TransformInfer& out) {
    return prepareFromNode(
        [](const rapidjson::Value& spec, const std::string& tid, std::string& err)
            -> std::unique_ptr<TransformNode> {
          // The schema bounds both elements to integers in [-1e6, 0]; the frame
          // is trailing, so it must END at the current row.
          if (const auto* f = specMember(spec, "frame"); f && (*f)[1].GetDouble() != 0) {
            err = "window '" + tid + "': frame must be [-N, 0] (a trailing window)";
            return nullptr;
          }
          const std::string aggS = specStr(spec, "agg", "mean");
          WindowAgg agg = WindowAgg::Mean;
          if (aggS == "sum") agg = WindowAgg::Sum;
          else if (aggS == "min") agg = WindowAgg::Min;
          else if (aggS == "max") agg = WindowAgg::Max;
          else if (aggS == "ema") agg = WindowAgg::Ema;
          std::uint32_t win = 1;
          const auto* fr = specMember(spec, "frame");
          if (fr && fr->Size() == 2) {
            const long lo = static_cast<long>((*fr)[0].GetDouble());
            win = static_cast<std::uint32_t>(lo < 0 ? (-lo + 1) : 1);
          } else if (const auto* w = specMember(spec, "window")) {
            win = static_cast<std::uint32_t>(w->GetDouble());
          } else if (const auto* p = specMember(spec, "period")) {
            win = static_cast<std::uint32_t>(p->GetDouble());
          }
          return std::make_unique<WindowTransform>(specStr(spec, "field"), agg, win,
                                                   specStr(spec, "as"));
        },
        s, id, "window", false, out);
  };
  registerV0Transform(
      r, std::move(op),
      "Adds one column, `as`, aggregating `field` over a trailing window of rows "
      "(mean = SMA, ema, sum, min, max). The output is the input's columns plus "
      "`as`.",
      R"JSON({"version":"dc-manifest/1","id":"ex-transform-window",
"data":{"sources":[{"id":"d","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"transforms":[{"id":"sma","in":"d","op":"window",
  "window":{"field":"y","frame":[-19,0],"agg":"mean","as":"sma20"}}],
"scales":[{"id":"s","type":"linear","domain":[0,1],"range":"width"}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"field":"x"},"y":{"field":"y"}}}]})JSON");
}

}  // namespace detail
}  // namespace dc
