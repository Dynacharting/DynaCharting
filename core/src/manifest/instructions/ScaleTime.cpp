// ENC-1691 — `scale.time@1` (category scale): the v0 time scale.
#include "ScaleV0.hpp"

namespace dc {
namespace detail {

namespace {
V0ScaleKind kind() {
  V0ScaleKind k;
  k.type = ScaleType::Time;
  k.accepts = {DType::Timestamp};
  k.multiField = false;
  k.make = [] { return std::make_unique<TimeScale>(); };
  k.bind = [](Scale* s, Id tid, const std::vector<std::string>& fields,
              const ManifestModel::ScaleEntry&) -> ScaleRefold {
    auto* ts = static_cast<TimeScale*>(s);
    ts->bindColumn(tid, fields.front());  // single-column by design
    return [ts](const TableStore& t, const BufferByteSource& src) {
      ts->updateDomain(t, src);
    };
  };
  return k;
}
}  // namespace

void registerScaleTimeV1(InstructionRegistry& r) {
  const V0ScaleKind k = kind();
  InstructionDef d;
  d.name = "scale.time";
  d.major = 1;
  d.category = InstructionCategory::Scale;
  d.params = v0ScaleParams(k);
  d.references = {{"domainFrom.data", InstructionCategory::Data}};
  d.doc =
      "A time scale over an i64 epoch-ms `timestamp` column. Domain maths runs in "
      "f64 against a CPU-held base epoch, so positions never pass through an "
      "overflowing f32 epoch-ms. Binds the first `domainFrom` field.";
  d.example = R"JSON({"version":"dc-manifest/1","id":"ex-scale-time",
"data":{"sources":[{"id":"d","columns":{"t":{"dtype":"timestamp"},"y":{"dtype":"f32"}}}]},
"scales":[{"id":"xt","type":"time","domainFrom":{"data":"d","field":"t"},"range":"width"}],
"marks":[{"id":"l","type":"line","from":"d",
  "encoding":{"x":{"scale":"xt","field":"t"},"y":{"field":"y"}}}]})JSON";
  d.apply = [k](const InstructionNode& n, ManifestModel& m) {
    return applyV0Scale(n, m, k);
  };
  mustAdd(r, std::move(d));
}

}  // namespace detail
}  // namespace dc
