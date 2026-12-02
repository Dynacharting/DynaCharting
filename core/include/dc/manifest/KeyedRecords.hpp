// ENC-1783 — decoding the KEYED record layout (treaty ENC-1758
// StreamSchema.record_layout = KEYED; design record
// specs/2026-12-01-chart-fill/SPEC.md D-m). The bytes are pinned in
// StreamSchema.hpp's header comment; embassy (ENC-1781) packs exactly those.
//
// ONE CODE PATH FOR EVERY SCHEMA (SPEC P0, D-m "the browser applies the declared
// transform generically"). The schema is compiled once into a lane plan — one
// entry per key, field and the watermark, each naming only its width and which
// declared transform it applies (full int64, full float64, or base + n * step
// from an int32 count). The decode loop walks that plan; it has no notion of how
// many keys there are, what they are called, or whether one is time. A new data
// type is a new schema, never new code here.
//
// ENC-1784 adds the PER-KEY MERGE's pure half below (SPEC D-g, D-h): the exact
// key tuple as order-preserving bits, the plan that keeps one value per tuple
// with the higher watermark winning, and the value a key's source column holds.
// ManifestSceneBinding applies the plan to a source's rows.
#pragma once

#include "dc/manifest/ManifestModel.hpp"  // ManifestResult
#include "dc/manifest/StreamSchema.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace dc {

// Decoded records, column-wise. Key values are EXACT in the key's own dtype
// (never narrowed to f32: a nanosecond time key does not fit one), so the same
// record decodes to the same key tuple everywhere.
struct KeyedColumns {
  std::size_t count{0};
  struct Key {
    StreamKey::Dtype dtype{StreamKey::Dtype::Int64};
    std::vector<std::int64_t> i64;  // filled when dtype == Int64
    std::vector<double> f64;        // filled when dtype == Float64
    // ENC-1784: the raw step count n, filled when the records carry the key
    // COMPACT (the decoded value above is base + n * step).
    std::vector<std::int32_t> count;
  };
  std::vector<Key> keys;                  // schema.keys order
  std::vector<std::vector<float>> fields;  // schema.fields order
  std::vector<std::int64_t> watermark;
};

// The exact COMPACT decode (treaty StreamKeyCompactForm): n widened, times step,
// plus base. INT64 wraps (two's complement); FLOAT64 is a rounded multiply then a
// rounded add, never fused.
std::int64_t decodeCompactInt64(std::int32_t n, std::int64_t base, std::int64_t step);
double decodeCompactFloat64(std::int32_t n, double base, double step);

// Decode `len` bytes of whole KEYED records (one frame's payload, or a region
// reply's records) per `schema`. Fails, naming the record and lane, when the
// schema is not KEYED, `len` is not a whole number of strides, or a FLOAT64 key
// or a field is not finite. On failure `out` is unspecified.
ManifestResult decodeKeyedRecords(const StreamSchema& schema, const std::uint8_t* data,
                                  std::size_t len, KeyedColumns& out);

// ===========================================================================
// ENC-1784 — the per-key merge (SPEC D-g, D-h)
// ===========================================================================
//
// A KEY TUPLE is the record's exact decoded key values, one per schema key, each
// mapped to an unsigned 64-bit value whose unsigned order is the key's numeric
// order: an INT64 key flips its sign bit; a FLOAT64 key folds -0.0 onto +0.0 (one
// key, not two) and then takes the usual IEEE total-order bits (NaN never gets
// here: decoding refuses it). Tuples compare lexicographically in `keys` order, so
// two records are the same key exactly when their decoded values are equal, and
// rows sorted by tuple are sorted by the first key, then the second, and so on.
using KeyTuple = std::vector<std::uint64_t>;
KeyTuple keyTupleOf(const KeyedColumns& c, std::size_t row);

// The merge of `in` (decoded records, in arrival order) into a source's held
// rows (`held` ascending and unique, `heldWm` their watermarks). The rule, and
// the only rule: per key tuple the record with the HIGHER watermark wins;
// arrival order never decides. On an EQUAL watermark the value already there
// stays (a held row is not rewritten; of two incoming records the first is kept).
// There is no close flag and no lock: an old key accepts a later record whose
// watermark is higher, whenever it arrives.
struct KeyedMergePlan {
  struct Rewrite {
    std::size_t heldRow;  // the held row whose value is replaced
    std::size_t record;   // the winning incoming record
  };
  std::vector<Rewrite> rewrites;     // ascending heldRow
  std::vector<std::size_t> inserts;  // records of keys not held, ascending tuple
  std::size_t superseded{0};         // incoming records that lost (lower or equal)
  // Every insert sorts after every held tuple (a tail append keeps the order).
  bool insertsAtTail{true};
};
KeyedMergePlan planKeyedMerge(const std::vector<KeyTuple>& held,
                              const std::vector<std::int64_t>& heldWm,
                              const std::vector<KeyTuple>& in,
                              const std::vector<std::int64_t>& inWm);

// The value key `k` of record `row` puts in a source column (all source columns
// are f32). `compact` is the form in effect for the source (the manifest's
// keyForm preference, else the form the records carry): the EXACT step count n
// (value = base + n * step), like the [x][fields] layout's bar ordinal; else the
// full value. A full value of a key with a clock (keyHeldFromBase: the
// event-time key) is held as (value - fullBase) / keyColumnUnit(key) — exact
// whole grid steps from the base (ENC-1838, LIMITATIONS.md DC-L-1838); any other
// key's full value is narrowed to f32 (DC-L-1784 (1)). A step count is computed
// from a FULL value when the manifest prefers compact. Fails, naming the reason,
// when the value is not on the declared compact grid, n is outside int32, n is
// not exact in f32 (|n| > 2^24), or a full float64 value is outside f32 range.
ManifestResult keyColumnValue(const StreamKey& key, const KeyedColumns::Key& k,
                              std::size_t row, bool compact, float& out,
                              std::int64_t fullBase = 0);

// ENC-1890 — widen `io` to the min and max of every key of `c`'s records: one
// KeyRange per schema key, in schema order, INCLUSIVE and in the key's own
// units and dtype — the DECODED value, so a COMPACT key reports base + n * step,
// exactly as a FULL one reports itself, and an INT64 key stays exact (ENC-1838).
// `io` empty starts from `c`'s first record; `c` with no records leaves it as it
// is. -0.0 is reported as +0.0 (one key, as keyTupleOf). Generic over the
// schema: every key is folded, a CATEGORICAL one over its label indices.
void foldKeyExtents(const StreamSchema& schema, const KeyedColumns& c,
                    std::vector<KeyRange>& io);

}  // namespace dc
