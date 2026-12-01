// ENC-1691 — the shape the four v0 scale units share (internal). Each scale unit
// (ScaleLinear.cpp, ScaleTime.cpp, ScaleBand.cpp, ScalePoint.cpp) supplies its own
// identity, doc, example, accepted dtypes, constructor and domainFrom binding; this
// helper is only the common parse of `range` / `domain` / `domainFrom`, ported from
// Manifest::parseScales.
#pragma once

#include "Builtins.hpp"

#include <functional>
#include <memory>

namespace dc {
namespace detail {

using ScaleRefold = std::function<void(const TableStore&, const BufferByteSource&)>;

struct V0ScaleKind {
  ScaleType type{ScaleType::Linear};
  std::vector<DType> accepts;         // §6.1 #2 — the dtypes this scale maps
  bool multiField{false};             // domainFrom may name several fields
  bool niceParam{false};              // the unit takes `nice`
  bool acceptsStreamX{false};         // ENC-1748: also a stream's f32 ordinal x lane
  std::function<std::unique_ptr<Scale>()> make;
  // Bind the auto-domain to `fields` of table `tid`; return the per-build refold.
  std::function<ScaleRefold(Scale* s, Id tid, const std::vector<std::string>& fields,
                            const ManifestModel::ScaleEntry& entry)>
      bind;
};

std::vector<ParamSpec> v0ScaleParams(const V0ScaleKind& kind);
ManifestResult applyV0Scale(const InstructionNode& node, ManifestModel& m,
                            const V0ScaleKind& kind);

}  // namespace detail
}  // namespace dc
