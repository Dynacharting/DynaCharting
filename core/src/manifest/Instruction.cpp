// ENC-1691 — the manifest instruction registry. See Instruction.hpp.
#include "dc/manifest/Instruction.hpp"

#include "instructions/Builtins.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace dc {

const char* toString(InstructionCategory c) {
  switch (c) {
    case InstructionCategory::Data: return "data";
    case InstructionCategory::Scale: return "scale";
    case InstructionCategory::Mark: return "mark";
    case InstructionCategory::Guide: return "guide";
    case InstructionCategory::Layout: return "layout";
    case InstructionCategory::Fit: return "fit";
    case InstructionCategory::Follow: return "follow";
    case InstructionCategory::Discover: return "discover";
    case InstructionCategory::Resource: return "resource";
    case InstructionCategory::Play: return "play";
  }
  return "unknown";
}

ParamSpec ParamSpec::of(std::string name, unsigned types, std::string doc) {
  ParamSpec p;
  p.name = std::move(name);
  p.types = types;
  p.doc = std::move(doc);
  return p;
}

// ===========================================================================
// registry
// ===========================================================================
bool InstructionRegistry::add(InstructionDef def, std::string* err) {
  auto bad = [&](std::string m) {
    if (err) *err = std::move(m);
    return false;
  };
  if (def.name.empty()) return bad("instruction has an empty name");
  if (def.name.find('@') != std::string::npos)
    return bad("instruction name '" + def.name + "' must not carry '@' (use major)");
  if (def.major < 1) return bad("instruction '" + def.name + "': major must be >= 1");
  if (!def.apply) return bad("instruction '" + def.key() + "' has no apply");
  if (find(def.name, def.major))
    return bad("instruction '" + def.key() + "' is already registered");
  units_.push_back(std::move(def));
  return true;
}

bool InstructionRegistry::addSection(SectionDef def, std::string* err) {
  auto bad = [&](std::string m) {
    if (err) *err = std::move(m);
    return false;
  };
  if (def.key.empty()) return bad("section has an empty key");
  if (def.key == "id" || def.key == "version")
    return bad("section key '" + def.key + "' is reserved");
  if (section(def.key)) return bad("section '" + def.key + "' is already registered");
  if (def.prefix.empty()) return bad("section '" + def.key + "' has no prefix");
  sections_.push_back(std::move(def));
  return true;
}

const InstructionDef* InstructionRegistry::find(const std::string& name,
                                                int major) const {
  for (const auto& u : units_)
    if (u.major == major && u.name == name) return &u;
  return nullptr;
}

std::vector<int> InstructionRegistry::majorsOf(const std::string& name) const {
  std::vector<int> out;
  for (const auto& u : units_)
    if (u.name == name) out.push_back(u.major);
  std::sort(out.begin(), out.end());
  return out;
}

std::vector<const InstructionDef*> InstructionRegistry::all() const {
  std::vector<const InstructionDef*> out;
  for (const auto& u : units_) out.push_back(&u);
  std::sort(out.begin(), out.end(),
            [](const InstructionDef* a, const InstructionDef* b) {
              return a->name != b->name ? a->name < b->name : a->major < b->major;
            });
  return out;
}

std::vector<const InstructionDef*> InstructionRegistry::inCategory(
    InstructionCategory c) const {
  std::vector<const InstructionDef*> out;
  for (const auto* u : all())
    if (u->category == c) out.push_back(u);
  return out;
}

std::vector<const SectionDef*> InstructionRegistry::sections() const {
  std::vector<const SectionDef*> out;
  for (const auto& s : sections_) out.push_back(&s);
  std::stable_sort(out.begin(), out.end(),
                   [](const SectionDef* a, const SectionDef* b) {
                     return a->order < b->order;
                   });
  return out;
}

const SectionDef* InstructionRegistry::section(const std::string& key) const {
  for (const auto& s : sections_)
    if (s.key == key) return &s;
  return nullptr;
}

InstructionRegistry InstructionRegistry::withBuiltins() {
  InstructionRegistry r;
  detail::registerBuiltinInstructions(r);
  return r;
}

InstructionRegistry& InstructionRegistry::global() {
  static InstructionRegistry g = withBuiltins();
  return g;
}

InstructionRegistrar::InstructionRegistrar(InstructionDef def) {
  std::string err;
  if (!InstructionRegistry::global().add(std::move(def), &err)) {
    // A failed static registration is a programming error (a duplicate key, a
    // unit with no apply). Failing loudly at startup beats a unit that silently
    // is not in the engine.
    std::fprintf(stderr, "dc: instruction registration failed: %s\n", err.c_str());
    std::abort();
  }
}

// ===========================================================================
// checkParams — the generic schema enforcement
// ===========================================================================
namespace {

std::string typeNames(unsigned t) {
  std::string s;
  auto add = [&](unsigned bit, const char* n) {
    if (!(t & bit)) return;
    if (!s.empty()) s += "|";
    s += n;
  };
  add(kParamString, "string");
  add(kParamNumber, "number");
  add(kParamBool, "bool");
  add(kParamObject, "object");
  add(kParamArray, "array");
  return s;
}

bool typeMatches(const rapidjson::Value& v, unsigned t) {
  if (v.IsString()) return t & kParamString;
  if (v.IsNumber()) return t & kParamNumber;
  if (v.IsBool()) return t & kParamBool;
  if (v.IsObject()) return t & kParamObject;
  if (v.IsArray()) return t & kParamArray;
  return false;  // null is never a valid param value
}

ManifestResult checkRecord(const rapidjson::Value& obj,
                           const std::vector<ParamSpec>& params,
                           const std::string& where, const std::string& prefix,
                           const char* skip);

}  // namespace

