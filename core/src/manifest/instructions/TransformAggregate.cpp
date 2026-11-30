// ENC-1709 — `transform.aggregate@1` (category data): group-by + measures.
// Ported from ManifestValidator::buildNode.
#include "TransformV0.hpp"

#include "dc/transform/transforms/Aggregate.hpp"

namespace dc {
namespace detail {

void registerTransformAggregateV1(InstructionRegistry& r) {
  V0TransformOp op;
  op.op = "aggregate";
  op.spec =
      ParamSpec::of("aggregate", kParamObject, "{ groupBy?, ops? }.")
          .record({
              ParamSpec::of("groupBy", kParamArray, "The grouping columns.")
                  .arrayOf(ParamSpec::of("g", kParamString)),
              ParamSpec::of("ops", kParamArray, "The measures, one output column each.")
                  .arrayOf(
                      ParamSpec::of("measure", kParamObject, "{ agg?, field?, as? }.")
                          .record({
                              ParamSpec::of("agg", kParamString,
                                            "The reducer; count when omitted. "
                                            "first/last are typed as min/max.")
                                  .oneOf({"count", "sum", "mean", "min", "max",
                                          "median", "p50", "first", "last"}),
                              ParamSpec::of("field", kParamString, "The input column."),
                              ParamSpec::of("as", kParamString, "The output column."),
                          })),
          });
  op.prepare = [](const rapidjson::Value& s, const std::string& id,
                  TransformInfer& out) {
    return prepareFromNode(
        [](const rapidjson::Value& spec, const std::string&, std::string&)
            -> std::unique_ptr<TransformNode> {
          std::vector<std::string> groupBy;
          if (const auto* gb = specMember(spec, "groupBy"))
            for (const auto& g : gb->GetArray()) groupBy.push_back(g.GetString());
          std::vector<AggMeasure> measures;
          if (const auto* ops = specMember(spec, "ops")) {
            for (const auto& o : ops->GetArray()) {
              AggMeasure m;
              const std::string a = specStr(o, "agg", "count");
              if (a == "count") m.op = AggOp::Count;
              else if (a == "sum") m.op = AggOp::Sum;
              else if (a == "mean") m.op = AggOp::Mean;
              else if (a == "min" || a == "first") m.op = AggOp::Min;
              else if (a == "max" || a == "last") m.op = AggOp::Max;
              else m.op = AggOp::Median;  // median / p50 (schema-checked)
              m.field = specStr(o, "field");
              m.as = specStr(o, "as");
              measures.push_back(std::move(m));
            }
          }
          return std::make_unique<AggregateTransform>(std::move(groupBy),
                                                      std::move(measures));
        },
        s, id, "aggregate", false, out);
  };
  registerV0Transform(
      r, std::move(op),
      "Groups the input by `groupBy` and reduces each group to one row: the group "
      "keys plus one column per measure in `ops`.",
      R"JSON({"version":"dc-manifest/1","id":"ex-transform-aggregate",
"data":{"sources":[{"id":"d","columns":{"k":{"dtype":"cat"},"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"transforms":[{"id":"g","in":"d","op":"aggregate",
  "aggregate":{"groupBy":["k"],"ops":[{"field":"y","agg":"sum","as":"total"}]}}],
"scales":[{"id":"s","type":"linear","domain":[0,1],"range":"width"}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"field":"x"},"y":{"field":"y"}}}]})JSON");
}

}  // namespace detail
}  // namespace dc
