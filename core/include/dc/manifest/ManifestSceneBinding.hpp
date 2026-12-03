// ENC-1693 — the manifest layer wired into a host Scene (manifest-view-plan SPEC
// specs/2026-11-30-manifest-view-plan/SPEC.md §3 (c), decisions D1 + D8).
//
// WHAT THIS IS
// ------------
// Manifest::load + Manifest::build already turn a `dc-manifest/1` document plus
// column bytes into EncodeResults (Geometry + DrawItem + pipeline-exact bytes).
// Nothing put those results into a Scene that a renderer walks: the only callers
// were tests, each with its own hand-rolled `wireMark` lambda. This class is that
// wiring, written once, so the browser host (`core/wasm/dc_engine_host.cpp`'s
// loadManifest / ingestColumns) and a native ctest exercise the SAME code — the
// wasm host is gated on EMSCRIPTEN and cannot be tested by `ctest`, this can.
//
// It owns:
//   * the Manifest (schema, scales, marks) of the currently loaded view;
//   * the COLUMN BYTES of every declared source, in its own store. They are NOT
//     in the host's IngestProcessor: that store caps each buffer at 4 MiB and
//     evicts from the front, which would cut a 4-byte f32 column and an 8-byte
//     timestamp column by different row counts and desynchronise the table.
//   * the scene objects it created, all in a reserved id range (kIdBase…), so it
//     can tear them down without touching anything the recipe/control path made
//     (D7: this is a new path built alongside, never through, the old one).
//
// FIT (ENC-1697, SPEC D5/D10): each fitted Y scale gets one transform in the
// reserved range (kIdBase + kTransformOffset + i), attached to every draw item
// of the marks that scale places, and written from Manifest::fits(). A view
// change over discovered data (setVisibleXWindow) rewrites only those.
//
// APPEND MODEL (ENC-1710): every successful ingest runs Manifest::update, which
// encodes ONLY the appended rows through EncodePass::compileInto, straight into
// the render store at the buffer's tail, and the scene objects are patched in
// place (vertex count, byte length, style) — never deleted and re-created, so
// their ids are stable for the life of the manifest. A mark is repacked whole
// only when a scale it reads changed its mapping (an auto-domain that widened —
// LIMITATIONS.md DC-L-1710). Either way the store holds exactly what one full
// Manifest::build over the same columns produces.
//
// FAILURE MODEL: a call that fails changes nothing that was visible. A rejected
// load keeps the previous view; a rejected ingest appends no bytes. Every error
// names what it refused (D8: unknown is an error, never ignored).
#pragma once

#include "dc/ids/Id.hpp"
#include "dc/manifest/KeyedRecords.hpp"
#include "dc/manifest/Manifest.hpp"
#include "dc/manifest/StreamSchema.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace dc {

class CommandProcessor;
class CpuBufferStore;
class GlyphAtlas;
class Scene;

class ManifestSceneBinding {
 public:
  // The reserved id range. The pane is kIdBase+1, its layer kIdBase+2, and the
  // compiled marks' geometry / draw item / vertex buffer ids are allocated
  // densely from kIdBase+16 (three per mark). Kept below 2^31 so a JS caller
  // holding ids as numbers, or a u32 field, never truncates one. A control-path
  // object already holding one of these ids makes loadManifest fail by name.
  static constexpr Id kIdBase = 0x70000000ull;
  // ENC-1697: fit transforms are kIdBase + kTransformOffset + i (i = fit index),
  // far above the marks' dense range.
  static constexpr Id kTransformOffset = 0x00800000ull;
  // ENC-1696: guide (axis) objects are kIdBase + kGuideOffset + 8*i + k (i =
  // guide index; k = 0..2 its lineAA buffer / geometry / draw item, 3..5 its
  // textSDF ones). Their pane + layer are kIdBase+4 / kIdBase+5.
  static constexpr Id kGuideOffset = 0x00400000ull;

  // One column of an ingestColumns call: the column name and its values as
  // doubles (what crosses the JS boundary). Converted to the column's dtype.
  struct ColumnValues {
    std::string name;
    std::vector<double> values;
  };

  // `cp` creates/deletes the scene objects (so they are registered exactly as a
  // control command would register them); `scene` gives the draw items their
  // compiled style; `store` receives the vertex bytes the renderer reads.
  ManifestSceneBinding(CommandProcessor& cp, Scene& scene, CpuBufferStore& store,
                       Id idBase = kIdBase);
  ~ManifestSceneBinding();

  ManifestSceneBinding(const ManifestSceneBinding&) = delete;
  ManifestSceneBinding& operator=(const ManifestSceneBinding&) = delete;

  // Parse + validate `jsonText` through the instruction registry, compile it
  // over empty columns (so a structurally undrawable manifest — §6.1 check 3 —
  // fails here, not on the first ingest), and replace the current view with it.
  // Over empty columns no mark has vertices, so no draw item exists until the
  // first ingest gives a mark rows (bindDrawItem refuses a 0-vertex geometry).
  // A channel or auto-domain over an i32 column is refused here too: the
  // encode pass and the scales read only f32/timestamp, so it could never draw.
  // On failure the previous view, its data and its scene objects are untouched.
  ManifestResult load(const std::string& jsonText);

  // Append rows to source `sourceId`. Every declared column of the source must
  // be given, no undeclared one may be, and all must have the same length.
  // Values are checked against the column dtype before any byte is appended:
  // f32 must be finite and in float range; i32 / timestamp must be integral and
  // in range; `cat` and `list` columns are refused (no dictionary / offsets
  // path yet — LIMITATIONS.md DC-L-1693). Then the new rows are encoded
  // (O(Δ), ENC-1710) and the scene objects updated in place — and the manifest
  // owns its draw items' style: a control-path edit to one is overwritten by
  // the next ingest.
  //
  // Both load() and ingestColumns() refuse while a beginFrame transaction is
  // open: they edit the active scene and must not join the caller's frame.
  // A source.stream@1 declared `consume: "latestPerBucket"` is refused here by
  // name (ENC-1721): its records go through ingestFrame, which applies the rule.
  ManifestResult ingestColumns(const std::string& sourceId,
                               const std::vector<ColumnValues>& columns);

  // ===== ENC-1695 — streams bound by bufferId (SPEC D2, D3, D9) ==============
  //
  // A `source.stream@1` names a LOGICAL stream; the binary frames carry only a
  // bufferId. The StreamSchema (StreamSchema.hpp, treaty dataplane.v1) is the
  // one place the two meet: registerStreamSchema maps its buffer_id to its name,
  // and ingestFrame de-interleaves each record on that buffer id into the columns
  // of every loaded source that names the stream.
  //
  // Schemas outlive loadManifest — a schema and a manifest may arrive in either
  // order (SPEC §5.2 (3)) — and are checked against each other whichever comes
  // second: every field a source uses must be one the schema carries, and a
  // source's `kind`, when given, must equal the schema's. The call that would
  // create a mismatch fails naming the field (or kind) and changes nothing.

