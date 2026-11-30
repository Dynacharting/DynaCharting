// ENC-1709 — `transform.bin@1` (category data): bucket a numeric column. Ported
// from ManifestValidator::buildNode.
#include "TransformV0.hpp"

#include "dc/transform/transforms/Bin.hpp"

#include <cmath>

namespace dc {
namespace detail {

void registerTransformBinV1(InstructionRegistry& r) {
  V0TransformOp op;
  op.op = "bin";
  op.spec = ParamSpec::of("bin", kParamObject, "{ field, as, step? | maxbins? }.")
                .record({
                    ParamSpec::of("field", kParamString, "The input column.").reqId(),
                    ParamSpec::of("as", kParamString, "The bucket column name.")
                        .reqId(),
                    ParamSpec::of("step", kParamNumber, "A fixed bucket width."),
                    ParamSpec::of("maxbins", kParamNumber,
                                  "At most this many nice buckets (10 when neither "
                                  "`step` nor `maxbins` is given).")
                        .intIn(1, 1e6),
                });
  op.prepare = [](const rapidjson::Value& s, const std::string& id,
                  TransformInfer& out) {
    return prepareFromNode(
        [](const rapidjson::Value& spec, const std::string& tid, std::string& err)
            -> std::unique_ptr<TransformNode> {
          const std::string field = specStr(spec, "field");
          const std::string as = specStr(spec, "as");
          const auto* st = specMember(spec, "step");
          if (st && !(st->GetDouble() > 0 && std::isfinite(st->GetDouble()))) {
            err = "bin '" + tid + "': step must be a positive, finite width";
            return nullptr;
          }
          if (st)
            return std::make_unique<BinTransform>(
                BinTransform::byStep(field, st->GetDouble(), as));
          int maxbins = 10;
          if (const auto* mb = specMember(spec, "maxbins"))
            maxbins = static_cast<int>(mb->GetDouble());
          return std::make_unique<BinTransform>(
              BinTransform::byMaxBins(field, maxbins, as));
        },
        s, id, "bin", false, out);
  };
  registerV0Transform(
      r, std::move(op),
      "Adds one column, `as`, holding the bucket each row's `field` falls in "
      "(fixed `step`, or at most `maxbins` nice buckets).",
      R"JSON({"version":"dc-manifest/1","id":"ex-transform-bin",
"data":{"sources":[{"id":"d","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"transforms":[{"id":"b","in":"d","op":"bin","bin":{"field":"x","maxbins":5,"as":"bucket"}}],
"scales":[{"id":"s","type":"linear","domain":[0,1],"range":"width"}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"field":"x"},"y":{"field":"y"}}}]})JSON");
}

}  // namespace detail
}  // namespace dc
