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
// ----- layout -----
void registerCoordsCartesianV1(InstructionRegistry& r); // coords.cartesian@1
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

// Register a built-in unit; a failure is a programming error and aborts.
void mustAdd(InstructionRegistry& r, InstructionDef def);

}  // namespace detail
}  // namespace dc
