// ENC-1691 — the manifest INSTRUCTION REGISTRY (SPEC
// specs/2026-11-30-manifest-view-plan/SPEC.md §2.1, D8).
//
// What this proves:
//   A. MODULARITY — a unit registered from a test-only TU (dc_enc1691_test_unit.cpp,
//      `mark.dot@1`) parses AND builds through the unchanged Manifest::load, and a
//      test-registered SECTION + unit (`notes` / `guide.note@1`) does too, on a
//      registry passed to load(). Neither edits the parser or another unit.
//   B. UNKNOWN IS AN ERROR — an unknown instruction, an unknown major, an unknown
//      param, an unknown ENCODING key (v0 skipped these, Manifest.cpp:521-526 at
//      5bef275) and an unrecognised top-level key each fail with an error that
//      names the offender.
//   C. EVERY UNIT IS SELF-DESCRIBING — every registered unit has a doc, a documented
//      params schema and an example manifest, and that example loads and builds.
//   D. NEGATIVE CONTROL — with the test unit absent from a registry, the same
//      manifest is rejected as an unknown instruction, so (A) is not passing
//      because the loader accepts anything.
#include "dc/data/TableStore.hpp"
#include "dc/ingest/IngestProcessor.hpp"
#include "dc/manifest/ContextKit.hpp"
#include "dc/manifest/Instruction.hpp"
#include "dc/manifest/Manifest.hpp"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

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

static bool has(const std::string& s, const char* needle) {
  return s.find(needle) != std::string::npos;
}

// Load `json`, expect `status`, and expect every needle in the message.
static void expectFail(const char* label, const std::string& json,
                       dc::ManifestStatus status,
                       std::vector<const char*> needles) {
  dc::Manifest m;
  auto r = m.load(json);
  bool ok = r.status == status;
  for (const char* n : needles) ok = ok && has(r.message, n);
  check(ok, std::string(label) + " -> " + dc::toString(status) + " [" +
                dc::toString(r.status) + ": " + r.message + "]");
}

// A valid baseline; each negative case mutates one thing.
static std::string base(const std::string& scaleExtra = "",
                        const std::string& markType = "\"point\"",
                        const std::string& encExtra = "",
                        const std::string& topExtra = "",
                        const std::string& scaleType = "\"linear\"",
                        const std::string& srcExtra = "") {
  return std::string(R"({"version":"dc-manifest/1","id":"m",)") + topExtra +
         R"("data":{"sources":[{"id":"d")" + srcExtra +
         R"(,"columns":{"a":{"dtype":"f32"},"b":{"dtype":"f32"}}}]},)"
         R"("scales":[{"id":"s","type":)" + scaleType +
         R"(,"domain":[0,1],"range":"width")" + scaleExtra + "}],"
         R"("marks":[{"id":"p","type":)" + markType +
         R"(,"from":"d","encoding":{"x":{"scale":"s","field":"a"},"y":{"field":"b"})" +
         encExtra + "}}]}";
}

static void appendF32(dc::IngestProcessor& ingest, dc::Id buf,
                      const std::vector<float>& v) {
  std::vector<std::uint8_t> b;
  auto u32 = [&b](std::uint32_t x) {
    for (int i = 0; i < 4; ++i) b.push_back(static_cast<std::uint8_t>(x >> (8 * i)));
  };
  b.push_back(1);
  u32(static_cast<std::uint32_t>(buf));
  u32(0);
  u32(static_cast<std::uint32_t>(v.size() * sizeof(float)));
  const auto* p = reinterpret_cast<const std::uint8_t*>(v.data());
  b.insert(b.end(), p, p + v.size() * sizeof(float));
  ingest.processBatch(b.data(), static_cast<std::uint32_t>(b.size()));
}

static const char* kDotManifest = R"JSON({"version":"dc-manifest/1","id":"dots",
"data":{"sources":[{"id":"d","columns":{"a":{"dtype":"f32"},"b":{"dtype":"f32"}}}]},
"scales":[{"id":"s","type":"linear","domain":[0,1],"range":"width"}],
"marks":[{"id":"dots","type":"dot@1","from":"d","x":"a","y":"b"}]})JSON";

