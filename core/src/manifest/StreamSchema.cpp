// ENC-1695 — StreamSchema protojson parsing. See StreamSchema.hpp.
#include "dc/manifest/StreamSchema.hpp"

#include "dc/manifest/Instruction.hpp"  // checkNoDuplicateKeys

#include <rapidjson/document.h>
#include <rapidjson/error/en.h>

#include <cerrno>
#include <cstdlib>
#include <limits>
#include <unordered_set>

namespace dc {

namespace {

constexpr const char* kWhere = "registerStreamSchema";

ManifestResult bad(const std::string& msg) {
  return ManifestResult{ManifestStatus::BadParam, std::string(kWhere) + ": " + msg};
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
                            std::initializer_list<std::pair<const char*, const char*>> keys) {
  for (auto it = obj.MemberBegin(); it != obj.MemberEnd(); ++it) {
    const std::string k = it->name.GetString();
    bool known = false;
    for (const auto& [camel, proto] : keys)
      if (k == camel || k == proto) known = true;
    if (!known) return bad(at + "unknown field '" + k + "' (not in dataplane.v1 StreamSchema)");
  }
  for (const auto& [camel, proto] : keys) {
    if (std::string(camel) != proto && obj.HasMember(camel) && obj.HasMember(proto))
      return bad(at + "field '" + camel + "' given twice (as '" + camel + "' and '" + proto + "')");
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

}  // namespace

int StreamSchema::laneOf(const std::string& field) const {
  for (std::size_t i = 0; i < fields.size(); ++i)
    if (fields[i] == field) return static_cast<int>(i) + 1;
  return -1;
}

bool StreamSchema::operator==(const StreamSchema& o) const {
  return name == o.name && kind == o.kind && fields == o.fields &&
         hasTimeBasis == o.hasTimeBasis && baseMs == o.baseMs && periodMs == o.periodMs &&
         epochKnown == o.epochKnown && hasRetention == o.hasRetention &&
         retentionRecords == o.retentionRecords && live == o.live && bufferId == o.bufferId;
}

ManifestResult parseStreamSchema(const std::string& json, StreamSchema& out) {
  out = StreamSchema{};
  rapidjson::Document doc;
  doc.Parse(json.c_str(), json.size());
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
                             {"bufferId", "buffer_id"}});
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
  return {};
}

}  // namespace dc
