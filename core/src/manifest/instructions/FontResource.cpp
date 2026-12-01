// ENC-1796 — the `font` section and `font.resource@1` (category resource): the
// font a manifest's text (axis labels and titles) is drawn with.
//
// The manifest DECLARES the font; the engine never fetches anything. `src` is a
// reference the host resolves to TTF/OTF bytes and loads through the existing
// glyph atlas (stb_truetype -> SDF atlas -> textSDF@1) — `@repo/dc-wasm`'s
// EngineHost does it on every accepted loadManifest (a URL by default, or the
// host's own `resolveFont`). Until the bytes arrive the guides draw spines and
// ticks and say why their text is missing (guideWarnings()).
//
// The section is also where a manifest that NEEDS a font and declares none is
// told so: its finalize runs even when `font` is absent, after the axes have
// applied, and records the named `NoFont` warning (kNoFontMessage) once per
// text-drawing guide. A warning, not an error: such a manifest still loads and
// draws exactly what it drew before this unit existed (its spines and ticks).
#include "Builtins.hpp"

#include <cstdio>
#include <cstdlib>

namespace dc {
namespace detail {

namespace {

constexpr std::size_t kMaxSrcBytes = 2048;

ManifestResult finalizeFont(ManifestModel& m) {
  if (m.font.declared) return {};
  for (const GuideEntry& g : m.guides) {
    if (!g.drawsText) continue;
    ManifestModel::Note n;
    n.nodeId = g.id;
    n.path = "font";
    n.message = g.where + ": " + kNoFontMessage;
    n.status = ManifestStatus::MissingSection;
    m.notes.push_back(std::move(n));
  }
  return {};
}

}  // namespace

void registerFontSection(InstructionRegistry& r) {
  SectionDef s;
  s.key = "font";
  s.shape = SectionShape::Single;
  s.category = InstructionCategory::Resource;
  s.prefix = "font";
  s.required = false;
  s.order = 65;  // after `axes` (60): the finalize reads the guides they made
  s.finalize = finalizeFont;
  s.finalizeWhenAbsent = true;  // its ABSENCE is what the finalize reports
  s.doc =
      "The font (optional): the one font the manifest's text — axis tick labels "
      "and titles — is drawn with. The host resolves it and loads it into the "
      "engine's glyph atlas. A manifest with axes and no font loads, draws no "
      "text, and is warned (NoFont).";
  std::string err;
  if (!r.addSection(std::move(s), &err)) {
    std::fprintf(stderr, "dc: font section registration failed: %s\n", err.c_str());
    std::abort();
  }
}

void registerFontResourceV1(InstructionRegistry& r) {
  InstructionDef d;
  d.name = "font.resource";
  d.major = 1;
  d.category = InstructionCategory::Resource;
  d.params = {
      ParamSpec::of("src", kParamString,
                    "The font, as a reference the host resolves to TTF/OTF bytes. "
                    "@repo/dc-wasm's EngineHost fetches it as a URL (absolute, or "
                    "relative to the page) unless the host supplies resolveFont. "
                    "Printable ASCII, at most 2048 bytes.")
          .reqId(),
  };
  d.doc =
      "The font the manifest's text is drawn with: axis tick labels and titles. "
      "The engine records the reference and never fetches it; the host resolves "
      "`src` to font bytes and loads them through the engine's own text system "
      "(stb_truetype glyph atlas, SDF text). Until the font arrives, axes draw "
      "their spines and ticks and guideWarnings() says the text is waiting on "
      "this font. One font per manifest, in the host's one glyph atlas: a single "
      "TTF/OTF face (not a collection), and glyphs the atlas already rasterised "
      "from an earlier, different font are not redrawn (LIMITATIONS.md "
      "DC-L-1796). Serve fonts you trust: the text system is not a hardened "
      "font parser.";
  d.example = R"JSON({"version":"dc-manifest/1","id":"ex-font-resource",
"data":{"sources":[{"id":"d","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"layout":{"type":"pane"},
"font":{"type":"resource","src":"fonts/FiraSans-Regular.ttf"},
"scales":[{"id":"sx","type":"linear","domain":[0,10],"range":[-1,1]},
  {"id":"sy","type":"linear","range":[-1,1]}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"y"}}}],
"fit":[{"type":"fixed","scale":"sy","min":0,"max":1}],
"axes":[{"type":"axis.x@1","scale":"sx"}]})JSON";
  d.apply = [](const InstructionNode& node, ManifestModel& m) -> ManifestResult {
    const std::string src = node.json["src"].GetString();
    if (src.size() > kMaxSrcBytes) {
      return {ManifestStatus::BadParam,
              node.where + ": param 'src' is longer than 2048 bytes"};
    }
    for (unsigned char c : src) {
      if (c < 0x21 || c > 0x7e) {
        return {ManifestStatus::BadParam,
                node.where + ": param 'src' must be printable ASCII with no spaces "
                             "(percent-encode a URL)"};
      }
    }
    m.font.declared = true;
    m.font.instruction = node.def.key();
    m.font.src = src;
    return {};
  };
  mustAdd(r, std::move(d));
}

}  // namespace detail
}  // namespace dc
