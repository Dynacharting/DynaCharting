// ENC-1718 — the common part of the `discover` instructions (SPEC
// specs/2026-11-30-manifest-view-plan/SPEC.md §2 D10, §2.3; D5, D8).
//
// The view is a canvas of X space. A stream source holds a bounded DISCOVERED
// part of it (ENC-1717's mechanism: per-source extents, out-of-order region
// ingest, bounded eviction). These units are the POLICY over that mechanism,
// declared per source in the `discover` section (a list):
//
//   * discover.onEnter@1 {source}         — the view may enter this source's
//       undiscovered space (it is no longer clamped to the held rows), and when
//       it does the engine queues ONE region request per uncovered interval,
//       {source, stream, x0, x1}, for the host to poll (takeRegionRequests). The
//       reply comes back through ingestRegion. Without this unit a pan only
//       moves over discovered space (the ENC-1698 clamp).
//   * discover.bound@1 {source, extent}   — at most about `extent` bar ordinals
//       stay discovered around the view: rows and extents outside the bound are
//       evicted (evictOutside) after every change that moves the view or the data.
//   * discover.start@1 {source, lo, hi}  — ENC-1786 (chart-fill SPEC D-s (iv)):
//       a STARTING RANGE, inclusive, in the discover axis's own units. It is
//       requested once per load, as soon as the stream's schema is known, so
//       a view asks before any data arrives. It needs neither other unit.
//
// A SLIDING WINDOW IS NOT A UNIT. follow.live@1 pins the view to the newest
// row; discover.bound@1 evicts what falls behind it. Nothing else is involved.
//
// x IS A BAR ORDINAL. Both units need the bound stream's schema to carry a time
// basis (Nick, ENC-1718 ticket): an unbucketed stream has no bucket to discover.
// The host binding checks it where the manifest and the schema meet.
#pragma once

#include "Builtins.hpp"

namespace dc {
namespace detail {

// The `discover` section (order 60: after `follow`, whose finalize resolves the
// view's X scale).
void registerDiscoverSection(InstructionRegistry& r);

// The params every discover unit takes (`source`), plus `extra`.
std::vector<ParamSpec> discoverParams(std::vector<ParamSpec> extra = {});

// Resolve node's `source` to a stream source of `m` (or fail naming why), and
// return its DiscoverEntry.
ManifestResult discoverSource(const InstructionNode& node, ManifestModel& m,
                              ManifestModel::DiscoverEntry** out);

}  // namespace detail
}  // namespace dc
