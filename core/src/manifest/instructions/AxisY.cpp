// ENC-1696 — `axis.y@1` (category guide): an optional vertical axis in the left
// (or right) gutter. See AxisV1.hpp.
#include "AxisV1.hpp"

namespace dc {
namespace detail {

void registerAxisYV1(InstructionRegistry& r) { registerAxisUnit(r, GuideDir::Y); }

}  // namespace detail
}  // namespace dc
