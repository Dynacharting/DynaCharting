// ENC-605 (P1.14) — Manifest v0 parser (data / scales / coords / marks /
// encoding). RESEARCH §6.1 (the eight-section schema + the anti-nonsense typing
// contract) and §6.2 (worked manifest A: candlestick + SMA over raw OHLC).
//
// WHAT THIS IS
// ------------
// The control-plane glue that ties the whole data→visual layer together: it
// parses a JSON manifest and DRIVES the existing primitives end to end —
//
//   data    -> TableStore tables + typed columns (the §6.2 `columns` block, the
//              PivotIngest column declarations: from / dtype / role)
//   scales  -> the Scale family (LinearScale / TimeScale / BandScale / PointScale),
//              auto-domained from a declared `domainFrom` column or seeded from a
//              literal `domain`
//   coords  -> cartesian (the only v0 coordinate system)
//   marks   -> the four Phase-1 marks (point/line/rect/candle) bound to a pipeline,
//              each with an `encoding` mapping channel -> scale(field) | value
//
// and then runs the ENCODE PASS (ENC-601) per mark to produce the rendered scene:
// the DrawItems + Geometry whose vertex/instance bytes are byte-exact to each
// pipeline's required format. The byte plane (column data) is filled OUT-OF-BAND
// by the existing 13-byte ingest feed; the manifest owns only the schema + the
// per-frame compile. `build(src)` is the per-frame step: it re-folds every scale's
// auto-domain over the live columns (O(Δ)) and re-compiles every mark.
//
// THE §6.1 ANTI-NONSENSE TYPING CONTRACT (checked at load / build, FAIL FAST)
// --------------------------------------------------------------------------
//   1. Reference resolution — every mark `from` resolves to a declared table,
//      every channel `scale` resolves to a declared scale, every `field`/
//      `domainFrom.field` resolves to a declared column. A dangling ref is a hard
//      load error.
//   2. Column-set / dtype — a scale's domain source column must carry a dtype the
//      scale type accepts (linear/log <- f32/i32; time <- timestamp; band/point
//      <- cat). A field bound through a scale must exist with a compatible dtype.
//   3. Channel <-> scale <-> dtype <-> pipeline matrix — the resolved channel set
//      must cover the mark's pipeline's REQUIRED vertex/instance fields. This is
//      enforced at build() by the EncodePass / validateDrawItem gate (a mark
//      missing a required channel is rejected with a clear EncodeError); the
//      parser pre-checks it structurally so the error is localized to the channel.
//
// SCOPE (ENC-605 only)
// --------------------
// ONLY data/scales/coords/marks/encoding parsing driving the EXISTING encode
// compiler. NO general transforms (filter/bin/aggregate/window — Phase 3; an SMA
// column referenced by a manifest is treated as a PRE-EXISTING column, supplied by
// a trivial CPU helper in the ENC-606 proof, never computed here), NO color
// scales / polar (Phase 2), NO facets / interaction / multi-layer, NO pixel render
// proof (that is ENC-606). A single implicit layer holds every mark.
//
// ENC-1691 — THE INSTRUCTION REGISTRY (manifest-view-plan SPEC §2.1, D8)
// ---------------------------------------------------------------------
// load() no longer contains the v0 grammar. Each construct is an instruction unit
// keyed by `name@major` (source.columns@1, coords.cartesian@1, scale.linear|time|
// band|point@1, mark.point|line|rect|candle@1) under src/manifest/instructions/,
// and load() dispatches every node through InstructionRegistry (Instruction.hpp)
// with no switch over names. The port TIGHTENED v0: an unknown instruction, an
// unknown @major, a param outside a unit's schema (including an unknown ENCODING
// key such as `strokeWidth`, which v0 skipped on purpose), an unrecognised
// top-level key and a `version` other than "dc-manifest/1" are now load errors
// that name the offender. build() compiles whatever the units put in the
// ManifestModel.
#pragma once

#include "dc/data/TableStore.hpp"
#include "dc/encode/EncodePass.hpp"
#include "dc/encode/Encoding.hpp"
#include "dc/ids/Id.hpp"
#include "dc/manifest/ManifestModel.hpp"  // ManifestStatus / ManifestResult
#include "dc/scale/Scale.hpp"
#include "dc/scene/Geometry.hpp"
#include "dc/scene/Types.hpp"

