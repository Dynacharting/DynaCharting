// ENC-1810 — SDF text is anti-aliased at 11-13 px, and every glyph is intact.
//
// The defect: textSDF@1 axis labels drew with nearly binary edges and broken
// thin strokes ("Price" as "Pricc", the 8 of "18:58:30" split) at 13 layout px.
// Two causes, both fixed: a fixed smoothstep(0.45, 0.55) band that is under one
// screen pixel wide at that size, and an atlas field that was a chamfer
// transform of a THRESHOLDED bitmap, computed only inside the ink box (so the
// quad clipped the outer half of every edge).
//
// What this test does. It renders strings on the CPU through the REAL path the
// browser runs — GlyphAtlas (the shipped glyphPx 48, default spread), layoutText
// (with its SDF margin), bilinear sampling of the R8 atlas at texel centres, and
// dc::sdfCoverage, the rule DawnTextSdfBackend's WGSL is built from
// (DC_TEXTSDF_COVERAGE_WGSL), its width from the screen-space derivative of the
// atlas UV as the shader takes it. Each glyph is then compared with stb_truetype rasterising the
// same glyph at the same size and the same subpixel pen position: exact area
// coverage, the ground truth for "anti-aliased and intact".
//
// It pins the smoothing width two ways: the rule itself (a straight edge ramps
// over exactly one pixel, measured on a synthetic field), and its effect on real
// glyphs (partial-coverage edge pixels in proportion to the reference).
//
// NEGATIVE CONTROL, in-process: the same render with the pre-ENC-1810 band
// (dc::legacySdfCoverage) must FAIL the anti-aliasing assertion, so a check that
// can no longer fail is caught. Run `--legacy` to see it fail as the main check.
//
// Pure dc (no GPU, no Dawn): registered in the default build, so it runs
// (LIMITATIONS.md DC-L01).
#include "dc/text/GlyphAtlas.hpp"
#include "dc/text/SdfCoverage.hpp"
#include "dc/text/TextLayout.hpp"

#include "stb_truetype.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <string>
#include <tuple>
#include <vector>

