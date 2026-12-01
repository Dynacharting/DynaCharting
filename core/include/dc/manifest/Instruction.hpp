// ENC-1691 — the manifest INSTRUCTION REGISTRY (SPEC
// specs/2026-11-30-manifest-view-plan/SPEC.md §2.1, decision D8).
//
// WHAT THIS IS
// ------------
// Every manifest construct is an INSTRUCTION: an independent, versioned,
// self-describing unit keyed by `name@major` (`scale.linear@1`, `mark.candle@1`).
// A unit carries its identity, category, params schema, declared references, a
// doc paragraph + a minimal example manifest, and an `apply` step that contributes
// to the compiled view (ManifestModel). Manifest::load finds the unit for each
// manifest node through this registry — there is no central switch over
// instruction names anywhere in the parser.
//
// SECTIONS are the top-level manifest keys that hold instructions (`data.sources`,
// `coords`, `scales`, `marks`). They are registered too, so a later ticket adds
// `axes` or `fit` by registering a section + its units, never by editing the
// parser. A top-level key that is neither a registered section nor `id`/`version`
// is a load error.
//
// RESOLVING A NODE TO A UNIT
// --------------------------
// A node names its instruction with `type` (the section's `typeKey`; `op` in
// `transforms`). Inside a section, a bare type is
// prefixed with the section's prefix (`"linear"` in `scales` -> `scale.linear`); a
// dotted type is taken as the full name and must carry that prefix. A type with no
// `@major` means major 1: that is what the bare v0 names meant under
// `dc-manifest/1`, the language version every in-repo manifest declares. A node
// with no `type` uses the section's `defaultType` when it has one (v0 sources and
// coords never carried a type). Then:
//   * name not registered          -> the section's unknown status (UnknownMarkType,
//                                     UnknownScaleType, UnknownCoords, or the
//                                     generic UnknownInstruction), naming it;
//   * name registered, major not   -> UnknownMajor, naming it + the majors that exist;
//   * a param not in the schema    -> UnknownParam, naming its path
//                                     (e.g. `encoding.strokeWidth`).
// Unknown is an error, never ignored (SPEC §2.1).
//
// WHY BUILT-IN UNITS ARE LISTED, NOT SELF-REGISTERED BY STATIC INITIALISER
// ------------------------------------------------------------------------
// `libdc.a` is a static archive. A linker extracts an archive member only when it
// resolves an undefined symbol (measured for the wasm in ENC-1112: 132 of 148
// members are never extracted), so a unit .cpp whose only content is a static
// registrar object would be silently DROPPED from every binary — the unit would
// exist in the source and not in the engine. In-library units therefore expose a
// `registerXxx(InstructionRegistry&)` function and are listed once in
// `src/manifest/instructions/Builtins.cpp`. Adding a unit is still one new source
// file plus one line there; it never edits Manifest::load, ManifestValidator,
// EncodePass or another unit. A unit OUTSIDE the archive (an object file linked
// directly, e.g. a test TU) may self-register with DC_REGISTER_INSTRUCTION.
#pragma once

#include "dc/manifest/ManifestModel.hpp"

#include <rapidjson/document.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace dc {

// The categories of SPEC §2.1 (plus `discover`, D10). They group instructions and
// key sections; nothing switches on them to pick behaviour.
enum class InstructionCategory : std::uint8_t {
  Data,
  Scale,
  Mark,
  Guide,
  Layout,
  Fit,
  Follow,
  Discover,
  Resource,  // ENC-1796 — a resource the host resolves (a font)
  Play,      // ENC-1795 — frames played along a declared key (chart-fill D-z)
};

const char* toString(InstructionCategory c);

// ---------------------------------------------------------------------------
// ParamSpec — one typed parameter. The SAME schema documents a unit and is
// enforced by the parser (checkParams), so the two cannot drift apart.
// ---------------------------------------------------------------------------
enum ParamType : unsigned {
  kParamString = 1u << 0,
  kParamNumber = 1u << 1,
  kParamBool = 1u << 2,
  kParamObject = 1u << 3,
  kParamArray = 1u << 4,
};

struct ParamSpec {
  std::string name;
  unsigned types{0};  // bitmask of ParamType
  bool required{false};
  bool nonEmpty{false};  // a string value must not be "" (ids)
  std::string doc;

  // String values: when non-empty, a string value must be one of these.
  std::vector<std::string> allowed;
  ManifestStatus disallowedStatus{ManifestStatus::BadParam};

  // Object values, as a RECORD: the closed set of members. Any other member is
  // UnknownParam.
  std::vector<ParamSpec> fields;
  // Object values, as a MAP: every member's value follows `entry` (only used when
  // `fields` is empty). When `entryKeys` is non-empty, it is the closed key set.
  std::shared_ptr<ParamSpec> entry;
  std::vector<std::string> entryKeys;
  // Array values: every element follows `items` (when set).
  std::shared_ptr<ParamSpec> items;
  // Array values: exact element count (0 = any). ENC-1709.
  std::size_t exactSize{0};