ManifestResult checkNoDuplicateKeys(const rapidjson::Value& obj,
                                    const std::string& where,
                                    const std::string& prefix) {
  for (auto a = obj.MemberBegin(); a != obj.MemberEnd(); ++a) {
    for (auto b = a + 1; b != obj.MemberEnd(); ++b) {
      if (a->name == b->name) {
        return {ManifestStatus::BadParam, where + ": duplicate key '" + prefix +
                                              a->name.GetString() + "'"};
      }
    }
  }
  return {};
}

namespace {

ManifestResult checkValue(const rapidjson::Value& v, const ParamSpec& spec,
                          const std::string& where, const std::string& path) {
  if (!typeMatches(v, spec.types)) {
    return {ManifestStatus::BadParam,
            where + ": param '" + path + "' must be " + typeNames(spec.types)};
  }
  if (v.IsString() && spec.nonEmpty && v.GetStringLength() == 0) {
    return {ManifestStatus::MissingSection,
            where + ": param '" + path + "' must be a non-empty string"};
  }
  if (v.IsNumber()) {
    const double d = v.GetDouble();
    if (spec.integer && !(std::isfinite(d) && std::floor(d) == d)) {
      return {ManifestStatus::BadParam,
              where + ": param '" + path + "' must be an integer"};
    }
    if (spec.ranged && !(d >= spec.minValue && d <= spec.maxValue)) {
      char buf[96];
      std::snprintf(buf, sizeof buf, "' must be in [%.17g, %.17g]", spec.minValue,
                    spec.maxValue);
      return {ManifestStatus::BadParam, where + ": param '" + path + buf};
    }
  }
  if (v.IsArray() && spec.exactSize != 0 && v.Size() != spec.exactSize) {
    return {ManifestStatus::BadParam, where + ": param '" + path + "' must have " +
                                          std::to_string(spec.exactSize) +
                                          " elements"};
  }
  if (v.IsString() && !spec.allowed.empty()) {
    const std::string s = v.GetString();
    if (std::find(spec.allowed.begin(), spec.allowed.end(), s) ==
        spec.allowed.end()) {
      std::string list;
      for (const auto& a : spec.allowed) list += (list.empty() ? "" : ", ") + a;
      return {spec.disallowedStatus, where + ": param '" + path + "' has value '" +
                                         s + "', expected one of: " + list};
    }
  }
  if (v.IsObject()) {
    if (!spec.fields.empty())
      return checkRecord(v, spec.fields, where, path + ".", nullptr);
    if (spec.entry) {
      if (auto r = checkNoDuplicateKeys(v, where, path + "."); !r.ok()) return r;
      for (auto it = v.MemberBegin(); it != v.MemberEnd(); ++it) {
        const std::string k = it->name.GetString();
        const std::string sub = path + "." + k;
        if (!spec.entryKeys.empty() &&
            std::find(spec.entryKeys.begin(), spec.entryKeys.end(), k) ==
                spec.entryKeys.end()) {
          return {ManifestStatus::UnknownParam,
                  where + ": unknown param '" + sub + "'"};
        }
        if (auto r = checkValue(it->value, *spec.entry, where, sub); !r.ok())
          return r;
      }
    }
  }
  if (v.IsArray() && spec.items) {
    rapidjson::SizeType i = 0;
    for (const auto& e : v.GetArray()) {
      const std::string sub = path + "[" + std::to_string(i++) + "]";
      if (auto r = checkValue(e, *spec.items, where, sub); !r.ok()) return r;
    }
  }
  return {};
}

ManifestResult checkRecord(const rapidjson::Value& obj,
                           const std::vector<ParamSpec>& params,
                           const std::string& where, const std::string& prefix,
                           const char* skip) {
  // 0) no member may repeat: RapidJSON keeps duplicates, and a unit reading the
  //    first of two would silently ignore the second.
  if (auto r = checkNoDuplicateKeys(obj, where, prefix); !r.ok()) return r;
  // 1) every member must be in the schema (unknown is an error, never ignored)
  for (auto it = obj.MemberBegin(); it != obj.MemberEnd(); ++it) {
    const std::string k = it->name.GetString();
    if (skip && k == skip) continue;
    const ParamSpec* spec = nullptr;
    for (const auto& p : params)
      if (p.name == k) { spec = &p; break; }
    if (!spec) {
      return {ManifestStatus::UnknownParam,
              where + ": unknown param '" + prefix + k + "'"};
    }
    if (auto r = checkValue(it->value, *spec, where, prefix + k); !r.ok()) return r;
  }
  // 2) every required member must be present
  for (const auto& p : params) {
    if (!p.required) continue;
    if (!obj.HasMember(p.name.c_str())) {
      return {ManifestStatus::MissingSection,
              where + ": missing required param '" + prefix + p.name + "'"};
    }
  }
  return {};
}

}  // namespace

ManifestResult checkParams(const rapidjson::Value& obj,
                           const std::vector<ParamSpec>& params,
                           const std::string& where, const char* skip) {
  if (!obj.IsObject())
    return {ManifestStatus::MissingSection, where + ": not an object"};
  return checkRecord(obj, params, where, "", skip);
}

}  // namespace dc
