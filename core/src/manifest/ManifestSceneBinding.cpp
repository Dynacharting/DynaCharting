// ENC-1693 — the manifest layer wired into a host Scene. See ManifestSceneBinding.hpp.
#include "dc/manifest/ManifestSceneBinding.hpp"

#include "dc/commands/CommandProcessor.hpp"
#include "dc/manifest/Instruction.hpp"
#include "dc/render/CpuBufferStore.hpp"
#include "dc/scene/Geometry.hpp"
#include "dc/scene/Scene.hpp"
#include "dc/text/GlyphAtlas.hpp"
#include "dc/text/TextLayout.hpp"

#include <rapidjson/document.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <set>
#include <unordered_set>

namespace dc {

namespace {

ManifestResult fail(ManifestStatus s, std::string msg) {
  return ManifestResult{s, std::move(msg)};
}

const char* dtypeName(DType d) {
  switch (d) {
    case DType::F32: return "f32";
    case DType::I32: return "i32";
    case DType::Cat: return "cat";
    case DType::Timestamp: return "timestamp";
    case DType::List: return "list";
  }
  return "?";
}

std::size_t dtypeWidth(DType d) {
  return d == DType::Timestamp ? 8u : 4u;
}

// ENC-1813 — a compiled mark's pixel-sized style fields are LAYOUT px; the
// renderer reads them as DEVICE px. Copy them off the compiled draw item scaled
// by the pixel ratio, so a data mark keeps its physical size on a high-DPI
// surface exactly as the guides do (ENC-1696). x1.0 is exact, so ratio 1 writes
// the compiled values unchanged.
void applyPixelStyle(DrawItem& live, const DrawItem& compiled, double ratio) {
  const auto px = [ratio](float v) { return static_cast<float>(v * ratio); };
  live.lineWidth = px(compiled.lineWidth);
  live.dashLength = px(compiled.dashLength);
  live.gapLength = px(compiled.gapLength);
  live.cornerRadius = px(compiled.cornerRadius);
  live.pointSize = px(compiled.pointSize);
  // ENC-1815: and the pixel sizes that are not fields (the candle wick, a
  // per-row point size) — the backends multiply those by it.
  live.pxScale = px(compiled.pxScale);
}

// A float for a JSON command, round-trippable (std::to_string keeps 6 decimals,
// which would move a gutter edge by up to half a micro-clip-unit).
std::string num(double v) {
  char buf[32];
  std::snprintf(buf, sizeof buf, "%.9g", v);
  return buf;
}

template <typename T>
void appendRaw(std::vector<std::uint8_t>& out, T v) {
  const std::size_t at = out.size();
  out.resize(at + sizeof(T));
  std::memcpy(out.data() + at, &v, sizeof(T));
}

// ===== ENC-1785 — a keyed source's discovered space, in compact steps =======
// The steps a key column can hold exactly: keyColumnValue refuses |n| > 2^24.
// Discovered space and requests are clamped to [-kStepLimit, kStepLimit + 1).
constexpr std::int64_t kStepLimit = std::int64_t{1} << 24;

// The value of step n of `k` (its compact form): EXACTLY the record decode.
StreamKey::Scalar stepValue(const StreamKey& k, std::int64_t n) {
  StreamKey::Scalar s;
  const auto n32 = static_cast<std::int32_t>(n);  // |n| <= 2^24 + 2 here
  if (k.dtype == StreamKey::Dtype::Int64)
    s.i = decodeCompactInt64(n32, k.compactBase.i, k.compactStep.i);
  else
    s.f = decodeCompactFloat64(n32, k.compactBase.f, k.compactStep.f);
  return s;
}

bool scalarLess(StreamKey::Dtype d, const StreamKey::Scalar& a, const StreamKey::Scalar& b) {
  return d == StreamKey::Dtype::Int64 ? a.i < b.i : a.f < b.f;
}

// The REQUESTABLE steps of `k`, half-open [v0, v1): within |n| <= kStepLimit, and
// where value(n) is a real point on the key's line — for INT64, base + n * step
// does not wrap (the decode wraps silently, DC-L-1783, which would make value(n)
// non-monotone and a request's lo > hi); for FLOAT64, it is finite (an infinite
// bound is not JSON and not a key). Step 0 is always valid (value = base).
// Review finding, ENC-1785: an ns hourly grid wraps int64 near step 2.07e6.
void validSteps(const StreamKey& k, std::int64_t& v0, std::int64_t& v1) {
  const std::int64_t L = kStepLimit;
  if (k.dtype == StreamKey::Dtype::Int64) {
    using W = __int128;
    const W base = k.compactBase.i, step = k.compactStep.i;  // step > 0 (validated)
    const W hiRoom = W(std::numeric_limits<std::int64_t>::max()) - base;  // >= 0
    const W loRoom = W(std::numeric_limits<std::int64_t>::min()) - base;  // <= 0
    const W nMax = hiRoom / step;                    // floor (hiRoom >= 0)
    const W nMin = -((-loRoom) / step);              // ceil  (loRoom <= 0)
    v0 = static_cast<std::int64_t>(std::max<W>(nMin, -L));
    v1 = static_cast<std::int64_t>(std::min<W>(nMax, L)) + 1;
    return;
  }
  auto finite = [&](std::int64_t n) { return std::isfinite(stepValue(k, n).f); };
  std::int64_t a = -L, b = 0;  // first finite step in [-L, 0]
  if (!finite(a)) {
    while (b - a > 1) {
      const std::int64_t m = a + (b - a) / 2;
      (finite(m) ? b : a) = m;
    }
    v0 = b;
  } else {
    v0 = a;
  }
  a = 0;
  b = L;  // last finite step in [0, L]
  if (!finite(b)) {
    while (b - a > 1) {
      const std::int64_t m = a + (b - a) / 2;
      (finite(m) ? a : b) = m;
    }
    v1 = a + 1;
  } else {
    v1 = b + 1;
  }
}

// The steps n with lo <= value(n) <= hi, as the half-open [n0, n1), within the
// requestable steps (validSteps; empty when n1 <= n0). Over those, value(n) is
// non-decreasing in n (an exact int64 product, or two rounded IEEE operations,
// each monotone), so each edge is the first step on its side. value() is never
// evaluated outside them.
void rangeSteps(const StreamKey& k, const StreamKey::Scalar& lo, const StreamKey::Scalar& hi,
                std::int64_t& n0, std::int64_t& n1) {
  std::int64_t V0, V1;
  validSteps(k, V0, V1);
  auto clampTo = [&](double a, std::int64_t lo_, std::int64_t hi_) {
    if (!(a > static_cast<double>(lo_))) return lo_;  // also NaN
    if (a > static_cast<double>(hi_)) return hi_;
    return static_cast<std::int64_t>(a);
  };
  double a, b;
  if (k.dtype == StreamKey::Dtype::Int64) {
    // A first guess in double; the walks below make it exact.
    a = std::ceil((static_cast<double>(lo.i) - static_cast<double>(k.compactBase.i)) /
                  static_cast<double>(k.compactStep.i));
    b = std::floor((static_cast<double>(hi.i) - static_cast<double>(k.compactBase.i)) /
                   static_cast<double>(k.compactStep.i));
  } else {
    a = std::ceil((lo.f - k.compactBase.f) / k.compactStep.f);
    b = std::floor((hi.f - k.compactBase.f) / k.compactStep.f);
  }
  const StreamKey::Dtype d = k.dtype;
  // n0: the first n in [V0, V1) with value(n) >= lo (V1 when none).
  std::int64_t n = clampTo(a, V0, V1);
  while (n > V0 && !scalarLess(d, stepValue(k, n - 1), lo)) --n;
  while (n < V1 && scalarLess(d, stepValue(k, n), lo)) ++n;
  n0 = n;
  // n1 - 1: the last n in [V0, V1) with value(n) <= hi (V0 - 1 when none).
  std::int64_t m = clampTo(b, V0 - 1, V1 - 1);
  while (m < V1 - 1 && !scalarLess(d, hi, stepValue(k, m + 1))) ++m;
  while (m >= V0 && scalarLess(d, hi, stepValue(k, m))) --m;
  n1 = m + 1;
}

// ===== ENC-1786 — discover.start@1's starting range, as discover-axis steps ===
// One bound, as the manifest wrote it, in the units of `key` (nullptr: the
// [x][fields] layout's bar ordinal, a number). An INT64 key takes an integer
// literal (held exactly by the unit) or a decimal string; a number written with
// a fraction or an exponent only when it is integral and exact (|v| < 2^53). A
// FLOAT64 key and a bar ordinal take a number. Never converted by guessing.
struct StartBoundIn {
  bool isText;
  bool isInt;
  double num;
  std::int64_t i;
  const std::string& text;
};
bool startBound(const StreamKey* key, const StartBoundIn& b, StreamKey::Scalar& out,
                std::string* why) {
  const bool int64 = key && key->dtype == StreamKey::Dtype::Int64;
  if (b.isText) {
    if (!int64) {
      *why = "'" + b.text + "' is a string, but " +
             (key ? "key '" + key->name + "' is FLOAT64: write a JSON number"
                  : std::string("a bar ordinal is a JSON number"));
      return false;
    }
    std::int64_t v = 0;
    const char* p = b.text.data();
    const char* e = p + b.text.size();
    const auto res = std::from_chars(p, e, v);
    if (b.text.empty() || res.ec != std::errc() || res.ptr != e) {
      *why = "'" + b.text + "' is not a decimal int64 for key '" + key->name + "'";
      return false;
    }
    out.i = v;
    return true;
  }
  if (!int64) {
    out.f = b.num;
    return true;
  }
  if (b.isInt) {  // an integer literal: exact at any int64 magnitude
    out.i = b.i;
    return true;
  }
  // Written with a fraction or an exponent: a double. Exact only below 2^53
  // (2^53 + 1 already reads back as 2^53, so 2^53 itself is ambiguous).
  constexpr double kExact = 9007199254740992.0;  // 2^53
  if (b.num != std::floor(b.num)) {
    *why = num(b.num) + " is not an integer, and key '" + key->name + "' is INT64";
    return false;
  }
  if (!(std::fabs(b.num) < kExact)) {
    *why = num(b.num) + " is not exact as a JSON number with a fraction or exponent past "
           "2^53: write key '" + key->name + "''s value as an integer literal or a decimal string";
    return false;
  }
  out.i = static_cast<std::int64_t>(b.num);
  return true;
}

// ===== ENC-1895 — a compact form the VIEW declares (Nick, 2026-12-02) ========
// The schema in effect for manifest `m`: `wire` (as registered) with every
// compact base a source on that stream declares (`keyForm: {k: {form: compact,
// base}}`) applied to its key as the compact form the key offers: base as
// declared, step = the key's grid, still carried FULL on the wire. Everything
// downstream (held step counts, discovery, discover.start@1, play.frames@1, the
// time scale's clock, region ranges in the key's own units) reads the compact
// form from the schema, so it needs nothing else. Refused, by name: a key that
// is CATEGORICAL, has no grid, or whose schema offers its own compact form (the
// schema's encoding is never overridden: prefer it instead), a base that cannot
// be read in the key's dtype, and two sources declaring different bases for one
// key of one stream (one stream holds one compact form per key).
std::string declareBaseHint(const StreamKey& k) {
  if (k.kind != StreamKey::Kind::Ordered || !k.hasGrid || k.compactOffered) return {};
  return "; or declare one in the view: `keyForm: {\"" + k.name +
         "\": {\"form\": \"compact\", \"base\": <step 0's value>}}` (step = the key's grid)";
}

ManifestResult applyDeclaredBases(const ManifestModel& m, const StreamSchema& wire,
                                  StreamSchema& out) {
  out = wire;
  if (!wire.keyed()) return {};  // checkStreamBinding refuses a keyed source here
  std::unordered_map<std::string, std::string> declaredBy;  // key -> source id
  for (const auto& src : m.sources) {
    if (src.stream != wire.name || src.keyBase.empty()) continue;
    const std::string label = "source '" + src.id + "' (source.stream@1) on stream '" +
                              wire.name + "' (bufferId " + std::to_string(wire.bufferId) + ")";
    std::vector<std::string> names;
    for (const auto& kv : src.keyBase) names.push_back(kv.first);
    std::sort(names.begin(), names.end());  // a deterministic first refusal
    for (const auto& name : names) {
      const auto& db = src.keyBase.at(name);
      const int ki = wire.keyIndex(name);
      if (ki < 0) continue;  // checkStreamBinding names the unknown key
      const StreamKey& wk = wire.keys[static_cast<std::size_t>(ki)];
      const std::string path = "data.sources['" + src.id + "'].keyForm." + name;
      auto refuse = [&](const std::string& why) {
        return ManifestResult{ManifestStatus::BadParam,
                              label + ": keyForm declares a compact base for key '" + name +
                                  "', but " + why,
                              src.id, path};
      };
      if (wk.kind != StreamKey::Kind::Ordered)
        return refuse("the key is CATEGORICAL (only an ordered key has steps)");
      if (wk.compactOffered) {
        return refuse("the stream's schema declares its own compact form for it, which a "
                      "view never overrides: prefer it with `keyForm: {\"" + name +
                      "\": \"compact\"}`");
      }
      if (!wk.hasGrid)
        return refuse("the stream's schema declares no grid for it, so it has no step");
      StreamKey::Scalar base;
      std::string why;
      if (!startBound(&wk, {db.isText, db.isInt, db.num, db.i, db.text}, base, &why))
        return refuse("its base cannot be read: " + why);
      StreamKey& ok = out.keys[static_cast<std::size_t>(ki)];
      if (ok.compactOffered) {  // another source on this stream declared one
        if (ok.compactBase == base) continue;
        return refuse("source '" + declaredBy[name] +
                      "' declares a different base for it on the same stream (one stream "
                      "holds one compact form per key)");
      }
      ok.compactOffered = true;
      ok.compactBase = base;
      ok.compactStep = wk.grid;
      ok.compactOnWire = false;  // the records still carry the full value
      declaredBy[name] = src.id;
    }
  }
  return {};
}

// discover.start@1's [lo, hi] (inclusive, in the axis's own units) as the
// half-open steps [s0, s1) of the discover axis whose values lie in it — only
// the REQUESTABLE ones: on a KEYED source rangeSteps'; on the [x][fields]
// layout the bar ordinals an f32 x lane holds exactly, |x| <= 2^24 (beyond it
// two bars are one f32). False, saying why, when a bound cannot be read,
// lo > hi, or no such step lies in the range: a starting range that could ask
// for nothing is a manifest error, never a silent no-op.
bool startSteps(const ManifestModel::DiscoverEntry& d, const StreamKey* key, double& s0,
                double& s1, std::string* why) {
  StreamKey::Scalar lo, hi;
  if (!startBound(key, {d.startLoIsText, d.startLoIsInt, d.startLoNum, d.startLoInt, d.startLoText},
                  lo, why)) {
    *why = "lo: " + *why;
    return false;
  }
  if (!startBound(key, {d.startHiIsText, d.startHiIsInt, d.startHiNum, d.startHiInt, d.startHiText},
                  hi, why)) {
    *why = "hi: " + *why;
    return false;
  }
  const StreamKey::Dtype dt = key ? key->dtype : StreamKey::Dtype::Float64;
  if (scalarLess(dt, hi, lo)) {
    *why = "lo is greater than hi";
    return false;
  }
  if (!key) {
    const double L = static_cast<double>(kStepLimit);
    s0 = std::max(std::ceil(lo.f), -L);
    s1 = std::min(std::floor(hi.f) + 1.0, L + 1.0);
  } else {
    std::int64_t n0 = 0, n1 = 0;
    rangeSteps(*key, lo, hi, n0, n1);
    s0 = static_cast<double>(n0);
    s1 = static_cast<double>(n1);
  }
  if (!(s1 > s0)) {
    *why = key ? "no requestable step of key '" + key->name +
                     "' lies in [lo, hi] (a step is base + n * step, |n| <= 2^24)"
               : std::string("no holdable bar ordinal lies in [lo, hi] (an integer x with "
                             "|x| <= 2^24, which the f32 x lane holds exactly)");
    return false;
  }
  return true;
}

// Does decoded record `row` lie inside every range?
bool insideRanges(const KeyedColumns& kc, std::size_t row, const std::vector<KeyRange>& ranges,
                  std::string* why) {
  for (const KeyRange& r : ranges) {
    const auto& col = kc.keys[static_cast<std::size_t>(r.key)];
    bool in;
    std::string v;
    if (col.dtype == StreamKey::Dtype::Int64) {
      in = col.i64[row] >= r.lo.i && col.i64[row] <= r.hi.i;
      if (!in) v = std::to_string(col.i64[row]);
    } else {
      in = col.f64[row] >= r.lo.f && col.f64[row] <= r.hi.f;
      if (!in) v = num(col.f64[row]);
    }
    if (!in) {
      *why = "key '" + r.name + "' = " + v + " is outside the region's range over it";
      return false;
    }
  }
  return true;
}

// ENC-1748, ENC-1805 — the clock of the stream column time scale `e` maps
// (t_ms = baseMs + v * periodMs), from schema `s` alone: the x lane's timeBasis,
// or a key's declared encoding in the form the scale's source holds it (its
// keyForm preference, else the form the records carry).
// Whether a key column with keyForm preference `pref` (-1: none) holds the
// compact step count: the preference, else the form the records carry.
bool compactInEffect(const StreamSchema& s, const std::string& key, int pref) {
  if (pref >= 0) return pref == static_cast<int>(ManifestModel::Source::KeyForm::Compact);
  const int ki = s.keyIndex(key);
  return ki >= 0 && s.keys[static_cast<std::size_t>(ki)].compactOnWire;
}

bool entryClock(const StreamSchema& s, const ManifestModel::ScaleEntry& e, double& baseMs,
                double& periodMs, std::string* why = nullptr, std::int64_t fullBase = 0) {
  bool compact = false;
  if (!e.ordinalKey.empty()) {
    // Every bound column's preference resolves to one form (checkStreamBinding).
    const int pref = e.ordinalKeyForms.empty() ? -1 : e.ordinalKeyForms.front();
    compact = compactInEffect(s, e.ordinalKey, pref);
    for (int p : e.ordinalKeyForms) {
      if (compactInEffect(s, e.ordinalKey, p) != compact) {
        if (why) {
          *why = "the columns it maps hold key '" + e.ordinalKey +
                 "' in different forms (step count and full value; their keyForm "
                 "preferences resolve differently under this schema)";
        }
        return false;
      }
    }
  }
  return streamColumnClock(s, e.ordinalKey, compact, baseMs, periodMs, why, fullBase);
}

}  // namespace

std::string ManifestSceneBinding::keyBaseKey(const std::string& stream, const std::string& key) {
  return stream + '\0' + key;
}

std::int64_t ManifestSceneBinding::keyBase(const std::string& stream,
                                           const std::string& key) const {
  auto it = keyBases_.find(keyBaseKey(stream, key));
  return it == keyBases_.end() ? 0 : it->second;
}

ManifestSceneBinding::ManifestSceneBinding(CommandProcessor& cp, Scene& scene,
                                           CpuBufferStore& store, Id idBase)
    : cp_(cp), scene_(scene), store_(store), idBase_(idBase) {}

ManifestSceneBinding::~ManifestSceneBinding() = default;

bool ManifestSceneBinding::command(const std::string& json, std::string* err) {
  CmdResult r = cp_.applyJsonText(json);
  if (!r.ok && err) {
    *err = (r.err.code.empty() ? r.err.message : r.err.code + ": " + r.err.message) +
           " (" + json + ")";
  }
  return r.ok;
}

// ===========================================================================
// load
// ===========================================================================
// Columns the compile path can actually READ. Encoding resolves a channel field
// through viewF32 (or the timestamp path), and LinearScale auto-domains through
// reduceColumnF32, so an i32 column bound to either loads, compiles over zero
// rows, and then fails or never gets a domain on the first real row. Refuse it
// at load instead, by name (LIMITATIONS.md DC-L-1693).
ManifestResult ManifestSceneBinding::checkReadableColumns(const Manifest& m) const {
  const ManifestModel& mm = m.model();
  auto dtypeOf = [&](const ManifestModel::Source* s, const std::string& col,
                     DType* out) {
    if (!s) return false;
    auto it = s->columnByName.find(col);
    if (it == s->columnByName.end()) return false;
    *out = s->columns[it->second].dtype;
    return true;
  };
  for (const auto& md : mm.marks) {
    const auto* s = mm.source(md.from);
    for (const auto& cd : md.channels) {
      DType d{};
      if (cd.isConstant || !dtypeOf(s, cd.field, &d)) continue;
      if (d == DType::I32) {
        return ManifestResult{
            ManifestStatus::DTypeMismatch,
            "loadManifest: mark '" + md.id + "' binds i32 column '" + cd.field +
                "', which the encode pass reads only as f32 or timestamp "
                "(LIMITATIONS.md DC-L-1693)",
            md.id, "marks['" + md.id + "'].encoding"};
      }
    }
  }
  for (const auto& sd : mm.scales) {
    if (!sd.autodomain) continue;
    const ManifestModel::Source* s = nullptr;
    for (const auto& src : mm.sources)
      if (src.tableId == sd.domainTable) s = &src;
    for (const auto& col : sd.domainColumns) {
      DType d{};
      if (dtypeOf(s, col, &d) && d == DType::I32) {
        return ManifestResult{
            ManifestStatus::DTypeMismatch,
            "loadManifest: scale '" + sd.id + "' auto-domains over i32 column '" +
                col + "', which the scale folds only as f32 or timestamp "
                "(LIMITATIONS.md DC-L-1693)",
            sd.id, "scales['" + sd.id + "'].domainFrom"};
      }
    }
  }
  return {};
}

// The binding edits the ACTIVE scene (styles, render-store bytes) and its
// commands must not join a caller's transaction, so it refuses to run while a
// beginFrame is open rather than writing half into the pending scene.
ManifestResult ManifestSceneBinding::refuseInFrame(const char* who) const {
  if (!cp_.inFrame()) return {};
  return fail(ManifestStatus::BadParam,
              std::string(who) +
                  ": a beginFrame transaction is open; call it after commitFrame");
}

// The reserved pane + layer must exist and be ours. They are re-checked against
// the scene every time, not trusted from a flag: a control-path `delete` of the
// pane (or a frame that rolled back its creation) must not wedge the binding.
// A control-path object squatting on a reserved id is refused by name.
ManifestResult ManifestSceneBinding::ensurePaneLayer() {
  std::string err;
  if (paneCreated_ && !scene_.getPane(paneId())) paneCreated_ = false;
  if (!paneCreated_) {
    const std::string paneJson = R"({"cmd":"createPane","id":)" +
                                 std::to_string(paneId()) +
                                 R"(,"name":"manifest"})";
    if (!command(paneJson, &err)) {
      return fail(ManifestStatus::DuplicateId,
                  "cannot create the manifest pane: " + err);
    }
    paneCreated_ = true;
  }
  if (!scene_.getLayer(layerId())) {
    const std::string layerJson = R"({"cmd":"createLayer","id":)" +
                                  std::to_string(layerId()) +
                                  R"(,"paneId":)" + std::to_string(paneId()) + "}";
    if (!command(layerJson, &err)) {
      return fail(ManifestStatus::DuplicateId,
                  "cannot create the manifest layer: " + err);
    }
  }
  return {};
}

// ENC-1711 — the reserved plot-box transform, checked against the scene each
// time like the pane (a control-path delete must not wedge the binding).
ManifestResult ManifestSceneBinding::ensureTransform() {
  if (transformCreated_ && !scene_.getTransform(transformId())) transformCreated_ = false;
  if (transformCreated_) return {};
  std::string err;
  if (!command(R"({"cmd":"createTransform","id":)" + std::to_string(transformId()) + "}",
               &err)) {
    return fail(ManifestStatus::DuplicateId,
                "cannot create the manifest plot-box transform: " + err);
  }
  transformCreated_ = true;
  return {};
}

// ENC-1711 — put the layout box into the scene: the plot box becomes the pane's
// scissor region and the transform maps pane-local clip onto it (LayoutBox.hpp).
// For a manifest with no `layout`, undo whatever a previous layout manifest set,
// so a v0 manifest draws exactly as it did before layout existed.
ManifestResult ManifestSceneBinding::applyLayout(const Manifest& m) {
  std::string err;
  const LayoutPane& layout = m.model().layout;
  if (!layout.declared) {
    box_ = PlotBox{};
    // ENC-1698: the view window moves the marks through the same base transform
    // (applyFitTransforms writes it), so keep it while a view needs it.
    if (viewBase_) {
      if (ManifestResult r = ensureTransform(); !r.ok()) return r;
    } else if (transformCreated_) {
      if (scene_.getTransform(transformId()))
        command(R"({"cmd":"delete","id":)" + std::to_string(transformId()) + "}", nullptr);
      transformCreated_ = false;
    }
    if (regionSet_ && scene_.getPane(paneId())) {
      command(R"({"cmd":"setPaneRegion","id":)" + std::to_string(paneId()) +
                  R"(,"clipXMin":-1,"clipXMax":1,"clipYMin":-1,"clipYMax":1})",
              nullptr);
    }
    regionSet_ = false;
    return {};
  }

  box_ = computePlotBox(layout, surfaceW_, surfaceH_, pixelRatio_);
  if (ManifestResult r = ensurePaneLayer(); !r.ok()) return r;
  if (ManifestResult r = ensureTransform(); !r.ok()) return r;
  // When the plot box does not fit, the marks are not wired (sync()), and the
  // pane keeps its full region so nothing claims space it does not have.
  const ClipRect& rc = box_.fits ? box_.plot : box_.pane;
  const TransformParams t = plotBoxTransform(box_);
  const bool ok =
      command(R"({"cmd":"setPaneRegion","id":)" + std::to_string(paneId()) +
                  R"(,"clipXMin":)" + num(rc.xMin) + R"(,"clipXMax":)" + num(rc.xMax) +
                  R"(,"clipYMin":)" + num(rc.yMin) + R"(,"clipYMax":)" + num(rc.yMax) + "}",
              &err) &&
      command(R"({"cmd":"setTransform","id":)" + std::to_string(transformId()) +
                  R"(,"tx":)" + num(t.tx) + R"(,"ty":)" + num(t.ty) + R"(,"sx":)" +
                  num(t.sx) + R"(,"sy":)" + num(t.sy) + "}",
              &err);
  if (!ok) {
    return fail(ManifestStatus::DuplicateId, "cannot apply the manifest layout box: " + err);
  }
  regionSet_ = true;
  return {};
}

ManifestResult ManifestSceneBinding::setSurfaceSize(int widthPx, int heightPx) {
  const bool sameSize = widthPx == surfaceW_ && heightPx == surfaceH_;
  // ENC-1697: a control-path delete of a fit transform leaves its marks with a
  // dangling transformId (drawn as identity = the reference domain, not the
  // fit). The host calls this every render, so repair it here too.
  const bool fitsHealthy = std::all_of(
      transforms_.begin(), transforms_.end(),
      [&](const auto& p) { return scene_.hasTransform(p.second); });
  if (!hasLayout()) {
    surfaceW_ = widthPx;
    surfaceH_ = heightPx;
    // ENC-1698: the same repair for a deleted view (base) transform.
    const bool baseHealthy = !viewBase_ || scene_.getTransform(transformId());
    if ((!fitsHealthy || !baseHealthy) && manifest_) {
      if (auto f = refuseInFrame("setSurfaceSize"); !f.ok()) return f;
      return applyFitTransforms();
    }
    return {};
  }
  // The control path may have deleted the reserved pane (taking the marks' draw
  // items with it) or the plot-box transform (leaving the marks unmapped under
  // the plot-box scissor). The host calls this every render, so repair it here
  // rather than waiting for the next ingest.
  const bool healthy = scene_.getPane(paneId()) && scene_.getTransform(transformId());
  // ENC-1696: the same for the guides' pane and draw items, and a font that has
  // arrived since the guides were last drawn without their text.
  const bool guidesHealthy =
      (!guidePaneCreated_ || scene_.getPane(guidePaneId())) &&
      std::all_of(guideItems_.begin(), guideItems_.end(),
                  [&](Id id) { return scene_.getDrawItem(id) != nullptr; });
  const bool fontArrived = guidesWantFont_ && atlas_ && atlas_->fontLoaded();
  if (sameSize && healthy && fitsHealthy && guidesHealthy && !fontArrived && !guidesStale_)
    return {};
  // Refused BEFORE the size is recorded, so the next call retries the change.
  if (auto f = refuseInFrame("setSurfaceSize"); !f.ok()) return f;
  surfaceW_ = widthPx;
  surfaceH_ = heightPx;
  return relayout(!healthy);
}

ManifestResult ManifestSceneBinding::setPixelRatio(double ratio) {
  if (!(ratio > 0.0) || !std::isfinite(ratio) || ratio > 16.0) {
    return fail(ManifestStatus::BadParam,
                "setPixelRatio: the ratio must be a finite number in (0, 16], got " +
                    num(ratio));
  }
  if (ratio == pixelRatio_) return {};
  if (auto f = refuseInFrame("setPixelRatio"); !f.ok()) return f;
  pixelRatio_ = ratio;
  // ENC-1813: the wired data marks' widths follow the ratio — restyled in
  // place, never re-encoded (their geometry is clip space, not px).
  if (manifest_) {
    for (const CompiledMark& cm : manifest_->compiledMarks()) {
      if (!wired_.count(cm.id)) continue;
      // Only a draw item that is still ours (reconcile()'s identity: our layer,
      // pipeline and geometry) — never a control-path object squatting the id.
      DrawItem* live = scene_.getDrawItemMutable(cm.result.drawItem.id);
      if (live && live->layerId == layerId() && live->pipeline == cm.pipeline &&
          live->geometryId == cm.result.geometry.id)
        applyPixelStyle(*live, cm.result.drawItem, pixelRatio_);
    }
  }
  if (!hasLayout()) return {};
  const bool healthy = scene_.getPane(paneId()) && scene_.getTransform(transformId());
  return relayout(!healthy);
}

// Re-resolve the layout box at the current size and ratio. O(1) for the marks
// (one region + one transform) unless the plot box starts or stops fitting, or
// `force` (the reserved pane/transform went missing) — then they are re-wired.
ManifestResult ManifestSceneBinding::relayout(bool force) {
  if (force) {
    // ENC-1710: unwiring drops the marks' store bytes, so repack on re-wire.
    unwireMarks();
    manifest_->resetIncremental();
    return rebuild();
  }
  const bool fitted = box_.fits;
  const PlotBox next =
      computePlotBox(manifest_->model().layout, surfaceW_, surfaceH_, pixelRatio_);
  if (next.fits == fitted) {  // O(1): region + transform
    if (ManifestResult r = applyLayout(*manifest_); !r.ok()) return r;
    if (ManifestResult r = applyFitTransforms(); !r.ok()) return r;  // ENC-1697
    return refreshGuides();  // ENC-1696
  }
  // The plot box started or stopped fitting: the marks appear or disappear.
  unwireMarks();
  manifest_->resetIncremental();
  return rebuild();
}

ManifestResult ManifestSceneBinding::load(const std::string& jsonText) {
  if (auto f = refuseInFrame("loadManifest"); !f.ok()) return f;
  auto next = std::make_unique<Manifest>();
  ManifestResult r = next->load(jsonText);
  if (!r.ok()) return r;

  // Compile once over empty columns. A manifest that cannot draw (a mark whose
  // channels do not cover its pipeline, a transform it cannot execute) is
  // refused HERE, by name, rather than accepted and then failing on the first
  // ingest. The empty source reads every column as 0 bytes.
  const BufferByteSource empty{[](Id) -> const std::uint8_t* { return nullptr; },
                               [](Id) -> std::uint32_t { return 0; }};
  r = next->build(empty, idBase_ + 16);
  if (!r.ok()) return r;
  r = checkReadableColumns(*next);
  if (!r.ok()) return r;
  // ENC-1695: a schema registered before the manifest must carry every field
  // the manifest's stream sources use.
  // ENC-1895: checked as in effect under the NEW manifest (its declared compact
  // bases applied), and kept to replace the old ones once it is accepted.
  std::unordered_map<std::uint32_t, StreamSchema> effective;
  for (const auto& [bid, wire] : wireSchemas_) {
    StreamSchema schema;
    r = applyDeclaredBases(next->model(), wire, schema);
    if (r.ok()) r = checkStreamBinding(*next, schema);
    if (!r.ok()) {
      r.message = "loadManifest: " + r.message;
      return r;
    }
    effective.emplace(bid, std::move(schema));
  }

  // ENC-1697: each fit's reserved transform id must be free (or already ours).
  // Probe it by creating it — a control-path object of ANY kind there fails the
  // create — so a squatter is refused here, by name, rather than adopted (and
  // later deleted by clear()) or failing every ingest.
  for (std::size_t i = 0; i < next->fits().size(); ++i) {
    const Id tid = idBase_ + kTransformOffset + static_cast<Id>(i);
    const bool ours = std::any_of(transforms_.begin(), transforms_.end(),
                                  [&](const auto& p) { return p.second == tid; });
    if (ours) continue;
    std::string err;
    if (!command(R"({"cmd":"createTransform","id":)" + std::to_string(tid) + "}", &err)) {
      return fail(ManifestStatus::DuplicateId,
                  "loadManifest: the fit transform id reserved for scale '" +
                      next->fits()[i].scaleId + "' is taken: " + err);
    }
    command(R"({"cmd":"delete","id":)" + std::to_string(tid) + "}", nullptr);
  }

  r = ensurePaneLayer();
  // ENC-1711 (layout) / ENC-1698 (a follow policy moves the view through the
  // same base transform): probe the reserved id now, so a squatter is refused
  // by name at load rather than on the first append.
  if (r.ok() && (next->model().layout.declared || next->model().follow.declared))
    r = ensureTransform();
  if (!r.ok()) {
    r.message = "loadManifest: " + r.message;
    return r;
  }

  // Accepted: the new manifest replaces the old one, with no rows yet. Over
  // empty columns every mark has 0 vertices, so sync() creates nothing and
  // cannot fail; the marks appear on the first ingest that gives them rows.
  // The new manifest has packed nothing (ENC-1710), so that first ingest
  // repacks every mark into the store.
  unwireMarks();
  manifest_ = std::move(next);
  json_ = jsonText;
  schemas_ = std::move(effective);  // ENC-1895: in effect under this manifest
  columns_.clear();
  rows_.clear();
  bucketIndex_.clear();  // ENC-1721
  keyed_.clear();        // ENC-1784
  keyBases_.clear();     // ENC-1838
  playFollowing_ = true;  // ENC-1795: a new view follows its newest frame
  playFrame_ = 0;
  hasXWindow_ = false;
  viewBase_ = manifest_->model().follow.declared;  // ENC-1698
  queue_.clear();  // ENC-1718: requests were for the previous view
  inFlight_.clear();
  open_.clear();  // ENC-1916: every request of the previous view is superseded
  loseRegionChunks();  // ENC-1884: chunks of an unanswered reply are gone
  startAsked_.clear();  // ENC-1786: the new manifest's starting ranges are asked anew
  if (ManifestResult s = sync(*manifest_); !s.ok()) return s;
  return discoverStep();
}

// ===========================================================================
// ingestColumns
// ===========================================================================
ManifestResult ManifestSceneBinding::ingestColumns(
    const std::string& sourceId, const std::vector<ColumnValues>& columns) {
  if (auto f = refuseInFrame("ingestColumns"); !f.ok()) return f;
  if (!manifest_) {
    return fail(ManifestStatus::MissingSection,
                "ingestColumns: no manifest is loaded (call loadManifest first)");
  }
  const ManifestModel::Source* table = manifest_->model().source(sourceId);
  if (!table) {
    return fail(ManifestStatus::DanglingRef,
                "ingestColumns: '" + sourceId +
                    "' is not a data source of the loaded manifest");
  }
  if (!table->producer.empty()) {
    // A transform output: its columns are inferred, nothing ingests into them.
    return fail(ManifestStatus::TransformNotExecuted,
                "ingestColumns: '" + sourceId + "' is the output of transform '" +
                    table->producer + "', not a declared source");
  }
  if (table->consume == ManifestModel::Source::Consume::LatestPerBucket) {
    // ENC-1721: columnar rows would bypass the consume rule (a repeated bucket
    // would append, and its first row would then never be rewritten again).
    return fail(ManifestStatus::BadParam,
                "ingestColumns: '" + sourceId +
                    "' is a source.stream@1 with consume 'latestPerBucket'; its records "
                    "arrive through ingestFrame, which applies the consume rule");
  }

  // 1) Every given column is declared, once.
  std::unordered_map<std::string, const ColumnValues*> given;
  for (const auto& c : columns) {
    if (!table->columnByName.count(c.name)) {
      return fail(ManifestStatus::UnknownColumn,
                  "ingestColumns: '" + sourceId + "' declares no column '" +
                      c.name + "'");
    }
    if (!given.emplace(c.name, &c).second) {
      return fail(ManifestStatus::DuplicateId,
                  "ingestColumns: column '" + c.name + "' given twice");
    }
  }
  // 2) Every declared column is given, with one length.
  std::size_t n = 0;
  bool first = true;
  for (const auto& col : table->columns) {
    auto it = given.find(col.name);
    if (it == given.end()) {
      return fail(ManifestStatus::MissingSection,
                  "ingestColumns: '" + sourceId + "' column '" + col.name +
                      "' is missing (every declared column is appended together)");
    }
    const std::size_t len = it->second->values.size();
    if (first) {
      n = len;
      first = false;
    } else if (len != n) {
      return fail(ManifestStatus::BadParam,
                  "ingestColumns: '" + sourceId + "' column '" + col.name +
                      "' has " + std::to_string(len) + " values, expected " +
                      std::to_string(n) + " (columns must have equal length)");
    }
  }
  if (n == 0) return {};

  // 3) Convert every column before appending any, so a refusal appends nothing.
  std::vector<std::pair<Id, std::vector<std::uint8_t>>> staged;
  staged.reserve(table->columns.size());
  for (const auto& col : table->columns) {
    const auto& vals = given[col.name]->values;
    const std::string where =
        "ingestColumns: '" + sourceId + "' column '" + col.name + "' (" +
        dtypeName(col.dtype) + ")";
    if (col.dtype == DType::Cat || col.dtype == DType::List) {
      return fail(ManifestStatus::DTypeMismatch,
                  where + ": this dtype cannot be ingested as numbers yet "
                          "(LIMITATIONS.md DC-L-1693)");
    }
    std::vector<std::uint8_t> bytes;
    bytes.reserve(vals.size() * dtypeWidth(col.dtype));
    for (std::size_t i = 0; i < vals.size(); ++i) {
      const double v = vals[i];
      const std::string at = where + " row " + std::to_string(i) + ": ";
      switch (col.dtype) {
        case DType::F32:
          // NaN would poison a running auto-domain for good, and a double
          // outside float range is UB to narrow. Refuse both.
          if (!std::isfinite(v) ||
              std::fabs(v) > static_cast<double>(std::numeric_limits<float>::max())) {
            return fail(ManifestStatus::BadParam,
                        at + std::to_string(v) + " is not a finite f32");
          }
          appendRaw(bytes, static_cast<float>(v));
          break;
        case DType::I32:
          if (!std::isfinite(v) || v != std::trunc(v) ||
              v < static_cast<double>(std::numeric_limits<std::int32_t>::min()) ||
              v > static_cast<double>(std::numeric_limits<std::int32_t>::max())) {
            return fail(ManifestStatus::BadParam,
                        at + std::to_string(v) + " is not an i32");
          }
          appendRaw(bytes, static_cast<std::int32_t>(v));
          break;
        case DType::Timestamp:
          // A JS number is exact for integers up to 2^53; epoch-ms is ~2^41.
          if (!std::isfinite(v) || v != std::trunc(v) || std::fabs(v) > 9007199254740992.0) {
            return fail(ManifestStatus::BadParam,
                        at + std::to_string(v) + " is not an integral epoch-ms timestamp");
          }
          appendRaw(bytes, static_cast<std::int64_t>(v));
          break;
        case DType::Cat:
        case DType::List:
          break;  // refused above
      }
    }
    staged.emplace_back(col.bufferId, std::move(bytes));
  }

  std::vector<StagedRows> all(1);
  all[0].sourceId = sourceId;
  all[0].rows = n;
  all[0].columns = std::move(staged);
  if (ManifestResult r = appendRows(all); !r.ok()) return r;
  return discoverStep();  // ENC-1718: a follow may have moved the view
}

// 4) Append every staged source, rebuild ONCE, and on a (structural, so
//    unexpected) build failure roll every source's bytes back off so the view
//    stays what it was. Shared by ingestColumns and ingestFrame (ENC-1695).
ManifestResult ManifestSceneBinding::appendRows(std::vector<StagedRows>& staged) {
  const ViewInputState viewBefore = manifest_->viewInput();  // ENC-1698
  // ENC-1717: what each stream source held before, for its discovered extent.
  // A stream source keeps its rows sorted by x (a region must have a place to
  // go). An append whose rows are in order and not behind the held tail — the
  // live case — stays a tail write (O(Δ), ENC-1710). One that is not (a region
  // was ingested past the head, or a frame arrived late) is MERGED by x instead:
  // the new rows go after held rows of equal x, and only the rows from the
  // first moved one re-encode (review fix: tail-appending it broke the order).
  struct LiveNote {
    const StagedRows* s;
    const ManifestModel::Source* src;
    std::vector<float> xs;  // the new rows' x, in arrival order
  };
  std::vector<LiveNote> live;
  bool merge = false;
  for (const auto& s : staged) {
    const ManifestModel::Source* src = manifest_->model().source(s.sourceId);
    const Id xb = src ? xColumnOf(*src) : 0;
    if (!xb) continue;
    LiveNote n{&s, src, {}};
    for (const auto& [id, bytes] : s.columns) {
      if (id != xb) continue;
      n.xs.resize(bytes.size() / 4);
      if (!n.xs.empty()) std::memcpy(n.xs.data(), bytes.data(), 4 * n.xs.size());
    }
    auto hit = columns_.find(xb);
    if (hit != columns_.end() && hit->second.size() >= 4 && !n.xs.empty()) {
      float last;
      std::memcpy(&last, hit->second.data() + hit->second.size() - 4, 4);
      if (n.xs.front() < last) merge = true;
    }
    if (!std::is_sorted(n.xs.begin(), n.xs.end())) merge = true;
    live.push_back(std::move(n));
  }
  if (merge) return mergeAppend(staged);
  std::vector<std::pair<Id, std::size_t>> before;
  // ENC-1721: latestPerBucket rewrites of held rows, applied BEFORE the appends
  // (they address rows that existed before this call). The old bytes are kept,
  // in order, so a failure restores them in reverse.
  struct Undo {
    Id bufferId;
    std::size_t offset;
    std::uint8_t bytes[4];
  };
  std::vector<Undo> undo;
  for (auto& s : staged) {
    for (const auto& w : s.rewrites) {
      auto& dst = columns_[w.bufferId];
      Undo u{w.bufferId, w.offset, {}};
      std::memcpy(u.bytes, dst.data() + w.offset, 4);
      std::memcpy(dst.data() + w.offset, w.bytes, 4);
      undo.push_back(u);
    }
  }
  // Some held row's bytes actually changed, judged on the NET result (a cell
  // written A -> B -> A in one call is not a change).
  // Only a cell's FIRST undo entry holds its original bytes.
  bool rewrote = false;
  {
    std::set<std::pair<Id, std::size_t>> seen;
    for (const Undo& u : undo) {
      if (!seen.insert({u.bufferId, u.offset}).second) continue;
      if (std::memcmp(columns_[u.bufferId].data() + u.offset, u.bytes, 4) != 0) {
        rewrote = true;
        break;
      }
    }
  }
  for (auto& s : staged) {
    for (auto& [id, bytes] : s.columns) {
      auto& dst = columns_[id];
      before.emplace_back(id, dst.size());
      dst.insert(dst.end(), bytes.begin(), bytes.end());
    }
    rows_[s.sourceId].count += s.rows;
  }

  // ENC-1721: a rewritten row invalidates every running O(Δ) fold (the scales'
  // auto-domains, the lifetime fits, the discovered extent all only ever widen)
  // and every packed vertex of that row. Fold from row 0 on a fresh load of the
  // same manifest — the rollback below does exactly this — and repack. The
  // result is what one full build over the rewritten columns draws. The old
  // manifest is kept until the rebuild is known to have written something, so
  // a refusal before any write leaves the view exactly as it was. A rewrite
  // that changes no byte (a replay of a bucket already held, unchanged) is not
  // a rewrite and costs nothing extra. LIMITATIONS.md DC-L-1721.
  std::unique_ptr<Manifest> prev;
  if (rewrote) {
    auto fresh = std::make_unique<Manifest>();
    if (fresh->load(json_).ok()) {
      if (hasXWindow_) fresh->setVisibleXWindow(xWindow0_, xWindow1_);
      fresh->setViewInput(viewBefore);
      prev = std::move(manifest_);
      manifest_ = std::move(fresh);
    } else {
      manifest_->resetIncremental();  // unreachable (json_ loaded before)
    }
  }

  ManifestResult r = rebuild();
  if (!r.ok()) {
    // Reverse order: a column staged twice (two frames for one source are
    // merged before staging, so this is defensive) unwinds to its first size.
    for (auto it = before.rbegin(); it != before.rend(); ++it)
      columns_[it->first].resize(it->second);
    for (auto it = undo.rbegin(); it != undo.rend(); ++it)
      std::memcpy(columns_[it->bufferId].data() + it->offset, it->bytes, 4);
    for (auto& s : staged) rows_[s.sourceId].count -= s.rows;
    // ENC-1710: refused by reconcile() before any scale folded or any byte was
    // written — the view is still the previous one, so leave it be (a re-load
    // and rebuild would meet the same refusal and unwire everything).
    if (refusedBeforeWrite_) {
      if (prev) {
        // ENC-1721: its folds are still valid. reconcile() may have dropped a
        // damaged mark (and reset only the fresh manifest), so repack next time.
        manifest_ = std::move(prev);
        manifest_->resetIncremental();
      }
      return r;
    }
    recoverView(viewBefore);
    return r;
  }
  // ENC-1717: the rows are in; extend each stream source's discovered space.
  for (const auto& n : live) noteLiveAppend(rows_[n.s->sourceId], n.xs.data(), n.xs.size());
  noteLiveEdge();  // ENC-1718
  return {};
}

// ENC-1717 — an append that cannot be a tail write: every staged source's new
// rows are merged into its held rows by x (stable; new after held on equal x),
// in one replaceRows, so the call stays all-or-nothing. A source with no x lane
// in the same call is appended at its tail (its fromRow is its old row count).
ManifestResult ManifestSceneBinding::mergeAppend(std::vector<StagedRows>& staged) {
  std::vector<Replacement> repl;
  std::vector<std::pair<std::string, std::vector<float>>> notes;
  for (auto& s : staged) {
    const ManifestModel::Source* src = manifest_->model().source(s.sourceId);
    if (!src) continue;  // unreachable: staged sources come from the manifest
    const Id xb = xColumnOf(*src);
    const std::size_t n = rows_[s.sourceId].count;
    auto bytesOf = [&](Id id) -> const std::vector<std::uint8_t>* {
      for (const auto& [cid, b] : s.columns)
        if (cid == id) return &b;
      return nullptr;
    };
    Replacement rp;
    rp.src = src;
    rp.rows = n + s.rows;
    rp.cols.resize(src->columns.size());
    // order[k] = (fromNew, index) of output row k.
    std::vector<std::pair<bool, std::size_t>> order;
    order.reserve(rp.rows);
    if (!xb) {
      for (std::size_t i = 0; i < n; ++i) order.emplace_back(false, i);
      for (std::size_t j = 0; j < s.rows; ++j) order.emplace_back(true, j);
      rp.fromRow = n;
    } else {
      std::vector<float> heldX(n), newX(s.rows);
      if (n) std::memcpy(heldX.data(), columns_[xb].data(), 4 * n);
      if (const auto* b = bytesOf(xb)) std::memcpy(newX.data(), b->data(), 4 * s.rows);
      std::vector<std::size_t> idx(s.rows);
      for (std::size_t j = 0; j < s.rows; ++j) idx[j] = j;
      std::stable_sort(idx.begin(), idx.end(),
                       [&](std::size_t a, std::size_t b) { return newX[a] < newX[b]; });
      std::size_t i = 0, j = 0;
      while (i < n || j < s.rows) {
        if (j < s.rows && (i >= n || newX[idx[j]] < heldX[i]))
          order.emplace_back(true, idx[j++]);
        else
          order.emplace_back(false, i++);
      }
      std::size_t from = 0;
      while (from < n && !order[from].first) ++from;
      rp.fromRow = from;
      notes.emplace_back(s.sourceId, std::move(newX));
    }
    // ENC-1721: latestPerBucket rewrites address HELD rows (by their position
    // before this call): apply them to a copy of the held bytes before the
    // merge moves anything. A rewrite keeps its row's bucket x, so the order
    // the merge computed from the held x still holds.
    for (const auto& rw : s.rewrites) rp.fromRow = std::min(rp.fromRow, rw.offset / 4);
    for (std::size_t c = 0; c < src->columns.size(); ++c) {
      const Id id = src->columns[c].bufferId;
      const std::size_t w = dtypeWidth(src->columns[c].dtype);
      const auto* nb = bytesOf(id);
      std::vector<std::uint8_t> patched;
      const std::vector<std::uint8_t>* heldp = &columns_[id];
      for (const auto& rw : s.rewrites) {
        if (rw.bufferId != id) continue;
        if (heldp != &patched) {
          patched = *heldp;
          heldp = &patched;
        }
        std::memcpy(patched.data() + rw.offset, rw.bytes, 4);
      }
      const auto& held = *heldp;
      auto& dst = rp.cols[c];
      dst.resize(w * order.size());
      for (std::size_t k = 0; k < order.size(); ++k) {
        const auto [fromNew, at] = order[k];
        std::memcpy(dst.data() + w * k, fromNew ? nb->data() + w * at : held.data() + w * at,
                    w);
      }
    }
    repl.push_back(std::move(rp));
  }
  if (ManifestResult r = replaceRows(repl, /*liveAppend=*/true); !r.ok()) return r;
  for (const auto& [sid, xs] : notes) noteLiveAppend(rows_[sid], xs.data(), xs.size());
  noteLiveEdge();  // ENC-1718
  return {};
}

// After a failed rebuild whose columns have been restored: the scales' running
// domains have already folded the rejected rows, and a domain over a column
// restored to 0 rows is never reset (the reducer skips a null column). Re-load
// the same manifest so every scale starts clean, then fold the restored columns
// from row 0. (Shared by appendRows and, ENC-1717, replaceRows.)
void ManifestSceneBinding::recoverView(const ViewInputState& viewBefore) {
  auto fresh = std::make_unique<Manifest>();
  if (fresh->load(json_).ok()) {
    if (hasXWindow_) fresh->setVisibleXWindow(xWindow0_, xWindow1_);
    fresh->setViewInput(viewBefore);  // ENC-1698: keep the user's pan / zoom
    manifest_ = std::move(fresh);
  }
  // The failed update may have written some marks' tails into the store;
  // repack every mark from the restored columns (ENC-1710).
  manifest_->resetIncremental();
  if (!rebuild().ok()) unwireMarks();
}

// ===========================================================================
// ENC-1717 — discovered space (SPEC D10, §2.3)
// ===========================================================================
Id ManifestSceneBinding::xColumnOf(const ManifestModel::Source& src) const {
  if (src.stream.empty()) return 0;  // only a stream record has an x lane
  auto it = src.columnByName.find("x");
  if (it == src.columnByName.end()) return 0;
  return src.columns[it->second].bufferId;
}

Id ManifestSceneBinding::laneColumnOf(const ManifestModel::Source& src) const {
  if (!src.keyed()) return xColumnOf(src);
  const auto* d = manifest_ ? manifest_->model().findDiscover(src.id) : nullptr;
  if (!d || d->key.empty()) return 0;
  auto it = src.columnByName.find(d->key);
  return it == src.columnByName.end() ? 0 : src.columns[it->second].bufferId;
}

const StreamKey* ManifestSceneBinding::discoverKeyOf(const ManifestModel::Source& src,
                                                     const StreamSchema& schema) const {
  if (!src.keyed() || !schema.keyed() || !manifest_) return nullptr;
  const auto* d = manifest_->model().findDiscover(src.id);
  if (!d || d->key.empty()) return nullptr;
  const int ki = schema.keyIndex(d->key);
  return ki < 0 ? nullptr : &schema.keys[static_cast<std::size_t>(ki)];
}

// Insert `iv` into an ascending list of disjoint intervals, merging every
// interval it overlaps or touches (so [a,b) + [b,c) is one [a,c)).
void ManifestSceneBinding::addExtent(std::vector<XInterval>& ext, XInterval iv) {
  if (!(iv.x1 > iv.x0)) return;
  std::vector<XInterval> out;
  out.reserve(ext.size() + 1);
  bool placed = false;
  for (const XInterval& e : ext) {
    if (e.x1 < iv.x0) {
      out.push_back(e);  // wholly before, not touching
    } else if (iv.x1 < e.x0) {
      if (!placed) out.push_back(iv);  // wholly after: iv goes first
      placed = true;
      out.push_back(e);
    } else {  // overlaps or touches: absorb into iv
      iv.x0 = std::min(iv.x0, e.x0);
      iv.x1 = std::max(iv.x1, e.x1);
    }
  }
  if (!placed) out.push_back(iv);
  ext = std::move(out);
}

void ManifestSceneBinding::noteLiveAppend(Rows& rows, const float* xs, std::size_t n) {
  if (n == 0) return;
  double lo = xs[0], hi = xs[0];
  for (std::size_t i = 0; i < n; ++i) {
    lo = std::min(lo, static_cast<double>(xs[i]));
    hi = std::max(hi, static_cast<double>(xs[i]));
  }
  // Live data is contiguous with the live data before it: it closes the space
  // between the previous live end and its own first row.
  const double start = rows.hasLiveEnd ? std::min(lo, rows.liveEnd) : lo;
  // ENC-1718: x is the bar ordinal (D9), and a record discovers its whole bar
  // [x, x + 1) — so live bars up to 99 and a region [100, 110) touch, with no
  // undiscovered sliver (99, 100) between them (ENC-1717's open question).
  const double end = hi + 1.0;
  addExtent(rows.extents, XInterval{start, end});
  rows.liveEnd = rows.hasLiveEnd ? std::max(rows.liveEnd, end) : end;
  rows.hasLiveEnd = true;
}

void ManifestSceneBinding::noteLiveKeyed(Rows& rows, const float* steps, std::size_t n) {
  if (n == 0) return;
  bool tail = false;
  double tailHi = 0.0;
  for (std::size_t i = 0; i < n; ++i) {
    const double s = steps[i];
    if (rows.hasLiveEnd && s < rows.liveEnd) {
      addExtent(rows.extents, XInterval{s, s + 1.0});  // a correction: its own step only
      continue;
    }
    tailHi = tail ? std::max(tailHi, s) : s;
    tail = true;
  }
  if (!tail) return;
  if (!rows.hasLiveEnd) {
    // The first live data: each record discovers its own step (a gap inside
    // the first frame stays undiscovered, and is asked for).
    for (std::size_t i = 0; i < n; ++i)
      addExtent(rows.extents, XInterval{static_cast<double>(steps[i]),
                                        static_cast<double>(steps[i]) + 1.0});
  } else {
    addExtent(rows.extents, XInterval{rows.liveEnd, tailHi + 1.0});
  }
  rows.liveEnd = rows.hasLiveEnd ? std::max(rows.liveEnd, tailHi + 1.0) : tailHi + 1.0;
  rows.hasLiveEnd = true;
}

// ENC-1718 — hand the newest live bar of every discovered source to the view,
// so a follow pin under an open canvas is the live edge (ViewInputState).
void ManifestSceneBinding::noteLiveEdge() {
  if (!manifest_) return;
  bool has = false;
  double edge = 0.0;
  for (const auto& d : manifest_->model().discover) {
    auto it = rows_.find(d.sourceId);
    if (it == rows_.end() || !it->second.hasLiveEnd) continue;
    const double e = it->second.liveEnd - 1.0;  // liveEnd is exclusive, one bar on
    edge = has ? std::max(edge, e) : e;
    has = true;
  }
  if (!has) return;
  ViewInputState in = manifest_->viewInput();
  in.hasLiveEdge = true;
  in.liveEdge = edge;
  manifest_->setViewInput(in);
}

std::vector<ManifestSceneBinding::XInterval> ManifestSceneBinding::discoveredExtents(
    const std::string& sourceId) const {
  auto it = rows_.find(sourceId);
  return it == rows_.end() ? std::vector<XInterval>{} : it->second.extents;
}

ManifestResult ManifestSceneBinding::replaceRows(std::vector<Replacement>& repl,
                                                bool liveAppend, bool refold) {
  const ViewInputState viewBefore = manifest_->viewInput();
  std::vector<std::size_t> oldCount;
  for (auto& rp : repl) {
    // ENC-1721's bucket index maps x -> ROW; the rows are about to move (or,
    // on a failure, move back), so it is rebuilt lazily from row 0.
    bucketIndex_.erase(rp.src->id);
    for (std::size_t c = 0; c < rp.src->columns.size(); ++c)
      columns_[rp.src->columns[c].bufferId].swap(rp.cols[c]);  // rp.cols now holds the old
    auto& rows = rows_[rp.src->id];
    oldCount.push_back(rows.count);
    rows.count = rp.rows;
  }
  auto restore = [&]() {
    for (std::size_t i = 0; i < repl.size(); ++i) {
      auto& rp = repl[i];
      for (std::size_t c = 0; c < rp.src->columns.size(); ++c)
        columns_[rp.src->columns[c].bufferId].swap(rp.cols[c]);
      rows_[rp.src->id].count = oldCount[i];
    }
  };
  // rebuild(), split: reconcile() must pass BEFORE the manifest is told the
  // rows moved, so a refusal there leaves every scale, fit and view as it was
  // (review fix — rowsChanged() resets them).
  refusedBeforeWrite_ = false;
  if (ManifestResult r = reconcile(); !r.ok()) {
    refusedBeforeWrite_ = true;
    restore();
    return r;
  }
  // ENC-1784: a held row whose VALUE changed invalidates every running fold
  // (auto-domains, lifetime fits, the X reference only ever widen or keep their
  // anchor). Fold from row 0 on a fresh load of the same manifest, as
  // appendRows does for ENC-1721's rewrites, so the result is what one full
  // build over the new columns draws. `prev` keeps the sources `repl` points
  // into alive until the call returns.
  std::unique_ptr<Manifest> prev;
  if (refold) {
    auto fresh = std::make_unique<Manifest>();
    if (fresh->load(json_).ok()) {
      if (hasXWindow_) fresh->setVisibleXWindow(xWindow0_, xWindow1_);
      fresh->setViewInput(viewBefore);
      prev = std::move(manifest_);
      manifest_ = std::move(fresh);
    } else {
      manifest_->resetIncremental();  // unreachable (json_ loaded before)
    }
  }
  for (std::size_t i = 0; i < repl.size(); ++i)
    manifest_->rowsChanged(repl[i].src->tableId, refold ? 0 : repl[i].fromRow,
                           repl[i].rows < oldCount[i], liveAppend);
  ManifestResult r = manifest_->update(columnSource(), store_, idBase_ + 16);
  if (r.ok()) r = sync(*manifest_);
  if (r.ok()) return r;
  restore();
  recoverView(viewBefore);  // the manifest state moved: reload and repack
  return r;
}

ManifestSceneBinding::RegionResult ManifestSceneBinding::ingestRegion(
    const std::string& stream, double x0, double x1, const std::uint8_t* records,
    std::size_t len) {
  RegionResult out;
  auto refuse = [&](ManifestStatus st, std::string msg) {
    out.result = fail(st, "ingestRegion: " + std::move(msg));
    out.ingestedRecords = out.replacedRows = 0;
    out.firstChangedRow = static_cast<std::size_t>(-1);
    return out;
  };
  if (auto f = refuseInFrame("ingestRegion"); !f.ok()) {
    out.result = f;
    return out;
  }
  if (!manifest_)
    return refuse(ManifestStatus::MissingSection, "no manifest is loaded (call loadManifest first)");
  if (!std::isfinite(x0) || !std::isfinite(x1) || !(x1 > x0)) {
    return refuse(ManifestStatus::BadParam,
                  "the region [" + num(x0) + ", " + num(x1) +
                      ") is not a finite, non-empty span (x0 < x1)");
  }
  const StreamSchema* schema = streamSchemaByName(stream);
  if (!schema) {
    return refuse(ManifestStatus::DanglingRef,
                  "no stream schema is registered for stream '" + stream + "'");
  }
  std::vector<const ManifestModel::Source*> bound;
  for (const auto& src : manifest_->model().sources)
    if (src.stream == stream) bound.push_back(&src);
  if (bound.empty()) {
    return refuse(ManifestStatus::DanglingRef,
                  "no source of the loaded manifest uses stream '" + stream + "'");
  }
  if (schema->keyed()) {
    // ENC-1785 (SPEC D-l, D-z): a keyed stream's region is a range over its
    // keys. One region form: refuse [x0, x1) rather than guess a key for it.
    return refuse(ManifestStatus::BadParam,
                  "stream '" + stream + "' is in the KEYED layout: its region is a range "
                  "over its keys, not [x0, x1) — answer it with ingestRegionRanges(stream, "
                  "ranges, records), the ranges as the request carried them");
  }
  // ENC-1718: this reply answers every request it overlaps — accepted or
  // refused, whole or partial. A request is retired whole, so whatever the
  // reply did not discover is asked for again, never left in flight forever.
  for (const auto* src : bound) retireOverlapping(src->id, x0, x1);
  if (!records && len != 0) return refuse(ManifestStatus::BadParam, "null records");
  const std::size_t stride = schema->strideBytes();
  const std::size_t lanes = stride / 4;
  if (len % stride != 0) {
    return refuse(ManifestStatus::BadParam,
                  std::to_string(len) + " bytes are not whole records of " +
                      std::to_string(stride) + " bytes ([x] + " +
                      std::to_string(schema->fields.size()) + " f32 fields)");
  }
  const std::size_t m = len / stride;
  auto lane = [&](std::size_t rec, std::size_t l) {
    float f;
    std::memcpy(&f, records + rec * stride + 4 * l, 4);
    return f;
  };
  for (std::size_t r = 0; r < m; ++r) {
    for (std::size_t l = 0; l < lanes; ++l) {
      if (!std::isfinite(lane(r, l))) {
        return refuse(ManifestStatus::BadParam,
                      "record " + std::to_string(r) + " lane '" +
                          (l == 0 ? std::string("x") : schema->fields[l - 1]) +
                          "' is not finite (a bucket missing a value is withheld, never "
                          "sent as NaN)");
      }
    }
    const double x = lane(r, 0);
    if (!(x >= x0 && x < x1)) {
      return refuse(ManifestStatus::BadParam,
                    "record " + std::to_string(r) + " has x " + num(x) +
                        ", outside the region [" + num(x0) + ", " + num(x1) + ")");
    }
  }
  // The held rows of every bound source are sorted by x: appendRows merges any
  // append that is not a tail write (ENC-1717 review fix).

  // The region's records in x order (stable: equal x keep their arrival order).
  std::vector<std::size_t> order(m);
  for (std::size_t i = 0; i < m; ++i) order[i] = i;
  std::stable_sort(order.begin(), order.end(),
                   [&](std::size_t a, std::size_t b) { return lane(a, 0) < lane(b, 0); });
  std::vector<float> regionX(m);
  for (std::size_t i = 0; i < m; ++i) regionX[i] = lane(order[i], 0);

  std::vector<Replacement> repl;
  std::size_t replaced = 0;
  std::size_t firstChanged = static_cast<std::size_t>(-1);
  for (const auto* src : bound) {
    const Id xb = xColumnOf(*src);
    auto xit = columns_.find(xb);
    const std::size_t n = xit == columns_.end() ? 0 : xit->second.size() / 4;
    std::vector<float> heldX(n);
    if (n) std::memcpy(heldX.data(), xit->second.data(), 4 * n);

    // Merge: a held row at an x the region carries is superseded; the rest
    // interleave by x. Each entry is (fromRegion, index).
    std::vector<std::pair<bool, std::size_t>> merged;
    merged.reserve(n + m);
    std::size_t i = 0, j = 0, dropped = 0;
    while (i < n || j < m) {
      if (i < n && std::binary_search(regionX.begin(), regionX.end(), heldX[i])) {
        ++i;
        ++dropped;
        continue;
      }
      if (j < m && (i >= n || regionX[j] < heldX[i])) {
        merged.emplace_back(true, j++);
      } else {
        merged.emplace_back(false, i++);
      }
    }
    std::size_t from = 0;
    while (from < merged.size() && from < n && !merged[from].first &&
           merged[from].second == from)
      ++from;
    if (from == merged.size() && merged.size() == n) continue;  // nothing moved

    Replacement rp;
    rp.src = src;
    rp.rows = merged.size();
    rp.fromRow = from;
    rp.cols.resize(src->columns.size());
    for (std::size_t c = 0; c < src->columns.size(); ++c) {
      const std::string& name = src->columns[c].name;
      const int l = name == "x" ? 0 : schema->laneOf(name);
      if (l < 0) {  // unreachable: checkStreamBinding guards it
        return refuse(ManifestStatus::UnknownColumn,
                      "source '" + src->id + "' column '" + name +
                          "' is not a field of the stream");
      }
      const auto hit = columns_.find(src->columns[c].bufferId);
      const std::uint8_t* held = hit == columns_.end() ? nullptr : hit->second.data();
      auto& dst = rp.cols[c];
      dst.resize(4 * merged.size());
      for (std::size_t k = 0; k < merged.size(); ++k) {
        const auto [fromRegion, idx] = merged[k];
        const std::uint8_t* p =
            fromRegion ? records + order[idx] * stride + 4 * static_cast<std::size_t>(l)
                       : held + 4 * idx;
        std::memcpy(dst.data() + 4 * k, p, 4);
      }
    }
    replaced += dropped;
    firstChanged = std::min(firstChanged, from);
    repl.push_back(std::move(rp));
  }

  if (!repl.empty()) {
    ManifestResult r = replaceRows(repl);
    if (!r.ok()) {
      r.message = "ingestRegion: " + r.message;
      out.result = r;
      return out;
    }
  }
  // Discovered — with or without records (discovered-and-empty, SPEC §2.3).
  for (const auto* src : bound) {
    addExtent(rows_[src->id].extents, XInterval{x0, x1});
  }
  out.ingestedRecords = m * bound.size();
  out.parsedRecords = m;  // ENC-1929: before the fan-out
  out.replacedRows = replaced;
  out.firstChangedRow = firstChanged;
  // ENC-1718: the region may lie outside a discover.bound@1 (a late reply).
  if (ManifestResult r = discoverStep(); !r.ok()) out.result = r;
  return out;
}

// ===========================================================================
// ENC-1785 — a region over N keys (chart-fill SPEC D-g, D-l, D-s (i), (ii))
// ENC-1884 — and the same reply in parts: records per chunk, then the answer
// ===========================================================================
ManifestResult ManifestSceneBinding::parseRegionRanges(const char* who, const std::string& stream,
                                                       const std::string& rangesJson,
                                                       std::vector<KeyRange>& ranges) const {
  const StreamSchema* schema = streamSchemaByName(stream);
  if (!schema) {
    return fail(ManifestStatus::DanglingRef, std::string(who) +
                                                 ": no stream schema is registered for stream '" +
                                                 stream + "'");
  }
  if (ManifestResult r = parseKeyRanges(rangesJson, *schema, ranges); !r.ok())
    return fail(r.status, std::string(who) + ": " + r.message);
  return {};
}

ManifestSceneBinding::RegionResult ManifestSceneBinding::ingestRegionRanges(
    const std::string& stream, const std::string& rangesJson, const std::uint8_t* records,
    std::size_t len) {
  RegionResult out;
  if (auto f = refuseInFrame("ingestRegionRanges"); !f.ok()) {
    out.result = f;
    return out;
  }
  std::vector<KeyRange> ranges;
  if (ManifestResult r = parseRegionRanges("ingestRegionRanges", stream, rangesJson, ranges);
      !r.ok()) {
    out.result = r;
    return out;
  }
  return ingestRegion(stream, ranges, records, len);
}

ManifestSceneBinding::RegionResult ManifestSceneBinding::addRegionRecords(
    const std::string& stream, const std::string& rangesJson, const std::uint8_t* records,
    std::size_t len) {
  RegionResult out;
  if (auto f = refuseInFrame("addRegionRecords"); !f.ok()) {
    out.result = f;
    return out;
  }
  std::vector<KeyRange> ranges;
  if (ManifestResult r = parseRegionRanges("addRegionRecords", stream, rangesJson, ranges);
      !r.ok()) {
    out.result = r;
    return out;
  }
  return addRegionRecords(stream, ranges, records, len);
}

ManifestSceneBinding::RegionResult ManifestSceneBinding::answerRegion(
    const std::string& stream, const std::string& rangesJson) {
  RegionResult out;
  if (auto f = refuseInFrame("answerRegion"); !f.ok()) {
    out.result = f;
    return out;
  }
  std::vector<KeyRange> ranges;
  if (ManifestResult r = parseRegionRanges("answerRegion", stream, rangesJson, ranges); !r.ok()) {
    out.result = r;
    return out;
  }
  return answerRegion(stream, ranges);
}

// ENC-1916 — the JSON forms naming their requests.
ManifestSceneBinding::RegionResult ManifestSceneBinding::ingestRegionRanges(
    const std::string& stream, const std::string& rangesJson, const std::uint8_t* records,
    std::size_t len, const std::string& idsJson) {
  RegionResult out;
  if (auto f = refuseInFrame("ingestRegionRanges"); !f.ok()) {
    out.result = f;
    return out;
  }
  std::vector<KeyRange> ranges;
  if (ManifestResult r = parseRegionRanges("ingestRegionRanges", stream, rangesJson, ranges);
      !r.ok()) {
    out.result = r;
    return out;
  }
  RequestIds ids;
  if (ManifestResult r = parseRequestIds("ingestRegionRanges", idsJson, ids); !r.ok()) {
    out.result = r;
    return out;
  }
  return ingestRegion(stream, ranges, records, len, ids);
}

ManifestSceneBinding::RegionResult ManifestSceneBinding::addRegionRecords(
    const std::string& stream, const std::string& rangesJson, const std::uint8_t* records,
    std::size_t len, const std::string& idsJson) {
  RegionResult out;
  if (auto f = refuseInFrame("addRegionRecords"); !f.ok()) {
    out.result = f;
    return out;
  }
  std::vector<KeyRange> ranges;
  if (ManifestResult r = parseRegionRanges("addRegionRecords", stream, rangesJson, ranges);
      !r.ok()) {
    out.result = r;
    return out;
  }
  RequestIds ids;
  if (ManifestResult r = parseRequestIds("addRegionRecords", idsJson, ids); !r.ok()) {
    out.result = r;
    return out;
  }
  return addRegionRecords(stream, ranges, records, len, ids);
}

ManifestSceneBinding::RegionResult ManifestSceneBinding::answerRegion(
    const std::string& stream, const std::string& rangesJson, const std::string& idsJson) {
  RegionResult out;
  if (auto f = refuseInFrame("answerRegion"); !f.ok()) {
    out.result = f;
    return out;
  }
  std::vector<KeyRange> ranges;
  if (ManifestResult r = parseRegionRanges("answerRegion", stream, rangesJson, ranges); !r.ok()) {
    out.result = r;
    return out;
  }
  RequestIds ids;
  if (ManifestResult r = parseRequestIds("answerRegion", idsJson, ids); !r.ok()) {
    out.result = r;
    return out;
  }
  return answerRegion(stream, ranges, ids);
}

ManifestResult ManifestSceneBinding::planRegion(const char* who, const std::string& stream,
                                                const std::vector<KeyRange>& ranges,
                                                RegionPlan& plan) const {
  auto refuse = [&](ManifestStatus st, std::string msg) {
    return fail(st, std::string(who) + ": " + std::move(msg));
  };
  if (auto f = refuseInFrame(who); !f.ok()) return f;
  if (!manifest_)
    return refuse(ManifestStatus::MissingSection, "no manifest is loaded (call loadManifest first)");
  const StreamSchema* schema = streamSchemaByName(stream);
  if (!schema) {
    return refuse(ManifestStatus::DanglingRef,
                  "no stream schema is registered for stream '" + stream + "'");
  }
  if (!schema->keyed()) {
    return refuse(ManifestStatus::BadParam,
                  "stream '" + stream + "' is in the [x][fields] layout: it has no keys to "
                  "range over — answer it with ingestRegion(stream, x0, x1, records)");
  }
  // A range built in C++ (not through parseKeyRanges) is held to the same rules.
  {
    std::vector<bool> named(schema->keys.size(), false);
    for (const KeyRange& r : ranges) {
      if (r.key < 0 || static_cast<std::size_t>(r.key) >= schema->keys.size() ||
          schema->keys[static_cast<std::size_t>(r.key)].name != r.name ||
          schema->keys[static_cast<std::size_t>(r.key)].dtype != r.dtype)
        return refuse(ManifestStatus::BadParam,
                      "range over '" + r.name + "' names no key of stream '" + stream + "'");
      const StreamKey& k = schema->keys[static_cast<std::size_t>(r.key)];
      if (k.kind != StreamKey::Kind::Ordered)
        return refuse(ManifestStatus::BadParam,
                      "key '" + r.name + "' is CATEGORICAL, so not rangeable");
      if (named[static_cast<std::size_t>(r.key)])
        return refuse(ManifestStatus::BadParam, "key '" + r.name + "' is named twice");
      named[static_cast<std::size_t>(r.key)] = true;
      const bool bad = k.dtype == StreamKey::Dtype::Int64
                           ? r.lo.i > r.hi.i
                           : !(std::isfinite(r.lo.f) && std::isfinite(r.hi.f) && r.lo.f <= r.hi.f);
      if (bad)
        return refuse(ManifestStatus::BadParam,
                      "the range over '" + r.name + "' is not a finite [lo, hi] with lo <= hi");
    }
  }
  plan = RegionPlan{};
  plan.schema = schema;
  for (const auto& src : manifest_->model().sources)
    if (src.stream == stream) plan.bound.push_back(&src);
  if (plan.bound.empty()) {
    return refuse(ManifestStatus::DanglingRef,
                  "no source of the loaded manifest uses stream '" + stream + "'");
  }
  // Per bound source with a discover key: the steps this region spans along
  // it, and whether it covers ALL of every other key (then it discovers them).
  for (const auto* src : plan.bound) {
    const StreamKey* k = discoverKeyOf(*src, *schema);
    if (!k || !k->compactOffered) continue;  // checkStreamBinding guarantees both
    RegionAlong a;
    a.sourceId = src->id;
    validSteps(*k, a.n0, a.n1);  // a key not named: every requestable step
    a.discovers = true;
    for (const KeyRange& r : ranges) {
      if (r.name == k->name)
        rangeSteps(*k, r.lo, r.hi, a.n0, a.n1);
      else
        a.discovers = false;  // part of another key's space only
    }
    plan.along.push_back(a);
  }
  return {};
}

// ENC-1718's rule, along the discover key: an answer retires every request it
// overlaps — accepted or refused, whole or partial. A request is retired whole,
// so whatever the reply did not discover is asked for again.
void ManifestSceneBinding::retireRegion(const RegionPlan& plan) {
  for (const RegionAlong& a : plan.along) {
    if (!(a.n1 > a.n0)) continue;
    retireOverlapping(a.sourceId, static_cast<double>(a.n0), static_cast<double>(a.n1));
  }
}

void ManifestSceneBinding::retireOverlapping(const std::string& sourceId, double x0, double x1) {
  auto& fl = inFlight_[sourceId];
  // The pieces it overlaps go, as before ENC-1916. A request of this source
  // whose ASKED space the answer overlaps closes once it has no piece left in
  // flight — including one live data had already covered (review finding).
  fl.erase(std::remove_if(fl.begin(), fl.end(),
                          [&](const Flight& e) { return e.x0 < x1 && x0 < e.x1; }),
           fl.end());
  std::unordered_set<std::uint64_t> left;
  for (const Flight& e : fl) left.insert(e.id);
  for (auto o = open_.begin(); o != open_.end();) {
    const OpenRequest& r = o->second;
    if (r.sourceId == sourceId && r.asked.x0 < x1 && x0 < r.asked.x1 && !left.count(o->first))
      o = open_.erase(o);
    else
      ++o;
  }
}

void ManifestSceneBinding::closeRequests(const std::string& sourceId) {
  for (auto it = open_.begin(); it != open_.end();) {
    if (it->second.sourceId == sourceId)
      it = open_.erase(it);
    else
      ++it;
  }
}

void ManifestSceneBinding::subtractFlights(std::vector<Flight>& fl, XInterval iv) {
  if (!(iv.x1 > iv.x0)) return;
  std::vector<Flight> out;
  out.reserve(fl.size() + 1);
  for (const Flight& e : fl) {
    if (e.x1 <= iv.x0 || iv.x1 <= e.x0) {
      out.push_back(e);
      continue;
    }
    if (e.x0 < iv.x0) {
      Flight l = e;
      l.x1 = iv.x0;
      out.push_back(l);
    }
    if (iv.x1 < e.x1) {
      Flight r = e;
      r.x0 = iv.x1;
      out.push_back(r);
    }
  }
  fl = std::move(out);
}

ManifestResult ManifestSceneBinding::parseRequestIds(const char* who, const std::string& idsJson,
                                                     RequestIds& ids) {
  ids.clear();
  rapidjson::Document d;
  d.Parse(idsJson.c_str(), idsJson.size());
  auto bad = [&](const std::string& why) {
    return fail(ManifestStatus::BadParam,
                std::string(who) + ": the request ids must be a JSON array of the ids " +
                    "takeRegionRequests gave (non-negative integers): " + why);
  };
  if (d.HasParseError() || !d.IsArray()) return bad("'" + idsJson + "' is not a JSON array");
  for (const auto& v : d.GetArray()) {
    if (!v.IsUint64()) return bad("an element is not a non-negative integer");
    ids.push_back(v.GetUint64());
  }
  return {};
}

ManifestResult ManifestSceneBinding::openOf(const char* who, const RegionPlan& plan,
                                            const RequestIds& ids,
                                            std::unordered_set<std::uint64_t>& open) const {
  open.clear();
  if (ids.empty()) {
    return fail(ManifestStatus::BadParam,
                std::string(who) + ": name at least one request id (the ids takeRegionRequests "
                                   "gave), or call the form without ids");
  }
  for (std::uint64_t id : ids) {
    auto it = open_.find(id);
    if (it == open_.end()) continue;
    for (const RegionAlong& a : plan.along)
      if (a.sourceId == it->second.sourceId) open.insert(id);
  }
  return {};
}

void ManifestSceneBinding::retireNamed(
    const RegionPlan& plan, const std::unordered_set<std::uint64_t>& open,
    std::unordered_map<std::string, std::vector<XInterval>>& space) {
  for (const RegionAlong& a : plan.along) {
    auto& sp = space[a.sourceId];
    auto it = inFlight_.find(a.sourceId);
    if (it == inFlight_.end()) continue;
    auto& fl = it->second;
    for (const Flight& e : fl)
      if (open.count(e.id)) addExtent(sp, XInterval{e.x0, e.x1});
    fl.erase(
        std::remove_if(fl.begin(), fl.end(), [&](const Flight& e) { return open.count(e.id); }),
        fl.end());
  }
  for (std::uint64_t id : open) open_.erase(id);
}

// Discovered — with or without records (discovered-and-empty, SPEC D-s (ii)) —
// except LOST steps: chunks were added there and their rows dropped before an
// answer, and no request has asked for them since (ENC-1884 review). An answer
// over them retires its request but leaves them undiscovered, so they are
// asked again; the re-ask (askFor) clears them, and its answer discovers.
// ENC-1916: a named answer discovers only `within`, the space its requests
// still held in flight.
void ManifestSceneBinding::discoverRegion(
    const RegionPlan& plan, const std::unordered_map<std::string, std::vector<XInterval>>* within) {
  for (const RegionAlong& a : plan.along) {
    if (!(a.n1 > a.n0)) continue;
    const XInterval iv{static_cast<double>(a.n0), static_cast<double>(a.n1)};
    auto ch = regionChunks_.find(a.sourceId);
    std::vector<XInterval> pieces{iv};
    if (within) {
      // pieces = iv ∩ within[source]
      std::vector<XInterval> in;
      auto w = within->find(a.sourceId);
      if (w != within->end())
        for (const XInterval& e : w->second) {
          const XInterval c{std::max(e.x0, iv.x0), std::min(e.x1, iv.x1)};
          if (c.x1 > c.x0) addExtent(in, c);
        }
      pieces = std::move(in);
    }
    if (ch != regionChunks_.end()) {
      for (const XInterval& l : ch->second.lost) subtractExtent(pieces, l);
      // This reply has ended. A named one ended only its own requests: another
      // open request's chunks there stay held (review finding, ENC-1916).
      if (within) {
        for (const XInterval& p : pieces) subtractExtent(ch->second.held, p);
      } else {
        subtractExtent(ch->second.held, iv);
      }
      if (ch->second.held.empty() && ch->second.lost.empty()) regionChunks_.erase(ch);
    }
    if (a.discovers)
      for (const XInterval& p : pieces) addExtent(rows_[a.sourceId].extents, p);
  }
}

// The rows of every chunk not yet answered are gone (reload, clear, a changed
// discover key): their steps are lost until asked again.
void ManifestSceneBinding::loseRegionChunks(const std::string& sourceId) {
  auto ch = regionChunks_.find(sourceId);
  if (ch == regionChunks_.end()) return;
  for (const XInterval& h : ch->second.held) addExtent(ch->second.lost, h);
  ch->second.held.clear();
  if (ch->second.lost.empty()) regionChunks_.erase(ch);
}

void ManifestSceneBinding::loseRegionChunks() {
  std::vector<std::string> ids;
  for (const auto& [id, c] : regionChunks_) ids.push_back(id);
  for (const auto& id : ids) loseRegionChunks(id);
}

ManifestResult ManifestSceneBinding::mergeRegionRecords(const char* who, const RegionPlan& plan,
                                                        const std::vector<KeyRange>& ranges,
                                                        const std::uint8_t* records,
                                                        std::size_t len, RegionResult& out) {
  auto refuse = [&](ManifestStatus st, std::string msg) {
    return fail(st, std::string(who) + ": " + std::move(msg));
  };
  if (!records && len != 0) return refuse(ManifestStatus::BadParam, "null records");
  const StreamSchema& schema = *plan.schema;
  KeyedColumns kc;
  if (ManifestResult r = decodeKeyedRecords(schema, records, len, kc); !r.ok())
    return refuse(r.status, r.message);
  for (std::size_t row = 0; row < kc.count; ++row) {
    std::string why;
    if (!insideRanges(kc, row, ranges, &why))
      return refuse(ManifestStatus::BadParam, "record " + std::to_string(row) + ": " + why);
  }
  std::vector<KeyedIn> ins;
  for (const auto* src : plan.bound) {
    ins.push_back(KeyedIn{src, src->id, schema.keys, {}, {}, {}, {}});
    ins.back().cols.resize(src->columns.size());
    if (ManifestResult r = gatherKeyed(schema, kc, ins.back()); !r.ok())
      return refuse(r.status, "source '" + src->id + "': " + r.message);
  }
  KeyedOutcome ko;
  if (kc.count) {
    ManifestResult r = mergeKeyed(ins, /*live=*/false, ko);
    if (!r.ok()) {
      r.message = std::string(who) + ": " + r.message;
      return r;
    }
  }
  out.ingestedRecords = kc.count * plan.bound.size();
  out.parsedRecords = kc.count;  // ENC-1929: before the fan-out
  out.replacedRows = ko.rewritten;
  out.firstChangedRow = ko.firstChanged;
  return {};
}

ManifestSceneBinding::RegionResult ManifestSceneBinding::ingestRegion(
    const std::string& stream, const std::vector<KeyRange>& ranges, const std::uint8_t* records,
    std::size_t len) {
  return regionWhole(stream, ranges, records, len, nullptr);
}

ManifestSceneBinding::RegionResult ManifestSceneBinding::ingestRegion(
    const std::string& stream, const std::vector<KeyRange>& ranges, const std::uint8_t* records,
    std::size_t len, const RequestIds& ids) {
  return regionWhole(stream, ranges, records, len, &ids);
}

ManifestSceneBinding::RegionResult ManifestSceneBinding::addRegionRecords(
    const std::string& stream, const std::vector<KeyRange>& ranges, const std::uint8_t* records,
    std::size_t len) {
  return regionChunk(stream, ranges, records, len, nullptr);
}

ManifestSceneBinding::RegionResult ManifestSceneBinding::addRegionRecords(
    const std::string& stream, const std::vector<KeyRange>& ranges, const std::uint8_t* records,
    std::size_t len, const RequestIds& ids) {
  return regionChunk(stream, ranges, records, len, &ids);
}

ManifestSceneBinding::RegionResult ManifestSceneBinding::answerRegion(
    const std::string& stream, const std::vector<KeyRange>& ranges) {
  return regionAnswer(stream, ranges, nullptr);
}

ManifestSceneBinding::RegionResult ManifestSceneBinding::answerRegion(
    const std::string& stream, const std::vector<KeyRange>& ranges, const RequestIds& ids) {
  return regionAnswer(stream, ranges, &ids);
}

// ENC-1916: with ids, a reply whose requests are all closed is ignored whole;
// otherwise it retires exactly its open requests and discovers only the space
// they held in flight.
ManifestSceneBinding::RegionResult ManifestSceneBinding::regionWhole(
    const std::string& stream, const std::vector<KeyRange>& ranges, const std::uint8_t* records,
    std::size_t len, const RequestIds* ids) {
  RegionResult out;
  RegionPlan plan;
  if (ManifestResult r = planRegion("ingestRegion", stream, ranges, plan); !r.ok()) {
    out.result = r;
    return out;
  }
  std::unordered_map<std::string, std::vector<XInterval>> space;
  if (ids) {
    std::unordered_set<std::uint64_t> open;
    if (ManifestResult r = openOf("ingestRegion", plan, *ids, open); !r.ok()) {
      out.result = r;
      return out;
    }
    if (open.empty()) {
      out.stale = true;
      return out;
    }
    retireNamed(plan, open, space);
  } else {
    retireRegion(plan);
  }
  if (ManifestResult r = mergeRegionRecords("ingestRegion", plan, ranges, records, len, out);
      !r.ok()) {
    // A refusal here has retired requests: run the discover step so what it
    // retired is asked for again at once, not on the next unrelated change
    // (review finding, ENC-1785). Nothing was merged or discovered.
    out = RegionResult{};
    out.result = r;
    (void)discoverStep();
    return out;
  }
  discoverRegion(plan, ids ? &space : nullptr);
  if (ManifestResult r = discoverStep(); !r.ok()) out.result = r;
  return out;
}

ManifestSceneBinding::RegionResult ManifestSceneBinding::regionChunk(
    const std::string& stream, const std::vector<KeyRange>& ranges, const std::uint8_t* records,
    std::size_t len, const RequestIds* ids) {
  RegionResult out;
  RegionPlan plan;
  if (ManifestResult r = planRegion("addRegionRecords", stream, ranges, plan); !r.ok()) {
    out.result = r;
    return out;
  }
  if (ids) {
    std::unordered_set<std::uint64_t> open;
    if (ManifestResult r = openOf("addRegionRecords", plan, *ids, open); !r.ok()) {
      out.result = r;
      return out;
    }
    if (open.empty()) {  // a chunk of a superseded reply: never applied
      out.stale = true;
      return out;
    }
  }
  if (ManifestResult r = mergeRegionRecords("addRegionRecords", plan, ranges, records, len, out);
      !r.ok()) {
    out = RegionResult{};
    out.result = r;
    return out;
  }
  // Remember the steps this chunk's region spans, until its answer: if their
  // rows are dropped first, the answer must not discover them (discoverRegion).
  if (out.ingestedRecords) {
    for (const RegionAlong& a : plan.along)
      if (a.n1 > a.n0)
        addExtent(regionChunks_[a.sourceId].held,
                  XInterval{static_cast<double>(a.n0), static_cast<double>(a.n1)});
  }
  // The data moved (and with it, maybe, a followed view): run the discover step
  // like every other ingest. The region's own requests are still in flight, so
  // it asks for none of its space again.
  if (ManifestResult r = discoverStep(); !r.ok()) out.result = r;
  return out;
}

ManifestSceneBinding::RegionResult ManifestSceneBinding::regionAnswer(
    const std::string& stream, const std::vector<KeyRange>& ranges, const RequestIds* ids) {
  RegionResult out;
  RegionPlan plan;
  if (ManifestResult r = planRegion("answerRegion", stream, ranges, plan); !r.ok()) {
    out.result = r;
    return out;
  }
  if (ids) {
    std::unordered_set<std::uint64_t> open;
    if (ManifestResult r = openOf("answerRegion", plan, *ids, open); !r.ok()) {
      out.result = r;
      return out;
    }
    if (open.empty()) {  // the answer of a superseded reply: never applied
      out.stale = true;
      return out;
    }
    std::unordered_map<std::string, std::vector<XInterval>> space;
    retireNamed(plan, open, space);
    discoverRegion(plan, &space);
  } else {
    retireRegion(plan);
    discoverRegion(plan);
  }
  if (ManifestResult r = discoverStep(); !r.ok()) out.result = r;
  return out;
}

ManifestSceneBinding::EvictResult ManifestSceneBinding::evictOutside(
    const std::string& sourceId, double x0, double x1) {
  EvictResult out;
  auto refuse = [&](ManifestStatus st, std::string msg) {
    out.result = fail(st, "evictOutside: " + std::move(msg));
    out.evictedRows = 0;
    return out;
  };
  if (auto f = refuseInFrame("evictOutside"); !f.ok()) {
    out.result = f;
    return out;
  }
  if (!manifest_)
    return refuse(ManifestStatus::MissingSection, "no manifest is loaded (call loadManifest first)");
  const ManifestModel::Source* src = manifest_->model().source(sourceId);
  if (!src)
    return refuse(ManifestStatus::DanglingRef,
                  "'" + sourceId + "' is not a data source of the loaded manifest");
  if (played(sourceId)) {  // ENC-1795 (LIMITATIONS.md DC-L-1795)
    return refuse(ManifestStatus::BadParam,
                  "source '" + sourceId + "' is played (" +
                      manifest_->model().play.instruction +
                      "): it keeps every frame it has merged, and eviction is not "
                      "defined over that state");
  }
  const Id xb = laneColumnOf(*src);  // ENC-1785: a keyed source's discover key
  if (!xb) {
    return refuse(ManifestStatus::BadParam,
                  "source '" + sourceId + "' has no x lane (only a source.stream@1 "
                  "source holds discovered space; a keyed one only with a discover unit)");
  }
  if (!std::isfinite(x0) || !std::isfinite(x1) || !(x1 > x0)) {
    return refuse(ManifestStatus::BadParam,
                  "the bound [" + num(x0) + ", " + num(x1) +
                      ") is not a finite, non-empty span (x0 < x1)");
  }
  auto xit = columns_.find(xb);
  const std::size_t n = xit == columns_.end() ? 0 : xit->second.size() / 4;
  std::vector<std::size_t> keep;
  keep.reserve(n);
  for (std::size_t i = 0; i < n; ++i) {
    float x;
    std::memcpy(&x, xit->second.data() + 4 * i, 4);
    if (static_cast<double>(x) >= x0 && static_cast<double>(x) < x1) keep.push_back(i);
  }
  if (keep.size() != n) {
    std::size_t from = 0;
    while (from < keep.size() && keep[from] == from) ++from;
    std::vector<Replacement> repl(1);
    Replacement& rp = repl[0];
    rp.src = src;
    rp.rows = keep.size();
    rp.fromRow = from;
    rp.cols.resize(src->columns.size());
    for (std::size_t c = 0; c < src->columns.size(); ++c) {
      const auto hit = columns_.find(src->columns[c].bufferId);
      auto& dst = rp.cols[c];
      dst.resize(4 * keep.size());
      for (std::size_t k = 0; k < keep.size(); ++k)
        std::memcpy(dst.data() + 4 * k, hit->second.data() + 4 * keep[k], 4);
    }
    const bool keyed = src->keyed();
    ManifestResult r = replaceRows(repl);
    if (!r.ok()) {
      r.message = "evictOutside: " + r.message;
      out.result = r;
      return out;
    }
    // ENC-1785: the per-key merge state is parallel to the rows; drop the same.
    if (keyed) {
      auto ks = keyed_.find(sourceId);
      if (ks != keyed_.end() && ks->second.keys.size() == n) {
        KeyedState next;
        next.declared = ks->second.declared;
        next.keys.reserve(keep.size());
        next.wm.reserve(keep.size());
        for (std::size_t k : keep) {
          next.keys.push_back(std::move(ks->second.keys[k]));
          next.wm.push_back(ks->second.wm[k]);
        }
        ks->second = std::move(next);
      }
    }
  }
  // Clip the discovered space to the bound.
  Rows& rows = rows_[sourceId];
  std::vector<XInterval> clipped;
  for (const XInterval& e : rows.extents) {
    const XInterval c{std::max(e.x0, x0), std::min(e.x1, x1)};
    if (c.x1 > c.x0) clipped.push_back(c);
  }
  rows.extents = std::move(clipped);
  // ENC-1884 (review): chunks added and not yet answered lose their rows
  // outside the bound too; their answer must not discover those steps.
  if (auto ch = regionChunks_.find(sourceId); ch != regionChunks_.end()) {
    RegionChunks& c = ch->second;
    std::vector<XInterval> outside = c.held;
    subtractExtent(outside, XInterval{x0, x1});
    for (const XInterval& o : outside) {
      addExtent(c.lost, o);
      subtractExtent(c.held, o);
    }
  }
  out.evictedRows = n - keep.size();
  return out;
}

// ===========================================================================
// ENC-1718 — the discover.* policy (SPEC D10, §2.3)
// ===========================================================================
// Remove `iv` from an ascending list of disjoint intervals.
void ManifestSceneBinding::subtractExtent(std::vector<XInterval>& ext, XInterval iv) {
  if (!(iv.x1 > iv.x0)) return;
  std::vector<XInterval> out;
  out.reserve(ext.size() + 1);
  for (const XInterval& e : ext) {
    if (e.x1 <= iv.x0 || iv.x1 <= e.x0) {
      out.push_back(e);
      continue;
    }
    if (e.x0 < iv.x0) out.push_back(XInterval{e.x0, iv.x0});
    if (iv.x1 < e.x1) out.push_back(XInterval{iv.x1, e.x1});
  }
  ext = std::move(out);
}

std::vector<ManifestSceneBinding::RegionRequest> ManifestSceneBinding::takeRegionRequests() {
  std::vector<RegionRequest> out;
  out.swap(queue_);
  return out;
}

std::string ManifestSceneBinding::takeRegionRequestsJson() {
  auto esc = [](const std::string& s) {
    std::string o;
    for (char c : s) {
      if (c == '"' || c == '\\') {
        o += '\\';
        o += c;
      } else if (static_cast<unsigned char>(c) < 0x20) {
        o += ' ';
      } else {
        o += c;
      }
    }
    return o;
  };
  // Exact: a host echoes x0/x1 back into ingestRegion, so they must round-trip.
  auto exact = [](double v) {
    char buf[40];
    std::snprintf(buf, sizeof buf, "%.17g", v);
    return std::string(buf);
  };
  std::string out = "[";
  for (const RegionRequest& q : takeRegionRequests()) {
    if (out.size() > 1) out += ",";
    out += R"({"id":)" + std::to_string(q.id) + R"(,"source":")" + esc(q.source) +
           R"(","stream":")" + esc(q.stream) + R"(","x0":)" + exact(q.x0) + R"(,"x1":)" +
           exact(q.x1);
    // ENC-1785: a KEYED request's ranges, as protojson KeyRange (treaty).
    if (!q.ranges.empty()) out += R"(,"ranges":)" + keyRangesJson(q.ranges);
    out += "}";
  }
  return out + "]";
}

