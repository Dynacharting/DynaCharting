// ENC-1691 — the common v0 scale parse. See ScaleV0.hpp.
#include "ScaleV0.hpp"

namespace dc {
namespace detail {

std::vector<ParamSpec> v0ScaleParams(const V0ScaleKind& kind) {
  std::vector<ParamSpec> p = {
      ParamSpec::of("id", kParamString, "The scale id channels refer to.").reqId(),
      ParamSpec::of("range", kParamString | kParamArray,
                    "`width` => [0,1]; `height` => [1,0] (screen y grows down); or "
                    "an explicit [r0, r1] pair.")
          .oneOf({"width", "height"})
          .arrayOf(ParamSpec::of("r", kParamNumber)),
      ParamSpec::of("domain", kParamArray,
                    "A literal [lo, hi] domain. Exclusive with `domainFrom`.")
          .arrayOf(ParamSpec::of("d", kParamNumber)),
      ParamSpec::of("domainFrom", kParamObject,
                    "Auto-domain from a source's column(s), folded each build. "
                    "Exclusive with `domain`.")
          .record({
              ParamSpec::of("data", kParamString, "The source id.").reqId(),
              ParamSpec::of("field", kParamString, "One column."),
              ParamSpec::of("fields", kParamArray,
                            kind.multiField
                                ? "Several columns; the domain is their union."
                                : "Columns; this scale binds the first.")
                  .arrayOf(ParamSpec::of("f", kParamString)),
          }),
  };
  if (kind.niceParam) {
    p.push_back(ParamSpec::of("nice", kParamBool,
                              "Round the auto-domain outward to nice bounds."));
  }
  return p;
}

ManifestResult applyV0Scale(const InstructionNode& node, ManifestModel& m,
                            const V0ScaleKind& kind) {
  const auto& v = node.json;
  ManifestModel::ScaleEntry decl;
  decl.id = v["id"].GetString();
  decl.instruction = node.def.key();
  decl.type = kind.type;
  decl.accepts = kind.accepts;
  decl.acceptsStreamX = kind.acceptsStreamX;
  decl.scale = kind.make();

  // range
  auto rangeIt = v.FindMember("range");
  if (rangeIt != v.MemberEnd()) {
    const auto& r = rangeIt->value;
    if (r.IsString()) {
      const std::string s = r.GetString();
      if (s == "width") decl.scale->setRange(0.0, 1.0);
      else decl.scale->setRange(1.0, 0.0);  // "height" (schema-checked)
    } else {
      if (r.Size() != 2) {
        return {ManifestStatus::BadParam,
                node.where + ": param 'range' must be a [r0, r1] pair"};
      }
      decl.scale->setRange(r[0].GetDouble(), r[1].GetDouble());
    }
  }

  // nice (the schema only admits it on units that take it)
  auto niceIt = v.FindMember("nice");
  if (niceIt != v.MemberEnd()) decl.nice = niceIt->value.GetBool();

  auto domIt = v.FindMember("domain");
  auto fromIt = v.FindMember("domainFrom");
  if (domIt != v.MemberEnd() && fromIt != v.MemberEnd()) {
    return {ManifestStatus::BadParam,
            node.where + ": give 'domain' or 'domainFrom', not both"};
  }
  if (domIt != v.MemberEnd()) {
    const auto& d = domIt->value;
    if (d.Size() != 2) {
      return {ManifestStatus::BadParam,
              node.where + ": param 'domain' must be a [lo, hi] pair"};
    }
    decl.scale->setDomain(d[0].GetDouble(), d[1].GetDouble());
    decl.literalDomain = true;
  } else if (fromIt != v.MemberEnd()) {
    const auto& from = fromIt->value;
    // §6.1 #1: the data ref must resolve to a declared source.
    const std::string dataId = from["data"].GetString();
    const ManifestModel::Source* src = m.source(dataId);
    if (!src) {
      return {ManifestStatus::DanglingRef,
              node.where + ": domainFrom.data '" + dataId +
                  "' does not resolve to a data source or transform"};
    }
    std::vector<std::string> fields;
    auto fIt = from.FindMember("field");
    if (fIt != from.MemberEnd()) fields.push_back(fIt->value.GetString());
    auto fsIt = from.FindMember("fields");
    if (fsIt != from.MemberEnd())
      for (const auto& f : fsIt->value.GetArray()) fields.push_back(f.GetString());
    if (fields.empty()) {
      return {ManifestStatus::DanglingRef,
              node.where + ": domainFrom has neither 'field' nor 'fields'"};
    }
    for (const auto& f : fields) {
      auto cit = src->columnByName.find(f);
      if (cit == src->columnByName.end()) {
        return {ManifestStatus::UnknownColumn,
                node.where + ": domainFrom field '" + f +
                    "' is not a column of source '" + dataId + "'"};
      }
      // §6.1 #2: the column dtype must be accepted by the scale (ENC-1748:
      // scale.time@1 also takes a stream's ordinal x lane).
      const DType dt = src->columns[cit->second].dtype;
      const std::string why = ManifestModel::bindColumnToScale(decl, *src, f, dt);
      if (!why.empty()) {
        return {ManifestStatus::DTypeMismatch, node.where + " " + why};
      }
    }
    decl.domainTable = src->tableId;
    decl.domainColumn = fields.front();
    decl.domainColumns = fields;
    decl.autodomain = true;
    decl.refold = kind.bind(decl.scale.get(), decl.domainTable, fields, decl);
    // ENC-1717: re-binding resets every streaming reducer of the scale; the
    // domain itself goes back to empty, so a table emptied by eviction leaves
    // the scale exactly as a fresh load would (refold skips a column with no
    // rows). The scale object outlives `decl` (it moves into the model).
    decl.resetDomain = [bind = kind.bind, s = decl.scale.get(), tid = decl.domainTable,
                        fields, nice = decl.nice, target = decl.niceTarget,
                        stream = decl.ordinalStream]() {
      ManifestModel::ScaleEntry e;
      e.nice = nice;
      e.niceTarget = target;
      e.ordinalStream = stream;
      bind(s, tid, fields, e);
      s->setDomain(Domain{});
    };
  }

  m.addScale(std::move(decl));
  return {};
}

}  // namespace detail
}  // namespace dc