#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace dc {

class InstructionRegistry;

// ---------------------------------------------------------------------------
// CompiledMark — one mark's compile output: the EncodeResult (DrawItem +
// Geometry + the packed bytes) plus the mark's manifest id and the pipeline it
// targets. The caller wires `result.geometry` + `result.drawItem` into a Scene.
// ---------------------------------------------------------------------------
struct CompiledMark {
  std::string id;        // the manifest mark id (e.g. "candles")
  Mark mark{Mark::Point};
  LineStyle lineStyle{LineStyle::LineAA};  // ENC-993: AA by default
  std::string pipeline;  // resolved pipeline key (e.g. "instancedCandle@1")
  EncodeResult result;   // the encode pass output (geometry + drawItem + bytes)

  // ENC-1710 — set by Manifest::update() only (build() leaves the defaults).
  //   repacked  — the whole mark was re-encoded and `result.bytes` is the WHOLE
  //               buffer (also written to the store with setCpuData). Otherwise
  //               only the tail was encoded: `result.bytes` is that tail and it is
  //               already in the store at its offset (writeRange).
  //   packedFromRow — the first row this update encoded (0 when repacked).
  bool repacked{true};
  std::size_t packedFromRow{0};
};

// ---------------------------------------------------------------------------
// FitState — ENC-1697: where one fitted Y scale stands after build()/refit().
//
// D10: over discovered data a fit moves the view through a TRANSFORM and the data
// is encoded once. So a fitted scale encodes against a sticky REFERENCE domain
// [refLo, refHi] (the scale's own domain, set to the first fit), and the current
// fit [lo, hi] is expressed as `transform`: a y scale + offset (sx = 1, tx = 0)
// that maps an encoded y to where the fitted scale would have put it,
//     fitted = transform.sy * encoded + transform.ty.
// While reference == fit the transform is the identity. When a fit drifts too far
// from the reference for f32 (kFitMaxRatio, measured by dc_enc1697_fit_precision)
// the reference is re-anchored to the fit, which costs one re-encode.
// ---------------------------------------------------------------------------
struct FitState {
  std::string scaleId;
  std::string policy;               // e.g. "fit.visibleX@1"
  std::vector<std::string> modifiers;
  std::vector<std::string> markIds;  // the marks this fit moves
  bool fitted{false};  // false until the policy has had something to fit
  double lo{0.0};      // the current fitted domain (policy, modifiers, nice)
  double hi{0.0};
  bool anchored{false};
  double refLo{0.0};   // the domain the scale encodes against
  double refHi{0.0};
  TransformParams transform{};  // encoded y -> fitted y
};

// A reference is re-anchored when the fit's span differs from it by more than
// this ratio, or the fit lies more than this many reference spans from it.
// Measured by dc_enc1697_fit_precision (the f32 storage -> encode -> GPU
// transform chain, H = 4096 px): the transform's worst error grows as R^2 and
// does NOT depend on the price's magnitude (1.2e-5 .. 2.5e6 alike) — 0.0039 px
// at R = 4, 0.016 px at R = 8, 0.063 px at 16, 0.25 px at 32. 8 keeps it under
// the 0.05 px budget with room; the cost is one re-encode per 8x zoom or drift.
inline constexpr double kFitMaxRatio = 8.0;

// ---------------------------------------------------------------------------
// ViewState — ENC-1698: the view's X window (SPEC D5, D10).
//
// The window is in the view X scale's data units (epoch-ms for a time scale).
// It is IN FORCE (`active`) once the manifest declares a follow policy or a
// viewport input (pan / zoom) has moved it; otherwise it is the X scale's own
// domain and nothing is moved (exactly the pre-ENC-1698 view).
//
// D10's simple case: over DISCOVERED space the window moves a transform, not a
// vertex byte. The marks are encoded against a sticky X REFERENCE domain
// [ref0, ref1], and the window is the x half of a transform,
//     shown = transform.sx * encoded + transform.tx,
// mapping an encoded x to where an X scale with domain [x0, x1] would put it.
// Like a fit (FitState), the reference is re-anchored to the window — one
// re-encode — only when the window drifts past kFitMaxRatio of it.
//
// The window is CLAMPED to discovered space [extentLo, extentHi] (the rows
// loaded): it never shows less data than it could — unless the manifest
// rediscovers (ENC-1718, discover.onEnter@1: ManifestModel::viewOpenCanvas),
// when the window may enter undiscovered space and the host binding requests it.
// ---------------------------------------------------------------------------
struct ViewState {
  std::string xScaleId;   // "" => no single continuous X scale: no view window
  bool active{false};     // the window is in force (follow, or a viewport input)
  bool following{false};  // pinned to the newest row right now
  double x0{0.0};         // the current window (when computable)
  double x1{0.0};
  bool hasExtent{false};  // discovered space: the x range of the loaded rows
  double extentLo{0.0};
  double extentHi{0.0};
  bool anchored{false};   // [ref0, ref1] is what the marks were encoded against
  double ref0{0.0};
  double ref1{0.0};
  TransformParams transform{};  // encoded x -> shown x (the y half is identity)
};

