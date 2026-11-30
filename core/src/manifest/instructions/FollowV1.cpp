// ENC-1698 — the `follow` section and the shared follow apply. See FollowV1.hpp.
#include "FollowV1.hpp"

#include <cstdio>
#include <cstdlib>

namespace dc {
namespace detail {

namespace {

// "follow.holdOnPan@1, follow.live@1" — read off the registry, so a new policy
// unit appears in the error with no edit here.
std::string policyList(const ManifestModel& m) {
  std::string out;
  if (m.registry) {
    for (const auto* u : m.registry->inCategory(InstructionCategory::Follow)) {
      if (u->modifier) continue;
      out += (out.empty() ? "" : ", ") + u->key();
    }
  }
  return out.empty() ? std::string("follow.*") : "follow.*: " + out;
}

// Runs once after the section applied — and when there is no `follow` section
// at all, because then the error is the absence (SectionDef::finalizeWhenAbsent).
ManifestResult finalizeFollow(ManifestModel& m) {
  if (!m.follow.declared) {
    // A live source with no follow policy: no default (SPEC D5, §5 Q8).
    for (const auto& md : m.marks) {
      const ManifestModel::Source* s = m.source(md.from);
      if (!s || !s->live) continue;
      return ManifestResult{
          ManifestStatus::MissingSection,
          "follow: mark '" + md.id + "' draws from live source '" + s->id +
              "' and the manifest has no follow policy; add a `follow` node (" +
              policyList(m) + "). There is no default follow (SPEC D5)",
          md.id, "follow"};
    }
    return {};
  }
  // A follow policy moves the X window, so it needs the one X scale it moves.
  std::string xs;
  ManifestResult r = resolveViewXScale(m, &xs);
  if (!r.ok()) {
    r.message = "follow: " + m.follow.policy + " moves the view's X window, but " +
                r.message;
    return r;
  }
  m.viewXScale = xs;
  return {};
}

}  // namespace

void registerFollowSection(InstructionRegistry& r) {
  SectionDef follow;
  follow.key = "follow";
  follow.shape = SectionShape::Single;
  follow.category = InstructionCategory::Follow;
  follow.prefix = "follow";
  follow.required = false;  // required only when a source is live; the finalize
                            // decides, so the error names the live source
  follow.order = 55;
  follow.unknownStatus = ManifestStatus::UnknownInstruction;
  follow.doc =
      "Follow (required when a source is live): how the view's X window tracks "
      "a growing stream. One policy; no default.";
  follow.finalize = finalizeFollow;
  follow.finalizeWhenAbsent = true;
  std::string err;
  if (!r.addSection(std::move(follow), &err)) {
    std::fprintf(stderr, "dc: built-in section registration failed: %s\n",
                 err.c_str());
    std::abort();
  }
}

ManifestResult applyFollowPolicy(const InstructionNode& node, ManifestModel& m,
                                 bool resumeOnAppend) {
  // The section is Single, so the dispatcher hands over one node; this guards a
  // registry that registers the section as a List.
  if (m.follow.declared) {
    return {ManifestStatus::BadParam,
            node.where + ": the manifest already has follow policy " +
                m.follow.policy + "; a view takes exactly one"};
  }
  m.follow.declared = true;
  m.follow.policy = node.def.key();
  m.follow.path = "follow";
  m.follow.resumeOnAppend = resumeOnAppend;
  return {};
}

}  // namespace detail
}  // namespace dc
