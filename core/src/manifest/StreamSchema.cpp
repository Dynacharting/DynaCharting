// ENC-1695 — StreamSchema protojson parsing. See StreamSchema.hpp.
#include "dc/manifest/StreamSchema.hpp"

#include "dc/manifest/Instruction.hpp"  // checkNoDuplicateKeys

#include <rapidjson/document.h>
#include <rapidjson/error/en.h>

#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <limits>
#include <unordered_set>

namespace dc {

namespace {

constexpr const char* kWhere = "registerStreamSchema";

ManifestResult bad(const std::string& msg, const char* where = kWhere) {
  return ManifestResult{ManifestStatus::BadParam, std::string(where) + ": " + msg};
}

// protojson accepts the lowerCamelCase json_name and the original proto name.
// Returns the member's value, or nullptr when it is absent or JSON null (protojson
// reads null as "unset").
const rapidjson::Value* member(const rapidjson::Value& obj, const char* camel,
                               const char* proto) {
  for (const char* k : {camel, proto}) {
    auto it = obj.FindMember(k);
    if (it != obj.MemberEnd() && !it->value.IsNull()) return &it->value;
  }
  return nullptr;
}

// Every member must be one the message declares, under either spelling, and not
// given under both.
ManifestResult closedRecord(const rapidjson::Value& obj, const std::string& at,
                            std::initializer_list<std::pair<const char*, const char*>> keys,
                            const char* where = kWhere,
                            const char* message = "StreamSchema") {
  for (auto it = obj.MemberBegin(); it != obj.MemberEnd(); ++it) {
    const std::string k = it->name.GetString();
    bool known = false;
    for (const auto& [camel, proto] : keys)
      if (k == camel || k == proto) known = true;
    if (!known)
      return bad(at + "unknown field '" + k + "' (not in dataplane.v1 " + message + ")", where);
  }
  for (const auto& [camel, proto] : keys) {
    if (std::string(camel) != proto && obj.HasMember(camel) && obj.HasMember(proto))
      return bad(at + "field '" + camel + "' given twice (as '" + camel + "' and '" + proto + "')",
                 where);
  }
  return {};
}

// A protojson int64: a decimal string or an integral JSON number.
bool readInt64(const rapidjson::Value& v, std::int64_t& out) {
  if (v.IsInt64()) {
    out = v.GetInt64();
    return true;
  }
  if (v.IsString()) {
    const std::string s = v.GetString();
    // protojson's decimal form only: no leading whitespace or '+'.
    if (s.empty() || !(s[0] == '-' || (s[0] >= '0' && s[0] <= '9'))) return false;
    errno = 0;
    char* end = nullptr;
    const long long n = std::strtoll(s.c_str(), &end, 10);
    if (errno != 0 || end != s.c_str() + s.size()) return false;
    out = static_cast<std::int64_t>(n);
    return true;
  }
  return false;
}

// A protojson uint32: an integral JSON number or a decimal string, in range.
bool readUint32(const rapidjson::Value& v, std::uint32_t& out) {
  std::int64_t n = 0;
  if (v.IsUint()) {
    out = v.GetUint();
    return true;
  }
  if (v.IsString() && readInt64(v, n) && n >= 0 &&
      n <= static_cast<std::int64_t>(std::numeric_limits<std::uint32_t>::max())) {
    out = static_cast<std::uint32_t>(n);
    return true;
  }
  return false;
}

// A protojson enum: its name, or its number. Returns the number when it is one of
// `known` (name, number) — an unknown name or number is -1, never guessed.
int readEnum(const rapidjson::Value& v,
             std::initializer_list<std::pair<const char*, int>> known) {
  for (const auto& [n, num] : known) {
    if (v.IsString() && std::string(v.GetString()) == n) return num;
    if (v.IsInt() && v.GetInt() == num) return num;
  }
  return -1;
}

// RFC 8259 number: -?(0|[1-9][0-9]*)(\.[0-9]+)?([eE][+-]?[0-9]+)?
bool jsonNumber(const std::string& s) {
  std::size_t i = 0, n = s.size();
  auto digits = [&] {
    const std::size_t from = i;
    while (i < n && s[i] >= '0' && s[i] <= '9') ++i;
    return i > from;
  };
  if (i < n && s[i] == '-') ++i;
  if (i < n && s[i] == '0') ++i;
  else if (!digits()) return false;
  if (i < n && s[i] == '.') {
    ++i;
    if (!digits()) return false;
  }
  if (i < n && (s[i] == 'e' || s[i] == 'E')) {
    ++i;
    if (i < n && (s[i] == '+' || s[i] == '-')) ++i;
    if (!digits()) return false;
  }
  return i == n;
}

// A protojson double: a JSON number, or a string (a decimal, "NaN", "Infinity",
// "-Infinity"). Non-finite values are read here and refused by the caller.
bool readDouble(const rapidjson::Value& v, double& out) {
  if (v.IsNumber()) {
    out = v.GetDouble();
    return true;
  }
  if (!v.IsString()) return false;
  const std::string s = v.GetString();
  if (s == "NaN") out = std::numeric_limits<double>::quiet_NaN();
  else if (s == "Infinity") out = std::numeric_limits<double>::infinity();
  else if (s == "-Infinity") out = -std::numeric_limits<double>::infinity();
  else {
    // The JSON number grammar only (what protojson accepts in a string): strtod
    // alone would also take ".5", "1.", hex and "inf".
    if (!jsonNumber(s)) return false;
    errno = 0;
    char* end = nullptr;
    out = std::strtod(s.c_str(), &end);
    if (end != s.c_str() + s.size()) return false;
    // ERANGE on overflow (±HUGE_VAL, refused as non-finite by the caller) is an
    // error; on underflow strtod still returns the correctly rounded subnormal.
    if (errno == ERANGE && std::isinf(out)) return false;
  }
  return true;
}

// ENC-1783 — one StreamKeyScalar ({int64Value} | {float64Value}): exactly one arm,
// the one matching `dtype`, finite, and (when `positive`) > 0.
ManifestResult readScalar(const rapidjson::Value& v, StreamKey::Dtype dtype, bool positive,
                          const std::string& at, StreamKey::Scalar& out,
                          const char* where = kWhere) {
  if (!v.IsObject()) return bad(at + "must be an object { int64Value | float64Value }", where);
  if (auto r = checkNoDuplicateKeys(v, where, at); !r.ok()) return r;
  if (auto r = closedRecord(v, at,
                            {{"int64Value", "int64_value"}, {"float64Value", "float64_value"}},
                            where, "StreamKeyScalar");
      !r.ok())
    return r;
  const rapidjson::Value* i = member(v, "int64Value", "int64_value");
  const rapidjson::Value* f = member(v, "float64Value", "float64_value");
  if (i && f) return bad(at + "sets both int64Value and float64Value (a oneof)", where);
  if (dtype == StreamKey::Dtype::Int64) {
    if (!i) return bad(at + "must set int64Value (the key's dtype is INT64)", where);
    if (!readInt64(*i, out.i)) return bad(at + "'int64Value' must be an int64", where);
    if (positive && out.i <= 0) return bad(at + "must be > 0", where);
  } else {
    if (!f) return bad(at + "must set float64Value (the key's dtype is FLOAT64)", where);
    if (!readDouble(*f, out.f)) return bad(at + "'float64Value' must be a double", where);
    if (!std::isfinite(out.f)) return bad(at + "'float64Value' must be finite", where);
    if (positive && !(out.f > 0)) return bad(at + "must be > 0", where);
  }
  return {};
}

// ENC-1783 — one StreamKey, validated per treaty dataplane.v1 StreamSchema.keys
// (ENC-1758). Name uniqueness against keys and fields is the caller's.
ManifestResult readKey(const rapidjson::Value& v, const std::string& at, StreamKey& out) {
  if (!v.IsObject()) return bad(at + "must be an object");
  if (auto r = checkNoDuplicateKeys(v, kWhere, at); !r.ok()) return r;
  if (auto r = closedRecord(v, at,
                            {{"name", "name"},
                             {"dtype", "dtype"},
                             {"kind", "kind"},
                             {"grid", "grid"},
                             {"eventTime", "event_time"},
                             {"encoding", "encoding"},
                             {"labels", "labels"}});
      !r.ok())
    return r;
  const rapidjson::Value* m = member(v, "name", "name");
  if (!m || !m->IsString() || m->GetStringLength() == 0)
    return bad(at + "'name' must be a non-empty string");
  out.name = m->GetString();
  const std::string k = at + "key '" + out.name + "': ";
  if (out.name == "x")
    return bad(k + "'x' is reserved (it names the [x][fields] layout's x lane)");

  m = member(v, "dtype", "dtype");
  const int dt = m ? readEnum(*m, {{"STREAM_KEY_DTYPE_INT64", 1}, {"STREAM_KEY_DTYPE_FLOAT64", 2}})
                   : -1;
  if (dt < 0) return bad(k + "'dtype' must be STREAM_KEY_DTYPE_INT64 or _FLOAT64 (unset or unknown is invalid)");
  out.dtype = dt == 1 ? StreamKey::Dtype::Int64 : StreamKey::Dtype::Float64;

  m = member(v, "kind", "kind");
  const int kd = m ? readEnum(*m, {{"STREAM_KEY_KIND_ORDERED", 1},
                                   {"STREAM_KEY_KIND_CATEGORICAL", 2}})
                   : -1;
  if (kd < 0) return bad(k + "'kind' must be STREAM_KEY_KIND_ORDERED or _CATEGORICAL (unset or unknown is invalid)");
  out.kind = kd == 1 ? StreamKey::Kind::Ordered : StreamKey::Kind::Categorical;

  if ((m = member(v, "eventTime", "event_time"))) {
    if (!m->IsBool()) return bad(k + "'eventTime' must be a bool");
    out.eventTime = m->GetBool();
  }
  if (out.eventTime &&
      (out.kind != StreamKey::Kind::Ordered || out.dtype != StreamKey::Dtype::Int64))
    return bad(k + "an eventTime key must be ORDERED and INT64");

  const bool categorical = out.kind == StreamKey::Kind::Categorical;
  if (categorical && out.dtype != StreamKey::Dtype::Int64)
    return bad(k + "a CATEGORICAL key is INT64 (its member id)");

  if ((m = member(v, "grid", "grid"))) {
    if (categorical) return bad(k + "a CATEGORICAL key has no grid");
    if (auto r = readScalar(*m, out.dtype, true, k + "grid: ", out.grid); !r.ok()) return r;
    out.hasGrid = true;
  }

  if ((m = member(v, "labels", "labels"))) {
    if (!m->IsArray()) return bad(k + "'labels' must be an array of strings");
    if (!categorical && m->Size() != 0) return bad(k + "only a CATEGORICAL key lists labels");
    for (const auto& l : m->GetArray()) {
      if (!l.IsString()) return bad(k + "'labels' must be an array of strings");
      out.labels.push_back(l.GetString());
    }
  }

  // encoding — required (an empty object is FULL).
  m = member(v, "encoding", "encoding");
  if (!m) return bad(k + "'encoding' is absent (it is required; {} means FULL)");
  if (!m->IsObject()) return bad(k + "'encoding' must be an object");
  const std::string e = k + "encoding: ";
  if (auto r = checkNoDuplicateKeys(*m, kWhere, e); !r.ok()) return r;
  if (auto r = closedRecord(*m, e, {{"form", "form"}, {"compact", "compact"}}); !r.ok())
    return r;
  int form = 0;
  if (const rapidjson::Value* f = member(*m, "form", "form")) {
    form = readEnum(*f, {{"STREAM_KEY_ENCODING_FORM_UNSPECIFIED", 0},
                         {"STREAM_KEY_ENCODING_FORM_FULL", 1},
                         {"STREAM_KEY_ENCODING_FORM_COMPACT", 2}});
    if (form < 0) return bad(e + "'form' is not a known StreamKeyEncodingForm");
  }
  if (const rapidjson::Value* c = member(*m, "compact", "compact")) {
    const std::string ca = e + "compact: ";
    if (!c->IsObject()) return bad(ca + "must be an object");
    if (auto r = checkNoDuplicateKeys(*c, kWhere, ca); !r.ok()) return r;
    if (auto r = closedRecord(*c, ca,
                              {{"base", "base"}, {"step", "step"}, {"countDtype", "count_dtype"}});
        !r.ok())
      return r;
    const rapidjson::Value* b = member(*c, "base", "base");
    if (!b) return bad(ca + "'base' is absent (required)");
    if (auto r = readScalar(*b, out.dtype, false, ca + "base: ", out.compactBase); !r.ok())
      return r;
    const rapidjson::Value* s = member(*c, "step", "step");
    if (!s) return bad(ca + "'step' is absent (required)");
    if (auto r = readScalar(*s, out.dtype, true, ca + "step: ", out.compactStep); !r.ok())
      return r;
    const rapidjson::Value* cd = member(*c, "countDtype", "count_dtype");
    if (!cd || readEnum(*cd, {{"STREAM_KEY_COUNT_DTYPE_INT32", 1}}) != 1)
      return bad(ca + "'countDtype' must be STREAM_KEY_COUNT_DTYPE_INT32 (unset or unknown is invalid)");
    out.compactOffered = true;
  }
  if (form == 2) {
    if (!out.compactOffered) return bad(e + "form COMPACT without a compact form");
    out.compactOnWire = true;
  }
  return {};
}

}  // namespace

bool StreamKey::Scalar::operator==(const Scalar& o) const {
  return i == o.i && std::memcmp(&f, &o.f, sizeof f) == 0;
}

bool StreamKey::operator==(const StreamKey& o) const {
  return name == o.name && dtype == o.dtype && kind == o.kind && hasGrid == o.hasGrid &&
         grid == o.grid && eventTime == o.eventTime && compactOffered == o.compactOffered &&
         compactBase == o.compactBase && compactStep == o.compactStep &&
         compactOnWire == o.compactOnWire && labels == o.labels;
}

std::size_t StreamSchema::strideBytes() const {
  if (!keyed()) return (1 + fields.size()) * 4;
  std::size_t s = fields.size() * 4 + 8;  // fields, then the watermark
  for (const auto& k : keys) s += k.wireBytes();
  return s;
}

int StreamSchema::laneOf(const std::string& field) const {
  if (keyed()) return -1;
  for (std::size_t i = 0; i < fields.size(); ++i)
    if (fields[i] == field) return static_cast<int>(i) + 1;
  return -1;
}

int StreamSchema::keyIndex(const std::string& n) const {
  for (std::size_t i = 0; i < keys.size(); ++i)
    if (keys[i].name == n) return static_cast<int>(i);
  return -1;
}

namespace {
// Exact-as-possible int64 nanoseconds -> double milliseconds: the quotient is
// exact in a double for any epoch, and the sub-millisecond remainder adds at
// most one rounding. (b / 1e6 in one step would first round b to 53 bits —
// ~256 ns at today's epoch — then round again.)
double nsToMs(std::int64_t ns) {
  return static_cast<double>(ns / 1000000) + static_cast<double>(ns % 1000000) / 1e6;
}
}  // namespace

bool keyHeldFromBase(const StreamKey& k) {
  return k.eventTime && k.dtype == StreamKey::Dtype::Int64;
}

std::int64_t keyColumnUnit(const StreamKey& k) {
  return k.dtype == StreamKey::Dtype::Int64 && k.hasGrid && k.grid.i > 0 ? k.grid.i : 1;
}

std::int64_t keyColumnBase(const StreamKey& k, std::int64_t firstValue) {
  const std::int64_t unit = keyColumnUnit(k);
  std::int64_t q = firstValue / unit;
  if (firstValue % unit != 0 && firstValue < 0) --q;  // floor, not truncation
  const __int128 b = static_cast<__int128>(q) * unit;
  if (b < std::numeric_limits<std::int64_t>::min()) return firstValue;
  return static_cast<std::int64_t>(b);
}

bool streamColumnClock(const StreamSchema& s, const std::string& key, bool compact,
                       double& baseMs, double& periodMs, std::string* why,
                       std::int64_t fullBaseNs) {
  auto no = [why](std::string m) {
    if (why) *why = std::move(m);
    return false;
  };
  if (key.empty()) {
    if (s.keyed()) return no("the stream's records are in the KEYED layout, which has no x lane");
    if (!s.hasTimeBasis) return no("the stream's schema has no timeBasis");
    baseMs = static_cast<double>(s.baseMs);
    periodMs = static_cast<double>(s.periodMs);
    return true;
  }
  const int ki = s.keyIndex(key);
  if (!s.keyed() || ki < 0) return no("the stream's schema declares no key '" + key + "'");
  const StreamKey& k = s.keys[static_cast<std::size_t>(ki)];
  if (!k.eventTime || k.dtype != StreamKey::Dtype::Int64) {
    return no("key '" + key + "' is not the schema's event-time key, so it declares no clock "
              "(only the eventTime key is time: int64 nanoseconds of event time)");
  }
  if (compact && !k.compactOffered) {
    return no("key '" + key + "' declares no compact form, so its column cannot hold a step "
              "count");
  }
  if (compact) {
    baseMs = nsToMs(k.compactBase.i);
    periodMs = nsToMs(k.compactStep.i);
  } else {
    // ENC-1838: the column holds (v - fullBaseNs) / unit (keyHeldFromBase).
    baseMs = nsToMs(fullBaseNs);
    periodMs = nsToMs(keyColumnUnit(k));
  }
  return true;
}

bool StreamSchema::operator==(const StreamSchema& o) const {
  return name == o.name && kind == o.kind && fields == o.fields &&
         hasTimeBasis == o.hasTimeBasis && baseMs == o.baseMs && periodMs == o.periodMs &&
         epochKnown == o.epochKnown && hasRetention == o.hasRetention &&
         retentionRecords == o.retentionRecords && live == o.live && bufferId == o.bufferId &&
         layout == o.layout && keys == o.keys;
}

ManifestResult parseStreamSchema(const std::string& json, StreamSchema& out) {
  out = StreamSchema{};
  rapidjson::Document doc;
  // Full precision: a key's float64 grid / compact base / step must parse to the
  // exact double the producer marshalled, or a COMPACT key decodes to a different
  // value here than everywhere else (treaty: "THE DECODE IS EXACT"). rapidjson's
  // default path is off by a few ULP for long significands (ENC-1783 review).
  doc.Parse<rapidjson::kParseFullPrecisionFlag>(json.c_str(), json.size());
  if (doc.HasParseError()) {
    return ManifestResult{ManifestStatus::BadJson,
                          std::string(kWhere) + ": not JSON: " +
                              rapidjson::GetParseError_En(doc.GetParseError()) +
                              " at offset " + std::to_string(doc.GetErrorOffset())};
  }
  if (!doc.IsObject()) {
    return ManifestResult{ManifestStatus::BadJson,
                          std::string(kWhere) + ": a StreamSchema is a JSON object"};
  }
  if (auto r = checkNoDuplicateKeys(doc, kWhere); !r.ok()) return r;
  if (doc.HasMember("type") && doc.HasMember("schema")) {
    return bad("pass the frame's `schema` object, not the whole "
               "{\"type\":\"stream-schema\",\"schema\":…} frame");
  }
  if (auto r = closedRecord(doc, "",
                            {{"name", "name"},
                             {"kind", "kind"},
                             {"fields", "fields"},
                             {"timeBasis", "time_basis"},
                             {"retentionRecords", "retention_records"},
                             {"live", "live"},
                             {"bufferId", "buffer_id"},
                             {"keys", "keys"},
                             {"recordLayout", "record_layout"}});
      !r.ok())
    return r;

  // name — required: it is what a manifest's source.stream@1 binds to.
  const rapidjson::Value* v = member(doc, "name", "name");
  if (!v || !v->IsString() || v->GetStringLength() == 0)
    return bad("'name' (the logical stream name) must be a non-empty string");
  out.name = v->GetString();

  if ((v = member(doc, "kind", "kind"))) {
    if (!v->IsString()) return bad("'kind' must be a string");
    out.kind = v->GetString();
  }

  // bufferId — required and never 0 (protojson omits a zero, so 0 and "forgot
  // it" are indistinguishable; the proto rules both out).
  v = member(doc, "bufferId", "buffer_id");
  if (!v) return bad("stream '" + out.name + "': 'bufferId' is absent (it is never 0)");
  if (!readUint32(*v, out.bufferId))
    return bad("stream '" + out.name + "': 'bufferId' must be a uint32");
  if (out.bufferId == 0) return bad("stream '" + out.name + "': 'bufferId' is 0 (it is never 0)");

  // fields — the lanes after x, in lane order. May be empty (an x-only stream).
  if ((v = member(doc, "fields", "fields"))) {
    if (!v->IsArray()) return bad("stream '" + out.name + "': 'fields' must be an array");
    std::unordered_set<std::string> seen;
    for (rapidjson::SizeType i = 0; i < v->Size(); ++i) {
      const rapidjson::Value& f = (*v)[i];
      const std::string at = "stream '" + out.name + "' fields[" + std::to_string(i) + "]: ";
      if (!f.IsObject()) return bad(at + "must be an object { name, dtype }");
      // checkNoDuplicateKeys does not descend: a repeated key here would be read
      // first-wins and the second silently ignored.
      if (auto r = checkNoDuplicateKeys(f, kWhere, "fields[" + std::to_string(i) + "].");
          !r.ok())
        return r;
      if (auto r = closedRecord(f, at, {{"name", "name"}, {"dtype", "dtype"}}); !r.ok())
        return r;
      const rapidjson::Value* fn = member(f, "name", "name");
      if (!fn || !fn->IsString() || fn->GetStringLength() == 0)
        return bad(at + "'name' must be a non-empty string");
      const std::string name = fn->GetString();
      if (name == "x")
        return bad(at + "'x' is reserved (it names the record's own x lane)");
      if (!seen.insert(name).second) return bad(at + "field '" + name + "' is declared twice");
      const rapidjson::Value* dt = member(f, "dtype", "dtype");
      const bool f32 = dt && ((dt->IsString() && std::string(dt->GetString()) ==
                                                     "STREAM_FIELD_DTYPE_FLOAT32") ||
                              (dt->IsInt() && dt->GetInt() == 1));
      if (!f32) {
        return bad(at + "field '" + name +
                   "' has no supported dtype (only STREAM_FIELD_DTYPE_FLOAT32; "
                   "UNSPECIFIED is never read as float32)");
      }
      out.fields.push_back(name);
    }
  }

  if ((v = member(doc, "timeBasis", "time_basis"))) {
    const std::string at = "stream '" + out.name + "' timeBasis: ";
    if (!v->IsObject()) return bad(at + "must be an object");
    if (auto r = checkNoDuplicateKeys(*v, kWhere, "timeBasis."); !r.ok()) return r;
    if (auto r = closedRecord(*v, at,
                              {{"baseMs", "base_ms"},
                               {"periodMs", "period_ms"},
                               {"epochKnown", "epoch_known"}});
        !r.ok())
      return r;
    out.hasTimeBasis = true;
    const rapidjson::Value* b = member(*v, "baseMs", "base_ms");
    if (b && !readInt64(*b, out.baseMs)) return bad(at + "'baseMs' must be an int64");
    const rapidjson::Value* p = member(*v, "periodMs", "period_ms");
    if (p && !readInt64(*p, out.periodMs)) return bad(at + "'periodMs' must be an int64");
    if (out.periodMs <= 0)
      return bad(at + "'periodMs' must be > 0 (a stream with no bar period omits the basis)");
    const rapidjson::Value* e = member(*v, "epochKnown", "epoch_known");
    if (e) {
      if (!e->IsBool()) return bad(at + "'epochKnown' must be a bool");
      out.epochKnown = e->GetBool();
    }
  }

  if ((v = member(doc, "retentionRecords", "retention_records"))) {
    if (!readUint32(*v, out.retentionRecords))
      return bad("stream '" + out.name + "': 'retentionRecords' must be a uint32");
    out.hasRetention = true;
  }
  if ((v = member(doc, "live", "live"))) {
    if (!v->IsBool()) return bad("stream '" + out.name + "': 'live' must be a bool");
    out.live = v->GetBool();
  }

  // ENC-1783 — record layout + keys (treaty ENC-1758). A layout this consumer
  // does not know is refused rather than guessed at.
  if ((v = member(doc, "recordLayout", "record_layout"))) {
    const int l = readEnum(*v, {{"STREAM_RECORD_LAYOUT_UNSPECIFIED", 0},
                                {"STREAM_RECORD_LAYOUT_KEYED", 1}});
    if (l < 0)
      return bad("stream '" + out.name + "': 'recordLayout' is not a known StreamRecordLayout");
    out.layout = l == 1 ? StreamRecordLayout::Keyed : StreamRecordLayout::XFields;
  }
  if ((v = member(doc, "keys", "keys"))) {
    if (!v->IsArray()) return bad("stream '" + out.name + "': 'keys' must be an array");
    std::unordered_set<std::string> taken(out.fields.begin(), out.fields.end());
    int eventTime = 0;
    for (rapidjson::SizeType i = 0; i < v->Size(); ++i) {
      const std::string at = "stream '" + out.name + "' keys[" + std::to_string(i) + "]: ";
      StreamKey key;
      if (auto r = readKey((*v)[i], at, key); !r.ok()) return r;
      if (!taken.insert(key.name).second)
        return bad(at + "key '" + key.name + "' repeats a key or field name");
      if (key.eventTime) ++eventTime;
      out.keys.push_back(std::move(key));
    }
    if (eventTime > 1) {
      return bad("stream '" + out.name + "': " + std::to_string(eventTime) +
                 " keys set eventTime; at most one may (a region selects history by ONE "
                 "event-time range)");
    }
  }
  if (out.keyed()) {
    if (out.keys.empty())
      return bad("stream '" + out.name + "': the KEYED layout needs a non-empty 'keys'");
    if (out.hasTimeBasis)
      return bad("stream '" + out.name +
                 "': the KEYED layout has no x lane, so 'timeBasis' does not apply (omit it)");
  } else if (!out.keys.empty()) {
    return bad("stream '" + out.name +
               "': 'keys' is set but 'recordLayout' is not STREAM_RECORD_LAYOUT_KEYED");
  }
  return {};
}

// ENC-1785 — treaty dataplane.v1 KeyRange[] (protojson), validated against the
// stream's keys exactly as KeyRange states a request is malformed.
ManifestResult parseKeyRanges(const std::string& json, const StreamSchema& schema,
                              std::vector<KeyRange>& out) {
  constexpr const char* kAt = "ranges";
  out.clear();
  rapidjson::Document doc;
  doc.Parse<rapidjson::kParseFullPrecisionFlag>(json.c_str(), json.size());  // %.17g bounds read back exactly
  if (doc.HasParseError()) {
    return bad(std::string("not JSON: ") + rapidjson::GetParseError_En(doc.GetParseError()) +
                   " at offset " + std::to_string(doc.GetErrorOffset()),
               kAt);
  }
  if (!doc.IsArray()) return bad("must be an array of dataplane.v1 KeyRange", kAt);
  if (!schema.keyed()) {
    return bad("stream '" + schema.name +
                   "' is in the [x][fields] layout, which has no keys to range over",
               kAt);
  }
  std::vector<bool> named(schema.keys.size(), false);
  for (rapidjson::SizeType i = 0; i < doc.Size(); ++i) {
    const std::string at = "ranges[" + std::to_string(i) + "]: ";
    const rapidjson::Value& v = doc[i];
    if (!v.IsObject()) return bad(at + "must be an object {key, lo, hi}", kAt);
    if (auto r = checkNoDuplicateKeys(v, kAt, at); !r.ok()) return r;
    if (auto r = closedRecord(v, at, {{"key", "key"}, {"lo", "lo"}, {"hi", "hi"}}, kAt,
                              "KeyRange");
        !r.ok())
      return r;
    const rapidjson::Value* k = member(v, "key", "key");
    if (!k || !k->IsString() || k->GetStringLength() == 0)
      return bad(at + "'key' must be a non-empty string", kAt);
    KeyRange kr;
    kr.name = k->GetString();
    const int ki = schema.keyIndex(kr.name);
    if (ki < 0) {
      return bad(at + "key '" + kr.name + "' is not a key of stream '" + schema.name + "'",
                 kAt);
    }
    kr.key = ki;
    const StreamKey& key = schema.keys[static_cast<std::size_t>(ki)];
    kr.dtype = key.dtype;
    if (key.kind != StreamKey::Kind::Ordered) {
      return bad(at + "key '" + kr.name +
                     "' is CATEGORICAL; only an ORDERED key is rangeable (a region always "
                     "covers every member of a categorical key)",
                 kAt);
    }
    if (named[static_cast<std::size_t>(ki)])
      return bad(at + "key '" + kr.name + "' is named twice", kAt);
    named[static_cast<std::size_t>(ki)] = true;
    const rapidjson::Value* lo = member(v, "lo", "lo");
    const rapidjson::Value* hi = member(v, "hi", "hi");
    if (!lo || !hi) return bad(at + "'lo' and 'hi' are both required", kAt);
    if (auto r = readScalar(*lo, key.dtype, false, at + "lo: ", kr.lo, kAt); !r.ok()) return r;
    if (auto r = readScalar(*hi, key.dtype, false, at + "hi: ", kr.hi, kAt); !r.ok()) return r;
    const bool inverted =
        key.dtype == StreamKey::Dtype::Int64 ? kr.lo.i > kr.hi.i : kr.lo.f > kr.hi.f;
    if (inverted) return bad(at + "lo > hi (a range is inclusive [lo, hi])", kAt);
    out.push_back(std::move(kr));
  }
  return {};
}

std::string keyRangesJson(const std::vector<KeyRange>& ranges) {
  auto scalar = [](StreamKey::Dtype d, const StreamKey::Scalar& v) {
    if (d == StreamKey::Dtype::Int64)
      return std::string(R"({"int64Value":")") + std::to_string(v.i) + "\"}";
    char buf[40];
    std::snprintf(buf, sizeof buf, "%.17g", v.f);  // exact: a host echoes it back
    return std::string(R"({"float64Value":)") + buf + "}";
  };
  std::string out = "[";
  for (const KeyRange& r : ranges) {
    const StreamKey::Dtype d = r.dtype;
    if (out.size() > 1) out += ",";
    // Key names come from a validated schema; escape the two JSON metacharacters.
    std::string name;
    for (char c : r.name) {
      if (c == '"' || c == '\\') name += '\\';
      name += c;
    }
    out += R"({"key":")" + name + R"(","lo":)" + scalar(d, r.lo) + R"(,"hi":)" +
           scalar(d, r.hi) + "}";
  }
  return out + "]";
}

}  // namespace dc
