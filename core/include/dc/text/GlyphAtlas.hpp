#pragma once
#include "dc/ids/Id.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace dc {

struct GlyphInfo {
  std::uint32_t codepoint{0};
  // UV in atlas [0..1]
  float u0{0}, v0{0}, u1{0}, v1{0};
  // Metrics in pixels (for layout at font size). w/h/bearing are the INK box
  // (the glyph's rasterized bitmap box), and u0..v1 is that ink box's rect.
  float advance{0};
  float bearingX{0}, bearingY{0};
  float w{0}, h{0};
  // ENC-1810 — SDF margin, in atlas px, held in the atlas cell on every side of
  // the ink rect. The distance field keeps falling off out there, and the AA
  // ramp of an edge lies half outside the ink, so a quad that stops at the ink
  // box cuts that half off (a hard edge). layoutText draws ink + pad; 0 for
  // whitespace and in raw-alpha mode.
  float pad{0};
};

class GlyphAtlas {
public:
  GlyphAtlas();

  // Load a TTF/OTF from memory.
  bool loadFont(const std::uint8_t* data, std::uint32_t len);

  // Load a TTF/OTF from file.
  bool loadFontFile(const std::string& path);

  // ENC-1696 — whether a font has been loaded (a guide waiting for one to draw
  // its labels polls this).
  bool fontLoaded() const { return fontLoaded_; }

  // Ensure glyphs for a set of codepoints are rasterized and packed.
  // Returns true if atlas was modified (needs re-upload).
  bool ensureGlyphs(const std::uint32_t* codepoints, std::uint32_t count);

  // Convenience: ensure ASCII printable (32..126).
  bool ensureAscii();

  // Lookup glyph info. Returns nullptr if not rasterized.
  const GlyphInfo* getGlyph(std::uint32_t codepoint) const;

  // Atlas R8 pixel data.
  const std::uint8_t* atlasData() const { return atlas_.data(); }
  std::uint32_t atlasSize() const { return atlasSize_; }

  // True if atlas pixels changed since last call to clearDirty().
  bool isDirty() const { return dirty_; }
  void clearDirty() { dirty_ = false; }

  // Parameters
  void setGlyphPx(std::uint32_t px) { glyphPx_ = px; }
  std::uint32_t glyphPx() const { return glyphPx_; }
  void setSdfRange(std::uint32_t r) { sdfRange_ = r; }
  std::uint32_t sdfRange() const { return sdfRange_; }
  void setAtlasSize(std::uint32_t s);

  // When false, stores raw rasterized alpha instead of SDF.
  // Gives pixel-perfect text quality at the rasterized size.
  void setUseSdf(bool v) { useSdf_ = v; }
  bool useSdf() const { return useSdf_; }

private:
  std::uint32_t atlasSize_{1024};
  std::uint32_t glyphPx_{48};
  // ENC-1810 — the SDF spread in atlas px: the field is exact Euclidean
  // distance to the outline (stbtt_GetGlyphSDF) out to this far either side of
  // the edge, and each glyph's cell carries this much margin (GlyphInfo::pad).
  // 8 atlas px is 1.8 screen px at 11 px text with the default glyphPx (48):
  // room for the one-pixel AA ramp plus the 2x2-quad derivative neighbourhood
  // the textSDF@1 fragment takes its width from.
  std::uint32_t sdfRange_{8};
  // Empty (fully outside) texels between atlas cells, so bilinear filtering
  // never reads a neighbour's field.
  std::uint32_t pad_{1};
  bool useSdf_{true};

  std::vector<std::uint8_t> atlas_;    // R8 atlas (atlasSize_ x atlasSize_)
  std::vector<std::uint8_t> fontData_; // retained font file bytes
  bool fontLoaded_{false};
  bool dirty_{false};

  std::unordered_map<std::uint32_t, GlyphInfo> glyphs_;

  // Shelf packer state
  struct Shelf {
    std::uint32_t x, y, h;
  };
  std::vector<Shelf> shelves_;

  bool packGlyph(std::uint32_t w, std::uint32_t h,
                 std::uint32_t& outX, std::uint32_t& outY);

};

} // namespace dc
