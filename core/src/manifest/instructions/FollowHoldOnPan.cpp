// ENC-1698 — `follow.holdOnPan@1` (category follow, a POLICY): follow the newest
// row until the user pans, then hold until an explicit reset. See FollowV1.hpp.
#include "FollowV1.hpp"

namespace dc {
namespace detail {

void registerFollowHoldOnPanV1(InstructionRegistry& r) {
  InstructionDef d;
  d.name = "follow.holdOnPan";
  d.major = 1;
  d.category = InstructionCategory::Follow;
  d.params = {};
  d.doc =
      "Follow the newest row like follow.live@1 until the user pans. A pan stops "
      "following: the window is held where the pan left it, and appends do not "
      "move it, until an explicit viewport reset resumes following. A zoom does "
      "not stop following. Moving the window writes a transform, never a vertex "
      "byte.";
  d.example = R"JSON({"version":"dc-manifest/1","id":"ex-follow-holdonpan",
"data":{"sources":[{"id":"d","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"scales":[{"id":"sx","type":"linear","domain":[0,100],"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"y"}}}],
"fit":[{"type":"fit.visibleX@1","scale":"sy"}],
"follow":{"type":"follow.holdOnPan@1"}})JSON";
  d.apply = [](const InstructionNode& n, ManifestModel& m) {
    return applyFollowPolicy(n, m, /*resumeOnAppend=*/false);
  };
  mustAdd(r, std::move(d));
}

}  // namespace detail
}  // namespace dc
