// ENC-1691 — the compiled-view MODEL a manifest's instructions write into.
//
// Before ENC-1691 these declarations were private members of dc::Manifest and the
// only code that could fill them was Manifest's own parseData / parseScales /
// parseMarks. They are public now because instruction UNITS fill them (SPEC
// specs/2026-11-30-manifest-view-plan/SPEC.md §2.1, "apply"): each unit's apply
// step contributes a source, a scale, a mark ... to this model, and
// Manifest::build() compiles whatever the model holds. A unit registered from any
// translation unit — including a test-only one — can therefore contribute to a
// view without editing the parser or any other unit (D8).
//
// ManifestStatus / ManifestResult live here (not in Manifest.hpp) because a unit's
// apply returns one; Manifest.hpp re-exports them, so existing includes are
// unaffected.
#pragma once

#include "dc/data/TableStore.hpp"
#include "dc/encode/EncodePass.hpp"
#include "dc/encode/Encoding.hpp"
#include "dc/ids/Id.hpp"
#include "dc/manifest/Guide.hpp"
#include "dc/manifest/LayoutBox.hpp"
#include "dc/scale/Scale.hpp"
#include "dc/scene/Types.hpp"

#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace dc {

class InstructionRegistry;

// ---------------------------------------------------------------------------
// ManifestStatus — the outcome of a parse / build. Ok carries an empty message;
// every failure mode carries a clear, localized message (which ref dangled, which
// dtype a scale rejected, which channel the pipeline was missing, which
// instruction / param / key was not recognised).
// ---------------------------------------------------------------------------
enum class ManifestStatus : std::uint8_t {
  Ok,
  BadJson,             // not a JSON object / parse error
  MissingSection,      // a required top-level section / required param is absent
  UnknownCoords,       // a coords instruction that is not registered
  UnknownDType,        // a column dtype string is not a known dtype
  UnknownScaleType,    // a scale instruction that is not registered
  UnknownMarkType,     // a mark instruction that is not registered
  UnknownPipeline,     // a mark pipeline key is not the mark's pipeline
  DuplicateId,         // two entries of one section share an id string
  DanglingRef,         // a from/scale/field/domainFrom ref does not resolve (§6.1 #1)
  DTypeMismatch,       // a scale's domain dtype is rejected by the scale type (§6.1 #2)
  EncodeRejected,      // the encode pass rejected a mark (channel-set / format gate, §6.1 #3)
  // ---- ENC-1691: the registry's "unknown is an error, never ignored" (SPEC §2.1) ----
  UnknownInstruction,  // an instruction name the registry does not list (no
                       // category-specific status applies)
  UnknownMajor,        // the instruction name is registered, but not at that @major
  UnknownParam,        // a param (or a nested key, e.g. an encoding key) that is
                       // not in the instruction's params schema
  BadParam,            // a param of the wrong JSON type, or a value outside its
                       // allowed set / shape
  UnknownTopLevelKey,  // a top-level manifest key that is no registered section
  UnknownVersion,      // `version` is present and is not "dc-manifest/1"
  // ---- ENC-1709: the statuses ManifestValidator's checks needed, now that the
  //      validator and Manifest::load share one dispatch ----
  UnknownColumn,       // a field / domainFrom field that is not a column of the
                       // dataset it names (§6.1 #2; was DanglingRef before ENC-1709)
  TransformRejected,   // a transform's own data-free typing (inferSchema / the
                       // customCompute sandbox) refused it (§6.1 #2)
  DagCycle,            // the transform DAG does not topo-sort (§6.1 #4)
  TransformNotExecuted,  // build(): a mark or auto-domain reads a transform
                         // output, and Manifest::build does not run transforms
                         // (LIMITATIONS.md DC-L-1709)
};

const char* toString(ManifestStatus s);

struct ManifestResult {
  ManifestStatus status{ManifestStatus::Ok};
  std::string message;  // a clear, localized human-readable explanation
  // ENC-1709 — where the failure is, for ManifestValidator's localized report.
  // The dispatcher fills both for the node it was applying when a unit leaves
  // them empty: `nodeId` is the offending node's manifest id ("" for a top-level
  // failure), `path` the JSON path to it (e.g. "marks['candles']").
  std::string nodeId;
  std::string path;

