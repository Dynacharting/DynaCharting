// ENC-1692 — the GENERATED instruction catalogue and its drift test (SPEC
// specs/2026-11-30-manifest-view-plan/SPEC.md §2.1, D8).
//
// What this proves:
//   A. NO DRIFT — the committed docs/manifest/catalogue.json and catalogue.md are
//      byte-identical to what the instruction registry emits now. A unit whose
//      doc, params schema, references or example changed without regenerating
//      fails here, naming the first differing line and the regenerate command.
//   B. EVERY EXAMPLE IS REAL — every example IN THE COMMITTED catalogue.json (not
//      the in-memory one) is accepted by BOTH front-ends, Manifest::load and
//      ManifestValidator, and the committed key set is exactly the registry's.
//   C. THE CHECKS CAN FAIL (in-process controls) — a registry with one unit's doc
//      edited, or one param's `required` flipped, emits a catalogue that differs
//      from the committed one and has a different fingerprint; a unit whose
//      example is not JSON makes generation fail; a broken example is refused by
//      both front-ends.
//   D. THE AI GRAMMAR CARD IS GENERATED — ContextKit's card carries every
//      registered instruction and the catalogue fingerprint.
//
// Negative controls registered with ctest (they must print the drift line):
//   --negctl-mutate-doc     run A against a registry with mark.candle@1's doc edited
//   --negctl-mutate-schema  run A against a registry with one param's `required` flipped
#include "dc/manifest/Catalogue.hpp"
#include "dc/manifest/ContextKit.hpp"
#include "dc/manifest/Instruction.hpp"
#include "dc/manifest/Manifest.hpp"
#include "dc/manifest/ManifestValidator.hpp"

#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <set>
#include <sstream>
#include <string>

#ifndef DC_REPO_DIR
#error "DC_REPO_DIR must be defined (the repository root)"
#endif

static int passed = 0;
static int failed = 0;

static void check(bool cond, const std::string& name) {
  if (cond) {
    std::printf("  PASS: %s\n", name.c_str());
    ++passed;
  } else {
    std::fprintf(stderr, "  FAIL: %s\n", name.c_str());
    ++failed;
  }
}

static const std::string kDir = std::string(DC_REPO_DIR) + "/docs/manifest/";
static const char* kRegen = "bash scripts/gen-manifest-catalogue.sh";

static bool readFile(const std::string& path, std::string& out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  std::ostringstream ss;
  ss << f.rdbuf();
  out = ss.str();
  return true;
}

// "" when equal, else a description of the first differing line. The fingerprint
// line moves with any change, so it is reported only when nothing else differs —
// the useful line is the content that changed.
static std::string firstDiff(const std::string& committed, const std::string& emitted) {
  if (committed == emitted) return {};
  std::istringstream a(committed), b(emitted);
  std::string la, lb, fingerprintDiff;
  int line = 0;
  while (true) {
    ++line;
    const bool ga = static_cast<bool>(std::getline(a, la));
    const bool gb = static_cast<bool>(std::getline(b, lb));
    if (!ga && !gb) break;
    if (ga != gb || la != lb) {
      const std::string d = "difference at line " + std::to_string(line) +
                            "\n    committed: " + (ga ? la : std::string("<end of file>")) +
                            "\n    emitted:   " + (gb ? lb : std::string("<end of file>"));
      if (ga && gb && la.find("ingerprint") != std::string::npos) {
        if (fingerprintDiff.empty()) fingerprintDiff = d;
        continue;
      }
      return "first content " + d;
    }
  }
  return fingerprintDiff.empty() ? "line endings differ" : fingerprintDiff;
}

// A copy of `src` with `mutate` applied to the unit keyed `key`.
static dc::InstructionRegistry mutated(const dc::InstructionRegistry& src,
                                       const std::string& key,
                                       const std::function<void(dc::InstructionDef&)>& mutate) {
  dc::InstructionRegistry out;
  for (const dc::SectionDef* s : src.sections()) out.addSection(*s);
  for (const dc::InstructionDef* u : src.all()) {
    dc::InstructionDef d = *u;
    if (d.key() == key) mutate(d);
    out.add(std::move(d));
  }
  return out;
}

static void mutateDoc(dc::InstructionDef& d) { d.doc += " (edited, not regenerated)"; }
static void mutateSchema(dc::InstructionDef& d) {
  d.params.front().required = !d.params.front().required;
}

// A: compare the committed files against what `reg` emits. Returns true when both
// match. Prints the drift line the negative controls pin.
static bool driftCheck(const dc::InstructionRegistry& reg, bool report, bool print = true) {
  bool clean = true;
  const std::pair<const char*, dc::CatalogueResult> files[] = {
      {"catalogue.json", dc::catalogueJson(reg)},
      {"catalogue.md", dc::catalogueMarkdown(reg)},
  };
  for (const auto& [name, gen] : files) {
    std::string committed;
    const bool have = readFile(kDir + name, committed);
    if (report) check(have, std::string("A: docs/manifest/") + name + " is committed");
    if (report) check(gen.ok, std::string("A: the registry emits ") + name + " [" + gen.error + "]");
    const std::string diff = have && gen.ok ? firstDiff(committed, gen.text) : "unreadable";
    if (!diff.empty()) {
      clean = false;
      if (print)
        std::printf("DRIFT DETECTED: %s differs from the registry; regenerate with `%s`\n  %s\n",
                  name, kRegen, diff.c_str());
    }
    if (report)
      check(diff.empty(), std::string("A: committed ") + name + " == what the registry emits");
  }
  return clean;
}

