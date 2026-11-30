// ENC-605 (P1.14) — Manifest v0 front-end. See Manifest.hpp.
//
// ENC-1691: load() no longer knows any instruction. It walks the sections the
// instruction registry declares, resolves each node to a unit by `name@major`, and
// lets the unit's params schema and apply step do the rest (Instruction.hpp). The
// v0 parse that used to live here (parseData / parseCoords / parseScales /
// parseMarks) is now the units under src/manifest/instructions/.
#include "dc/manifest/Manifest.hpp"

#include "dc/manifest/Instruction.hpp"

#include <rapidjson/document.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <unordered_set>

namespace dc {

const char* toString(ManifestStatus s) {
  switch (s) {
    case ManifestStatus::Ok: return "Ok";
    case ManifestStatus::BadJson: return "BadJson";
    case ManifestStatus::MissingSection: return "MissingSection";
    case ManifestStatus::UnknownCoords: return "UnknownCoords";
    case ManifestStatus::UnknownDType: return "UnknownDType";
    case ManifestStatus::UnknownScaleType: return "UnknownScaleType";
    case ManifestStatus::UnknownMarkType: return "UnknownMarkType";
    case ManifestStatus::UnknownPipeline: return "UnknownPipeline";
    case ManifestStatus::DuplicateId: return "DuplicateId";
    case ManifestStatus::DanglingRef: return "DanglingRef";
    case ManifestStatus::DTypeMismatch: return "DTypeMismatch";
    case ManifestStatus::EncodeRejected: return "EncodeRejected";
    case ManifestStatus::UnknownInstruction: return "UnknownInstruction";
    case ManifestStatus::UnknownMajor: return "UnknownMajor";
    case ManifestStatus::UnknownParam: return "UnknownParam";
    case ManifestStatus::BadParam: return "BadParam";
    case ManifestStatus::UnknownTopLevelKey: return "UnknownTopLevelKey";
    case ManifestStatus::UnknownVersion: return "UnknownVersion";
    case ManifestStatus::UnknownColumn: return "UnknownColumn";
    case ManifestStatus::TransformRejected: return "TransformRejected";
    case ManifestStatus::DagCycle: return "DagCycle";
    case ManifestStatus::TransformNotExecuted: return "TransformNotExecuted";
  }
  return "Unknown";
}

namespace {

ManifestResult fail(ManifestStatus s, std::string msg) {
  return ManifestResult{s, std::move(msg)};
}

}  // namespace

// ===========================================================================
// load() — dispatch every node through the registry
// ===========================================================================
ManifestResult Manifest::load(const std::string& jsonText) {
  return load(jsonText, InstructionRegistry::global());
}

ManifestResult Manifest::load(const std::string& jsonText,
                              const InstructionRegistry& registry) {
  // Reset prior state (load is idempotent).
  *this = Manifest{};

  rapidjson::Document d;
  d.Parse(jsonText.c_str());
  if (d.HasParseError() || !d.IsObject()) {
    return fail(ManifestStatus::BadJson, "manifest: invalid JSON object");
  }
  // ENC-1709: the same walk ManifestValidator runs (Instruction.hpp).
  ManifestResult r = dispatchManifest(d, registry, model_);
  if (!r.ok()) return r;
  // ENC-1697: one FitState per fitted scale, nothing fitted yet.
  for (const auto& f : model_.fits) {
    FitState s;
    s.scaleId = f.scaleId;
    s.policy = f.policy;
    s.modifiers = f.modifiers;
    for (const auto& ser : f.series) s.markIds.push_back(ser.markId);
    fitStates_.push_back(std::move(s));
  }
  // ENC-1698: the view's X scale. A follow policy has already resolved (and
  // required) it; without one, a viewport input needs it, and is refused with
  // this reason when there is none.
  if (!model_.viewXScale.empty()) {
    view_.xScaleId = model_.viewXScale;
  } else {
    std::string xs;
    ManifestResult vr = resolveViewXScale(model_, &xs);
    if (vr.ok()) view_.xScaleId = xs;
    else viewError_ = vr.message;
  }
  input_.following = model_.follow.declared;
  return r;
}

// ===========================================================================
// view X scale (ENC-1698) — see resolveViewXScale in ManifestModel.hpp
// ===========================================================================
ManifestResult resolveViewXScale(const ManifestModel& m, std::string* scaleId) {
  std::string found;
  std::string firstMark;
  for (const auto& md : m.marks) {
    for (const auto& cd : md.channels) {
      if (cd.channel != Channel::X && cd.channel != Channel::X2) continue;
      const std::string at = "mark '" + md.id + "' channel '" + toString(cd.channel) + "'";
      if (cd.isConstant || cd.scaleId.empty()) {
        return ManifestResult{
            ManifestStatus::BadParam,
            at + " is placed " +
                (cd.isConstant ? std::string("at a constant x") : std::string("with no scale")) +
                "; a view window moves every mark through one X scale, so every x "
                "channel must bind it (LIMITATIONS.md DC-L-1698)",
            md.id, "marks['" + md.id + "'].encoding"};
      }
      if (found.empty()) {
        found = cd.scaleId;
        firstMark = md.id;
      } else if (cd.scaleId != found) {
        return ManifestResult{
            ManifestStatus::BadParam,
            at + " binds scale '" + cd.scaleId + "' while mark '" + firstMark +
                "' binds '" + found + "'; a view window moves every mark through ONE "
                "X scale (LIMITATIONS.md DC-L-1698)",
            md.id, "marks['" + md.id + "'].encoding"};
      }
    }
  }
  if (found.empty()) {
    return ManifestResult{ManifestStatus::MissingSection,
                          "no mark places x through a scale, so there is no X window "
                          "to move"};
  }
  const ManifestModel::ScaleEntry* e = m.scaleEntry(found);
  if (!e || (e->type != ScaleType::Linear && e->type != ScaleType::Time)) {
    return ManifestResult{
        ManifestStatus::BadParam,
        "X scale '" + found + "' is " + (e ? e->instruction : std::string("undeclared")) +
            "; a view window pans and zooms a continuous scale (scale.linear, scale.time)",
        found, "scales['" + found + "']"};
  }
  *scaleId = found;
  return {};
}

// ===========================================================================
// fit (ENC-1697) — see FitState in Manifest.hpp
// ===========================================================================
namespace {

// A zero-span fit (one row, or flat data) has no slope; open it symmetrically.
void openDegenerate(double& lo, double& hi) {
  if (hi > lo) return;
  const double h = lo != 0.0 ? std::fabs(lo) * 0.01 : 0.5;
  lo -= h;
  hi += h;
}

// Does a reference [refLo, refHi] still resolve [lo, hi] in f32? (kFitMaxRatio)
bool spanHolds(double refLo, double refHi, double lo, double hi) {
  const double ref = refHi - refLo;
  const double fit = hi - lo;
  const double ratio = ref / fit;
  if (!std::isfinite(ratio) || ratio > kFitMaxRatio || ratio < 1.0 / kFitMaxRatio)
    return false;
  const double p0 = (lo - refLo) / ref;
  const double p1 = (hi - refLo) / ref;
  return std::fabs(p0) <= kFitMaxRatio && std::fabs(p1) <= kFitMaxRatio;
}

bool referenceHolds(const FitState& s) { return spanHolds(s.refLo, s.refHi, s.lo, s.hi); }

// encoded = r0 + (v - a0) k / (a1 - a0);  want  r0 + (v - f0) k / (f1 - f0)
//   => sy = (a1 - a0) / (f1 - f0),  ty = r0 + (a0 - f0) k / (f1 - f0) - r0 sy.
TransformParams fitTransform(const FitState& s, const Range& r) {
  const double k = r.r1 - r.r0;
  const double span = s.hi - s.lo;
  const double sy = (s.refHi - s.refLo) / span;
  const double ty = r.r0 + (s.refLo - s.lo) * k / span - r.r0 * sy;
  TransformParams t;
  t.sy = static_cast<float>(sy);
  t.ty = static_cast<float>(ty);
  return t;
}

}  // namespace

bool Manifest::runFits(const BufferByteSource& src) {
  bool reanchored = false;
  for (std::size_t i = 0; i < model_.fits.size(); ++i) {
    auto& f = model_.fits[i];
    FitState& s = fitStates_[i];
    // Each series' visible X window.
    for (auto& ser : f.series) {
      ser.hasWindow = false;
      if (hasXWindow_) {
        ser.hasWindow = true;
        ser.x0 = xWindow0_;
        ser.x1 = xWindow1_;
      } else if (view_.active && ser.xScaleId == view_.xScaleId) {
        // ENC-1698: the view window (follow / pan / zoom) is what is visible.
        ser.hasWindow = true;
        ser.x0 = std::min(view_.x0, view_.x1);
        ser.x1 = std::max(view_.x0, view_.x1);
      } else if (!ser.xScaleId.empty()) {
        const auto* xs = model_.scaleEntry(ser.xScaleId);
        if (xs && !xs->scale->domain().empty) {
          ser.hasWindow = true;
          ser.x0 = std::min(xs->scale->domain().min, xs->scale->domain().max);
          ser.x1 = std::max(xs->scale->domain().min, xs->scale->domain().max);
        }
      }
    }
    double lo = 0.0, hi = 0.0;
    const ManifestModel::FitInput in{model_.tables, src, f.series};
    if (!f.compute(in, lo, hi)) continue;  // nothing to fit: hold the last fit
    for (const auto& mod : f.modify) mod(lo, hi);
    openDegenerate(lo, hi);
    // A span f64 cannot hold (|lo|, |hi| near DBL_MAX) has no transform: hold.
    if (!std::isfinite(hi - lo)) continue;
    auto& entry = model_.scales[model_.scaleById.at(f.scaleId)];
    if (entry.nice) {
      LinearScale tmp(Domain{lo, hi, false}, Range{0.0, 1.0});
      tmp.nice(entry.niceTarget);
      lo = tmp.domain().min;
      hi = tmp.domain().max;
    }
    s.fitted = true;
    s.lo = lo;
    s.hi = hi;
    if (!s.anchored || !referenceHolds(s)) {
      s.anchored = true;
      s.refLo = lo;
      s.refHi = hi;
      entry.scale->setDomain(lo, hi);
      reanchored = true;
    }
    s.transform = fitTransform(s, entry.scale->range());
  }
  return reanchored;
}

bool Manifest::refit(const BufferByteSource& src) { return runFits(src); }

void Manifest::setVisibleXWindow(double x0, double x1) {
  hasXWindow_ = true;
  xWindow0_ = std::min(x0, x1);
  xWindow1_ = std::max(x0, x1);
}

void Manifest::clearVisibleXWindow() { hasXWindow_ = false; }

const FitState* Manifest::fit(const std::string& scaleId) const {
  for (const auto& s : fitStates_)
    if (s.scaleId == scaleId) return &s;
  return nullptr;
}

// ===========================================================================
// build() — re-fold auto-domains + run the encode pass per mark (§6.1 #3 gate)
// ===========================================================================
ManifestResult Manifest::build(const BufferByteSource& src, Id firstId) {
  // 0) ENC-1709: transforms load (they are registered units, so the data-free
  //    check and load agree), but build() does not run them — a transform output
  //    has no bytes. Drawing from one, or auto-domaining over one, would render
  //    an empty or stale frame with nothing rejected, so refuse it by name
  //    instead (LIMITATIONS.md DC-L-1709).
  for (const auto& md : model_.marks) {
    const auto* s = model_.source(md.from);
    if (s && !s->producer.empty()) {
      return ManifestResult{
          ManifestStatus::TransformNotExecuted,
          "mark '" + md.id + "' draws from transform '" + s->producer +
              "', and Manifest::build does not execute transforms",
          md.id, "marks['" + md.id + "'].from"};
    }
  }
  for (const auto& sd : model_.scales) {
    if (!sd.autodomain) continue;
    for (const auto& s : model_.sources) {
      if (s.tableId == sd.domainTable && !s.producer.empty()) {
        return ManifestResult{
            ManifestStatus::TransformNotExecuted,
            "scale '" + sd.id + "' auto-domains over transform '" + s.producer +
                "', and Manifest::build does not execute transforms",
            sd.id, "scales['" + sd.id + "'].domainFrom.data"};
      }
    }
  }

  // 1) Re-fold every auto-domained scale over its live column(s) (O(Δ)). The
  //    scale's unit supplied the refold; build() knows no scale class.
  for (auto& sd : model_.scales) {
    if (sd.autodomain && sd.refold) sd.refold(model_.tables, src);
  }

  // 1b) ENC-1697: run the fits (after the x scales folded — their domains are the
  //     default visible window). A fitted scale encodes against its reference.
  runFits(src);

  // 2) Run the encode pass per mark, allocating ids densely off firstId.
  compiled_.clear();
  Id nextId = firstId;
  for (auto& md : model_.marks) {
    Encoding enc;
    for (const auto& cd : md.channels) {
      if (cd.isConstant) {
        enc.constant(cd.channel, cd.value);
      } else {
        const Scale* sc = nullptr;
        if (!cd.scaleId.empty()) sc = model_.scaleEntry(cd.scaleId)->scale.get();
        enc.set(cd.channel, ChannelBinding::fieldScaled(cd.field, sc));
      }
    }
    if (md.color) enc.setColor(*md.color);
    if (md.colorUp) enc.setColorUp(*md.colorUp);
    if (md.colorDown) enc.setColorDown(*md.colorDown);

    const Id geoId = nextId++;
    const Id diId = nextId++;
    const Id vbId = nextId++;

    // §6.1 #3 — the authoritative validateDrawItem-at-compile gate.
    EncodeResult res = encodePass_.compile(md.mark, enc, model_.tables, md.tableId,
                                           src, geoId, diId, vbId, nullptr,
                                           md.lineStyle);
    if (!res.ok) {
      return fail(ManifestStatus::EncodeRejected,
                  "mark '" + md.id + "' (" + md.pipeline + "): encode rejected: " +
                      std::string(toString(res.error)) + " — " + res.message);
    }
    res.drawItem.pipeline = md.pipeline;

    CompiledMark cm;
    cm.id = md.id;
    cm.mark = md.mark;
    cm.lineStyle = md.lineStyle;
    cm.pipeline = md.pipeline;
    cm.result = std::move(res);
    compiled_.push_back(std::move(cm));
  }

  return ManifestResult{};
}

// ===========================================================================
// accessors
// ===========================================================================
std::optional<Id> Manifest::tableId(const std::string& sourceId) const {
  const auto* s = model_.source(sourceId);
  if (!s) return std::nullopt;
  return s->tableId;
}

std::optional<Id> Manifest::columnBufferId(const std::string& sourceId,
                                           const std::string& column) const {
  const auto* s = model_.source(sourceId);
  if (!s) return std::nullopt;
  auto cit = s->columnByName.find(column);
  if (cit == s->columnByName.end()) return std::nullopt;
  return s->columns[cit->second].bufferId;
}

const Scale* Manifest::scale(const std::string& scaleId) const {
  const auto* e = model_.scaleEntry(scaleId);
  return e ? e->scale.get() : nullptr;
}

Scale* Manifest::scale(const std::string& scaleId) {
  auto it = model_.scaleById.find(scaleId);
  if (it == model_.scaleById.end()) return nullptr;
  return model_.scales[it->second].scale.get();
}

const CompiledMark* Manifest::compiledMark(const std::string& markId) const {
  for (const auto& cm : compiled_)
    if (cm.id == markId) return &cm;
  return nullptr;
}

}  // namespace dc