std::vector<ManifestSceneBinding::XInterval> ManifestSceneBinding::regionsInFlight(
    const std::string& sourceId) const {
  std::vector<XInterval> out;
  auto it = inFlight_.find(sourceId);
  if (it != inFlight_.end())
    for (const Flight& f : it->second) out.push_back(XInterval{f.x0, f.x1});
  return out;
}

// Queue one region request per piece of [w0, w1) (discover-axis steps) not in
// `known`, snapped out to whole bars, and hold each in flight. A keyed request
// carries the discover key's range, inclusive, in its own units.
void ManifestSceneBinding::askFor(const std::string& sourceId, const ManifestModel::Source& src,
                                  const StreamSchema& sch, const StreamKey* key,
                                  const std::vector<XInterval>& known, double w0, double w1) {
  std::vector<XInterval> want{XInterval{w0, w1}};
  for (const XInterval& e : known) subtractExtent(want, e);
  // Whole bars: snap each piece outward, merging any two that then touch.
  std::vector<XInterval> snapped;
  for (const XInterval& w : want)
    addExtent(snapped, XInterval{std::floor(w.x0), std::ceil(w.x1)});
  for (const XInterval& w : snapped) {
    RegionRequest q;
    q.id = nextRequestId_++;
    q.source = sourceId;
    q.stream = src.stream;
    q.x0 = w.x0;
    q.x1 = w.x1;
    if (key) {
      // SPEC D-s (i): the discover key's range, inclusive, in its own units;
      // every other key left out, so all of it is asked for.
      KeyRange kr;
      kr.key = sch.keyIndex(key->name);
      kr.name = key->name;
      kr.dtype = key->dtype;
      kr.lo = stepValue(*key, static_cast<std::int64_t>(w.x0));
      kr.hi = stepValue(*key, static_cast<std::int64_t>(w.x1) - 1);
      q.ranges.push_back(std::move(kr));
    }
    // Unmerged: each request is retired whole by the reply that answers it.
    Flight f;
    f.x0 = w.x0;
    f.x1 = w.x1;
    f.id = q.id;
    inFlight_[sourceId].push_back(f);
    open_[q.id] = OpenRequest{sourceId, w};  // ENC-1916
    queue_.push_back(std::move(q));
    // ENC-1884: asked anew, so its answer may discover it (regionChunks_).
    if (auto ch = regionChunks_.find(sourceId); ch != regionChunks_.end()) {
      subtractExtent(ch->second.lost, w);
      if (ch->second.held.empty() && ch->second.lost.empty()) regionChunks_.erase(ch);
    }
  }
}

