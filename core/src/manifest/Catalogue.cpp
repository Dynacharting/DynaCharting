// ENC-1692 — the manifest instruction catalogue generator. See Catalogue.hpp.
//
// The JSON is built from the registry; the Markdown is rendered FROM THAT JSON
// (not from the registry a second time), so the two committed files are one
// content in two forms and cannot disagree with each other.
#include "dc/manifest/Catalogue.hpp"

#include <rapidjson/prettywriter.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <sstream>

namespace dc {

const char* manifestCatalogueFormat() { return "dc-manifest-catalogue/1"; }

namespace {

using rapidjson::Document;
using rapidjson::Value;
using Alloc = rapidjson::Document::AllocatorType;

Value str(const std::string& s, Alloc& a) {
  Value v;
  v.SetString(s.c_str(), static_cast<rapidjson::SizeType>(s.size()), a);
  return v;
}

Value strArray(const std::vector<std::string>& xs, Alloc& a) {
  Value arr(rapidjson::kArrayType);
  for (const auto& x : xs) arr.PushBack(str(x, a), a);
  return arr;
}

const char* shapeName(SectionShape s) {
  return s == SectionShape::Single ? "single" : "list";
}

Value typesOf(unsigned t, Alloc& a) {
  Value arr(rapidjson::kArrayType);
  const std::pair<unsigned, const char*> names[] = {
      {kParamString, "string"}, {kParamNumber, "number"}, {kParamBool, "bool"},
      {kParamObject, "object"}, {kParamArray, "array"},
  };
  for (const auto& [bit, n] : names)
    if (t & bit) arr.PushBack(Value(n, a), a);
  return arr;
}

// A number as JSON: an integer when it is one (so `0` is not written `0.0`).
Value num(double d) {
  Value v;
  // Range-check before the cast: casting an out-of-range double is UB.
  if (std::isfinite(d) && std::floor(d) == d && d >= -9.0e18 && d <= 9.0e18)
    v.SetInt64(static_cast<std::int64_t>(d));
  else
    v.SetDouble(d);
  return v;
}

// One ParamSpec — exactly the fields checkParams enforces. Optional constraints
// are written only when set, so an absent key means "no such constraint".
Value paramJson(const ParamSpec& p, Alloc& a) {
  Value o(rapidjson::kObjectType);
  o.AddMember("name", str(p.name, a), a);
  o.AddMember("types", typesOf(p.types, a), a);
  o.AddMember("required", p.required, a);
  if (p.nonEmpty) o.AddMember("nonEmpty", true, a);
  if (!p.allowed.empty()) {
    o.AddMember("allowed", strArray(p.allowed, a), a);
    if (p.disallowedStatus != ManifestStatus::BadParam)
      o.AddMember("disallowedStatus", Value(toString(p.disallowedStatus), a), a);
  }
  if (p.integer) o.AddMember("integer", true, a);
  if (p.ranged) {
    o.AddMember("min", num(p.minValue), a);
    o.AddMember("max", num(p.maxValue), a);
  }
  if (p.exactSize != 0)
    o.AddMember("size", static_cast<std::uint64_t>(p.exactSize), a);
  if (!p.fields.empty()) {
    Value fs(rapidjson::kArrayType);
    for (const auto& f : p.fields) fs.PushBack(paramJson(f, a), a);
    o.AddMember("fields", fs, a);
  } else if (p.entry) {
    // `fields` wins over `entry` in checkValue; mirror that precedence.
    o.AddMember("entry", paramJson(*p.entry, a), a);
    if (!p.entryKeys.empty()) o.AddMember("entryKeys", strArray(p.entryKeys, a), a);
  }
  if (p.items) o.AddMember("items", paramJson(*p.items, a), a);
  o.AddMember("doc", str(p.doc, a), a);
  return o;
}

std::string compact(const Value& v) {
  rapidjson::StringBuffer sb;
  rapidjson::Writer<rapidjson::StringBuffer> w(sb);
  v.Accept(w);
  return sb.GetString();
}

std::string pretty(const Value& v, bool singleLineArrays) {
  rapidjson::StringBuffer sb;
  rapidjson::PrettyWriter<rapidjson::StringBuffer> w(sb);
  w.SetIndent(' ', 2);
  if (singleLineArrays) w.SetFormatOptions(rapidjson::kFormatSingleLineArray);
  v.Accept(w);
  return sb.GetString();
}

std::string fnv1a64(const std::string& s) {
  std::uint64_t h = 1469598103934665603ull;
  for (unsigned char c : s) {
    h ^= c;
    h *= 1099511628211ull;
  }
  char buf[32];
  std::snprintf(buf, sizeof buf, "fnv1a64:%016" PRIx64, h);
  return buf;
}

// Build the catalogue Document. `err` is set (and false returned) when a unit's
// example cannot be published.
bool buildCatalogue(const InstructionRegistry& reg, Document& doc, std::string& err) {
  doc.SetObject();
  Alloc& a = doc.GetAllocator();

  Value sections(rapidjson::kArrayType);
  for (const SectionDef* s : reg.sections()) {
    Value o(rapidjson::kObjectType);
    o.AddMember("key", str(s->key, a), a);
    o.AddMember("path", str(s->path(), a), a);
    if (!s->wrapperKey.empty()) o.AddMember("wrapperKey", str(s->wrapperKey, a), a);
    o.AddMember("shape", Value(shapeName(s->shape), a), a);
    o.AddMember("category", Value(toString(s->category), a), a);
    o.AddMember("prefix", str(s->prefix, a), a);
    o.AddMember("typeKey", str(s->typeKey, a), a);
    if (!s->defaultType.empty()) o.AddMember("defaultType", str(s->defaultType, a), a);
    o.AddMember("required", s->required, a);
    o.AddMember("nonEmpty", s->nonEmpty, a);
    o.AddMember("order", s->order, a);
    o.AddMember("unknownStatus", Value(toString(s->unknownStatus), a), a);
    o.AddMember("doc", str(s->doc, a), a);
    sections.PushBack(o, a);
  }

  Value units(rapidjson::kArrayType);
  for (const InstructionDef* u : reg.all()) {
    Value o(rapidjson::kObjectType);
    o.AddMember("key", str(u->key(), a), a);
    o.AddMember("name", str(u->name, a), a);
    o.AddMember("major", u->major, a);
    o.AddMember("category", Value(toString(u->category), a), a);
    // ENC-1697: a modifier never satisfies its category's requirement alone.
    o.AddMember("modifier", u->modifier, a);
    o.AddMember("doc", str(u->doc, a), a);
    Value params(rapidjson::kArrayType);
    for (const auto& p : u->params) params.PushBack(paramJson(p, a), a);
    o.AddMember("params", params, a);
    Value refs(rapidjson::kArrayType);
    for (const auto& r : u->references) {
      Value ro(rapidjson::kObjectType);
      ro.AddMember("path", str(r.path, a), a);
      ro.AddMember("target", Value(toString(r.target), a), a);
      refs.PushBack(ro, a);
    }
    o.AddMember("references", refs, a);

    Document ex;
    ex.Parse(u->example.c_str());
    if (ex.HasParseError() || !ex.IsObject()) {
      err = "instruction '" + u->key() + "': its example is not a JSON object";
      return false;
    }
    Value exv(ex, a);  // deep copy into the catalogue's allocator
    o.AddMember("example", exv, a);
    units.PushBack(o, a);
  }

  // The fingerprint covers exactly the vocabulary content.
  Value body(rapidjson::kObjectType);
  {
    Value sc(sections, a);  // copies
    Value uc(units, a);
    body.AddMember("sections", sc, a);
    body.AddMember("instructions", uc, a);
  }
  const std::string fp = fnv1a64(compact(body));

  doc.AddMember("format", Value(manifestCatalogueFormat(), a), a);
  doc.AddMember("language", Value(manifestLanguageVersion(), a), a);
  doc.AddMember("fingerprint", str(fp, a), a);
  doc.AddMember("generated",
                Value("GENERATED from the dc instruction registry by "
                      "scripts/gen-manifest-catalogue.sh. Do not edit by hand.",
                      a),
                a);
  doc.AddMember(
      "scope",
      Value("The params schemas are exactly what the engine's generic param check "
            "enforces. Not expressed here: rules a unit checks in its own apply "
            "step (e.g. scale domain/range consistency, column dtypes against a "
            "mark's pipeline), and the front-end's walk rules (id/version are "
            "strings, version equals `language`, ids unique within a list "
            "section, `@major` syntax, a dotted type must carry its section's "
            "prefix). A manifest that passes this schema can still fail "
            "Manifest::load / ManifestValidator; their verdict is authoritative.",
            a),
      a);
  doc.AddMember("sections", sections, a);
  doc.AddMember("instructions", units, a);
  return true;
}

// ---------------------------------------------------------------------------
// Markdown, rendered from the catalogue Document.
// ---------------------------------------------------------------------------
std::string cell(const std::string& s) {
  std::string o;
  for (char c : s) {
    if (c == '|') o += "\\|";
    else if (c == '\n') o += ' ';
    else o += c;
  }
  return o;
}

std::string get(const Value& o, const char* k) {
  auto it = o.FindMember(k);
  return it != o.MemberEnd() && it->value.IsString() ? it->value.GetString()
                                                      : std::string();
}

bool flag(const Value& o, const char* k) {
  auto it = o.FindMember(k);
  return it != o.MemberEnd() && it->value.IsBool() && it->value.GetBool();
}

std::string joinStrings(const Value& arr, const char* sep, bool code) {
  std::string out;
  for (const auto& v : arr.GetArray()) {
    if (!out.empty()) out += sep;
    out += code ? "`" + std::string(v.GetString()) + "`" : std::string(v.GetString());
  }
  return out;
}

// One row per param, nested members flattened to a dotted path:
// record member `p.f`, map entry `p.*`, array element `p[]`.
void paramRows(std::ostringstream& o, const Value& p, const std::string& path) {
  std::string constraints;
  auto add = [&](const std::string& c) {
    if (!constraints.empty()) constraints += "; ";
    constraints += c;
  };
  if (flag(p, "nonEmpty")) add("non-empty");
  if (p.HasMember("allowed")) add("one of " + joinStrings(p["allowed"], ", ", true));
  if (flag(p, "integer")) add("integer");
  if (p.HasMember("min"))
    add("in [" + compact(p["min"]) + ", " + compact(p["max"]) + "]");
  if (p.HasMember("size")) add("exactly " + compact(p["size"]) + " elements");
  if (p.HasMember("entryKeys")) add("keys: " + joinStrings(p["entryKeys"], ", ", true));

  o << "| `" << path << "` | " << joinStrings(p["types"], " \\| ", false) << " | "
    << (flag(p, "required") ? "yes" : "") << " | " << cell(constraints) << " | "
    << cell(get(p, "doc")) << " |\n";

  if (p.HasMember("fields"))
    for (const auto& f : p["fields"].GetArray())
      paramRows(o, f, path + "." + get(f, "name"));
  if (p.HasMember("entry")) paramRows(o, p["entry"], path + ".*");
  if (p.HasMember("items")) paramRows(o, p["items"], path + "[]");
}

std::string renderMarkdown(const Document& doc) {
  std::ostringstream o;
  const Value& sections = doc["sections"];
  const Value& units = doc["instructions"];

  o << "# DynaCharting manifest instruction catalogue\n\n"
    << "> **GENERATED — do not edit.** Produced from the engine's instruction "
       "registry by\n> `bash scripts/gen-manifest-catalogue.sh` (ENC-1692). "
       "`ctest -R dc_enc1692_catalogue`\n> fails when this file or "
       "`catalogue.json` differs from what the registry emits.\n\n"
    << "- Language: `" << get(doc, "language") << "`\n"
    << "- Catalogue format: `" << get(doc, "format") << "`\n"
    << "- Fingerprint: `" << get(doc, "fingerprint") << "`\n"
    << "- " << units.Size() << " instructions in " << sections.Size()
    << " sections\n\n"
    << "The instruction set is the source of truth for what the engine accepts "
       "(manifest-view-plan SPEC D8). `Manifest::load` and `ManifestValidator` "
       "both dispatch every node through it: an instruction, a major or a param "
       "that is not listed here is an error, never ignored.\n\n"
    << "**Scope.** " << get(doc, "scope") << "\n\n"
    << "A node names its instruction with its section's type key. Inside a "
       "section a bare type is prefixed with the section's prefix "
       "(`\"linear\"` in `scales` is `scale.linear`), and a type with no `@major` "
       "means major 1. A node with no type uses the section's default type.\n\n";

  o << "## Sections\n\n"
    << "Applied in this order. A top-level key that is not a section, `id` or "
       "`version` is an error.\n\n"
    << "| key | shape | category | prefix | type key | default type | required "
       "| doc |\n|---|---|---|---|---|---|---|---|\n";
  for (const auto& s : sections.GetArray()) {
    std::string req = flag(s, "required") ? "yes" : "";
    if (flag(s, "nonEmpty")) req += req.empty() ? "non-empty" : ", non-empty";
    const std::string dt = get(s, "defaultType");
    o << "| `" << get(s, "path") << "` | " << get(s, "shape") << " | "
      << get(s, "category") << " | `" << get(s, "prefix") << "` | `"
      << get(s, "typeKey") << "` | " << (dt.empty() ? "" : "`" + dt + "`") << " | "
      << req << " | " << cell(get(s, "doc")) << " |\n";
  }

  o << "\n## Instructions\n\n| instruction | category |\n|---|---|\n";
  for (const auto& u : units.GetArray())
    o << "| [`" << get(u, "key") << "`](#" << get(u, "key") << ") | "
      << get(u, "category") << " |\n";

  for (const auto& u : units.GetArray()) {
    o << "\n<a id=\"" << get(u, "key") << "\"></a>\n### `" << get(u, "key")
      << "`\n\nCategory: **" << get(u, "category") << "**"
      << (u["modifier"].GetBool()
              ? " (modifier: composes with a policy, never satisfies the "
                "requirement alone)"
              : "")
      << "\n\n" << get(u, "doc") << "\n\n";
    const Value& params = u["params"];
    if (params.Empty()) {
      o << "Params: none (besides its type).\n\n";
    } else {
      o << "| param | type | required | constraints | doc |\n|---|---|---|---|---|\n";
      for (const auto& p : params.GetArray()) paramRows(o, p, get(p, "name"));
      o << "\n";
    }
    const Value& refs = u["references"];
    if (!refs.Empty()) {
      o << "References:\n\n";
      for (const auto& r : refs.GetArray())
        o << "- `" << get(r, "path") << "` names a **" << get(r, "target")
          << "** entry\n";
      o << "\n";
    }
    o << "Example:\n\n```json\n" << pretty(u["example"], true) << "\n```\n";
  }
  return o.str();
}

// The grammar-card form: one bullet per param path, no tables, no examples.
void cardParams(std::ostringstream& o, const Value& p, const std::string& path) {
  o << "- `" << path << "`: " << joinStrings(p["types"], "|", false);
  if (flag(p, "required")) o << ", REQUIRED";
  if (flag(p, "nonEmpty")) o << ", non-empty";
  if (flag(p, "integer")) o << ", integer";
  if (p.HasMember("allowed")) o << ", one of " << joinStrings(p["allowed"], ", ", true);
  if (p.HasMember("entryKeys")) o << ", keys " << joinStrings(p["entryKeys"], ", ", true);
  if (p.HasMember("min")) o << ", in [" << compact(p["min"]) << ", " << compact(p["max"]) << "]";
  if (p.HasMember("size")) o << ", exactly " << compact(p["size"]) << " elements";
  const std::string d = get(p, "doc");
  if (!d.empty()) o << " — " << d;
  o << "\n";
  if (p.HasMember("fields"))
    for (const auto& f : p["fields"].GetArray())
      cardParams(o, f, path + "." + get(f, "name"));
  if (p.HasMember("entry")) cardParams(o, p["entry"], path + ".*");
  if (p.HasMember("items")) cardParams(o, p["items"], path + "[]");
}

std::string renderCard(const Document& doc) {
  std::ostringstream o;
  o << "## INSTRUCTIONS (generated from the instruction registry, catalogue "
    << get(doc, "fingerprint") << ")\n\n"
    << "Every node of a manifest is one of these instructions; anything else, "
       "any other major and any param not listed is REJECTED. Sections:\n\n";
  for (const auto& s : doc["sections"].GetArray()) {
    o << "- `" << get(s, "path") << "` (" << get(s, "shape") << ", "
      << (flag(s, "required") ? "required" : "optional") << "): nodes name a `"
      << get(s, "prefix") << ".*` instruction with `" << get(s, "typeKey") << "`";
    const std::string dt = get(s, "defaultType");
    if (!dt.empty()) o << " (default `" << dt << "`)";
    o << "\n";
  }
  for (const auto& u : doc["instructions"].GetArray()) {
    o << "\n### `" << get(u, "key") << "` (" << get(u, "category")
      << (u["modifier"].GetBool() ? ", modifier" : "") << ")\n"
      << get(u, "doc") << "\n";
    for (const auto& p : u["params"].GetArray()) cardParams(o, p, get(p, "name"));
    for (const auto& r : u["references"].GetArray())
      o << "- refers: `" << get(r, "path") << "` names a " << get(r, "target")
        << " entry\n";
  }
  return o.str();
}

}  // namespace

CatalogueResult catalogueCardMarkdown(const InstructionRegistry& registry) {
  CatalogueResult r;
  Document doc;
  if (!buildCatalogue(registry, doc, r.error)) return r;
  r.text = renderCard(doc);
  r.ok = true;
  return r;
}

CatalogueResult catalogueJson(const InstructionRegistry& registry) {
  CatalogueResult r;
  Document doc;
  if (!buildCatalogue(registry, doc, r.error)) return r;
  r.text = pretty(doc, false) + "\n";
  r.ok = true;
  return r;
}

CatalogueResult catalogueMarkdown(const InstructionRegistry& registry) {
  CatalogueResult r;
  Document doc;
  if (!buildCatalogue(registry, doc, r.error)) return r;
  r.text = renderMarkdown(doc);
  r.ok = true;
  return r;
}

std::string catalogueFingerprint(const InstructionRegistry& registry) {
  Document doc;
  std::string err;
  if (!buildCatalogue(registry, doc, err)) return {};
  return doc["fingerprint"].GetString();
}

}  // namespace dc
