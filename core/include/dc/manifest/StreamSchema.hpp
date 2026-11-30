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
#pragma once

#include "dc/manifest/ManifestModel.hpp"  // ManifestResult

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace dc {

struct StreamSchema {
  std::string name;                 // the logical stream name, e.g. "bars"
  std::string kind;                 // the data type, e.g. "ohlc-bars" ("" if absent)
  std::vector<std::string> fields;  // the lanes after x, in lane order

  bool hasTimeBasis{false};
  std::int64_t baseMs{0};
  std::int64_t periodMs{0};
  bool epochKnown{false};

  bool hasRetention{false};
  std::uint32_t retentionRecords{0};
  bool live{false};

  std::uint32_t bufferId{0};  // never 0 once parsed

  // Bytes per record: the x lane plus one f32 per field.
  std::size_t strideBytes() const { return (1 + fields.size()) * 4; }

  // The lane index of `field` (0 is x), or -1 when the schema does not carry it.
  int laneOf(const std::string& field) const;

  bool operator==(const StreamSchema& o) const;
  bool operator!=(const StreamSchema& o) const { return !(*this == o); }
};

// Parse + validate one StreamSchema protojson object. On failure `out` is
// unspecified and the result names the offending key or value.
ManifestResult parseStreamSchema(const std::string& json, StreamSchema& out);

}  // namespace dc
