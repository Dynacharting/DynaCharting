#include "dc/text/GlyphAtlas.hpp"

#include <cstdio>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <fstream>

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

namespace dc {

GlyphAtlas::GlyphAtlas() {
  setAtlasSize(atlasSize_);
}

void GlyphAtlas::setAtlasSize(std::uint32_t s) {
  atlasSize_ = s;
  atlas_.assign(static_cast<std::size_t>(s) * s, 0);
  shelves_.clear();
  shelves_.push_back({1, 1, 0});
  glyphs_.clear();
  dirty_ = true;
}

namespace {

std::uint32_t be32(const std::uint8_t* p) {
  return (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16) |
         (std::uint32_t(p[2]) << 8) | std::uint32_t(p[3]);
}

std::uint32_t be16(const std::uint8_t* p) { return (std::uint32_t(p[0]) << 8) | p[1]; }

// ENC-1796 — are these bytes a single font stb_truetype can open? Before this,
// loadFont took ANY bytes and reported success, the parse failed later inside
// ensureGlyphs, and text silently drew nothing.
//
// stb_truetype reads without lengths, so the structures stbtt_InitFont and the
// cmap / hmtx / loca lookups read are bounds-checked here first: the table
// directory, every table record, and the minimum sizes of head, hhea, maxp,
// hmtx, loca and cmap (with its encoding records). THIS IS NOT A HARDENED
// PARSER: per-glyph data (glyf outlines, CFF charstrings, cmap subtable bodies)
// is still read unchecked by stb_truetype, so a deliberately malformed font can
// read out of bounds. Serve fonts you trust (LIMITATIONS.md DC-L-1796).
//
// A collection (`ttcf`) is refused: ensureGlyphs opens face 0 at offset 0.
struct Table {
  std::uint64_t off{0}, len{0};
  bool present{false};
};

bool isParseableFont(const std::uint8_t* data, std::size_t len) {
  if (!data || len < 12) return false;
  const std::uint32_t tag = be32(data);
  if (tag != 0x00010000u && std::memcmp(data, "true", 4) != 0 &&
      std::memcmp(data, "OTTO", 4) != 0 && std::memcmp(data, "typ1", 4) != 0 &&
      std::memcmp(data, "1\0\0\0", 4) != 0)
    return false;  // includes `ttcf`
  const std::size_t numTables = be16(data + 4);
  if (numTables == 0 || (len - 12) / 16 < numTables) return false;
  Table head, hhea, maxp, hmtx, loca, glyf, cmap, cff;
  for (std::size_t i = 0; i < numTables; ++i) {
    const std::uint8_t* rec = data + 12 + 16 * i;
    Table t{be32(rec + 8), be32(rec + 12), true};
    if (t.off + t.len > len) return false;
    if (std::memcmp(rec, "head", 4) == 0) head = t;
    else if (std::memcmp(rec, "hhea", 4) == 0) hhea = t;
    else if (std::memcmp(rec, "maxp", 4) == 0) maxp = t;
    else if (std::memcmp(rec, "hmtx", 4) == 0) hmtx = t;
    else if (std::memcmp(rec, "loca", 4) == 0) loca = t;
    else if (std::memcmp(rec, "glyf", 4) == 0) glyf = t;
    else if (std::memcmp(rec, "cmap", 4) == 0) cmap = t;
    else if (std::memcmp(rec, "CFF ", 4) == 0) cff = t;
  }
  if (!head.present || head.len < 54) return false;
  if (!hhea.present || hhea.len < 36) return false;
  if (!maxp.present || maxp.len < 6) return false;
  if (!cmap.present || cmap.len < 4) return false;
  const std::uint64_t numGlyphs = be16(data + maxp.off + 4);
  const std::uint64_t numLongHor = be16(data + hhea.off + 34);
  if (!hmtx.present || numLongHor == 0 || hmtx.len < 4 * numLongHor) return false;
  // cmap: every encoding record, and the subtable header it points at.
  const std::uint64_t nSub = be16(data + cmap.off + 2);
  if (cmap.len < 4 + 8 * nSub) return false;
  for (std::uint64_t i = 0; i < nSub; ++i) {
    const std::uint64_t sub = be32(data + cmap.off + 4 + 8 * i + 4);
    if (sub + 4 > cmap.len) return false;
  }
  if (glyf.present) {  // TrueType outlines: loca must cover every glyph
    const bool shortLoca = be16(data + head.off + 50) == 0;
    if (!loca.present || loca.len < (numGlyphs + 1) * (shortLoca ? 2u : 4u)) return false;
  } else if (!cff.present) {
    return false;  // neither outline format
  }
  stbtt_fontinfo info;
  return stbtt_InitFont(&info, data, 0) != 0;
}

}  // namespace

bool GlyphAtlas::loadFont(const std::uint8_t* data, std::uint32_t len) {
  // A font that cannot be parsed is refused, and the font already held (if
  // any) is kept — never swapped for bytes that would draw nothing.
  if (!isParseableFont(data, len)) return false;
  fontData_.assign(data, data + len);
  fontLoaded_ = true;
  return true;
}

bool GlyphAtlas::loadFontFile(const std::string& path) {
  std::ifstream f(path, std::ios::binary | std::ios::ate);
  if (!f) return false;
  auto sz = f.tellg();
  if (sz <= 0) return false;
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(sz));
  f.seekg(0);
  f.read(reinterpret_cast<char*>(bytes.data()), sz);
  if (!f) return false;
  return loadFont(bytes.data(), static_cast<std::uint32_t>(bytes.size()));
}

