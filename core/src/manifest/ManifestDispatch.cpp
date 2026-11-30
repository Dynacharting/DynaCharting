// ENC-1709 — the ONE front-end walk over a manifest (see dispatchManifest in
// Instruction.hpp). ENC-1691 wrote this inside Manifest::load; it moved here so
// that ManifestValidator dispatches through exactly the same code, and a
// vocabulary change reaches both front-ends at once (SPEC §2.1, D8).
#include "dc/manifest/Instruction.hpp"

#include <algorithm>
#include <cctype>
#include <unordered_set>

namespace dc {

namespace {

constexpr const char* kLanguageVersion = "dc-manifest/1";

ManifestResult fail(ManifestStatus s, std::string msg) {
  return ManifestResult{s, std::move(msg)};
}

// Fill the location of a failure the unit did not localize itself.
ManifestResult at(ManifestResult r, const std::string& nodeId,
                  const std::string& path) {
  if (!r.ok()) {
    if (r.nodeId.empty()) r.nodeId = nodeId;
    if (r.path.empty()) r.path = path;
  }
  return r;
}

// Resolve a node's discriminator (or the section default) to a registered unit.
ManifestResult resolve(const InstructionRegistry& reg, const SectionDef& sec,
                       const rapidjson::Value& node, const std::string& label,
                       const InstructionDef*& out) {
  const std::string& tk = sec.typeKey;
  std::string type;
  auto it = node.FindMember(tk.c_str());
  if (it != node.MemberEnd()) {
    if (!it->value.IsString()) {
      return fail(ManifestStatus::BadParam,
                  label + ": param '" + tk + "' must be string");
    }
    type = it->value.GetString();
  } else {
    type = sec.defaultType;
  }
  if (type.empty()) {
    return fail(sec.unknownStatus,
                label + ": missing '" + tk + "' (the instruction this node is)");
  }

  // name[@major]
  std::string name = type;
  int major = 1;  // bare names are major 1 under dc-manifest/1
  const auto atPos = type.find('@');
  if (atPos != std::string::npos) {
    name = type.substr(0, atPos);
    const std::string m = type.substr(atPos + 1);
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
  // List what this section can hold: its category's units under its prefix (two
  // sections may share a category — data.sources and transforms both do).
  std::string known;
  for (const auto* u : reg.inCategory(sec.category))
    if (u->name.compare(0, prefix.size(), prefix) == 0)
      known += (known.empty() ? "" : ", ") + u->key();
  return fail(sec.unknownStatus, label + ": unknown instruction '" + full +
                                     "' (known in " + sec.path() + ": " +
                                     (known.empty() ? "none" : known) + ")");
}

ManifestResult applyNode(const InstructionRegistry& reg, const SectionDef& sec,
                         const rapidjson::Value& node, const std::string& label,
                         ManifestModel& model) {
  // Duplicate keys first, so a repeated discriminator cannot pick its unit
  // silently.
  if (auto r = checkNoDuplicateKeys(node, label); !r.ok()) return r;
  const InstructionDef* def = nullptr;
  if (auto r = resolve(reg, sec, node, label, def); !r.ok()) return r;
  const std::string where = label + " (" + def->key() + ")";
  if (auto r = checkParams(node, def->params, where, sec.typeKey.c_str()); !r.ok())
    return r;
  return def->apply(InstructionNode{node, where, *def}, model);
}

ManifestResult applySection(const InstructionRegistry& reg, const SectionDef& sec,
                            const rapidjson::Value& doc, ManifestModel& model) {
  auto top = doc.FindMember(sec.key.c_str());
  if (top == doc.MemberEnd()) {
    if (sec.required) {
      return at(fail(ManifestStatus::MissingSection,
                     "manifest: missing '" + sec.path() + "'"),
                "", sec.path());
    }
    if (sec.finalize && sec.finalizeWhenAbsent) {
      if (auto r = sec.finalize(model); !r.ok()) return at(r, "", sec.path());
    }
    return {};
  }

  const rapidjson::Value* value = &top->value;
  if (!sec.wrapperKey.empty()) {
    if (!value->IsObject()) {
      return at(fail(ManifestStatus::MissingSection,
                     "manifest: '" + sec.key + "' must be an object"),
                "", sec.key);
    }
    if (auto r = checkNoDuplicateKeys(*value, "manifest", sec.key + ".");
        !r.ok())
      return at(r, "", sec.key);
    for (auto it = value->MemberBegin(); it != value->MemberEnd(); ++it) {
      if (sec.wrapperKey != it->name.GetString()) {
        return at(fail(ManifestStatus::UnknownParam,
                       "manifest: unknown key '" + sec.key + "." +
                           it->name.GetString() + "'"),
                  "", sec.key + "." + it->name.GetString());
      }
    }
    auto inner = value->FindMember(sec.wrapperKey.c_str());
    if (inner == value->MemberEnd()) {
      return at(fail(ManifestStatus::MissingSection,
                     "manifest: missing '" + sec.path() + "'"),
                "", sec.path());
    }
    value = &inner->value;
  }

  if (sec.shape == SectionShape::Single) {
    if (!value->IsObject()) {
      return at(fail(ManifestStatus::MissingSection,
                     "manifest: '" + sec.path() + "' must be an object"),
                "", sec.path());
    }
    if (auto r = applyNode(reg, sec, *value, sec.path(), model); !r.ok())
      return at(r, "", sec.path());
  } else {
    if (!value->IsArray()) {
      return at(fail(ManifestStatus::MissingSection,
                     "manifest: '" + sec.path() + "' must be an array"),
                "", sec.path());
    }
    if (sec.nonEmpty && value->Empty()) {
      return at(fail(ManifestStatus::MissingSection, sec.path() + ": empty"), "",
                sec.path());
    }
    std::unordered_set<std::string> ids;
    rapidjson::SizeType i = 0;
    for (const auto& node : value->GetArray()) {
      std::string path = sec.path() + "[" + std::to_string(i) + "]";
      std::string label = path;
      std::string nodeId;
      ++i;
      if (!node.IsObject()) {
        return at(fail(ManifestStatus::MissingSection, label + ": not an object"),
                  "", path);
      }
      auto idIt = node.FindMember("id");
      if (idIt != node.MemberEnd() && idIt->value.IsString()) {
        nodeId = idIt->value.GetString();
        path = sec.path() + "['" + nodeId + "']";
        if (!ids.insert(nodeId).second) {
          return at(fail(ManifestStatus::DuplicateId,
                         sec.path() + ": duplicate id '" + nodeId + "'"),
                    nodeId, path);
        }
        label = sec.prefix + " '" + nodeId + "'";
      }
      if (auto r = applyNode(reg, sec, node, label, model); !r.ok())
        return at(r, nodeId, path);
    }
  }

  if (sec.finalize) {
    if (auto r = sec.finalize(model); !r.ok()) return at(r, "", sec.path());
  }
  return {};
}

}  // namespace

const char* manifestLanguageVersion() { return kLanguageVersion; }

ManifestResult dispatchManifest(const rapidjson::Value& d,
                                const InstructionRegistry& registry,
                                ManifestModel& model) {
  if (!d.IsObject()) {
    return fail(ManifestStatus::BadJson, "manifest: invalid JSON object");
  }

  // Top-level keys: `id`, `version`, and the registered sections. Anything else
  // is an error naming the key (v0 never looked at unrecognised keys).
  if (auto r = checkNoDuplicateKeys(d, "manifest"); !r.ok()) return r;
  for (auto it = d.MemberBegin(); it != d.MemberEnd(); ++it) {
    const std::string k = it->name.GetString();
    if (k == "id" || k == "version") {
      if (!it->value.IsString()) {
        return at(fail(ManifestStatus::BadParam,
                       "manifest: '" + k + "' must be a string"),
                  "", k);
      }
      continue;
    }
    if (!registry.section(k)) {
      std::string known = "id, version";
      for (const auto* s : registry.sections()) known += ", " + s->key;
      return at(fail(ManifestStatus::UnknownTopLevelKey,
                     "manifest: unknown top-level key '" + k + "' (known: " +
                         known + ")"),
                "", k);
    }
  }
  auto ver = d.FindMember("version");
  if (ver != d.MemberEnd() &&
      std::string(kLanguageVersion) != ver->value.GetString()) {
    return at(fail(ManifestStatus::UnknownVersion,
                   std::string("manifest: unknown version '") +
                       ver->value.GetString() + "' (this engine reads '" +
                       kLanguageVersion + "')"),
              "", "version");
  }
  auto idIt = d.FindMember("id");
  if (idIt != d.MemberEnd()) model.manifestId = idIt->value.GetString();
  model.registry = &registry;  // ENC-1697: a finalize may list a category's units

  for (const SectionDef* sec : registry.sections()) {
    if (auto r = applySection(registry, *sec, d, model); !r.ok()) return r;
  }
  return {};
}

}  // namespace dc
