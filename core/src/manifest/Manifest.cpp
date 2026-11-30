// ENC-605 (P1.14) — Manifest v0 front-end. See Manifest.hpp.
//
// ENC-1691: load() no longer knows any instruction. It walks the sections the
// instruction registry declares, resolves each node to a unit by `name@major`, and
// lets the unit's params schema and apply step do the rest (Instruction.hpp). The
// v0 parse that used to live here (parseData / parseCoords / parseScales /
// parseMarks) is now the units under src/manifest/instructions/.
#include "dc/manifest/Manifest.hpp"

#include "dc/manifest/Instruction.hpp"

#include <rapidjson/document.h>

#include <algorithm>
#include <cctype>
#include <unordered_set>

namespace dc {

const char* toString(ManifestStatus s) {
  switch (s) {
    case ManifestStatus::Ok: return "Ok";
    case ManifestStatus::BadJson: return "BadJson";
    case ManifestStatus::MissingSection: return "MissingSection";
    case ManifestStatus::UnknownCoords: return "UnknownCoords";
    case ManifestStatus::UnknownDType: return "UnknownDType";
    case ManifestStatus::UnknownScaleType: return "UnknownScaleType";
    case ManifestStatus::UnknownMarkType: return "UnknownMarkType";
    case ManifestStatus::UnknownPipeline: return "UnknownPipeline";
    case ManifestStatus::DuplicateId: return "DuplicateId";
    case ManifestStatus::DanglingRef: return "DanglingRef";
    case ManifestStatus::DTypeMismatch: return "DTypeMismatch";
    case ManifestStatus::EncodeRejected: return "EncodeRejected";
    case ManifestStatus::UnknownInstruction: return "UnknownInstruction";
    case ManifestStatus::UnknownMajor: return "UnknownMajor";
    case ManifestStatus::UnknownParam: return "UnknownParam";
    case ManifestStatus::BadParam: return "BadParam";
    case ManifestStatus::UnknownTopLevelKey: return "UnknownTopLevelKey";
    case ManifestStatus::UnknownVersion: return "UnknownVersion";
    case ManifestStatus::UnknownColumn: return "UnknownColumn";
    case ManifestStatus::TransformRejected: return "TransformRejected";
    case ManifestStatus::DagCycle: return "DagCycle";
    case ManifestStatus::TransformNotExecuted: return "TransformNotExecuted";
  }
  return "Unknown";
}

namespace {

ManifestResult fail(ManifestStatus s, std::string msg) {
  return ManifestResult{s, std::move(msg)};
}

}  // namespace

// ===========================================================================
// load() — dispatch every node through the registry
// ===========================================================================
ManifestResult Manifest::load(const std::string& jsonText) {
  return load(jsonText, InstructionRegistry::global());
}

ManifestResult Manifest::load(const std::string& jsonText,
                              const InstructionRegistry& registry) {
  // Reset prior state (load is idempotent).
  *this = Manifest{};

  rapidjson::Document d;
  d.Parse(jsonText.c_str());
  if (d.HasParseError() || !d.IsObject()) {
    return fail(ManifestStatus::BadJson, "manifest: invalid JSON object");
  }
  // ENC-1709: the same walk ManifestValidator runs (Instruction.hpp).
  return dispatchManifest(d, registry, model_);
}

// ===========================================================================
// build() — re-fold auto-domains + run the encode pass per mark (§6.1 #3 gate)
// ===========================================================================
ManifestResult Manifest::checkBuildable() const {
  // ENC-1709: transforms load (they are registered units, so the data-free
  // check and load agree), but build() does not run them — a transform output
  // has no bytes. Drawing from one, or auto-domaining over one, would render
  // an empty or stale frame with nothing rejected, so refuse it by name
  // instead (LIMITATIONS.md DC-L-1709).
  for (const auto& md : model_.marks) {
    const auto* s = model_.source(md.from);
    if (s && !s->producer.empty()) {
      return ManifestResult{
          ManifestStatus::TransformNotExecuted,
          "mark '" + md.id + "' draws from transform '" + s->producer +
              "', and Manifest::build does not execute transforms",
          md.id, "marks['" + md.id + "'].from"};
    }
  }
  for (const auto& sd : model_.scales) {
    if (!sd.autodomain) continue;
    for (const auto& s : model_.sources) {
      if (s.tableId == sd.domainTable && !s.producer.empty()) {
        return ManifestResult{
            ManifestStatus::TransformNotExecuted,
            "scale '" + sd.id + "' auto-domains over transform '" + s.producer +
                "', and Manifest::build does not execute transforms",
            sd.id, "scales['" + sd.id + "'].domainFrom.data"};
      }
    }
  }
  return {};
}

// Re-fold every auto-domained scale over its live column(s) (O(Δ)). The scale's
// unit supplied the refold; build() knows no scale class.
void Manifest::refoldScales(const BufferByteSource& src) {
  for (auto& sd : model_.scales) {
    if (sd.autodomain && sd.refold) sd.refold(model_.tables, src);
  }
}

Encoding Manifest::encodingOf(const ManifestModel::MarkEntry& md) const {
  Encoding enc;
  for (const auto& cd : md.channels) {
    if (cd.isConstant) {
      enc.constant(cd.channel, cd.value);
    } else {
      const Scale* sc = nullptr;
      if (!cd.scaleId.empty()) sc = model_.scaleEntry(cd.scaleId)->scale.get();
      enc.set(cd.channel, ChannelBinding::fieldScaled(cd.field, sc));
    }
  }
  if (md.color) enc.setColor(*md.color);
  if (md.colorUp) enc.setColorUp(*md.colorUp);
  if (md.colorDown) enc.setColorDown(*md.colorDown);
  return enc;
}

// ENC-1710: the mapping of every scale the mark's channels read, in channel
// order. Equal keys => every already-encoded byte of the mark is still valid.
std::vector<double> Manifest::mappingKeyOf(const ManifestModel::MarkEntry& md) const {
  std::vector<double> key;
  for (const auto& cd : md.channels) {
    if (cd.isConstant || cd.scaleId.empty()) continue;
    const auto* e = model_.scaleEntry(cd.scaleId);
    if (e && e->scale) e->scale->mappingKey(key);
  }
  return key;
}

ManifestResult Manifest::build(const BufferByteSource& src, Id firstId) {
  if (ManifestResult c = checkBuildable(); !c.ok()) return c;
  refoldScales(src);

  // Run the encode pass per mark, allocating ids densely off firstId.
  compiled_.clear();
  Id nextId = firstId;
  for (auto& md : model_.marks) {
    const Encoding enc = encodingOf(md);
    const Id geoId = nextId++;
    const Id diId = nextId++;
    const Id vbId = nextId++;

    // §6.1 #3 — the authoritative validateDrawItem-at-compile gate.
    EncodeResult res = encodePass_.compile(md.mark, enc, model_.tables, md.tableId,
                                           src, geoId, diId, vbId, nullptr,
                                           md.lineStyle);
    if (!res.ok) {
      return fail(ManifestStatus::EncodeRejected,
                  "mark '" + md.id + "' (" + md.pipeline + "): encode rejected: " +
                      std::string(toString(res.error)) + " — " + res.message);
    }
    res.drawItem.pipeline = md.pipeline;

    CompiledMark cm;
    cm.id = md.id;
    cm.mark = md.mark;
    cm.lineStyle = md.lineStyle;
    cm.pipeline = md.pipeline;
    cm.result = std::move(res);
    compiled_.push_back(std::move(cm));
  }

  return ManifestResult{};
}

// ===========================================================================
// update() — ENC-1710: build()'s output at O(Δ) per append
// ===========================================================================
ManifestResult Manifest::update(const BufferByteSource& src, CpuBufferStore& store,
                                Id firstId) {
  if (ManifestResult c = checkBuildable(); !c.ok()) return c;
  refoldScales(src);

  compiled_.clear();
  Id nextId = firstId;
  for (auto& md : model_.marks) {
    const Encoding enc = encodingOf(md);
    const Id geoId = nextId++;
    const Id diId = nextId++;
    const Id vbId = nextId++;

    std::vector<double> key = mappingKeyOf(md);
    const std::size_t rows = model_.tables.rowCount(md.tableId, src);

    // Encode only the tail when everything already in the store is still what a
    // full compile would write there. An arc's derived chord count can move the
    // stride of every packed row, so an arc always repacks (EncodePass.hpp).
    auto it = packed_.find(md.id);
    const bool incremental = it != packed_.end() &&
                             it->second.vertexBufferId == vbId &&
                             it->second.mappingKey == key &&
                             rows >= it->second.rows && md.mark != Mark::Arc;
    const std::size_t fromRow = incremental ? it->second.rows : 0;

    // A failed update leaves this mark's store bytes unknown: forget them first,
    // so whatever happens next repacks it.
    const bool hadPacked = it != packed_.end();
    if (hadPacked) packed_.erase(it);

    EncodeResult res =
        incremental
            ? encodePass_.compileInto(md.mark, enc, model_.tables, md.tableId, src,
                                      store, geoId, diId, vbId, fromRow, nullptr,
                                      md.lineStyle)
            : encodePass_.compile(md.mark, enc, model_.tables, md.tableId, src,
                                  geoId, diId, vbId, nullptr, md.lineStyle);
    if (!res.ok) {
      return fail(ManifestStatus::EncodeRejected,
                  "mark '" + md.id + "' (" + md.pipeline + "): encode rejected: " +
                      std::string(toString(res.error)) + " — " + res.message);
    }
    // A mark never packed before that still has no bytes writes nothing: the
    // store id is not ours to clear until we have put something in it (a host
    // may hold a control-path buffer there — ManifestSceneBinding refuses that
    // only for a mark about to be wired).
    const bool ownsStore = incremental || hadPacked || !res.bytes.empty();
    if (!incremental && ownsStore) {
      store.setCpuData(vbId, res.bytes.empty() ? nullptr : res.bytes.data(),
                       static_cast<std::uint32_t>(res.bytes.size()));
    }
    res.drawItem.pipeline = md.pipeline;
    // Only a mark whose bytes are in the store can append onto them next time.
    if (ownsStore) packed_[md.id] = PackState{vbId, rows, std::move(key)};

    CompiledMark cm;
    cm.id = md.id;
    cm.mark = md.mark;
    cm.lineStyle = md.lineStyle;
    cm.pipeline = md.pipeline;
    cm.result = std::move(res);
    cm.repacked = !incremental;
    cm.packedFromRow = fromRow;
    compiled_.push_back(std::move(cm));
  }

  return ManifestResult{};
}

// ===========================================================================
// accessors
// ===========================================================================
std::optional<Id> Manifest::tableId(const std::string& sourceId) const {
  const auto* s = model_.source(sourceId);
  if (!s) return std::nullopt;
  return s->tableId;
}

std::optional<Id> Manifest::columnBufferId(const std::string& sourceId,
                                           const std::string& column) const {
  const auto* s = model_.source(sourceId);
  if (!s) return std::nullopt;
  auto cit = s->columnByName.find(column);
  if (cit == s->columnByName.end()) return std::nullopt;
  return s->columns[cit->second].bufferId;
}

const Scale* Manifest::scale(const std::string& scaleId) const {
  const auto* e = model_.scaleEntry(scaleId);
  return e ? e->scale.get() : nullptr;
}

Scale* Manifest::scale(const std::string& scaleId) {
  auto it = model_.scaleById.find(scaleId);
  if (it == model_.scaleById.end()) return nullptr;
  return model_.scales[it->second].scale.get();
}

const CompiledMark* Manifest::compiledMark(const std::string& markId) const {
  for (const auto& cm : compiled_)
    if (cm.id == markId) return &cm;
  return nullptr;
}

}  // namespace dc
