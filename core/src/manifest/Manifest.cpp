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
  // ENC-1786: full precision, so a number written as an exact key value
  // (%.17g) reads back as that value — the schema and the region ranges are
  // parsed this way too (StreamSchema.cpp), and discover.start@1 compares them.
  d.Parse<rapidjson::kParseFullPrecisionFlag>(jsonText.c_str());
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
// ENC-1748 — the scale dtype check, with scale.time@1 over a stream's x lane
// ===========================================================================
std::string ManifestModel::bindColumnToScale(ScaleEntry& e, const Source& src,
                                             const std::string& field, DType d) {
  // ENC-1805: a keyed source's KEY column is the keyed form of the x lane — its
  // clock is the key's declared encoding (the host binding checks it is the
  // event-time key once the schema is known).
  const bool isKey = src.keyed() && std::find(src.streamKeys.begin(), src.streamKeys.end(),
                                              field) != src.streamKeys.end();
  const bool streamX = e.acceptsStreamX && !src.stream.empty() &&
                       (src.keyed() ? isKey : field == "x") && d == DType::F32;
  if (!streamX && !e.acceptsDType(d)) {
    std::string msg = "rejects field '" + field + "' of dtype '" + toString(d) + "'";
    if (e.acceptsStreamX && d == DType::F32) {
      msg += "; " + e.instruction +
             " maps an epoch-ms `timestamp` column, the ordinal `x` lane of a "
             "source.stream@1 source (whose stream schema carries a timeBasis), or a "
             "keyed source's event-time key";
    }
    return msg;
  }
  if (streamX) {
    const std::string lane = isKey ? "key '" + field + "'" : std::string("ordinal x lane");
    if (e.timestampBound) {
      return "binds stream '" + src.stream + "''s " + lane + ", but the scale already "
             "maps an epoch-ms timestamp column; a scale maps one kind of time value";
    }
    if (!e.ordinalStream.empty() && e.ordinalStream != src.stream) {
      return "binds stream '" + src.stream + "''s " + lane + ", but the scale already "
             "maps stream '" + e.ordinalStream + "''s; two streams' bars need not share "
             "one time basis";
    }
    const std::string key = isKey ? field : std::string();
    int form = -1;
    if (isKey) {
      auto pref = src.keyForm.find(field);
      if (pref != src.keyForm.end()) form = static_cast<int>(pref->second);
    }
    if (!e.ordinalStream.empty() && e.ordinalKey != key) {
      return "binds stream '" + src.stream + "''s " + lane + ", but the scale already maps " +
             (e.ordinalKey.empty() ? std::string("its ordinal x lane")
                                   : "its key '" + e.ordinalKey + "'") +
             "; one scale maps one column's clock";
    }
    e.ordinalStream = src.stream;
    e.ordinalKey = key;
    if (std::find(e.ordinalKeyForms.begin(), e.ordinalKeyForms.end(), form) ==
        e.ordinalKeyForms.end())
      e.ordinalKeyForms.push_back(form);
    if (e.scale && e.scale->type() == ScaleType::Time)
      static_cast<TimeScale*>(e.scale.get())->setOrdinal(true);
  } else if (e.acceptsStreamX && d == DType::Timestamp) {
    if (!e.ordinalStream.empty()) {
      return "binds timestamp column '" + field + "', but the scale already maps stream '" +
             e.ordinalStream + "''s ordinal x lane; a scale maps one kind of time value";
    }
    e.timestampBound = true;
  }
  return {};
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
    const ManifestModel::FitInput in{model_.tables, src, f.series, fitRescan_};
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
  fitRescan_ = false;  // ENC-1717: every policy has now seen the whole table
  return reanchored;
}

bool Manifest::refit(const BufferByteSource& src) {
  // ENC-1698: the view first — a fit.visibleX@1 reads its window.
  updateView(src, /*rescan=*/false);
  bool stale = false;
  if (view_.active && view_.anchored &&
      !spanHolds(view_.ref0, view_.ref1, std::min(view_.x0, view_.x1),
                 std::max(view_.x0, view_.x1))) {
    stale = true;  // the X reference no longer resolves the window: re-encode
  }
  // Review fix: a view that just went inactive (a reset with no follow policy)
  // shows the X scale's own domain with an identity transform, so bytes encoded
  // against a moved reference would be drawn in the wrong place: re-encode.
  if (!view_.active && view_.anchored && !view_.xScaleId.empty()) {
    const ManifestModel::ScaleEntry* xs = model_.scaleEntry(view_.xScaleId);
    const Domain& dom = xs->scale->domain();
    if (!dom.empty && (dom.min != view_.ref0 || dom.max != view_.ref1)) stale = true;
  }
  updateViewTransform();
  const bool fitStale = runFits(src);
  return stale || fitStale;
}