  // Register one StreamSchema (its protojson object, exactly the `schema` member
  // of the agent's {"type":"stream-schema"} frame). It replaces any schema with
  // the same name or the same buffer id; re-registering an identical schema is a
  // no-op. Rows already ingested are kept.
  ManifestResult registerStreamSchema(const std::string& json);

  // One ingestFrame call's outcome. A "frame" is one 13-byte-header record unit
  // [1B op][4B bufferId LE][4B offset LE][4B payloadBytes LE][payload]; a call
  // may carry several, concatenated, as applyDataBatch takes them.
  // ENC-1890 — the per-key extent of one KEYED stream's records in one call.
  struct StreamExtent {
    std::string stream;            // the schema's name
    std::vector<KeyRange> ranges;  // one per declared key, schema order (foldKeyExtents)
  };
  struct FrameResult {
    ManifestResult result;
    std::size_t ingestedRecords{0};  // stream records appended (per source bound)
    std::size_t droppedFrames{0};    // frames counted and dropped by this call
    std::size_t ingestedBytes{0};    // payload bytes of the frames ingested
    // ENC-1890 (chart-fill SPEC D-g, D-m): per KEYED stream this call took
    // records of, in first-seen order, the min and max of each declared key
    // over every record it took in — decoded by the declared encoding (a
    // COMPACT key as base + n * step), INT64 exact (ENC-1838). Every record
    // counts, one that lost the per-key merge too: its key has data. Empty when
    // the call was refused, when its keyed merge failed (nothing was taken in),
    // and for frames dropped (unregistered or unbound) or in the [x][fields]
    // layout (no declared keys). NOT tied to `result`: when the records went in
    // and a later step failed (the discover step, e.g. an eviction), `result`
    // is a failure and `extents` still reports them — read it on failure too.
    // The engine's own decode is the only reader.
    std::vector<StreamExtent> extents;
  };
  // ENC-1890 — `extents` as JSON: [{"stream":"…","ranges":[protojson KeyRange…]}…]
  // (keyRangesJson's form: INT64 bounds as decimal strings, FLOAT64 exact).
  static std::string extentsJson(const std::vector<StreamExtent>& extents);

  // Ingest binary frames. A frame on a buffer id no schema names is COUNTED AND
  // DROPPED, never guessed (droppedUnregistered*()); so is one whose stream no
  // loaded source uses (droppedUnbound*()). Neither is an error, and neither is validated. Every other
  // frame must be an APPEND (op 1) whose payload is whole records of the
  // schema's stride, every value finite. Like applyDataBatch's APPEND the
  // header's offset is not interpreted. One bad frame refuses the whole call:
  // nothing is appended and nothing is counted. Then the records are consumed by
  // each bound source's `consume` rule (ENC-1721, SPEC D13):
  //   * append — every record is a new row, encoded exactly as ingestColumns
  //     appends (O(Δ), ENC-1710).
  //   * latestPerBucket — a record whose x equals a held row's x rewrites that
  //     row in place (last write wins, also within one call); a new x appends.
  //     So a replay overlapping received buckets rewrites them instead of
  //     duplicating them (the header offset is still not read). A rewrite that
  //     changes any byte refolds and repacks the view from row 0 (O(N), the
  //     price of keeping no stale bar: LIMITATIONS.md DC-L-1721); one that
  //     changes nothing costs nothing extra. A new bucket stays O(Δ).
  // ingestedRecords counts every record consumed, rewrites included.
  //
  // ENC-1784 — a stream in the KEYED record layout (StreamSchema.hpp) is decoded
  // by its declared key encodings and MERGED PER KEY into each bound source (one
  // declaring `keys`): one row per exact key tuple, sorted by tuple; a record
  // replaces a held row only when its watermark is HIGHER, never by arrival
  // order; an equal or lower one changes nothing. No close flag, no lock: an old
  // key takes a later, higher-watermark record whenever it arrives. New keys all
  // after the held ones stay an O(Δ) append; a new key between held ones, or a
  // rewrite that changes bytes, re-encodes from the first changed row. A call
  // carrying both layouts commits the [x][fields] sources, then the keyed ones
  // (LIMITATIONS.md DC-L-1784).
  FrameResult ingestFrame(const std::uint8_t* data, std::size_t len);

  // The schema bound to `bufferId` / named `name` (nullptr when none), as in
  // effect under the loaded manifest: a key the manifest declares a compact base
  // for (ENC-1895) offers that compact form here (base as declared, step = its
  // grid), still carried full on the wire.
  const StreamSchema* streamSchema(std::uint32_t bufferId) const;
  const StreamSchema* streamSchemaByName(const std::string& name) const;
  std::size_t streamSchemaCount() const { return schemas_.size(); }
  // ENC-1748, ENC-1805 — the clock of the stream column time scale `scaleId`
  // maps (t_ms = baseMs + v * periodMs), from its stream's registered schema;
  // what the axis guide and viewportJson use. False when there is none.
  bool scaleClock(const std::string& scaleId, double& baseMs, double& periodMs) const;

  // Cumulative drop counters (frames, and their payload bytes).
  std::uint64_t droppedUnregisteredFrames() const { return dropUnregFrames_; }
  std::uint64_t droppedUnregisteredBytes() const { return dropUnregBytes_; }
  std::uint64_t droppedUnboundFrames() const { return dropUnboundFrames_; }
  std::uint64_t droppedUnboundBytes() const { return dropUnboundBytes_; }

  // ===== ENC-1717 — discovered space (SPEC D10, §2.3) ========================
  //
  // The view is a canvas of X space; a stream source holds a bounded DISCOVERED
  // part of it. Each source.stream@1 source keeps a discovered-extent record:
  // the half-open X intervals [x0, x1) it holds, sorted, disjoint, and merged
  // where they touch. X is the record's x lane (the source's column `x`), in
  // its units. A source.columns@1 source has no x lane, so it has no extents.
  //
  //   * A live append (ingestFrame / ingestColumns) is CONTIGUOUS with the live
  //     data before it: it discovers [min(new x, previous live end), max(new x)
  //     + 1) — x is a bar ordinal and a record discovers its whole bar
  //     (ENC-1718; ENC-1717 stored [lo, nextafter(hi))). Space between
  //     a region and the live tail stays undiscovered until something covers it.
  //   * A region (ingestRegion) discovers exactly [x0, x1) — also when it holds
  //     no records: that space is discovered-and-EMPTY, never an error and never
  //     filled with a guess (SPEC §2.3, Nick 2026-11-30).
  //   * evictOutside drops every row, and every part of an extent, outside the
  //     bound — and nothing inside it.
  //
  // Mechanism only: no policy decides when to request or evict (that is the
  // discover.* units, ENC-1718), and nothing here knows a transport.
  struct XInterval {
    double x0{0.0};  // inclusive
    double x1{0.0};  // exclusive
    bool operator==(const XInterval& o) const { return x0 == o.x0 && x1 == o.x1; }
  };

