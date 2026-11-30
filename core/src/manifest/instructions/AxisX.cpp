// ENC-1696 — `axis.x@1` (category guide): an optional horizontal axis in the
// bottom (or top) gutter. See AxisV1.hpp.
#include "AxisV1.hpp"

namespace dc {
namespace detail {

void registerAxisXV1(InstructionRegistry& r) { registerAxisUnit(r, GuideDir::X); }

}  // namespace detail
}  // namespace dc
