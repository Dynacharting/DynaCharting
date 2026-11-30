// ENC-1709 — the common v0 transform parse + the transforms section's finalize
// step. See TransformV0.hpp.
#include "TransformV0.hpp"

#include <unordered_map>
#include <unordered_set>

namespace dc {
namespace detail {

std::string specStr(const rapidjson::Value& obj, const char* key,
                    const std::string& dflt) {
  if (!obj.IsObject()) return dflt;
  auto it = obj.FindMember(key);
  if (it == obj.MemberEnd() || !it->value.IsString()) return dflt;
  return it->value.GetString();
}

const rapidjson::Value* specMember(const rapidjson::Value& obj, const char* key) {
  if (!obj.IsObject()) return nullptr;
  auto it = obj.FindMember(key);
  return it == obj.MemberEnd() ? nullptr : &it->value;
}

std::vector<ParamSpec> v0TransformParams(const V0TransformOp& op) {
  ParamSpec spec = op.spec;
  spec.name = op.op;
  spec.required = op.specRequired;
  return {
      ParamSpec::of("id", kParamString,
                    "The transform id; its output is a dataset marks (`from`) and "
                    "scales (`domainFrom.data`) name like a source. Shares one "
                    "namespace with the data sources.")
          .reqId(),
      ParamSpec::of("in", kParamString,
                    "The input dataset: a data source or another transform, in "
                    "any order (a cycle is an error).")
          .reqId(),
      ParamSpec::of("stream", kParamObject,
                    "The streaming class + cadence (§6.1 #4). A class-3 node "
                    "(globalRecompute / global / baseline) whose cadence is not "
                    "`perFrame` downgrades every mark drawing from it (a warning).")
          .record({
              ParamSpec::of("class", kParamString, "The streaming class.")
                  .oneOf({"incremental", "windowed", "globalRecompute", "global",
                          "baseline"}),
              ParamSpec::of("cadence", kParamString | kParamObject,
                            "`perFrame`, `onHop`, ... or a cadence descriptor "
                            "object of numbers (e.g. { debounceMs: 100 }).")
                  .map(ParamSpec::of("n", kParamNumber)),
          }),
      std::move(spec),
  };
}

ManifestResult applyV0Transform(const InstructionNode& node, ManifestModel& m,
                                const V0TransformOp& op) {
  const auto& v = node.json;
  ManifestModel::TransformEntry t;
  t.id = v["id"].GetString();
  t.instruction = node.def.key();
  t.path = "transforms['" + t.id + "']";
  t.where = node.where;
  t.input = v["in"].GetString();
  t.inputPath = "in";

  // One namespace: data.sources ∪ transforms (§6.1 #1).
  if (m.source(t.id)) {
    return {ManifestStatus::DuplicateId,
            node.where + ": id '" + t.id + "' is already a data source id"};
  }

  static const rapidjson::Value kNull;
  const rapidjson::Value* spec = specMember(v, op.op.c_str());
  if (!spec) spec = &kNull;
  if (op.binary) {
    t.rightInput = specStr(*spec, "from");
    t.rightInputPath = op.op + ".from";
  }

  if (const auto* st = specMember(v, "stream")) {
    t.streamClass = specStr(*st, "class");
    t.cadence = specStr(*st, "cadence");
  }

  if (auto r = op.prepare(*spec, t.id, t.infer); !r.ok()) {
    if (r.message.empty()) r.message = node.where + ": cannot build the transform";
    else r.message = node.where + ": " + r.message;
    return r;
  }
  m.transforms.push_back(std::move(t));
  return {};
}

ManifestResult prepareFromNode(const NodeBuilder& build, const rapidjson::Value& spec,
                               const std::string& id, const std::string& op,
                               bool binary, TransformInfer& out) {
  std::string err;
  std::shared_ptr<TransformNode> node = build(spec, id, err);
  if (!node) return {ManifestStatus::TransformRejected, err};
  out = [node, op, binary](const std::vector<ManifestModel::Column>& in,
                           const std::vector<ManifestModel::Column>* right,
                           std::vector<ManifestModel::Column>& result)
      -> ManifestResult {
    auto toSchema = [](const std::vector<ManifestModel::Column>& cols) {
      ColumnSchema s;
      for (const auto& c : cols) s.columns.push_back({c.name, c.dtype});
      return s;
    };
    SchemaResult res = (binary && right)
                           ? node->inferSchemaBinary(toSchema(in), toSchema(*right))
                           : node->inferSchema(toSchema(in));
    if (!res.ok) return {ManifestStatus::TransformRejected, "(" + op + "): " + res.error};
    for (const auto& c : res.schema.columns) {
      ManifestModel::Column col;
      col.name = c.name;
      col.dtype = c.dtype;
      result.push_back(col);
    }
    return {};
  };
  return {};
}

void registerV0Transform(InstructionRegistry& r, V0TransformOp op, std::string doc,
                         std::string example) {
  InstructionDef d;
  d.name = "transform." + op.op;
  d.major = 1;
  d.category = InstructionCategory::Data;
  d.params = v0TransformParams(op);
  d.references = {{"in", InstructionCategory::Data}};
  if (op.binary) d.references.push_back({op.op + ".from", InstructionCategory::Data});
  d.doc = std::move(doc);
  d.example = std::move(example);
  d.apply = [op](const InstructionNode& n, ManifestModel& m) {
    return applyV0Transform(n, m, op);
  };
  mustAdd(r, std::move(d));
}

// ===========================================================================
// finalize — resolve refs, topo-sort, infer, publish derived datasets
// ===========================================================================
ManifestResult finalizeTransforms(ManifestModel& m) {
  std::unordered_map<std::string, std::size_t> byId;
  for (std::size_t i = 0; i < m.transforms.size(); ++i)
    byId[m.transforms[i].id] = i;
  auto known = [&](const std::string& id) {
    return m.source(id) != nullptr || byId.count(id) != 0;
  };

  // §6.1 #1 — every input names a source or a transform.
  for (const auto& t : m.transforms) {
    if (!known(t.input)) {
      return {ManifestStatus::DanglingRef,
              t.where + ": in '" + t.input +
                  "' does not resolve to a data source or transform",
              t.id, t.path + "." + t.inputPath};
    }
    if (!t.rightInputPath.empty() && !known(t.rightInput)) {
      return {ManifestStatus::DanglingRef,
              t.where + ": " + t.rightInputPath + " '" + t.rightInput +
                  "' does not resolve to a data source or transform",
              t.id, t.path + "." + t.rightInputPath};
    }
  }

  // §6.1 #4 — Kahn over transform→transform edges (sources are always ready).
  std::vector<int> indeg(m.transforms.size(), 0);
  std::vector<std::vector<std::size_t>> out(m.transforms.size());
  for (std::size_t i = 0; i < m.transforms.size(); ++i) {
    for (const std::string* dep : {&m.transforms[i].input, &m.transforms[i].rightInput}) {
      auto it = byId.find(*dep);
      if (it == byId.end()) continue;
      out[it->second].push_back(i);
      ++indeg[i];
    }
  }
  std::vector<std::size_t> ready, order;
  for (std::size_t i = m.transforms.size(); i-- > 0;)
    if (indeg[i] == 0) ready.push_back(i);
  while (!ready.empty()) {
    const std::size_t n = ready.back();
    ready.pop_back();
    order.push_back(n);
    for (std::size_t k : out[n])
      if (--indeg[k] == 0) ready.push_back(k);
  }
  if (order.size() != m.transforms.size()) {
    // Unplaced nodes are the cycle members plus whatever is downstream of them.
    // Walk `in` edges back from an unplaced node until one repeats: the repeat
    // starts a real cycle, which is what the message names, in edge order.
    std::unordered_set<std::size_t> placed(order.begin(), order.end());
    std::size_t n = 0;
    while (placed.count(n)) ++n;
    std::vector<std::size_t> walk;
    std::unordered_map<std::size_t, std::size_t> seenAt;
    while (!seenAt.count(n)) {
      seenAt[n] = walk.size();
      walk.push_back(n);
      const auto& t = m.transforms[n];
      auto it = byId.find(t.input);
      if (it == byId.end() || placed.count(it->second)) it = byId.find(t.rightInput);
      n = it->second;  // an unplaced node always has an unplaced transform input
    }
    std::string cyc;
    for (std::size_t k = seenAt[n]; k < walk.size(); ++k)
      cyc += m.transforms[walk[k]].id + " <- ";
    cyc += m.transforms[n].id;
    return {ManifestStatus::DagCycle,
            "the transform DAG has a cycle: " + cyc + " (each reads the next)",
            m.transforms[n].id, "transforms"};
  }

  // §6.1 #2 — infer each output in order and publish it as a derived dataset.
  for (std::size_t i : order) {
    const auto& t = m.transforms[i];
    const ManifestModel::Source* in = m.source(t.input);
    const ManifestModel::Source* right =
        t.rightInputPath.empty() ? nullptr : m.source(t.rightInput);
    std::vector<ManifestModel::Column> cols;
    ManifestResult r = t.infer(in->columns, right ? &right->columns : nullptr, cols);
    if (!r.ok()) {
      r.message = t.where + " " + r.message;
      if (r.nodeId.empty()) r.nodeId = t.id;
      if (r.path.empty()) r.path = t.path;
      return r;
    }

    ManifestModel::Source ds;
    ds.id = t.id;
    ds.producer = t.id;
    // ENC-1698: a dataset derived from a live source grows with it, so a mark
    // drawing from it needs a follow policy too (FollowV1.hpp, SPEC D5).
    ds.live = in->live || (right && right->live);
    ds.tableId = m.nextTableId++;
    m.tables.defineTable(ds.tableId, ds.id);
    Id colBuf = static_cast<Id>(ds.tableId) * 1000 + 1;
    for (auto& c : cols) {
      // An output column must be named, once: a second `m` would be silently
      // dropped (and its dtype with it), and `""` is no column anyone can bind.
      if (c.name.empty()) {
        return {ManifestStatus::TransformRejected,
                t.where + ": produces a column with an empty name", t.id, t.path};
      }
      if (ds.columnByName.count(c.name)) {
        return {ManifestStatus::TransformRejected,
                t.where + ": produces column '" + c.name + "' twice", t.id, t.path};
      }
      c.bufferId = colBuf++;
      m.tables.addColumn(ds.tableId, c.name, c.dtype, c.bufferId);
      ds.columnByName[c.name] = ds.columns.size();
      ds.columns.push_back(c);
    }
    const bool class3 = t.streamClass == "globalRecompute" ||
                        t.streamClass == "global" || t.streamClass == "baseline";
    if (class3 && t.cadence != "perFrame") {
      ds.cadenceNote = "class-3 (" + t.streamClass + ") transform '" + t.id +
                       "' (cadence '" + (t.cadence.empty() ? "throttled" : t.cadence) +
                       "')";
    }
    m.addSource(std::move(ds));
  }
  return {};
}

}  // namespace detail
}  // namespace dc
