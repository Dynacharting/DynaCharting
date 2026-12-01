// ENC-1696 — GUIDES: manifest instructions that draw furniture in the layout
// gutters (axes now; legends later), manifest-view-plan SPEC
// specs/2026-11-30-manifest-view-plan/SPEC.md D6 + §2.1 (D8).
//
// WHAT THIS IS
// ------------
// A mark's geometry is data: it is encoded once and moved by transforms. A
// guide's geometry is not — an axis's tick values, their positions and their
// label strings all depend on the domain currently visible in the plot box, the
// plot box itself (surface size, pixel ratio, gutters) and the font. So a guide
// unit does not encode anything at load. Its apply step
//   * reserves the gutter band it needs (ManifestModel::reserveGutter, at load,
//     data-free, so the plot box is known before any row arrives), and
//   * records a GuideEntry whose `generate` step turns the CURRENT view into
//     line segments + text runs.
// The host binding (ManifestSceneBinding) calls `generate` whenever the view can
// have moved (an ingest, a fit change, a resize, a pixel-ratio change, a font
// arriving) and turns the output into lineAA@1 / textSDF@1 draw items. It knows
// nothing about axes: a new guide family is one more unit, never a binding edit
// (D8). Guide geometry is authored in CANVAS clip units (y up) — the plot box
// and the gutter bands are already resolved there — so it carries no transform.
//
// WHERE A VALUE LANDS. `GuideContext::toPane` maps a scale value to PANE-LOCAL
// clip through exactly what a mark's vertex goes through: the scale's own map,
// then the fit transform on a fitted Y scale (ENC-1697), or the view window's
// x transform on the X scale it is in force on (ENC-1698 pan / zoom / follow).
// `PlotBox`/`paneToClip` then take it to canvas clip. `visibleDomain` is the
// inverse over the plot box's pane-local [-1, 1]. So a pan moves every guide
// with no edit to any guide.
#pragma once

#include "dc/encode/Encoding.hpp"  // Rgba
#include "dc/manifest/LayoutBox.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace dc {

class Manifest;

// Which axis of the pane a scale places values along.
enum class GuideDir : std::uint8_t { X = 0, Y = 1 };

// Alignment of a text run's DRAWN BOX (the union of its glyph quads — exactly
// what lands on screen) against its anchor point.
enum class TextAlignH : std::uint8_t { Left, Center, Right };
enum class TextAlignV : std::uint8_t { Top, Middle, Bottom };

// One run of text, anchored at (x, y) in canvas clip units.
struct GuideText {
  std::string text;
  double x{0.0};
  double y{0.0};
  TextAlignH alignH{TextAlignH::Left};
  TextAlignV alignV{TextAlignV::Bottom};
  double fontPx{11.0};  // the run's ascent-to-descent height, in LAYOUT px
};

// One style group: segments drawn through lineAA@1, text through textSDF@1.
struct GuideOutput {
  std::vector<float> segments;  // rect4: x0, y0, x1, y1 per segment (canvas clip)
  Rgba lineColor{0.55f, 0.55f, 0.6f, 1.0f};
  double lineWidthPx{1.0};      // layout px
  std::vector<GuideText> texts;
  Rgba textColor{0.8f, 0.8f, 0.85f, 1.0f};
  // Things the author should know (a label that did not fit its gutter and was
  // dropped, a scale with no domain yet). The binding publishes them.
  std::vector<std::string> warnings;
};

// Measures a run's drawn box (the union of its glyph quads) in canvas clip units
// at `fontPx` (layout px). Returns false when no font is loaded, or the run has
// no drawable glyph — then nothing can be measured or drawn.
using GuideMeasure =
    std::function<bool(const std::string& text, double fontPx, double& width, double& height)>;

struct GuideContext {
  const Manifest& manifest;
  const LayoutPane& layout;
  const PlotBox& box;  // fits == true whenever generate is called
  GuideMeasure measure;
  // Whether a font is loaded at all. False: a guide draws no text and says so
  // (as opposed to a measure failing for one string with no glyph in the font).
  bool fontLoaded{true};
  // ENC-1748 — the clock of the stream column time scale `scaleId` maps
  // (t = baseMs + v * periodMs), from the stream's registered schema: its
  // timeBasis for the x lane, or (ENC-1805) a keyed key's declared encoding.
  // False when no schema giving that column a clock is registered (or this is
  // unset): a time axis over it then draws no ticks rather than raw values.
  std::function<bool(const std::string& scaleId, double& baseMs, double& periodMs)>
      streamTimeBasis;

  // Pane-local clip coordinate of `value` on scale `scaleId` along `dir`.
  // False when the scale is unknown or has no domain yet (a fitted scale before
  // its first fit, an auto-domained scale before its first row).
  bool toPane(const std::string& scaleId, GuideDir dir, double value, double& out) const;
  // The [lo, hi] (lo <= hi) of `scaleId`'s values that the plot box shows along
  // `dir` — the inverse of toPane over pane-local [-1, 1]. False as toPane.
  bool visibleDomain(const std::string& scaleId, GuideDir dir, double& lo, double& hi) const;

  // Pane-local clip -> canvas clip (through the plot box).
  double paneToClipX(double paneX) const;
  double paneToClipY(double paneY) const;
  // Layout px -> canvas clip units.
  double pxX(double px) const { return px * box.clipPerPxX(); }
  double pxY(double px) const { return px * box.clipPerPxY(); }
};

// ENC-1796 — the named warning for a text-drawing guide in a manifest that
// declares no font. Issued at load (a ManifestValidator Warning / a model Note)
// and at every guide redraw (guideWarnings()), following the guide's label.
// `NoFont` is the stable name to match on; the rest is for the author.
inline constexpr const char* kNoFontMessage =
    "NoFont: draws labels, but the manifest declares no font, so its labels and "
    "title are not drawn (declare one: \"font\":{\"type\":\"resource\",\"src\":"
    "\"<ref>\"}, font.resource@1)";

// What a guide unit records in ManifestModel::guides.
struct GuideEntry {
  std::string id;           // the node's id ("" when it has none)
  std::string instruction;  // e.g. "axis.y@1"
  std::string where;        // message label
  // ENC-1796 — the guide draws text (labels, a title), so it needs a font: a
  // manifest holding one and declaring no `font` is warned at load.
  bool drawsText{false};
  std::function<void(const GuideContext& ctx, GuideOutput& out)> generate;
};

}  // namespace dc
