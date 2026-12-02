// ENC-1783 — KEYED record decoding. See KeyedRecords.hpp and the byte layout in
// StreamSchema.hpp.
#include "dc/manifest/KeyedRecords.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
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
    if (schema.keys[k].compactOnWire) out.keys[k].count.resize(n);  // ENC-1784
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
            const std::int32_t cnt = asI32(le32(p));
            out.keys[l.index].count[r] = cnt;
            v = decodeCompactFloat64(cnt, key.compactBase.f, key.compactStep.f);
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
          const std::int32_t cnt = asI32(le32(p));
          out.keys[l.index].count[r] = cnt;
          out.keys[l.index].i64[r] = decodeCompactInt64(cnt, key.compactBase.i,
                                                         key.compactStep.i);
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

// ===========================================================================
// ENC-1784 — the per-key merge
// ===========================================================================
KeyTuple keyTupleOf(const KeyedColumns& c, std::size_t row) {
  KeyTuple t(c.keys.size());
  for (std::size_t k = 0; k < c.keys.size(); ++k) {
    const KeyedColumns::Key& key = c.keys[k];
    if (key.dtype == StreamKey::Dtype::Int64) {
      t[k] = static_cast<std::uint64_t>(key.i64[row]) ^ (std::uint64_t{1} << 63);
    } else {
      double v = key.f64[row];
      if (v == 0.0) v = 0.0;  // -0.0 and +0.0 are one key
      std::uint64_t u;
      std::memcpy(&u, &v, 8);
      t[k] = (u >> 63) ? ~u : (u | (std::uint64_t{1} << 63));
    }
  }
  return t;
}

KeyedMergePlan planKeyedMerge(const std::vector<KeyTuple>& held,
                              const std::vector<std::int64_t>& heldWm,
                              const std::vector<KeyTuple>& in,
                              const std::vector<std::int64_t>& inWm) {
  KeyedMergePlan plan;
  // 1) One candidate per incoming key: the highest watermark, the first on a tie.
  std::vector<std::size_t> order(in.size());
  for (std::size_t i = 0; i < in.size(); ++i) order[i] = i;
  std::stable_sort(order.begin(), order.end(),
                   [&](std::size_t a, std::size_t b) { return in[a] < in[b]; });
  std::vector<std::size_t> best;  // ascending tuple, one per key
  for (std::size_t i : order) {
    if (!best.empty() && in[best.back()] == in[i]) {
      ++plan.superseded;
      if (inWm[i] > inWm[best.back()]) best.back() = i;  // strictly higher only
      continue;
    }
    best.push_back(i);
  }
  // 2) Against the held rows (both ascending: one merge walk).
  std::size_t h = 0;
  for (std::size_t i : best) {
    while (h < held.size() && held[h] < in[i]) ++h;
    if (h < held.size() && held[h] == in[i]) {
      if (inWm[i] > heldWm[h])
        plan.rewrites.push_back({h, i});
      else
        ++plan.superseded;
      continue;
    }
    if (h < held.size()) plan.insertsAtTail = false;
    plan.inserts.push_back(i);
  }
  return plan;
}