  // The discovered extents of source `sourceId`, ascending. Empty for an
  // unknown source, a source with no x lane, or one nothing has discovered.
  std::vector<XInterval> discoveredExtents(const std::string& sourceId) const;

  struct RegionResult {
    ManifestResult result;
    std::size_t ingestedRecords{0};  // region records ingested (per source bound)
    // ENC-1929: the records the call parsed from its payload, counted ONCE —
    // before the per-source fan-out that multiplies ingestedRecords by the
    // sources bound to the stream. A host sums it over a reply's chunks to
    // check the reply's own record count (RegionEnd.count) without knowing the
    // record layout. It counts what was MERGED: 0 for answerRegion, a stale
    // call, and one refused before merging; a call that merged and then failed
    // its discover step is !ok WITH its count — so sum it whatever `ok` says.
    std::size_t parsedRecords{0};
    std::size_t replacedRows{0};     // held rows the region superseded (per source)
    // The first row index (of any source) whose bytes changed; every row before
    // it was left as it was and is not re-encoded. SIZE_MAX when nothing moved.
    std::size_t firstChangedRow{static_cast<std::size_t>(-1)};
    // ENC-1916: the call named request ids (RequestIds below) and none of them
    // is still open, so it was ignored: nothing merged, retired or discovered.
    bool stale{false};
  };

  // ENC-1916 — the region requests (RegionRequest::id) a reply, a chunk or an
  // answer is for. The wire's req_id is the requester's own; the host maps it
  // to the engine requests it asked under (one or several, when it merged
  // them). See ingestRegion's KeyRange form below.
  using RequestIds = std::vector<std::uint64_t>;

  // Ingest the data of region [x0, x1) of stream `stream` (the schema's name)
  // into every loaded source bound to it, wherever in X it lies — before the
  // head, after it, or into a gap. `records` is whole records in the stream's
  // D9 layout [x][fields...], f32 LE, stride schema.strideBytes(), with NO
  // 13-byte frame header: a region and a live frame carry the same records.
  //
  // The region is AUTHORITATIVE for the x values it carries: a held row at one
  // of those x values is replaced by the region's row(s) at it. Held rows at
  // every other x are kept, so re-ingesting a region adds nothing twice and an
  // empty reply never deletes live data. Rows stay sorted by x (stable: rows
  // of equal x keep their arrival order), and only the rows from the first one
  // that moved are re-encoded (Manifest::rowsChanged). The result's draw items
  // and store bytes equal ingesting the same rows in x order.
  //
  // A stream source's rows are ALWAYS sorted by x: a live append that is not
  // a tail write (behind the held tail — e.g. after a region past the head — or
  // out of order within itself) is merged by x too, after held rows of equal x.
  //
  // Refused, with nothing changed: no manifest; an unregistered stream or one
  // no loaded source uses; a non-finite or empty span; a payload that is not
  // whole records; a non-finite value; a record whose x is outside [x0, x1).
  //
  // A KEYED stream is refused here (ENC-1785): its region is a range over its
  // keys, not [x0, x1) — use the KeyRange form below. One region form per
  // layout (chart-fill SPEC D-z).
  RegionResult ingestRegion(const std::string& stream, double x0, double x1,
                            const std::uint8_t* records, std::size_t len);

  // ENC-1785 — ingest the reply to a region of a KEYED stream (chart-fill SPEC
  // D-g, D-l, D-s (i), (ii)). `ranges` bound the region, one per key at most,
  // INCLUSIVE and in each key's own units (treaty dataplane.v1 KeyRange); a key
  // not named is unbounded, so `{}` is the whole stream. `records` are whole
  // records in the stream's KEYED layout, no frame header. They merge per key
  // exactly as a live frame does (the higher watermark wins; ENC-1784), so a
  // region is not authoritative over a held key at a lower or equal watermark.
  //
  // DISCOVERED SPACE. Every bound source with a discover unit is discovered
  // along ONE key, the one its marks place x by (ManifestModel::DiscoverEntry::
  // key), in that key's compact steps. The region discovers the steps whose
  // values lie in its range over that key (all of them when the key is not
  // named) — WITH OR WITHOUT RECORDS: an empty reply is discovered-and-empty and
  // is never asked for again (SPEC D-s (ii)). It discovers nothing when it
  // names a range over any OTHER key, since it then covers part of the space
  // only (its records still merge). Like the [x][fields] form, the reply
  // retires every in-flight request it overlaps along that key, accepted or
  // refused; what it did not discover is asked for again. So answer one request
  // with ONE call: covered records and never-ingested sub-ranges together, as
  // one reply over the request's ranges — or, to draw a reply as its chunks
  // arrive, with addRegionRecords per chunk and one answerRegion at its end
  // (ENC-1884, below).
  //
  // Refused, with nothing merged or discovered: no manifest; an unknown or
  // [x][fields] stream, or one no loaded source uses; a malformed range (as
  // parseKeyRanges); records that are not whole KEYED records or are not finite;
  // a record whose key lies outside a range.
  RegionResult ingestRegion(const std::string& stream, const std::vector<KeyRange>& ranges,
                            const std::uint8_t* records, std::size_t len);
  // The same, with `rangesJson` a JSON array of protojson KeyRange — exactly
  // the `ranges` a request carried, or a reply's RegionHeader.ranges (the wasm
  // form).
  RegionResult ingestRegionRanges(const std::string& stream, const std::string& rangesJson,
                                  const std::uint8_t* records, std::size_t len);

  // ENC-1884 — the same reply in parts, so a region fills in as its chunks
  // arrive (chart-fill SPEC D-q: "the region streams in progressively").
  // ingestRegion(stream, ranges, records) is exactly addRegionRecords(stream,
  // ranges, records) followed by answerRegion(stream, ranges).
  //
  // addRegionRecords: merge a batch of the region's records per key, the
  // higher watermark winning (ENC-1784), and draw them. It marks NO space
  // discovered and retires NO request: the region's requests stay in flight
  // until it is answered. Call it any number of times, one per chunk; records
  // already merged stay valid whatever happens to the rest of the reply (SPEC
  // D-g, D-h), and a reply that never completes leaves its space undiscovered.
  // Refused, with nothing merged: as ingestRegion (the records are held to the
  // same `ranges`, the reply header's). A refused chunk retires nothing.
  RegionResult addRegionRecords(const std::string& stream, const std::vector<KeyRange>& ranges,
                                const std::uint8_t* records, std::size_t len);
  RegionResult addRegionRecords(const std::string& stream, const std::string& rangesJson,
                                const std::uint8_t* records, std::size_t len);
  // answerRegion: the reply is complete. Discover `ranges` (as ingestRegion
  // does, never-ingested sub-ranges inside them answered empty) and retire
  // every in-flight request they overlap along the discover key. Adds no
  // records; ingestedRecords is 0. Space whose chunks were added and then
  // dropped before the answer — evicted (evictOutside, discover.bound@1), or
  // gone with a reload / clear / discover-key change — is NOT discovered until
  // a new request asks for it: the answer still retires its request, so it is
  // asked again, and that request's answer discovers it. (Whole-call
  // ingestRegion obeys the same rule, so the two forms stay equivalent.)
  // Refused, with nothing retired: no manifest;
  // an unknown or [x][fields] stream, or one no loaded source uses; a malformed
  // range.
  RegionResult answerRegion(const std::string& stream, const std::vector<KeyRange>& ranges);
  RegionResult answerRegion(const std::string& stream, const std::string& rangesJson);

