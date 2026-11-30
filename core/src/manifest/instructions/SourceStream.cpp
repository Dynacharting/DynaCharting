// ENC-1695 — `source.stream@1` (category data): a data source bound to a LOGICAL
// STREAM by name (manifest-view-plan SPEC D2, D3, D9).
//
// The manifest names the stream and the fields it uses — never a bufferId, a krn
// request id or a byte offset. The binding from that name to a binary channel is
// the stream's StreamSchema (StreamSchema.hpp), registered on the host with
// registerStreamSchema; ingestFrame then de-interleaves each record
// [x][f0][f1]... into this source's columns (ManifestSceneBinding). So this unit is
// data-free like every other: it declares the table, and the schema check happens
// where both the manifest and the schema are known (the host binding).
//
// COLUMNS. `x` (the record's x lane: the bucket's bar ordinal, f32 on the wire)
// and then one f32 column per entry of `fields`, named as the stream names it. A
// mark binds them by those names (`"field":"o"`). "x" is reserved, as it is in the
// schema, so it is not listed in `fields`.
//
// D14 — WHICH OF kind / from / role THIS UNIT INTERPRETS:
//   * kind — INTERPRETED, as a check: when given, the bound schema's `kind` must
//     equal it, or the binding fails naming both. A default manifest keyed by data
//     type (D4) can therefore refuse data of another type instead of drawing it.
//   * from — NOT a param here. A column is named by the stream field it reads, so
//     the schema already is the column-to-field binding; a rename layer would be a
//     second name for the same lane. source.columns@1 keeps its (uninterpreted)
//     `from`, unchanged.
//   * role — NOT a param here. Column semantics such as `time` belong to the
//     ticket that consumes them (axes, ENC-1696). source.columns@1 keeps its
//     (uninterpreted) `role`, unchanged.
// Adding either later is an additive param on this unit, not a new major.
//
// ENC-1721 (SPEC D13) — `consume`, REQUIRED with no default (D5 style): how
// repeated records for one bucket (equal x) are consumed. `append` keeps every
// record (ENC-1695's behaviour); `latestPerBucket` rewrites the held row in
// place, last write wins. The rewrite itself is the host binding's
// (ManifestSceneBinding::ingestFrame); LIMITATIONS.md DC-L-1721.
#include "Builtins.hpp"

#include <unordered_set>