  // Constructors (not aggregate init) so the two-field `{status, message}` form
  // every unit uses stays warning-free under -Wmissing-field-initializers.
  ManifestResult() = default;
  ManifestResult(ManifestStatus s, std::string msg, std::string node = {},
                 std::string jsonPath = {})
      : status(s),
        message(std::move(msg)),
        nodeId(std::move(node)),
        path(std::move(jsonPath)) {}

  bool ok() const { return status == ManifestStatus::Ok; }
};

// ---------------------------------------------------------------------------
// ManifestModel — the parsed schema (control plane). Units append to it; build()
// reads it. Ids are per-section namespaces (a source and a scale may share an id).
// ---------------------------------------------------------------------------
struct ManifestModel {
  struct Column {
    std::string name;
    DType dtype{DType::F32};
    Id bufferId{kInvalidId};
  };

  struct Source {
    std::string id;
    Id tableId{kInvalidId};
    std::string rowKeyColumn;  // the `rowKey` column name (if any)
    std::vector<Column> columns;
    std::unordered_map<std::string, std::size_t> columnByName;
    // ENC-1709 — a DERIVED dataset: the output of transform `producer` (empty for
    // a declared source). Its columns are the transform's inferred schema; no
    // ingest feed fills them, and Manifest::build refuses to draw from one
    // (TransformNotExecuted, LIMITATIONS.md DC-L-1709).
    std::string producer;
    // Set by the producing transform when a mark drawing from this dataset cannot
    // render every frame (§6.1 #4 streaming-class coherence). A mark reading it
    // records a Note (a warning; it does not fail the load).
    std::string cadenceNote;
    // ENC-1698 — the source is a LIVE stream: rows keep arriving after load. A
    // manifest drawing from one must state a follow policy (`follow.*`, SPEC D5,
    // §5 Q8). The stream schema says whether a stream is live (D9); the unit that
    // binds a source to a schema sets this (source.stream@1, ENC-1695).
    // source.columns@1 never does: a v0 source makes no claim about liveness.
    bool live{false};
    // ENC-1695 — a STREAM source (`source.stream@1`, SPEC D9): the logical stream
    // name a StreamSchema binds by bufferId ("" for any other source). Its
    // columns are `x` (the record's x lane) followed by `streamFields`, every one
    // f32, de-interleaved from the stream's records by the host binding.
    std::string stream;
    std::vector<std::string> streamFields;  // manifest order, excluding x
    std::string streamKind;  // when non-empty, the schema's `kind` must equal it
    // ENC-1721 (SPEC D13) — how repeated records for one bucket are consumed.
    // Declared on every source.stream@1 (no default, D5 style); None for any
    // other source.
    //   Append          — every record is a new row (ENC-1695's behaviour).
    //   LatestPerBucket — a record whose x (the bucket ordinal) equals a held
    //                     row's x REWRITES that row in place; last write wins.
    enum class Consume { None, Append, LatestPerBucket };
    Consume consume{Consume::None};
    // ENC-1784 (chart-fill SPEC D-g, D-h, D-k, D-m) — a source on a KEYED stream
    // declares the keys it uses, by name (non-empty iff the source is keyed). Its
    // columns are then `streamKeys` followed by `streamFields` — there is no `x`
    // — and its rows are one per key tuple, merged by watermark (the higher
    // wins). `keyForm` is the manifest's preference between the forms the schema
    // declares for a key (absent: the form the records carry).
    std::vector<std::string> streamKeys;
    enum class KeyForm { Full, Compact };
    std::unordered_map<std::string, KeyForm> keyForm;
    // ENC-1895 (Nick, 2026-12-02; amends SPEC D-m) — a compact base the VIEW
    // declares for a key whose schema offers no compact form but has a grid:
    // `keyForm: {"time": {"form": "compact", "base": <value>}}`. The step is the
    // schema's grid. Held as written (like discover.start@1's bounds) and read in
    // the key's dtype where the manifest meets the schema (the binding), which
    // then treats the key as offering that compact form, carried FULL.
    struct DeclaredBase {
      bool isText{false};
      bool isInt{false};
      double num{0.0};
      std::int64_t i{0};
      std::string text;
    };
    std::unordered_map<std::string, DeclaredBase> keyBase;
    bool keyed() const { return !streamKeys.empty(); }
  };