// ===========================================================================
// view window (ENC-1698) — see ViewState in Manifest.hpp
// ===========================================================================
void Manifest::updateView(const BufferByteSource& src, bool rescan) {
  view_.active = false;
  view_.following = false;
  if (view_.xScaleId.empty()) return;
  const ManifestModel::ScaleEntry* xs = model_.scaleEntry(view_.xScaleId);
  if (!xs) return;

  if (rescan) {
    // Discovered space: the x range of every row the marks place. The x
    // channels all bind the view scale (resolveViewXScale), so their fields are
    // in its units. Folded O(Δ): each field resumes at the rows it has already
    // folded (extentRows_); a column that shrank (never on an append) folds
    // everything again from row 0.
    std::size_t rows = 0;
    auto fold = [&](double v) {
      if (!std::isfinite(v)) return;
      if (!view_.hasExtent) {
        view_.extentLo = view_.extentHi = v;
        view_.hasExtent = true;
      } else {
        view_.extentLo = std::min(view_.extentLo, v);
        view_.extentHi = std::max(view_.extentHi, v);
      }
    };
    for (int pass = 0; pass < 2; ++pass) {
      bool shrank = false;
      std::unordered_set<std::string> seen;
      for (const auto& md : model_.marks) {
        const ManifestModel::Source* s = model_.source(md.from);
        if (!s) continue;
        for (const auto& cd : md.channels) {
          if ((cd.channel != Channel::X && cd.channel != Channel::X2) || cd.isConstant)
            continue;
          const std::string key = md.from + "\n" + cd.field;
          if (!seen.insert(key).second) continue;
          auto ci = s->columnByName.find(cd.field);
          if (ci == s->columnByName.end()) continue;
          std::size_t& done = extentRows_[key];
          const bool ts = s->columns[ci->second].dtype == DType::Timestamp;
          ColumnView<std::int64_t> tcol;
          ColumnView<float> fcol;
          std::size_t n = 0;
          if (ts) {
            tcol = model_.tables.viewTimestamp(md.tableId, cd.field, src);
            n = tcol.valid() ? tcol.count : 0;
          } else {
            fcol = model_.tables.viewF32(md.tableId, cd.field, src);
            n = fcol.valid() ? fcol.count : 0;
          }
          if (n < done) {
            shrank = true;
            break;
          }
          for (std::size_t i = done; i < n; ++i)
            fold(ts ? static_cast<double>(tcol[i]) : static_cast<double>(fcol[i]));
          done = n;
          // Review fix: the SUM over x fields, so an append to any source (not
          // just the largest) is a growth that re-pins follow.live@1.
          rows += n;
        }
        if (shrank) break;
      }
      if (!shrank) break;
      // Start over from row 0 (the second pass cannot shrink again).
      extentRows_.clear();
      view_.hasExtent = false;
      rows = 0;
    }
    // follow.live@1 resumes following on an append (the rows grew).
    // ENC-1717: rows that arrived out of order (a region) are not an append.
    if (rows > input_.rows && !rowsNotAppend_ && model_.follow.declared &&
        model_.follow.resumeOnAppend)
      input_.following = true;
    input_.rows = rows;
    rowsNotAppend_ = false;
  }

  // The window's width: the user's (after a pan / zoom), else the X domain's.
  const Domain& dom = xs->scale->domain();
  const bool haveDom = !dom.empty && dom.max > dom.min;
  double w = 0.0;
  if (input_.touched) w = input_.width;
  else if (haveDom) w = dom.max - dom.min;
  else if (view_.hasExtent) w = view_.extentHi - view_.extentLo;
  if (!(w > 0.0) || !std::isfinite(w)) {
    // Nothing to size a window by yet (no domain, < 2 distinct x): the view is
    // the X scale's own, untouched.
    if (haveDom) {
      view_.x0 = dom.min;
      view_.x1 = dom.max;
    }
    return;
  }

  const bool active = model_.follow.declared || input_.touched;
  // ENC-1718: under an open canvas the pin is the live edge when it is newer.
  const bool liveEdge = model_.viewOpenCanvas && input_.hasLiveEdge;
  const double pinHi = !liveEdge          ? view_.extentHi
                       : view_.hasExtent ? std::max(view_.extentHi, input_.liveEdge)
                                         : input_.liveEdge;
  double x0;
  if (!active) {
    x0 = haveDom ? dom.min : view_.extentLo;
  } else if (input_.following && (view_.hasExtent || liveEdge)) {
    x0 = pinHi - w;  // pinned: the newest bar is the right edge
  } else if (input_.touched) {
    x0 = input_.x0;
  } else {
    x0 = haveDom ? dom.min : view_.extentLo;  // following, but nothing discovered
  }
  // ENC-1718: a manifest that rediscovers (discover.onEnter@1) lets the window
  // enter undiscovered space — that is how it gets requested. Unloaded space is
  // discovered-and-empty, so the window is not held to the rows.
  if (active && view_.hasExtent && !model_.viewOpenCanvas) {
    // Clamp to discovered space: x0 between extentLo and extentHi - w (either
    // order, so a window wider than the data still covers all of it).
    const double a = view_.extentLo;
    const double b = view_.extentHi - w;
    x0 = std::clamp(x0, std::min(a, b), std::max(a, b));
  }
  view_.active = active;
  view_.following = active && input_.following;
  view_.x0 = x0;
  view_.x1 = x0 + w;
  if (input_.touched) input_.x0 = x0;  // a later pan starts where the view is
}

