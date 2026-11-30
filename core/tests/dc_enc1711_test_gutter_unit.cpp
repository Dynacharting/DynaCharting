// ENC-1711 — a TEST-ONLY gutter-reserving instruction, `guide.testGutter@1`.
//
// It stands in for the axis units (ENC-1696) that will reserve gutter space in a
// `layout.pane@1` box. It is linked into dc_enc1711_layout_pane as an object
// file, never through libdc.a, and nothing in core/src names it — so a pass shows
// that ANOTHER instruction can take room from the plot box through the model's
// reserveGutter() alone, with no edit to the layout unit, the parser or the
// binding (SPEC §2.1 / D8 modularity, D6 reservation).
//
// Its section (`testGuides`) is registered by the test itself, on the global
// registry, because no built-in guide section exists yet.
#include "dc/manifest/Instruction.hpp"

namespace {

dc::InstructionDef makeTestGutter() {
  using dc::ParamSpec;
  dc::InstructionDef d;
  d.name = "guide.testGutter";
  d.major = 1;
  d.category = dc::InstructionCategory::Guide;
  d.params = {
      ParamSpec::of("id", dc::kParamString, "guide id").reqId(),
      ParamSpec::of("side", dc::kParamString, "which gutter")
          .req()
          .oneOf({"left", "right", "top", "bottom"}),
      ParamSpec::of("px", dc::kParamNumber, "pixels to reserve").req(),
  };
  d.doc = "TEST ONLY: reserves `px` surface pixels in one gutter of the layout box.";
  d.example = R"JSON({"version":"dc-manifest/1","id":"ex-test-gutter",
"data":{"sources":[{"id":"d","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"layout":{"type":"pane"},
"scales":[{"id":"s","type":"linear","domain":[0,1],"range":[-1,1]},
  {"id":"sy","type":"linear","range":[-1,1]}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"scale":"s","field":"x"},"y":{"scale":"sy","field":"y"}}}],
"fit":[{"type":"fixed","scale":"sy","min":0,"max":1}],
"testGuides":[{"id":"g","type":"testGutter","side":"left","px":40}]})JSON";
  d.apply = [](const dc::InstructionNode& n, dc::ManifestModel& m) {
    const std::string side = n.json["side"].GetString();
    const dc::GutterSide s = side == "left"    ? dc::GutterSide::Left
                             : side == "right" ? dc::GutterSide::Right
                             : side == "top"   ? dc::GutterSide::Top
                                               : dc::GutterSide::Bottom;
    return m.reserveGutter(s, n.json["px"].GetDouble(), n.where);
  };
  return d;
}

}  // namespace

DC_REGISTER_INSTRUCTION(makeTestGutter());