ManifestResult ManifestSceneBinding::discoverStep() {
  if (!manifest_) return {};
  const ManifestModel& model = manifest_->model();
  if (model.discover.empty()) return {};
  // ENC-1786 (chart-fill SPEC D-s (iv)): a declared STARTING RANGE is asked
  // once per load, as soon as the stream's schema is known — before any data,
  // and whatever the X window is (before data it is the scale's placeholder,
  // not a place in the stream, so it plays no part here).
  for (const auto& d : model.discover) {
    if (!d.started || startAsked_.count(d.sourceId)) continue;
    const ManifestModel::Source* src = model.source(d.sourceId);
    const StreamSchema* sch = src ? streamSchemaByName(src->stream) : nullptr;
    if (!sch) continue;  // nothing can answer yet: asked when the schema arrives
    const StreamKey* key = src->keyed() ? discoverKeyOf(*src, *sch) : nullptr;
    if (src->keyed() && (!key || !key->compactOffered)) continue;  // binding refuses it
    startAsked_.insert(d.sourceId);
    double s0 = 0.0, s1 = 0.0;
    std::string why;
    if (!startSteps(d, key, s0, s1, &why)) continue;  // checkStreamBinding refuses it
    std::vector<XInterval> known = rows_[d.sourceId].extents;
    for (const XInterval& e : inFlight_[d.sourceId]) addExtent(known, e);
    askFor(d.sourceId, *src, *sch, key, known, s0, s1);
  }
  const ViewState& v = manifest_->view();
  if (v.xScaleId.empty()) return {};
  const double wx0 = std::min(v.x0, v.x1);
  const double wx1 = std::max(v.x0, v.x1);
  if (!std::isfinite(wx0) || !std::isfinite(wx1) || !(wx1 > wx0)) return {};
  // The bars in view: ordinals b with wx0 <= b <= wx1.
  const double b0 = std::ceil(wx0);
  const double b1 = std::floor(wx1) + 1.0;
  if (!(b1 > b0)) return {};  // the window holds no bar

  // Copy: an eviction re-loads the manifest on a failure (recoverView), which
  // would leave a reference into the model dangling.
  const std::vector<ManifestModel::DiscoverEntry> entries = model.discover;
  ManifestResult firstError;
  for (const auto& d : entries) {
    // A request is answered once its space is discovered, by a region reply or
    // by live data that arrived meanwhile.
    if (auto fit = inFlight_.find(d.sourceId); fit != inFlight_.end())
      for (const XInterval& e : rows_[d.sourceId].extents) subtractFlights(fit->second, e);
    if (d.bounded) {
      // `extent` bars centred on the bars in view, widened to cover them, and
      // shifted back so they do not reach past the newest discovered bar: a
      // followed view keeps the newest `extent` bars, not half of them.
      const auto& ext0 = rows_[d.sourceId].extents;
      const double end = ext0.empty() ? b1 : std::max(b1, ext0.back().x1);
      const double c = 0.5 * (b0 + b1);
      double lo = std::min(b0, std::floor(c - 0.5 * d.extent));
      double hi = std::max(b1, lo + d.extent);
      if (hi > end) {
        lo -= hi - end;
        hi = end;
      }
      // Hysteresis: evict only once the bound is overrun by a quarter of it,
      // so a sliding window repacks once per extent/4 bars, not once per bar
      // (an eviction repacks the source's marks, DC-L-1717 (6)).
      const double slack = std::max(1.0, std::floor(0.25 * d.extent));
      const auto& ext = rows_[d.sourceId].extents;
      if (!ext.empty() && (ext.front().x0 < lo - slack || ext.back().x1 > hi + slack)) {
        EvictResult er = evictOutside(d.sourceId, lo, hi);
        if (!er.result.ok()) {
          er.result.message = "discover.bound@1 on source '" + d.sourceId + "': " +
                              er.result.message;
          if (firstError.ok()) firstError = er.result;
          continue;
        }
      }
      // ENC-1786: before the source holds anything the bound is centred on the
      // X scale's placeholder window, which is no place in the stream; it must
      // not clip a starting range asked before any data.
      auto fit = inFlight_.find(d.sourceId);
      const Rows& held = rows_[d.sourceId];
      if (fit != inFlight_.end() && (!held.extents.empty() || held.hasLiveEnd)) {
        std::vector<Flight> clipped;
        std::unordered_set<std::uint64_t> had, kept;
        for (const Flight& e : fit->second) {
          had.insert(e.id);
          Flight c2 = e;
          c2.x0 = std::max(e.x0, lo);
          c2.x1 = std::min(e.x1, hi);
          if (c2.x1 > c2.x0) {
            clipped.push_back(c2);
            kept.insert(e.id);
          }
        }
        fit->second = std::move(clipped);
        // ENC-1916: a request clipped away entirely is superseded.
        for (std::uint64_t id : had)
          if (!kept.count(id)) open_.erase(id);
      }
    }
    if (d.rediscover) {
      const ManifestModel::Source* src = manifest_->model().source(d.sourceId);
      const StreamSchema* sch = src ? streamSchemaByName(src->stream) : nullptr;
      if (!sch) continue;  // nothing can answer yet
      // ENC-1785: a keyed source asks along its discover key, in its steps.
      const StreamKey* key = src->keyed() ? discoverKeyOf(*src, *sch) : nullptr;
      if (src->keyed() && (!key || !key->compactOffered)) continue;  // binding refuses it
      const Rows& rows = rows_[d.sourceId];
      // Before any data the X window is the scale's placeholder domain, not a
      // place in the stream: nothing to ask for until something is discovered.
      if (rows.extents.empty() && !rows.hasLiveEnd) continue;
      // Known = discovered + in flight.
      std::vector<XInterval> known = rows.extents;
      for (const XInterval& e : inFlight_[d.sourceId]) addExtent(known, e);
      double w0 = b0, w1 = b1;
      if (key) {
        // Only steps a key column can hold, and whose values are real points
        // on the key's line (no int64 wrap, no infinite float), are asked for.
        std::int64_t v0, v1;
        validSteps(*key, v0, v1);
        w0 = std::max(w0, static_cast<double>(v0));
        w1 = std::min(w1, static_cast<double>(v1));
        if (!(w1 > w0)) continue;
      }
      askFor(d.sourceId, *src, *sch, key, known, w0, w1);
    }
  }
  return firstError;
}

