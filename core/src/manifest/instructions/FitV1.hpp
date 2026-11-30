// ENC-1697 — the common part of the `fit` instructions (SPEC
// specs/2026-11-30-manifest-view-plan/SPEC.md §2 D5, D10; §5 Q8).
//
// A fit gives ONE continuous Y scale its domain. It is the only thing that may:
// a scale named by a fit declares neither `domain` nor `domainFrom`.
//
//   * POLICY units (exactly one per Y scale): fit.visibleX@1, fit.lifetime@1,
//     fit.fixed@1. Each sets ManifestModel::FitEntry::compute.
//   * MODIFIER units (any number, composed in manifest order after the policy):
//     fit.includeZero@1. Each appends a FitEntry::modify step. A modifier never
//     satisfies the requirement on its own (InstructionDef::modifier).
//
// THERE IS NO DEFAULT. The `fit` section's finalize runs even when the section is
// absent (SectionDef::finalizeWhenAbsent) and fails every continuous scale that a
// mark binds on a y-group channel (y, y2, open/high/low/close) and that no policy
// names, with an error naming the fit.* policies the registry holds.
//
// HOW A FIT MOVES THE VIEW (D10): Manifest::build encodes a fitted scale against
// a sticky REFERENCE domain and expresses the fit as a y scale+offset on a
// transform (Manifest::fits()), so a fit change over discovered data is a
// transform write, not a re-encode. See Manifest.hpp.
#pragma once

#include "Builtins.hpp"

namespace dc {
namespace detail {

// The `fit` section (order 50: after the marks, whose bindings say which scales
// are Y scales).
void registerFitSection(InstructionRegistry& r);

// The params every fit unit shares (`scale`), plus `extra`.
std::vector<ParamSpec> fitParams(std::vector<ParamSpec> extra = {});

// Apply one fit node to the scale it names: resolves and checks the scale, then
// records `compute` (a policy) or `modify` (a modifier) on its FitEntry.
ManifestResult applyFitPolicy(const InstructionNode& node, ManifestModel& m,
                              ManifestModel::FitPolicyFn compute);
ManifestResult applyFitModifier(const InstructionNode& node, ManifestModel& m,
                                ManifestModel::FitModifierFn modify);

// Fold `v` into [lo, hi] (`any` says whether anything has been folded yet).
inline void foldInto(double v, bool& any, double& lo, double& hi) {
  if (!any) {
    lo = hi = v;
    any = true;
  } else {
    if (v < lo) lo = v;
    if (v > hi) hi = v;
  }
}

}  // namespace detail
}  // namespace dc
