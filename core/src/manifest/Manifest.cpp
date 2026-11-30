// ENC-605 (P1.14) — Manifest v0 front-end. See Manifest.hpp.
//
// ENC-1691: load() no longer knows any instruction. It walks the sections the
// instruction registry declares, resolves each node to a unit by `name@major`, and
// lets the unit's params schema and apply step do the rest (Instruction.hpp). The
// v0 parse that used to live here (parseData / parseCoords / parseScales /
// parseMarks) is now the units under src/manifest/instructions/.
#include "dc/manifest/Manifest.hpp"

#include "dc/manifest/Instruction.hpp"

#include <rapidjson/document.h>

#include <algorithm>
#include <cctype>
#include <unordered_set>

namespace dc {

const char* toString(ManifestStatus s) {
  switch (s) {
    case ManifestStatus::Ok: return "Ok";
    case ManifestStatus::BadJson: return "BadJson";
    case ManifestStatus::MissingSection: return "MissingSection";
    case ManifestStatus::UnknownCoords: return "UnknownCoords";
    case ManifestStatus::UnknownDType: return "UnknownDType";
    case ManifestStatus::UnknownScaleType: return "UnknownScaleType";
    case ManifestStatus::UnknownMarkType: return "UnknownMarkType";
    case ManifestStatus::UnknownPipeline: return "UnknownPipeline";
    case ManifestStatus::DuplicateId: return "DuplicateId";
    case ManifestStatus::DanglingRef: return "DanglingRef";
    case ManifestStatus::DTypeMismatch: return "DTypeMismatch";
    case ManifestStatus::EncodeRejected: return "EncodeRejected";
    case ManifestStatus::UnknownInstruction: return "UnknownInstruction";
    case ManifestStatus::UnknownMajor: return "UnknownMajor";
    case ManifestStatus::UnknownParam: return "UnknownParam";
    case ManifestStatus::BadParam: return "BadParam";
    case ManifestStatus::UnknownTopLevelKey: return "UnknownTopLevelKey";
    case ManifestStatus::UnknownVersion: return "UnknownVersion";
  }
  return "Unknown";
}

namespace {

constexpr const char* kLanguageVersion = "dc-manifest/1";

ManifestResult fail(ManifestStatus s, std::string msg) {
  return ManifestResult{s, std::move(msg)};
}

// Resolve a node's `type` (or the section default) to a registered unit.
ManifestResult resolve(const InstructionRegistry& reg, const SectionDef& sec,
                       const rapidjson::Value& node, const std::string& label,
                       const InstructionDef*& out) {
  std::string type;
  auto it = node.FindMember("type");
  if (it != node.MemberEnd()) {
    if (!it->value.IsString()) {
      return fail(ManifestStatus::BadParam, label + ": param 'type' must be string");
    }
    type = it->value.GetString();
  } else {
    type = sec.defaultType;
  }
  if (type.empty()) {
    return fail(sec.unknownStatus,
                label + ": missing 'type' (the instruction this node is)");
  }

  // name[@major]
  std::string name = type;
  int major = 1;  // bare names are major 1 under dc-manifest/1
  const auto at = type.find('@');
  if (at != std::string::npos) {
    name = type.substr(0, at);
    const std::string m = type.substr(at + 1);
    const bool digits =
        !m.empty() && m.size() <= 6 &&
        std::all_of(m.begin(), m.end(), [](char c) { return std::isdigit(c); });
    if (!digits || std::stoi(m) < 1) {
      return fail(ManifestStatus::BadParam,
                  label + ": '" + type + "' has a malformed @major");
    }
    major = std::stoi(m);
  }
  const std::string prefix = sec.prefix + ".";
  if (name.find('.') == std::string::npos) {
    name = prefix + name;
  } else if (name.compare(0, prefix.size(), prefix) != 0) {
    return fail(sec.unknownStatus, label + ": instruction '" + type +
                                       "' does not belong in '" + sec.path() +
                                       "' (expected '" + prefix + "*')");
  }

  const std::string full = name + "@" + std::to_string(major);
  if (const InstructionDef* def = reg.find(name, major)) {
    if (def->category != sec.category) {
      return fail(sec.unknownStatus,
                  label + ": instruction '" + full + "' is a " +
                      toString(def->category) + " instruction, not " +
                      toString(sec.category));
    }
    out = def;
    return {};
  }
  const std::vector<int> majors = reg.majorsOf(name);
  if (!majors.empty()) {
    std::string have;
    for (int mj : majors) have += (have.empty() ? "@" : ", @") + std::to_string(mj);
    return fail(ManifestStatus::UnknownMajor,
                label + ": unknown major '" + full + "' (registered: " + have + ")");
  }
  std::string known;
  for (const auto* u : reg.inCategory(sec.category))
    known += (known.empty() ? "" : ", ") + u->key();
  return fail(sec.unknownStatus, label + ": unknown instruction '" + full +
                                     "' (known " + toString(sec.category) + ": " +
                                     (known.empty() ? "none" : known) + ")");
}

ManifestResult applyNode(const InstructionRegistry& reg, const SectionDef& sec,
                         const rapidjson::Value& node, const std::string& label,
                         ManifestModel& model) {
  // Duplicate keys first, so a repeated `type` cannot pick its unit silently.
  if (auto r = checkNoDuplicateKeys(node, label); !r.ok()) return r;
  const InstructionDef* def = nullptr;
  if (auto r = resolve(reg, sec, node, label, def); !r.ok()) return r;
  const std::string where = label + " (" + def->key() + ")";
  if (auto r = checkParams(node, def->params, where); !r.ok()) return r;
  return def->apply(InstructionNode{node, where, *def}, model);
}

ManifestResult applySection(const InstructionRegistry& reg, const SectionDef& sec,
                            const rapidjson::Value& doc, ManifestModel& model) {
  auto top = doc.FindMember(sec.key.c_str());
  if (top == doc.MemberEnd()) {
    if (sec.required) {
      return fail(ManifestStatus::MissingSection,
                  "manifest: missing '" + sec.path() + "'");
    }
    return {};
  }

  const rapidjson::Value* value = &top->value;
  if (!sec.wrapperKey.empty()) {
    if (!value->IsObject()) {
      return fail(ManifestStatus::MissingSection,
                  "manifest: '" + sec.key + "' must be an object");
    }
    if (auto r = checkNoDuplicateKeys(*value, "manifest", sec.key + ".");
        !r.ok())
      return r;
    for (auto it = value->MemberBegin(); it != value->MemberEnd(); ++it) {
      if (sec.wrapperKey != it->name.GetString()) {
        return fail(ManifestStatus::UnknownParam,
                    "manifest: unknown key '" + sec.key + "." +
                        it->name.GetString() + "'");
      }
    }
    auto inner = value->FindMember(sec.wrapperKey.c_str());
    if (inner == value->MemberEnd()) {
      return fail(ManifestStatus::MissingSection,
                  "manifest: missing '" + sec.path() + "'");
    }
    value = &inner->value;
  }

  if (sec.shape == SectionShape::Single) {
    if (!value->IsObject()) {
      return fail(ManifestStatus::MissingSection,
                  "manifest: '" + sec.path() + "' must be an object");
    }
    return applyNode(reg, sec, *value, sec.path(), model);
  }

  if (!value->IsArray()) {
    return fail(ManifestStatus::MissingSection,
                "manifest: '" + sec.path() + "' must be an array");
  }
  if (sec.nonEmpty && value->Empty()) {
    return fail(ManifestStatus::MissingSection, sec.path() + ": empty");
  }
  std::unordered_set<std::string> ids;
  rapidjson::SizeType i = 0;
  for (const auto& node : value->GetArray()) {
    std::string label = sec.path() + "[" + std::to_string(i++) + "]";
    if (!node.IsObject()) {
      return fail(ManifestStatus::MissingSection, label + ": not an object");
    }
    auto idIt = node.FindMember("id");
    if (idIt != node.MemberEnd() && idIt->value.IsString()) {
      const std::string id = idIt->value.GetString();
      if (!ids.insert(id).second) {
        return fail(ManifestStatus::DuplicateId,
                    sec.path() + ": duplicate id '" + id + "'");
      }
      label = sec.prefix + " '" + id + "'";
    }
    if (auto r = applyNode(reg, sec, node, label, model); !r.ok()) return r;
  }
  return {};
}

}  // namespace

// ===========================================================================
// load() — dispatch every node through the registry
// ===========================================================================
ManifestResult Manifest::load(const std::string& jsonText) {
  return load(jsonText, InstructionRegistry::global());
}

ManifestResult Manifest::load(const std::string& jsonText,
                              const InstructionRegistry& registry) {
  // Reset prior state (load is idempotent).
  *this = Manifest{};

  rapidjson::Document d;
  d.Parse(jsonText.c_str());
  if (d.HasParseError() || !d.IsObject()) {
    return fail(ManifestStatus::BadJson, "manifest: invalid JSON object");
  }

  // Top-level keys: `id`, `version`, and the registered sections. Anything else
  // is an error naming the key (v0 never looked at unrecognised keys).
  if (auto r = checkNoDuplicateKeys(d, "manifest"); !r.ok()) return r;
  for (auto it = d.MemberBegin(); it != d.MemberEnd(); ++it) {
    const std::string k = it->name.GetString();
    if (k == "id" || k == "version") {
      if (!it->value.IsString()) {
        return fail(ManifestStatus::BadParam,
                    "manifest: '" + k + "' must be a string");
      }
      continue;
    }
    if (!registry.section(k)) {
      std::string known = "id, version";
      for (const auto* s : registry.sections()) known += ", " + s->key;
      return fail(ManifestStatus::UnknownTopLevelKey,
                  "manifest: unknown top-level key '" + k + "' (known: " + known +
                      ")");
    }
  }
  auto ver = d.FindMember("version");
  if (ver != d.MemberEnd() && kLanguageVersion != std::string(ver->value.GetString())) {
    return fail(ManifestStatus::UnknownVersion,
                std::string("manifest: unknown version '") + ver->value.GetString() +
                    "' (this engine reads '" + kLanguageVersion + "')");
  }
  auto idIt = d.FindMember("id");
  if (idIt != d.MemberEnd()) model_.manifestId = idIt->value.GetString();

  for (const SectionDef* sec : registry.sections()) {
    if (auto r = applySection(registry, *sec, d, model_); !r.ok()) return r;
  }
  return ManifestResult{};
}

// ===========================================================================
// build() — re-fold auto-domains + run the encode pass per mark (§6.1 #3 gate)
// ===========================================================================
ManifestResult Manifest::build(const BufferByteSource& src, Id firstId) {
  // 1) Re-fold every auto-domained scale over its live column(s) (O(Δ)). The
  //    scale's unit supplied the refold; build() knows no scale class.
  for (auto& sd : model_.scales) {
    if (sd.autodomain && sd.refold) sd.refold(model_.tables, src);
  }

  // 2) Run the encode pass per mark, allocating ids densely off firstId.
  compiled_.clear();
  Id nextId = firstId;
  for (auto& md : model_.marks) {
    Encoding enc;
    for (const auto& cd : md.channels) {
      if (cd.isConstant) {
        enc.constant(cd.channel, cd.value);
      } else {
        const Scale* sc = nullptr;
        if (!cd.scaleId.empty()) sc = model_.scaleEntry(cd.scaleId)->scale.get();
        enc.set(cd.channel, ChannelBinding::fieldScaled(cd.field, sc));
      }
    }
    if (md.color) enc.setColor(*md.color);
    if (md.colorUp) enc.setColorUp(*md.colorUp);
    if (md.colorDown) enc.setColorDown(*md.colorDown);

    const Id geoId = nextId++;
    const Id diId = nextId++;
    const Id vbId = nextId++;

    // §6.1 #3 — the authoritative validateDrawItem-at-compile gate.
    EncodeResult res = encodePass_.compile(md.mark, enc, model_.tables, md.tableId,
                                           src, geoId, diId, vbId, nullptr,
                                           md.lineStyle);
    if (!res.ok) {
      return fail(ManifestStatus::EncodeRejected,
                  "mark '" + md.id + "' (" + md.pipeline + "): encode rejected: " +
                      std::string(toString(res.error)) + " — " + res.message);
    }
    res.drawItem.pipeline = md.pipeline;

    CompiledMark cm;
    cm.id = md.id;
    cm.mark = md.mark;
    cm.lineStyle = md.lineStyle;
    cm.pipeline = md.pipeline;
    cm.result = std::move(res);
    compiled_.push_back(std::move(cm));
  }

  return ManifestResult{};
}

// ===========================================================================
// accessors
// ===========================================================================
std::optional<Id> Manifest::tableId(const std::string& sourceId) const {
  const auto* s = model_.source(sourceId);
  if (!s) return std::nullopt;
  return s->tableId;
}

std::optional<Id> Manifest::columnBufferId(const std::string& sourceId,
                                           const std::string& column) const {
  const auto* s = model_.source(sourceId);
  if (!s) return std::nullopt;
  auto cit = s->columnByName.find(column);
  if (cit == s->columnByName.end()) return std::nullopt;
  return s->columns[cit->second].bufferId;
}

const Scale* Manifest::scale(const std::string& scaleId) const {
  const auto* e = model_.scaleEntry(scaleId);
  return e ? e->scale.get() : nullptr;
}

Scale* Manifest::scale(const std::string& scaleId) {
  auto it = model_.scaleById.find(scaleId);
  if (it == model_.scaleById.end()) return nullptr;
  return model_.scales[it->second].scale.get();
}

const CompiledMark* Manifest::compiledMark(const std::string& markId) const {
  for (const auto& cm : compiled_)
    if (cm.id == markId) return &cm;
  return nullptr;
}

}  // namespace dc