// ===========================================================================
// ENC-1721 — latestPerBucket's bucket index (SPEC D13)
// ===========================================================================
// The bucket key is the record's x lane (the bar ordinal) as f32 bits, with -0
// folded onto +0 so the two spellings of zero are one bucket. NaN never gets
// here (ingestFrame refuses a non-finite lane).
std::uint32_t ManifestSceneBinding::bucketKey(float x) {
  if (x == 0.0f) x = 0.0f;
  std::uint32_t k;
  std::memcpy(&k, &x, 4);
  return k;
}

ManifestSceneBinding::BucketIndex& ManifestSceneBinding::bucketIndex(
    const ManifestModel::Source& src) {
  BucketIndex& idx = bucketIndex_[src.id];
  const Id xBuf = src.columns[src.columnByName.at("x")].bufferId;
  const auto& col = columns_[xBuf];
  const std::size_t n = std::min(rowCount(src.id), col.size() / 4);
  if (n < idx.indexedRows) {  // rows went away (a rollback): start over
    idx.rowOf.clear();
    idx.indexedRows = 0;
  }
  for (std::size_t r = idx.indexedRows; r < n; ++r) {
    float xf;
    std::memcpy(&xf, col.data() + 4 * r, 4);
    idx.rowOf[bucketKey(xf)] = r;  // a repeated x (appended by ingestColumns): the later row
  }
  idx.indexedRows = n;
  return idx;
}