  // ENC-1709 — one transform node, recorded by its unit's apply and resolved by the
  // transforms section's finalize step (DAG order + schema inference), which then
  // adds its output as a derived Source.
  struct TransformEntry {
    std::string id;
    std::string instruction;  // e.g. "transform.window@1"
    std::string path;         // JSON path, e.g. "transforms['withSma']"
    std::string where;        // message label, e.g. "transform 'withSma' (…)"
    std::string input;        // `in`
    std::string inputPath;    // param path of the input ref, "in"
    std::string rightInput;   // a binary transform's second input ("" if none)
    std::string rightInputPath;  // e.g. "join.from"
    std::string streamClass;  // stream.class ("" if not declared)
    std::string cadence;      // stream.cadence when it is a string
    // Infer the output columns from the input(s) — data-free. `right` is null for
    // a unary transform. Returns a non-Ok result (with its own status) on refusal.
    std::function<ManifestResult(const std::vector<Column>& in,
                                 const std::vector<Column>* right,
                                 std::vector<Column>& out)>
        infer;
  };

  // A non-fatal finding (a warning): the manifest loads, but something about it
  // is worth telling the author. ManifestValidator reports these as Warnings.
  struct Note {
    std::string nodeId;
    std::string path;
    std::string message;
    // ENC-1796 — the status this warning would carry were it an error, so the
    // validator buckets it under the right check. Ok => a §6.1 #4 coherence note.
    ManifestStatus status{ManifestStatus::Ok};
  };

  struct ScaleEntry {
    std::string id;
    std::string instruction;  // e.g. "scale.linear@1"
    ScaleType type{ScaleType::Linear};
    std::unique_ptr<Scale> scale;
    // auto-domain binding (empty domainTable => a literal domain was supplied).
    Id domainTable{kInvalidId};
    std::string domainColumn;                // first domainFrom field (back-compat)
    std::vector<std::string> domainColumns;  // ALL domainFrom fields (ENC-622)
    bool autodomain{false};
    bool literalDomain{false};  // ENC-1697: a literal `domain` was supplied
    bool nice{false};
    int niceTarget{5};
    // The column dtypes this scale accepts (§6.1 #2). Declared by the scale's unit,
    // so a mark checks a binding without knowing which scale instruction made it.
    std::vector<DType> accepts;
    // Re-fold the auto-domain over the live columns (O(Δ)). Set by the scale's
    // unit when it binds a domainFrom; build() calls it and knows no scale class.
    std::function<void(const TableStore&, const BufferByteSource&)> refold;
    // ENC-1717 — forget everything the auto-domain has folded (its domain goes
    // back to empty), so the next refold folds every row from 0. `refold` assumes
    // an append-only column; a region inserted before the head, or rows evicted,
    // is not an append (Manifest::rowsChanged calls this). Set with `refold`.
    std::function<void()> resetDomain;

    // ENC-1748 — scale.time@1 also maps a STREAM source's f32 ordinal `x` lane
    // (a bar number), whose wall-clock time is the stream schema's time basis:
    // t = baseMs + x * periodMs. `acceptsStreamX` says the scale's unit allows
    // that; `ordinalStream` is the stream whose x lane it maps once something
    // binds one (domainFrom or a mark channel). A scale maps ONE kind of value:
    // epoch-ms timestamps or one stream's bars, never both. The host binding
    // refuses the stream's schema when it has no time basis (DC-L-1748).
    //
    // ENC-1805 — or a KEYED source's key column (`ordinalKey`, empty for the x
    // lane), whose clock the key's declared encoding gives (streamColumnClock,
    // StreamSchema.hpp): the event-time key, as a compact step count or as full
    // nanoseconds. Which form the column holds is the source's keyForm
    // preference for that key (absent: the form the records carry). Every
    // column a scale maps must agree on stream and key here, and on the form
    // IN EFFECT once the schema is known (the host binding checks that: a
    // preference and no preference can mean the same form).
    bool acceptsStreamX{false};
    std::string ordinalStream;
    std::string ordinalKey;
    // The distinct keyForm preferences of the bound columns: -1 for none, else
    // a Source::KeyForm value. All resolve to one form (checked at binding).
    std::vector<int> ordinalKeyForms;
    bool timestampBound{false};  // a timestamp column is bound (domainFrom / mark)

