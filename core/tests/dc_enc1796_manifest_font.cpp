// ENC-1796 — a manifest declares the font its text is drawn with
// (`font.resource@1`), the host resolves it and loads it through the existing
// glyph atlas, and manifest axis labels draw with it.
//
// Acceptance (the ticket), natively — validate-node.mjs repeats A and B against
// the shipped wasm, and the real-Chrome proof is in the PR:
//   A. a manifest declaring a font loads, publishes the reference to the host
//      (fontRequest), says it is WAITING on that font until the bytes arrive,
//      then draws its labels (textSDF@1) once the host loads them;
//   B. a manifest with axes and NO font is warned by name (`NoFont`) — at load
//      (a ManifestValidator Warning, check Structure, path `font`) and at every
//      guide redraw (guideWarnings) — and still loads;
//   C. a manifest without text draws identically to today: no warning, and the
//      same draw items with byte-identical render buffers whether or not a font
//      section is present and whether or not the atlas holds a font;
//   D. a bad `src` / unknown param / missing `type` is refused by name.
#include "dc/commands/CommandProcessor.hpp"
#include "dc/manifest/Guide.hpp"
#include "dc/manifest/Manifest.hpp"
#include "dc/manifest/ManifestSceneBinding.hpp"
#include "dc/manifest/ManifestValidator.hpp"
#include "dc/render/CpuBufferStore.hpp"
#include "dc/scene/ResourceRegistry.hpp"
#include "dc/scene/Scene.hpp"
#include "dc/text/GlyphAtlas.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#ifndef FONT_PATH
#error "FONT_PATH must name the test font"
#endif

namespace {

int g_fail = 0;
void check(bool cond, const std::string& msg) {
  std::printf("  %s: %s\n", cond ? "PASS" : "FAIL", msg.c_str());
  if (!cond) ++g_fail;
}

bool has(const std::string& s, const char* sub) { return s.find(sub) != std::string::npos; }

constexpr int W = 800;
constexpr int H = 600;

// A time-x line with optional `font` and `axes` spliced in.
std::string manifestWith(const std::string& font, const std::string& axes) {
  std::string m = R"({"version":"dc-manifest/1","id":"font-test",
  "data":{"sources":[{"id":"s","columns":{"t":{"dtype":"timestamp"},"v":{"dtype":"f32"}}}]},
  "layout":{"type":"pane"},)";
  if (!font.empty()) m += R"("font":)" + font + ",";
  m += R"("scales":[
    {"id":"x","type":"time","domainFrom":{"data":"s","field":"t"},"range":[-1,1]},
    {"id":"y","type":"linear","range":[-1,1]}],
  "marks":[{"id":"ln","type":"line","from":"s",
     "encoding":{"x":{"scale":"x","field":"t"},"y":{"scale":"y","field":"v"}}}],
  "fit":[{"type":"lifetime","scale":"y"}])";
  if (!axes.empty()) m += R"(,"axes":)" + axes;
  return m + "}";
}

const std::string kFont = R"({"type":"resource","src":"fonts/FiraSans-Regular.ttf"})";
const std::string kAxes =
    R"J([{"type":"axis.x@1","scale":"x","title":"Time (UTC)"},{"type":"axis.y@1","scale":"y"}])J";

using Cols = std::vector<dc::ManifestSceneBinding::ColumnValues>;
// 60 one-minute bars from 2026-12-01 09:30 UTC.
Cols rows() {
  const double t0 = 1796117400000.0;  // 2026-12-01T09:30:00Z
  Cols c{{"t", {}}, {"v", {}}};
  for (int i = 0; i < 60; ++i) {
    c[0].values.push_back(t0 + 60000.0 * i);
    c[1].values.push_back(100.0 + 5.0 * std::sin(0.3 * i));
  }
  return c;
}

struct Host {
  dc::Scene scene;
  dc::ResourceRegistry reg;
  dc::CommandProcessor cp{scene, reg};
  dc::CpuBufferStore store;
  dc::GlyphAtlas atlas;
  dc::ManifestSceneBinding mb{cp, scene, store};
  explicit Host(bool font) {
    atlas.setAtlasSize(512);
    atlas.setGlyphPx(48);
    if (font) loadFont();
    mb.setGlyphAtlas(&atlas);
    mb.setSurfaceSize(W, H);
  }
  void loadFont() {
    if (!atlas.loadFontFile(FONT_PATH)) {
      std::printf("  FAIL: cannot load the test font %s\n", FONT_PATH);
      ++g_fail;
    }
  }
};

int countGuide(Host& h, const char* pipeline) {
  int n = 0;
  for (dc::Id id : h.mb.guideDrawItemIds()) {
    const dc::DrawItem* di = h.scene.getDrawItem(id);
    if (di && di->pipeline == pipeline) ++n;
  }
  return n;
}

