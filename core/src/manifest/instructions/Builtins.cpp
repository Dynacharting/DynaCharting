// ENC-1691 — the built-in sections (the v0 grammar) and the list of built-in
// units. Adding a unit: write its source file, add its register call below. No
// other file changes (SPEC §2.1).
#include "Builtins.hpp"

#include "AxisV1.hpp"
#include "DiscoverV1.hpp"
#include "FitV1.hpp"
#include "FollowV1.hpp"
#include "TransformV0.hpp"

#include <cstdio>
#include <cstdlib>

namespace dc {
namespace detail {

void mustAdd(InstructionRegistry& r, InstructionDef def) {
  std::string err;
  if (!r.add(std::move(def), &err)) {
    std::fprintf(stderr, "dc: built-in instruction registration failed: %s\n",
                 err.c_str());
    std::abort();
  }
}

namespace {

void mustAddSection(InstructionRegistry& r, SectionDef def) {
  std::string err;
  if (!r.addSection(std::move(def), &err)) {
    std::fprintf(stderr, "dc: built-in section registration failed: %s\n",
                 err.c_str());
    std::abort();
  }
}

void registerV0Sections(InstructionRegistry& r) {
  // The order is the apply order: sources before the scales whose domainFrom
  // names them, scales before the marks that bind them.
  SectionDef data;
  data.key = "data";
  data.wrapperKey = "sources";
  data.shape = SectionShape::List;
  data.category = InstructionCategory::Data;
  data.prefix = "source";
  data.defaultType = "columns";  // v0 sources carry no `type`
  data.required = true;
  data.nonEmpty = true;
  data.order = 10;
  data.doc = "Data sources: each declares a table of typed columns.";
  mustAddSection(r, std::move(data));

  // ENC-1709: derived datasets. Applied after the sources they read and before
  // the scales and marks that name them. Nodes say `op`, may refer to each other
  // in any order, and are resolved together by the finalize step.
  SectionDef transforms;
  transforms.key = "transforms";
  transforms.shape = SectionShape::List;
  transforms.category = InstructionCategory::Data;
  transforms.prefix = "transform";
  transforms.typeKey = "op";
  transforms.required = false;
  transforms.order = 15;
  transforms.doc =
      "Transforms (optional): each derives a dataset from a source or another "
      "transform; marks and scales name it like a source.";
  transforms.finalize = finalizeTransforms;
  mustAddSection(r, std::move(transforms));

  SectionDef coords;
  coords.key = "coords";
  coords.shape = SectionShape::Single;
  coords.category = InstructionCategory::Layout;
  coords.prefix = "coords";
  coords.defaultType = "cartesian";
  coords.required = false;
  coords.order = 20;
  coords.unknownStatus = ManifestStatus::UnknownCoords;
  coords.doc = "The coordinate system (optional).";
  mustAddSection(r, std::move(coords));

  // ENC-1711: the pane layout box (D6). Optional — without it the manifest draws
  // into the whole canvas as v0 did. Applied before every instruction that may
  // reserve a gutter in it (guides, later), so a reservation always finds it.
  SectionDef layout;
  layout.key = "layout";
  layout.shape = SectionShape::Single;
  layout.category = InstructionCategory::Layout;
  layout.prefix = "layout";
  layout.required = false;
  layout.order = 25;
  layout.doc =
      "The pane layout box (optional): the pane's rect, its plot box and the "
      "gutters other instructions reserve. Absent: marks fill the whole canvas.";
  mustAddSection(r, std::move(layout));

  SectionDef scales;
  scales.key = "scales";
  scales.shape = SectionShape::List;
  scales.category = InstructionCategory::Scale;
  scales.prefix = "scale";
  scales.required = true;
  scales.nonEmpty = true;
  scales.order = 30;
  scales.unknownStatus = ManifestStatus::UnknownScaleType;
  scales.doc = "Scales: each maps a data domain onto a range.";
  mustAddSection(r, std::move(scales));

  SectionDef marks;
  marks.key = "marks";
  marks.shape = SectionShape::List;
  marks.category = InstructionCategory::Mark;
  marks.prefix = "mark";
  marks.required = true;
  marks.nonEmpty = true;
  marks.order = 40;
  marks.unknownStatus = ManifestStatus::UnknownMarkType;
  marks.doc = "Marks: each encodes a source's rows onto a pipeline.";
  mustAddSection(r, std::move(marks));
}

}  // namespace

void registerBuiltinInstructions(InstructionRegistry& r) {
  registerV0Sections(r);
  registerFitSection(r);  // ENC-1697
  registerAxesSection(r);  // ENC-1696
  registerFollowSection(r);  // ENC-1698
  registerDiscoverSection(r);  // ENC-1718
  registerFontSection(r);  // ENC-1796
  registerPlaySection(r);  // ENC-1795

  registerSourceColumnsV1(r);
  registerSourceStreamV1(r);  // ENC-1695
  registerTransformFilterV1(r);
  registerTransformFormulaV1(r);
  registerTransformWindowV1(r);
  registerTransformBinV1(r);
  registerTransformAggregateV1(r);
  registerTransformSortV1(r);
  registerTransformStackV1(r);
  registerTransformSampleV1(r);
  registerTransformJoinV1(r);
  registerTransformLookupV1(r);
  registerTransformCustomComputeV1(r);
  registerCoordsCartesianV1(r);
  registerLayoutPaneV1(r);
  registerScaleLinearV1(r);
  registerScaleTimeV1(r);
  registerScaleBandV1(r);
  registerScalePointV1(r);
  registerMarkPointV1(r);
  registerMarkLineV1(r);
  registerMarkRectV1(r);
  registerMarkCandleV1(r);
  registerFitVisibleXV1(r);
  registerFitLifetimeV1(r);
  registerFitFixedV1(r);
  registerFitIncludeZeroV1(r);
  registerAxisXV1(r);
  registerAxisYV1(r);
  registerFollowLiveV1(r);       // ENC-1698
  registerFollowHoldOnPanV1(r);  // ENC-1698
  registerDiscoverOnEnterV1(r);  // ENC-1718
  registerDiscoverBoundV1(r);    // ENC-1718
  registerDiscoverStartV1(r);    // ENC-1786
  registerFontResourceV1(r);     // ENC-1796
  registerPlayFramesV1(r);       // ENC-1795
}

}  // namespace detail
}  // namespace dc