  // ENC-1916 — the same three calls, naming the requests they answer (the ids
  // takeRegionRequests gave). A request is OPEN from the moment it is queued
  // until it is answered (by a call naming it, or by unnamed ones that retire
  // every piece of it left in flight), or superseded: a load or clear, a changed discover key, or
  // discover.bound@1 clipping it away entirely. Live data covering a request's
  // space does not close it. With ids:
  //   - none of them open: the call is IGNORED, never applied — nothing
  //     merged, retired or discovered; result ok, `stale` true. A reply that
  //     outlived its request (a reload mid-reply, a re-ask, then the old
  //     reply's chunks or answer) cannot touch the space of the request that
  //     replaced it.
  //   - otherwise: records merge as without ids; the answer retires exactly
  //     the open named requests (no other request, overlapping or not) and
  //     discovers `ranges` only where those requests still hold space in
  //     flight (less space lost before the answer, as without ids).
  // `ids` must name at least one request; `idsJson` is a JSON array of
  // non-negative integers (the wasm form). Refused otherwise, nothing changed.
  RegionResult ingestRegion(const std::string& stream, const std::vector<KeyRange>& ranges,
                            const std::uint8_t* records, std::size_t len, const RequestIds& ids);
  RegionResult ingestRegionRanges(const std::string& stream, const std::string& rangesJson,
                                  const std::uint8_t* records, std::size_t len,
                                  const std::string& idsJson);
  RegionResult addRegionRecords(const std::string& stream, const std::vector<KeyRange>& ranges,
                                const std::uint8_t* records, std::size_t len,
                                const RequestIds& ids);
  RegionResult addRegionRecords(const std::string& stream, const std::string& rangesJson,
                                const std::uint8_t* records, std::size_t len,
                                const std::string& idsJson);
  RegionResult answerRegion(const std::string& stream, const std::vector<KeyRange>& ranges,
                            const RequestIds& ids);
  RegionResult answerRegion(const std::string& stream, const std::string& rangesJson,
                            const std::string& idsJson);
  // Whether request `id` is open (diagnostics, tests).
  bool regionRequestOpen(std::uint64_t id) const { return open_.count(id) != 0; }

  struct EvictResult {
    ManifestResult result;
    std::size_t evictedRows{0};
  };

  // Keep only the rows of stream source `sourceId` whose x lies in [x0, x1),
  // and clip its discovered extents to it. Rows dropped this way are re-encoded
  // by a repack of that source's marks (a shrink); the view, fits and
  // auto-domains forget them. Refused (nothing changed) with no manifest, an
  // unknown source or one with no x lane, or a non-finite / empty bound.
  // ENC-1785: a KEYED source's "x" is its discover key's step column (so only
  // a keyed source with a discover unit has one); its per-key merge state drops
  // the same rows.
  EvictResult evictOutside(const std::string& sourceId, double x0, double x1);

  // ===== ENC-1718 — the discover.* policy (SPEC D10, §2.3) ===================
  //
  // The manifest's `discover` units (DiscoverV1.hpp) drive the mechanism above.
  // After every call that can move the view or the data — load,
  // registerStreamSchema, ingestColumns, ingestFrame, ingestRegion and
  // setViewportInput — the binding runs one DISCOVER STEP per declared source:
  //
  //   1. discover.bound@1: the bound is `extent` bars centred on the bars in
  //      view, widened to the view when the view is wider; anything discovered
  //      outside it is evicted (evictOutside), and so is anything in flight.
  //   2. discover.onEnter@1: the bars in view, minus the discovered extents,
  //      minus the requests still in flight, are queued as region requests —
  //      one per uncovered interval, snapped out to whole bars. Only once the
  //      stream's schema is registered (an unknown stream cannot be answered).
  //
  // "The bars in view" are the x ordinals b with x0 <= b <= x1 of the view
  // window, i.e. [ceil(x0), floor(x1) + 1). A live record at x discovers its
  // whole bar [x, x + 1) (ENC-1718's rule; ENC-1717 recorded [x, nextafter(x))),
  // so live data and a region that starts at the next bar touch, with no sliver.
  //
  // A request leaves the in-flight set when ingestRegion or answerRegion
  // covers it (with or without records: an empty reply is discovered-and-empty;
  // addRegionRecords never retires one, ENC-1884), when the bound
  // evicts it, or on load / clear. Nothing here knows a transport: the host
  // polls takeRegionRequests() and answers with ingestRegion().
  //
  // ENC-1785 — on a KEYED source the bars are the compact steps of the key the
  // source is discovered along (DiscoverEntry::key), so x0/x1 are step counts,
  // and the request also carries `ranges`: ONE KeyRange, over that key,
  // inclusive, in its own units — the steps [x0, x1) as values base + n * step.
  // Every other key is left out, which asks for all of it (SPEC D-s (i)): a
  // time x price view asks for a time range with the full price range. Steps
  // are clamped to |n| <= 2^24, the steps a key column can hold exactly
  // (keyColumnValue), and to those whose value base + n * step is a real point
  // of the key (no int64 wrap, no infinite float64): space outside that could
  // never be held or named by a range, so it is never asked for.
  struct RegionRequest {
    std::uint64_t id{0};  // increasing per binding, never reused
    std::string source;   // the manifest source id
    std::string stream;   // its stream (what ingestRegion takes)
    double x0{0.0};       // bar ordinals (keyed: steps), half-open [x0, x1)
    double x1{0.0};
    std::vector<KeyRange> ranges;  // KEYED stream only (else empty)
  };
  // Take (and clear) the queued requests, oldest first.
  std::vector<RegionRequest> takeRegionRequests();
  // The same, as a JSON array [{id, source, stream, x0, x1}, …] (the wasm form);
  // a KEYED request adds "ranges": [<protojson KeyRange>] (keyRangesJson).
  std::string takeRegionRequestsJson();
  // Requests queued and not yet taken (diagnostics, tests).
  std::size_t queuedRegionRequests() const { return queue_.size(); }
  // The intervals of `sourceId` requested and not yet answered, ascending.
  std::vector<XInterval> regionsInFlight(const std::string& sourceId) const;

