// ENC-1697 — the `fit` section and the shared fit apply. See FitV1.hpp.
#include "FitV1.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <unordered_map>

namespace dc {
namespace detail {

namespace {

ManifestResult fail(ManifestStatus s, std::string msg, std::string node = {},
                    std::string path = {}) {
  return ManifestResult{s, std::move(msg), std::move(node), std::move(path)};
}

// The channels that place a mark vertically. A scale bound on any of them is a
// "Y scale" and needs a fit policy (SPEC D5, §5 Q8).
bool isYGroup(Channel c) {
  switch (c) {
    case Channel::Y:
    case Channel::Y2:
    case Channel::Open:
    case Channel::High:
    case Channel::Low:
    case Channel::Close:
      return true;
    default:
      return false;
  }
}

// "fit.visibleX@1, fit.lifetime@1, fit.fixed@1" — read off the registry, so a
// new policy unit appears in the error with no edit here.
std::string policyList(const ManifestModel& m) {
  std::string out;
  if (m.registry) {
    for (const auto* u : m.registry->inCategory(InstructionCategory::Fit)) {
      if (u->modifier) continue;
      out += (out.empty() ? "" : ", ") + u->key();
    }
  }
  return out.empty() ? std::string("fit.*") : "fit.*: " + out;
}

std::string scalePath(const std::string& id) { return "scales['" + id + "']"; }

ManifestResult resolveScale(const InstructionNode& node, ManifestModel& m,
                            ManifestModel::FitEntry*& out) {
  const std::string id = node.json["scale"].GetString();
  const ManifestModel::ScaleEntry* e = m.scaleEntry(id);
  if (!e) {
    return fail(ManifestStatus::DanglingRef,
                node.where + ": scale '" + id + "' does not resolve to a declared scale");
  }
  if (e->type != ScaleType::Linear) {
    return fail(ManifestStatus::BadParam,
                node.where + ": scale '" + id + "' is " + e->instruction +
                    "; a fit gives a continuous (scale.linear) Y scale its domain");
  }
  if (e->autodomain || e->literalDomain) {
    return fail(ManifestStatus::BadParam,
                node.where + ": scale '" + id + "' declares '" +
                    (e->autodomain ? "domainFrom" : "domain") +
                    "'; a fitted scale's domain is the fit's, so remove it");
  }
  auto it = m.fitByScale.find(id);
  if (it == m.fitByScale.end()) {
    ManifestModel::FitEntry f;
    f.scaleId = id;
    it = m.fitByScale.emplace(id, m.fits.size()).first;
    m.fits.push_back(std::move(f));
  }
  out = &m.fits[it->second];
  return {};
}

// Runs once after every fit node applied — and when there is no `fit` section at
// all, because then the error is the absence (SectionDef::finalizeWhenAbsent).
ManifestResult finalizeFits(ManifestModel& m) {
  // Which scales place marks vertically, and which horizontally.
  struct Use {
    std::string markId;
    std::string channel;
  };
  std::unordered_map<std::string, Use> yUse, xUse;
  for (const auto& md : m.marks) {
    for (const auto& cd : md.channels) {
      if (cd.isConstant || cd.scaleId.empty()) continue;
      auto& use = isYGroup(cd.channel) ? yUse : xUse;
      use.emplace(cd.scaleId, Use{md.id, toString(cd.channel)});
    }
  }

  // Every fit names a Y scale, and has a policy.
  for (auto& f : m.fits) {
    auto xi = xUse.find(f.scaleId);
    if (xi != xUse.end()) {
      return fail(ManifestStatus::BadParam,
                  "fit: scale '" + f.scaleId + "' is bound on channel '" +
                      xi->second.channel + "' of mark '" + xi->second.markId +
                      "'; a fit gives a Y scale its domain, and a scale it fits "
                      "must place marks only vertically",
                  f.scaleId, scalePath(f.scaleId));
    }
    if (!yUse.count(f.scaleId)) {
      return fail(ManifestStatus::BadParam,
                  "fit: scale '" + f.scaleId +
                      "' is bound on no y channel of any mark, so there is nothing "
                      "for a fit to fit",
                  f.scaleId, scalePath(f.scaleId));
    }
    if (f.policy.empty()) {
      std::string mods;
      for (const auto& k : f.modifiers) mods += (mods.empty() ? "" : ", ") + k;
      return fail(ManifestStatus::MissingSection,
                  "fit: scale '" + f.scaleId + "' has only the modifier " + mods +
                      ", which never satisfies the fit requirement on its own; add "
                      "one fit policy (" + policyList(m) + ")",
                  f.scaleId, scalePath(f.scaleId));
    }
  }

  // Every continuous Y scale has a fit. No default (SPEC D5).
  for (const auto& s : m.scales) {
    if (s.type != ScaleType::Linear) continue;
    auto yi = yUse.find(s.id);
    if (yi == yUse.end() || m.fitByScale.count(s.id)) continue;
    return fail(ManifestStatus::MissingSection,
                "fit: scale '" + s.id + "' places mark '" + yi->second.markId +
                    "' on channel '" + yi->second.channel +
                    "' and has no fit policy; add a `fit` node naming it (" +
                    policyList(m) + "). There is no default fit (SPEC D5)",
                s.id, scalePath(s.id));
  }

  // Resolve each fitted scale's series: the marks it places, and their columns.
  for (auto& f : m.fits) {
    for (const auto& md : m.marks) {
      bool binds = false;
      for (const auto& cd : md.channels)
        if (isYGroup(cd.channel) && !cd.isConstant && cd.scaleId == f.scaleId)
          binds = true;
      if (!binds) continue;

      const ManifestModel::Source* src = m.source(md.from);
      ManifestModel::FitSeries s;
      s.tableId = md.tableId;
      s.markId = md.id;
      for (const auto& cd : md.channels) {
        if (isYGroup(cd.channel)) {
          // A fit moves the whole mark through ONE transform (D10), so every
          // vertical channel must be in the fitted scale's space. A constant or
          // another scale would be moved too, and land in the wrong place.
          if (cd.isConstant || cd.scaleId != f.scaleId) {
            const std::string what =
                cd.isConstant ? std::string("a constant value")
                              : (cd.scaleId.empty() ? std::string("no scale")
                                                    : "scale '" + cd.scaleId + "'");
            return fail(ManifestStatus::BadParam,
                        "fit: mark '" + md.id + "' binds channel '" +
                            toString(cd.channel) + "' to " + what +
                            " beside fitted scale '" + f.scaleId +
                            "'; every y channel of a fitted mark must bind that "
                            "scale (LIMITATIONS.md DC-L-1697)",
                        md.id, "marks['" + md.id + "'].encoding");
          }
          if (std::find(s.yFields.begin(), s.yFields.end(), cd.field) ==
              s.yFields.end())
            s.yFields.push_back(cd.field);
        } else if (cd.channel == Channel::X && !cd.isConstant) {
          s.xField = cd.field;
          s.xScaleId = cd.scaleId;
          if (src) {
            auto ci = src->columnByName.find(cd.field);
            if (ci != src->columnByName.end())
              s.xTimestamp = src->columns[ci->second].dtype == DType::Timestamp;
          }
        }
      }
      f.series.push_back(std::move(s));
    }
  }
  return {};
}

}  // namespace

void registerFitSection(InstructionRegistry& r) {
  SectionDef fit;
  fit.key = "fit";
  fit.shape = SectionShape::List;
  fit.category = InstructionCategory::Fit;
  fit.prefix = "fit";
  fit.required = false;  // absent is fine only when there is no Y scale; the
                         // finalize decides, so the error names the scale
  fit.order = 50;
  fit.unknownStatus = ManifestStatus::UnknownInstruction;
  fit.doc =
      "Fit (required for every continuous Y scale): each node gives one scale its "
      "domain policy, or modifies it. Exactly one policy per Y scale; no default.";
  fit.finalize = finalizeFits;
  fit.finalizeWhenAbsent = true;
  std::string err;
  if (!r.addSection(std::move(fit), &err)) {
    std::fprintf(stderr, "dc: built-in section registration failed: %s\n",
                 err.c_str());
    std::abort();
  }
}

std::vector<ParamSpec> fitParams(std::vector<ParamSpec> extra) {
  std::vector<ParamSpec> p = {
      ParamSpec::of("scale", kParamString,
                    "The continuous (scale.linear) Y scale this fit applies to.")
          .reqId(),
  };
  for (auto& e : extra) p.push_back(std::move(e));
  return p;
}

ManifestResult applyFitPolicy(const InstructionNode& node, ManifestModel& m,
                              ManifestModel::FitPolicyFn compute) {
  ManifestModel::FitEntry* f = nullptr;
  if (auto r = resolveScale(node, m, f); !r.ok()) return r;
  if (!f->policy.empty()) {
    return fail(ManifestStatus::BadParam,
                node.where + ": scale '" + f->scaleId + "' already has fit policy " +
                    f->policy + " (" + f->policyPath +
                    "); a Y scale takes exactly one policy");
  }
  f->policy = node.def.key();
  f->policyPath = node.where;
  f->compute = std::move(compute);
  return {};
}

ManifestResult applyFitModifier(const InstructionNode& node, ManifestModel& m,
                                ManifestModel::FitModifierFn modify) {
  ManifestModel::FitEntry* f = nullptr;
  if (auto r = resolveScale(node, m, f); !r.ok()) return r;
  const std::string key = node.def.key();
  if (std::find(f->modifiers.begin(), f->modifiers.end(), key) != f->modifiers.end()) {
    return fail(ManifestStatus::DuplicateId,
                node.where + ": scale '" + f->scaleId + "' already has " + key);
  }
  f->modifiers.push_back(key);
  f->modify.push_back(std::move(modify));
  return {};
}

}  // namespace detail
}  // namespace dc