ManifestResult keyColumnValue(const StreamKey& key, const KeyedColumns::Key& k,
                              std::size_t row, bool compact, float& out,
                              std::int64_t fullBase) {
  const bool f64 = key.dtype == StreamKey::Dtype::Float64;
  if (!compact) {
    if (!f64 && keyHeldFromBase(key)) {
      // ENC-1838: (v - base) / unit, the difference taken exactly (it can span
      // the whole int64 line), whole units exact in the f32 up to 2^24.
      const __int128 d = static_cast<__int128>(k.i64[row]) - fullBase;
      const __int128 unit = keyColumnUnit(key);
      const __int128 q = d / unit, r = d % unit;
      out = static_cast<float>(static_cast<double>(q) +
                               static_cast<double>(r) / static_cast<double>(unit));
      return {};
    }
    if (!f64) {
      out = static_cast<float>(k.i64[row]);
      return {};
    }
    const double v = k.f64[row];
    if (std::fabs(v) > static_cast<double>(std::numeric_limits<float>::max()))
      return bad("key '" + key.name + "' value is outside f32 range");
    out = static_cast<float>(v);
    return {};
  }
  std::int32_t n = 0;
  if (!k.count.empty()) {
    n = k.count[row];  // the records carry the step count itself
  } else if (!key.compactOffered) {  // unreachable: the binding check refuses it
    return bad("key '" + key.name + "' declares no compact form");
  } else if (!f64) {
    // The step count of a FULL value: (v - base) / step, exact or refused.
    // ENC-1895 (review finding): taken in 128 bits, never wrapping. A wrapping
    // difference was checked by a decode that wraps the same way, so a value
    // past the int64 edge from a base near it was accepted at a step whose
    // value base + n * step is not on the key's line (non-monotone in n).
    const std::int64_t v = k.i64[row];
    const __int128 d = static_cast<__int128>(v) - static_cast<__int128>(key.compactBase.i);
    const __int128 q = d / key.compactStep.i;
    if (q < std::numeric_limits<std::int32_t>::min() ||
        q > std::numeric_limits<std::int32_t>::max() ||
        static_cast<__int128>(key.compactBase.i) + q * key.compactStep.i != v) {
      return bad("key '" + key.name + "' value " + std::to_string(v) +
                 " is not base + n * step for an int32 n (the declared compact form)");
    }
    n = static_cast<std::int32_t>(q);
  } else {
    const double v = k.f64[row];
    const double q = std::nearbyint((v - key.compactBase.f) / key.compactStep.f);
    bool onGrid = q >= std::numeric_limits<std::int32_t>::min() &&
                  q <= std::numeric_limits<std::int32_t>::max();
    if (onGrid) {
      const double back =
          decodeCompactFloat64(static_cast<std::int32_t>(q), key.compactBase.f,
                               key.compactStep.f);
      onGrid = back == v;
    }
    if (!onGrid) {
      return bad("key '" + key.name + "' value is not base + n * step for an int32 n "
                 "(the declared compact form)");
    }
    n = static_cast<std::int32_t>(q);
  }
  constexpr std::int32_t kF32Exact = 1 << 24;
  if (n > kF32Exact || n < -kF32Exact) {
    return bad("key '" + key.name + "' step count " + std::to_string(n) +
               " is not exact in an f32 column (|n| <= 2^24)");
  }
  out = static_cast<float>(n);
  return {};
}

// ENC-1890 — the per-key extent of decoded records. The values are the decoded
// ones (KeyedColumns holds base + n * step for a COMPACT key), so the form on
// the wire never shows; nothing here knows what any key means.
void foldKeyExtents(const StreamSchema& schema, const KeyedColumns& c,
                    std::vector<KeyRange>& io) {
  if (c.count == 0) return;
  if (io.empty()) {
    io.resize(schema.keys.size());
    for (std::size_t k = 0; k < schema.keys.size(); ++k) {
      KeyRange& r = io[k];
      r.key = static_cast<int>(k);
      r.name = schema.keys[k].name;
      r.dtype = schema.keys[k].dtype;
      if (r.dtype == StreamKey::Dtype::Int64)
        r.lo.i = r.hi.i = c.keys[k].i64[0];
      else
        r.lo.f = r.hi.f = c.keys[k].f64[0] == 0.0 ? 0.0 : c.keys[k].f64[0];
    }
  }
  for (std::size_t k = 0; k < io.size() && k < c.keys.size(); ++k) {
    KeyRange& r = io[k];
    if (r.dtype == StreamKey::Dtype::Int64) {
      for (std::size_t i = 0; i < c.count; ++i) {
        const std::int64_t v = c.keys[k].i64[i];
        if (v < r.lo.i) r.lo.i = v;
        if (v > r.hi.i) r.hi.i = v;
      }
    } else {
      for (std::size_t i = 0; i < c.count; ++i) {
        const double v = c.keys[k].f64[i] == 0.0 ? 0.0 : c.keys[k].f64[i];  // -0.0 is 0.0
        if (v < r.lo.f) r.lo.f = v;
        if (v > r.hi.f) r.hi.f = v;
      }
    }
  }
}

}  // namespace dc
