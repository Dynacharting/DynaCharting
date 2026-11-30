// ENC-1709 — `transform.sort@1` (category data): reorder rows, or add a rank
// column. Ported from ManifestValidator::buildNode.
#include "TransformV0.hpp"

#include "dc/transform/transforms/Sort.hpp"

namespace dc {
namespace detail {

void registerTransformSortV1(InstructionRegistry& r) {
  V0TransformOp op;
  op.op = "sort";
  op.spec = ParamSpec::of("sort", kParamObject, "{ field | key, order?, as? }.")
                .record({
                    ParamSpec::of("field", kParamString, "The sort key column."),
                    ParamSpec::of("key", kParamString, "Alias of `field`."),
                    ParamSpec::of("order", kParamString, "ascending when omitted.")
                        .oneOf({"ascending", "descending"}),
                    ParamSpec::of("as", kParamString,
                                  "When given, add this rank column instead of "
                                  "reordering the rows."),
                });
  op.prepare = [](const rapidjson::Value& s, const std::string& id,
                  TransformInfer& out) {
    return prepareFromNode(
        [](const rapidjson::Value& spec, const std::string& tid, std::string& err)
            -> std::unique_ptr<TransformNode> {
          std::string key = specStr(spec, "field");
          if (key.empty()) key = specStr(spec, "key");
          if (key.empty()) {
            err = "sort '" + tid + "': needs a key field ('field' or 'key')";
            return nullptr;
          }
          const bool asc = specStr(spec, "order", "ascending") != "descending";
          const std::string as = specStr(spec, "as");
          if (!as.empty())
            return std::make_unique<SortTransform>(SortTransform::rank(key, as, asc));
          return std::make_unique<SortTransform>(SortTransform::reorder(key, asc));
        },
        s, id, "sort", false, out);
  };
  registerV0Transform(
      r, std::move(op),
      "Reorders the input's rows by a key column, or — with `as` — keeps the order "
      "and adds the rows' rank as a column. A global recompute: every row can move "
      "on every update.",
      R"JSON({"version":"dc-manifest/1","id":"ex-transform-sort",
"data":{"sources":[{"id":"d","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"transforms":[{"id":"ranked","in":"d","op":"sort","sort":{"field":"y","as":"rank"},
  "stream":{"class":"globalRecompute","cadence":"perFrame"}}],
"scales":[{"id":"s","type":"linear","domain":[0,1],"range":"width"}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"field":"x"},"y":{"field":"y"}}}]})JSON");
}

}  // namespace detail
}  // namespace dc