static std::string compact(const rapidjson::Value& v) {
  rapidjson::StringBuffer sb;
  rapidjson::Writer<rapidjson::StringBuffer> w(sb);
  v.Accept(w);
  return sb.GetString();
}

struct Verdict {
  bool load;
  bool validate;
  std::string message;
};

static Verdict bothFrontEnds(const std::string& json) {
  dc::Manifest m;
  auto lr = m.load(json);
  auto vr = dc::ManifestValidator().validate(json);
  return {lr.ok(), vr.valid(), lr.message};
}

int main(int argc, char** argv) {
  const dc::InstructionRegistry& reg = dc::InstructionRegistry::global();
  const std::string candle = "mark.candle@1";

  if (argc > 1) {
    // Negative controls: run A against a mutated registry. ctest passes them only
    // when the DRIFT DETECTED line for catalogue.json is printed. Precondition: the
    // committed files match the UNMUTATED registry, so the drift line can only
    // come from the mutation (a missing or already-stale file would print it too).
    if (!driftCheck(reg, false, false)) {
      std::printf("PRECONDITION FAILED: the committed catalogue already differs from "
                  "the registry; this control proves nothing until it is regenerated\n");
      return 2;
    }
    if (std::strcmp(argv[1], "--negctl-mutate-doc") == 0)
      return driftCheck(mutated(reg, candle, mutateDoc), false) ? 0 : 1;
    if (std::strcmp(argv[1], "--negctl-mutate-schema") == 0)
      return driftCheck(mutated(reg, candle, mutateSchema), false) ? 0 : 1;
    std::fprintf(stderr, "unknown argument %s\n", argv[1]);
    return 2;
  }

  std::printf("=== ENC-1692 instruction catalogue ===\n");

  // ===== A. NO DRIFT =====================================================
  driftCheck(reg, true);

  // ===== B. EVERY COMMITTED EXAMPLE PASSES BOTH FRONT-ENDS ===============
  {
    std::string text;
    readFile(kDir + "catalogue.json", text);
    rapidjson::Document doc;
    doc.Parse(text.c_str());
    const bool shaped = !doc.HasParseError() && doc.IsObject() &&
                        doc.HasMember("instructions") && doc["instructions"].IsArray();
    check(shaped, "B: committed catalogue.json parses with an instructions array");
    if (shaped) {
      check(doc.HasMember("language") &&
                std::string(doc["language"].GetString()) == dc::manifestLanguageVersion(),
            "B: the catalogue names the manifest language");
      check(doc.HasMember("fingerprint") &&
                std::string(doc["fingerprint"].GetString()) == dc::catalogueFingerprint(reg),
            "B: the committed fingerprint is the registry's");
      std::set<std::string> committedKeys, registryKeys;
      for (const dc::InstructionDef* u : reg.all()) registryKeys.insert(u->key());
      for (const auto& u : doc["instructions"].GetArray()) {
        const std::string key = u["key"].GetString();
        committedKeys.insert(key);
        const std::string ex = compact(u["example"]);
        Verdict v = bothFrontEnds(ex);
        check(v.load && v.validate,
              "B: " + key + "'s catalogue example passes Manifest::load AND "
              "ManifestValidator [" + v.message + "]");
      }
      check(committedKeys == registryKeys && committedKeys.size() == reg.all().size(),
            "B: the committed instruction keys are exactly the registry's (" +
                std::to_string(committedKeys.size()) + ")");
    }
  }

  // ===== C. THE CHECKS CAN FAIL ===========================================
  {
    const std::string fp = dc::catalogueFingerprint(reg);
    for (const auto& [label, fn] :
         {std::pair<const char*, void (*)(dc::InstructionDef&)>{"its doc edited", mutateDoc},
          {"a param's `required` flipped", mutateSchema}}) {
      dc::InstructionRegistry m = mutated(reg, candle, fn);
      check(!driftCheck(m, false, false),
            std::string("C: ") + candle + " with " + label + " is reported as drift");
      check(dc::catalogueFingerprint(m) != fp,
            std::string("C: ") + candle + " with " + label + " moves the fingerprint");
    }
    dc::InstructionRegistry bad =
        mutated(reg, candle, [](dc::InstructionDef& d) { d.example = "not json"; });
    dc::CatalogueResult r = dc::catalogueJson(bad);
    check(!r.ok && r.error.find(candle) != std::string::npos,
          "C: a unit whose example is not JSON fails generation, naming it [" + r.error + "]");

    const dc::InstructionDef* c = reg.find("mark.candle", 1);
    std::string broken = c->example;
    broken.replace(broken.find("\"candle\""), 8, "\"candlez\"");
    Verdict v = bothFrontEnds(broken);
    check(!v.load && !v.validate,
          "C: a broken example is refused by both front-ends [" + v.message + "]");
  }

  // ===== D. THE AI GRAMMAR CARD IS GENERATED FROM THE REGISTRY ============
  {
    const std::string card = dc::ContextKit::grammarCardMarkdown();
    bool all = true;
    for (const dc::InstructionDef* u : reg.all())
      if (card.find("`" + u->key() + "`") == std::string::npos) {
        std::fprintf(stderr, "    card lacks %s\n", u->key().c_str());
        all = false;
      }
    check(all, "D: the grammar card names every registered instruction");
    check(card.find(dc::catalogueFingerprint(reg)) != std::string::npos,
          "D: the grammar card carries the catalogue fingerprint");
  }

  std::printf("\n=== %d passed, %d failed ===\n", passed, failed);
  return failed == 0 ? 0 : 1;
}
