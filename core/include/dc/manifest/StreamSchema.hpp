// ENC-1695 — the STREAM SCHEMA: the one place a binary channel (`bufferId`) and a
// logical stream name meet (manifest-view-plan SPEC
// specs/2026-11-30-manifest-view-plan/SPEC.md D9, §2.2).
//
// The wire contract is treaty `dataplane.v1.StreamSchema` (ENC-1694). The agent
// sends its protojson form as `{"type":"stream-schema","schema":<protojson>}`;
// the `schema` object is what registerStreamSchema(json) takes, unmodified.
// Golden: treaty fixtures/dataplane/v1/stream_schema_ohlc_bars.json.
//
// RECORD LAYOUT (from the proto, not invented here). Every record on `bufferId`
// is
//     [x][fields[0]][fields[1]]...[fields[n-1]]
// all little-endian float32, stride (1 + n) * 4 bytes. `x` is the bucket's bar
// ordinal (t = timeBasis.baseMs + x * timeBasis.periodMs when a basis is
// present); it is not listed in `fields`, and "x" is reserved as a field name.
//
// PARSING follows protojson: the lowerCamelCase name and the proto field name are
// both accepted, int64s as a decimal string or a number, enums by name or number,
// and `null` means "absent". Anything else the proto does not declare is an
// error naming it (D8: unknown is an error, never ignored). The consumer rules
// the proto states are enforced here: buffer_id is never 0 or absent; a field
// name is non-empty, unique and not "x"; dtype UNSPECIFIED is invalid (never read
// as float32); a time basis has period_ms > 0.
//
// ENC-1783 — THE KEYED LAYOUT (record_layout = STREAM_RECORD_LAYOUT_KEYED; treaty
// ENC-1758, design record specs/2026-12-01-chart-fill/SPEC.md D-m, D-h). Treaty
// fixes only the ORDER (key values in `keys` order, then fields) and each key's
// encoding; it leaves the exact bytes to the packing (embassy ENC-1781) and ingest
// (this) tickets. THESE ARE THE BYTES, and ENC-1781 packs exactly this:
//
//   One record, PACKED (no padding, no alignment; a decoder must not assume any),
//   every lane little-endian:
//     1. for each key, in `keys` order, one lane by the form the key's
//        `encoding.form` says the records carry:
//          FULL    (also UNSPECIFIED), INT64   key: int64, two's complement  8 bytes
//          FULL    (also UNSPECIFIED), FLOAT64 key: IEEE-754 binary64        8 bytes
//          COMPACT, count_dtype INT32 (any dtype): int32 step count n        4 bytes
//     2. for each field, in `fields` order: IEEE-754 binary32 (FLOAT32)      4 bytes
//     3. the WATERMARK (SPEC D-h): int64, two's complement                   8 bytes
//   stride = sum of the above; a frame's payloadBytes is a whole number of
//   strides. The 13-byte frame header ([1B op][4B bufferId][4B offset]
//   [4B payloadBytes]) is unchanged, and only op 1 (append) carries records.
//   The consumer ignores the header's offset, as on the [x][fields] layout
//   (LIMITATIONS.md DC-L-1695); it carries no meaning for KEYED records either.
//
//   The watermark is opaque: a signed integer whose only meaning to a consumer is
//   its ORDER (a higher watermark has seen further into the data; the per-key
//   merge keeps the higher, ENC-1784). The producer (krn, ENC-1762) owns its unit;
//   nothing in DynaCharting interprets it.
//
//   COMPACT decodes EXACTLY as treaty pins it: n widened to the key's dtype, times
//   step, plus base; INT64 in two's-complement (wrapping) arithmetic, FLOAT64 as
//   two separately rounded IEEE operations, never a fused multiply-add.
//
//   If any record's FLOAT64 key (decoded, either form) or field is not finite,
//   the WHOLE payload is refused (no record of it is taken), as on the
//   [x][fields] layout: a missing value is withheld, never sent as NaN. A
//   watermark and an INT64 key may take any value. Decoding preserves a FLOAT64
//   key's bits, so -0.0 and +0.0 decode differently; the per-key merge (ENC-1784)
//   folds them into ONE key, and a producer should not emit -0.0.
//
//   ENC-1784 — the consumer's merge rule, for the producer to rely on: per exact
//   key tuple the record with the strictly HIGHER watermark replaces the held
//   value; an equal or lower one changes nothing, whatever order the records
//   arrive in, live or region. Re-emitting a key requires a higher watermark.
//
// There is no `x` lane in a KEYED record, so `laneOf` and `strideBytes()`'s
// [x][fields] meaning do not apply to it: decode one with decodeKeyedRecords
// (KeyedRecords.hpp).
#pragma once

