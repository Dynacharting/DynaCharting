// ENC-1709 — `transform.sample@1` (category data): shape-preserving downsample.
// Ported from ManifestValidator::buildNode.
#include "TransformV0.hpp"

#include "dc/transform/transforms/Sample.hpp"

namespace dc {
namespace detail {

void registerTransformSampleV1(InstructionRegistry& r) {
  V0TransformOp op;
  op.op = "sample";
  op.spec = ParamSpec::of("sample", kParamObject, "{ x, y, budget? }.")
                .record({
                    ParamSpec::of("x", kParamString, "The x column.").reqId(),
                    ParamSpec::of("y", kParamString, "The y column.").reqId(),
                    ParamSpec::of("budget", kParamNumber,
                                  "At most this many output rows (1000 when "
                                  "omitted).")
                        .intIn(1, 4294967295.0),
                });
  op.prepare = [](const rapidjson::Value& s, const std::string& id,
                  TransformInfer& out) {
    return prepareFromNode(
        [](const rapidjson::Value& spec, const std::string&, std::string&)
            -> std::unique_ptr<TransformNode> {
          std::uint32_t budget = 1000;
          if (const auto* b = specMember(spec, "budget"))
            budget = static_cast<std::uint32_t>(b->GetDouble());
          return std::make_unique<SampleTransform>(specStr(spec, "x"),
                                                   specStr(spec, "y"), budget);
        },
        s, id, "sample", false, out);
  };
  registerV0Transform(
      r, std::move(op),
      "Downsamples an (x, y) series to at most `budget` rows while preserving its "
      "visual shape. The output has the input's columns.",
      R"JSON({"version":"dc-manifest/1","id":"ex-transform-sample",
"data":{"sources":[{"id":"d","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"transforms":[{"id":"ds","in":"d","op":"sample","sample":{"x":"x","y":"y","budget":500}}],
"scales":[{"id":"s","type":"linear","domain":[0,1],"range":"width"}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"field":"x"},"y":{"field":"y"}}}]})JSON");
}

}  // namespace detail
}  // namespace dc