// One viewport input (SPEC §5 Q5: setViewportInput(pan/zoom/reset)). Fractions
// are of the CURRENT window, so a caller needs no data units: a drag of p pixels
// over a plot box w pixels wide is a pan of dx = -p / w.
struct ViewportInput {
  enum class Op : std::uint8_t { Pan, Zoom, Reset };
  Op op{Op::Reset};
  double dx{0.0};      // Pan: shift the window by dx window-widths (+ = later x)
  double factor{1.0};  // Zoom: the window's width is divided by factor (> 1 zooms in)
  double anchor{0.5};  // Zoom: the window fraction in [0, 1] that stays put
};

// The part of a view that is the USER's (survives a re-load of the same manifest,
// e.g. ManifestSceneBinding's ingest rollback).
struct ViewInputState {
  bool touched{false};  // a pan or zoom has set the window since load / reset
  double x0{0.0};
  double width{0.0};
  bool following{false};
  std::size_t rows{0};  // rows seen at the last build (an append is a growth)
  // ENC-1718 — the newest LIVE bar seen (set by the host binding). Under an
  // open canvas (discover.onEnter@1) the follow pin is the newer of this and
  // the newest held row, so "back to live" after the newest bars were evicted
  // goes to the live edge (and rediscovers it), not to stale held data.
  bool hasLiveEdge{false};
  double liveEdge{0.0};
};

// ---------------------------------------------------------------------------
// Manifest — the parsed + driven manifest. load() parses + validates the schema
// (§6.1 checks 1+2, plus a structural pre-check of 3); build(src) re-folds every
// scale's auto-domain over the live byte source and runs the encode pass per mark
// (§6.1 check 3, the validateDrawItem gate). The two are split so a streaming host
// loads once and builds each frame.
//
// The Manifest OWNS its TableStore + scales (control plane). The column BYTES live
// in the caller's ingest/buffer store, read through a BufferByteSource — exactly
// the seam every primitive already uses, so the demo (ENC-606) feeds OHLC through
// the unchanged ingest feed and the manifest sees the growth.
// ---------------------------------------------------------------------------
class Manifest {
 public:
  Manifest() = default;

  // Parse + validate `jsonText`. Builds the TableStore tables/columns, the scales
  // (with their auto-domain bindings + ranges), and the marks/encodings. Applies
  // §6.1 checks 1 (reference resolution) and 2 (dtype compatibility) plus a
  // structural pre-check of 3 (channel set covers the pipeline). Returns a
  // ManifestResult; on failure the manifest is left in a partially-built state and
  // must NOT be built.
  //
  // ENC-1691: every node is dispatched by `name@major` through the instruction
  // registry (Instruction.hpp) — InstructionRegistry::global() unless one is
  // passed. Unknown instructions, majors, params, encoding keys and top-level
  // keys are load errors naming the offender.
  ManifestResult load(const std::string& jsonText);
  ManifestResult load(const std::string& jsonText,
                      const InstructionRegistry& registry);

  // Re-fold every auto-domained scale over the live columns (O(Δ)) and run the
  // encode pass for every mark, producing the rendered scene (compiledMarks()).
  // Applies §6.1 check 3 (the EncodePass validateDrawItem gate): a mark whose
  // resolved channel set does not cover its pipeline's required format is rejected
  // with EncodeRejected + a clear message. Ids for geometry/draw-item/vertex-buffer
  // are allocated densely from `firstId`.
  ManifestResult build(const BufferByteSource& src, Id firstId = 100000);