namespace {

int g_fail = 0;
void check(bool ok, const std::string& what) {
  std::printf("  %s: %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_fail;
}

using Coverage = std::function<float(float val, float texelsPerPx)>;

struct Raster {
  int w{0}, h{0};
  std::vector<float> px;
  float& at(int x, int y) { return px[static_cast<std::size_t>(y) * w + x]; }
  float at(int x, int y) const { return px[static_cast<std::size_t>(y) * w + x]; }
};

// Bilinear sample of the R8 atlas, texel centres at (i + 0.5) / size, clamped
// at the atlas edge (the GPU's ClampToEdge).
float sampleAtlas(const dc::GlyphAtlas& a, float u, float v) {
  const int n = static_cast<int>(a.atlasSize());
  const float x = u * n - 0.5f, y = v * n - 0.5f;
  const int x0 = static_cast<int>(std::floor(x)), y0 = static_cast<int>(std::floor(y));
  const float fx = x - x0, fy = y - y0;
  auto t = [&](int xi, int yi) {
    xi = std::clamp(xi, 0, n - 1);
    yi = std::clamp(yi, 0, n - 1);
    return a.atlasData()[static_cast<std::size_t>(yi) * n + xi] / 255.0f;
  };
  return (t(x0, y0) * (1 - fx) + t(x0 + 1, y0) * fx) * (1 - fy) +
         (t(x0, y0 + 1) * (1 - fx) + t(x0 + 1, y0 + 1) * fx) * fy;
}

// One glyph quad (glyph8, y-up pixel space on an H-tall canvas) rendered into
// `out`, composited as alpha-over, at every pixel centre inside the quad. The
// UV is affine over the quad, so dpdx/dpdy of `uv * atlasSize` are exact
// constants: the shader's texelsPerPx, computed the same way.
void drawGlyph(const dc::GlyphAtlas& a, const float* g, const Coverage& cov, Raster& out) {
  const float x0 = g[0], y0 = g[1], x1 = g[2], y1 = g[3];
  const float u0 = g[4], v0 = g[5], u1 = g[6], v1 = g[7];
  auto field = [&](int col, int row) {
    const float px = col + 0.5f, py = out.h - row - 0.5f;  // y-up
    const float s = (px - x0) / (x1 - x0), t = (py - y0) / (y1 - y0);
    return sampleAtlas(a, u0 + (u1 - u0) * s, v0 + (v1 - v0) * t);
  };
  const float n = static_cast<float>(a.atlasSize());
  const float tdx = (u1 - u0) * n / (x1 - x0), tdy = (v1 - v0) * n / (y1 - y0);
  const float texelsPerPx = std::sqrt(0.5f * (tdx * tdx + tdy * tdy));
  const int c0 = std::max(0, static_cast<int>(std::floor(x0)) - 2);
  const int c1 = std::min(out.w - 1, static_cast<int>(std::ceil(x1)) + 2);
  const int r0 = std::max(0, static_cast<int>(std::floor(out.h - y1)) - 2);
  const int r1 = std::min(out.h - 1, static_cast<int>(std::ceil(out.h - y0)) + 2);
  for (int row = r0; row <= r1; ++row) {
    for (int col = c0; col <= c1; ++col) {
      const float px = col + 0.5f, py = out.h - row - 0.5f;
      if (px < x0 || px > x1 || py < y0 || py > y1) continue;
      const float c = cov(field(col, row), texelsPerPx);
      float& d = out.at(col, row);
      d = 1.0f - (1.0f - d) * (1.0f - c);
    }
  }
}

struct GlyphScore {
  char ch;
  double mae{0}, corr{0};
  int partial{0}, inked{0}, refPartial{0}, refInked{0};
  double outsideInk{0};  // coverage summed over pixels whose centre is outside the ink box
};

// stb's exact-area raster of glyph `cp` with its pen at (penX, baseline row B,
// y-down), accumulated into `ref`.
void drawReference(const stbtt_fontinfo& f, float scale, int cp, float penX, int baseRow,
                   Raster& ref, int box[4]) {
  const int gi = stbtt_FindGlyphIndex(&f, cp);
  const int ix = static_cast<int>(std::floor(penX));
  const float sx = penX - ix;
  int bx0, by0, bx1, by1;
  stbtt_GetGlyphBitmapBoxSubpixel(&f, gi, scale, scale, sx, 0, &bx0, &by0, &bx1, &by1);
  const int w = bx1 - bx0, h = by1 - by0;
  box[0] = ix + bx0; box[1] = baseRow + by0; box[2] = box[0] + w; box[3] = box[1] + h;
  if (w <= 0 || h <= 0) return;
  std::vector<unsigned char> bm(static_cast<std::size_t>(w) * h);
  stbtt_MakeGlyphBitmapSubpixel(&f, bm.data(), w, h, w, scale, scale, sx, 0, gi);
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      const int c = box[0] + x, r = box[1] + y;
      if (c < 0 || r < 0 || c >= ref.w || r >= ref.h) continue;
      float& d = ref.at(c, r);
      d = 1.0f - (1.0f - d) * (1.0f - bm[static_cast<std::size_t>(y) * w + x] / 255.0f);
    }
}

bool isPartial(float c) { return c > 0.1f && c < 0.9f; }

// Render `text` at `sizePx` device px both ways and score each glyph.
std::vector<GlyphScore> scoreRun(const dc::GlyphAtlas& atlas, const stbtt_fontinfo& f,
                                 const std::string& text, float sizePx, float penX0,
                                 const Coverage& cov) {
  const int W = static_cast<int>(sizePx * text.size()) + 40;
  const int H = static_cast<int>(sizePx * 2) + 20;
  const int baseRow = static_cast<int>(sizePx * 1.4f) + 5;
  const float glyphPx = static_cast<float>(atlas.glyphPx());
  // stbtt_ScaleForPixelHeight is linear in the height, so this is the atlas
  // scale times sizePx / glyphPx: the same scale layoutText applies.
  const float scale = stbtt_ScaleForPixelHeight(&f, sizePx);

  std::vector<GlyphScore> out;
  float pen = penX0;
  for (char ch : text) {
    const dc::GlyphInfo* gi = atlas.getGlyph(static_cast<unsigned char>(ch));
    if (!gi) { check(false, std::string("glyph present: ") + ch); continue; }
    Raster mine{W, H, std::vector<float>(static_cast<std::size_t>(W) * H, 0.0f)};
    Raster ref = mine;
    const std::string one(1, ch);
    const dc::TextLayoutResult r = dc::layoutText(atlas, one.c_str(), pen,
                                                  static_cast<float>(H - baseRow), sizePx, glyphPx);
    if (r.glyphCount == 1) drawGlyph(atlas, r.glyphInstances.data(), cov, mine);
    int box[4];
    drawReference(f, scale, static_cast<unsigned char>(ch), pen, baseRow, ref, box);
    pen += r.advanceWidth;
    if (r.glyphCount != 1) continue;

    GlyphScore s{ch};
    // The margin: the outer half of each edge's ramp lies outside the ink box,
    // and only a quad grown by GlyphInfo::pad draws it (ENC-1810).
    for (int y = 0; y < H; ++y)
      for (int x = 0; x < W; ++x) {
        const float px = x + 0.5f, py = H - y - 0.5f;
        if (px < r.inkMinX || px > r.inkMaxX || py < r.inkMinY || py > r.inkMaxY)
          s.outsideInk += mine.at(x, y);
      }
    double sa = 0, sb = 0, saa = 0, sbb = 0, sab = 0;
    int n = 0;
    for (int y = std::max(0, box[1] - 2); y < std::min(H, box[3] + 2); ++y)
      for (int x = std::max(0, box[0] - 2); x < std::min(W, box[2] + 2); ++x) {
        const double a = mine.at(x, y), b = ref.at(x, y);
        s.mae += std::abs(a - b);
        sa += a; sb += b; saa += a * a; sbb += b * b; sab += a * b;
        ++n;
        if (a > 0.1) { ++s.inked; if (isPartial(static_cast<float>(a))) ++s.partial; }
        if (b > 0.1) { ++s.refInked; if (isPartial(static_cast<float>(b))) ++s.refPartial; }
      }
    s.mae /= std::max(n, 1);
    const double cov_ = sab / n - (sa / n) * (sb / n);
    const double va = saa / n - (sa / n) * (sa / n), vb = sbb / n - (sb / n) * (sb / n);
    s.corr = (va > 0 && vb > 0) ? cov_ / std::sqrt(va * vb) : 0.0;
    out.push_back(s);
  }
  return out;
}

}  // namespace