int main() {
  std::printf("=== ENC-1691 manifest instruction registry ===\n");
  const auto& reg = dc::InstructionRegistry::global();

  // =========================================================================
  // 0. The v0 constructs are registered as units.
  // =========================================================================
  for (const char* k :
       {"source.columns", "coords.cartesian", "scale.linear", "scale.time",
        "scale.band", "scale.point", "mark.point", "mark.line", "mark.rect",
        "mark.candle"}) {
    check(reg.find(k, 1) != nullptr, std::string("registered: ") + k + "@1");
  }
  check(reg.section("data") && reg.section("coords") && reg.section("scales") &&
            reg.section("marks"),
        "registered: the v0 sections data/coords/scales/marks");

  // =========================================================================
  // A. MODULARITY — the test-only unit, through the unchanged parser.
  // =========================================================================
  {
    check(reg.find("mark.dot", 1) != nullptr,
          "A: test-only TU self-registered mark.dot@1 into the global registry");
    dc::Manifest m;
    auto r = m.load(kDotManifest);
    check(r.ok(), "A: a manifest using mark.dot@1 loads [" + r.message + "]");
    dc::IngestProcessor ingest;
    auto src = dc::makeBufferByteSource(ingest);
    appendF32(ingest, *m.columnBufferId("d", "a"), {0.25f, 0.5f, 0.75f});
    appendF32(ingest, *m.columnBufferId("d", "b"), {1.0f, 2.0f, 3.0f});
    auto br = m.build(src);
    const dc::CompiledMark* cm = m.compiledMark("dots");
    check(br.ok() && cm && cm->pipeline == "points@1",
          "A: it builds to a points@1 draw item [" + br.message + "]");
    check(cm && cm->result.bytes.size() == 3u * 8u,
          "A: 3 rows -> 3 packed pos2 points (24 bytes)");
    float y2 = 0.0f;
    if (cm && cm->result.bytes.size() >= 24u)
      std::memcpy(&y2, cm->result.bytes.data() + 20, sizeof(float));
    check(y2 == 3.0f, "A: the third point's y is column b's third value (3)");

    // The full name is accepted too, and an explicit wrong major is not.
    std::string full = kDotManifest;
    full.replace(full.find("\"dot@1\""), 7, "\"mark.dot@1\"");
    check(dc::Manifest().load(full).ok(), "A: the dotted full name mark.dot@1 loads");
  }

  // A2. A whole new SECTION + unit on a passed registry (e.g. a future `axes`).
  {
    dc::InstructionRegistry r = dc::InstructionRegistry::withBuiltins();
    static std::vector<std::string> seen;
    dc::SectionDef notes;
    notes.key = "notes";
    notes.shape = dc::SectionShape::List;
    notes.category = dc::InstructionCategory::Guide;
    notes.prefix = "guide";
    notes.defaultType = "note";
    notes.order = 50;
    std::string err;
    check(r.addSection(notes, &err), "A2: a test section registers [" + err + "]");
    dc::InstructionDef note;
    note.name = "guide.note";
    note.major = 1;
    note.category = dc::InstructionCategory::Guide;
    note.params = {dc::ParamSpec::of("id", dc::kParamString).req(),
                   dc::ParamSpec::of("text", dc::kParamString).req()};
    note.apply = [](const dc::InstructionNode& n, dc::ManifestModel&) {
      seen.push_back(n.json["text"].GetString());
      return dc::ManifestResult{};
    };
    check(r.add(note, &err), "A2: guide.note@1 registers [" + err + "]");
    const std::string withNotes =
        base("", "\"point\"", "", R"("notes":[{"id":"n1","text":"hello"}],)");
    dc::Manifest m;
    auto lr = m.load(withNotes, r);
    check(lr.ok() && seen.size() == 1 && seen[0] == "hello",
          "A2: a manifest with the new section applies its unit [" + lr.message + "]");
    // ...and the global registry, which lacks that section, rejects it by name.
    expectFail("A2: the same manifest on the global registry", withNotes,
               dc::ManifestStatus::UnknownTopLevelKey, {"'notes'"});
  }

  // =========================================================================
  // D. NEGATIVE CONTROL — a registry without the test unit rejects it.
  // =========================================================================
  {
    dc::InstructionRegistry builtinsOnly = dc::InstructionRegistry::withBuiltins();
    check(builtinsOnly.find("mark.dot", 1) == nullptr,
          "D: withBuiltins() does not contain the test unit");
    dc::Manifest m;
    auto r = m.load(kDotManifest, builtinsOnly);
    check(r.status == dc::ManifestStatus::UnknownMarkType && has(r.message, "mark.dot@1"),
          "D: without the unit the manifest is an unknown mark naming mark.dot@1 [" +
              r.message + "]");
  }

  // =========================================================================
  // B. UNKNOWN IS AN ERROR, AND THE ERROR NAMES IT.
  // =========================================================================
  check(dc::Manifest().load(base()).ok(), "B: the baseline manifest loads");

  // unknown instruction
  expectFail("B: unknown mark instruction 'area'", base("", "\"area\""),
             dc::ManifestStatus::UnknownMarkType, {"mark.area@1"});
  expectFail("B: unknown dotted mark instruction", base("", "\"mark.hexbin@1\""),
             dc::ManifestStatus::UnknownMarkType, {"mark.hexbin@1"});
  expectFail("B: unknown scale instruction 'quantile'",
             base("", "\"point\"", "", "", "\"quantile\""),
             dc::ManifestStatus::UnknownScaleType, {"scale.quantile@1"});
  expectFail("B: unknown data-source instruction 'parquet'",
             base("", "\"point\"", "", "", "\"linear\"", R"(,"type":"parquet")"),
             dc::ManifestStatus::UnknownInstruction, {"source.parquet@1"});
  expectFail("B: a mark instruction in the scales section",
             base("", "\"point\"", "", "", "\"mark.line\""),
             dc::ManifestStatus::UnknownScaleType, {"mark.line", "scales"});

  // unknown major
  expectFail("B: unknown major scale linear@2",
             base("", "\"point\"", "", "", "\"linear@2\""),
             dc::ManifestStatus::UnknownMajor, {"scale.linear@2", "@1"});
  expectFail("B: unknown major mark.candle@3", base("", "\"mark.candle@3\""),
             dc::ManifestStatus::UnknownMajor, {"mark.candle@3"});
  expectFail("B: malformed major", base("", "\"point@x\""),
             dc::ManifestStatus::BadParam, {"point@x"});
  check(dc::Manifest().load(base("", "\"point@1\"")).ok() &&
            dc::Manifest().load(base("", "\"mark.point@1\"")).ok(),
        "B: explicit point@1 and mark.point@1 load like bare 'point'");

  // unknown param
  expectFail("B: unknown scale param 'niceTarget'", base(R"(,"niceTarget":7)"),
             dc::ManifestStatus::UnknownParam, {"'niceTarget'", "scale 's'"});
  expectFail("B: unknown nested param 'domainFrom.field2'",
             R"({"id":"m","data":{"sources":[{"id":"d","columns":{"a":{"dtype":"f32"}}}]},)"
             R"("scales":[{"id":"s","type":"linear","domainFrom":{"data":"d","field2":"a"}}],)"
             R"("marks":[{"id":"p","type":"point","from":"d","encoding":{"x":{"field":"a"},"y":{"field":"a"}}}]})",
             dc::ManifestStatus::UnknownParam, {"'domainFrom.field2'"});
  expectFail("B: unknown column param 'unit'",
             R"({"id":"m","data":{"sources":[{"id":"d","columns":{"a":{"dtype":"f32","unit":"usd"}}}]},)"
             R"("scales":[{"id":"s","type":"linear","domain":[0,1]}],)"
             R"("marks":[{"id":"p","type":"point","from":"d","encoding":{"x":{"field":"a"},"y":{"field":"a"}}}]})",
             dc::ManifestStatus::UnknownParam, {"'columns.a.unit'"});
  expectFail("B: 'nice' is a param of scale.linear only",
             base(R"(,"nice":true)", "\"point\"", "", "", "\"band\""),
             dc::ManifestStatus::UnknownParam, {"'nice'", "scale.band@1"});
  expectFail("B: wrong JSON type for a param",
             base(R"(,"nice":"yes")"), dc::ManifestStatus::BadParam, {"'nice'"});

  // unknown encoding key — the leniency v0 had on purpose
  expectFail("B: unknown encoding key 'strokeWidth'",
             base("", "\"point\"", R"(,"strokeWidth":{"value":1.5})"),
             dc::ManifestStatus::UnknownParam, {"'encoding.strokeWidth'", "mark 'p'"});
  expectFail("B: unknown encoding key 'opacity'",
             base("", "\"point\"", R"(,"opacity":{"value":0.5})"),
             dc::ManifestStatus::UnknownParam, {"'encoding.opacity'"});
  expectFail("B: unknown key inside a binding",
             base("", "\"point\"", R"(,"size":{"value":3,"units":"px"})"),
             dc::ManifestStatus::UnknownParam, {"'encoding.size.units'"});

  // unrecognised top-level key. (ENC-1696 registered `axes`, which this case
  // used to name; `legends` is the next guide section nothing registers.)
  expectFail("B: unknown top-level key 'legends'",
             base("", "\"point\"", "", R"("legends":[],)"),
             dc::ManifestStatus::UnknownTopLevelKey, {"'legends'"});
  // ENC-1709: `transforms` was validator-only vocabulary and refused here; it is
  // a registered section now, so an empty one loads like any optional section.
  {
    dc::Manifest m;
    auto r = m.load(base("", "\"point\"", "", R"("transforms":[],)"));
    check(r.ok(), "B: an empty 'transforms' section loads (ENC-1709) [" +
                      r.message + "]");
  }
  expectFail("B: unknown key inside 'data'",
             R"({"id":"m","data":{"sources":[{"id":"d","columns":{"a":{"dtype":"f32"}}}],"views":[]},)"
             R"("scales":[{"id":"s","type":"linear","domain":[0,1]}],)"
             R"("marks":[{"id":"p","type":"point","from":"d","encoding":{"x":{"field":"a"},"y":{"field":"a"}}}]})",
             dc::ManifestStatus::UnknownParam, {"'data.views'"});
  expectFail("B: unknown language version",
             std::string(R"({"version":"dc-manifest/2",)") + base().substr(27),
             dc::ManifestStatus::UnknownVersion, {"dc-manifest/2"});

  // Empty ids / id references (v0 rejected an empty id; keep it that way).
  {
    std::string emptyMark = base();
    emptyMark.replace(emptyMark.find(R"("id":"p")"), 8, R"("id":"")");
    expectFail("B: an empty mark id", emptyMark, dc::ManifestStatus::MissingSection,
               {"'id'", "non-empty"});
    std::string emptySrc = base();
    emptySrc.replace(emptySrc.find(R"("id":"d")"), 8, R"("id":"")");
    expectFail("B: an empty source id", emptySrc, dc::ManifestStatus::MissingSection,
               {"'id'"});
    std::string emptyFrom = base();
    emptyFrom.replace(emptyFrom.find(R"("from":"d")"), 10, R"("from":"")");
    expectFail("B: an empty mark 'from'", emptyFrom, dc::ManifestStatus::MissingSection,
               {"'from'"});
  }

  // Duplicate JSON keys: RapidJSON keeps both, so reading the first would silently
  // ignore the second. Each is an error naming the key.
  expectFail("B: a duplicated 'type' on a mark",
             base("", "\"point\",\"type\":\"area\""), dc::ManifestStatus::BadParam,
             {"duplicate key 'type'"});
  expectFail("B: a duplicated encoding key",
             base("", "\"point\"", R"(,"y":{"field":"a"})"),
             dc::ManifestStatus::BadParam, {"duplicate key 'encoding.y'"});
  expectFail("B: a duplicated top-level key",
             base("", "\"point\"", "", R"("id":"again",)"),
             dc::ManifestStatus::BadParam, {"duplicate key 'id'"});
  expectFail("B: a numeric color value",
             base("", "\"point\"", R"(,"color":{"value":3})"),
             dc::ManifestStatus::BadParam, {"hex string"});

  // =========================================================================
  // C. EVERY UNIT IS SELF-DESCRIBING, AND ITS EXAMPLE LOADS AND BUILDS.
  // =========================================================================
  for (const dc::InstructionDef* u : reg.all()) {
    const std::string k = u->key();
    bool documented = !u->doc.empty() && !u->example.empty();
    for (const auto& p : u->params) documented = documented && !p.doc.empty();
    check(documented, "C: " + k + " has a doc, an example and documented params");

    dc::Manifest m;
    auto lr = m.load(u->example);
    dc::IngestProcessor ingest;
    auto src = dc::makeBufferByteSource(ingest);
    auto br = lr.ok() ? m.build(src) : lr;
    check(lr.ok() && br.ok(),
          "C: " + k + "'s example loads and builds [" + lr.message + br.message + "]");
    // ...and the example really USES this unit: on a registry holding every
    // section and every unit EXCEPT this one, the same example must fail.
    dc::InstructionRegistry without;
    for (const dc::SectionDef* s : reg.sections()) without.addSection(*s);
    for (const dc::InstructionDef* o : reg.all())
      if (o != u) without.add(*o);
    dc::Manifest wm;
    auto wr = wm.load(u->example, without);
    check(!wr.ok() && has(wr.message, k.c_str()),
          "C: without " + k + " its own example is refused naming it [" +
              wr.message + "]");
  }
  // ENC-1709 added the 11 transform units (filter, formula, window, bin,
  // aggregate, sort, stack, sample, join, lookup, customCompute). ENC-1711 added
  // layout.pane@1; ENC-1697 the 4 fit units (visibleX, lifetime, fixed,
  // includeZero). ENC-1695 added source.stream@1. ENC-1698 the 2 follow units
  // (live, holdOnPan); ENC-1696 axis.x@1 and axis.y@1. ENC-1718 the 2 discover
  // units (onEnter, bound). ENC-1796 font.resource@1. ENC-1786 discover.start@1.
  // ENC-1795 play.frames@1.
  check(reg.all().size() == 37u,
        "C: 36 built-in units + the test unit are registered (got " +
            std::to_string(reg.all().size()) + ")");

  // Registration refuses a duplicate key, a bad major and a unit with no apply.
  {
    dc::InstructionRegistry r = dc::InstructionRegistry::withBuiltins();
    dc::InstructionDef dup = *r.find("mark.line", 1);
    std::string err;
    check(!r.add(dup, &err) && has(err, "mark.line@1"),
          "C: a duplicate name@major is refused [" + err + "]");
    dc::InstructionDef v2 = dup;
    v2.major = 2;
    check(r.add(v2, &err) && r.majorsOf("mark.line") == std::vector<int>{1, 2},
          "C: a new major coexists with the old one");
    dc::InstructionDef noApply;
    noApply.name = "mark.nothing";
    check(!r.add(noApply, &err), "C: a unit with no apply is refused");
  }

  // =========================================================================
  // The ContextKit few-shot anchors (the AI-authoring exemplars): the transform-
  // free one loads; under ENC-1691 the two that need `transforms` failed naming
  // it. ENC-1709 registered the transform units, so all three load now; the two
  // whose marks draw `from` a transform output are refused at BUILD, naming the
  // transform, because Manifest::build does not run transforms (DC-L-1709).
  // =========================================================================
  for (const auto& w : dc::ContextKit::workedManifests()) {
    dc::Manifest m;
    auto r = m.load(w.json);
    check(r.ok(), "few-shot '" + w.title + "' loads [" + r.message + "]");
    if (!r.ok()) continue;
    dc::IngestProcessor ingest;
    auto src = dc::makeBufferByteSource(ingest);
    auto br = m.build(src);
    const bool usesTransforms = has(w.json, "\"transforms\"");
    if (usesTransforms) {
      check(br.status == dc::ManifestStatus::TransformNotExecuted &&
                has(br.message, "does not execute transforms"),
            "few-shot '" + w.title + "' is refused at build, naming the transform [" +
                br.message + "]");
    } else {
      check(br.ok(), "few-shot '" + w.title + "' builds [" + br.message + "]");
    }
  }

  std::printf("=== ENC-1691 Results: %d passed, %d failed ===\n", passed, failed);
  return failed > 0 ? 1 : 0;
}