  // ENC-1710 — the streaming per-frame step: build()'s result, at O(Δ).
  //
  // Re-folds the auto-domains exactly as build() does, then, per mark:
  //   * if the store already holds this mark's bytes from a previous update(),
  //     no scale the mark reads has changed its mapping (Scale::mappingKey), and
  //     the table only grew — encode ONLY the new rows through
  //     EncodePass::compileInto, which writeRange()s them at the buffer's tail
  //     (a line mark also re-emits the one segment joining old to new);
  //   * otherwise (first update, a scale's domain/range moved, the table shrank,
  //     or an arc mark whose chord count is derived) — repack the whole mark and
  //     setCpuData() it.
  // Ids are allocated exactly as build() allocates them, so they are stable
  // across calls and identical to build()'s. The bytes in `store` after any
  // sequence of update() calls equal what one build() over the same columns
  // produces (dc_enc1710_incremental_append proves it byte for byte).
  //
  // A changed mapping is the only thing that costs a full repack. Under an
  // auto-domained scale that is every append that widens the domain
  // (LIMITATIONS.md DC-L-1710); a literal-domain scale never repacks.
  //
  // `store` must be the one the previous update() wrote to, and nothing else
  // may have edited these vertex buffers since; call resetIncremental() if
  // something did (the next update() then repacks everything).
  ManifestResult update(const BufferByteSource& src, CpuBufferStore& store,
                        Id firstId = 100000);

  // Forget what update() has packed: the next update() repacks every mark.
  void resetIncremental() { packed_.clear(); }

  // ENC-1717 — the rows of `tableId` changed in a way that is NOT an append
  // (SPEC D10: a region ingested out of order, rows evicted outside a bound).
  // Rows [0, fromRow) are byte-for-byte what they were; everything from
  // `fromRow` on may have moved. `shrank` is true when the table now holds
  // fewer rows than before.
  //
  // The next update() then re-encodes ONLY rows [fromRow, n) of the table's
  // marks through the incremental path (compileInto, ENC-1710) when the table
  // did not shrink and no scale mapping moved; a shrink repacks them (eviction
  // is not the hot path). The O(Δ) streaming state that assumed append-only
  // columns — the scales' auto-domains, the fit policies' folds, the view's
  // discovered extent — is dropped and refolded from row 0 (a scan, not an
  // encode). And the change is not an append, so it does not make
  // follow.live@1 resume following.
  // `liveAppend`: the change IS a live append (merged by x because it was not a
  // tail write), so follow.live@1 may resume on it as on any append.
  void rowsChanged(Id tableId, std::size_t fromRow, bool shrank, bool liveAppend = false);

  // ----- accessors (post-load / post-build) ---------------------------------

  const std::string& id() const { return model_.manifestId; }

  // The schema (tables + columns) the data section declared. The caller drives the
  // ingest feed against these column buffer ids.
  const TableStore& tables() const { return model_.tables; }
  TableStore& tables() { return model_.tables; }

  // The logical table id for a manifest data-source id (e.g. "ohlc" -> Id). 0/none
  // if unknown.
  std::optional<Id> tableId(const std::string& sourceId) const;

  // The column buffer id a manifest (sourceId, column) declares — what the caller
  // appends bytes to via the ingest feed.
  std::optional<Id> columnBufferId(const std::string& sourceId,
                                   const std::string& column) const;

  // ENC-1693 — the parsed model, read-only: a host binding the manifest into a
  // scene (ManifestSceneBinding) needs each source's declared columns, dtypes
  // and whether it is a transform output.
  const ManifestModel& model() const { return model_; }

  // ENC-1709 — the non-fatal findings of the last load() (ManifestValidator
  // reports the same list as Warnings).
  const std::vector<ManifestModel::Note>& notes() const { return model_.notes; }

  // The scale named `scaleId`, or nullptr.
  const Scale* scale(const std::string& scaleId) const;
  Scale* scale(const std::string& scaleId);

  // The marks compiled by the last build() — the rendered scene (DrawItems +
  // Geometry). Empty before build().
  const std::vector<CompiledMark>& compiledMarks() const { return compiled_; }

  // Look up one compiled mark by its manifest id (or nullptr).
  const CompiledMark* compiledMark(const std::string& markId) const;

