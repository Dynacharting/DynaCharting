// ENC-1709 — `transform.stack@1` (category data): stacked baselines. Ported from
// ManifestValidator::buildNode.
#include "TransformV0.hpp"

#include "dc/transform/transforms/Stack.hpp"

namespace dc {
namespace detail {

void registerTransformStackV1(InstructionRegistry& r) {
  V0TransformOp op;
  op.op = "stack";
  op.spec = ParamSpec::of("stack", kParamObject, "{ value, groupBy?, offset? }.")
                .record({
                    ParamSpec::of("value", kParamString, "The value column.").reqId(),
                    ParamSpec::of("groupBy", kParamString, "The series column."),
                    ParamSpec::of("offset", kParamString, "zero when omitted.")
                        .oneOf({"zero", "normalize", "wiggle"}),
                });
  op.prepare = [](const rapidjson::Value& s, const std::string& id,
                  TransformInfer& out) {
    return prepareFromNode(
        [](const rapidjson::Value& spec, const std::string&, std::string&)
            -> std::unique_ptr<TransformNode> {
          const std::string offS = specStr(spec, "offset", "zero");
          StackOffset off = StackOffset::Zero;
          if (offS == "normalize") off = StackOffset::Normalize;
          else if (offS == "wiggle") off = StackOffset::Wiggle;
          return std::make_unique<StackTransform>(specStr(spec, "value"),
                                                  specStr(spec, "groupBy"), off);
        },
        s, id, "stack", false, out);
  };
  registerV0Transform(
      r, std::move(op),
      "Stacks `value` per series (`groupBy`), adding each row's lower and upper "
      "stacked bounds as columns (zero, normalize or wiggle baseline).",
      R"JSON({"version":"dc-manifest/1","id":"ex-transform-stack",
"data":{"sources":[{"id":"d","columns":{"k":{"dtype":"cat"},"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"transforms":[{"id":"st","in":"d","op":"stack","stack":{"value":"y","groupBy":"k"}}],
"scales":[{"id":"s","type":"linear","domain":[0,1],"range":"width"}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"field":"x"},"y":{"field":"y"}}}]})JSON");
}

}  // namespace detail
}  // namespace dc
