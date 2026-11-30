// ENC-1691 — the compiled-view MODEL a manifest's instructions write into.
//
// Before ENC-1691 these declarations were private members of dc::Manifest and the
// only code that could fill them was Manifest's own parseData / parseScales /
// parseMarks. They are public now because instruction UNITS fill them (SPEC
// specs/2026-11-30-manifest-view-plan/SPEC.md §2.1, "apply"): each unit's apply
// step contributes a source, a scale, a mark ... to this model, and
// Manifest::build() compiles whatever the model holds. A unit registered from any
// translation unit — including a test-only one — can therefore contribute to a
// view without editing the parser or any other unit (D8).
//
// ManifestStatus / ManifestResult live here (not in Manifest.hpp) because a unit's
// apply returns one; Manifest.hpp re-exports them, so existing includes are
// unaffected.
#pragma once

#include "dc/data/TableStore.hpp"
#include "dc/encode/EncodePass.hpp"
#include "dc/encode/Encoding.hpp"
#include "dc/ids/Id.hpp"
#include "dc/scale/Scale.hpp"
#include "dc/scene/Types.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace dc {

// ---------------------------------------------------------------------------
// ManifestStatus — the outcome of a parse / build. Ok carries an empty message;
// every failure mode carries a clear, localized message (which ref dangled, which
// dtype a scale rejected, which channel the pipeline was missing, which
// instruction / param / key was not recognised).
// ---------------------------------------------------------------------------
enum class ManifestStatus : std::uint8_t {
  Ok,
  BadJson,             // not a JSON object / parse error
  MissingSection,      // a required top-level section / required param is absent
  UnknownCoords,       // a coords instruction that is not registered
  UnknownDType,        // a column dtype string is not a known dtype
  UnknownScaleType,    // a scale instruction that is not registered
  UnknownMarkType,     // a mark instruction that is not registered
  UnknownPipeline,     // a mark pipeline key is not the mark's pipeline
  DuplicateId,         // two entries of one section share an id string
  DanglingRef,         // a from/scale/field/domainFrom ref does not resolve (§6.1 #1)
  DTypeMismatch,       // a scale's domain dtype is rejected by the scale type (§6.1 #2)
  EncodeRejected,      // the encode pass rejected a mark (channel-set / format gate, §6.1 #3)
  // ---- ENC-1691: the registry's "unknown is an error, never ignored" (SPEC §2.1) ----
  UnknownInstruction,  // an instruction name the registry does not list (no
                       // category-specific status applies)
  UnknownMajor,        // the instruction name is registered, but not at that @major
  UnknownParam,        // a param (or a nested key, e.g. an encoding key) that is
                       // not in the instruction's params schema
  BadParam,            // a param of the wrong JSON type, or a value outside its
                       // allowed set / shape
  UnknownTopLevelKey,  // a top-level manifest key that is no registered section
  UnknownVersion,      // `version` is present and is not "dc-manifest/1"
};

const char* toString(ManifestStatus s);

struct ManifestResult {
  ManifestStatus status{ManifestStatus::Ok};
  std::string message;  // a clear, localized human-readable explanation
  bool ok() const { return status == ManifestStatus::Ok; }
};

// ---------------------------------------------------------------------------
// ManifestModel — the parsed schema (control plane). Units append to it; build()
// reads it. Ids are per-section namespaces (a source and a scale may share an id).
// ---------------------------------------------------------------------------
struct ManifestModel {
  struct Column {
    std::string name;
    DType dtype{DType::F32};
    Id bufferId{kInvalidId};
  };

  struct Source {
    std::string id;
    Id tableId{kInvalidId};
    std::string rowKeyColumn;  // the `rowKey` column name (if any)
    std::vector<Column> columns;
    std::unordered_map<std::string, std::size_t> columnByName;
  };

  struct ScaleEntry {
    std::string id;
    std::string instruction;  // e.g. "scale.linear@1"
    ScaleType type{ScaleType::Linear};
    std::unique_ptr<Scale> scale;
    // auto-domain binding (empty domainTable => a literal domain was supplied).
    Id domainTable{kInvalidId};
    std::string domainColumn;                // first domainFrom field (back-compat)
    std::vector<std::string> domainColumns;  // ALL domainFrom fields (ENC-622)
    bool autodomain{false};
    bool nice{false};
    int niceTarget{5};
    // The column dtypes this scale accepts (§6.1 #2). Declared by the scale's unit,
    // so a mark checks a binding without knowing which scale instruction made it.
    std::vector<DType> accepts;
    // Re-fold the auto-domain over the live columns (O(Δ)). Set by the scale's
    // unit when it binds a domainFrom; build() calls it and knows no scale class.
    std::function<void(const TableStore&, const BufferByteSource&)> refold;

    bool acceptsDType(DType d) const {
      for (DType a : accepts)
        if (a == d) return true;
      return false;
    }
  };

  struct ChannelBind {
    Channel channel{Channel::X};
    bool isConstant{false};
    double value{0.0};    // constant value (isConstant)
    std::string field;    // column name (field binding)
    std::string scaleId;  // scale ref (empty => identity)
  };

  struct MarkEntry {
    std::string id;
    std::string instruction;  // e.g. "mark.candle@1"
    Mark mark{Mark::Point};
    LineStyle lineStyle{LineStyle::LineAA};  // ENC-993: AA by default
    std::string pipeline;  // resolved + validated pipeline key
    std::string from;      // data-source id the mark draws from
    Id tableId{kInvalidId};
    std::vector<ChannelBind> channels;
    std::optional<Rgba> color;
    std::optional<Rgba> colorUp;
    std::optional<Rgba> colorDown;
  };

  std::string manifestId;
  TableStore tables;
  Id nextTableId{1};

  std::vector<Source> sources;
  std::unordered_map<std::string, std::size_t> sourceById;

  std::vector<ScaleEntry> scales;
  std::unordered_map<std::string, std::size_t> scaleById;

  std::vector<MarkEntry> marks;
  std::unordered_map<std::string, std::size_t> markById;

  // Lookups (nullptr when the id is not declared).
  const Source* source(const std::string& id) const {
    auto it = sourceById.find(id);
    return it == sourceById.end() ? nullptr : &sources[it->second];
  }
  const ScaleEntry* scaleEntry(const std::string& id) const {
    auto it = scaleById.find(id);
    return it == scaleById.end() ? nullptr : &scales[it->second];
  }

  void addSource(Source s) {
    sourceById[s.id] = sources.size();
    sources.push_back(std::move(s));
  }
  void addScale(ScaleEntry s) {
    scaleById[s.id] = scales.size();
    scales.push_back(std::move(s));
  }
  void addMark(MarkEntry m) {
    markById[m.id] = marks.size();
    marks.push_back(std::move(m));
  }
};

}  // namespace dc