  // ===== ENC-1795 — play frames along a declared key (chart-fill SPEC D-z) ======
  //
  // A manifest with `play.frames@1 {source, key}` draws ONE FRAME of that KEYED
  // source at a time: the rows of its per-key merged state (ENC-1784) whose
  // `key` value is base + n * step for the frame n shown. The binding keeps the
  // merged state of EVERY frame; the source's columns (what the marks encode,
  // rowCount, columnSource) hold the shown frame's rows only, in tuple order.
  // A record merged into the shown frame — live or by a region reply — redraws
  // it; a record merged into another frame is held, and drawn when that frame is
  // shown. An empty step is an empty frame.
  //
  // The engine reads no clock (D-f). The frame moves on data or on these inputs:
  //   seek {frame: n}  show frame n (an int32 step count) and hold there
  //   step {by: k}     show the frame k steps from the one shown, and hold
  //   live             follow the data again: show the newest frame held
  // Until the first seek/step (and after live) the view follows the newest frame
  // held, so a live stream plays as its data arrives. A host plays at its own
  // pace by stepping (e.g. once per animation frame); scrubbing is a seek.
  // Refused, with nothing changed: no manifest, no `play` in it, an unknown op or
  // param, a frame that is not an integer step count with |n| <= 2^24 (the steps
  // a key column holds exactly).
  struct PlayInput {
    enum class Op { Seek, Step, Live };
    Op op{Op::Live};
    double frame{0.0};  // Seek
    double by{0.0};     // Step
  };
  ManifestResult setPlayInput(const PlayInput& in);
  // {"op":"seek","frame":n} | {"op":"step","by":k} | {"op":"live"}
  ManifestResult setPlayInput(const std::string& json);
  // The play state as JSON: {"declared":false} without `play`; else {declared,
  // source, key, following, hasFrame, frame (n, when hasFrame), value (the key
  // value base + n * step, int64 as a decimal string), rows (the frame's rows),
  // heldRows (every frame's), held: [lo, hi] (the lowest and highest frame
  // holding rows) | null}.
  std::string playJson() const;

  // ===== ENC-1891 — DIAGNOSTIC / TEST ONLY: the merged keyed state ===========
  //
  // A read-only copy of what the per-key merge (ENC-1784, chart-fill SPEC D-g,
  // D-h) holds for every KEYED source of `stream`, for conformance checks (the
  // ENC-1791 Monte Carlo sweep, SPEC D-n) and diagnosis. NOT a data API: a
  // view never needs it, and nothing here may be built on to draw.
  //
  // Per source (manifest order), one row per held key tuple, in tuple order:
  //   - `key`: the exact decoded value of every declared key, schema order — an
  //     INT64 key (time in ns past 2^53, a categorical label index) exact, a
  //     FLOAT64 key exact (-0.0 is held as 0, one key);
  //   - `watermark`: the watermark of the record that won that key;
  //   - `fields`: the f32 value of each field the source binds (its columns
  //     that are not keys, manifest column order) — what the merge holds; a
  //     field the source does not bind is not held, so not reported.
  // A played source (play.frames@1) reports every frame's rows, not only the
  // frame shown. Only COMMITTED state is reported: a refused or rolled-back
  // call never shows, and a host that queued a call has not made it yet.
  //
  // const: it changes nothing, asks for no render, and is valid at any time.
  // `error` is set (and `rows` empty) when the held rows and the source's
  // columns disagree in length, which would be a bug in the binding.
  struct KeyedStateExport {
    struct Row {
      std::vector<StreamKey::Scalar> key;  // `keys[i].dtype` says which arm
      std::int64_t watermark{0};
      std::vector<float> fields;
    };
    struct Source {
      std::string source;
      std::vector<StreamKey> keys;      // as merged (else as registered)
      std::vector<std::string> fields;  // the bound field columns, in order
      std::vector<Row> rows;
      std::string error;
    };
    std::string stream;
    std::vector<Source> sources;  // empty: no manifest, or no keyed source of it
  };
  KeyedStateExport diagnosticKeyedState(const std::string& stream) const;
  // As JSON: {"stream","sources":[{"source","keys":[{"name","dtype":"INT64"|
  // "FLOAT64"}],"fields":[…],"rows":[{"key":[…],"watermark":"…","fields":[…]}],
  // "error"?}]}. INT64 key values and watermarks are decimal strings (exact);
  // FLOAT64 key values and fields are JSON numbers that round-trip exactly.
  static std::string diagnosticKeyedStateJson(const KeyedStateExport& e);

  // ENC-1711 — the render surface size in pixels (the host's render(w,h)). A
  // manifest with `layout.pane@1` needs it to turn gutter reservations (pixels)
  // into a plot box (clip); with no reservation the plot box is the pane at any
  // size. A change moves ONE transform and ONE pane region — no re-encode — and
  // re-wires the marks only when the plot box starts or stops fitting. A no-op
  // for a manifest without `layout`, and refused (with nothing changed) while a
  // beginFrame transaction is open.
  ManifestResult setSurfaceSize(int widthPx, int heightPx);

  // ENC-1696 — device px per layout px (a canvas's devicePixelRatio). Gutters,
  // axis fonts and line widths are layout px, so they keep their size on a
  // high-DPI surface. Default 1. Must be finite and in (0, 16]. Like a resize:
  // O(1) for the marks (one transform + one region), and the guides are redrawn.
  // ENC-1813: the data marks' pixel-sized style (lineWidth, dash/gap,
  // cornerRadius, pointSize) is layout px too — scaled by the ratio onto their
  // draw items, restyled in place on a change, never re-encoded.
  ManifestResult setPixelRatio(double ratio);
  double pixelRatio() const { return pixelRatio_; }

  // ENC-1696 — the glyph atlas guide labels and titles are laid out with (the
  // host's own, which its textSDF@1 backend uploads). Without one — or before a
  // font is loaded into it — guides draw their spines and ticks but no text, and
  // guideWarnings() says so; the text appears on the first render after a font
  // arrives.
  void setGlyphAtlas(GlyphAtlas* atlas) { atlas_ = atlas; }

  // ENC-1796 — the font the loaded manifest declares (`font.resource@1`'s
  // `src`), for the HOST to resolve and load into the atlas above. "" when no
  // manifest is loaded or it declares none. The binding never fetches it.
  std::string fontRequest() const {
    return manifest_ && manifest_->model().font.declared ? manifest_->model().font.src
                                                         : std::string();
  }

  // ENC-1696 — what the last guide redraw reported (a label that did not fit its
  // gutter, no font loaded). Empty when all is well.
  const std::vector<std::string>& guideWarnings() const { return guideWarnings_; }
  // The guides' draw items (lineAA@1 spines/ticks, textSDF@1 labels/titles).
  const std::vector<Id>& guideDrawItemIds() const { return guideItems_; }
  Id guidePaneId() const { return idBase_ + 4; }
  Id guideLayerId() const { return idBase_ + 5; }

  // ENC-1711 — the current layout box (LayoutBox.hpp). `fits` is false, and
  // `layoutRefusal()` names why, when the reserved gutters leave no plot area at
  // the current surface size: the manifest's marks are then NOT drawn (rather
  // than drawn over the gutters). Both are meaningful only when a loaded
  // manifest declares `layout`.
  const PlotBox& plotBox() const { return box_; }
  bool hasLayout() const { return manifest_ && manifest_->model().layout.declared; }
  std::string layoutRefusal() const { return hasLayout() && !box_.fits ? box_.reason : ""; }