  // Number values (ENC-1709): when `integer`, the value must be integral; when
  // `ranged`, it must lie in [minValue, maxValue]. A unit that casts a number to
  // an integer type states the range here, so an out-of-range value is a
  // BadParam rather than a wrapped (or undefined) cast.
  bool integer{false};
  bool ranged{false};
  double minValue{0.0};
  double maxValue{0.0};

  // ----- builder helpers ---------------------------------------------------
  static ParamSpec of(std::string name, unsigned types, std::string doc = {});
  ParamSpec& req() { required = true; return *this; }
  // A required, non-empty string (an id or a reference to one).
  ParamSpec& reqId() { required = true; nonEmpty = true; return *this; }
  ParamSpec& oneOf(std::vector<std::string> values,
                   ManifestStatus status = ManifestStatus::BadParam) {
    allowed = std::move(values);
    disallowedStatus = status;
    return *this;
  }
  ParamSpec& record(std::vector<ParamSpec> members) {
    fields = std::move(members);
    return *this;
  }
  ParamSpec& map(ParamSpec value, std::vector<std::string> keys = {}) {
    entry = std::make_shared<ParamSpec>(std::move(value));
    entryKeys = std::move(keys);
    return *this;
  }
  ParamSpec& arrayOf(ParamSpec item) {
    items = std::make_shared<ParamSpec>(std::move(item));
    return *this;
  }
  ParamSpec& size(std::size_t n) { exactSize = n; return *this; }
  // An integer in [lo, hi].
  ParamSpec& intIn(double lo, double hi) {
    integer = true;
    ranged = true;
    minValue = lo;
    maxValue = hi;
    return *this;
  }
};

// A declared reference: the value at `path` (dotted; `*` matches any map key) names
// an entry of another category's section. Declared, not hard-coded, so a generic
// composition check (ManifestValidator, ENC-1709; the catalogue, ENC-1692) can
// read it.
struct InstructionRef {
  std::string path;              // e.g. "from", "encoding.*.scale"
  InstructionCategory target;    // e.g. Data, Scale
};

// What apply() sees: the node, where it sits, and which unit is applying.
struct InstructionDef;
struct InstructionNode {
  const rapidjson::Value& json;   // the node object (its params are already checked)
  std::string where;              // human label, e.g. "mark 'candles' (mark.candle@1)"
  const InstructionDef& def;
};

using InstructionApply =
    std::function<ManifestResult(const InstructionNode& node, ManifestModel& model)>;

// ---------------------------------------------------------------------------
// InstructionDef — one unit.
// ---------------------------------------------------------------------------
struct InstructionDef {
  std::string name;  // dotted, e.g. "scale.linear"
  int major{1};
  InstructionCategory category{InstructionCategory::Data};
  std::vector<ParamSpec> params;  // `type` is implicit (the discriminator)
  std::vector<InstructionRef> references;
  std::string doc;      // one paragraph
  std::string example;  // a minimal, complete manifest that uses this unit
  InstructionApply apply;
  // ENC-1697 — a MODIFIER composes with another unit of its category and never
  // satisfies that category's requirement on its own (`fit.includeZero@1` is one:
  // a Y scale needs a fit POLICY, and includeZero alone is not one, SPEC D5 /
  // §5 Q8). Published in the catalogue so an author can see it without reading C++.
  bool modifier{false};

  std::string key() const { return name + "@" + std::to_string(major); }
};

// ---------------------------------------------------------------------------
// SectionDef — a top-level manifest key holding instructions of one category.
// ---------------------------------------------------------------------------
enum class SectionShape : std::uint8_t {
  List,    // an array of instruction nodes (each with a unique `id` when present)
  Single,  // one instruction node (an object)
};