// ===========================================================================
// ENC-1695 — stream schemas + ingestFrame (SPEC D2, D3, D9)
// ===========================================================================
ManifestResult ManifestSceneBinding::checkStreamBinding(const Manifest& m,
                                                        const StreamSchema& s) const {
  for (const auto& src : m.model().sources) {
    if (src.stream != s.name) continue;
    const std::string label = "source '" + src.id + "' (source.stream@1) on stream '" +
                              s.name + "' (bufferId " + std::to_string(s.bufferId) + ")";
    if (!src.streamKind.empty() && src.streamKind != s.kind) {
      return ManifestResult{ManifestStatus::DTypeMismatch,
                            label + ": declares kind '" + src.streamKind +
                                "', but the stream's schema is kind '" + s.kind + "'",
                            src.id, "data.sources['" + src.id + "'].kind"};
    }
    // ENC-1784 (SPEC D-h, D-k): a KEYED stream binds to a source that names its
    // keys (`keys`), and only to one; a source naming keys needs a KEYED stream.
    // Never read KEYED bytes as [x][fields], nor the reverse.
    if (s.keyed() && !src.keyed()) {
      return ManifestResult{ManifestStatus::BadParam,
                            label + ": the stream's records are in the KEYED layout (key "
                                    "values, fields, watermark), but the source declares no "
                                    "`keys`; a KEYED stream binds to a source listing the "
                                    "keys it uses (it has no x lane)",
                            src.id, "data.sources['" + src.id + "'].keys"};
    }
    if (!s.keyed() && src.keyed()) {
      return ManifestResult{ManifestStatus::BadParam,
                            label + ": the source declares `keys`, but the stream's records "
                                    "are in the [x][fields] layout, which has no keys",
                            src.id, "data.sources['" + src.id + "'].keys"};
    }
    if (src.keyed()) {
      for (const auto& k : src.streamKeys) {
        const int ki = s.keyIndex(k);
        if (ki < 0) {
          std::string carried;
          for (const auto& sk : s.keys) carried += (carried.empty() ? "" : ", ") + sk.name;
          return ManifestResult{ManifestStatus::UnknownColumn,
                                label + ": uses key '" + k +
                                    "', which the stream's schema does not carry (its "
                                    "keys are: " + carried + ")",
                                src.id, "data.sources['" + src.id + "'].keys"};
        }
        auto pref = src.keyForm.find(k);
        if (pref != src.keyForm.end() &&
            pref->second == ManifestModel::Source::KeyForm::Compact &&
            !s.keys[static_cast<std::size_t>(ki)].compactOffered) {
          return ManifestResult{ManifestStatus::BadParam,
                                label + ": keyForm prefers 'compact' for key '" + k +
                                    "', but the stream's schema declares no compact form "
                                    "for it (a manifest never invents an encoding, D-m)" +
                                    declareBaseHint(s.keys[static_cast<std::size_t>(ki)]),
                                src.id, "data.sources['" + src.id + "'].keyForm"};
        }
      }
    }
    // ENC-1795 (chart-fill SPEC D-z): the played key is time bucketed at the
    // frame rate — a key of this stream, ORDERED, with a declared compact form
    // whose step is one frame. A key with no steps has no frames to play.
    if (const auto& play = m.model().play; play.declared && play.sourceId == src.id) {
      const int pk = s.keyIndex(play.key);
      std::string why;
      if (pk < 0) {
        std::string carried;
        for (const auto& sk : s.keys) carried += (carried.empty() ? "" : ", ") + sk.name;
        return ManifestResult{ManifestStatus::UnknownColumn,
                              label + ": " + play.instruction + " plays key '" + play.key +
                                  "', which the stream's schema does not carry (its keys "
                                  "are: " + carried + ")",
                              src.id, "play.key"};
      }
      const StreamKey& k = s.keys[static_cast<std::size_t>(pk)];
      if (k.kind != StreamKey::Kind::Ordered)
        why = "is CATEGORICAL (frames are an ordered key's steps)";
      else if (!k.compactOffered)
        why = "declares no compact form, so it has no step: one compact step is one frame" +
              declareBaseHint(k);
      if (!why.empty()) {
        return ManifestResult{ManifestStatus::BadParam,
                              label + ": " + play.instruction + " plays key '" + k.name +
                                  "', which " + why,
                              src.id, "play.key"};
      }
    }
    // ENC-1698 (SPEC D5, §5 Q8): a LIVE stream needs a follow policy, and the
    // schema is what says a stream is live. No default: refuse, naming follow.*.
    if (s.live && !m.model().follow.declared) {
      std::string units;
      for (const auto* u : InstructionRegistry::global().inCategory(InstructionCategory::Follow))
        if (!u->modifier) units += (units.empty() ? "" : ", ") + u->key();
      return ManifestResult{ManifestStatus::MissingSection,
                            label + ": the stream is live and the manifest has no follow "
                                    "policy; add a `follow` node (follow.*: " +
                                units + "). There is no default follow (SPEC D5)",
                            src.id, "follow"};
    }
    // ENC-1718 (Nick, on the ticket): a discovered source measures its space in
    // bars, so its stream must be bucketed — an unbucketed stream carries no
    // time basis and its x is no bar ordinal.
    // ENC-1785: a KEYED stream has no time basis (and no x lane). Its source is
    // discovered along the key its marks place x by, in that key's compact
    // steps — the keyed form of a bar ordinal (base + n * step is the time
    // basis, generalised): the key must be ORDERED (rangeable) and the source's
    // column must hold the step count, never a value narrowed to f32.
    const auto* dk = m.model().findDiscover(src.id);
    const int dki = dk && s.keyed() ? s.keyIndex(dk->key) : -1;  // -1: refused above
    if (dk && s.keyed() && dki >= 0) {
      const auto* d = dk;
      const std::string unit = d->unitPath();
      const StreamKey& k = s.keys[static_cast<std::size_t>(dki)];
      if (k.kind != StreamKey::Kind::Ordered) {
        return ManifestResult{ManifestStatus::BadParam,
                              label + ": " + unit + " discovers this source along key '" +
                                  k.name + "', which is CATEGORICAL: only an ordered key "
                                  "has ranges to discover",
                              src.id, "discover"};
      }
      bool compact = k.compactOnWire;
      auto pref = src.keyForm.find(k.name);
      if (pref != src.keyForm.end())
        compact = pref->second == ManifestModel::Source::KeyForm::Compact;
      if (!compact) {
        return ManifestResult{ManifestStatus::BadParam,
                              label + ": " + unit + " discovers this source in steps of key '" +
                                  k.name + "', but its column holds the full value, not the "
                                  "step count: " +
                                  (k.compactOffered
                                       ? "prefer `keyForm: {\"" + k.name + "\": \"compact\"}`"
                                       : std::string("the stream's schema declares no compact "
                                                     "form for it (a key with no steps has no "
                                                     "bars to discover)") +
                                             declareBaseHint(k)),
                              src.id, "discover"};
      }
    } else if (const auto* d = dk; d && !s.keyed() && !s.hasTimeBasis) {
      return ManifestResult{ManifestStatus::BadParam,
                            label + ": " + d->unitPath() +
                                " discovers this source in bars, but the stream's schema "
                                "has no timeBasis (an unbucketed stream has no bars to "
                                "discover)",
                            src.id, "discover"};
    }
    // ENC-1786: discover.start@1's [lo, hi] is in the discover axis's own
    // units, which only the schema types — so it is read here, where the two
    // meet, and refused by name if it could ask for nothing.
    if (dk && dk->started && (!s.keyed() || dki >= 0)) {
      const StreamKey* k = s.keyed() ? &s.keys[static_cast<std::size_t>(dki)] : nullptr;
      double s0 = 0.0, s1 = 0.0;
      std::string why;
      if (!startSteps(*dk, k, s0, s1, &why)) {
        return ManifestResult{ManifestStatus::BadParam,
                              label + ": " + dk->startPath + " declares a starting range " +
                                  (k ? "over key '" + k->name + "'" : std::string("in bars")) +
                                  " that cannot be asked for: " + why,
                              src.id, dk->startPath};
      }
    }
    // ENC-1748: scale.time@1 over the stream's ordinal x shows each bar at its
    // wall-clock time, t = baseMs + x * periodMs — which only the time basis
    // gives. No basis: refuse by name, never fall back to bar numbers.
    // ENC-1805: over a KEYED stream's key column, the clock is the key's
    // declared encoding — only the event-time key has one. No clock: refuse.
    for (const auto& sc : m.model().scales) {
      if (sc.ordinalStream != s.name) continue;
      double b = 0.0, p = 0.0;
      std::string why;
      if (entryClock(s, sc, b, p, &why)) continue;
      if (sc.ordinalKey.empty() && !s.keyed()) {
        return ManifestResult{ManifestStatus::BadParam,
                              label + ": scale '" + sc.id + "' (" + sc.instruction +
                                  ") maps this stream's x lane to wall-clock time, but "
                                  "the stream's schema has no timeBasis (t = baseMs + x * "
                                  "periodMs needs one); use scale.linear@1 for bar numbers",
                              sc.id, "scales['" + sc.id + "']"};
      }
      return ManifestResult{ManifestStatus::BadParam,
                            label + ": scale '" + sc.id + "' (" + sc.instruction +
                                ") maps " +
                                (sc.ordinalKey.empty() ? std::string("this stream's x lane")
                                                       : "key '" + sc.ordinalKey + "'") +
                                " to wall-clock time, but " + why +
                                "; use scale.linear@1 for the key's own values",
                            sc.id, "scales['" + sc.id + "']"};
    }
    for (const auto& f : src.streamFields) {
      if (s.keyed() ? std::find(s.fields.begin(), s.fields.end(), f) != s.fields.end()
                    : s.laneOf(f) >= 0)
        continue;
      std::string carried;
      for (const auto& sf : s.fields) carried += (carried.empty() ? "" : ", ") + sf;
      return ManifestResult{ManifestStatus::UnknownColumn,
                            label + ": uses field '" + f +
                                "', which the stream's schema does not carry (its "
                                "fields are: " +
                                (carried.empty() ? std::string("none") : carried) + ")",
                            src.id, "data.sources['" + src.id + "'].fields"};
    }
  }
  return {};
}

ManifestResult ManifestSceneBinding::registerStreamSchema(const std::string& json) {
  StreamSchema wire;
  if (ManifestResult r = parseStreamSchema(json, wire); !r.ok()) return r;
  // ENC-1895: `s` is the schema in effect: `wire` with the loaded manifest's
  // declared compact bases applied (identical when it declares none).
  StreamSchema s = wire;
  if (manifest_) {
    if (ManifestResult r = applyDeclaredBases(manifest_->model(), wire, s); !r.ok()) {
      r.message = "registerStreamSchema: " + r.message;
      return r;
    }
    if (ManifestResult r = checkStreamBinding(*manifest_, s); !r.ok()) {
      r.message = "registerStreamSchema: " + r.message;
      return r;
    }
  }
  auto same = schemas_.find(s.bufferId);
  if (same != schemas_.end() && same->second == s) return {};  // a replay
  // ENC-1784: held keyed rows are tuples (and step counts) of the keys as they
  // were declared when merged. A schema for that stream that declares other keys
  // (or no keys) while a source holds rows is refused: the held rows could not
  // be compared with, or mean the same as, the new records. Compared with the
  // keys recorded at merge time, so displacing the schema first (another schema
  // on its buffer id or name) does not get round it (review finding). Re-load
  // the manifest to start the source over.
  if (manifest_) {
    for (const auto& src : manifest_->model().sources) {
      if (src.stream != s.name || !src.keyed()) continue;
      auto ks = keyed_.find(src.id);
      if (ks == keyed_.end() || ks->second.keys.empty()) continue;
      if (ks->second.declared == s.keys) continue;
      return fail(ManifestStatus::BadParam,
                  "registerStreamSchema: stream '" + s.name +
                      "' redeclares its keys while source '" + src.id + "' holds " +
                      std::to_string(ks->second.keys.size()) +
                      " rows merged under the old ones; re-load the manifest to start "
                      "the source over");
    }
  }
  // ENC-1838: with no rows of this stream held anywhere, its key bases mean
  // nothing yet: the next data chooses them afresh (under this schema's grid).
  {
    bool held = false;
    if (manifest_) {
      for (const auto& src : manifest_->model().sources) {
        if (src.stream != s.name || !src.keyed()) continue;
        auto ks = keyed_.find(src.id);
        held = held || (ks != keyed_.end() && !ks->second.keys.empty());
      }
    }
    if (!held) {
      const std::string prefix = keyBaseKey(s.name, "");
      for (auto it = keyBases_.begin(); it != keyBases_.end();)
        it = it->first.compare(0, prefix.size(), prefix) == 0 ? keyBases_.erase(it)
                                                              : std::next(it);
    }
  }
  // ENC-1786 (review finding): requests in flight and a starting range already
  // asked are held in the discover key's STEPS. If the new schema moves those
  // steps (another dtype, base or step), they name other values now: drop that
  // source's requests (queued and in flight) and ask its starting range anew,
  // in the new steps. An unchanged encoding (or the [x][fields] bar ordinal)
  // keeps them.
  if (manifest_) {
    const StreamSchema* old = streamSchemaByName(s.name);
    for (const auto& src : manifest_->model().sources) {
      if (src.stream != s.name || !src.keyed() || !old) continue;
      const auto* d = manifest_->model().findDiscover(src.id);
      if (!d || d->key.empty()) continue;
      const int oi = old->keyIndex(d->key), ni = s.keyIndex(d->key);
      bool same = oi >= 0 && ni >= 0;
      if (same) {
        const StreamKey& a = old->keys[static_cast<std::size_t>(oi)];
        const StreamKey& b = s.keys[static_cast<std::size_t>(ni)];
        same = a.dtype == b.dtype && a.compactOffered == b.compactOffered &&
               a.compactBase == b.compactBase && a.compactStep == b.compactStep;
      }
      if (same) continue;
      inFlight_.erase(src.id);
      closeRequests(src.id);     // ENC-1916: superseded
      loseRegionChunks(src.id);  // ENC-1884: its steps changed meaning
      queue_.erase(std::remove_if(queue_.begin(), queue_.end(),
                                  [&](const RegionRequest& q) { return q.source == src.id; }),
                   queue_.end());
      startAsked_.erase(src.id);
    }
  }
  // One name <-> one buffer id: the new schema supersedes any binding of
  // either. A record still in flight on a superseded buffer id is then counted
  // and dropped as unregistered, never bound to the new stream.
  for (auto* map : {&schemas_, &wireSchemas_}) {
    for (auto it = map->begin(); it != map->end();) {
      if (it->first == s.bufferId || it->second.name == s.name)
        it = map->erase(it);
      else
        ++it;
    }
  }
  const std::string name = s.name;
  wireSchemas_.emplace(wire.bufferId, std::move(wire));
  schemas_.emplace(s.bufferId, std::move(s));
  ManifestResult r = discoverStep();  // ENC-1718: the stream can now be asked for regions
  if (!r.ok()) return r;
  // ENC-1748: a time axis over this stream's bars is labelled through its time
  // basis, which just arrived or changed. Only a scale mapping this stream's x
  // needs it. Guides are scene edits, so not from inside a caller's frame: then
  // the next setSurfaceSize (every render) or ingest redraws them.
  bool mapped = false;
  if (manifest_)
    for (const auto& sc : manifest_->model().scales)
      if (sc.ordinalStream == name) mapped = true;
  if (!mapped) return {};
  if (cp_.inFrame()) {
    guidesStale_ = true;
    return {};
  }
  return refreshGuides();
}

const StreamSchema* ManifestSceneBinding::streamSchema(std::uint32_t bufferId) const {
  auto it = schemas_.find(bufferId);
  return it == schemas_.end() ? nullptr : &it->second;
}

const StreamSchema* ManifestSceneBinding::streamSchemaByName(const std::string& name) const {
  for (const auto& [bid, s] : schemas_)
    if (s.name == name) return &s;
  return nullptr;
}

