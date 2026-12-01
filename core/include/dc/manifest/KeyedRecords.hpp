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
// What this does NOT do: land the decoded records in a manifest source. Keeping
// one value per key tuple, with the higher watermark winning, is the per-key
// merge (ENC-1784), and until it lands a source.stream@1 binding to a KEYED
// stream is refused by name rather than read as [x][fields] (LIMITATIONS.md
// DC-L-1783).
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

}  // namespace dc
