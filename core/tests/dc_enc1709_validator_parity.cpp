// ENC-1709 — ONE VOCABULARY, TWO FRONT-ENDS (SPEC
// specs/2026-11-30-manifest-view-plan/SPEC.md §2.1, decision D8).
//
// Manifest::load (compile) and ManifestValidator (data-free check) now dispatch
// through the same InstructionRegistry. This test is the property that makes
// "they cannot drift" checkable rather than asserted:
//
//   A. PARITY. A corpus — every registered unit's own example, the ContextKit
//      few-shot anchors and fixtures for the DAG/cycle/coherence paths — is fed
//      to both front-ends, and so is every MUTATION of it this file can derive
//      mechanically (delete a member, retype a value, rename a key, drop or
//      duplicate an array element, at every depth). For each input both must
//      accept or both must refuse, a refusal must carry the SAME message, and
//      the validator's warnings must be load's notes. The run must see both
//      verdicts many times (a corpus that only ever passes, or only ever fails,
//      proves nothing).
//
//   B. NEGATIVE CONTROL. A validator built on a registry missing one unit is a
//      drifted second front-end. For every unit, it must DISAGREE with load on
//      that unit's own example — so the parity check in A is able to fail.
//
//   C. REGISTER ONCE, RECOGNISED BY BOTH. `mark.dot@1` lives only in the
//      test-only TU dc_enc1691_test_unit.cpp and self-registers into the global
//      registry; `transform.passthrough@1` is added below, at run time, to a
//      local registry. Neither front-end's source names either unit, and both
//      front-ends accept them (and refuse them on a registry that lacks them).
#include "dc/manifest/ContextKit.hpp"
#include "dc/manifest/Instruction.hpp"
#include "dc/manifest/Manifest.hpp"
#include "dc/manifest/ManifestValidator.hpp"

#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

static int passed = 0;
static int failed = 0;

static void check(bool cond, const std::string& name) {
  if (cond) {
    ++passed;
  } else {
    std::fprintf(stderr, "  FAIL: %s\n", name.c_str());
    ++failed;
  }
}

static bool has(const std::string& s, const std::string& needle) {
  return s.find(needle) != std::string::npos;
}

static std::string dump(const rapidjson::Value& v) {
  rapidjson::StringBuffer sb;
  rapidjson::Writer<rapidjson::StringBuffer> w(sb);
  v.Accept(w);
  return sb.GetString();
}

// ---------------------------------------------------------------------------
// Mutations: every single-edit variant of `json` this walker derives.
// ---------------------------------------------------------------------------
using Edit = std::function<void(rapidjson::Value&, rapidjson::Document::AllocatorType&)>;

static void collect(const rapidjson::Value& v, std::vector<std::vector<std::string>>& paths,
                    std::vector<std::string>& cur) {
  paths.push_back(cur);
  if (v.IsObject()) {
    for (auto it = v.MemberBegin(); it != v.MemberEnd(); ++it) {
      cur.push_back(std::string("o:") + it->name.GetString());
      collect(it->value, paths, cur);
      cur.pop_back();
    }
  } else if (v.IsArray()) {
    for (rapidjson::SizeType i = 0; i < v.Size(); ++i) {
      cur.push_back("a:" + std::to_string(i));
      collect(v[i], paths, cur);
      cur.pop_back();
    }
  }
}

// Resolve a path to (parent, key-or-index). Returns the node itself.
static rapidjson::Value* at(rapidjson::Value& root, const std::vector<std::string>& p,
                            std::size_t n) {
  rapidjson::Value* v = &root;
  for (std::size_t i = 0; i < n; ++i) {
    const std::string& s = p[i];
    if (s[0] == 'o') v = &(*v)[s.substr(2).c_str()];
    else v = &(*v)[static_cast<rapidjson::SizeType>(std::stoul(s.substr(2)))];
  }
  return v;
}