ManifestSceneBinding::FrameResult ManifestSceneBinding::ingestFrame(const std::uint8_t* data,
                                                                     std::size_t len) {
  FrameResult out;
  auto refuse = [&](ManifestStatus st, std::string msg) {
    out.result = fail(st, "ingestFrame: " + std::move(msg));
    out.ingestedRecords = 0;
    out.droppedFrames = 0;
    return out;
  };
  if (auto f = refuseInFrame("ingestFrame"); !f.ok()) {
    out.result = f;
    return out;
  }
  auto u32 = [](const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
  };
  constexpr std::size_t kHeader = 13;
  constexpr std::uint8_t kOpAppend = 1;
  constexpr std::uint8_t kOpUpdateRange = 2;

  // Pass 1 — validate every frame and gather the records per bound source;
  // nothing is appended or counted until the whole call is known good.
  struct Gather {
    const ManifestModel::Source* src;
    std::vector<std::vector<std::uint8_t>> cols;  // one per source column
    std::size_t rows{0};
  };
  std::vector<Gather> gathers;  // in first-seen order (deterministic)
  std::vector<KeyedIn> keyedIns;  // ENC-1784: keyed sources, first-seen order
  std::vector<StreamExtent> extents;  // ENC-1890: reported only once committed
  std::uint64_t unregFrames = 0, unregBytes = 0, unboundFrames = 0, unboundBytes = 0;
  std::uint64_t boundBytes = 0;
  std::size_t pos = 0;
  std::size_t frameIndex = 0;
  if (!data && len != 0) return refuse(ManifestStatus::BadParam, "null data");
  while (pos < len) {
    const std::string at = "frame " + std::to_string(frameIndex) + " (byte " +
                           std::to_string(pos) + ")";
    if (len - pos < kHeader) {
      return refuse(ManifestStatus::BadParam,
                    at + ": " + std::to_string(len - pos) +
                        " trailing bytes are not a 13-byte record header");
    }
    const std::uint8_t op = data[pos];
    const std::uint32_t bufferId = u32(data + pos + 1);
    const std::uint32_t payload = u32(data + pos + 9);
    if (payload > len - pos - kHeader) {
      return refuse(ManifestStatus::BadParam,
                    at + ": payloadBytes " + std::to_string(payload) + " runs past the end (" +
                        std::to_string(len - pos - kHeader) + " bytes remain)");
    }
    const std::uint8_t* body = data + pos + kHeader;
    pos += kHeader + payload;
    ++frameIndex;

    auto sit = schemas_.find(bufferId);
    if (sit == schemas_.end()) {  // no schema names this buffer: count, drop
      ++unregFrames;
      unregBytes += payload;
      continue;
    }
    const StreamSchema& schema = sit->second;
    // A stream no loaded source uses is dropped like an unregistered one, before
    // any validation: data nobody draws must not block the stream that is drawn.
    bool bound = false;
    if (manifest_) {
      for (const auto& src : manifest_->model().sources)
        if (src.stream == schema.name) bound = true;
    }
    if (!bound) {
      ++unboundFrames;
      unboundBytes += payload;
      continue;
    }
    const std::string where = at + " on bufferId " + std::to_string(bufferId) + " (stream '" +
                              schema.name + "')";
    if (op == kOpUpdateRange) {
      return refuse(ManifestStatus::BadParam,
                    where + ": op 2 (updateRange) is not consumed on the manifest path; "
                            "send records as appends (op 1) — the source's `consume` "
                            "rule decides whether a repeated bucket rewrites its row");
    }
    if (op != kOpAppend) {
      return refuse(ManifestStatus::BadParam, where + ": unknown op " + std::to_string(op));
    }
    if (schema.keyed()) {
      // ENC-1784: decode by the declared key encodings, then gather per bound
      // (keyed) source; the merge itself is pass 2's.
      KeyedColumns kc;
      if (ManifestResult r = decodeKeyedRecords(schema, body, payload, kc); !r.ok())
        return refuse(ManifestStatus::BadParam, where + ": " + r.message);
      boundBytes += payload;
      if (kc.count > 0) {  // ENC-1890: per stream, from this one decode
        StreamExtent* e = nullptr;
        for (auto& x : extents)
          if (x.stream == schema.name) e = &x;
        if (!e) {
          extents.push_back(StreamExtent{schema.name, {}});
          e = &extents.back();
        }
        foldKeyExtents(schema, kc, e->ranges);
      }
      for (const auto& src : manifest_->model().sources) {
        if (src.stream != schema.name) continue;
        KeyedIn* in = nullptr;
        for (auto& e : keyedIns)
          if (e.src == &src) in = &e;
        if (!in) {
          keyedIns.push_back(KeyedIn{&src, src.id, schema.keys, {}, {}, {}, {}});
          in = &keyedIns.back();
          in->cols.resize(src.columns.size());
        }
        if (ManifestResult r = gatherKeyed(schema, kc, *in); !r.ok())
          return refuse(r.status, where + ": source '" + src.id + "': " + r.message);
      }
      continue;
    }
    const std::size_t stride = schema.strideBytes();
    if (payload % stride != 0) {
      return refuse(ManifestStatus::BadParam,
                    where + ": payloadBytes " + std::to_string(payload) +
                        " is not whole records of " + std::to_string(stride) +
                        " bytes ([x] + " + std::to_string(schema.fields.size()) +
                        " f32 fields)");
    }
    const std::size_t nrec = payload / stride;
    for (std::size_t i = 0; i < nrec * (stride / 4); ++i) {
      float f;
      std::memcpy(&f, body + 4 * i, 4);
      if (!std::isfinite(f)) {
        const std::size_t lane = i % (stride / 4);
        return refuse(ManifestStatus::BadParam,
                      where + ": record " + std::to_string(i / (stride / 4)) + " lane '" +
                          (lane == 0 ? std::string("x") : schema.fields[lane - 1]) +
                          "' is not finite (a bucket missing a value is withheld, never "
                          "sent as NaN)");
      }
    }

    boundBytes += payload;
    {
      for (const auto& src : manifest_->model().sources) {
        if (src.stream != schema.name) continue;
        Gather* g = nullptr;
        for (auto& e : gathers)
          if (e.src == &src) g = &e;
        if (!g) {
          gathers.push_back(Gather{&src, {}, 0});
          g = &gathers.back();
          g->cols.resize(src.columns.size());
        }
        // De-interleave: column c reads lane laneOf(column name) of each record
        // (x is lane 0). The bytes are copied as they are: f32 on the wire is
        // the f32 column dtype.
        for (std::size_t c = 0; c < src.columns.size(); ++c) {
          const std::string& name = src.columns[c].name;
          const int lane = name == "x" ? 0 : schema.laneOf(name);
          if (lane < 0) {  // unreachable: checkStreamBinding guards it
            return refuse(ManifestStatus::UnknownColumn,
                          where + ": source '" + src.id + "' column '" + name +
                              "' is not a field of the stream");
          }
          auto& dst = g->cols[c];
          const std::size_t at0 = dst.size();
          dst.resize(at0 + 4 * nrec);
          for (std::size_t r = 0; r < nrec; ++r)
            std::memcpy(dst.data() + at0 + 4 * r, body + r * stride + 4 * lane, 4);
        }
        g->rows += nrec;
      }
    }
  }

  // Pass 2 — append + one rebuild (rolled back whole on failure).
  std::vector<StagedRows> staged;
  std::size_t records = 0;
  for (auto& g : gathers) {
    if (g.rows == 0) continue;
    StagedRows s;
    s.sourceId = g.src->id;
    records += g.rows;
    if (g.src->consume != ManifestModel::Source::Consume::LatestPerBucket) {
      s.rows = g.rows;
      for (std::size_t c = 0; c < g.src->columns.size(); ++c)
        s.columns.emplace_back(g.src->columns[c].bufferId, std::move(g.cols[c]));
      staged.push_back(std::move(s));
      continue;
    }
    // ENC-1721 — latestPerBucket: a record whose x is a bucket already held
    // rewrites that row (in place, last write wins); one whose x is new to the
    // source appends a row, and a later record for that same new bucket in
    // this call rewrites the staged row. The index is not touched here: the
    // new rows are indexed lazily on the next call, so a rolled-back call
    // leaves nothing to undo.
    const std::size_t ncol = g.src->columns.size();
    const std::size_t xcol = g.src->columnByName.at("x");
    const BucketIndex& idx = bucketIndex(*g.src);
    std::unordered_map<std::uint32_t, std::size_t> fresh;  // key -> staged row
    s.columns.resize(ncol);
    for (std::size_t c = 0; c < ncol; ++c) s.columns[c].first = g.src->columns[c].bufferId;
    for (std::size_t r = 0; r < g.rows; ++r) {
      float xf;
      std::memcpy(&xf, g.cols[xcol].data() + 4 * r, 4);
      const std::uint32_t key = bucketKey(xf);
      auto hit = idx.rowOf.find(key);
      if (hit != idx.rowOf.end()) {
        for (std::size_t c = 0; c < ncol; ++c) {
          StagedRows::Rewrite w;
          w.bufferId = g.src->columns[c].bufferId;
          w.offset = 4 * hit->second;
          std::memcpy(w.bytes, g.cols[c].data() + 4 * r, 4);
          s.rewrites.push_back(w);
        }
        continue;
      }
      auto [it, isNew] = fresh.emplace(key, s.rows);
      if (isNew) {
        for (std::size_t c = 0; c < ncol; ++c)
          s.columns[c].second.insert(s.columns[c].second.end(), g.cols[c].data() + 4 * r,
                                     g.cols[c].data() + 4 * r + 4);
        ++s.rows;
      } else {
        for (std::size_t c = 0; c < ncol; ++c)
          std::memcpy(s.columns[c].second.data() + 4 * it->second, g.cols[c].data() + 4 * r, 4);
      }
    }
    staged.push_back(std::move(s));
  }
  if (!staged.empty()) {
    ManifestResult r = appendRows(staged);
    if (!r.ok()) {
      r.message = "ingestFrame: " + r.message;
      out.result = r;
      return out;
    }
  }
  // ENC-1784 — the keyed sources, merged per key (the higher watermark wins).
  // Committed after the [x][fields] sources (LIMITATIONS.md DC-L-1784): by now
  // every record has been validated, so only a structural rebuild failure can
  // refuse it, and that rolls back the keyed sources alone. Then the result
  // still accounts for what WAS committed (the [x][fields] records, the drop
  // counters, the discover step) and carries the keyed failure.
  bool keyedIn = false;
  std::size_t keyedRecords = 0;
  for (const auto& in : keyedIns) {
    keyedRecords += in.keys.size();
    if (!in.keys.empty()) keyedIn = true;
  }
  if (keyedIn) {
    KeyedOutcome ko;
    ManifestResult r = mergeKeyed(keyedIns, /*live=*/true, ko);
    if (!r.ok()) {
      r.message = "ingestFrame: " + r.message;
      out.result = r;
      keyedIn = false;
    } else {
      records += keyedRecords;
      out.extents = std::move(extents);  // ENC-1890: the keyed records are in
      // ENC-1785: live keyed records discover their steps along each source's
      // discover key, contiguous with the live data before them — the [x]
      // layout's rule (noteLiveAppend), on the step column. Every record seen
      // counts, a superseded one too: its key has data.
      bool noted = false;
      for (const auto& in : keyedIns) {
        if (in.keys.empty()) continue;
        const ManifestModel::Source* src = manifest_->model().source(in.sourceId);
        const auto* d = src ? manifest_->model().findDiscover(src->id) : nullptr;
        if (!d || d->key.empty()) continue;
        auto c = src->columnByName.find(d->key);
        if (c == src->columnByName.end()) continue;
        const auto& bytes = in.cols[c->second];
        std::vector<float> steps(bytes.size() / 4);
        if (!steps.empty()) std::memcpy(steps.data(), bytes.data(), 4 * steps.size());
        noteLiveKeyed(rows_[src->id], steps.data(), steps.size());
        noted = true;
      }
      if (noted) noteLiveEdge();
    }
  }
  out.ingestedBytes = static_cast<std::size_t>(boundBytes);
  dropUnregFrames_ += unregFrames;
  dropUnregBytes_ += unregBytes;
  dropUnboundFrames_ += unboundFrames;
  dropUnboundBytes_ += unboundBytes;
  out.ingestedRecords = records;
  out.droppedFrames = static_cast<std::size_t>(unregFrames + unboundFrames);
  // ENC-1718: a follow may have moved the view; a bound evicts behind it. The
  // records are in either way, so a discover failure is reported, not undone.
  if (!staged.empty() || keyedIn) {
    if (ManifestResult r = discoverStep(); !r.ok() && out.result.ok()) {
      r.message = "ingestFrame: " + r.message;
      out.result = r;
    }
  }
  return out;
}

std::string ManifestSceneBinding::extentsJson(const std::vector<StreamExtent>& extents) {
  std::string out = "[";
  for (const StreamExtent& e : extents) {
    if (out.size() > 1) out += ",";
    out += R"({"stream":")" + jsonEscape(e.stream) + R"(","ranges":)" +
           keyRangesJson(e.ranges) + "}";
  }
  return out + "]";
}

std::size_t ManifestSceneBinding::rowCount(const std::string& sourceId) const {
  auto it = rows_.find(sourceId);
  return it == rows_.end() ? 0 : it->second.count;
}

// ===========================================================================
// ENC-1784 — the per-key merge (SPEC D-g, D-h)
// ===========================================================================
// Append `kc`'s records to `in`: each record's exact key tuple and watermark, and
// per source column the f32 it puts there (a key by the form in effect, a field
// as it is). Nothing about what a key means: the form is the schema's, or the
// manifest's preference among the schema's.
ManifestResult ManifestSceneBinding::gatherKeyed(const StreamSchema& schema,
                                                 const KeyedColumns& kc, KeyedIn& in) const {
  const ManifestModel::Source& src = *in.src;
  struct Plan {
    bool key;
    std::size_t index;  // into schema.keys / schema.fields
    bool compact;
    std::int64_t base{0};  // ENC-1838: a full-form key held from a base
  };
  std::vector<Plan> plan;
  plan.reserve(src.columns.size());
  for (const auto& col : src.columns) {
    const int ki = schema.keyIndex(col.name);
    if (ki >= 0) {
      const StreamKey& key = schema.keys[static_cast<std::size_t>(ki)];
      bool compact = key.compactOnWire;
      auto pref = src.keyForm.find(col.name);
      if (pref != src.keyForm.end())
        compact = pref->second == ManifestModel::Source::KeyForm::Compact;
      Plan p{true, static_cast<std::size_t>(ki), compact};
      // ENC-1838: the stream's base for this key, or — the first time the key
      // arrives — this call's first record, committed with the call.
      if (!compact && keyHeldFromBase(key) && kc.count > 0) {
        const std::string bk = keyBaseKey(schema.name, key.name);
        // (Several frames of one call gather into one KeyedIn, every source of
        // the stream over the same frames in the same order, so each chooses
        // the same first record.)
        auto it = keyBases_.find(bk);
        auto mine = std::find_if(in.newBases.begin(), in.newBases.end(),
                                 [&](const auto& nb) { return nb.first == bk; });
        if (it != keyBases_.end()) {
          p.base = it->second;
        } else if (mine != in.newBases.end()) {
          p.base = mine->second;
        } else {
          // The value itself, not floored to the grid: a grid is a width with
          // no declared origin (treaty StreamKey.grid), so none is invented.
          p.base = kc.keys[p.index].i64[0];
          in.newBases.emplace_back(bk, p.base);
        }
      }
      plan.push_back(p);
      continue;
    }
    auto f = std::find(schema.fields.begin(), schema.fields.end(), col.name);
    if (f == schema.fields.end()) {  // unreachable: checkStreamBinding guards it
      return ManifestResult{ManifestStatus::UnknownColumn,
                            "column '" + col.name + "' is neither a key nor a field of the "
                                                    "stream"};
    }
    plan.push_back(Plan{false, static_cast<std::size_t>(f - schema.fields.begin()), false});
  }
  const std::size_t base = in.keys.size();
  for (std::size_t c = 0; c < plan.size(); ++c) in.cols[c].resize(4 * (base + kc.count));
  for (std::size_t r = 0; r < kc.count; ++r) {
    for (std::size_t c = 0; c < plan.size(); ++c) {
      float v;
      if (plan[c].key) {
        ManifestResult res = keyColumnValue(schema.keys[plan[c].index], kc.keys[plan[c].index],
                                            r, plan[c].compact, v, plan[c].base);
        if (!res.ok()) {
          res.message = "record " + std::to_string(r) + ": " + res.message;
          return res;
        }
      } else {
        v = kc.fields[plan[c].index][r];
      }
      std::memcpy(in.cols[c].data() + 4 * (base + r), &v, 4);
    }
  }
  // ENC-1795: a played source also records each record's frame — the played
  // key's exact compact step count (checkStreamBinding: ordered, compact form
  // declared), refused like a discover key's when off the grid or past 2^24.
  if (played(src.id)) {
    const int pk = schema.keyIndex(manifest_->model().play.key);
    if (pk < 0) {  // unreachable: checkStreamBinding refuses it
      return ManifestResult{ManifestStatus::UnknownColumn,
                            "the played key '" + manifest_->model().play.key +
                                "' is not a key of the stream"};
    }
    const StreamKey& key = schema.keys[static_cast<std::size_t>(pk)];
    in.frame.reserve(base + kc.count);
    for (std::size_t r = 0; r < kc.count; ++r) {
      float v;
      ManifestResult res = keyColumnValue(key, kc.keys[static_cast<std::size_t>(pk)], r,
                                          /*compact=*/true, v);
      if (!res.ok()) {
        res.message = "record " + std::to_string(r) + ": played " + res.message;
        return res;
      }
      in.frame.push_back(static_cast<std::int32_t>(v));
    }
  }
  in.keys.reserve(base + kc.count);
  for (std::size_t r = 0; r < kc.count; ++r) in.keys.push_back(keyTupleOf(kc, r));
  in.wm.insert(in.wm.end(), kc.watermark.begin(), kc.watermark.end());
  return {};
}

ManifestResult ManifestSceneBinding::mergeKeyed(std::vector<KeyedIn>& ins, bool live,
                                                KeyedOutcome& outcome) {
  outcome = KeyedOutcome{};
  // `sourceId` is copied: a rewrite that changes bytes re-loads the manifest
  // (appendRows), which frees the model the sources point into.
  struct Pending {
    KeyedIn* in;
    KeyedMergePlan plan;
    KeyedState next;  // committed only on success
    std::string sourceId;
  };
  std::vector<Pending> pend;
  bool allTail = live;
  // Re-resolve every source by id: a source committed earlier in the same call
  // (ingestFrame's [x][fields] sources) may have re-loaded the manifest, freeing
  // the model the gathered pointers pointed into (review finding, ENC-1784).
  for (auto& in : ins) {
    in.src = manifest_->model().source(in.sourceId);
    if (!in.src) {  // unreachable: the same manifest text was re-loaded
      return ManifestResult{ManifestStatus::DanglingRef,
                            "source '" + in.sourceId + "' vanished during the call"};
    }
  }
  for (auto& in : ins) {
    if (in.keys.empty()) continue;
    const KeyedState& held = keyed_[in.src->id];
    Pending p{&in, planKeyedMerge(held.keys, held.wm, in.keys, in.wm), {}, in.src->id};
    if (p.plan.rewrites.empty() && p.plan.inserts.empty()) continue;  // nothing won
    if (!p.plan.insertsAtTail) allTail = false;
    // ENC-1795: a played source's drawn rows are one frame of its merged state,
    // so it is never a tail append of what is drawn: merge whole, then redraw.
    if (played(in.sourceId)) allTail = false;
    outcome.rewritten += p.plan.rewrites.size();
    pend.push_back(std::move(p));
  }
  if (pend.empty()) return {};
  // ENC-1838: the rows about to be committed are held from these bases, and
  // the rebuild below (guides, viewport time) reads the clock that carries
  // them, so they are in place first.
  for (const auto& in : ins)
    for (const auto& nb : in.newBases) keyBases_.emplace(nb);

  // The merged state of each source: held rows (a rewrite takes the winner's
  // tuple-equal record), new keys interleaved by tuple.
  auto cellOf = [](const KeyedIn& in, std::size_t c, std::size_t rec) {
    return in.cols[c].data() + 4 * rec;
  };
  if (allTail) {
    // Live, and every new key sorts after the held ones: an O(Δ) tail append
    // plus in-place rewrites (ENC-1721's mechanism; a rewrite that changes bytes
    // refolds from row 0, DC-L-1721).
    std::vector<StagedRows> staged;
    for (auto& p : pend) {
      const ManifestModel::Source& src = *p.in->src;
      const KeyedState& held = keyed_[src.id];
      StagedRows s;
      s.sourceId = src.id;
      s.rows = p.plan.inserts.size();
      s.columns.resize(src.columns.size());
      for (std::size_t c = 0; c < src.columns.size(); ++c) {
        s.columns[c].first = src.columns[c].bufferId;
        auto& dst = s.columns[c].second;
        for (std::size_t rec : p.plan.inserts) {
          const std::uint8_t* b = cellOf(*p.in, c, rec);
          dst.insert(dst.end(), b, b + 4);
        }
        for (const auto& rw : p.plan.rewrites) {
          StagedRows::Rewrite w;
          w.bufferId = src.columns[c].bufferId;
          w.offset = 4 * rw.heldRow;
          std::memcpy(w.bytes, cellOf(*p.in, c, rw.record), 4);
          s.rewrites.push_back(w);
        }
      }
      p.next = held;
      for (const auto& rw : p.plan.rewrites) p.next.wm[rw.heldRow] = p.in->wm[rw.record];
      for (std::size_t rec : p.plan.inserts) {
        p.next.keys.push_back(p.in->keys[rec]);
        p.next.wm.push_back(p.in->wm[rec]);
      }
      std::size_t first = held.keys.size();
      if (!p.plan.rewrites.empty()) first = std::min(first, p.plan.rewrites.front().heldRow);
      outcome.firstChanged = std::min(outcome.firstChanged, first);
      staged.push_back(std::move(s));
    }
    if (ManifestResult r = appendRows(staged); !r.ok()) return r;
  } else {
    std::vector<Replacement> repl;
    bool refold = false;
    for (auto& p : pend) {
      const ManifestModel::Source& src = *p.in->src;
      const KeyedState& held = keyed_[src.id];
      const std::size_t n = held.keys.size();
      // ENC-1795: a played source's held rows are its merged state of every
      // frame (`full`), not the drawn columns (one frame).
      const bool pl = played(src.id);
      auto heldCol = [&](std::size_t c) -> const std::uint8_t* {
        if (pl) return c < held.full.size() && !held.full[c].empty() ? held.full[c].data()
                                                                     : nullptr;
        const auto hit = columns_.find(src.columns[c].bufferId);
        return hit == columns_.end() ? nullptr : hit->second.data();
      };
      // order[k] = (fromIn, index): a held row (index into held) or a record.
      std::vector<std::pair<bool, std::size_t>> order;
      order.reserve(n + p.plan.inserts.size());
      std::vector<std::size_t> winner(n, static_cast<std::size_t>(-1));
      for (const auto& rw : p.plan.rewrites) winner[rw.heldRow] = rw.record;
      std::size_t i = 0, j = 0;
      const auto& ins = p.plan.inserts;
      while (i < n || j < ins.size()) {
        if (j < ins.size() && (i >= n || p.in->keys[ins[j]] < held.keys[i]))
          order.emplace_back(true, ins[j++]);
        else
          order.emplace_back(false, i++);
      }
      Replacement rp;
      rp.src = &src;
      rp.rows = order.size();
      rp.fromRow = order.size();
      // A rewrite whose bytes differ from the held row's needs a refold. (A
      // played source is redrawn from its frame below, which decides that.)
      for (const auto& rw : p.plan.rewrites) {
        for (std::size_t c = 0; c < src.columns.size() && !refold && !pl; ++c) {
          const std::uint8_t* h = heldCol(c);
          if (!h || std::memcmp(h + 4 * rw.heldRow, cellOf(*p.in, c, rw.record), 4))
            refold = true;
        }
      }
      p.next.keys.reserve(order.size());
      p.next.wm.reserve(order.size());
      if (pl) p.next.frame.reserve(order.size());
      for (std::size_t k = 0; k < order.size(); ++k) {
        const auto [fromIn, at] = order[k];
        const bool changed = fromIn || k != at || winner[at] != static_cast<std::size_t>(-1);
        if (changed) rp.fromRow = std::min(rp.fromRow, k);
        if (fromIn) {
          p.next.keys.push_back(p.in->keys[at]);
          p.next.wm.push_back(p.in->wm[at]);
          if (pl) p.next.frame.push_back(p.in->frame[at]);
        } else {
          p.next.keys.push_back(held.keys[at]);
          p.next.wm.push_back(winner[at] == static_cast<std::size_t>(-1)
                                  ? held.wm[at]
                                  : p.in->wm[winner[at]]);
          if (pl) p.next.frame.push_back(held.frame[at]);  // same tuple, same frame
        }
      }
      rp.cols.resize(src.columns.size());
      for (std::size_t c = 0; c < src.columns.size(); ++c) {
        const std::uint8_t* heldBytes = heldCol(c);
        auto& dst = rp.cols[c];
        dst.resize(4 * order.size());
        for (std::size_t k = 0; k < order.size(); ++k) {
          const auto [fromIn, at] = order[k];
          const std::uint8_t* b =
              fromIn ? cellOf(*p.in, c, at)
                     : (winner[at] != static_cast<std::size_t>(-1) ? cellOf(*p.in, c, winner[at])
                                                                   : heldBytes + 4 * at);
          std::memcpy(dst.data() + 4 * k, b, 4);
        }
      }
      if (pl) {
        // ENC-1795: keep the merged state of every frame; draw the frame shown
        // (which, while following, may now be a newer one). Nothing to draw
        // when that frame's rows are byte-for-byte what is drawn already.
        p.next.full = std::move(rp.cols);
        Replacement fr = frameReplacement(src, p.next);
        const std::size_t drawn = rowCount(src.id);
        if (fr.fromRow == fr.rows && fr.rows == drawn) continue;
        // A frame is drawn as one full build over its rows, never as an append
        // to the frame drawn before it (which may be another frame entirely).
        refold = true;
        outcome.firstChanged = std::min(outcome.firstChanged, fr.fromRow);
        repl.push_back(std::move(fr));
        continue;
      }
      outcome.firstChanged = std::min(outcome.firstChanged, rp.fromRow);
      repl.push_back(std::move(rp));
    }
    if (!repl.empty())
      if (ManifestResult r = replaceRows(repl, live, refold); !r.ok()) return r;
    if (live) noteLiveEdge();
  }
  for (auto& p : pend) {
    p.next.declared = p.in->schemaKeys;
    keyed_[p.sourceId] = std::move(p.next);
  }
  return {};
}

// ===========================================================================
// ENC-1795 — play frames along a declared key (chart-fill SPEC D-z)
// ===========================================================================
bool ManifestSceneBinding::played(const std::string& sourceId) const {
  return manifest_ && manifest_->model().play.declared &&
         manifest_->model().play.sourceId == sourceId;
}

bool ManifestSceneBinding::shownFrame(const KeyedState& st, std::int32_t& f) const {
  if (!playFollowing_) {
    f = playFrame_;
    return true;
  }
  if (st.frame.empty()) return false;  // following, and nothing held
  f = *std::max_element(st.frame.begin(), st.frame.end());
  return true;
}