  // ENC-1697 — set / clear the visible X window fit.visibleX@1 reads (in the
  // marks' x-field units) and refit. Over discovered data this only rewrites the
  // fit transforms: no byte of any vertex buffer changes (D10). Only when a fit
  // has to re-anchor its reference (Manifest.hpp, FitState) is the view
  // re-encoded. The window survives an ingest; a new loadManifest clears it.
  ManifestResult setVisibleXWindow(double x0, double x1);
  ManifestResult clearVisibleXWindow();

  // ENC-1698 — move the view's X window (SPEC D5, D10; §5 Q5): pan / zoom /
  // reset, as a ViewportInput or as JSON
  //   {"op":"pan","dx":f}                   shift by f window-widths (+ = later x)
  //   {"op":"zoom","factor":k,"anchor":a}   width / k, window fraction a fixed
  //                                         (anchor optional, 0.5)
  //   {"op":"reset"}                        undo pan/zoom; resume following
  // Over DISCOVERED space this rewrites the manifest's transforms only — no byte
  // of any vertex buffer changes; the window is clamped to discovered space.
  // Only when the window drifts past the X reference's f32 reach (kFitMaxRatio)
  // is the view re-encoded. A pan stops following (follow.live@1 resumes on the
  // next append, follow.holdOnPan@1 on reset). The camera stays client-side: the
  // input is not persisted anywhere but this binding. Unknown ops / params are
  // errors naming them; a refused input changes nothing.
  ManifestResult setViewportInput(const ViewportInput& in);
  ManifestResult setViewportInput(const std::string& json);

  // The view as JSON: {loaded, xScale, active, following, x0, x1,
  // extent:[lo,hi]|null, transform:{sx,tx}} (diagnostics, tests, a host's axis).
  std::string viewportJson() const;

  // The transform carrying fitted scale `scaleId`'s fit (0 if none yet: the
  // scale has not been fitted, or none of its marks has rows).
  Id fitTransformId(const std::string& scaleId) const;

  // Remove every scene object this binding created and forget the manifest,
  // the registered stream schemas and the drop counters (ENC-1695).
  void clear();

  bool loaded() const { return manifest_ != nullptr; }
  const Manifest* manifest() const { return manifest_.get(); }

  // Rows held for `sourceId` (0 if unknown).
  std::size_t rowCount(const std::string& sourceId) const;

  // The scene ids this binding currently owns (diagnostics / tests).
  Id paneId() const { return idBase_ + 1; }
  Id layerId() const { return idBase_ + 2; }
  // ENC-1711 — the plot-box transform every mark's draw item carries when the
  // manifest declares `layout` (none otherwise).
  Id transformId() const { return idBase_ + 3; }
  const std::vector<Id>& drawItemIds() const { return drawItems_; }

  // ENC-1710: the column bytes this binding holds, as the byte source the
  // manifest compiles from. A test builds a reference Manifest over it to prove
  // the incremental store bytes equal a full rebuild.
  BufferByteSource columnSource() const;
  // The loaded manifest's text (empty before a successful load).
  const std::string& manifestJson() const { return json_; }

 private:
  struct Rows {
    std::size_t count{0};
    // ENC-1717 — discovered space, for a source with an x lane (a stream).
    std::vector<XInterval> extents;  // ascending, disjoint, non-touching
    bool hasLiveEnd{false};
    double liveEnd{0.0};  // exclusive end of the live data seen (never evicted)
  };

  // ENC-1717 helpers.
  // The x column's buffer id of a source with an x lane (0 when it has none).
  Id xColumnOf(const ManifestModel::Source& src) const;
  // ENC-1785 — the column discovered space is measured in: xColumnOf for a
  // [x][fields] source; for a KEYED source with a discover unit, its discover
  // key's (step) column. 0 when the source has none.
  Id laneColumnOf(const ManifestModel::Source& src) const;
  // The discover key of a KEYED source under `schema` (nullptr when the source
  // is not keyed, has no discover unit, or the schema lacks the key).
  const StreamKey* discoverKeyOf(const ManifestModel::Source& src,
                                 const StreamSchema& schema) const;
  static void addExtent(std::vector<XInterval>& ext, XInterval iv);
  // Record a live append of `n` rows whose x values are `xs` (after it is in).
  void noteLiveAppend(Rows& rows, const float* xs, std::size_t n);
  // ENC-1785 — the same for a KEYED source's live records (`steps`, its discover
  // key's step counts). A late correction BEHIND the live end discovers only its
  // own step [n, n + 1); the records at or past it are contiguous with the live
  // data before them ([liveEnd, max + 1)). So one frame mixing a correction for
  // step 10 with the new step 120 never marks 11..99 discovered (review finding).
  void noteLiveKeyed(Rows& rows, const float* steps, std::size_t n);
  // Replace whole columns of the given sources, tell the manifest which rows
  // moved, and rebuild; roll every column back and repair the view on failure.
  struct Replacement {
    const ManifestModel::Source* src{nullptr};
    std::vector<std::vector<std::uint8_t>> cols;  // one per source column
    std::size_t rows{0};
    std::size_t fromRow{0};  // first row that differs from what is held
  };
  // `liveAppend`: the new rows are a live append (merged by x), so follow.live@1
  // may resume on them; a region or an eviction is not.
  // `refold` (ENC-1784): a held row's value changed, so every running fold is
  // stale — rebuild from row 0 on a fresh load of the manifest (as appendRows
  // does for a byte-changing ENC-1721 rewrite).
  ManifestResult replaceRows(std::vector<Replacement>& repl, bool liveAppend = false,
                             bool refold = false);
  // Re-load the manifest and repack from the (restored) columns after a failed
  // rebuild, keeping the user's view (shared with appendRows).
  void recoverView(const ViewInputState& viewBefore);

  struct MarkIds {
    Id geometry{0};
    Id drawItem{0};
    Id buffer{0};
  };
  MarkIds markIds(std::size_t markIndex) const;

  // ENC-1695 — rows staged for one source: its id, the row count, and per
  // column buffer id the bytes to append. appendRows() appends every staged
  // source and rebuilds once, rolling all of them back on a failed rebuild.
  struct StagedRows {
    std::string sourceId;
    std::size_t rows{0};
    std::vector<std::pair<Id, std::vector<std::uint8_t>>> columns;
    // ENC-1721 — latestPerBucket rewrites of rows ALREADY HELD: per column
    // buffer id, the byte offset and the 4 new bytes, applied in order (so the
    // last write to a cell wins).
    struct Rewrite {
      Id bufferId{0};
      std::size_t offset{0};
      std::uint8_t bytes[4]{};
    };
    std::vector<Rewrite> rewrites;
  };
  ManifestResult appendRows(std::vector<StagedRows>& staged);
  // ENC-1717 — an append that is not a tail write (rows behind the held tail,
  // or out of order among themselves): merged by x through replaceRows.
  ManifestResult mergeAppend(std::vector<StagedRows>& staged);

