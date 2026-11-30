// ENC-1711 — `layout.pane@1` (category layout): the pane layout box, a plot box
// plus four named gutters (manifest-view-plan SPEC §3 (e), D6). See
// dc/manifest/LayoutBox.hpp for the model, the units and how marks are mapped.
//
// The unit only DECLARES the pane. It reserves nothing itself: gutters are sized
// by the instructions that need room (ManifestModel::reserveGutter), so a
// manifest with this unit and no axis has a plot box equal to its pane.
#include "Builtins.hpp"

namespace dc {
namespace detail {

namespace {

ParamSpec clipEdge(const char* name, const char* doc) {
  return ParamSpec::of(name, kParamNumber, doc).req();
}

}  // namespace

void registerLayoutPaneV1(InstructionRegistry& r) {
  InstructionDef d;
  d.name = "layout.pane";
  d.major = 1;
  d.category = InstructionCategory::Layout;
  d.params = {
      ParamSpec::of("region", kParamObject,
                    "The pane's rect in the canvas, in clip units (y up, each "
                    "edge in [-1, 1]). Omitted: the whole canvas.")
          .record({
              clipEdge("clipXMin", "Left edge."),
              clipEdge("clipXMax", "Right edge (> clipXMin)."),
              clipEdge("clipYMin", "Bottom edge."),
              clipEdge("clipYMax", "Top edge (> clipYMin)."),
          }),
  };
  d.doc =
      "A pane layout box: the pane's rect in the canvas, its plot box, and four "
      "named gutters (left, right, top, bottom). Marks are mapped into the plot "
      "box: a scale range is in pane-local clip units ([-1, 1] spans the pane), "
      "and the plot box is the pane minus whatever other instructions (axes, "
      "later legends) reserve in its gutters, in surface pixels. Nothing reserves "
      "by default, so with no reservation the plot box is the pane; no axes is a "
      "zero gutter. A manifest with no `layout` section draws into the whole "
      "canvas exactly as before.";
  d.example = R"JSON({"version":"dc-manifest/1","id":"ex-layout-pane",
"data":{"sources":[{"id":"d","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"layout":{"type":"pane","region":{"clipXMin":-1,"clipXMax":1,"clipYMin":-1,"clipYMax":1}},
"scales":[{"id":"sx","type":"linear","domain":[0,1],"range":[-1,1]},
  {"id":"sy","type":"linear","range":[-1,1]}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"y"}}}],
"fit":[{"type":"fixed","scale":"sy","min":0,"max":1}]})JSON";
  d.apply = [](const InstructionNode& node, ManifestModel& m) -> ManifestResult {
    LayoutPane pane;
    pane.declared = true;
    pane.instruction = node.def.key();
    auto it = node.json.FindMember("region");
    if (it != node.json.MemberEnd()) {
      const auto& g = it->value;
      ClipRect rc;
      rc.xMin = g["clipXMin"].GetDouble();
      rc.xMax = g["clipXMax"].GetDouble();
      rc.yMin = g["clipYMin"].GetDouble();
      rc.yMax = g["clipYMax"].GetDouble();
      for (double e : {rc.xMin, rc.xMax, rc.yMin, rc.yMax}) {
        if (!(e >= -1.0 && e <= 1.0)) {
          return {ManifestStatus::BadParam,
                  node.where + ": param 'region' edges must lie in [-1, 1]"};
        }
      }
      if (!(rc.xMax > rc.xMin) || !(rc.yMax > rc.yMin)) {
        return {ManifestStatus::BadParam,
                node.where + ": param 'region' must have clipXMax > clipXMin and "
                             "clipYMax > clipYMin"};
      }
      pane.region = rc;
    }
    m.layout = std::move(pane);
    return {};
  };
  mustAdd(r, std::move(d));
}

}  // namespace detail
}  // namespace dc
