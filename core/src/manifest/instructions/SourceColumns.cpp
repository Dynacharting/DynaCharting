// ENC-1691 — `source.columns@1` (category data): the v0 data source, ported from
// Manifest::parseData. Declares one TableStore table of typed columns; each column
// gets a buffer id the caller's ingest feed appends bytes to.
//
// Deliberately NOT named `source.stream@1`: that name is reserved for the D9
// logical-stream unit (ENC-1695), which binds by a stream schema's bufferId. This
// unit is the v0 shape, whose `kind` is a free label and whose buffers are
// allocated densely off the table id.
#include "Builtins.hpp"

namespace dc {
namespace detail {

namespace {

ParamSpec columnSpec() {
  return ParamSpec::of("column", kParamObject,
                       "One typed column: { dtype, from?, role? }.")
      .record({
          ParamSpec::of("dtype", kParamString,
                        "Column dtype. Optional; f32 when omitted.")
              .oneOf({"f32", "i32", "cat", "timestamp", "list"},
                     ManifestStatus::UnknownDType),
          ParamSpec::of("from", kParamString,
                        "Where the column is pivoted from, e.g. `rowKey` or "
                        "`field:close`. Documentation for the ingest side; the "
                        "engine does not interpret it."),
          ParamSpec::of("role", kParamString,
                        "A free label (e.g. `time`). Not interpreted."),
      });
}

std::vector<ParamSpec> params() {
  return {
      ParamSpec::of("id", kParamString, "The source id marks and scales refer to.")
          .reqId(),
      ParamSpec::of("kind", kParamString,
                    "A free label describing the source (v0 manifests say "
                    "`stream`). Not interpreted."),
      ParamSpec::of("stream", kParamObject,
                    "The §6.2 stream block: { rowKey?, columns }.")
          .record({
              ParamSpec::of("rowKey", kParamString,
                            "The column rows are keyed by; must be declared."),
              ParamSpec::of("columns", kParamObject, "Column name -> column.")
                  .req()
                  .map(columnSpec()),
          }),
      ParamSpec::of("columns", kParamObject,
                    "Column name -> column (the flat form; use this or "
                    "`stream.columns`, not both).")
          .map(columnSpec()),
  };
}

ManifestResult apply(const InstructionNode& node, ManifestModel& m) {
  const auto& v = node.json;
  ManifestModel::Source decl;
  decl.id = v["id"].GetString();

  const rapidjson::Value* columns = nullptr;
  auto st = v.FindMember("stream");
  const bool hasStream = st != v.MemberEnd();
  if (hasStream) {
    columns = &st->value["columns"];
    auto rk = st->value.FindMember("rowKey");
    if (rk != st->value.MemberEnd()) decl.rowKeyColumn = rk->value.GetString();
  }
  auto flat = v.FindMember("columns");
  if (flat != v.MemberEnd()) {
    if (hasStream) {
      return {ManifestStatus::BadParam,
              node.where + ": give 'columns' or 'stream.columns', not both"};
    }
    columns = &flat->value;
  }
  if (!columns) {
    return {ManifestStatus::MissingSection,
            node.where + ": missing 'columns' object"};
  }

  decl.tableId = m.nextTableId++;
  m.tables.defineTable(decl.tableId, decl.id);

  // The buffer id is allocated densely off the table id so the caller (the ingest
  // feed) appends to a known buffer.
  Id colBuf = static_cast<Id>(decl.tableId) * 1000 + 1;
  for (auto it = columns->MemberBegin(); it != columns->MemberEnd(); ++it) {
    ManifestModel::Column col;
    col.name = it->name.GetString();
    auto dt = it->value.FindMember("dtype");
    const std::string dtStr =
        dt != it->value.MemberEnd() ? dt->value.GetString() : "f32";
    auto parsed = parseDType(dtStr);
    if (!parsed) {  // unreachable while the schema's allowed list matches parseDType
      return {ManifestStatus::UnknownDType,
              node.where + ": column '" + col.name + "': unknown dtype '" + dtStr +
                  "'"};
    }
    col.dtype = *parsed;
    col.bufferId = colBuf++;
    m.tables.addColumn(decl.tableId, col.name, col.dtype, col.bufferId);
    decl.columnByName[col.name] = decl.columns.size();
    decl.columns.push_back(col);
  }

  if (decl.columns.empty()) {
    return {ManifestStatus::MissingSection, node.where + ": declares no columns"};
  }
  if (!decl.rowKeyColumn.empty() && !decl.columnByName.count(decl.rowKeyColumn)) {
    return {ManifestStatus::DanglingRef,
            node.where + ": rowKey '" + decl.rowKeyColumn +
                "' is not a declared column"};
  }
  m.addSource(std::move(decl));
  return {};
}

}  // namespace

void registerSourceColumnsV1(InstructionRegistry& r) {
  InstructionDef d;
  d.name = "source.columns";
  d.major = 1;
  d.category = InstructionCategory::Data;
  d.params = params();
  d.doc =
      "A data source declared as a table of typed columns (the v0 source). Each "
      "column is backed by its own buffer; the ingest feed appends that column's "
      "bytes to it. The source's id is what marks (`from`) and scales "
      "(`domainFrom.data`) refer to.";
  d.example = R"JSON({"version":"dc-manifest/1","id":"ex-source-columns",
"data":{"sources":[{"id":"d","type":"columns",
  "columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"scales":[{"id":"s","type":"linear","domain":[0,1],"range":"width"}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"field":"x"},"y":{"field":"y"}}}]})JSON";
  d.apply = apply;
  mustAdd(r, std::move(d));
}

}  // namespace detail
}  // namespace dc