#include "dc/manifest/ManifestModel.hpp"  // ManifestResult

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace dc {

// ENC-1783 — which record layout a stream's records use (treaty StreamRecordLayout).
enum class StreamRecordLayout : std::uint8_t {
  XFields,  // UNSPECIFIED: [x][fields...], all f32 (ENC-1695/ENC-1699)
  Keyed,    // KEYED: [keys...][fields...][watermark], see the header comment
};

// ENC-1783 — one key dimension (treaty StreamKey, SPEC D-k). Scalars hold the arm
// matching `dtype`: `i` for Int64, `f` for Float64.
struct StreamKey {
  enum class Dtype : std::uint8_t { Int64, Float64 };
  enum class Kind : std::uint8_t { Ordered, Categorical };
  struct Scalar {
    std::int64_t i{0};
    double f{0.0};
    bool operator==(const Scalar& o) const;  // bitwise on f (finite by validation)
  };

  std::string name;
  Dtype dtype{Dtype::Int64};
  Kind kind{Kind::Ordered};
  bool hasGrid{false};
  Scalar grid;
  bool eventTime{false};
  // encoding: the compact form when offered, and whether the records carry it.
  bool compactOffered{false};
  Scalar compactBase;
  Scalar compactStep;  // > 0
  bool compactOnWire{false};  // form == COMPACT (implies compactOffered)
  std::vector<std::string> labels;  // Categorical only

  // Bytes this key occupies in a KEYED record.
  std::size_t wireBytes() const { return compactOnWire ? 4 : 8; }

  bool operator==(const StreamKey& o) const;
  bool operator!=(const StreamKey& o) const { return !(*this == o); }
};

struct StreamSchema {
  std::string name;                 // the logical stream name, e.g. "bars"
  std::string kind;                 // the data type, e.g. "ohlc-bars" ("" if absent)
  std::vector<std::string> fields;  // the field lanes (after x / after the keys)

  // ENC-1783: the record layout, and the key dimensions (non-empty iff Keyed).
  StreamRecordLayout layout{StreamRecordLayout::XFields};
  std::vector<StreamKey> keys;
  bool keyed() const { return layout == StreamRecordLayout::Keyed; }

  bool hasTimeBasis{false};
  std::int64_t baseMs{0};
  std::int64_t periodMs{0};
  bool epochKnown{false};

  bool hasRetention{false};
  std::uint32_t retentionRecords{0};
  bool live{false};

  std::uint32_t bufferId{0};  // never 0 once parsed

  // Bytes per record. XFields: the x lane plus one f32 per field. Keyed: every
  // key's wireBytes(), one f32 per field, and the 8-byte watermark.
  std::size_t strideBytes() const;

  // XFields only: the lane index of `field` (0 is x), or -1 when the schema does
  // not carry it. Always -1 on a Keyed schema (it has no x lane).
  int laneOf(const std::string& field) const;

  // The index of key `name` in `keys`, or -1.
  int keyIndex(const std::string& name) const;

  bool operator==(const StreamSchema& o) const;
  bool operator!=(const StreamSchema& o) const { return !(*this == o); }
};

// Parse + validate one StreamSchema protojson object. On failure `out` is
// unspecified and the result names the offending key or value.
ManifestResult parseStreamSchema(const std::string& json, StreamSchema& out);

// ENC-1748, ENC-1805 — the CLOCK of one column of a stream: the affine map from
// the column's value v to wall-clock epoch milliseconds,
//     t_ms = baseMs + v * periodMs,
// derived only from what the schema declares (chart-fill SPEC D-m, D-k):
//   - `key` empty: the [x][fields] layout's x lane (a bar ordinal) through the
//     schema's timeBasis: baseMs, periodMs as declared.
//   - `key` names a KEYED key: only the schema's event-time key has a declared
//     clock (treaty StreamKey.event_time: ORDERED INT64 nanoseconds of event
//     time). With the compact form in effect the column holds the exact step
//     count n, so t_ms = (base + n * step) / 1e6 (baseMs = base / 1e6, periodMs
//     = step / 1e6); with the full form it holds the value RELATIVE TO A BASE,
//     in units of the key's grid (ENC-1838, keyColumnUnit / keyHeldFromBase
//     below): t_ms = (fullBaseNs + v * unit) / 1e6 (baseMs = fullBaseNs / 1e6,
//     periodMs = unit / 1e6). `compact` says which form is in effect (the
//     source's keyForm preference, else the form the records carry);
//     `fullBaseNs` is the base the full-form column is held from (the binding
//     takes it from the data; 0 before any is seen).
// False when the column has no clock (no timeBasis; a keyed stream's x lane; a
// key the schema does not declare or that is not its event-time key); `why`
// then says which, as a clause ("the stream's schema has no timeBasis …").
bool streamColumnClock(const StreamSchema& s, const std::string& key, bool compact,
                       double& baseMs, double& periodMs, std::string* why = nullptr,
                       std::int64_t fullBaseNs = 0);

// ENC-1838 — how a key's FULL value sits in an f32 source column. A key whose
// column has a clock (keyHeldFromBase: the event-time key, INT64 nanoseconds)
// is held relative to a base, as (value - base) / keyColumnUnit(key): exact
// whole units for any value within 2^24 grid steps of the base, wherever on the
// int64 line the base is. The unit is the key's declared grid, else 1 (one of
// the key's own units). Every other key's full value is narrowed as it is
// (LIMITATIONS.md DC-L-1784 (1)). Neither applies to a column holding the
// compact step count.
bool keyHeldFromBase(const StreamKey& k);
std::int64_t keyColumnUnit(const StreamKey& k);
// The base a key is held from, given the first value seen: that value floored
// to a whole multiple of keyColumnUnit (so later on-grid values are whole units
// even when the first one is off the grid); the value itself when flooring
// would leave the int64 range.
std::int64_t keyColumnBase(const StreamKey& k, std::int64_t firstValue);

// ENC-1785 — one range of a region over a KEYED stream's key space (treaty
// dataplane.v1 KeyRange, ENC-1759; chart-fill SPEC D-l, D-s (i)). INCLUSIVE
// [lo, hi], in the key's OWN units and dtype (the FULL form, never a compact step
// count: the compact form is a record encoding, not a coordinate system). A key
// a region does not name is unbounded: the region covers every value of it.
struct KeyRange {
  int key{-1};       // index into the schema's keys
  std::string name;  // the key's name
  StreamKey::Dtype dtype{StreamKey::Dtype::Int64};  // the key's (which arm lo/hi hold)
  StreamKey::Scalar lo;
  StreamKey::Scalar hi;
};

// Parse a JSON array of protojson KeyRange ({"key","lo":{int64Value|float64Value},
// "hi":{…}}) against `schema`. Refused, naming the range, exactly where treaty
// calls a request malformed: a key the stream does not declare, a CATEGORICAL
// key, a key named twice, lo or hi unset, an arm that does not match the key's
// dtype, a non-finite FLOAT64 bound, lo > hi. Also refused on a stream in the
// [x][fields] layout (it has no keys). `[]` is valid: the whole stream.
ManifestResult parseKeyRanges(const std::string& json, const StreamSchema& schema,
                              std::vector<KeyRange>& out);
// The protojson form of `ranges` (int64 as decimal strings, float64 exact), the
// form parseKeyRanges reads back unchanged.
std::string keyRangesJson(const std::vector<KeyRange>& ranges);

}  // namespace dc
