// ENC-1709 — `transform.filter@1` (category data): keep the rows a predicate
// expression holds for. Ported from ManifestValidator::buildNode.
#include "TransformV0.hpp"

#include "dc/transform/transforms/Filter.hpp"

namespace dc {
namespace detail {

void registerTransformFilterV1(InstructionRegistry& r) {
  V0TransformOp op;
  op.op = "filter";
  op.spec = ParamSpec::of("filter", kParamString | kParamObject,
                          "The predicate: a bare expression string, or "
                          "{ expr } / { predicate }.")
                .record({
                    ParamSpec::of("expr", kParamString, "The predicate expression."),
                    ParamSpec::of("predicate", kParamString, "Alias of `expr`."),
                });
  op.prepare = [](const rapidjson::Value& s, const std::string& id,
                  TransformInfer& out) {
    return prepareFromNode(
        [](const rapidjson::Value& spec, const std::string& tid, std::string& err)
            -> std::unique_ptr<TransformNode> {
          std::string pred = spec.IsString() ? spec.GetString() : specStr(spec, "expr");
          if (pred.empty()) pred = specStr(spec, "predicate");
          if (pred.empty()) {
            err = "filter '" + tid + "': missing predicate expr";
            return nullptr;
          }
          return std::make_unique<FilterTransform>(pred);
        },
        s, id, "filter", false, out);
  };
  registerV0Transform(
      r, std::move(op),
      "Keeps the rows of its input for which a predicate expression over the "
      "input's columns holds. The output has the input's columns.",
      R"JSON({"version":"dc-manifest/1","id":"ex-transform-filter",
"data":{"sources":[{"id":"d","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"transforms":[{"id":"pos","in":"d","op":"filter","filter":{"expr":"y > 0"}}],
"scales":[{"id":"s","type":"linear","domain":[0,1],"range":"width"}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"field":"x"},"y":{"field":"y"}}}]})JSON");
}

}  // namespace detail
}  // namespace dc