ManifestSceneBinding::Replacement ManifestSceneBinding::frameReplacement(
    const ManifestModel::Source& src, const KeyedState& st) const {
  std::vector<std::size_t> sel;  // rows of `st` in the frame shown, tuple order
  std::int32_t f = 0;
  if (shownFrame(st, f))
    for (std::size_t i = 0; i < st.frame.size(); ++i)
      if (st.frame[i] == f) sel.push_back(i);
  Replacement rp;
  rp.src = &src;
  rp.rows = sel.size();
  rp.cols.resize(src.columns.size());
  const std::size_t drawn = rowCount(src.id);
  std::size_t from = std::min(sel.size(), drawn);
  for (std::size_t c = 0; c < src.columns.size(); ++c) {
    auto& dst = rp.cols[c];
    dst.resize(4 * sel.size());
    for (std::size_t k = 0; k < sel.size(); ++k)
      std::memcpy(dst.data() + 4 * k, st.full[c].data() + 4 * sel[k], 4);
    const auto hit = columns_.find(src.columns[c].bufferId);
    if (hit == columns_.end()) {
      from = 0;
      continue;
    }
    for (std::size_t k = 0; k < from; ++k)
      if (std::memcmp(dst.data() + 4 * k, hit->second.data() + 4 * k, 4)) {
        from = k;
        break;
      }
  }
  rp.fromRow = from;
  return rp;
}

ManifestResult ManifestSceneBinding::setPlayInput(const PlayInput& in) {
  if (auto f = refuseInFrame("setPlayInput"); !f.ok()) return f;
  if (!manifest_) {
    return fail(ManifestStatus::MissingSection,
                "setPlayInput: no manifest is loaded (call loadManifest first)");
  }
  const ManifestModel::PlayEntry& play = manifest_->model().play;
  if (!play.declared) {
    return fail(ManifestStatus::MissingSection,
                "setPlayInput: the loaded manifest plays nothing (add "
                "\"play\":{\"type\":\"play.frames@1\",\"source\":…,\"key\":…})");
  }
  const ManifestModel::Source* src = manifest_->model().source(play.sourceId);
  if (!src) {  // unreachable: play.frames@1 resolved it at load
    return fail(ManifestStatus::DanglingRef,
                "setPlayInput: played source '" + play.sourceId + "' is not declared");
  }
  static const KeyedState kNone;
  auto ks = keyed_.find(src->id);
  const KeyedState& st = ks == keyed_.end() ? kNone : ks->second;
  // A frame is a step count a key column holds exactly: an integer, |n| <= 2^24.
  // Review finding (ENC-1795): and, once the schema is known, a REAL point of
  // the key's line — base + n * step must not wrap an INT64 key (or overflow a
  // FLOAT64 one), the same steps discovery may name (validSteps).
  constexpr double kMaxFrame = 16777216.0;
  double lo = -kMaxFrame, hi = kMaxFrame;
  if (const StreamSchema* sch = streamSchemaByName(src->stream)) {
    const int ki = sch->keyIndex(play.key);
    if (ki >= 0 && sch->keys[static_cast<std::size_t>(ki)].compactOffered) {
      std::int64_t v0 = 0, v1 = 0;
      validSteps(sch->keys[static_cast<std::size_t>(ki)], v0, v1);
      lo = std::max(lo, static_cast<double>(v0));
      hi = std::min(hi, static_cast<double>(v1 - 1));
    }
  }
  auto frameOk = [&](double v) {
    return std::isfinite(v) && v == std::floor(v) && v >= lo && v <= hi;
  };
  const bool wasFollowing = playFollowing_;
  const std::int32_t wasFrame = playFrame_;
  switch (in.op) {
    case PlayInput::Op::Live:
      playFollowing_ = true;
      break;
    case PlayInput::Op::Seek:
      if (!frameOk(in.frame)) {
        return fail(ManifestStatus::BadParam,
                    "setPlayInput: seek frame " + num(in.frame) +
                        " is not an integer step count with |n| <= 2^24 whose key value is "
                        "base + n * step without overflow");
      }
      playFollowing_ = false;
      playFrame_ = static_cast<std::int32_t>(in.frame);
      break;
    case PlayInput::Op::Step: {
      std::int32_t at = 0;
      if (!shownFrame(st, at)) {
        return fail(ManifestStatus::BadParam,
                    "setPlayInput: step needs a frame to step from, and none is shown "
                    "(nothing is held yet; seek to a frame first)");
      }
      const double to = static_cast<double>(at) + in.by;
      if (!std::isfinite(in.by) || in.by != std::floor(in.by) || !frameOk(to)) {
        return fail(ManifestStatus::BadParam,
                    "setPlayInput: step by " + num(in.by) + " from frame " +
                        std::to_string(at) +
                        " does not land on an integer step count with |n| <= 2^24 whose key value is "
                        "base + n * step without overflow");
      }
      playFollowing_ = false;
      playFrame_ = static_cast<std::int32_t>(to);
      break;
    }
  }
  std::vector<Replacement> repl;
  repl.push_back(frameReplacement(*src, st));
  const Replacement& fr = repl.front();
  if (fr.fromRow == fr.rows && fr.rows == rowCount(src->id)) return {};  // same rows
  ManifestResult r = replaceRows(repl, /*liveAppend=*/false, /*refold=*/true);
  if (!r.ok()) {
    playFollowing_ = wasFollowing;
    playFrame_ = wasFrame;
    r.message = "setPlayInput: " + r.message;
    return r;
  }
  return discoverStep();  // like any change of what the view holds
}

ManifestResult ManifestSceneBinding::setPlayInput(const std::string& json) {
  rapidjson::Document d;
  d.Parse(json.c_str());
  if (d.HasParseError() || !d.IsObject())
    return fail(ManifestStatus::BadJson, "setPlayInput: expected a JSON object {op, ...}");
  if (ManifestResult r = checkNoDuplicateKeys(d, "setPlayInput"); !r.ok()) return r;
  auto op = d.FindMember("op");
  if (op == d.MemberEnd() || !op->value.IsString()) {
    return fail(ManifestStatus::MissingSection,
                "setPlayInput: missing 'op' (\"seek\", \"step\" or \"live\")");
  }
  const std::string name = op->value.GetString();
  PlayInput in;
  std::string param;  // the op's one param ("" for live)
  if (name == "seek") {
    in.op = PlayInput::Op::Seek;
    param = "frame";
  } else if (name == "step") {
    in.op = PlayInput::Op::Step;
    param = "by";
  } else if (name == "live") {
    in.op = PlayInput::Op::Live;
  } else {
    return fail(ManifestStatus::UnknownInstruction,
                "setPlayInput: unknown op '" + name +
                    "' (expected \"seek\", \"step\" or \"live\")");
  }
  for (auto it = d.MemberBegin(); it != d.MemberEnd(); ++it) {
    const std::string key = it->name.GetString();
    if (key == "op") continue;
    if (key != param) {
      return fail(ManifestStatus::UnknownParam,
                  "setPlayInput: " + name + " takes no param '" + key + "'");
    }
    if (!it->value.IsNumber()) {
      return fail(ManifestStatus::BadParam,
                  "setPlayInput: " + name + " param '" + key + "' must be a number");
    }
    (key == "frame" ? in.frame : in.by) = it->value.GetDouble();
  }
  if (!param.empty() && !d.HasMember(param.c_str())) {
    return fail(ManifestStatus::MissingSection,
                "setPlayInput: " + name + " needs param '" + param + "'");
  }
  return setPlayInput(in);
}

std::string ManifestSceneBinding::playJson() const {
  if (!manifest_ || !manifest_->model().play.declared) return R"({"declared":false})";
  const ManifestModel::PlayEntry& play = manifest_->model().play;
  static const KeyedState kNone;
  auto ks = keyed_.find(play.sourceId);
  const KeyedState& st = ks == keyed_.end() ? kNone : ks->second;
  auto esc = [](const std::string& s) {  // review finding: ids are not JSON-safe
    std::string o;
    for (char c : s) {
      if (c == '"' || c == '\\') o += '\\';
      o += static_cast<unsigned char>(c) < 0x20 ? ' ' : c;
    }
    return o;
  };
  std::string out = R"({"declared":true,"source":")" + esc(play.sourceId) +
                    R"(","key":")" + esc(play.key) + R"(","following":)" +
                    (playFollowing_ ? "true" : "false");
  std::int32_t f = 0;
  const bool has = shownFrame(st, f);
  out += std::string(R"(,"hasFrame":)") + (has ? "true" : "false");
  if (has) {
    out += R"(,"frame":)" + std::to_string(f);
    // The frame's key value, base + n * step, by the schema's declared form.
    const ManifestModel::Source* src = manifest_->model().source(play.sourceId);
    const StreamSchema* sch = src ? streamSchemaByName(src->stream) : nullptr;
    const int ki = sch ? sch->keyIndex(play.key) : -1;
    if (ki >= 0 && sch->keys[static_cast<std::size_t>(ki)].compactOffered) {
      const StreamKey& k = sch->keys[static_cast<std::size_t>(ki)];
      if (k.dtype == StreamKey::Dtype::Int64) {
        out += R"(,"value":")" +
               std::to_string(decodeCompactInt64(f, k.compactBase.i, k.compactStep.i)) + "\"";
      } else {
        char buf[40];
        std::snprintf(buf, sizeof buf, "%.17g",
                      decodeCompactFloat64(f, k.compactBase.f, k.compactStep.f));
        out += R"(,"value":)" + std::string(buf);
      }
    }
  }
  out += R"(,"rows":)" + std::to_string(rowCount(play.sourceId)) + R"(,"heldRows":)" +
         std::to_string(st.frame.size()) + R"(,"held":)";
  if (st.frame.empty()) return out + "null}";
  const auto mm = std::minmax_element(st.frame.begin(), st.frame.end());
  return out + "[" + std::to_string(*mm.first) + "," + std::to_string(*mm.second) + "]}";
}

// ===========================================================================
// ENC-1891 — DIAGNOSTIC / TEST ONLY: a read-only copy of the merged keyed state
// ===========================================================================
ManifestSceneBinding::KeyedStateExport ManifestSceneBinding::diagnosticKeyedState(
    const std::string& stream) const {
  KeyedStateExport out;
  out.stream = stream;
  if (!manifest_) return out;
  static const KeyedState kNone;
  for (const ManifestModel::Source& src : manifest_->model().sources) {
    if (src.stream != stream || !src.keyed()) continue;
    auto ks = keyed_.find(src.id);
    const KeyedState& st = ks == keyed_.end() ? kNone : ks->second;
    KeyedStateExport::Source s;
    s.source = src.id;
    // The keys the held rows were merged under; with no rows held, the schema
    // registered now (a schema may redeclare the keys while nothing is held).
    s.keys = st.declared;
    if (st.keys.empty() || s.keys.empty()) {
      if (const StreamSchema* sch = streamSchemaByName(stream))
        s.keys = sch->keys;
      else if (st.keys.empty())
        s.keys.clear();
    }
    // The bound field columns: every column that is not a declared key.
    std::vector<std::size_t> fieldCols;
    for (std::size_t c = 0; c < src.columns.size(); ++c) {
      const bool isKey = std::any_of(s.keys.begin(), s.keys.end(), [&](const StreamKey& k) {
        return k.name == src.columns[c].name;
      });
      if (isKey) continue;
      fieldCols.push_back(c);
      s.fields.push_back(src.columns[c].name);
    }
    const std::size_t n = st.keys.size();
    // Where each field column's held bytes are: a played source's every-frame
    // rows (`full`), else the source's own columns.
    const bool pl = played(src.id);
    std::vector<const std::uint8_t*> colBytes;
    for (std::size_t c : fieldCols) {
      const std::vector<std::uint8_t>* v = nullptr;
      if (pl) {
        if (c < st.full.size()) v = &st.full[c];
      } else {
        auto hit = columns_.find(src.columns[c].bufferId);
        if (hit != columns_.end()) v = &hit->second;
      }
      if ((v ? v->size() : 0) != 4 * n) {
        s.error = "source '" + src.id + "': column '" + src.columns[c].name + "' holds " +
                  std::to_string(v ? v->size() / 4 : 0) + " rows, the merge " +
                  std::to_string(n);
        break;
      }
      colBytes.push_back(v ? v->data() : nullptr);
    }
    if (s.error.empty() && st.wm.size() != n) {
      s.error = "source '" + src.id + "': " + std::to_string(n) + " key tuples but " +
                std::to_string(st.wm.size()) + " watermarks";
    }
    if (s.error.empty()) {
      s.rows.reserve(n);
      for (std::size_t r = 0; r < n; ++r) {
        KeyedStateExport::Row row;
        const KeyTuple& t = st.keys[r];
        row.key.resize(t.size());
        // keyTupleOf's mapping, inverted (KeyedRecords.hpp): an INT64 key had
        // its sign bit flipped; a FLOAT64 key took the IEEE total-order bits.
        for (std::size_t k = 0; k < t.size(); ++k) {
          const bool isF = k < s.keys.size() && s.keys[k].dtype == StreamKey::Dtype::Float64;
          if (!isF) {
            row.key[k].i = static_cast<std::int64_t>(t[k] ^ (std::uint64_t{1} << 63));
          } else {
            const std::uint64_t u =
                (t[k] >> 63) ? (t[k] & ~(std::uint64_t{1} << 63)) : ~t[k];
            std::memcpy(&row.key[k].f, &u, 8);
          }
        }
        row.watermark = st.wm[r];
        row.fields.resize(colBytes.size());
        for (std::size_t f = 0; f < colBytes.size(); ++f)
          std::memcpy(&row.fields[f], colBytes[f] + 4 * r, 4);
        s.rows.push_back(std::move(row));
      }
    }
    out.sources.push_back(std::move(s));
  }
  return out;
}

std::string ManifestSceneBinding::diagnosticKeyedStateJson(const KeyedStateExport& e) {
  auto num = [](double v) {
    char buf[40];
    std::snprintf(buf, sizeof buf, "%.17g", v);  // exact: round-trips the double
    return std::string(buf);
  };
  std::string out = R"({"stream":")" + jsonEscape(e.stream) + R"(","sources":[)";
  for (std::size_t si = 0; si < e.sources.size(); ++si) {
    const KeyedStateExport::Source& s = e.sources[si];
    if (si) out += ",";
    out += R"({"source":")" + jsonEscape(s.source) + R"(","keys":[)";
    for (std::size_t k = 0; k < s.keys.size(); ++k) {
      if (k) out += ",";
      out += R"({"name":")" + jsonEscape(s.keys[k].name) + R"(","dtype":")" +
             (s.keys[k].dtype == StreamKey::Dtype::Float64 ? "FLOAT64" : "INT64") + "\"}";
    }
    out += R"(],"fields":[)";
    for (std::size_t f = 0; f < s.fields.size(); ++f)
      out += (f ? ",\"" : "\"") + jsonEscape(s.fields[f]) + "\"";
    out += R"(],"rows":[)";
    for (std::size_t r = 0; r < s.rows.size(); ++r) {
      const KeyedStateExport::Row& row = s.rows[r];
      if (r) out += ",";
      out += R"({"key":[)";
      for (std::size_t k = 0; k < row.key.size(); ++k) {
        if (k) out += ",";
        const bool isF = k < s.keys.size() && s.keys[k].dtype == StreamKey::Dtype::Float64;
        out += isF ? num(row.key[k].f) : "\"" + std::to_string(row.key[k].i) + "\"";
      }
      out += R"(],"watermark":")" + std::to_string(row.watermark) + R"(","fields":[)";
      for (std::size_t f = 0; f < row.fields.size(); ++f)
        out += (f ? "," : "") + num(static_cast<double>(row.fields[f]));
      out += "]}";
    }
    out += "]";
    if (!s.error.empty()) out += R"(,"error":")" + jsonEscape(s.error) + "\"";
    out += "}";
  }
  return out + "]}";
}

// ===========================================================================
// rebuild + sync
// ===========================================================================
BufferByteSource ManifestSceneBinding::columnSource() const {
  return BufferByteSource{
      [this](Id id) -> const std::uint8_t* {
        auto it = columns_.find(id);
        return (it == columns_.end() || it->second.empty()) ? nullptr
                                                            : it->second.data();
      },
      [this](Id id) -> std::uint32_t {
        auto it = columns_.find(id);
        return it == columns_.end() ? 0u
                                    : static_cast<std::uint32_t>(it->second.size());
      }};
}

// ENC-1710: Manifest::update() encodes only the appended rows straight into the
// render store (or repacks a mark whose scale mapping moved); sync() then only
// patches the scene's vertex counts. Ids are stable, so no scene object is
// deleted and re-created on an append.
ManifestResult ManifestSceneBinding::rebuild() {
  // Nothing may reach the store until the scene is known to be ours and intact.
  refusedBeforeWrite_ = false;
  if (ManifestResult r = reconcile(); !r.ok()) {
    refusedBeforeWrite_ = true;
    return r;
  }
  ManifestResult r = manifest_->update(columnSource(), store_, idBase_ + 16);
  if (!r.ok()) return r;
  return sync(*manifest_);
}

// Mark i's ids, exactly as Manifest::build/update allocate them off idBase+16.
ManifestSceneBinding::MarkIds ManifestSceneBinding::markIds(std::size_t i) const {
  const Id first = idBase_ + 16 + 3 * static_cast<Id>(i);
  return MarkIds{first, first + 1, first + 2};
}

// ENC-1710 — runs BEFORE update() writes to the store. An incremental update
// appends onto bytes it packed earlier, so those bytes and the scene objects
// around them must still be ours and unedited.
//
//   * A wired mark is INTACT when its draw item is still on our layer, bound to
//     its geometry on its pipeline; its geometry still reads its buffer,
//     unindexed; and its buffer's store bytes are at the version sync() left
//     (nobody else wrote them: a host's buffer-deleted hook, a control-path
//     applyDataBatch / bufferKeepLast on our id …). A mark that is not intact is
//     dropped and every mark repacked. Its draw item and geometry are deleted
//     whatever state the control path left them in (they hold no data, and the
//     ids are the manifest's reserved range); its BUFFER is deleted only while
//     the store bytes under it are still the ones we wrote. A buffer whose bytes
//     someone else wrote — the control path deleted ours and created its own on
//     the id, or sent a data batch to it — is left alone and is then a squatter
//     (below): the ingest is refused by name rather than destroy those bytes.
//     Deletion happens NOW, so a hook that empties the store fires before the
//     repack, not after it.
//   * A mark that is not wired, and that THIS update will give vertices, must
//     find all three of its ids free; a control-path object on one is refused
//     by name before a byte is written. A mark that will still be empty is not
//     checked: it creates nothing and writes nothing (Manifest::update leaves
//     the store alone for a mark it never packed and that has no bytes), so a
//     squatter on it must not fail an ingest into some other source.
ManifestResult ManifestSceneBinding::reconcile() {
  const auto& marks = manifest_->model().marks;
  const BufferByteSource src = columnSource();
  bool lost = false;
  for (std::size_t i = 0; i < marks.size(); ++i) {
    const auto& md = marks[i];
    const MarkIds ids = markIds(i);
    if (wired_.count(md.id)) {
      const DrawItem* di = scene_.getDrawItem(ids.drawItem);
      const Geometry* g = scene_.getGeometry(ids.geometry);
      auto ver = storeVersion_.find(ids.buffer);
      const bool bytesOurs = ver != storeVersion_.end() &&
                             ver->second == store_.getCpuDataVersion(ids.buffer);
      const bool intact =
          di && di->geometryId == ids.geometry && di->layerId == layerId() &&
          di->pipeline == md.pipeline && scene_.getLayer(layerId()) && g &&
          g->vertexBufferId == ids.buffer && g->indexBufferId == 0 &&
          scene_.getBuffer(ids.buffer) && bytesOurs;
      if (intact) continue;
      if (di)
        command(R"({"cmd":"delete","id":)" + std::to_string(ids.drawItem) + "}", nullptr);
      if (g)
        command(R"({"cmd":"delete","id":)" + std::to_string(ids.geometry) + "}", nullptr);
      if (scene_.getBuffer(ids.buffer) && bytesOurs) {
        command(R"({"cmd":"delete","id":)" + std::to_string(ids.buffer) + "}", nullptr);
        store_.setCpuData(ids.buffer, nullptr, 0);
      }
      auto drop = [](std::vector<Id>& v, Id id) {
        v.erase(std::remove(v.begin(), v.end(), id), v.end());
      };
      drop(drawItems_, ids.drawItem);
      drop(geometries_, ids.geometry);
      drop(buffers_, ids.buffer);
      storeVersion_.erase(ids.buffer);
      wired_.erase(md.id);
      lost = true;
    }
  }
  if (lost) manifest_->resetIncremental();

  // Squatters, checked after the drops (a dropped mark may meet one now).
  for (std::size_t i = 0; i < marks.size(); ++i) {
    const auto& md = marks[i];
    if (wired_.count(md.id)) continue;
    const std::size_t rows = manifest_->model().tables.rowCount(md.tableId, src);
    if (rows < (md.mark == Mark::Line ? 2u : 1u)) continue;  // stays empty
    const MarkIds ids = markIds(i);
    for (Id id : {ids.drawItem, ids.geometry, ids.buffer}) {
      if (scene_.getDrawItem(id) || scene_.getGeometry(id) || scene_.getBuffer(id) ||
          scene_.getPane(id) || scene_.getLayer(id)) {
        return fail(ManifestStatus::DuplicateId,
                    "manifest mark '" + md.id + "': id " + std::to_string(id) +
                        " in the reserved manifest range is held by a control-path "
                        "object; nothing was written");
      }
    }
  }
  return {};
}

ManifestResult ManifestSceneBinding::sync(const Manifest& m) {
  // A wired mark that has gone back to 0 vertices (only a rolled-back first
  // ingest does that) cannot stay bound: start from a clean slate. The store
  // bytes are dropped with it, so the manifest must repack whatever it re-wires.
  for (const CompiledMark& cm : m.compiledMarks()) {
    if (cm.result.geometry.vertexCount == 0 && wired_.count(cm.id)) {
      unwireMarks();
      manifest_->resetIncremental();
      return rebuild();  // repacks every mark; the empty one is not re-wired
    }
  }

  std::string err;
  // ENC-1711 — the layout box first: every wired mark is mapped into it.
  if (ManifestResult lr = applyLayout(m); !lr.ok()) return lr;
  const bool layout = m.model().layout.declared;
  // Gutters that leave no plot area: draw nothing rather than draw over them.
  // The refusal is visible (layoutRefusal()), and the next setSurfaceSize that
  // fits wires the marks (it unwires and repacks, so update() having written
  // bytes for marks that are not wired meanwhile is harmless).
  if (layout && !box_.fits) return refreshGuides();  // ENC-1696: guides go too
  for (const CompiledMark& cm : m.compiledMarks()) {
    // A mark with nothing to draw yet (no rows, or one row of a line) gets no
    // scene objects: bindDrawItem refuses a 0-vertex geometry, and an empty
    // draw item would draw nothing anyway. It appears on the update that gives
    // it vertices.
    if (cm.result.geometry.vertexCount == 0) continue;
    const Geometry& g = cm.result.geometry;
    const DrawItem& d = cm.result.drawItem;
    const Id bufId = g.vertexBufferId;
    const Id geoId = g.id;
    const Id diId = d.id;
    // The bytes are already in the render store: update() wrote them (a tail
    // via writeRange, or a repack via setCpuData). They are compiled output,
    // not ingest data, so the host's syncAllBuffers() (an ingest mirror) never
    // overwrites them — the same rule setTextGeometry's glyph bytes follow.
    // reconcile() already dropped any mark of ours that was not intact, so a
    // mark is either wired and whole, or not wired with its ids free.
    const std::uint32_t bytes = store_.getCpuDataSize(bufId);

    if (!wired_.count(cm.id)) {
      if (ManifestResult pl = ensurePaneLayer(); !pl.ok()) return pl;
      const bool ok =
          command(R"({"cmd":"createBuffer","id":)" + std::to_string(bufId) +
                      R"(,"byteLength":)" + std::to_string(bytes) + "}",
                  &err) &&
          (buffers_.push_back(bufId), true) &&
          command(R"({"cmd":"createGeometry","id":)" + std::to_string(geoId) +
                      R"(,"vertexBufferId":)" + std::to_string(bufId) +
                      R"(,"vertexCount":)" + std::to_string(g.vertexCount) +
                      R"(,"format":")" + toString(g.format) + R"("})",
                  &err) &&
          (geometries_.push_back(geoId), true) &&
          command(R"({"cmd":"createDrawItem","id":)" + std::to_string(diId) +
                      R"(,"layerId":)" + std::to_string(layerId()) + "}",
                  &err) &&
          (drawItems_.push_back(diId), true) &&
          command(R"({"cmd":"bindDrawItem","drawItemId":)" + std::to_string(diId) +
                      R"(,"pipeline":")" + cm.pipeline + R"(","geometryId":)" +
                      std::to_string(geoId) + "}",
                  &err) &&
          (!(layout || viewBase_) ||  // ENC-1698: the view's base transform
           command(R"({"cmd":"attachTransform","drawItemId":)" + std::to_string(diId) +
                       R"(,"transformId":)" + std::to_string(transformId()) + "}",
                   &err));
      if (!ok) {
        unwireMarks();
        manifest_->resetIncremental();
        return fail(ManifestStatus::DuplicateId,
                    "manifest mark '" + cm.id + "': cannot wire into the scene: " + err);
      }
      wired_.insert(cm.id);
    } else {
      // Already wired: an append changes only how much of the buffer is drawn.
      if (Geometry* live = scene_.getGeometryMutable(geoId)) live->vertexCount = g.vertexCount;
      if (Buffer* b = scene_.getBufferMutable(bufId)) b->byteLength = bytes;
    }
    // What reconcile() compares on the next ingest: anyone else touching these
    // bytes moves the version.
    storeVersion_[bufId] = store_.getCpuDataVersion(bufId);

    // The compiled style (color / colorUp / colorDown, and whatever else the
    // encode resolved) — keep the scene's own binding fields. Re-applied on
    // every ingest, so the manifest owns its draw items' style.
    if (DrawItem* live = scene_.getDrawItemMutable(diId)) {
      DrawItem styled = d;
      styled.id = live->id;
      styled.layerId = live->layerId;
      styled.name = live->name;
      styled.pipeline = live->pipeline;
      styled.geometryId = live->geometryId;
      // The transform is re-asserted every ingest, not trusted: the plot-box
      // transform under a layout (ENC-1711), else none; applyFitTransforms()
      // below then moves a fitted mark onto its fit transform (ENC-1697). So a
      // control-path attachTransform on a manifest draw item does not persist,
      // and reconcile() need not treat one as damage (it moves no byte).
      // ENC-1698: or the view's base transform, which carries the X window.
      styled.transformId = (layout || viewBase_) ? transformId() : 0;
      applyPixelStyle(styled, d, pixelRatio_);  // ENC-1813: layout px -> device px
      *live = styled;
    }
  }
  if (ManifestResult fr = applyFitTransforms(); !fr.ok()) return fr;
  return refreshGuides();  // ENC-1696: ticks follow the new data + fit
}