struct SectionDef {
  std::string key;        // top-level key, e.g. "scales"
  std::string wrapperKey; // non-empty => `key` is an object holding exactly this
                          // member, which is the section (v0: data.sources)
  SectionShape shape{SectionShape::List};
  InstructionCategory category{InstructionCategory::Data};
  std::string prefix;      // instruction-name prefix for bare types, e.g. "scale"
  std::string defaultType; // type for a node without one ("" => `type` required)
  bool required{false};    // the section must be present
  bool nonEmpty{false};    // a List section must hold at least one node
  int order{0};            // apply order (lower first; refs point backwards)
  ManifestStatus unknownStatus{ManifestStatus::UnknownInstruction};
  std::string doc;
  // ENC-1709 — the member that names a node's instruction. `type` everywhere in
  // v0 except `transforms`, whose nodes say `op` (`"op":"window"`).
  std::string typeKey{"type"};
  // ENC-1709 — optional; runs once after every node of the section has applied.
  // For a section whose nodes may refer to each other in any order (transforms:
  // `in` may name a later node, and a cycle must be reported as a cycle), the
  // units record their nodes and this step resolves them together.
  std::function<ManifestResult(ManifestModel&)> finalize;
  // ENC-1697 — run `finalize` even when the section is absent from the manifest.
  // For a section whose ABSENCE can be the error (`fit`: a Y scale with no fit
  // policy fails, SPEC D5), so the requirement is checked by the section itself
  // rather than by a front-end that would have to know about it.
  bool finalizeWhenAbsent{false};

  std::string path() const {
    return wrapperKey.empty() ? key : key + "." + wrapperKey;
  }
};

// ---------------------------------------------------------------------------
// InstructionRegistry — the one registry. Both front-ends dispatch through it
// (Manifest::load and ManifestValidator, via dispatchManifest below).
// ---------------------------------------------------------------------------
class InstructionRegistry {
 public:
  InstructionRegistry() = default;  // EMPTY — no sections, no units

  // A registry holding the built-in sections + units (Builtins.cpp).
  static InstructionRegistry withBuiltins();

  // The process-wide registry Manifest::load uses by default: the built-ins plus
  // whatever was registered into it (e.g. by DC_REGISTER_INSTRUCTION).
  static InstructionRegistry& global();

  // Register a unit. Fails (returns false + `err`) on a duplicate name@major, a
  // major < 1, an empty name, or a missing apply.
  bool add(InstructionDef def, std::string* err = nullptr);
  // Register a section. Fails on a duplicate key, or a key that is `id`/`version`.
  bool addSection(SectionDef def, std::string* err = nullptr);

  const InstructionDef* find(const std::string& name, int major) const;
  // The registered majors of `name` (ascending), empty when the name is unknown.
  std::vector<int> majorsOf(const std::string& name) const;
  // All units, sorted by key.
  std::vector<const InstructionDef*> all() const;
  // All units of one category, sorted by key.
  std::vector<const InstructionDef*> inCategory(InstructionCategory c) const;
  // Sections sorted by apply order.
  std::vector<const SectionDef*> sections() const;
  const SectionDef* section(const std::string& key) const;

 private:
  std::vector<InstructionDef> units_;
  std::vector<SectionDef> sections_;
};

// Check `obj`'s members against `params` (a closed record): unknown members,
// missing required members, wrong JSON types, disallowed values. `skip` names a
// member that is not part of the schema (the `type` discriminator). The error
// message is "<where>: <what> '<path>'" and names the offending param.
ManifestResult checkParams(const rapidjson::Value& obj,
                           const std::vector<ParamSpec>& params,
                           const std::string& where,
                           const char* skip = "type");

// Fail when `obj` repeats a member name (RapidJSON keeps duplicates; the first
// would be read and the second silently ignored). `prefix` is the path so far.
ManifestResult checkNoDuplicateKeys(const rapidjson::Value& obj,
                                    const std::string& where,
                                    const std::string& prefix = {});

// ---------------------------------------------------------------------------
// dispatchManifest — THE one front-end walk (ENC-1709, SPEC §2.1 / D8).
//
// Checks the top level (`id`, `version`, registered section keys, no duplicate
// keys), then applies every registered section, in order, node by node, through
// the registry: resolve `name@major`, check the unit's params schema, run its
// apply into `model`, then the section's finalize. Stops at the first failure and
// returns it with `nodeId` / `path` filled in.
//
// It is data-free: units define tables and bind scales, nothing reads a byte.
// Manifest::load (compile) and ManifestValidator (data-free check) both call it,
// so there is no second vocabulary for them to drift into.
// ---------------------------------------------------------------------------
ManifestResult dispatchManifest(const rapidjson::Value& doc,
                                const InstructionRegistry& registry,
                                ManifestModel& model);

// The manifest language version every front-end reads ("dc-manifest/1").
const char* manifestLanguageVersion();

// Static self-registration into InstructionRegistry::global() — ONLY for units in
// object files linked directly into a binary (see the header note on archives).
struct InstructionRegistrar {
  explicit InstructionRegistrar(InstructionDef def);
};

#define DC_INSTR_CAT2(a, b) a##b
#define DC_INSTR_CAT(a, b) DC_INSTR_CAT2(a, b)
#define DC_REGISTER_INSTRUCTION(makeDefExpr)                       \
  static ::dc::InstructionRegistrar DC_INSTR_CAT(dcInstrRegistrar_, \
                                                 __LINE__)((makeDefExpr))

}  // namespace dc