  // ----- ENC-1697: fit (SPEC D5, D10) ---------------------------------------

  // One entry per fitted Y scale, in fit-section order. Updated by build() and
  // refit().
  const std::vector<FitState>& fits() const { return fitStates_; }
  const FitState* fit(const std::string& scaleId) const;

  // The visible X window fit.visibleX@1 reads, in the marks' x-field units
  // (epoch-ms for a timestamp x). Until one is set — and after clear — each mark's
  // window is its x scale's current domain (no x scale: every row).
  void setVisibleXWindow(double x0, double x1);
  void clearVisibleXWindow();

  // Recompute every fit WITHOUT encoding: the cheap path for a view change over
  // discovered data (D10). Returns true when a fit had to re-anchor its
  // reference domain, i.e. the encoded bytes are stale and build() must run.
  //
  // ENC-1698: refit() also recomputes the view window (follow pin, clamp) and
  // its transform, and returns true when the X reference no longer holds it.
  bool refit(const BufferByteSource& src);

  // ----- ENC-1698: the view window (SPEC D5, D10) ---------------------------

  const ViewState& view() const { return view_; }

  // Apply one pan / zoom / reset to the view window. Validates and records the
  // input only; the caller then runs refit() (or build()) to move the view. A
  // refusal (no single X scale, no discovered space yet, a non-finite or
  // non-positive amount) changes nothing and names why.
  ManifestResult viewportInput(const ViewportInput& in);

  ViewInputState viewInput() const { return input_; }
  void setViewInput(const ViewInputState& s) { input_ = s; }

 private:
  // ENC-1710: what update() last left in the store for one mark.
  struct PackState {
    Id vertexBufferId{0};
    std::size_t rows{0};             // rows packed so far
    std::vector<double> mappingKey;  // its scales' mapping when they were packed
  };

  ManifestResult checkBuildable() const;
  void refoldScales(const BufferByteSource& src);
  Encoding encodingOf(const ManifestModel::MarkEntry& md) const;
  std::vector<double> mappingKeyOf(const ManifestModel::MarkEntry& md) const;

  // Run every fit policy + modifier; re-anchor where needed (returns true if any
  // reference moved). Called by build() and refit().
  bool runFits(const BufferByteSource& src);

  // ENC-1698 — recompute discovered space (when `rescan`), the follow pin and
  // the window. A no-op (inactive view) when there is no view X scale.
  void updateView(const BufferByteSource& src, bool rescan);
  // The x half of the transform from view_.ref to the window.
  void updateViewTransform();

  // ENC-1698 — puts back a scale's own domain when an encode that ran against
  // the view's X reference ends (prepareViewEncode).
  class DomainRestore {
   public:
    DomainRestore(ManifestModel::ScaleEntry* e, const Domain& d) : e_(e), d_(d) {}
    DomainRestore(const DomainRestore&) = delete;
    DomainRestore& operator=(const DomainRestore&) = delete;
    ~DomainRestore() {
      if (e_) e_->scale->setDomain(d_);
    }

   private:
    ManifestModel::ScaleEntry* e_;
    Domain d_;
  };
  // updateView(rescan) + choose the X reference + set it on the X scale for
  // the encode that follows (build() and update() alike).
  DomainRestore prepareViewEncode(const BufferByteSource& src);

  // The parsed schema (control plane), filled by the instruction units.
  ManifestModel model_;

  EncodePass encodePass_;
  std::vector<CompiledMark> compiled_;
  std::unordered_map<std::string, PackState> packed_;  // by mark id


  std::vector<FitState> fitStates_;  // parallel to model_.fits
  bool hasXWindow_{false};
  double xWindow0_{0.0};
  double xWindow1_{0.0};

  ViewState view_;         // ENC-1698
  ViewInputState input_;   // ENC-1698
  // ENC-1698 — rows of each x field ("source\nfield") already folded into the
  // discovered extent, so an append folds only its new rows (O(Δ), ENC-1710).
  std::unordered_map<std::string, std::size_t> extentRows_;
  std::string viewError_;  // why there is no view X scale ("" when there is one)
  // ENC-1717 — set by rowsChanged(), consumed by the next runFits / updateView.
  bool fitRescan_{false};     // the fit policies refold from row 0
  bool rowsNotAppend_{false};  // the row growth since the last build is not an append
};

}  // namespace dc