namespace dc {
namespace detail {

namespace {

std::vector<ParamSpec> params() {
  ParamSpec kind = ParamSpec::of(
      "kind", kParamString,
      "Optional. The data type the stream must be (the schema's `kind`, e.g. "
      "`ohlc-bars`); a schema of another kind does not bind.");
  kind.nonEmpty = true;  // "" would silently mean "no check"
  return {
      ParamSpec::of("id", kParamString, "The source id marks and scales refer to.")
          .reqId(),
      ParamSpec::of("stream", kParamString,
                    "The logical stream name, as the stream schema's `name` carries "
                    "it (e.g. `bars`). Never a buffer id or a request id.")
          .reqId(),
      ParamSpec::of("fields", kParamArray,
                    "The stream fields this source uses, by name (e.g. `[\"o\",\"h\","
                    "\"l\",\"c\"]`). Each becomes an f32 column of that name; the "
                    "record's x lane is always the column `x`, so `x` is not listed. "
                    "Every field must be one the bound schema carries.")
          .req()
          .arrayOf(ParamSpec::of("field", kParamString, "A stream field name.").reqId()),
      kind,
      // ENC-1721 (SPEC D13): required, no default (D5 style).
      ParamSpec::of("consume", kParamString,
                    "Required, no default. How repeated records for one bucket "
                    "(equal x) are consumed: `latestPerBucket` rewrites the held "
                    "row IN PLACE, last write wins (one bar per bucket; also "
                    "absorbs a replay that overlaps received buckets); `append` "
                    "keeps every record as a new row.")
          .req()
          .oneOf({"latestPerBucket", "append"}),
  };
}

ManifestResult apply(const InstructionNode& node, ManifestModel& m) {
  const auto& v = node.json;
  ManifestModel::Source decl;
  decl.id = v["id"].GetString();
  decl.stream = v["stream"].GetString();
  auto k = v.FindMember("kind");
  if (k != v.MemberEnd()) decl.streamKind = k->value.GetString();
  decl.consume = std::string(v["consume"].GetString()) == "latestPerBucket"
                     ? ManifestModel::Source::Consume::LatestPerBucket
                     : ManifestModel::Source::Consume::Append;

  const auto& fields = v["fields"];
  if (fields.Empty()) {
    return {ManifestStatus::MissingSection,
            node.where + ": 'fields' is empty (name the stream fields this source uses)"};
  }
  std::unordered_set<std::string> seen;
  for (const auto& f : fields.GetArray()) {
    const std::string name = f.GetString();
    if (name == "x") {
      return {ManifestStatus::BadParam,
              node.where + ": field 'x' is reserved: it names the record's x lane, "
                           "which is always the column 'x' (do not list it)"};
    }
    if (!seen.insert(name).second) {
      return {ManifestStatus::DuplicateId,
              node.where + ": field '" + name + "' is listed twice"};
    }
    decl.streamFields.push_back(name);
  }

  decl.tableId = m.nextTableId++;
  m.tables.defineTable(decl.tableId, decl.id);
  // Buffer ids are allocated off the table id exactly as source.columns@1 does.
  // They are the binding's private column stores, NOT the stream's bufferId.
  Id colBuf = static_cast<Id>(decl.tableId) * 1000 + 1;
  auto addColumn = [&](const std::string& name) {
    ManifestModel::Column col;
    col.name = name;
    col.dtype = DType::F32;
    col.bufferId = colBuf++;
    m.tables.addColumn(decl.tableId, col.name, col.dtype, col.bufferId);
    decl.columnByName[col.name] = decl.columns.size();
    decl.columns.push_back(col);
  };
  addColumn("x");
  for (const auto& f : decl.streamFields) addColumn(f);
  m.addSource(std::move(decl));
  return {};
}

}  // namespace

void registerSourceStreamV1(InstructionRegistry& r) {
  InstructionDef d;
  d.name = "source.stream";
  d.major = 1;
  d.category = InstructionCategory::Data;
  d.params = params();
  d.doc =
      "A data source bound to a logical stream by name. The host binds the name to "
      "a binary channel through the stream's schema (registerStreamSchema), and "
      "de-interleaves each record [x][field...] into this source's columns "
      "(ingestFrame): `x`, the record's x lane, then one f32 column per listed "
      "field. Every listed field must be one the schema carries, and `kind`, when "
      "given, must equal the schema's; a mismatch fails naming the field or kind. "
      "Frames on a buffer id no schema names are counted and dropped. `consume` "
      "(required, no default) declares how repeated records for one bucket are "
      "consumed: `latestPerBucket` keys rows by `x` and rewrites a held bucket's "
      "row in place (last write wins), so a stream that re-emits a bucket as it "
      "updates draws one bar holding the latest values; `append` keeps every "
      "record as its own row.";
  d.example = R"JSON({"version":"dc-manifest/1","id":"ex-source-stream",
"data":{"sources":[{"id":"bars","type":"stream","stream":"bars",
  "fields":["o","h","l","c"],"consume":"latestPerBucket"}]},
"scales":[{"id":"sx","type":"linear","domainFrom":{"data":"bars","field":"x"},"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"candles","type":"candle","from":"bars","pipeline":"instancedCandle@1",
  "encoding":{"x":{"scale":"sx","field":"x"},
    "yOpen":{"scale":"sy","field":"o"},"yClose":{"scale":"sy","field":"c"},
    "yHigh":{"scale":"sy","field":"h"},"yLow":{"scale":"sy","field":"l"},
    "width":{"value":0.4}}}],
"fit":[{"type":"fit.lifetime@1","scale":"sy"}]})JSON";
  d.apply = apply;
  mustAdd(r, std::move(d));
}

}  // namespace detail
}  // namespace dc
