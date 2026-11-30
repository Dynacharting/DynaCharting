// ENC-1691 — `coords.cartesian@1` (category layout): the v0 coordinate system,
// ported from Manifest::parseCoords. Cartesian is the only coordinate system the
// encode pass draws, so the unit contributes nothing to the model; it exists so
// that `coords` is an instruction like everything else and a polar (or any other)
// system is an UNKNOWN instruction rather than a hard-coded string compare.
#include "Builtins.hpp"

namespace dc {
namespace detail {

void registerCoordsCartesianV1(InstructionRegistry& r) {
  InstructionDef d;
  d.name = "coords.cartesian";
  d.major = 1;
  d.category = InstructionCategory::Layout;
  d.params = {};  // only the `type` discriminator
  d.doc =
      "Cartesian coordinates: x and y scales map independently onto the pane. "
      "The `coords` section is optional and this is the system a manifest without "
      "one is drawn in.";
  d.example = R"JSON({"version":"dc-manifest/1","id":"ex-coords-cartesian",
"data":{"sources":[{"id":"d","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"coords":{"type":"cartesian"},
"scales":[{"id":"s","type":"linear","domain":[0,1],"range":"width"}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"field":"x"},"y":{"field":"y"}}}]})JSON";
  d.apply = [](const InstructionNode&, ManifestModel&) { return ManifestResult{}; };
  mustAdd(r, std::move(d));
}

}  // namespace detail
}  // namespace dc