  // ENC-1721 — a latestPerBucket source's index: bucket x (f32 bits, -0 folded
  // to +0) -> the row holding it. Built lazily from the x column, so rows that
  // arrive by ingestColumns, and rows rolled back off, need no bookkeeping: rows
  // [indexedRows, rowCount) are indexed on the next use, and a column shorter
  // than indexedRows re-indexes from row 0.
  struct BucketIndex {
    std::size_t indexedRows{0};
    std::unordered_map<std::uint32_t, std::size_t> rowOf;
  };
  BucketIndex& bucketIndex(const ManifestModel::Source& src);
  static std::uint32_t bucketKey(float x);
  std::unordered_map<std::string, BucketIndex> bucketIndex_;  // per source id
  ManifestResult checkStreamBinding(const Manifest& m, const StreamSchema& s) const;

  // ENC-1784 — the per-key merge of a KEYED stream's records (SPEC D-g, D-h). A
  // keyed source's rows are one per key tuple, sorted by it; this is each row's
  // exact tuple and watermark, parallel to the rows. Updated only once an ingest
  // has committed, so a refused or rolled-back call leaves it as it was.
  struct KeyedState {
    std::vector<KeyTuple> keys;
    std::vector<std::int64_t> wm;
    // The stream's keys as declared when these rows were merged: a schema that
    // redeclares them is refused while rows are held (compared here, not against
    // the registered schema, which another registration may have displaced).
    std::vector<StreamKey> declared;
    // ENC-1795 — a PLAYED source only (play.frames@1): its rows are every
    // frame's, so `keys`/`wm` are parallel to `full` (per source column, the f32
    // bytes of every held row), not to the drawn columns; `frame` is each row's
    // frame (the played key's step count). The drawn columns are the rows of
    // the frame shown.
    std::vector<std::int32_t> frame;
    std::vector<std::vector<std::uint8_t>> full;
  };
  std::unordered_map<std::string, KeyedState> keyed_;  // per source id
  // One call's decoded records for one keyed source: tuples, watermarks, and per
  // source column the f32 bytes each record puts there (arrival order).
  struct KeyedIn {
    // Valid while gathering only: committing another source first may re-load
    // the manifest (appendRows), so mergeKeyed re-resolves it by `sourceId`.
    const ManifestModel::Source* src{nullptr};
    std::string sourceId;
    std::vector<StreamKey> schemaKeys;  // the schema's keys, for KeyedState::declared
    std::vector<KeyTuple> keys;
    std::vector<std::int64_t> wm;
    std::vector<std::vector<std::uint8_t>> cols;
    std::vector<std::int32_t> frame;  // ENC-1795: a played source, per record
    // ENC-1838: bases this call chose (keyBaseKey -> value), committed with it.
    std::vector<std::pair<std::string, std::int64_t>> newBases;
  };
  // ENC-1838 — the base a FULL-form key with a clock (keyHeldFromBase) is held
  // from in every source column of its stream: the first value the stream
  // delivered for that key, fixed from then on so all sources and all calls
  // agree, and the scale's clock carries it. Per stream name and key name;
  // forgotten when the manifest is (re)loaded or cleared, and when a schema is
  // registered for the stream while no source holds rows of it.
  std::unordered_map<std::string, std::int64_t> keyBases_;
  static std::string keyBaseKey(const std::string& stream, const std::string& key);
  std::int64_t keyBase(const std::string& stream, const std::string& key) const;
  ManifestResult gatherKeyed(const StreamSchema& schema, const KeyedColumns& kc,
                             KeyedIn& in) const;
  // Merge every gathered source (higher watermark wins) and rebuild once. `live`:
  // a live frame (an all-tail merge stays an O(Δ) append); a region always goes
  // through replaceRows and never counts as a live append.
  struct KeyedOutcome {
    std::size_t rewritten{0};  // held rows replaced by a higher watermark
    std::size_t firstChanged{static_cast<std::size_t>(-1)};
  };
  ManifestResult mergeKeyed(std::vector<KeyedIn>& ins, bool live, KeyedOutcome& outcome);

  // ENC-1884 — the parts of a KEYED region reply (ingestRegion, addRegionRecords,
  // answerRegion). A bound source with a discover key: the steps the region
  // spans along it, and whether it covers ALL of every other key (then it
  // discovers them).
  struct RegionAlong {
    std::string sourceId;
    std::int64_t n0{0}, n1{0};
    bool discovers{false};
  };
  struct RegionPlan {
    const StreamSchema* schema{nullptr};
    std::vector<const ManifestModel::Source*> bound;
    std::vector<RegionAlong> along;
  };
  // Check the call and the ranges; fill `plan`. Messages are prefixed `who: `.
  ManifestResult planRegion(const char* who, const std::string& stream,
                            const std::vector<KeyRange>& ranges, RegionPlan& plan) const;
  // Parse `rangesJson` against the stream's schema (`who: ` prefixed refusal).
  ManifestResult parseRegionRanges(const char* who, const std::string& stream,
                                   const std::string& rangesJson,
                                   std::vector<KeyRange>& ranges) const;
  // Retire every in-flight request the plan overlaps along its discover key.
  void retireRegion(const RegionPlan& plan);
  // ENC-1916: the three region calls, `ids` null for the unnamed form.
  RegionResult regionWhole(const std::string& stream, const std::vector<KeyRange>& ranges,
                           const std::uint8_t* records, std::size_t len, const RequestIds* ids);
  RegionResult regionChunk(const std::string& stream, const std::vector<KeyRange>& ranges,
                           const std::uint8_t* records, std::size_t len, const RequestIds* ids);
  RegionResult regionAnswer(const std::string& stream, const std::vector<KeyRange>& ranges,
                            const RequestIds* ids);
  // Of `ids`, those open for a source the plan is bound along; refuses an
  // empty list (`who: ` prefixed).
  ManifestResult openOf(const char* who, const RegionPlan& plan, const RequestIds& ids,
                        std::unordered_set<std::uint64_t>& open) const;
  // Retire exactly the `open` requests: their in-flight space, per source of
  // the plan, goes to `space` (ascending, merged); they close.
  void retireNamed(const RegionPlan& plan, const std::unordered_set<std::uint64_t>& open,
                   std::unordered_map<std::string, std::vector<XInterval>>& space);
  // Parse a JSON array of request ids (`who: ` prefixed refusal).
  static ManifestResult parseRequestIds(const char* who, const std::string& idsJson,
                                        RequestIds& ids);
  // Decode, range-check and merge the records (nothing changed when refused).
  ManifestResult mergeRegionRecords(const char* who, const RegionPlan& plan,
                                    const std::vector<KeyRange>& ranges,
                                    const std::uint8_t* records, std::size_t len,
                                    RegionResult& out);
  // Mark the plan's discovered steps (with or without records) — less any
  // whose added chunks were dropped before this answer (regionChunks_).
  // ENC-1916: with `within` (per source), only steps inside it are discovered.
  void discoverRegion(const RegionPlan& plan,
                      const std::unordered_map<std::string, std::vector<XInterval>>* within =
                          nullptr);
  // ENC-1884 (review): per source, in discover-key steps. Rows can be dropped
  // between a chunk and its answer; that answer must not mark the space
  // discovered, or it would be discovered-and-empty with its records gone and
  // never asked again.
  //   held — steps of chunks added by addRegionRecords and not yet answered;
  //   lost — steps of such chunks whose rows went before the answer (evicted
  //          by evictOutside / discover.bound@1, or with a reload, a clear or
  //          a changed discover key). No answer discovers them until a new
  //          request asks for them (askFor clears them), so a stale answer
  //          cannot and a fresh one always can.
  // Keyed by source id; survives load/clear (that is the point).
  struct RegionChunks {
    std::vector<XInterval> held;
    std::vector<XInterval> lost;
  };
  std::unordered_map<std::string, RegionChunks> regionChunks_;
  void loseRegionChunks(const std::string& sourceId);  // one source's held -> lost
  void loseRegionChunks();                             // every source

