// ENC-1709 — the shape the v0 transform units share (internal).
//
// `transforms` was the one construct ManifestValidator understood and
// Manifest::load did not (SPEC §1.3). It is now a registered section whose nodes
// name their instruction with `op` (`{"id":"withSma","in":"ohlc","op":"window",
// "window":{...}}`), one unit per op: transform.filter@1, transform.window@1, ...
// Each unit file supplies its op name, the schema of its `<op>` spec member and a
// `prepare` step that turns that spec into a data-free schema inference; this
// helper is only the common part (`id`, `in`, `stream`, the derived-dataset
// bookkeeping), ported from ManifestValidator's parseTransforms / buildNode.
//
// Transforms may name each other in any order, so a unit's apply only RECORDS its
// node (ManifestModel::transforms). The section's finalize step,
// finalizeTransforms, resolves `in` references, topo-sorts the DAG (a cycle is a
// DagCycle), infers every node's output columns in order, and adds each output as
// a derived dataset that scales and marks can name like a source.
#pragma once

#include "Builtins.hpp"

#include "dc/transform/Transform.hpp"

#include <functional>
#include <memory>

namespace dc {
namespace detail {

using TransformInfer = decltype(ManifestModel::TransformEntry::infer);

struct V0TransformOp {
  std::string op;      // "window": the unit is transform.window@1, its spec is "window"
  ParamSpec spec;      // the schema of the `<op>` member (its name is `op`)
  bool specRequired{true};
  bool binary{false};  // reads a second input, named by `<op>.from`
  // Turn the (schema-checked) spec into the node's data-free inference. Returns a
  // non-Ok result on a spec the op cannot build.
  std::function<ManifestResult(const rapidjson::Value& spec,
                               const std::string& id, TransformInfer& out)>
      prepare;
};

std::vector<ParamSpec> v0TransformParams(const V0TransformOp& op);
ManifestResult applyV0Transform(const InstructionNode& node, ManifestModel& m,
                                const V0TransformOp& op);

// The transforms section's finalize step (see the header note).
ManifestResult finalizeTransforms(ManifestModel& m);

// Wrap a builder of a REAL ENC-616 TransformNode into a TransformInfer that calls
// its inferSchema / inferSchemaBinary — the same typing the DAG runs at
// addTransform, so the manifest and the runtime agree by construction.
using NodeBuilder = std::function<std::unique_ptr<TransformNode>(
    const rapidjson::Value& spec, const std::string& id, std::string& err)>;
ManifestResult prepareFromNode(const NodeBuilder& build, const rapidjson::Value& spec,
                               const std::string& id, const std::string& op,
                               bool binary, TransformInfer& out);

// Register a transform unit (the common InstructionDef fields).
void registerV0Transform(InstructionRegistry& r, V0TransformOp op, std::string doc,
                         std::string example);

// Small JSON readers for a schema-checked spec.
std::string specStr(const rapidjson::Value& obj, const char* key,
                    const std::string& dflt = {});
const rapidjson::Value* specMember(const rapidjson::Value& obj, const char* key);

}  // namespace detail
}  // namespace dc
