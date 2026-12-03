// ENC-1696 — the `axes` section and the shared axis apply + generate. See
// AxisV1.hpp.
#include "AxisV1.hpp"

#include "dc/manifest/Manifest.hpp"
#include "dc/math/NiceTicks.hpp"
#include "dc/math/NiceTimeTicks.hpp"
#include "dc/math/TimeFormat.hpp"  // chooseTimeFormat: the ENC-1391 label grammar
#include "dc/scale/Scale.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>

namespace dc {
namespace detail {

namespace {

// Furniture metrics, in LAYOUT px (scaled by the pixel ratio at draw time).
constexpr double kTickLenPx = 5.0;
constexpr double kPadPx = 3.0;
constexpr double kLabelGapPx = 4.0;  // min space between two drawn labels
constexpr double kDefaultFontPx = 11.0;
constexpr double kDefaultYSizePx = 64.0;
constexpr int kDefaultTicks = 5;

double lineHeightPx(double fontPx) { return std::ceil(fontPx * 1.3); }

// The x axis's default tick + label band: tick, pad, one label line, pad.
double defaultXSizePx(double fontPx) {
  return kTickLenPx + kPadPx + lineHeightPx(fontPx) + kPadPx;
}

ManifestResult fail(ManifestStatus s, std::string msg) {
  return ManifestResult{s, std::move(msg)};
}

// "#rrggbb" / "#rrggbbaa" — the same form a mark's `color` takes.
bool parseHex(const std::string& s, Rgba& out) {
  if ((s.size() != 7 && s.size() != 9) || s[0] != '#') return false;
  float c[4] = {0.0f, 0.0f, 0.0f, 1.0f};
  const std::size_t n = (s.size() - 1) / 2;  // 3 or 4 bytes
  for (std::size_t k = 0; k < n; ++k) {
    char* end = nullptr;
    const std::string byte = s.substr(1 + 2 * k, 2);
    if (!std::isxdigit(static_cast<unsigned char>(byte[0])) ||
        !std::isxdigit(static_cast<unsigned char>(byte[1])))
      return false;
    const long v = std::strtol(byte.c_str(), &end, 16);
    if (end != byte.c_str() + 2) return false;
    c[k] = static_cast<float>(v) / 255.0f;
  }
  out = Rgba{c[0], c[1], c[2], c[3]};
  return true;
}

bool isYGroup(Channel c) {
  switch (c) {
    case Channel::Y:
    case Channel::Y2:
    case Channel::Open:
    case Channel::High:
    case Channel::Low:
    case Channel::Close:
      return true;
    default:
      return false;
  }
}
bool isXGroup(Channel c) { return c == Channel::X || c == Channel::X2; }

// Fewest decimals that write every multiple of `step` exactly (2.5 -> 1).
int decimalsFor(double step) {
  for (int d = 0; d <= 10; ++d) {
    const double x = step * std::pow(10.0, d);
    if (std::fabs(x - std::round(x)) <= 1e-6 * std::max(1.0, std::fabs(x))) return d;
  }
  return 10;
}

std::string formatNumberTick(double v, int decimals) {
  char buf[64];
  std::snprintf(buf, sizeof buf, "%.*f", decimals, v);
  std::string s = buf;
  // "-0", "-0.00" are zero.
  if (s[0] == '-' && s.find_first_not_of("-0.") == std::string::npos) s.erase(0, 1);
  return s;
}

// f64 epoch-ms -> UTC text. dc::formatTimestamp takes f32 epoch-SECONDS, whose
// ulp at 2026 is 128 s, so it cannot label a minute grid; this keeps f64.
std::string formatEpochMsUtc(double ms, const char* fmt) {
  const auto secs = static_cast<std::time_t>(std::floor(ms / 1000.0));
  std::tm tm{};
#ifdef _WIN32
  gmtime_s(&tm, &secs);
#else
  gmtime_r(&secs, &tm);
#endif
  char buf[64];
  std::strftime(buf, sizeof buf, fmt, &tm);
  return buf;
}

// The time-label format for a step, in chooseTimeFormat's ISO grammar (ENC-1391),
// promoted to a date-time when a sub-day grid crosses a UTC day — the rule
// packages/dc-wasm/src/chart/time.ts applies (`timeLabelStyle`), which closes the
// DC-L-1391 divergence for this emitter: two ticks a day apart never both read
// "09:30".
const char* timeFormatFor(double stepSec, double loMs, double hiMs) {
  constexpr double kDayMs = 86400000.0;
  if (stepSec < 86400.0 && std::floor(loMs / kDayMs) != std::floor(hiMs / kDayMs))
    return stepSec < 60.0 ? "%Y-%m-%d %H:%M:%S" : "%Y-%m-%d %H:%M";
  return chooseTimeFormat(static_cast<float>(stepSec));
}

struct Tick {
  double value;
  std::string label;
};

std::vector<Tick> ticksFor(bool isTime, double lo, double hi, int target) {
  std::vector<Tick> out;
  if (isTime) {
    // TimeScale::ticks picks the step on a RELATIVE span (so NiceTimeTicks' f32
    // never sees an absolute epoch) and generates the values in f64 epoch-ms.
    TimeScale ts(lo, hi, Range{0.0, 1.0});
    const auto ticks = ts.ticks(target);
    const double spanSec = (hi - lo) / 1000.0;
    const double stepSec = static_cast<double>(
        computeNiceTimeTicks(0.0f, static_cast<float>(spanSec), target).stepSeconds);
    const char* fmt = timeFormatFor(stepSec, lo, hi);
    for (const auto& t : ticks) out.push_back({t.value, formatEpochMsUtc(t.value, fmt)});
    return out;
  }
  const TickSet64 t = computeNiceTicks64(lo, hi, target);
  const int d = decimalsFor(t.step);
  for (double v : t.values) out.push_back({v, formatNumberTick(v, d)});
  return out;
}

struct AxisSpec {
  std::string where;
  std::string scaleId;
  GuideDir dir{GuideDir::Y};
  GutterSide side{GutterSide::Left};
  bool isTime{false};
  // ENC-1748: a time scale over this stream's ordinal x lane (bars): ticks are
  // chosen and labelled in t = baseMs + x * periodMs and placed back in bars.
  std::string ordinalStream;
  std::string ordinalKey;  // ENC-1805: a keyed key column ("" for the x lane)
  std::string title;
  double sizePx{0.0};   // the tick + label band
  double fontPx{kDefaultFontPx};
  // ENC-1811: a y title's distance, layout px, from its band's outer edge (the
  // pane edge for the outermost axis). The default is the historical kPadPx.
  double titleInsetPx{kPadPx};
  int ticks{kDefaultTicks};
  Rgba tickColor{0.55f, 0.55f, 0.6f, 1.0f};
  Rgba labelColor{0.8f, 0.8f, 0.85f, 1.0f};
};

// A y title's top band is reserved under this owner. The axes section's
// finalize moves every such band OUTSIDE all axis bands, so a title never sits
// between the plot box and an axis on the same side (a top x axis declared
// after a titled y axis). Bands are therefore looked up by owner, not index.
const char* const kTitleOwnerSuffix = " [title]";

std::size_t bandOf(const LayoutPane& layout, const std::string& owner) {
  for (std::size_t i = 0; i < layout.reservations.size(); ++i)
    if (layout.reservations[i].owner == owner) return i;
  return layout.reservations.size();  // out of range => a zero-area band
}

bool isTitleBand(const GutterReservation& r) {
  const std::string suf = kTitleOwnerSuffix;
  return r.owner.size() >= suf.size() &&
         r.owner.compare(r.owner.size() - suf.size(), suf.size(), suf) == 0;
}

void pushSeg(GuideOutput& o, double x0, double y0, double x1, double y1) {
  o.segments.push_back(static_cast<float>(x0));
  o.segments.push_back(static_cast<float>(y0));
  o.segments.push_back(static_cast<float>(x1));
  o.segments.push_back(static_cast<float>(y1));
}

void generateAxis(const AxisSpec& s, const GuideContext& ctx, GuideOutput& out) {
  out.lineColor = s.tickColor;
  out.textColor = s.labelColor;
  out.lineWidthPx = 1.0;
  const PlotBox& box = ctx.box;
  const ClipRect band = box.band(ctx.layout, bandOf(ctx.layout, s.where));
  const bool vertical = s.dir == GuideDir::Y;
  const bool outward = s.side == GutterSide::Left || s.side == GutterSide::Bottom;
  const double dirSign = outward ? -1.0 : 1.0;  // away from the plot box
  // The edge of this axis's band that faces the plot box.
  const double edge = vertical ? (outward ? band.xMax : band.xMin)
                               : (outward ? band.yMax : band.yMin);

  // Spine, along the plot box.
  if (vertical)
    pushSeg(out, edge, box.plot.yMin, edge, box.plot.yMax);
  else
    pushSeg(out, box.plot.xMin, edge, box.plot.xMax, edge);

  bool fontMissing = !ctx.fontLoaded;
  int dropped = 0;
  int unrenderable = 0;  // a font is loaded but holds none of the label's glyphs
  std::string widest;
  double widestPx = 0.0;

  double lo = 0.0, hi = 0.0;
  double baseMs = 0.0, periodMs = 1.0;  // ENC-1748: the identity unless over bars
  bool haveBasis = true;
  if (!s.ordinalStream.empty()) {
    haveBasis = ctx.streamTimeBasis && ctx.streamTimeBasis(s.scaleId, baseMs, periodMs) &&
                periodMs > 0.0;
    if (!haveBasis) {
      out.warnings.push_back(
          s.where + ": stream '" + s.ordinalStream + "' has no registered schema with " +
          (s.ordinalKey.empty() ? std::string("a timeBasis")
                                : "an event-time key '" + s.ordinalKey + "'") +
          " yet, so no time ticks are drawn");
    }
  }
  if (haveBasis && ctx.visibleDomain(s.scaleId, s.dir, lo, hi)) {
    const double tick = vertical ? ctx.pxX(kTickLenPx) : ctx.pxY(kTickLenPx);
    const double labelAt = vertical ? ctx.pxX(kTickLenPx + kPadPx) : ctx.pxY(kTickLenPx + kPadPx);
    const double limit = vertical ? ctx.pxX(s.sizePx) : ctx.pxY(s.sizePx);  // band depth
    const double gap = vertical ? ctx.pxY(kLabelGapPx) : ctx.pxX(kLabelGapPx);
    bool havePrev = false;
    double prevHi = 0.0;  // the previous drawn label's far extent along the axis
    // Place every tick first, then walk them in ASCENDING clip position: an
    // inverted range (`"height"` = [1, 0]) yields the nice values in descending
    // position, and the overlap thinning below assumes travel in one direction.
    std::vector<std::pair<double, Tick>> placed;
    for (Tick& t : ticksFor(s.isTime, baseMs + lo * periodMs, baseMs + hi * periodMs, s.ticks)) {
      double p = 0.0;
      // Back to the scale's own units (bars, for a stream's ordinal x).
      const double v = (t.value - baseMs) / periodMs;
      if (!ctx.toPane(s.scaleId, s.dir, v, p)) continue;
      if (p < -1.0 - 1e-9 || p > 1.0 + 1e-9) continue;
      placed.emplace_back(vertical ? ctx.paneToClipY(p) : ctx.paneToClipX(p), std::move(t));
    }
    std::sort(placed.begin(), placed.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    for (const auto& [c, t] : placed) {
      if (vertical)
        pushSeg(out, edge, c, edge + dirSign * tick, c);
      else
        pushSeg(out, c, edge, c, edge + dirSign * tick);

      if (fontMissing) continue;
      double w = 0.0, h = 0.0;
      if (!ctx.measure(t.label, s.fontPx, w, h)) {
        ++unrenderable;
        continue;
      }
      // Does it fit the band's depth?
      const double depth = vertical ? w : h;
      if (labelAt + depth > limit + 1e-9) {
        ++dropped;
        const double px = vertical ? w / ctx.pxX(1.0) : h / ctx.pxY(1.0);
        if (px > widestPx) {
          widestPx = px;
          widest = t.label;
        }
        continue;
      }
      GuideText g;
      g.text = t.label;
      g.fontPx = s.fontPx;
      if (vertical) {
        // Centred on the tick, kept inside the plot box's height, so an edge
        // label never runs into a top/bottom band (a y title, an x axis).
        const double half = h * 0.5;
        if (box.plot.yMin + half > box.plot.yMax - half) continue;  // no room at all
        const double y = std::clamp(c, box.plot.yMin + half, box.plot.yMax - half);
        if (havePrev && y - half < prevHi + gap) continue;  // thin: would overlap
        havePrev = true;
        prevHi = y + half;
        g.x = edge + dirSign * labelAt;
        g.y = y;
        g.alignH = outward ? TextAlignH::Right : TextAlignH::Left;
        g.alignV = TextAlignV::Middle;
      } else {
        const double half = w * 0.5;
        if (box.pane.xMin + half > box.pane.xMax - half) continue;  // no room at all
        const double x = std::clamp(c, box.pane.xMin + half, box.pane.xMax - half);
        if (havePrev && x - half < prevHi + gap) continue;
        havePrev = true;
        prevHi = x + half;
        g.x = x;
        g.y = edge + dirSign * labelAt;
        g.alignH = TextAlignH::Center;
        g.alignV = outward ? TextAlignV::Top : TextAlignV::Bottom;
      }
      out.texts.push_back(std::move(g));
    }
  }

  if (!s.title.empty() && !fontMissing) {
    double w = 0.0, h = 0.0;
    if (!ctx.measure(s.title, s.fontPx, w, h)) {
      ++unrenderable;
    } else {
      GuideText g;
      g.text = s.title;
      g.fontPx = s.fontPx;
      if (vertical) {
        // Its own band of the top gutter, over the axis.
        const ClipRect tb = box.band(ctx.layout, bandOf(ctx.layout, s.where + kTitleOwnerSuffix));
        g.y = (tb.yMin + tb.yMax) * 0.5;
        g.alignV = TextAlignV::Middle;
        if (outward) {
          g.x = std::min(band.xMin + ctx.pxX(s.titleInsetPx), box.pane.xMax - w);
          g.alignH = TextAlignH::Left;
        } else {
          g.x = std::max(band.xMax - ctx.pxX(s.titleInsetPx), box.pane.xMin + w);
          g.alignH = TextAlignH::Right;
        }
      } else {
        // Under (or over) the labels, centred on the plot box.
        const double half = std::min(w * 0.5, (box.pane.xMax - box.pane.xMin) * 0.5);
        g.x = std::clamp((box.plot.xMin + box.plot.xMax) * 0.5, box.pane.xMin + half,
                         box.pane.xMax - half);
        g.y = edge + dirSign * ctx.pxY(s.sizePx);
        g.alignH = TextAlignH::Center;
        g.alignV = outward ? TextAlignV::Top : TextAlignV::Bottom;
      }
      out.texts.push_back(std::move(g));
    }
  }

  if (fontMissing) {
    out.texts.clear();
    // ENC-1796: say which of the two states this is — the manifest declares no
    // font (an authoring error), or it declares one the host has not loaded yet.
    const auto& font = ctx.manifest.model().font;
    if (font.declared) {
      out.warnings.push_back(s.where + ": no font is loaded yet, so its labels and title are "
                                       "not drawn (the host has not resolved the manifest's "
                                       "font '" + font.src + "')");
    } else {
      out.warnings.push_back(s.where + ": " + kNoFontMessage);
    }
  }
  if (unrenderable > 0) {
    out.warnings.push_back(s.where + ": " + std::to_string(unrenderable) +
                           " label(s)/title have no glyph in the loaded font and are not drawn");
  }
  if (dropped > 0) {
    char px[32];
    std::snprintf(px, sizeof px, "%.0f", std::ceil(widestPx));
    char sz[32];
    std::snprintf(sz, sizeof sz, "%g", s.sizePx);
    out.warnings.push_back(s.where + ": " + std::to_string(dropped) +
                           " tick label(s) did not fit its " + sz +
                           "px gutter and were not drawn (widest '" + widest + "', " + px +
                           "px); raise its `size`");
  }
}

double numberParam(const rapidjson::Value& v, const char* key, double dflt) {
  auto it = v.FindMember(key);
  return it == v.MemberEnd() ? dflt : it->value.GetDouble();
}

ParamSpec rangedNumber(const char* name, double lo, double hi, const char* doc) {
  ParamSpec p = ParamSpec::of(name, kParamNumber, doc);
  p.ranged = true;
  p.minValue = lo;
  p.maxValue = hi;
  return p;
}

}  // namespace

void registerAxesSection(InstructionRegistry& r) {
  SectionDef axes;
  axes.key = "axes";
  axes.shape = SectionShape::List;
  axes.category = InstructionCategory::Guide;
  axes.prefix = "axis";
  axes.required = false;
  axes.order = 60;
  // Title bands go outside every axis band (see kTitleOwnerSuffix).
  axes.finalize = [](ManifestModel& m) -> ManifestResult {
    auto& rs = m.layout.reservations;
    std::stable_partition(rs.begin(), rs.end(),
                          [](const GutterReservation& r) { return !isTitleBand(r); });
    return {};
  };
  axes.doc =
      "Axes (optional, D6): each reserves a gutter band in the pane's layout box "
      "and draws a spine, ticks, labels and an optional title there. No axes: "
      "zero gutters, and the plot box is the pane.";
  std::string err;
  if (!r.addSection(std::move(axes), &err)) {
    std::fprintf(stderr, "dc: axes section registration failed: %s\n", err.c_str());
    std::abort();
  }
}

void registerAxisUnit(InstructionRegistry& r, GuideDir dir) {
  const bool y = dir == GuideDir::Y;
  InstructionDef d;
  d.name = y ? "axis.y" : "axis.x";
  d.major = 1;
  d.category = InstructionCategory::Guide;
  ParamSpec ticks = ParamSpec::of("ticks", kParamNumber,
                                  "Target tick count (a hint; ticks land on nice "
                                  "values). Default 5.");
  ticks.intIn(1, 50);
  ParamSpec title = ParamSpec::of("title", kParamString,
                                  y ? "Axis title, printable ASCII. Drawn horizontally in its own band of "
                                      "the TOP gutter, over the axis (text is never "
                                      "rotated)."
                                    : "Axis title, printable ASCII, centred under (or over) "
                                      "the labels.");
  title.nonEmpty = true;
  ParamSpec id = ParamSpec::of("id", kParamString, "Optional node id.");
  id.nonEmpty = true;
  d.params = {
      id,
      ParamSpec::of("scale", kParamString,
                    y ? "The Y scale (scale.linear or scale.time) it labels: one some "
                        "mark binds on a y channel. A fitted scale's axis follows its fit."
                      : "The X scale (scale.linear or scale.time) it labels: one some "
                        "mark binds on x / x2. scale.time gives time ticks.")
          .reqId(),
      ParamSpec::of("side", kParamString,
                    y ? "`left` (default) or `right`." : "`bottom` (default) or `top`.")
          .oneOf(y ? std::vector<std::string>{"left", "right"}
                   : std::vector<std::string>{"bottom", "top"}),
      title,
      rangedNumber("size", 1, 2000,
                   y ? "Gutter width for ticks + labels, layout px. Default 64; a label "
                       "wider than this is not drawn and is reported."
                     : "Gutter height for ticks + labels, layout px. Default tick + "
                       "one label line (19 at fontPx 11). A title adds its own line."),
      rangedNumber("fontPx", 4, 200, "Label and title height, layout px. Default 11."),
      ticks,
      ParamSpec::of("tickColor", kParamString, "Spine + tick colour, \"#rrggbb[aa]\"."),
      ParamSpec::of("labelColor", kParamString, "Label + title colour, \"#rrggbb[aa]\"."),
  };
  if (y) {
    // ENC-1811: keep the title off the pane (canvas) edge without moving the
    // plot box: it shifts the title inside its own top band, reserves nothing.
    d.params.push_back(rangedNumber(
        "titleInset", 0, 2000,
        "Distance from the title to the outer edge of this axis's band (the pane "
        "edge for the outermost axis), layout px, measured along the axis's side: "
        "from the left edge for `left`, the right edge for `right`. Default 3. "
        "Moves only the title; the gutters and the plot box are unchanged. The "
        "title is still kept inside the pane."));
  }
  d.references = {{"scale", InstructionCategory::Scale}};
  d.doc =
      y ? "An optional vertical axis for one Y scale: a spine along the plot box's "
          "left (or right) edge, a tick and label per nice value of the domain the "
          "plot box shows (through the scale and its fit, so it follows the fit), "
          "and an optional title. It reserves its gutter in the pane's layout box, "
          "so it needs layout.pane@1; with no axis the gutter is zero. Numeric "
          "ticks for scale.linear, time ticks for scale.time (the scale type "
          "decides; a column's `role` is not read). Sizes are layout px and scale "
          "with the pixel ratio."
        : "An optional horizontal axis for one X scale: a spine along the plot box's "
          "bottom (or top) edge, a tick and label per nice value of the visible "
          "domain, and an optional title under the labels. It reserves its gutter "
          "in the pane's layout box, so it needs layout.pane@1. scale.time gives "
          "time ticks labelled in the ISO grammar (date-time when the view crosses "
          "a UTC day); scale.linear gives numeric ticks. Labels that would overlap "
          "are thinned. Sizes are layout px and scale with the pixel ratio.";
  d.example =
      y ? R"JSON({"version":"dc-manifest/1","id":"ex-axis-y",
"data":{"sources":[{"id":"d","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"layout":{"type":"pane"},
"scales":[{"id":"sx","type":"linear","domain":[0,1],"range":[-1,1]},
  {"id":"sy","type":"linear","range":[-1,1]}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"y"}}}],
"fit":[{"type":"lifetime","scale":"sy"}],
"axes":[{"type":"y","scale":"sy","title":"Price"}]})JSON"
        : R"JSON({"version":"dc-manifest/1","id":"ex-axis-x",
"data":{"sources":[{"id":"d","columns":{"t":{"dtype":"timestamp"},"y":{"dtype":"f32"}}}]},
"layout":{"type":"pane"},
"scales":[{"id":"xt","type":"time","domainFrom":{"data":"d","field":"t"},"range":[-1,1]},
  {"id":"sy","type":"linear","range":[-1,1]}],
"marks":[{"id":"l","type":"line","from":"d",
  "encoding":{"x":{"scale":"xt","field":"t"},"y":{"scale":"sy","field":"y"}}}],
"fit":[{"type":"lifetime","scale":"sy"}],
"axes":[{"type":"x","scale":"xt","title":"Time (UTC)"}]})JSON";

  d.apply = [dir, y](const InstructionNode& node, ManifestModel& m) -> ManifestResult {
    const auto& v = node.json;
    AxisSpec s;
    s.where = node.where;
    s.dir = dir;
    s.scaleId = v["scale"].GetString();
    const ManifestModel::ScaleEntry* e = m.scaleEntry(s.scaleId);
    if (!e) {
      return fail(ManifestStatus::DanglingRef, node.where + ": scale '" + s.scaleId +
                                                   "' does not resolve to a declared scale");
    }
    if (e->type != ScaleType::Linear && e->type != ScaleType::Time) {
      return fail(ManifestStatus::BadParam,
                  node.where + ": scale '" + s.scaleId + "' is " + e->instruction +
                      "; an axis labels scale.linear or scale.time (categorical scales "
                      "have no ingest path yet, LIMITATIONS.md DC-L-1693)");
    }
    s.isTime = e->type == ScaleType::Time;
    s.ordinalStream = s.isTime ? e->ordinalStream : std::string();  // ENC-1748
    s.ordinalKey = s.isTime ? e->ordinalKey : std::string();        // ENC-1805
    // The scale must place marks in this axis's direction.
    bool placesHere = false;
    for (const auto& md : m.marks)
      for (const auto& cd : md.channels)
        if (!cd.isConstant && cd.scaleId == s.scaleId &&
            (y ? isYGroup(cd.channel) : isXGroup(cd.channel)))
          placesHere = true;
    if (!placesHere) {
      return fail(ManifestStatus::BadParam,
                  node.where + ": scale '" + s.scaleId + "' is bound on no " +
                      (y ? "y channel (y, y2, open/high/low/close)" : "x channel (x, x2)") +
                      " of any mark, so there is nothing for " + node.def.key() +
                      " to label");
    }

    auto sideIt = v.FindMember("side");
    const std::string side =
        sideIt != v.MemberEnd() ? sideIt->value.GetString() : (y ? "left" : "bottom");
    s.side = side == "left"    ? GutterSide::Left
             : side == "right" ? GutterSide::Right
             : side == "top"   ? GutterSide::Top
                               : GutterSide::Bottom;
    auto titleIt = v.FindMember("title");
    if (titleIt != v.MemberEnd()) {
      s.title = titleIt->value.GetString();
      // The glyph path lays text out byte by byte (TextLayout.hpp), so a UTF-8
      // title would draw as mojibake. Refuse it by name rather than draw it wrong.
      for (unsigned char c : s.title) {
        if (c < 0x20 || c > 0x7e) {
          return fail(ManifestStatus::BadParam,
                      node.where + ": param 'title' must be printable ASCII (the glyph "
                                   "layout is byte-wise; LIMITATIONS.md DC-L-1696)");
        }
      }
    }
    s.fontPx = numberParam(v, "fontPx", kDefaultFontPx);
    s.sizePx = numberParam(v, "size", y ? kDefaultYSizePx : defaultXSizePx(s.fontPx));
    s.titleInsetPx = numberParam(v, "titleInset", kPadPx);
    s.ticks = static_cast<int>(numberParam(v, "ticks", kDefaultTicks));
    for (const char* key : {"tickColor", "labelColor"}) {
      auto it = v.FindMember(key);
      if (it == v.MemberEnd()) continue;
      Rgba c;
      if (!parseHex(it->value.GetString(), c)) {
        return fail(ManifestStatus::BadParam,
                    node.where + ": param '" + key + "' must be \"#rrggbb\" or \"#rrggbbaa\"");
      }
      (std::string(key) == "tickColor" ? s.tickColor : s.labelColor) = c;
    }

    // Reserve the band (D6). An x title shares the axis's band; a y title takes
    // its own band of the top gutter.
    double px = s.sizePx;
    if (!y && !s.title.empty()) px += lineHeightPx(s.fontPx) + kPadPx;
    if (ManifestResult rr = m.reserveGutter(s.side, px, node.where); !rr.ok()) return rr;
    if (y && !s.title.empty()) {
      if (ManifestResult rr = m.reserveGutter(GutterSide::Top, lineHeightPx(s.fontPx) + kPadPx,
                                              node.where + kTitleOwnerSuffix);
          !rr.ok())
        return rr;
    }

    GuideEntry g;
    auto idIt = v.FindMember("id");
    if (idIt != v.MemberEnd()) g.id = idIt->value.GetString();
    g.instruction = node.def.key();
    g.where = node.where;
    g.drawsText = true;  // tick labels always; a title when given
    g.generate = [s](const GuideContext& ctx, GuideOutput& out) { generateAxis(s, ctx, out); };
    m.guides.push_back(std::move(g));
    return {};
  };
  mustAdd(r, std::move(d));
}

}  // namespace detail
}  // namespace dc
