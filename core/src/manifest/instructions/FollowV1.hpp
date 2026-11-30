// ENC-1698 — the common part of the `follow` instructions (SPEC
// specs/2026-11-30-manifest-view-plan/SPEC.md §2 D5, D10; §5 Q8).
//
// A follow policy says how the view's X window tracks a stream that keeps
// growing. The `follow` section is a single node: at most one policy.
//
//   * follow.live@1       — the window is pinned to the newest row. A pan moves
//                           the view, and the next append re-pins it.
//   * follow.holdOnPan@1  — the window is pinned to the newest row until a pan;
//                           then it is held (appends do not move it) until an
//                           explicit viewport reset resumes following.
//
// THERE IS NO DEFAULT. The section's finalize runs even when the section is
// absent (SectionDef::finalizeWhenAbsent) and fails a manifest that draws from a
// LIVE source (ManifestModel::Source::live) with no follow policy, naming the
// follow.* units the registry holds. A manifest with no live source needs none.
//
// HOW FOLLOW MOVES THE VIEW (D10): over discovered data the window moves a
// transform, not a vertex byte (Manifest::view(), Manifest.hpp).
#pragma once

#include "Builtins.hpp"

namespace dc {
namespace detail {

// The `follow` section (order 55: after the marks, whose x bindings name the
// view's X scale, and after `fit`).
void registerFollowSection(InstructionRegistry& r);

// Record `node` as the manifest's follow policy.
ManifestResult applyFollowPolicy(const InstructionNode& node, ManifestModel& m,
                                 bool resumeOnAppend);

}  // namespace detail
}  // namespace dc