// ===========================================================================
// fit transforms (ENC-1697)
// ===========================================================================
// A draw item carries ONE transform. With a `layout.pane@1` (ENC-1711) every
// mark carries the plot-box transform L; a fitted mark carries its fit transform
// F instead, so that one must be L composed with F — encoded y -> fitted
// pane-local clip (F), then pane-local -> plot box (L) — never F alone:
//   sx = L.sx, tx = L.tx, sy = L.sy * F.sy, ty = L.sy * F.ty + L.ty.
// (F's x half is the identity.) Re-run whenever either half moves.
//
// ENC-1698 — the view window V (Manifest::view()) is an x scale + offset over the
// encoded x, so it composes into the x half of BOTH transforms:
//   base (every mark):  sx = L.sx * V.sx, tx = L.sx * V.tx + L.tx, y = L's;
//   fit  (fitted marks): the same x half, the y half above.
// The base transform (transformId()) exists while a layout box or a view needs
// it; a pan or zoom over discovered space rewrites only these transforms.
ManifestResult ManifestSceneBinding::applyFitTransforms() {
  TransformParams L{};  // identity unless a layout box is in force
  if (hasLayout() && box_.fits) L = plotBoxTransform(box_);
  const ViewState& view = manifest_->view();
  if (view.active) viewBase_ = true;
  TransformParams V{};
  if (view.active) V = view.transform;
  const double vsx = static_cast<double>(L.sx) * V.sx;
  const double vtx = static_cast<double>(L.sx) * V.tx + L.tx;
  if (viewBase_ && (!hasLayout() || box_.fits)) {
    if (ManifestResult r = ensureTransform(); !r.ok()) return r;
    std::string err;
    const Id base = transformId();
    bool ok = command(R"({"cmd":"setTransform","id":)" + std::to_string(base) +
                          R"(,"sx":)" + num(vsx) + R"(,"sy":)" + num(L.sy) +
                          R"(,"tx":)" + num(vtx) + R"(,"ty":)" + num(L.ty) + "}",
                      &err);
    // Every wired mark carries the base; the fit loop below re-points fitted ones.
    for (Id di : drawItems_) {
      if (!ok) break;
      if (!scene_.getDrawItem(di)) continue;
      ok = command(R"({"cmd":"attachTransform","drawItemId":)" + std::to_string(di) +
                       R"(,"transformId":)" + std::to_string(base) + "}",
                   &err);
    }
    if (!ok) {
      return fail(ManifestStatus::DuplicateId,
                  "view window: cannot set the manifest base transform: " + err);
    }
  }
  const auto& fits = manifest_->fits();
  for (std::size_t i = 0; i < fits.size(); ++i) {
    const FitState& s = fits[i];
    if (!s.fitted) continue;
    std::vector<Id> items;
    for (const CompiledMark& cm : manifest_->compiledMarks()) {
      if (std::find(s.markIds.begin(), s.markIds.end(), cm.id) == s.markIds.end())
        continue;
      if (scene_.getDrawItem(cm.result.drawItem.id)) items.push_back(cm.result.drawItem.id);
    }
    if (items.empty()) continue;
    const Id tid = idBase_ + kTransformOffset + static_cast<Id>(i);
    std::string err;
    if (!scene_.hasTransform(tid)) {
      if (!command(R"({"cmd":"createTransform","id":)" + std::to_string(tid) + "}",
                   &err)) {
        return fail(ManifestStatus::DuplicateId,
                    "fit on scale '" + s.scaleId + "': cannot create its transform: " + err);
      }
    }
    if (std::find_if(transforms_.begin(), transforms_.end(),
                     [&](const auto& p) { return p.second == tid; }) == transforms_.end())
      transforms_.emplace_back(s.scaleId, tid);
    const double sx = vsx;
    const double tx = vtx;
    const double sy = static_cast<double>(L.sy) * s.transform.sy;
    const double ty = static_cast<double>(L.sy) * s.transform.ty + L.ty;
    const bool ok = command(R"({"cmd":"setTransform","id":)" + std::to_string(tid) +
                                R"(,"sx":)" + num(sx) + R"(,"sy":)" + num(sy) +
                                R"(,"tx":)" + num(tx) + R"(,"ty":)" + num(ty) + "}",
                            &err);
    if (!ok) {
      return fail(ManifestStatus::DuplicateId,
                  "fit on scale '" + s.scaleId + "': cannot set its transform: " + err);
    }
    for (Id di : items) {
      if (!command(R"({"cmd":"attachTransform","drawItemId":)" + std::to_string(di) +
                       R"(,"transformId":)" + std::to_string(tid) + "}",
                   &err)) {
        return fail(ManifestStatus::DuplicateId,
                    "fit on scale '" + s.scaleId + "': cannot attach its transform: " + err);
      }
    }
  }
  return {};
}

ManifestResult ManifestSceneBinding::refitOnly() {
  if (manifest_->refit(columnSource())) return rebuild();  // a reference re-anchored
  if (ManifestResult r = applyFitTransforms(); !r.ok()) return r;
  return refreshGuides();  // ENC-1696: a y axis follows its fit
}

ManifestResult ManifestSceneBinding::setVisibleXWindow(double x0, double x1) {
  if (auto f = refuseInFrame("setVisibleXWindow"); !f.ok()) return f;
  if (!manifest_) {
    return fail(ManifestStatus::MissingSection,
                "setVisibleXWindow: no manifest is loaded (call loadManifest first)");
  }
  if (!std::isfinite(x0) || !std::isfinite(x1)) {
    return fail(ManifestStatus::BadParam, "setVisibleXWindow: the window must be finite");
  }
  hasXWindow_ = true;
  xWindow0_ = x0;
  xWindow1_ = x1;
  manifest_->setVisibleXWindow(x0, x1);
  return refitOnly();
}

ManifestResult ManifestSceneBinding::clearVisibleXWindow() {
  if (auto f = refuseInFrame("clearVisibleXWindow"); !f.ok()) return f;
  if (!manifest_) return {};
  hasXWindow_ = false;
  manifest_->clearVisibleXWindow();
  return refitOnly();
}

// ===========================================================================
// viewport input (ENC-1698)
// ===========================================================================
ManifestResult ManifestSceneBinding::setViewportInput(const ViewportInput& in) {
  if (auto f = refuseInFrame("setViewportInput"); !f.ok()) return f;
  if (!manifest_) {
    return fail(ManifestStatus::MissingSection,
                "setViewportInput: no manifest is loaded (call loadManifest first)");
  }
  // Validate + record, then refresh the window so the next input starts from
  // where this one left the view.
  const ViewInputState before = manifest_->viewInput();
  if (ManifestResult r = manifest_->viewportInput(in); !r.ok()) return r;
  ManifestResult r = refitOnly();
  if (!r.ok()) {
    manifest_->setViewInput(before);
    return r;
  }
  return discoverStep();  // ENC-1718: the view may have entered undiscovered space
}

ManifestResult ManifestSceneBinding::setViewportInput(const std::string& json) {
  rapidjson::Document d;
  d.Parse(json.c_str());
  if (d.HasParseError() || !d.IsObject()) {
    return fail(ManifestStatus::BadJson,
                "setViewportInput: expected a JSON object {op, ...}");
  }
  if (ManifestResult r = checkNoDuplicateKeys(d, "setViewportInput"); !r.ok()) return r;
  auto op = d.FindMember("op");
  if (op == d.MemberEnd() || !op->value.IsString()) {
    return fail(ManifestStatus::MissingSection,
                "setViewportInput: missing 'op' (\"pan\", \"zoom\" or \"reset\")");
  }
  const std::string name = op->value.GetString();
  ViewportInput in;
  std::vector<std::string> allowed;  // the op's params, besides `op`
  std::vector<std::string> required;
  if (name == "pan") {
    in.op = ViewportInput::Op::Pan;
    allowed = required = {"dx"};
  } else if (name == "zoom") {
    in.op = ViewportInput::Op::Zoom;
    allowed = {"factor", "anchor"};
    required = {"factor"};
  } else if (name == "reset") {
    in.op = ViewportInput::Op::Reset;
  } else {
    return fail(ManifestStatus::UnknownInstruction,
                "setViewportInput: unknown op '" + name +
                    "' (expected \"pan\", \"zoom\" or \"reset\")");
  }
  for (auto it = d.MemberBegin(); it != d.MemberEnd(); ++it) {
    const std::string key = it->name.GetString();
    if (key == "op") continue;
    if (std::find(allowed.begin(), allowed.end(), key) == allowed.end()) {
      return fail(ManifestStatus::UnknownParam,
                  "setViewportInput: " + name + " takes no param '" + key + "'");
    }
    if (!it->value.IsNumber()) {
      return fail(ManifestStatus::BadParam,
                  "setViewportInput: " + name + " param '" + key + "' must be a number");
    }
    const double v = it->value.GetDouble();
    if (key == "dx") in.dx = v;
    else if (key == "factor") in.factor = v;
    else if (key == "anchor") in.anchor = v;
  }
  for (const auto& key : required) {
    if (!d.HasMember(key.c_str())) {
      return fail(ManifestStatus::MissingSection,
                  "setViewportInput: " + name + " needs param '" + key + "'");
    }
  }
  return setViewportInput(in);
}

bool ManifestSceneBinding::scaleClock(const std::string& scaleId, double& baseMs,
                                      double& periodMs) const {
  if (!manifest_) return false;
  const ManifestModel::ScaleEntry* e = manifest_->model().scaleEntry(scaleId);
  const StreamSchema* s =
      e && !e->ordinalStream.empty() ? streamSchemaByName(e->ordinalStream) : nullptr;
  return s && entryClock(*s, *e, baseMs, periodMs, nullptr, keyBase(s->name, e->ordinalKey));
}

std::string ManifestSceneBinding::viewportJson() const {
  if (!manifest_) return R"({"loaded":false})";
  const ViewState& v = manifest_->view();
  std::string out = R"({"loaded":true,"xScale":")" + v.xScaleId + R"(","active":)" +
                    (v.active ? "true" : "false") + R"(,"following":)" +
                    (v.following ? "true" : "false") + R"(,"x0":)" + num(v.x0) +
                    R"(,"x1":)" + num(v.x1) + R"(,"extent":)";
  out += v.hasExtent ? "[" + num(v.extentLo) + "," + num(v.extentHi) + "]" : "null";
  out += R"(,"transform":{"sx":)" + num(v.transform.sx) + R"(,"tx":)" +
         num(v.transform.tx) + "}";
  // ENC-1748: a time X scale over a stream's bars also reports the window in
  // wall-clock epoch-ms (t = baseMs + x * periodMs) once the basis is known.
  const ManifestModel::ScaleEntry* xs = manifest_->model().scaleEntry(v.xScaleId);
  const StreamSchema* sch = xs && !xs->ordinalStream.empty()
                                ? streamSchemaByName(xs->ordinalStream)
                                : nullptr;
  // ENC-1805: or a keyed key column, through the key's declared encoding.
  double b = 0.0, p = 0.0;
  if (sch && entryClock(*sch, *xs, b, p, nullptr, keyBase(sch->name, xs->ordinalKey))) {
    auto ms = [](double t) {  // epoch-ms needs 13+ digits; num()'s %.9g has 9
      char buf[40];
      std::snprintf(buf, sizeof buf, "%.17g", t);
      return std::string(buf);
    };
    out += R"(,"time":{"t0":)" + ms(b + v.x0 * p) + R"(,"t1":)" + ms(b + v.x1 * p) + "}";
  }
  return out + "}";
}

Id ManifestSceneBinding::fitTransformId(const std::string& scaleId) const {
  for (const auto& [sid, tid] : transforms_)
    if (sid == scaleId && scene_.hasTransform(tid)) return tid;
  return 0;
}

// ===========================================================================
// guides (ENC-1696)
// ===========================================================================
namespace {

// The box of a laid-out run's glyph quads (what lands on screen).
void quadBox(const TextLayoutResult& r, double& x0, double& y0, double& x1, double& y1) {
  // ENC-1810 — the INK box. The quads carry each glyph's SDF margin besides,
  // which is room for the edge's AA ramp, not part of the text's extent.
  x0 = r.inkMinX;
  y0 = r.inkMinY;
  x1 = r.inkMaxX;
  y1 = r.inkMaxY;
}

std::string styleCmd(Id di, const Rgba& c, const double* lineWidth) {
  std::string s = R"({"cmd":"setDrawItemStyle","drawItemId":)" + std::to_string(di) +
                  R"(,"r":)" + num(c.r) + R"(,"g":)" + num(c.g) + R"(,"b":)" + num(c.b) +
                  R"(,"a":)" + num(c.a);
  if (lineWidth) s += R"(,"lineWidth":)" + num(*lineWidth);
  return s + "}";
}

}  // namespace

// Redraw every guide from the current view: generate its segments + text runs,
// lay the text out with the host's glyph atlas, and (re)create its lineAA@1 /
// textSDF@1 draw items in the guide pane. A guide is furniture, so a failure to
// draw one is a warning (guideWarnings()), never an error that would fail the
// ingest or load that triggered the redraw.
ManifestResult ManifestSceneBinding::refreshGuides() {
  guidesStale_ = false;
  unwireGuides();
  guideWarnings_.clear();
  guidesWantFont_ = false;
  const bool any = manifest_ && !manifest_->model().guides.empty() && hasLayout() &&
                   box_.fits && box_.surfaceW > 0 && box_.surfaceH > 0;
  if (!any) {
    if (guidePaneCreated_) {
      if (scene_.getPane(guidePaneId()))
        command(R"({"cmd":"delete","id":)" + std::to_string(guidePaneId()) + "}", nullptr);
      guidePaneCreated_ = false;
    }
    return {};
  }

  // The guide pane: the whole layout pane, NOT the plot box — the data pane's
  // scissor is the plot box, so furniture in the gutters drawn there would be
  // clipped away. No clear colour, so it never erases the data pane (DC-L18).
  std::string err;
  if (guidePaneCreated_ && !scene_.getPane(guidePaneId())) guidePaneCreated_ = false;
  if (!guidePaneCreated_) {
    if (!command(R"({"cmd":"createPane","id":)" + std::to_string(guidePaneId()) +
                     R"(,"name":"manifest-guides"})",
                 &err)) {
      guideWarnings_.push_back("guides: cannot create their pane: " + err);
      return {};
    }
    guidePaneCreated_ = true;
  }
  if (const Layer* gl = scene_.getLayer(guideLayerId()); gl && gl->paneId != guidePaneId()) {
    guideWarnings_.push_back("guides: their reserved layer id " + std::to_string(guideLayerId()) +
                             " is taken by a layer of another pane; not drawn");
    return {};
  }
  if (!scene_.getLayer(guideLayerId()) &&
      !command(R"({"cmd":"createLayer","id":)" + std::to_string(guideLayerId()) +
                   R"(,"paneId":)" + std::to_string(guidePaneId()) + "}",
               &err)) {
    guideWarnings_.push_back("guides: cannot create their layer: " + err);
    return {};
  }
  const ClipRect& pr = box_.pane;
  command(R"({"cmd":"setPaneRegion","id":)" + std::to_string(guidePaneId()) +
              R"(,"clipXMin":)" + num(pr.xMin) + R"(,"clipXMax":)" + num(pr.xMax) +
              R"(,"clipYMin":)" + num(pr.yMin) + R"(,"clipYMax":)" + num(pr.yMax) + "}",
          nullptr);

  const double W = box_.surfaceW;
  const double H = box_.surfaceH;
  const bool haveFont = atlas_ && atlas_->fontLoaded();
  guidesWantFont_ = !haveFont;
  // Lay a run out at the origin: fontPx layout px -> clip height, and an x scale
  // of H/W so glyphs keep the font's proportions on a non-square canvas.
  auto layoutRun = [&](const std::string& text, double fontPx, TextLayoutResult& out) {
    if (!haveFont) return false;
    std::vector<std::uint32_t> cps;
    cps.reserve(text.size());
    for (unsigned char c : text) cps.push_back(c);
    if (!cps.empty()) atlas_->ensureGlyphs(cps.data(), static_cast<std::uint32_t>(cps.size()));
    const float fontSize = static_cast<float>(fontPx * pixelRatio_ * 2.0 / H);
    out = layoutText(*atlas_, text.c_str(), 0.0f, 0.0f, fontSize,
                     static_cast<float>(atlas_->glyphPx()), static_cast<float>(H / W));
    return out.glyphCount > 0;
  };
  GuideMeasure measure = [&](const std::string& text, double fontPx, double& w, double& h) {
    TextLayoutResult r;
    if (!layoutRun(text, fontPx, r)) return false;
    double x0, y0, x1, y1;
    quadBox(r, x0, y0, x1, y1);
    w = x1 - x0;
    h = y1 - y0;
    return true;
  };
  auto basis = [this](const std::string& scaleId, double& baseMs, double& periodMs) {
    return scaleClock(scaleId, baseMs, periodMs);
  };
  const GuideContext ctx{*manifest_, manifest_->model().layout, box_, measure, haveFont, basis};

  const auto& guides = manifest_->model().guides;
  for (std::size_t i = 0; i < guides.size(); ++i) {
    GuideOutput out;
    guides[i].generate(ctx, out);
    for (auto& w : out.warnings) guideWarnings_.push_back(std::move(w));
    const Id base = idBase_ + kGuideOffset + static_cast<Id>(8 * i);

    auto emit = [&](Id k, const char* format, const char* pipeline, std::uint32_t count,
                    const std::vector<float>& data, const std::string& style) {
      const Id buf = base + k, geo = base + k + 1, di = base + k + 2;
      const auto bytes = static_cast<std::uint32_t>(data.size() * sizeof(float));
      const bool ok =
          command(R"({"cmd":"createBuffer","id":)" + std::to_string(buf) +
                      R"(,"byteLength":)" + std::to_string(bytes) + "}",
                  &err) &&
          (guideBuffers_.push_back(buf), true) &&
          command(R"({"cmd":"createGeometry","id":)" + std::to_string(geo) +
                      R"(,"vertexBufferId":)" + std::to_string(buf) +
                      R"(,"vertexCount":)" + std::to_string(count) + R"(,"format":")" +
                      format + R"("})",
                  &err) &&
          (guideGeometries_.push_back(geo), true) &&
          command(R"({"cmd":"createDrawItem","id":)" + std::to_string(di) +
                      R"(,"layerId":)" + std::to_string(guideLayerId()) + "}",
                  &err) &&
          (guideItems_.push_back(di), true) &&
          command(R"({"cmd":"bindDrawItem","drawItemId":)" + std::to_string(di) +
                      R"(,"pipeline":")" + pipeline + R"(","geometryId":)" +
                      std::to_string(geo) + "}",
                  &err) &&
          command(style, &err);
      if (!ok) {
        guideWarnings_.push_back(guides[i].where + ": cannot draw it: " + err);
        return;
      }
      store_.setCpuData(buf, reinterpret_cast<const std::uint8_t*>(data.data()), bytes);
    };

    const auto nseg = static_cast<std::uint32_t>(out.segments.size() / 4);
    if (nseg > 0) {
      const double lw = out.lineWidthPx * pixelRatio_;
      emit(0, "rect4", "lineAA@1", nseg, out.segments, styleCmd(base + 2, out.lineColor, &lw));
    }

    std::vector<float> glyphs;
    for (const GuideText& t : out.texts) {
      TextLayoutResult r;
      if (!layoutRun(t.text, t.fontPx, r)) continue;
      double x0, y0, x1, y1;
      quadBox(r, x0, y0, x1, y1);
      const double dx = t.alignH == TextAlignH::Left     ? t.x - x0
                        : t.alignH == TextAlignH::Right  ? t.x - x1
                                                         : t.x - (x0 + x1) * 0.5;
      const double dy = t.alignV == TextAlignV::Top      ? t.y - y1
                        : t.alignV == TextAlignV::Bottom ? t.y - y0
                                                         : t.y - (y0 + y1) * 0.5;
      for (std::size_t g = 0; g + 7 < r.glyphInstances.size(); g += 8) {
        glyphs.push_back(static_cast<float>(r.glyphInstances[g] + dx));
        glyphs.push_back(static_cast<float>(r.glyphInstances[g + 1] + dy));
        glyphs.push_back(static_cast<float>(r.glyphInstances[g + 2] + dx));
        glyphs.push_back(static_cast<float>(r.glyphInstances[g + 3] + dy));
        for (std::size_t k = 4; k < 8; ++k) glyphs.push_back(r.glyphInstances[g + k]);
      }
    }
    if (!glyphs.empty()) {
      emit(3, "glyph8", "textSDF@1", static_cast<std::uint32_t>(glyphs.size() / 8), glyphs,
           styleCmd(base + 5, out.textColor, nullptr));
    }
  }
  return {};
}

void ManifestSceneBinding::unwireGuides() {
  for (Id id : guideItems_)
    command(R"({"cmd":"delete","id":)" + std::to_string(id) + "}", nullptr);
  for (Id id : guideGeometries_)
    command(R"({"cmd":"delete","id":)" + std::to_string(id) + "}", nullptr);
  for (Id id : guideBuffers_) {
    command(R"({"cmd":"delete","id":)" + std::to_string(id) + "}", nullptr);
    store_.setCpuData(id, nullptr, 0);
  }
  guideItems_.clear();
  guideGeometries_.clear();
  guideBuffers_.clear();
}

void ManifestSceneBinding::unwireMarks() {
  // Draw items first (they reference geometries), then geometries, then buffers.
  for (Id id : drawItems_)
    command(R"({"cmd":"delete","id":)" + std::to_string(id) + "}", nullptr);
  for (Id id : geometries_)
    command(R"({"cmd":"delete","id":)" + std::to_string(id) + "}", nullptr);
  for (Id id : buffers_) {
    command(R"({"cmd":"delete","id":)" + std::to_string(id) + "}", nullptr);
    store_.setCpuData(id, nullptr, 0);
  }
  for (const auto& [sid, tid] : transforms_)
    command(R"({"cmd":"delete","id":)" + std::to_string(tid) + "}", nullptr);
  drawItems_.clear();
  geometries_.clear();
  buffers_.clear();
  wired_.clear();
  storeVersion_.clear();
  transforms_.clear();
}

void ManifestSceneBinding::clear() {
  unwireMarks();
  unwireGuides();  // ENC-1696
  guideWarnings_.clear();
  guidesWantFont_ = false;
  if (guidePaneCreated_) {
    if (scene_.getPane(guidePaneId()))
      command(R"({"cmd":"delete","id":)" + std::to_string(guidePaneId()) + "}", nullptr);
    guidePaneCreated_ = false;
  }
  if (transformCreated_ && scene_.getTransform(transformId())) {
    command(R"({"cmd":"delete","id":)" + std::to_string(transformId()) + "}", nullptr);
  }
  transformCreated_ = false;
  regionSet_ = false;
  viewBase_ = false;  // ENC-1698
  box_ = PlotBox{};
  if (paneCreated_) {
    command(R"({"cmd":"delete","id":)" + std::to_string(paneId()) + "}", nullptr);
    paneCreated_ = false;
  }
  manifest_.reset();
  columns_.clear();
  rows_.clear();
  bucketIndex_.clear();  // ENC-1721
  keyed_.clear();        // ENC-1784
  keyBases_.clear();     // ENC-1838
  playFollowing_ = true;  // ENC-1795: a new view follows its newest frame
  playFrame_ = 0;
  queue_.clear();        // ENC-1718
  inFlight_.clear();
  open_.clear();         // ENC-1916
  loseRegionChunks();   // ENC-1884
  startAsked_.clear();   // ENC-1786
  // ENC-1695: everything the binding holds, stream schemas and counters too.
  schemas_.clear();
  wireSchemas_.clear();  // ENC-1895
  dropUnregFrames_ = dropUnregBytes_ = dropUnboundFrames_ = dropUnboundBytes_ = 0;
}

}  // namespace dc
