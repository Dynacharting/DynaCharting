// ENC-1709 — `transform.join@1` and `transform.lookup@1` (category data): the
// one binary transform, under the two names the validator accepted for it. Two
// units, because a name is an instruction; one builder, because they are the same
// node. Ported from ManifestValidator::buildNode.
#include "TransformV0.hpp"

#include "dc/transform/transforms/Join.hpp"

namespace dc {
namespace detail {

namespace {

V0TransformOp joinOp(const std::string& name) {
  V0TransformOp op;
  op.op = name;
  op.binary = true;
  op.spec = ParamSpec::of(name, kParamObject, "{ from, key, on?, as?, fields? }.")
                .record({
                    ParamSpec::of("from", kParamString,
                                  "The right (lookup) dataset: a source or a "
                                  "transform.")
                        .reqId(),
                    ParamSpec::of("key", kParamString,
                                  "The right dataset's key column.")
                        .reqId(),
                    ParamSpec::of("on", kParamString, "The left key column."),
                    ParamSpec::of("as", kParamString,
                                  "The prefix of the looked-up columns (the left "
                                  "key when omitted)."),
                    ParamSpec::of("fields", kParamArray,
                                  "The right columns to bring over.")
                        .arrayOf(ParamSpec::of("f", kParamString)),
                });
  op.prepare = [name](const rapidjson::Value& s, const std::string& id,
                      TransformInfer& out) {
    return prepareFromNode(
        [](const rapidjson::Value& spec, const std::string&, std::string&)
            -> std::unique_ptr<TransformNode> {
          std::vector<JoinLookup> lookups;
          if (const auto* on = specMember(spec, "on")) {
            JoinLookup jl;
            jl.leftKey = on->GetString();
            jl.prefix = specStr(spec, "as", jl.leftKey);
            if (const auto* fs = specMember(spec, "fields"))
              for (const auto& f : fs->GetArray()) jl.fields.push_back(f.GetString());
            lookups.push_back(std::move(jl));
          }
          return std::make_unique<JoinTransform>(specStr(spec, "key"),
                                                 std::move(lookups));
        },
        s, id, name, true, out);
  };
  return op;
}

std::string example(const std::string& name) {
  return R"JSON({"version":"dc-manifest/1","id":"ex-transform-)JSON" + name +
         R"JSON(",
"data":{"sources":[
  {"id":"d","columns":{"k":{"dtype":"cat"},"x":{"dtype":"f32"},"y":{"dtype":"f32"}}},
  {"id":"meta","columns":{"k":{"dtype":"cat"},"w":{"dtype":"f32"}}}]},
"transforms":[{"id":"j","in":"d","op":")JSON" +
         name + R"JSON(",")JSON" + name +
         R"JSON(":{"from":"meta","key":"k","on":"k","fields":["w"]}}],
"scales":[{"id":"s","type":"linear","domain":[0,1],"range":"width"}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"field":"x"},"y":{"field":"y"}}}]})JSON";
}

const char* kDoc =
    "Looks rows of a second dataset (`from`) up by key: each input row whose "
    "`on` column matches the right dataset's `key` gets the right row's `fields`, "
    "prefixed by `as`. The output is the input's columns plus the looked-up ones.";

}  // namespace

void registerTransformJoinV1(InstructionRegistry& r) {
  registerV0Transform(r, joinOp("join"), kDoc, example("join"));
}

void registerTransformLookupV1(InstructionRegistry& r) {
  registerV0Transform(r, joinOp("lookup"),
                      std::string(kDoc) + " (`lookup` is the same node as `join`.)",
                      example("lookup"));
}

}  // namespace detail
}  // namespace dc
