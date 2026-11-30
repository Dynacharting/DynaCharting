// ENC-1691 — the shape the four v0 mark units share (internal). Each mark unit
// (MarkPoint.cpp, MarkLine.cpp, MarkRect.cpp, MarkCandle.cpp) supplies its own
// identity, doc, example and encode Mark; this helper is the common parse of
// `from` / `pipeline` / `encoding`, ported from Manifest::parseMarks.
//
// The encoding's key set is CLOSED (the channel vocabulary below, plus `color`):
// v0 skipped any other key "gracefully" (Manifest.cpp:521-526 at 5bef275), which
// meant a typo'd or unsupported channel vanished without a trace. It is an
// UnknownParam naming the key now (SPEC §2.1).
#pragma once

#include "Builtins.hpp"

namespace dc {
namespace detail {

std::vector<ParamSpec> v0MarkParams();
ManifestResult applyV0Mark(const InstructionNode& node, ManifestModel& m,
                           Mark mark);

}  // namespace detail
}  // namespace dc
