// ENC-1691 — the built-in manifest sections + instruction units (internal).
//
// Each unit lives in its own source file in this directory and exposes one
// `registerXxx(InstructionRegistry&)` function. They are LISTED (Builtins.cpp)
// rather than self-registered by a static initialiser because libdc.a is an
// archive and an unreferenced member is never linked — see Instruction.hpp.
#pragma once

#include "dc/manifest/Instruction.hpp"

namespace dc {
namespace detail {

void registerBuiltinInstructions(InstructionRegistry& r);

// ----- data -----
void registerSourceColumnsV1(InstructionRegistry& r);   // source.columns@1
void registerSourceStreamV1(InstructionRegistry& r);    // source.stream@1 (ENC-1695)
// ----- data: transforms (ENC-1709) -----
void registerTransformFilterV1(InstructionRegistry& r);    // transform.filter@1
void registerTransformFormulaV1(InstructionRegistry& r);   // transform.formula@1
void registerTransformWindowV1(InstructionRegistry& r);    // transform.window@1
void registerTransformBinV1(InstructionRegistry& r);       // transform.bin@1
void registerTransformAggregateV1(InstructionRegistry& r); // transform.aggregate@1
void registerTransformSortV1(InstructionRegistry& r);      // transform.sort@1
void registerTransformStackV1(InstructionRegistry& r);     // transform.stack@1
void registerTransformSampleV1(InstructionRegistry& r);    // transform.sample@1
void registerTransformJoinV1(InstructionRegistry& r);      // transform.join@1
void registerTransformLookupV1(InstructionRegistry& r);    // transform.lookup@1
void registerTransformCustomComputeV1(InstructionRegistry& r);  // transform.customCompute@1
// ----- layout -----
void registerCoordsCartesianV1(InstructionRegistry& r); // coords.cartesian@1
void registerLayoutPaneV1(InstructionRegistry& r);      // layout.pane@1 (ENC-1711)
// ----- scale -----
void registerScaleLinearV1(InstructionRegistry& r);     // scale.linear@1
void registerScaleTimeV1(InstructionRegistry& r);       // scale.time@1
void registerScaleBandV1(InstructionRegistry& r);       // scale.band@1
void registerScalePointV1(InstructionRegistry& r);      // scale.point@1
// ----- mark -----
void registerMarkPointV1(InstructionRegistry& r);       // mark.point@1
void registerMarkLineV1(InstructionRegistry& r);        // mark.line@1
void registerMarkRectV1(InstructionRegistry& r);        // mark.rect@1
void registerMarkCandleV1(InstructionRegistry& r);      // mark.candle@1
// ----- fit (ENC-1697) -----
void registerFitVisibleXV1(InstructionRegistry& r);     // fit.visibleX@1
void registerFitLifetimeV1(InstructionRegistry& r);     // fit.lifetime@1
void registerFitFixedV1(InstructionRegistry& r);        // fit.fixed@1
void registerFitIncludeZeroV1(InstructionRegistry& r);  // fit.includeZero@1 (modifier)
// ----- guide (ENC-1696) -----
void registerAxisXV1(InstructionRegistry& r);           // axis.x@1
void registerAxisYV1(InstructionRegistry& r);           // axis.y@1
// ----- follow (ENC-1698) -----
void registerFollowLiveV1(InstructionRegistry& r);       // follow.live@1
void registerFollowHoldOnPanV1(InstructionRegistry& r);  // follow.holdOnPan@1
// ----- discover (ENC-1718) -----
void registerDiscoverOnEnterV1(InstructionRegistry& r);  // discover.onEnter@1
void registerDiscoverBoundV1(InstructionRegistry& r);    // discover.bound@1
void registerDiscoverStartV1(InstructionRegistry& r);    // discover.start@1 (ENC-1786)

// ----- resource (ENC-1796) -----
void registerFontSection(InstructionRegistry& r);        // the `font` section
void registerFontResourceV1(InstructionRegistry& r);     // font.resource@1
void registerPlaySection(InstructionRegistry& r);        // the `play` section (ENC-1795)
void registerPlayFramesV1(InstructionRegistry& r);       // play.frames@1 (ENC-1795)

// Register a built-in unit; a failure is a programming error and aborts.
void mustAdd(InstructionRegistry& r, InstructionDef def);

}  // namespace detail
}  // namespace dc