void Manifest::updateViewTransform() {
  view_.transform = TransformParams{};
  if (!view_.active || !view_.anchored) return;
  const ManifestModel::ScaleEntry* xs = model_.scaleEntry(view_.xScaleId);
  if (!xs) return;
  // The FitState algebra on x: encoded = r0 + (v - a0) k / (a1 - a0); shown with
  // domain [w0, w1]:  sx = (a1 - a0) / (w1 - w0),
  //                   tx = r0 + (a0 - w0) k / (w1 - w0) - r0 sx.
  const Range& r = xs->scale->range();
  const double k = r.r1 - r.r0;
  const double span = view_.x1 - view_.x0;
  if (!(span > 0.0)) return;
  const double sx = (view_.ref1 - view_.ref0) / span;
  const double tx = r.r0 + (view_.ref0 - view_.x0) * k / span - r.r0 * sx;
  if (!std::isfinite(sx) || !std::isfinite(tx)) return;
  view_.transform.sx = static_cast<float>(sx);
  view_.transform.tx = static_cast<float>(tx);
}

ManifestResult Manifest::viewportInput(const ViewportInput& in) {
  if (view_.xScaleId.empty()) {
    return fail(ManifestStatus::BadParam,
                "setViewportInput: the view has no X window to move: " + viewError_);
  }
  if (in.op == ViewportInput::Op::Reset) {
    input_.touched = false;
    input_.following = model_.follow.declared;
    return {};
  }
  const double w = view_.x1 - view_.x0;
  if (!(w > 0.0) || !std::isfinite(w)) {
    return fail(ManifestStatus::BadParam,
                "setViewportInput: there is no X window yet (no rows discovered and "
                "no X domain); pan and zoom need one");
  }
  if (in.op == ViewportInput::Op::Pan) {
    if (!std::isfinite(in.dx)) {
      return fail(ManifestStatus::BadParam, "setViewportInput: pan 'dx' must be finite");
    }
    if (in.dx == 0.0) return {};  // a click, not a pan: nothing moves
    input_.touched = true;
    input_.width = w;
    input_.x0 = view_.x0 + in.dx * w;
    // A pan back in time stops following (live resumes on the next append,
    // holdOnPan on reset). A pan toward newer x while pinned cannot leave the
    // newest edge (the clamp holds it there), so it keeps following.
    if (!(view_.following && in.dx > 0.0)) input_.following = false;
    return {};
  }
  // Zoom.
  if (!std::isfinite(in.factor) || !(in.factor > 0.0)) {
    return fail(ManifestStatus::BadParam,
                "setViewportInput: zoom 'factor' must be a finite number > 0");
  }
  if (!std::isfinite(in.anchor) || in.anchor < 0.0 || in.anchor > 1.0) {
    return fail(ManifestStatus::BadParam,
                "setViewportInput: zoom 'anchor' must be in [0, 1]");
  }
  const double nw = w / in.factor;
  if (!(nw > 0.0) || !std::isfinite(nw)) {
    return fail(ManifestStatus::BadParam,
                "setViewportInput: zoom leaves no finite, positive window width");
  }
  const double xa = view_.x0 + in.anchor * w;
  input_.touched = true;
  input_.width = nw;
  input_.x0 = xa - in.anchor * nw;
  // A zoom does not stop following: a pinned window stays pinned (its right
  // edge is the newest row, so it zooms about that edge).
  return {};
}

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
ManifestResult Manifest::checkBuildable() const {
  // ENC-1709: transforms load (they are registered units, so the data-free
  // check and load agree), but build() does not run them — a transform output
  // has no bytes. Drawing from one, or auto-domaining over one, would render
  // an empty or stale frame with nothing rejected, so refuse it by name
  // instead (LIMITATIONS.md DC-L-1709).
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
  return {};
}

