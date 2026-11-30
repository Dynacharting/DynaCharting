// ENC-1691 — `scale.linear@1` (category scale): the v0 linear scale.
#include "ScaleV0.hpp"

namespace dc {
namespace detail {

namespace {
V0ScaleKind kind() {
  V0ScaleKind k;
  k.type = ScaleType::Linear;
  k.accepts = {DType::F32, DType::I32};
  k.multiField = true;
  k.niceParam = true;
  k.make = [] { return std::make_unique<LinearScale>(); };
  k.bind = [](Scale* s, Id tid, const std::vector<std::string>& fields,
              const ManifestModel::ScaleEntry& e) -> ScaleRefold {
    auto* ls = static_cast<LinearScale*>(s);
    // ENC-622: fold ALL listed fields (a candle y bound to [low, high]).
    ls->bindColumns(tid, fields);
    const bool nice = e.nice;
    const int target = e.niceTarget;
    return [ls, nice, target](const TableStore& t, const BufferByteSource& src) {
      ls->updateDomain(t, src);
      if (nice) ls->nice(target);
    };
  };
  return k;
}
}  // namespace

void registerScaleLinearV1(InstructionRegistry& r) {
  const V0ScaleKind k = kind();
  InstructionDef d;
  d.name = "scale.linear";
  d.major = 1;
  d.category = InstructionCategory::Scale;
  d.params = v0ScaleParams(k);
  d.references = {{"domainFrom.data", InstructionCategory::Data}};
  d.doc =
      "A continuous linear scale over numeric (f32/i32) columns. Its domain is "
      "either a literal [lo, hi] or the running union of one or more columns "
      "(`domainFrom`), re-folded in O(new rows) on every build; `nice` rounds that "
      "domain outward to tick-friendly bounds.";
  d.example = R"JSON({"version":"dc-manifest/1","id":"ex-scale-linear",
"data":{"sources":[{"id":"d","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"scales":[{"id":"sx","type":"linear","domainFrom":{"data":"d","fields":["x"]},
  "range":"width","nice":true},{"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"y"}}}],
"fit":[{"type":"lifetime","scale":"sy"}]})JSON";
  d.apply = [k](const InstructionNode& n, ManifestModel& m) {
    return applyV0Scale(n, m, k);
  };
  mustAdd(r, std::move(d));
}

}  // namespace detail
}  // namespace dc
