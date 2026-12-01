// ENC-1783 — KEYED record decoding. See KeyedRecords.hpp and the byte layout in
// StreamSchema.hpp.
#include "dc/manifest/KeyedRecords.hpp"

#include <cmath>
#include <cstring>
#include <string>

namespace dc {

namespace {

constexpr const char* kWhere = "decodeKeyedRecords";

ManifestResult bad(const std::string& msg) {
  return ManifestResult{ManifestStatus::BadParam, std::string(kWhere) + ": " + msg};
}

// Little-endian loads, independent of host byte order and alignment.
std::uint64_t le64(const std::uint8_t* p) {
  std::uint64_t v = 0;
  for (int b = 7; b >= 0; --b) v = (v << 8) | p[b];
  return v;
}
std::uint32_t le32(const std::uint8_t* p) {
  return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}
std::int64_t asI64(std::uint64_t u) {
  std::int64_t v;
  std::memcpy(&v, &u, 8);
  return v;
}
std::int32_t asI32(std::uint32_t u) {
  std::int32_t v;
  std::memcpy(&v, &u, 4);
  return v;
}

// One entry of the lane plan: its width and the declared transform it applies.
// These are the encodings treaty declares, not shapes: nothing here knows what a
// key is for.
enum class Op : std::uint8_t {
  KeyFullInt64,       // int64 as-is
  KeyFullFloat64,     // binary64 as-is
  KeyCompactInt64,    // int32 n -> base + n * step, int64
  KeyCompactFloat64,  // int32 n -> base + n * step, float64
  Field,              // binary32
  Watermark,          // int64
};
struct Lane {
  Op op;
  std::size_t width;
  std::size_t index;  // into keys / fields
};

std::vector<Lane> lanePlan(const StreamSchema& s) {
  std::vector<Lane> plan;
  plan.reserve(s.keys.size() + s.fields.size() + 1);
  for (std::size_t k = 0; k < s.keys.size(); ++k) {
    const StreamKey& key = s.keys[k];
    const bool f64 = key.dtype == StreamKey::Dtype::Float64;
    Op op = key.compactOnWire ? (f64 ? Op::KeyCompactFloat64 : Op::KeyCompactInt64)
                              : (f64 ? Op::KeyFullFloat64 : Op::KeyFullInt64);
    plan.push_back(Lane{op, key.wireBytes(), k});
  }
  for (std::size_t f = 0; f < s.fields.size(); ++f) plan.push_back(Lane{Op::Field, 4, f});
  plan.push_back(Lane{Op::Watermark, 8, 0});
  return plan;
}

}  // namespace

std::int64_t decodeCompactInt64(std::int32_t n, std::int64_t base, std::int64_t step) {
  // Two's-complement wrap, computed unsigned so overflow is defined.
  const std::uint64_t prod = static_cast<std::uint64_t>(static_cast<std::int64_t>(n)) *
                             static_cast<std::uint64_t>(step);
  return asI64(prod + static_cast<std::uint64_t>(base));
}

double decodeCompactFloat64(std::int32_t n, double base, double step) {
  // Two separately rounded operations. The volatile store forces the product to
  // be rounded to binary64 before the add, so no compiler flag
  // (-ffp-contract=fast, GCC's default in GNU mode) can fuse them into an FMA.
  volatile double prod = static_cast<double>(n) * step;
  return prod + base;
}

ManifestResult decodeKeyedRecords(const StreamSchema& schema, const std::uint8_t* data,
                                  std::size_t len, KeyedColumns& out) {
  out = KeyedColumns{};
  if (!schema.keyed()) {
    return bad("stream '" + schema.name +
               "' is not in the KEYED record layout (its records are [x][fields])");
  }
  if (!data && len != 0) return bad("null records");
  const std::size_t stride = schema.strideBytes();
  if (len % stride != 0) {
    return bad("stream '" + schema.name + "': " + std::to_string(len) +
               " bytes are not whole KEYED records of " + std::to_string(stride) + " bytes");
  }
  const std::size_t n = len / stride;
  const std::vector<Lane> plan = lanePlan(schema);

  out.count = n;
  out.keys.resize(schema.keys.size());
  for (std::size_t k = 0; k < schema.keys.size(); ++k) {
    out.keys[k].dtype = schema.keys[k].dtype;
    if (schema.keys[k].dtype == StreamKey::Dtype::Int64)
      out.keys[k].i64.resize(n);
    else
      out.keys[k].f64.resize(n);
  }
  out.fields.assign(schema.fields.size(), std::vector<float>(n));
  out.watermark.resize(n);

  auto lanName = [&](const Lane& l) {
    return l.op == Op::Field ? "field '" + schema.fields[l.index] + "'"
                             : "key '" + schema.keys[l.index].name + "'";
  };
  const std::uint8_t* p = data;
  for (std::size_t r = 0; r < n; ++r) {
    for (const Lane& l : plan) {
      switch (l.op) {
        case Op::KeyFullInt64:
          out.keys[l.index].i64[r] = asI64(le64(p));
          break;
        case Op::KeyFullFloat64:
        case Op::KeyCompactFloat64: {
          double v;
          if (l.op == Op::KeyFullFloat64) {
            const std::uint64_t u = le64(p);
            std::memcpy(&v, &u, 8);
          } else {
            const StreamKey& key = schema.keys[l.index];
            v = decodeCompactFloat64(asI32(le32(p)), key.compactBase.f,
                                     key.compactStep.f);
          }
          if (!std::isfinite(v)) {
            return bad("stream '" + schema.name + "' record " + std::to_string(r) + " " +
                       lanName(l) + " is not finite");
          }
          out.keys[l.index].f64[r] = v;
          break;
        }
        case Op::KeyCompactInt64: {
          const StreamKey& key = schema.keys[l.index];
          out.keys[l.index].i64[r] = decodeCompactInt64(asI32(le32(p)),
                                                         key.compactBase.i, key.compactStep.i);
          break;
        }
        case Op::Field: {
          const std::uint32_t u = le32(p);
          float v;
          std::memcpy(&v, &u, 4);
          if (!std::isfinite(v)) {
            return bad("stream '" + schema.name + "' record " + std::to_string(r) + " " +
                       lanName(l) +
                       " is not finite (a bucket missing a value is withheld, never sent "
                       "as NaN)");
          }
          out.fields[l.index][r] = v;
          break;
        }
        case Op::Watermark:
          out.watermark[r] = asI64(le64(p));
          break;
      }
      p += l.width;
    }
  }
  return {};
}

}  // namespace dc
