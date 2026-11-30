// ENC-1696 — the common part of the axis instructions `axis.x@1` / `axis.y@1`
// (manifest-view-plan SPEC specs/2026-11-30-manifest-view-plan/SPEC.md D6, D3;
// §3 (f)).
//
// An axis is OPTIONAL BY DESIGN (D6). Its presence does two things:
//   1. at load (data-free): it reserves the gutter band its ticks, labels and
//      title need in the pane's layout box (ManifestModel::reserveGutter), so it
//      needs `layout.pane@1`, and with no axis the plot box is the pane;
//   2. it records a GuideEntry (dc/manifest/Guide.hpp) whose generate step draws
//      the axis from the CURRENT view: a spine along the plot edge, a tick per
//      nice value of the domain visible in the plot box, a label per tick and an
//      optional title — lineAA@1 segments and textSDF@1 runs, in its own band.
//      This is the AxisRecipe machinery (the same pipelines, NiceTicks /
//      NiceTimeTicks, the ENC-1391 time-label grammar), placed in the layout
//      gutter instead of AxisRecipe's fixed clip positions (`yAxisClipX` 0.85).
//      AxisRecipe itself is not used or changed (D7).
//
// WHAT DECIDES TIME VS NUMBER TICKS (SPEC D14). The bound SCALE's type:
// `scale.time@1` gives time ticks (NiceTimeTicks via TimeScale::ticks, labels in
// chooseTimeFormat's grammar); `scale.linear@1` gives numeric ticks
// (computeNiceTicks64). A column's `role` (e.g. `time`) is NOT interpreted: it is
// a free label, and the scale type is the typed, validated statement of the same
// thing — reading both would be two sources of truth for one decision. `role`
// stays in the vocabulary, uninterpreted.
//
// TITLES. textSDF@1 draws axis-aligned glyph quads only, so no text is rotated:
// a y axis's title is a horizontal run in its own band of the TOP gutter, over
// the axis; an x axis's title sits under its labels, in the same bottom band.
#pragma once

#include "Builtins.hpp"

namespace dc {
namespace detail {

// The `axes` section (order 60: after the marks, whose channel bindings say
// which direction a scale places values in, and after `fit`).
void registerAxesSection(InstructionRegistry& r);

// Register one axis unit (`axis.x` with dir X, `axis.y` with dir Y).
void registerAxisUnit(InstructionRegistry& r, GuideDir dir);

}  // namespace detail
}  // namespace dc