  // ENC-1795 — play. Whether `sourceId` is the played source; the frame shown
  // over merged state `st` (false: none — following, and nothing held); and the
  // replacement that makes the drawn columns of `src` that frame's rows of `st`
  // (fromRow = the first row that differs from what is drawn; rows == fromRow ==
  // the drawn count when nothing differs).
  bool played(const std::string& sourceId) const;
  bool shownFrame(const KeyedState& st, std::int32_t& f) const;
  Replacement frameReplacement(const ManifestModel::Source& src, const KeyedState& st) const;
  bool playFollowing_{true};
  std::int32_t playFrame_{0};

  ManifestResult rebuild();
  ManifestResult reconcile();
  ManifestResult sync(const Manifest& m);
  ManifestResult refitOnly();
  ManifestResult applyFitTransforms();
  ManifestResult ensurePaneLayer();
  ManifestResult ensureTransform();
  ManifestResult applyLayout(const Manifest& m);
  ManifestResult checkReadableColumns(const Manifest& m) const;
  ManifestResult refuseInFrame(const char* who) const;
  ManifestResult relayout(bool force);
  ManifestResult refreshGuides();
  void unwireGuides();
  void unwireMarks();
  bool command(const std::string& json, std::string* err);

  CommandProcessor& cp_;
  Scene& scene_;
  CpuBufferStore& store_;
  Id idBase_;

  std::unique_ptr<Manifest> manifest_;
  std::string json_;  // the loaded manifest's text (an ingest rollback re-loads it)
  // Column bytes keyed by the manifest's column buffer id.
  std::unordered_map<Id, std::vector<std::uint8_t>> columns_;
  std::unordered_map<std::string, Rows> rows_;  // per source id

  bool paneCreated_{false};
  // ENC-1711 — layout state.
  bool transformCreated_{false};
  bool regionSet_{false};  // the pane region was moved off the full canvas
  int surfaceW_{0};
  int surfaceH_{0};
  PlotBox box_;
  std::vector<Id> drawItems_;
  std::vector<Id> geometries_;
  std::vector<Id> buffers_;
  std::unordered_set<std::string> wired_;  // mark ids with scene objects
  // ENC-1710: each wired vertex buffer's render-store version as sync() left it.
  // A different version at the next ingest means someone else edited the bytes
  // an incremental append would build on (reconcile()).
  std::unordered_map<Id, std::uint64_t> storeVersion_;
  bool refusedBeforeWrite_{false};  // the last rebuild() stopped in reconcile()
  std::vector<std::pair<std::string, Id>> transforms_;  // ENC-1697: scale -> id
  bool hasXWindow_{false};
  double xWindow0_{0.0};
  double xWindow1_{0.0};
  // ENC-1696 — guides.
  double pixelRatio_{1.0};
  GlyphAtlas* atlas_{nullptr};
  bool guidePaneCreated_{false};
  bool guidesWantFont_{false};  // the last redraw had text it could not draw
  // ENC-1748: a time basis changed while a frame was open; the next
  // setSurfaceSize redraws the guides.
  bool guidesStale_{false};
  std::vector<Id> guideItems_;
  std::vector<Id> guideGeometries_;
  std::vector<Id> guideBuffers_;
  std::vector<std::string> guideWarnings_;
  // ENC-1698 — the base transform (transformId()) carries the view window even
  // without a layout box: set from load when a follow policy is declared, and
  // the first time a viewport input puts the window in force. Sticky until the
  // next load, so a reset leaves an identity transform rather than detaching.
  bool viewBase_{false};

  // ENC-1718 — the discover step (see takeRegionRequests) and its state.
  ManifestResult discoverStep();
  // ENC-1786: queue requests for [w0, w1) less `known` (shared by
  // discover.onEnter@1 and discover.start@1).
  void askFor(const std::string& sourceId, const ManifestModel::Source& src,
              const StreamSchema& sch, const StreamKey* key,
              const std::vector<XInterval>& known, double w0, double w1);
  void noteLiveEdge();
  static void subtractExtent(std::vector<XInterval>& ext, XInterval iv);
  std::vector<RegionRequest> queue_;
  // ENC-1916: each piece of space in flight remembers the request it is for
  // (clipping or splitting a piece keeps its id).
  struct Flight : XInterval {
    std::uint64_t id{0};
  };
  std::unordered_map<std::string, std::vector<Flight>> inFlight_;  // per source
  // ENC-1916: the open requests (see RequestIds): their source, and the
  // space they asked for (discover-key steps).
  struct OpenRequest {
    std::string sourceId;
    XInterval asked;
  };
  std::unordered_map<std::uint64_t, OpenRequest> open_;
  // Remove `iv` from a source's in-flight pieces (a split piece keeps its id).
  static void subtractFlights(std::vector<Flight>& fl, XInterval iv);
  // Close every open request of `sourceId`.
  void closeRequests(const std::string& sourceId);
  // Retire every in-flight piece of `sourceId` that overlaps [x0, x1) (the
  // unnamed answer's rule); a request with no piece left closes.
  void retireOverlapping(const std::string& sourceId, double x0, double x1);
  std::uint64_t nextRequestId_{1};
  // ENC-1786: sources whose discover.start@1 range this load has asked for.
  std::unordered_set<std::string> startAsked_;

  // ENC-1695 — registered stream schemas, by buffer id: the schema IN EFFECT
  // (ENC-1895: as registered, with the loaded manifest's declared compact bases
  // applied — every reader uses these), and as registered (`wireSchemas_`, from
  // which a newly loaded manifest's are derived).
  std::unordered_map<std::uint32_t, StreamSchema> schemas_;
  std::unordered_map<std::uint32_t, StreamSchema> wireSchemas_;
  std::uint64_t dropUnregFrames_{0};
  std::uint64_t dropUnregBytes_{0};
  std::uint64_t dropUnboundFrames_{0};
  std::uint64_t dropUnboundBytes_{0};
};

}  // namespace dc
