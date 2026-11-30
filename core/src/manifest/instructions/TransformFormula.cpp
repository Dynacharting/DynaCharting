// ENC-1709 — `transform.formula@1` (category data): a computed column. Ported
// from ManifestValidator::buildNode.
#include "TransformV0.hpp"

#include "dc/transform/transforms/Formula.hpp"

namespace dc {
namespace detail {

void registerTransformFormulaV1(InstructionRegistry& r) {
  V0TransformOp op;
  op.op = "formula";
  op.spec = ParamSpec::of("formula", kParamObject, "{ expr, as }.")
                .record({
                    ParamSpec::of("expr", kParamString,
                                  "An expression over the input's columns.")
                        .reqId(),
                    ParamSpec::of("as", kParamString, "The output column name.")
                        .reqId(),
                });
  op.prepare = [](const rapidjson::Value& s, const std::string& id,
                  TransformInfer& out) {
    return prepareFromNode(
        [](const rapidjson::Value& spec, const std::string&, std::string&)
            -> std::unique_ptr<TransformNode> {
          return std::make_unique<FormulaTransform>(specStr(spec, "expr"),
                                                    specStr(spec, "as"));
        },
        s, id, "formula", false, out);
  };
  registerV0Transform(
      r, std::move(op),
      "Adds one column, `as`, computed per row by an expression over the input's "
      "columns. The output is the input's columns plus `as`.",
      R"JSON({"version":"dc-manifest/1","id":"ex-transform-formula",
"data":{"sources":[{"id":"d","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"transforms":[{"id":"dbl","in":"d","op":"formula","formula":{"expr":"y*2","as":"y2"}}],
"scales":[{"id":"s","type":"linear","domain":[0,1],"range":"width"}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"field":"x"},"y":{"field":"y"}}}]})JSON");
}

}  // namespace detail
}  // namespace dc
