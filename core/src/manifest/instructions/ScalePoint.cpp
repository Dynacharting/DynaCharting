// ENC-1691 — `scale.point@1` (category scale): the v0 point scale.
#include "ScaleV0.hpp"

namespace dc {
namespace detail {

namespace {
V0ScaleKind kind() {
  V0ScaleKind k;
  k.type = ScaleType::Point;
  k.accepts = {DType::Cat};
  k.multiField = false;
  k.make = [] { return std::make_unique<PointScale>(); };
  k.bind = [](Scale* s, Id tid, const std::vector<std::string>& fields,
              const ManifestModel::ScaleEntry&) -> ScaleRefold {
    auto* os = static_cast<OrdinalScale*>(s);
    os->bindColumn(tid, fields.front());
    return [os](const TableStore& t, const BufferByteSource&) {
      os->updateDomain(t);
    };
  };
  return k;
}
}  // namespace

void registerScalePointV1(InstructionRegistry& r) {
  const V0ScaleKind k = kind();
  InstructionDef d;
  d.name = "scale.point";
  d.major = 1;
  d.category = InstructionCategory::Scale;
  d.params = v0ScaleParams(k);
  d.references = {{"domainFrom.data", InstructionCategory::Data}};
  d.doc =
      "An ordinal point scale over a `cat` column: each category maps to one "
      "evenly spaced point of the range (a band scale with zero bandwidth).";
  d.example = R"JSON({"version":"dc-manifest/1","id":"ex-scale-point",
"data":{"sources":[{"id":"d","columns":{"k":{"dtype":"cat"},"y":{"dtype":"f32"}}}]},
"scales":[{"id":"sx","type":"point","domainFrom":{"data":"d","field":"k"},"range":"width"}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"scale":"sx","field":"k"},"y":{"field":"y"}}}]})JSON";
  d.apply = [k](const InstructionNode& n, ManifestModel& m) {
    return applyV0Scale(n, m, k);
  };
  mustAdd(r, std::move(d));
}

}  // namespace detail
}  // namespace dc
