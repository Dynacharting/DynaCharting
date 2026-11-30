// ENC-1698 — `follow.live@1` (category follow, a POLICY): keep the X window
// pinned to the newest row. See FollowV1.hpp.
#include "FollowV1.hpp"

namespace dc {
namespace detail {

void registerFollowLiveV1(InstructionRegistry& r) {
  InstructionDef d;
  d.name = "follow.live";
  d.major = 1;
  d.category = InstructionCategory::Follow;
  d.params = {};
  d.doc =
      "Keep the view's X window pinned to the newest row: its right edge is the "
      "largest x discovered, and its width is the X scale's domain span until a "
      "zoom changes it. A pan moves the view over discovered space; the next "
      "append re-pins it to the newest row. A reset re-pins it at the domain "
      "span. Moving the window writes a transform, never a vertex byte.";
  d.example = R"JSON({"version":"dc-manifest/1","id":"ex-follow-live",
"data":{"sources":[{"id":"d","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"scales":[{"id":"sx","type":"linear","domain":[0,100],"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"y"}}}],
"fit":[{"type":"fit.visibleX@1","scale":"sy"}],
"follow":{"type":"follow.live@1"}})JSON";
  d.apply = [](const InstructionNode& n, ManifestModel& m) {
    return applyFollowPolicy(n, m, /*resumeOnAppend=*/true);
  };
  mustAdd(r, std::move(d));
}

}  // namespace detail
}  // namespace dc