    bool acceptsDType(DType d) const {
      for (DType a : accepts)
        if (a == d) return true;
      return false;
    }
  };

  // ENC-1748 — the §6.1 #2 dtype check for binding column `field` of `src` to
  // scale `e`, recording what kind of value the scale maps. Empty on success;
  // otherwise the refusal's text, to follow the caller's own "<where>" label.
  static std::string bindColumnToScale(ScaleEntry& e, const Source& src,
                                       const std::string& field, DType d);

  struct ChannelBind {
    Channel channel{Channel::X};
    bool isConstant{false};
    double value{0.0};    // constant value (isConstant)
    std::string field;    // column name (field binding)
    std::string scaleId;  // scale ref (empty => identity)
  };

  struct MarkEntry {
    std::string id;
    std::string instruction;  // e.g. "mark.candle@1"
    Mark mark{Mark::Point};
    LineStyle lineStyle{LineStyle::LineAA};  // ENC-993: AA by default
    std::string pipeline;  // resolved + validated pipeline key
    std::string from;      // data-source id the mark draws from
    Id tableId{kInvalidId};
    std::vector<ChannelBind> channels;
    std::optional<Rgba> color;
    std::optional<Rgba> colorUp;
    std::optional<Rgba> colorDown;
  };

  // -------------------------------------------------------------------------
  // ENC-1697 — FIT (SPEC D5, D10). A fit gives one continuous Y scale its
  // domain. Units in the `fit` section fill a FitEntry per scale: exactly one
  // POLICY (`compute`) plus any number of MODIFIERS (`modify`, applied in
  // manifest order). The section's finalize resolves which mark columns feed it
  // (`series`). Manifest::build / refit run it; none of them knows a policy name.
  // -------------------------------------------------------------------------
  struct FitSeries {
    Id tableId{kInvalidId};
    std::string markId;
    std::string xField;        // "" => the mark has no x field (no window filter)
    bool xTimestamp{false};    // the x field is an i64 epoch-ms column
    std::string xScaleId;      // the x channel's scale ("" => identity)
    std::vector<std::string> yFields;  // every y-group field bound to the scale
    // The visible X window, in the x field's data units — filled per run by
    // Manifest before `compute` is called. hasWindow=false => every row is in.
    bool hasWindow{false};
    double x0{0.0};
    double x1{0.0};
  };
  struct FitInput {
    const TableStore& tables;
    const BufferByteSource& src;
    const std::vector<FitSeries>& series;
    // ENC-1717 — true when the rows a policy has seen were not only appended to
    // (a region inserted before the head, rows evicted): a policy that keeps
    // O(Δ) streaming state must drop it and fold every row again.
    bool rescan{false};
  };
  // Returns false when the policy has nothing to fit yet (no rows / an empty
  // window); the previous fit is then held.
  using FitPolicyFn =
      std::function<bool(const FitInput& in, double& lo, double& hi)>;
  using FitModifierFn = std::function<void(double& lo, double& hi)>;

  struct FitEntry {
    std::string scaleId;
    std::string policy;      // unit key of the policy ("" until one names the scale)
    std::string policyPath;  // e.g. "fit[0]"
    FitPolicyFn compute;
    std::vector<std::string> modifiers;  // unit keys, manifest order
    std::vector<FitModifierFn> modify;
    std::vector<FitSeries> series;       // filled by the fit section's finalize
  };

  // -------------------------------------------------------------------------
  // ENC-1698 — FOLLOW (SPEC D5, D10). The `follow` section holds at most one
  // policy unit; it says how the X window tracks a growing stream. The unit sets
  // the behaviour as data (`resumeOnAppend`), so Manifest knows no policy name.
  //   follow.live@1       — pinned to the newest row; a pan moves the view until
  //                         the next append, which re-pins it.
  //   follow.holdOnPan@1  — pinned until a pan; then held (appends do not move
  //                         it) until an explicit viewport reset.
  // -------------------------------------------------------------------------
  struct FollowEntry {
    bool declared{false};
    std::string policy;  // unit key, e.g. "follow.live@1"
    std::string path;    // "follow"
    bool resumeOnAppend{false};
  };
  FollowEntry follow;
  // The one continuous X scale every mark places x through (resolved by the
  // follow section's finalize when `follow` is declared; "" otherwise). The view
  // window is in this scale's data units.
  std::string viewXScale;

