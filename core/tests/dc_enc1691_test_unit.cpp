// ENC-1691 — a THROWAWAY instruction unit that exists only in this test-only
// translation unit. It is linked into dc_enc1691_instruction_registry as an
// object file (not through libdc.a), self-registers into
// InstructionRegistry::global() with DC_REGISTER_INSTRUCTION, and is parsed by
// the UNCHANGED Manifest::load. Nothing in core/src names it — that is the
// modularity proof SPEC §2.1 / D8 asks for.
//
// `mark.dot@1`: a deliberately different param shape from mark.point@1 —
// `{ id, from, x, y }` where x/y are bare column names (no encoding block) — so a
// pass cannot be explained by it borrowing the point mark's parser.
#include "dc/manifest/Instruction.hpp"

namespace {

dc::InstructionDef makeDot() {
  using dc::ParamSpec;
  dc::InstructionDef d;
  d.name = "mark.dot";
  d.major = 1;
  d.category = dc::InstructionCategory::Mark;
  d.params = {
      ParamSpec::of("id", dc::kParamString, "mark id").req(),
      ParamSpec::of("from", dc::kParamString, "source id").req(),
      ParamSpec::of("x", dc::kParamString, "x column").req(),
      ParamSpec::of("y", dc::kParamString, "y column").req(),
  };
  d.references = {{"from", dc::InstructionCategory::Data}};
  d.doc = "TEST ONLY: a point per row from two bare column names.";
  d.example = R"JSON({"version":"dc-manifest/1","id":"ex-dot",
"data":{"sources":[{"id":"d","columns":{"a":{"dtype":"f32"},"b":{"dtype":"f32"}}}]},
"scales":[{"id":"s","type":"linear","domain":[0,1],"range":"width"}],
"marks":[{"id":"dots","type":"dot@1","from":"d","x":"a","y":"b"}]})JSON";
  d.apply = [](const dc::InstructionNode& n, dc::ManifestModel& m) {
    const std::string from = n.json["from"].GetString();
    const auto* src = m.source(from);
    if (!src) {
      return dc::ManifestResult{dc::ManifestStatus::DanglingRef,
                                n.where + ": from '" + from + "' does not resolve"};
    }
    dc::ManifestModel::MarkEntry e;
    e.id = n.json["id"].GetString();
    e.instruction = n.def.key();
    e.mark = dc::Mark::Point;
    e.pipeline = dc::markSpecOf(dc::Mark::Point).pipeline;
    e.from = from;
    e.tableId = src->tableId;
    for (const char* key : {"x", "y"}) {
      const std::string col = n.json[key].GetString();
      if (!src->columnByName.count(col)) {
        return dc::ManifestResult{dc::ManifestStatus::DanglingRef,
                                  n.where + ": column '" + col + "' not declared"};
      }
      dc::ManifestModel::ChannelBind b;
      b.channel = key[0] == 'x' ? dc::Channel::X : dc::Channel::Y;
      b.field = col;
      e.channels.push_back(b);
    }
    m.addMark(std::move(e));
    return dc::ManifestResult{};
  };
  return d;
}

}  // namespace

DC_REGISTER_INSTRUCTION(makeDot());