bool warned(Host& h, const char* sub) {
  for (const auto& w : h.mb.guideWarnings())
    if (has(w, sub)) return true;
  std::printf("    (no guide warning contains '%s'; they are:)\n", sub);
  for (const auto& w : h.mb.guideWarnings()) std::printf("      %s\n", w.c_str());
  return false;
}

// Every draw item in the scene: pipeline + its geometry's render-store bytes.
std::map<dc::Id, std::pair<std::string, std::vector<unsigned char>>> snapshot(Host& h) {
  std::map<dc::Id, std::pair<std::string, std::vector<unsigned char>>> out;
  for (dc::Id id : h.scene.drawItemIds()) {
    const dc::DrawItem* di = h.scene.getDrawItem(id);
    const dc::Geometry* g = di ? h.scene.getGeometry(di->geometryId) : nullptr;
    std::vector<unsigned char> bytes;
    if (g) {
      const auto* p = h.store.getCpuData(g->vertexBufferId);
      const auto n = h.store.getCpuDataSize(g->vertexBufferId);
      if (p && n) bytes.assign(p, p + n);
    }
    out[id] = {di ? di->pipeline : std::string(), std::move(bytes)};
  }
  return out;
}

}  // namespace

int main() {
  std::printf("=== ENC-1796: a manifest declares its font ===\n");
  dc::ManifestValidator validator;

  // ===== A. declared font: published, waited on, then drawn ==================
  {
    Host h(false);  // the host has not resolved anything yet
    auto r = h.mb.load(manifestWith(kFont, kAxes));
    check(r.ok(), "A: a manifest with a font section loads [" + r.message + "]");
    check(h.mb.fontRequest() == "fonts/FiraSans-Regular.ttf",
          "A: the binding publishes the font reference for the host (" + h.mb.fontRequest() + ")");
    check(h.mb.ingestColumns("s", rows()).ok(), "A: ingest");
    check(countGuide(h, "lineAA@1") > 0 && countGuide(h, "textSDF@1") == 0,
          "A: before the font arrives: ticks, no text");
    check(warned(h, "no font is loaded yet") && warned(h, "fonts/FiraSans-Regular.ttf") &&
              !warned(h, "NoFont"),
          "A: ...and guideWarnings says it waits on THIS font (not NoFont)");
    const auto rep = validator.validate(manifestWith(kFont, kAxes));
    check(rep.valid() && !rep.hasWarnings(), "A: the validator: valid, no warning");

    h.loadFont();                 // the host resolved src and called loadFont
    h.mb.setSurfaceSize(W, H);    // the next render
    const int texts = countGuide(h, "textSDF@1");
    check(texts > 0, "A: after loadFont the labels draw (textSDF@1 items: " +
                         std::to_string(texts) + ")");
    check(h.mb.guideWarnings().empty(), "A: ...and no warning is left");

    // The binding has no font request once the manifest is cleared.
    h.mb.clear();
    check(h.mb.fontRequest().empty(), "A: clear() drops the font request");
  }

  // ===== B. axes with no font: the named NoFont warning ======================
  {
    const std::string m = manifestWith("", kAxes);
    const auto rep = validator.validate(m);
    int noFont = 0;
    bool located = true;
    for (const auto& i : rep.issues) {
      if (!has(i.message, "NoFont")) continue;
      ++noFont;
      located = located && i.severity == dc::Severity::Warning &&
                i.check == dc::ValidationCheck::Structure && i.path == "font" &&
                has(i.message, "font.resource@1") && has(i.message, "axis.");
    }
    check(rep.valid(), "B: it is a warning: the manifest stays valid");
    check(noFont == 2, "B: one NoFont warning per text-drawing axis (got " +
                           std::to_string(noFont) + ")");
    check(located, "B: ...each a Structure warning at path `font`, naming the axis and font.resource@1");

    Host h(false);
    auto r = h.mb.load(m);
    check(r.ok(), "B: it still loads");
    check(h.mb.fontRequest().empty(), "B: no font request");
    h.mb.ingestColumns("s", rows());
    check(countGuide(h, "lineAA@1") > 0 && countGuide(h, "textSDF@1") == 0,
          "B: ticks, no text");
    int named = 0;
    for (const auto& w : h.mb.guideWarnings()) named += has(w, "NoFont") ? 1 : 0;
    check(named == 2, "B: guideWarnings names NoFont for each axis (got " + std::to_string(named) + ")");
  }

  // ===== C. no text: identical to today ======================================
  {
    const std::string plain = manifestWith("", "");
    const auto rep = validator.validate(plain);
    check(rep.valid() && !rep.hasWarnings(), "C: no axes, no font: valid, no warning");

    Host a(false), b(true), c(true);
    check(a.mb.load(plain).ok() && b.mb.load(plain).ok() &&
              c.mb.load(manifestWith(kFont, "")).ok(),
          "C: load (no font / atlas font / declared font)");
    for (Host* h : {&a, &b, &c}) h->mb.ingestColumns("s", rows());
    const auto sa = snapshot(a), sb = snapshot(b), sc = snapshot(c);
    check(!sa.empty() && sa == sb && sa == sc,
          "C: the same draw items with byte-identical buffers (" + std::to_string(sa.size()) +
              " items)");
    check(a.mb.guideWarnings().empty() && c.mb.guideWarnings().empty(),
          "C: no guide warnings");
  }

  // ===== D. refusals, by name ================================================
  {
    struct Bad {
      const char* what;
      std::string font;
      dc::ManifestStatus status;
      const char* mustName;
    };
    const std::vector<Bad> bad = {
        {"no src", R"({"type":"resource"})", dc::ManifestStatus::MissingSection, "src"},
        {"empty src", R"({"type":"resource","src":""})", dc::ManifestStatus::BadParam, "src"},
        {"space in src", R"({"type":"resource","src":"a b.ttf"})", dc::ManifestStatus::BadParam,
         "printable ASCII"},
        {"unknown param", R"({"type":"resource","src":"a.ttf","size":11})",
         dc::ManifestStatus::UnknownParam, "size"},
        {"unknown type", R"({"type":"woff","src":"a.ttf"})", dc::ManifestStatus::UnknownInstruction,
         "font.woff"},
        {"a list", R"([{"type":"resource","src":"a.ttf"}])", dc::ManifestStatus::MissingSection,
         "font"},
    };
    for (const auto& b : bad) {
      Host h(true);
      const auto r = h.mb.load(manifestWith(b.font, kAxes));
      check(!r.ok() && has(r.message, b.mustName),
            std::string("D: ") + b.what + " is refused naming '" + b.mustName + "' [" +
                dc::toString(r.status) + ": " + r.message + "]");
      const auto rep = validator.validate(manifestWith(b.font, kAxes));
      check(!rep.valid(), std::string("D: ") + b.what + ": the validator agrees");
    }
  }

  // ===== E. the atlas refuses bytes it cannot parse, and keeps its font ======
  {
    dc::GlyphAtlas atlas;
    const std::uint8_t junk[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    check(!atlas.loadFont(junk, sizeof junk) && !atlas.fontLoaded(),
          "E: junk bytes are refused (loadFont false, no font)");
    // A truncated real font: a valid header whose tables run past the end.
    FILE* f = std::fopen(FONT_PATH, "rb");
    std::vector<std::uint8_t> font;
    if (f) {
      std::uint8_t buf[4096];
      std::size_t n;
      while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) font.insert(font.end(), buf, buf + n);
      std::fclose(f);
    }
    check(!atlas.loadFont(font.data(), 512), "E: a truncated font is refused");
    // A collection wrapping the real font: refused (ensureGlyphs opens face 0
    // at offset 0, so an accepted TTC would draw nothing).
    {
      std::vector<std::uint8_t> ttc = {'t', 't', 'c', 'f', 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 16};
      ttc.insert(ttc.end(), font.begin(), font.end());
      check(!atlas.loadFont(ttc.data(), static_cast<std::uint32_t>(ttc.size())),
            "E: a TTC collection is refused");
    }
    // A `head` record pointing at the end of the file with length 0: the
    // directory is in bounds, but stbtt_InitFont would read head+50 past it.
    {
      std::vector<std::uint8_t> evil = font;
      const std::size_t n = (std::size_t(evil[4]) << 8) | evil[5];
      bool patched = false;
      for (std::size_t i = 0; i < n; ++i) {
        std::uint8_t* rec = evil.data() + 12 + 16 * i;
        if (std::memcmp(rec, "head", 4) != 0) continue;
        const std::uint32_t at = static_cast<std::uint32_t>(evil.size());
        rec[8] = at >> 24; rec[9] = (at >> 16) & 0xff; rec[10] = (at >> 8) & 0xff; rec[11] = at & 0xff;
        rec[12] = rec[13] = rec[14] = rec[15] = 0;
        patched = true;
      }
      check(patched && !atlas.loadFont(evil.data(), static_cast<std::uint32_t>(evil.size())),
            "E: a head table shorter than stbtt reads is refused (no read past the end)");
    }
    check(atlas.loadFont(font.data(), static_cast<std::uint32_t>(font.size())) && atlas.fontLoaded(),
          "E: the real font loads");
    check(!atlas.loadFont(junk, sizeof junk) && atlas.fontLoaded(),
          "E: junk after a good font is refused and the good font is kept");
    const std::uint32_t cps[] = {'0', '9', ':'};
    check(atlas.ensureGlyphs(cps, 3), "E: ...which still rasterizes glyphs");
  }

  std::printf("=== ENC-1796 Results: %s (%d failure(s)) ===\n", g_fail ? "FAIL" : "PASS", g_fail);
  return g_fail ? 1 : 0;
}