static std::vector<std::string> mutations(const std::string& json) {
  std::vector<std::string> out;
  rapidjson::Document base;
  base.Parse(json.c_str());
  if (base.HasParseError()) return out;
  std::vector<std::vector<std::string>> paths;
  std::vector<std::string> cur;
  collect(base, paths, cur);

  auto emit = [&](const std::vector<std::string>& p, const Edit& e) {
    rapidjson::Document d;
    d.CopyFrom(base, d.GetAllocator());
    e(*at(d, p, p.size()), d.GetAllocator());
    out.push_back(dump(d));
  };
  auto emitParent = [&](const std::vector<std::string>& p,
                        const std::function<void(rapidjson::Value& parent,
                                                 const std::string& step,
                                                 rapidjson::Document::AllocatorType&)>& e) {
    rapidjson::Document d;
    d.CopyFrom(base, d.GetAllocator());
    e(*at(d, p, p.size() - 1), p.back(), d.GetAllocator());
    out.push_back(dump(d));
  };

  for (const auto& p : paths) {
    // retype the node's value
    emit(p, [](rapidjson::Value& v, auto&) { v.SetString("zz"); });
    emit(p, [](rapidjson::Value& v, auto&) { v.SetInt(7); });
    emit(p, [](rapidjson::Value& v, auto&) { v.SetBool(true); });
    emit(p, [](rapidjson::Value& v, auto&) { v.SetObject(); });
    emit(p, [](rapidjson::Value& v, auto&) { v.SetArray(); });
    emit(p, [](rapidjson::Value& v, auto&) { v.SetString(""); });
    emit(p, [](rapidjson::Value& v, auto&) { v.SetNull(); });
    // numbers the units cast to integer types: negative, fractional, huge, and
    // one past u32 (which a bare cast wraps to 1)
    emit(p, [](rapidjson::Value& v, auto&) { v.SetDouble(-1.0); });
    emit(p, [](rapidjson::Value& v, auto&) { v.SetDouble(2.5); });
    emit(p, [](rapidjson::Value& v, auto&) { v.SetDouble(1e20); });
    emit(p, [](rapidjson::Value& v, auto&) { v.SetDouble(4294967297.0); });
    // add an unknown member to an object
    rapidjson::Document probe;
    probe.CopyFrom(base, probe.GetAllocator());
    rapidjson::Value* node = at(probe, p, p.size());
    if (node->IsObject()) {
      emit(p, [](rapidjson::Value& v, auto& a) {
        v.AddMember("zzUnknown", rapidjson::Value(1), a);
      });
    }
    if (node->IsArray() && node->Size() > 0) {
      emit(p, [](rapidjson::Value& v, auto& a) {  // duplicate the first element
        rapidjson::Value c(v[0], a);
        v.PushBack(c, a);
      });
    }
    if (p.empty()) continue;
    // delete the member / drop the element; rename an object key
    emitParent(p, [](rapidjson::Value& parent, const std::string& step, auto&) {
      if (step[0] == 'o') parent.RemoveMember(step.substr(2).c_str());
      else parent.Erase(parent.Begin() + std::stoul(step.substr(2)));
    });
    if (p.back()[0] == 'o') {
      emitParent(p, [](rapidjson::Value& parent, const std::string& step, auto& a) {
        auto it = parent.FindMember(step.substr(2).c_str());
        rapidjson::Value v(it->value, a);
        parent.RemoveMember(it);
        parent.AddMember("zzRenamed", v, a);
      });
    }
  }
  return out;
}

// ---------------------------------------------------------------------------
// Fixtures for the paths unit examples do not reach: marks drawing from a
// transform, a DAG cycle, a class-3 coherence warning, a join.
// ---------------------------------------------------------------------------
static const char* kCycle = R"JSON({"id":"cyc",
  "data":{"sources":[{"id":"src","columns":{"v":{"dtype":"f32"}}}]},
  "transforms":[
    {"id":"a","in":"b","op":"formula","formula":{"expr":"v*2","as":"a2"}},
    {"id":"b","in":"a","op":"formula","formula":{"expr":"a2*2","as":"b2"}}],
  "scales":[{"id":"sx","type":"linear","domain":[0,1],"range":"width"}],
  "marks":[{"id":"mk","type":"point","from":"a","pipeline":"points@1",
    "encoding":{"x":{"scale":"sx","field":"v"},"y":{"scale":"sx","field":"a2"}}}]})JSON";

static const char* kDowngrade = R"JSON({"id":"dg",
  "data":{"sources":[{"id":"src","columns":{"v":{"dtype":"f32"},"k":{"dtype":"f32"}}}]},
  "transforms":[{"id":"ranked","in":"src","op":"sort","sort":{"field":"v","as":"rank"},
    "stream":{"class":"globalRecompute","cadence":{"debounceMs":100}}}],
  "scales":[{"id":"sx","type":"linear","domain":[0,1],"range":"width"},
    {"id":"sy","type":"linear","range":"height"}],
  "marks":[{"id":"dots","type":"point","from":"ranked","pipeline":"points@1",
    "encoding":{"x":{"scale":"sx","field":"v"},"y":{"scale":"sy","field":"rank"}}}],
  "fit":[{"type":"fixed","scale":"sy","min":0,"max":1}]})JSON";