int main(int argc, char** argv) {
  // [--legacy] [--font <path>] — the default font is the repo's test font
  // (Fira Sans); ctest also runs Liberation Sans, the ticket's font, when the
  // box has it.
  bool legacyAsMain = false;
  const char* fontPath = FONT_PATH;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--legacy") == 0) legacyAsMain = true;
    else if (std::strcmp(argv[i], "--font") == 0 && i + 1 < argc) fontPath = argv[++i];
  }
  std::printf("ENC-1810 SDF text anti-aliasing%s\n", legacyAsMain ? " [--legacy: EXPECTED TO FAIL]" : "");

  // ---- A. the rule's width, on a synthetic straight edge ---------------------
  // A straight edge in the atlas encoding, seen at T texels per screen px (T
  // is the text's minification: 48 px atlas / 13 px text = 3.7). x px past the
  // edge the field reads kSdfEdgeValue - kSdfValuePerTexel * T * x, and the
  // coverage must be the exact box-filter coverage of that edge,
  // clamp(0.5 - x): a ramp one pixel wide, 10%-90% span 0.8 px, at every T.
  std::printf("A. the coverage ramp is one screen pixel wide at every text size\n");
  for (float T : {0.5f, 1.85f, 3.69f, 4.36f, 8.0f}) {
    double lo = 0, hi = 0;
    bool exact = true;
    for (int i = -4000; i <= 4000; ++i) {
      const float x = i * 0.001f;                    // distance past the edge, px
      const float c = dc::sdfCoverage(dc::kSdfEdgeValue - dc::kSdfValuePerTexel * T * x, T);
      exact = exact && std::abs(c - std::clamp(0.5f - x, 0.0f, 1.0f)) < 1e-4f;
      if (c >= 0.9f) lo = x;
      if (c > 0.1f) hi = x;
    }
    check(exact && std::abs((hi - lo) - 0.8) < 0.01,
          std::to_string(T) + " texels/px: coverage == box-filtered edge, 10-90% span " +
              std::to_string(hi - lo) + " px");
  }
  {
    const std::string wgsl = DC_TEXTSDF_COVERAGE_WGSL;
    check(wgsl.find("dpdx(texel)") != std::string::npos &&
              wgsl.find("dpdy(texel)") != std::string::npos &&
              wgsl.find("smoothstep") == std::string::npos &&
              wgsl.find("/ " + std::to_string(dc::kSdfSpreadTexels) + ".0") != std::string::npos,
          "the WGSL rule takes its width from the UV derivative and the shared spread (no fixed band)");
    check(dc::GlyphAtlas().sdfRange() == dc::kSdfSpreadTexels,
          "the atlas writes the spread the shader reads");
  }

  // ---- B. real glyphs at 11 and 13 px, DPR 1 and 2 ----------------------------
  dc::GlyphAtlas atlas;  // the browser's settings (dc_engine_host.cpp)
  atlas.setAtlasSize(1024);
  atlas.setGlyphPx(48);
  check(atlas.loadFontFile(fontPath), std::string("font ") + fontPath);
  atlas.ensureAscii();
  std::vector<unsigned char> fontBytes;
  {
    std::ifstream in(fontPath, std::ios::binary);
    fontBytes.assign(std::istreambuf_iterator<char>(in), {});
  }
  stbtt_fontinfo font;
  if (fontBytes.empty() || !stbtt_InitFont(&font, fontBytes.data(), 0)) {
    check(false, "stb opens the font");
    return 1;
  }

  const Coverage current = [](float v, float g) { return dc::sdfCoverage(v, g); };
  const Coverage legacy = [](float v, float) { return dc::legacySdfCoverage(v); };

  // Thresholds, measured (see the printed table): every glyph's shape matches
  // stb's area raster (corr), its per-pixel error is small (mae), and it keeps
  // at least 60% of the reference's share of partial-coverage pixels.
  constexpr double kMinCorr = 0.93, kMaxMae = 0.06, kMinPartialShare = 0.6;
  // The margin pin: summed over the sweep, the glyphs draw at least this much
  // coverage (in pixel units) outside their ink boxes. Per glyph it depends on
  // where the outline falls in its pixel, and can be 0; a quad cut at the ink
  // box (the pre-ENC-1810 layout, or a dropped GlyphInfo::pad) draws exactly 0.
  constexpr double kMinOutsideInkTotal = 20.0;

  auto runAll = [&](const Coverage& cov, bool report) {
    int bad = 0, aaBad = 0;
    double outsideTotal = 0;
    for (float layoutPx : {11.0f, 13.0f})
      for (float dpr : {1.0f, 2.0f})
        for (const char* text : {"Price", "18:58:30"})
          for (float penFrac : {0.0f, 0.37f}) {
            const float size = layoutPx * dpr;
            for (const GlyphScore& s : scoreRun(atlas, font, text, size, 10.0f + penFrac, cov)) {
              const double share = s.refInked && s.inked
                  ? (double(s.partial) / s.inked) / (double(s.refPartial) / s.refInked) : 0.0;
              const bool shapeOk = s.corr >= kMinCorr && s.mae <= kMaxMae;
              const bool aaOk = share >= kMinPartialShare;
              if (!shapeOk) ++bad;
              if (!aaOk) ++aaBad;
              outsideTotal += s.outsideInk;
              if (report && (!shapeOk || !aaOk || penFrac == 0.0f))
                std::printf("    %4.0fpx dpr%.0f pen+%.2f '%c': corr %.3f mae %.3f partial %2d/%2d"
                            " (ref %2d/%2d, share %.2f) outside-ink %.2f%s\n",
                            layoutPx, dpr, penFrac, s.ch, s.corr, s.mae, s.partial, s.inked,
                            s.refPartial, s.refInked, share, s.outsideInk,
                            shapeOk && aaOk ? "" : "  <-- FAIL");
            }
          }
    if (report) std::printf("    outside-ink coverage, whole sweep: %.2f px\n", outsideTotal);
    return std::make_tuple(bad, aaBad, outsideTotal);
  };

  std::printf("B. \"Price\" and \"18:58:30\" at 11/13 px, DPR 1/2, vs stb's exact-area raster\n");
  const auto mine = runAll(legacyAsMain ? legacy : current, true);
  check(std::get<2>(mine) >= kMinOutsideInkTotal,
        "the glyphs draw their AA ramps past the ink box: " + std::to_string(std::get<2>(mine)) +
            " px of coverage (>= " + std::to_string(kMinOutsideInkTotal) + ")");
  check(std::get<0>(mine) == 0, "every glyph intact (corr >= " + std::to_string(kMinCorr) + ", mae <= " +
                             std::to_string(kMaxMae) + "): " + std::to_string(std::get<0>(mine)) + " failing");
  check(std::get<1>(mine) == 0, "every glyph anti-aliased (partial-pixel share >= " +
                              std::to_string(kMinPartialShare) + " of the reference's): " +
                              std::to_string(std::get<1>(mine)) + " failing");

  if (!legacyAsMain) {
    std::printf("C. negative control: the pre-ENC-1810 smoothstep(0.45, 0.55) band\n");
    const auto old = runAll(legacy, false);
    check(std::get<1>(old) > 0, "the legacy band FAILS the anti-aliasing check (" +
                              std::to_string(std::get<1>(old)) + " glyphs) — the check can fail");
  }

  std::printf(g_fail ? "FAILED (%d)\n" : "PASS\n", g_fail);
  return g_fail ? 1 : 0;
}