bool GlyphAtlas::ensureAscii() {
  std::vector<std::uint32_t> cp;
  for (std::uint32_t c = 32; c <= 126; c++) cp.push_back(c);
  return ensureGlyphs(cp.data(), static_cast<std::uint32_t>(cp.size()));
}

bool GlyphAtlas::ensureGlyphs(const std::uint32_t* codepoints, std::uint32_t count) {
  if (!fontLoaded_) return false;

  stbtt_fontinfo font;
  if (!stbtt_InitFont(&font, fontData_.data(), 0)) {
    std::fprintf(stderr, "GlyphAtlas: stbtt_InitFont failed\n");
    return false;
  }

  float scale = stbtt_ScaleForPixelHeight(&font, static_cast<float>(glyphPx_));
  bool modified = false;

  for (std::uint32_t i = 0; i < count; i++) {
    std::uint32_t cp = codepoints[i];
    if (glyphs_.find(cp) != glyphs_.end()) continue;

    int glyphIdx = stbtt_FindGlyphIndex(&font, static_cast<int>(cp));

    // Get metrics
    int advW = 0, lsb = 0;
    stbtt_GetGlyphHMetrics(&font, glyphIdx, &advW, &lsb);

    int ix0, iy0, ix1, iy1;
    stbtt_GetGlyphBitmapBox(&font, glyphIdx, scale, scale, &ix0, &iy0, &ix1, &iy1);

    int gw = ix1 - ix0;
    int gh = iy1 - iy0;

    if (gw <= 0 || gh <= 0) {
      // Whitespace glyph — no bitmap, just metrics
      GlyphInfo info;
      info.codepoint = cp;
      info.advance = static_cast<float>(advW) * scale;
      info.bearingX = static_cast<float>(ix0);
      info.bearingY = static_cast<float>(-iy0);
      info.w = 0;
      info.h = 0;
      glyphs_[cp] = info;
      continue;
    }

    // ENC-1810 — the atlas cell is the ink box plus `margin` texels of field on
    // every side. SDF mode stores stb_truetype's exact Euclidean distance to the
    // outline (stbtt_GetGlyphSDF) in the encoding dc/text/SdfCoverage.hpp
    // defines: 128 on the edge, 127/kSdfSpreadTexels per texel, inside higher. It replaced a chamfer transform of the THRESHOLDED
    // bitmap, which put every edge on a pixel boundary (no 0 distance anywhere,
    // a stair-stepped field) and computed nothing outside the ink box, so the
    // quad clipped the outer half of each edge's AA ramp.
    const std::uint32_t margin = useSdf_ ? kSdfSpreadTexels : 0;
    const std::uint32_t cellW = static_cast<std::uint32_t>(gw) + 2 * margin;
    const std::uint32_t cellH = static_cast<std::uint32_t>(gh) + 2 * margin;
    std::vector<std::uint8_t> cell(static_cast<std::size_t>(cellW) * cellH, 0);
    if (useSdf_) {
      int sw = 0, sh = 0, sx = 0, sy = 0;
      unsigned char* sdf = stbtt_GetGlyphSDF(
          &font, scale, glyphIdx, static_cast<int>(margin), 128,
          127.0f / static_cast<float>(kSdfSpreadTexels), &sw, &sh, &sx, &sy);
      // Same box as GetGlyphBitmapBox grown by `margin` (stb derives both from
      // GetGlyphBitmapBoxSubpixel with no shift), so the ink rect sits exactly
      // `margin` in. Refuse anything else rather than draw a shifted glyph.
      if (!sdf || sw != static_cast<int>(cellW) || sh != static_cast<int>(cellH) ||
          sx != ix0 - static_cast<int>(margin) || sy != iy0 - static_cast<int>(margin)) {
        std::fprintf(stderr, "GlyphAtlas: SDF box mismatch (cp=%u)\n", cp);
        if (sdf) stbtt_FreeSDF(sdf, nullptr);
        continue;
      }
      std::memcpy(cell.data(), sdf, cell.size());
      stbtt_FreeSDF(sdf, nullptr);
    } else {
      // Raw rasterized alpha (pixel-perfect at glyphPx only).
      stbtt_MakeGlyphBitmap(&font, cell.data(), gw, gh, gw, scale, scale, glyphIdx);
    }

    // Pack into atlas: the cell plus pad_ empty texels around it.
    std::uint32_t ax, ay;
    if (!packGlyph(cellW + pad_ * 2, cellH + pad_ * 2, ax, ay)) {
      std::fprintf(stderr, "GlyphAtlas: atlas full (cp=%u)\n", cp);
      continue;
    }

    // Copy the cell into the atlas at (ax+pad, ay+pad)
    for (std::uint32_t row = 0; row < cellH; row++) {
      std::uint32_t dstY = ay + pad_ + row;
      std::uint32_t dstX = ax + pad_;
      std::memcpy(&atlas_[dstY * atlasSize_ + dstX], &cell[row * cellW], cellW);
    }

    // UVs are the INK rect (cell minus margin); layoutText widens the quad and
    // the UVs by GlyphInfo::pad together, so callers that place quads from
    // w/h/bearing themselves still sample the right glyph.
    const std::uint32_t inkX = ax + pad_ + margin;
    const std::uint32_t inkY = ay + pad_ + margin;
    float invAtlas = 1.0f / static_cast<float>(atlasSize_);
    GlyphInfo info;
    info.codepoint = cp;
    info.u0 = static_cast<float>(inkX) * invAtlas;
    info.u1 = static_cast<float>(inkX + gw) * invAtlas;
    // V coordinates: OpenGL row 0 = bottom (V=0), but our atlas row 0 = top.
    // Swap so v0 = bottom of glyph (larger atlas row → larger V) and
    // v1 = top of glyph (smaller atlas row → smaller V).
    // The shader maps uv.y 0→1 (bottom→top of quad) to v0→v1, giving
    // correct orientation.
    info.v0 = static_cast<float>(inkY + gh) * invAtlas;
    info.v1 = static_cast<float>(inkY) * invAtlas;
    info.advance = static_cast<float>(advW) * scale;
    info.bearingX = static_cast<float>(ix0);
    info.bearingY = static_cast<float>(-iy0);
    info.w = static_cast<float>(gw);
    info.h = static_cast<float>(gh);
    info.pad = static_cast<float>(margin);
    glyphs_[cp] = info;
    modified = true;
  }

  if (modified) dirty_ = true;
  return modified;
}

const GlyphInfo* GlyphAtlas::getGlyph(std::uint32_t codepoint) const {
  auto it = glyphs_.find(codepoint);
  return it == glyphs_.end() ? nullptr : &it->second;
}

bool GlyphAtlas::packGlyph(std::uint32_t w, std::uint32_t h,
                            std::uint32_t& outX, std::uint32_t& outY) {
  for (auto& shelf : shelves_) {
    if (shelf.x + w <= atlasSize_ - 1 && shelf.y + h <= atlasSize_ - 1) {
      if (shelf.h == 0) shelf.h = h;
      if (h <= shelf.h) {
        outX = shelf.x;
        outY = shelf.y;
        shelf.x += w;
        return true;
      }
    }
  }

  // New shelf
  auto& last = shelves_.back();
  std::uint32_t ny = last.y + last.h;
  if (ny + h > atlasSize_ - 1) return false;

  outX = 1;
  outY = ny;
  shelves_.push_back({1 + w, ny, h});
  return true;
}

} // namespace dc