// Re-fold every auto-domained scale over its live column(s) (O(Δ)). The scale's
// unit supplied the refold; build() knows no scale class.
void Manifest::refoldScales(const BufferByteSource& src) {
  for (auto& sd : model_.scales) {
    if (sd.autodomain && sd.refold) sd.refold(model_.tables, src);
  }
}

Encoding Manifest::encodingOf(const ManifestModel::MarkEntry& md) const {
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
  return enc;
}

// ENC-1710: the mapping of every scale the mark's channels read, in channel
// order. Equal keys => every already-encoded byte of the mark is still valid.
std::vector<double> Manifest::mappingKeyOf(const ManifestModel::MarkEntry& md) const {
  std::vector<double> key;
  for (const auto& cd : md.channels) {
    if (cd.isConstant || cd.scaleId.empty()) continue;
    const auto* e = model_.scaleEntry(cd.scaleId);
    if (e && e->scale) e->scale->mappingKey(key);
  }
  return key;
}

// ENC-1698: the view window (discovered space, follow pin, clamp), and the X
// reference the marks are encoded against. While the view is not in force the
// reference is the X scale's own domain (the pre-ENC-1698 encode). In force, the
// previous reference is kept while it still resolves the window — so a pan or
// zoom over discovered space is a transform write, and (ENC-1710) an append
// keeps the X mapping key, so it stays an O(Δ) append — and is re-anchored to
// the window otherwise. The X scale carries the reference only until the
// returned guard dies: everything else reads the scale's own domain.
Manifest::DomainRestore Manifest::prepareViewEncode(const BufferByteSource& src) {
  updateView(src, /*rescan=*/true);
  ManifestModel::ScaleEntry* viewScale = nullptr;
  Domain restore{};
  if (!view_.xScaleId.empty()) {
    viewScale = &model_.scales[model_.scaleById.at(view_.xScaleId)];
    const Domain dom = viewScale->scale->domain();
    restore = dom;
    const double w0 = std::min(view_.x0, view_.x1);
    const double w1 = std::max(view_.x0, view_.x1);
    if (view_.active && w1 > w0) {
      if (!view_.anchored || !spanHolds(view_.ref0, view_.ref1, w0, w1)) {
        view_.ref0 = w0;
        view_.ref1 = w1;
      }
      view_.anchored = true;
      viewScale->scale->setDomain(view_.ref0, view_.ref1);
    } else if (!dom.empty && dom.max > dom.min) {
      view_.ref0 = dom.min;
      view_.ref1 = dom.max;
      view_.anchored = true;
    } else {
      view_.anchored = false;
      viewScale = nullptr;  // nothing to restore
    }
  }
  updateViewTransform();
  return DomainRestore(viewScale, restore);
}