  // -------------------------------------------------------------------------
  // ENC-1718 — DISCOVER (SPEC D10, §2.3). The `discover` section's units say,
  // per stream source, what the view does about undiscovered space. They set
  // behaviour as data, so neither Manifest nor the host binding knows a unit
  // name:
  //   rediscover — the view may enter undiscovered space of this source, and
  //                entering it queues a region request (discover.onEnter@1).
  //   bounded    — at most about `extent` x units (bar ordinals) around the
  //                view stay discovered; the rest is evicted (discover.bound@1).
  // There is no window, no "sliding window" flag: follow + bound + rediscovery
  // is one (SPEC §2.3).
  // -------------------------------------------------------------------------
  struct DiscoverEntry {
    std::string sourceId;
    // ENC-1785 — the column the source is discovered ALONG: the one its marks
    // place x by. "x" (the bar ordinal) for a [x][fields] stream; for a KEYED
    // stream, one of its keys, held as the exact compact step count (the keyed
    // form of a bar ordinal). Set by the discover section's finalize.
    std::string key;
    bool rediscover{false};
    std::string rediscoverPath;  // e.g. "discover[0]" ("" when not declared)
    bool bounded{false};
    double extent{0.0};
    std::string boundPath;
    // ENC-1786 — a STARTING RANGE (discover.start@1, chart-fill SPEC D-s (iv)):
    // the first and last value, inclusive, along `key`, in that key's own
    // units (a bar ordinal on the [x][fields] layout). Asked once at load, as
    // soon as the stream's schema is known, before any data. Each bound is held
    // as written — a JSON number (`*Num`) or a decimal string (`*Text`, an
    // exact int64) — because the key's dtype is the schema's, not the
    // manifest's; the host binding converts it where the two meet.
    bool started{false};
    std::string startPath;
    // A JSON integer literal that fits int64 is also held exactly (`*IsInt`,
    // `*Int`): through a double, 2^53 + 1 would silently become 2^53.
    bool startLoIsText{false}, startHiIsText{false};
    bool startLoIsInt{false}, startHiIsInt{false};
    double startLoNum{0.0}, startHiNum{0.0};
    std::int64_t startLoInt{0}, startHiInt{0};
    std::string startLoText, startHiText;
    // The unit that names this source's discover entry in a message.
    const std::string& unitPath() const {
      return rediscover ? rediscoverPath : bounded ? boundPath : startPath;
    }
  };
  std::vector<DiscoverEntry> discover;
  // The view may leave held rows (a discover unit declared rediscovery): the
  // window is not clamped to them. Unloaded space is discovered-and-empty.
  bool viewOpenCanvas{false};
  DiscoverEntry& discoverEntry(const std::string& sourceId) {
    for (auto& d : discover)
      if (d.sourceId == sourceId) return d;
    discover.push_back(DiscoverEntry{});
    discover.back().sourceId = sourceId;
    return discover.back();
  }
  const DiscoverEntry* findDiscover(const std::string& sourceId) const {
    for (const auto& d : discover)
      if (d.sourceId == sourceId) return &d;
    return nullptr;
  }

  // -------------------------------------------------------------------------
  // ENC-1795 — PLAY (chart-fill SPEC D-z). A scrubbable view declares time as a
  // key of its KEYED stream, bucketed at the frame rate; `play.frames@1` names
  // that source and key. The view then draws ONE FRAME at a time: the merged
  // per-key state (ENC-1784) of the rows whose `key` value is the frame's.
  // Frames are the key's compact steps, n -> base + n * step, so an empty step
  // is an empty frame ("if there's no data, there's no data"). The engine reads
  // no clock: the frame moves only on data (following the newest frame held) or
  // on a host input (seek / step / live). Behaviour as data, as everywhere.
  // -------------------------------------------------------------------------
  struct PlayEntry {
    bool declared{false};
    std::string instruction;  // "play.frames@1"
    std::string path;         // "play"
    std::string sourceId;
    std::string key;  // the stream key frames are played along
  };
  PlayEntry play;

