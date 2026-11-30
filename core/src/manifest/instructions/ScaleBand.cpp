// ENC-1691 — `scale.band@1` (category scale): the v0 band scale.
#include "ScaleV0.hpp"

namespace dc {
namespace detail {

namespace {
V0ScaleKind kind() {
  V0ScaleKind k;
  k.type = ScaleType::Band;
  k.accepts = {DType::Cat};
  k.multiField = false;
  k.make = [] { return std::make_unique<BandScale>(); };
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

void registerScaleBandV1(InstructionRegistry& r) {
  const V0ScaleKind k = kind();
  InstructionDef d;
  d.name = "scale.band";
  d.major = 1;
  d.category = InstructionCategory::Scale;
  d.params = v0ScaleParams(k);
  d.references = {{"domainFrom.data", InstructionCategory::Data}};
  d.doc =
      "An ordinal band scale over a `cat` column: each category gets an equal "
      "band of the range, in arrival order of its dictionary code.";
  d.example = R"JSON({"version":"dc-manifest/1","id":"ex-scale-band",
"data":{"sources":[{"id":"d","columns":{"k":{"dtype":"cat"},"y":{"dtype":"f32"}}}]},
"scales":[{"id":"sx","type":"band","domainFrom":{"data":"d","field":"k"},"range":"width"}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"scale":"sx","field":"k"},"y":{"field":"y"}}}]})JSON";
  d.apply = [k](const InstructionNode& n, ManifestModel& m) {
    return applyV0Scale(n, m, k);
  };
  mustAdd(r, std::move(d));
}

}  // namespace detail
}  // namespace dc