ManifestResult Manifest::build(const BufferByteSource& src, Id firstId) {
  if (ManifestResult c = checkBuildable(); !c.ok()) return c;
  refoldScales(src);
  const DomainRestore restoreView = prepareViewEncode(src);  // ENC-1698
  // ENC-1697: run the fits (after the x scales folded — their domains are the
  // default visible window). A fitted scale encodes against its reference.
  runFits(src);

  // Run the encode pass per mark, allocating ids densely off firstId.
  compiled_.clear();
  Id nextId = firstId;
  for (auto& md : model_.marks) {
    const Encoding enc = encodingOf(md);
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
// update() — ENC-1710: build()'s output at O(Δ) per append
// ===========================================================================
ManifestResult Manifest::update(const BufferByteSource& src, CpuBufferStore& store,
                                Id firstId) {
  if (ManifestResult c = checkBuildable(); !c.ok()) return c;
  refoldScales(src);
  const DomainRestore restoreView = prepareViewEncode(src);  // ENC-1698, as build()
  // ENC-1697: exactly as build(). A fitted scale's domain is its sticky
  // reference, so its mappingKey moves — and its marks repack — only when the
  // fit re-anchors (kFitMaxRatio); an ordinary fit change is a transform.
  runFits(src);

  compiled_.clear();
  Id nextId = firstId;
  for (auto& md : model_.marks) {
    const Encoding enc = encodingOf(md);
    const Id geoId = nextId++;
    const Id diId = nextId++;
    const Id vbId = nextId++;

    std::vector<double> key = mappingKeyOf(md);
    const std::size_t rows = model_.tables.rowCount(md.tableId, src);

    // Encode only the tail when everything already in the store is still what a
    // full compile would write there. An arc's derived chord count can move the
    // stride of every packed row, so an arc always repacks (EncodePass.hpp).
    auto it = packed_.find(md.id);
    const bool incremental = it != packed_.end() &&
                             it->second.vertexBufferId == vbId &&
                             it->second.mappingKey == key &&
                             rows >= it->second.rows && md.mark != Mark::Arc;
    const std::size_t fromRow = incremental ? it->second.rows : 0;

    // A failed update leaves this mark's store bytes unknown: forget them first,
    // so whatever happens next repacks it.
    const bool hadPacked = it != packed_.end();
    if (hadPacked) packed_.erase(it);

    EncodeResult res =
        incremental
            ? encodePass_.compileInto(md.mark, enc, model_.tables, md.tableId, src,
                                      store, geoId, diId, vbId, fromRow, nullptr,
                                      md.lineStyle)
            : encodePass_.compile(md.mark, enc, model_.tables, md.tableId, src,
                                  geoId, diId, vbId, nullptr, md.lineStyle);
    if (!res.ok) {
      return fail(ManifestStatus::EncodeRejected,
                  "mark '" + md.id + "' (" + md.pipeline + "): encode rejected: " +
                      std::string(toString(res.error)) + " — " + res.message);
    }
    // A mark never packed before that still has no bytes writes nothing: the
    // store id is not ours to clear until we have put something in it (a host
    // may hold a control-path buffer there — ManifestSceneBinding refuses that
    // only for a mark about to be wired).
    const bool ownsStore = incremental || hadPacked || !res.bytes.empty();
    if (!incremental && ownsStore) {
      store.setCpuData(vbId, res.bytes.empty() ? nullptr : res.bytes.data(),
                       static_cast<std::uint32_t>(res.bytes.size()));
    }
    res.drawItem.pipeline = md.pipeline;
    // Only a mark whose bytes are in the store can append onto them next time.
    if (ownsStore) packed_[md.id] = PackState{vbId, rows, std::move(key)};

    CompiledMark cm;
    cm.id = md.id;
    cm.mark = md.mark;
    cm.lineStyle = md.lineStyle;
    cm.pipeline = md.pipeline;
    cm.result = std::move(res);
    cm.repacked = !incremental;
    cm.packedFromRow = fromRow;
    compiled_.push_back(std::move(cm));
  }

  return ManifestResult{};
}

// ===========================================================================
// rowsChanged() — ENC-1717: a non-append change to one table (SPEC D10)
// ===========================================================================
void Manifest::rowsChanged(Id tableId, std::size_t fromRow, bool shrank, bool liveAppend) {
  // The marks: keep the packed prefix [0, fromRow), so update() re-encodes only
  // the rows that moved. A shrink leaves store bytes past the new end that a
  // tail write would not overwrite, so that mark repacks.
  for (const auto& md : model_.marks) {
    if (md.tableId != tableId) continue;
    auto it = packed_.find(md.id);
    if (it == packed_.end()) continue;
    if (shrank)
      packed_.erase(it);
    else
      it->second.rows = std::min(it->second.rows, fromRow);
  }
  // The auto-domains over this table: refolded from row 0 by the next update.
  for (auto& sd : model_.scales) {
    if (sd.autodomain && sd.domainTable == tableId && sd.resetDomain) sd.resetDomain();
  }
  // The fit policies and the view's discovered extent: the same, for every
  // table (they are cheap scans, and a fit or extent may span several tables).
  fitRescan_ = true;
  extentRows_.clear();
  view_.hasExtent = false;
  if (!liveAppend) rowsNotAppend_ = true;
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