  // The registry the dispatcher is walking (set by dispatchManifest), so a
  // section's finalize can name a category's units without hard-coding them.
  const InstructionRegistry* registry{nullptr};

  std::string manifestId;
  TableStore tables;
  Id nextTableId{1};

  std::vector<Source> sources;
  std::unordered_map<std::string, std::size_t> sourceById;

  std::vector<ScaleEntry> scales;
  std::unordered_map<std::string, std::size_t> scaleById;

  std::vector<MarkEntry> marks;
  std::unordered_map<std::string, std::size_t> markById;

  std::vector<FitEntry> fits;                                // ENC-1697
  std::unordered_map<std::string, std::size_t> fitByScale;   // scale id -> fits[]

  std::vector<TransformEntry> transforms;  // ENC-1709
  std::vector<Note> notes;                 // ENC-1709 — warnings

  // ENC-1711 — the pane layout box (`layout.pane@1`, LayoutBox.hpp). Undeclared
  // (v0) unless the manifest has a `layout` section.
  LayoutPane layout;

  // ENC-1696 — guides (axes; Guide.hpp): furniture drawn in the gutters, each
  // regenerated by the host binding from the current view. Manifest order.
  std::vector<GuideEntry> guides;

  // ENC-1796 — the font the manifest's text is drawn with (`font.resource@1`).
  // `src` is an opaque reference: the engine never fetches it. The HOST resolves
  // it to font bytes and loads them through the glyph atlas (EngineHost does so
  // on loadManifest; a native host calls GlyphAtlas::loadFont). Undeclared when
  // the manifest has no `font` section.
  struct FontEntry {
    bool declared{false};
    std::string instruction;  // "font.resource@1"
    std::string src;
  };
  FontEntry font;

  // ENC-1711 — reserve `px` surface pixels in one gutter of the pane's layout
  // box, on behalf of `owner` (the reserving node's label). The way an axis (or
  // later a legend) takes room from the plot box (D6). A reservation without a
  // declared `layout.pane@1` is an error naming both: the plot box is never
  // invented by the instruction that needs one.
  ManifestResult reserveGutter(GutterSide side, double px, const std::string& owner) {
    if (!layout.declared) {
      return {ManifestStatus::MissingSection,
              owner + ": reserves the " + toString(side) +
                  " gutter, which needs a pane layout box: declare "
                  "\"layout\":{\"type\":\"pane\"} (layout.pane@1)"};
    }
    if (!(px > 0.0) || !std::isfinite(px)) {
      return {ManifestStatus::BadParam,
              owner + ": a gutter reservation must be a finite number of pixels > 0"};
    }
    layout.reservations.push_back(GutterReservation{side, px, owner});
    return {};
  }

  // Lookups (nullptr when the id is not declared).
  const Source* source(const std::string& id) const {
    auto it = sourceById.find(id);
    return it == sourceById.end() ? nullptr : &sources[it->second];
  }
  const ScaleEntry* scaleEntry(const std::string& id) const {
    auto it = scaleById.find(id);
    return it == scaleById.end() ? nullptr : &scales[it->second];
  }
  ScaleEntry* scaleEntry(const std::string& id) {
    auto it = scaleById.find(id);
    return it == scaleById.end() ? nullptr : &scales[it->second];
  }

  void addSource(Source s) {
    sourceById[s.id] = sources.size();
    sources.push_back(std::move(s));
  }
  void addScale(ScaleEntry s) {
    scaleById[s.id] = scales.size();
    scales.push_back(std::move(s));
  }
  void addMark(MarkEntry m) {
    markById[m.id] = marks.size();
    marks.push_back(std::move(m));
  }
};

// ENC-1698 — the X scale a view window (follow, pan/zoom) moves: the one
// continuous (scale.linear / scale.time) scale that EVERY mark binds on every
// x-group channel (x, x2) it places by a field. A view change moves each mark
// through one X transform, so a mark placed in another scale's space, or at a
// constant x, would be moved to the wrong place — refused by name instead
// (LIMITATIONS.md DC-L-1698). Ok + `*scaleId` set, or a failure naming why.
ManifestResult resolveViewXScale(const ManifestModel& m, std::string* scaleId);

}  // namespace dc
