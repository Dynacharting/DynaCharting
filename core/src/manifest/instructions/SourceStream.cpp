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
//
// ENC-1784 (chart-fill SPEC D-g, D-h, D-k, D-m) — `keys`, for a stream in the
// KEYED record layout. Naming keys makes the source keyed: its columns are the
// listed keys, then the listed fields, every one f32, and there is no `x`. Rows
// are one per key tuple (all the schema's keys, exact), kept sorted by tuple,
// and a record replaces a held row only when its watermark is HIGHER — never by
// arrival order, and an equal watermark leaves the held value. So `consume` must
// be `latestPerBucket` (one value per key); `append` is refused. `keyForm` states
// the manifest's preference between the forms the schema declares for a key:
// `compact` puts the exact step count n (value = base + n * step) in the column,
// `full` the value itself; absent, the form the records carry. The binding
// refuses a preference the schema does not offer (the manifest never invents an
// encoding, D-m). LIMITATIONS.md DC-L-1784.
//
// ENC-1895 (Nick, 2026-12-02 call; amends D-m) — the one exception: the view
// manifest DECLARES a compact base for a gridded key whose schema offers no
// compact form, `keyForm: {"time": {"form": "compact", "base": <value>}}`. The
// step is the schema's grid; the records still carry the full value. krn's
// manifest says how to compute, not what to show, so the base is the view's.
// LIMITATIONS.md DC-L-1895.
#include "Builtins.hpp"

#include <algorithm>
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
      // ENC-1784 (SPEC D-k, D-m): keys of a KEYED stream, and the form preference.
      ParamSpec::of("keys", kParamArray,
                    "Only for a stream in the KEYED record layout, and then required "
                    "(non-empty). The stream keys this source uses as columns, by name "
                    "(e.g. `[\"time\",\"price\"]`); each becomes an f32 column of that "
                    "name, before the fields, and there is no `x` column. Rows are one "
                    "per key tuple; a record replaces a held row only when its "
                    "watermark is higher (arrival order never decides; an equal "
                    "watermark keeps the held value). Requires `consume` "
                    "`latestPerBucket`.")
          .arrayOf(ParamSpec::of("key", kParamString, "A stream key name.").reqId()),
      ParamSpec::of("keyForm", kParamObject,
                    "Optional. Per listed key, the form its column holds, among those "
                    "the stream schema declares: `compact` is the exact step count n "
                    "(value = base + n * step, like a bar number), `full` the value "
                    "(the event-time key's as exact grid steps from the first value "
                    "the stream delivers; any other key's narrowed to f32). Absent: "
                    "the form the records carry. For an ORDERED key whose schema "
                    "offers no compact form but declares a grid, the view declares "
                    "one: `{\"form\":\"compact\",\"base\":<value>}` holds n = (value - "
                    "base) / grid, with the schema's grid as the step; the records "
                    "still carry the full value, and region requests stay in the "
                    "key's own units. Refused when the schema offers its own compact "
                    "form or no grid.")
          .map(ParamSpec::of("form", kParamString | kParamObject,
                             "`full` or `compact`, or a declared compact form.")
                   .oneOf({"full", "compact"})
                   .record({
                       ParamSpec::of("form", kParamString, "`compact`.")
                           .req()
                           .oneOf({"compact"}),
                       ParamSpec::of("base", kParamNumber | kParamString,
                                     "Step 0's value, in the key's own units: an INT64 "
                                     "key's as an integer literal or a decimal string "
                                     "(both exact), a FLOAT64 key's as a number.")
                           .req(),
                   })),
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

  // ENC-1784: a keyed source.
  auto ks = v.FindMember("keys");
  if (ks != v.MemberEnd()) {
    if (ks->value.Empty()) {
      return {ManifestStatus::MissingSection,
              node.where + ": 'keys' is empty (name the stream keys this source uses, "
                           "or omit it for a stream in the [x][fields] layout)"};
    }
    for (const auto& kv : ks->value.GetArray()) {
      const std::string name = kv.GetString();
      if (name == "x") {
        return {ManifestStatus::BadParam,
                node.where + ": key 'x' is reserved (a KEYED stream has no x lane)"};
      }
      if (!seen.insert(name).second) {
        return {ManifestStatus::DuplicateId,
                node.where + ": '" + name + "' is listed twice (keys and fields share "
                             "the source's column names)"};
      }
      decl.streamKeys.push_back(name);
    }
    if (decl.consume != ManifestModel::Source::Consume::LatestPerBucket) {
      return {ManifestStatus::BadParam,
              node.where + ": a keyed source holds one value per key (the higher "
                           "watermark wins), so 'consume' must be 'latestPerBucket'; "
                           "'append' would keep every record"};
    }
  }
  auto kf = v.FindMember("keyForm");
  if (kf != v.MemberEnd()) {
    for (const auto& e : kf->value.GetObject()) {
      const std::string name = e.name.GetString();
      if (std::find(decl.streamKeys.begin(), decl.streamKeys.end(), name) ==
          decl.streamKeys.end()) {
        return {ManifestStatus::BadParam,
                node.where + ": keyForm names '" + name + "', which is not one of 'keys'"};
      }
      if (e.value.IsObject()) {
        // ENC-1895: a declared compact form ({form: compact, base}). The base is
        // held as written; the binding reads it in the key's dtype.
        decl.keyForm[name] = ManifestModel::Source::KeyForm::Compact;
        const auto& b = e.value["base"];
        ManifestModel::Source::DeclaredBase db;
        db.isText = b.IsString();
        db.isInt = !db.isText && b.IsInt64();  // an integer literal, held exactly
        if (db.isText) {
          db.text = b.GetString();
        } else {
          db.num = b.GetDouble();
          if (db.isInt) db.i = b.GetInt64();
        }
        decl.keyBase[name] = std::move(db);
        continue;
      }
      decl.keyForm[name] = std::string(e.value.GetString()) == "compact"
                               ? ManifestModel::Source::KeyForm::Compact
                               : ManifestModel::Source::KeyForm::Full;
    }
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
  if (decl.keyed()) {
    for (const auto& k : decl.streamKeys) addColumn(k);  // ENC-1784: no x lane
  } else {
    addColumn("x");
  }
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
      "record as its own row. A stream in the KEYED record layout is bound with "
      "`keys` (the key columns, before the fields; no `x`): one row per key tuple, "
      "sorted by it, and a record replaces a held row only when its watermark is "
      "higher, never by arrival order (`consume` must be `latestPerBucket`). "
      "`keyForm` picks, per key, the exact step count (`compact`) or the value "
      "(`full`) among the forms the schema declares; for an ordered key whose "
      "schema offers no compact form but a grid, `{\"form\":\"compact\",\"base\":"
      "<value>}` declares one (step = the grid; records still arrive full).";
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