static const char* kJoinChain = R"JSON({"version":"dc-manifest/1","id":"jc",
  "data":{"sources":[
    {"id":"d","columns":{"k":{"dtype":"cat"},"x":{"dtype":"f32"},"y":{"dtype":"f32"}}},
    {"id":"meta","columns":{"k":{"dtype":"cat"},"w":{"dtype":"f32"}}}]},
  "transforms":[
    {"id":"w2","in":"j","op":"formula","formula":{"expr":"y*2","as":"yy"}},
    {"id":"j","in":"d","op":"join","join":{"from":"meta","key":"k","on":"k","fields":["w"]}}],
  "scales":[{"id":"sy","type":"linear","range":"height"}],
  "marks":[{"id":"p","type":"point","from":"w2",
    "encoding":{"x":{"field":"x"},"y":{"scale":"sy","field":"y"}}}],
  "fit":[{"type":"lifetime","scale":"sy"}]})JSON";

// ---------------------------------------------------------------------------
// C's runtime unit: `transform.passthrough@1` — output = input. Written only
// against the public ManifestModel API, the way an out-of-tree unit would be.
// ---------------------------------------------------------------------------
static dc::InstructionDef passthroughUnit() {
  using dc::ParamSpec;
  dc::InstructionDef d;
  d.name = "transform.passthrough";
  d.major = 1;
  d.category = dc::InstructionCategory::Data;
  d.params = {ParamSpec::of("id", dc::kParamString, "id").reqId(),
              ParamSpec::of("in", dc::kParamString, "input").reqId()};
  d.references = {{"in", dc::InstructionCategory::Data}};
  d.doc = "TEST ONLY: its output is its input.";
  d.example = R"JSON({"version":"dc-manifest/1","id":"ex-pass",
"data":{"sources":[{"id":"d","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"transforms":[{"id":"same","in":"d","op":"passthrough"}],
"scales":[{"id":"s","type":"linear","range":"height"}],
"marks":[{"id":"p","type":"point","from":"same",
  "encoding":{"x":{"field":"x"},"y":{"scale":"s","field":"y"}}}],
"fit":[{"type":"lifetime","scale":"s"}]})JSON";
  d.apply = [](const dc::InstructionNode& n, dc::ManifestModel& m) {
    dc::ManifestModel::TransformEntry t;
    t.id = n.json["id"].GetString();
    t.instruction = n.def.key();
    t.path = "transforms['" + t.id + "']";
    t.where = n.where;
    t.input = n.json["in"].GetString();
    t.inputPath = "in";
    t.infer = [](const std::vector<dc::ManifestModel::Column>& in,
                 const std::vector<dc::ManifestModel::Column>*,
                 std::vector<dc::ManifestModel::Column>& out) {
      out = in;
      return dc::ManifestResult{};
    };
    m.transforms.push_back(std::move(t));
    return dc::ManifestResult{};
  };
  return d;
}

// Both front-ends on one input, against one registry.
struct Verdicts {
  dc::ManifestResult load;
  dc::ValidationReport report;
  std::size_t notes{0};
};
static Verdicts both(const std::string& json, const dc::InstructionRegistry& reg) {
  Verdicts v;
  dc::Manifest m;
  v.load = m.load(json, reg);
  v.notes = m.notes().size();
  v.report = dc::ManifestValidator(reg).validate(json);
  return v;
}

int main() {
  const dc::InstructionRegistry& reg = dc::InstructionRegistry::global();

  // ===== A. PARITY over the corpus and its mutations ========================
  std::vector<std::pair<std::string, std::string>> corpus;  // (label, json)
  for (const dc::InstructionDef* u : reg.all())
    corpus.push_back({"example " + u->key(), u->example});
  for (const auto& w : dc::ContextKit::workedManifests())
    corpus.push_back({"few-shot '" + w.title + "'", w.json});
  corpus.push_back({"fixture cycle", kCycle});
  corpus.push_back({"fixture downgrade", kDowngrade});
  corpus.push_back({"fixture join chain", kJoinChain});

  std::size_t inputs = 0, accepted = 0, refused = 0, warned = 0, disagreements = 0;
  for (const auto& [label, base] : corpus) {
    std::vector<std::string> variants = mutations(base);
    variants.insert(variants.begin(), base);
    for (const auto& j : variants) {
      ++inputs;
      Verdicts v = both(j, reg);
      const bool loadOk = v.load.ok();
      const bool same = loadOk == v.report.valid();
      const auto* e = v.report.firstError();
      const bool sameError =
          loadOk ? e == nullptr
                 : (e != nullptr && e->message == v.load.message &&
                    v.report.errorCount() == 1 &&
                    e->check == dc::ManifestValidator::checkOf(v.load.status));
      const bool sameWarnings = v.report.warningCount() == v.notes;
      if (!(same && sameError && sameWarnings)) {
        ++disagreements;
        if (disagreements <= 10) {
          std::fprintf(stderr, "  DISAGREE on a variant of %s:\n    load: %s %s\n"
                               "    validator:\n%s    input: %s\n",
                       label.c_str(), dc::toString(v.load.status),
                       v.load.message.c_str(), v.report.toString().c_str(), j.c_str());
        }
      }
      if (loadOk) ++accepted; else ++refused;
      if (v.report.hasWarnings()) ++warned;
    }
  }
  std::printf("A: %zu inputs from %zu bases: %zu accepted, %zu refused, %zu with "
              "warnings, %zu disagreements\n",
              inputs, corpus.size(), accepted, refused, warned, disagreements);
  check(disagreements == 0, "A: load and the validator agree on every input");
  check(accepted >= 100 && refused >= 1000,
        "A: the corpus exercises both verdicts (accepted " + std::to_string(accepted) +
            ", refused " + std::to_string(refused) + ")");
  check(warned > 0, "A: the corpus exercises the warning path");

  // Every unit's own example is accepted by both (the catalogue is consistent).
  for (const dc::InstructionDef* u : reg.all()) {
    Verdicts v = both(u->example, reg);
    check(v.load.ok() && v.report.valid(),
          "A: " + u->key() + "'s example is accepted by both [" + v.load.message + "]");
  }

  // The fixtures land where the validator's checks say they should.
  {
    Verdicts c = both(kCycle, reg);
    const auto* e = c.report.firstError();
    check(!c.load.ok() && c.load.status == dc::ManifestStatus::DagCycle && e &&
              e->check == dc::ValidationCheck::DagCoherence && has(e->message, "cycle"),
          "A: a transform cycle is a DagCycle / DagCoherence error in both");
    Verdicts d = both(kDowngrade, reg);
    check(d.load.ok() && d.report.valid() && d.notes == 1 &&
              d.report.warningCount() == 1 &&
              d.report.issues[0].nodeId == "dots",
          "A: class-3 -> perFrame is ONE warning on mark 'dots' in both, not an error");
    Verdicts j = both(kJoinChain, reg);
    check(j.load.ok() && j.report.valid(),
          "A: a join feeding a formula, declared in reverse order, loads [" +
              j.load.message + "]");
  }

  // ===== A'. Values a unit would have cast out of range are refused ==========
  // (independent review of d03b9e8: they used to wrap — 4294967297 -> 1 — and so
  // reached the customCompute sandbox as small, legal-looking requests.)
  {
    const dc::InstructionDef* cc = reg.find("transform.customCompute", 1);
    const dc::InstructionDef* win = reg.find("transform.window", 1);
    struct Case { const dc::InstructionDef* u; const char* from; const char* to;
                  const char* needle; };
    const Case cases[] = {
        {cc, "\"x\":64", "\"x\":4294967297", "must be in"},
        {cc, "\"cap\":4096", "\"cap\":1e30", "must be in"},
        {cc, "\"binding\":0", "\"binding\":-1", "must be in"},
        {cc, "\"cap\":4096", "\"cap\":40.5", "must be an integer"},
        {win, "\"frame\":[-19,0]", "\"frame\":[3,0]", "must be in"},
        {win, "\"frame\":[-19,0]", "\"frame\":[-3,0,1]", "must have 2"},
        {win, "\"frame\":[-19,0]", "\"frame\":[-3,-1]", "trailing"},
        {win, "\"frame\":[-19,0]", "\"window\":-5", "must be in"},
        {win, "\"frame\":[-19,0]", "\"window\":2.7", "must be an integer"},
    };
    for (const auto& c : cases) {
      std::string j = c.u->example;
      const auto pos = j.find(c.from);
      check(pos != std::string::npos, std::string("A': fixture has ") + c.from);
      if (pos == std::string::npos) continue;
      j.replace(pos, std::strlen(c.from), c.to);
      Verdicts v = both(j, reg);
      check(!v.load.ok() && !v.report.valid() && has(v.load.message, c.needle),
            std::string("A': ") + c.u->key() + " refuses " + c.to + " [" +
                v.load.message + "]");
    }
    // A duplicate output column is refused, not silently dropped: the
    // customCompute fixture's output renamed to `y` collides with... nothing
    // (outputs ARE the schema), so collide two outputs instead.
    std::string dup = cc->example;
    const std::string out1 = "{\"binding\":1,\"name\":\"m\",\"dtype\":\"f32\",\"cap\":4096}";
    dup.replace(dup.find(out1), out1.size(), out1 + "," +
                "{\"binding\":2,\"name\":\"m\",\"dtype\":\"i32\",\"cap\":4096}");
    Verdicts d = both(dup, reg);
    check(!d.load.ok() && !d.report.valid() && has(d.load.message, "'m' twice"),
          "A': a transform producing column 'm' twice is refused [" +
              d.load.message + "]");
    // A cycle names only its members, in edge order — not what is downstream.
    const char* cycDown = R"JSON({"id":"c",
      "data":{"sources":[{"id":"src","columns":{"v":{"dtype":"f32"}}}]},
      "transforms":[
        {"id":"c","in":"a","op":"formula","formula":{"expr":"v","as":"c1"}},
        {"id":"a","in":"b","op":"formula","formula":{"expr":"v","as":"a1"}},
        {"id":"b","in":"a","op":"formula","formula":{"expr":"v","as":"b1"}}],
      "scales":[{"id":"s","type":"linear","domain":[0,1],"range":"width"}],
      "marks":[{"id":"p","type":"point","from":"src",
        "encoding":{"x":{"field":"v"},"y":{"field":"v"}}}]})JSON";
    Verdicts cy = both(cycDown, reg);
    check(cy.load.status == dc::ManifestStatus::DagCycle &&
              (has(cy.load.message, "cycle: a <- b <- a (") ||
               has(cy.load.message, "cycle: b <- a <- b (")),
          "A': the cycle message names a and b, not downstream c [" +
              cy.load.message + "]");
  }

  // ===== B. NEGATIVE CONTROL: a drifted validator is caught ==================
  for (const dc::InstructionDef* u : reg.all()) {
    dc::InstructionRegistry without;
    for (const dc::SectionDef* s : reg.sections()) without.addSection(*s);
    for (const dc::InstructionDef* o : reg.all())
      if (o != u) without.add(*o);
    dc::Manifest m;
    const bool loadOk = m.load(u->example, reg).ok();
    const bool driftedOk = dc::ManifestValidator(without).validate(u->example).valid();
    check(loadOk && !driftedOk,
          "B: a validator missing " + u->key() + " disagrees with load on its example");
  }

  // ===== C. REGISTER ONCE, RECOGNISED BY BOTH ================================
  {
    // mark.dot@1: static self-registration from a test-only TU into global().
    const dc::InstructionDef* dot = reg.find("mark.dot", 1);
    check(dot != nullptr, "C: mark.dot@1 is registered (test-only TU)");
    if (dot) {
      dc::Manifest m;
      auto lr = m.load(dot->example);  // the default-registry overload
      auto vr = dc::ManifestValidator().validate(dot->example);  // default ctor
      check(lr.ok() && vr.valid(),
            "C: mark.dot@1 is recognised by load AND the validator, with no "
            "front-end edit [" + lr.message + "]");
      const dc::InstructionRegistry plain = dc::InstructionRegistry::withBuiltins();
      Verdicts v = both(dot->example, plain);
      check(!v.load.ok() && !v.report.valid() &&
                has(v.load.message, "mark.dot@1") &&
                has(v.report.firstError()->message, "mark.dot@1"),
            "C: on the built-ins alone both refuse it, naming mark.dot@1");
    }
  }
  {
    // transform.passthrough@1: added at run time to a local registry. It enters
    // the transforms section (DAG finalize, derived dataset) like a built-in.
    dc::InstructionRegistry local = dc::InstructionRegistry::withBuiltins();
    std::string err;
    check(local.add(passthroughUnit(), &err), "C: passthrough registers [" + err + "]");
    const std::string ex = passthroughUnit().example;
    Verdicts v = both(ex, local);
    check(v.load.ok() && v.report.valid(),
          "C: transform.passthrough@1 is recognised by load AND the validator [" +
              v.load.message + "]");
    Verdicts w = both(ex, dc::InstructionRegistry::withBuiltins());
    check(!w.load.ok() && !w.report.valid() &&
              has(w.load.message, "transform.passthrough@1") &&
              w.report.firstError()->message == w.load.message,
          "C: without it both refuse, with the same message naming it");
  }

  std::printf("=== ENC-1709 Results: %d passed, %d failed ===\n", passed, failed);
  return failed > 0 ? 1 : 0;
}
