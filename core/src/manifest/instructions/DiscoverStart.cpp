// ENC-1786 — `discover.start@1` (category discover): a manifest-declared
// starting range, so a view asks before any data arrives (chart-fill SPEC
// specs/2026-12-01-chart-fill/SPEC.md D-s (iv); DC-L-1718 item 3). See
// DiscoverV1.hpp.
#include "DiscoverV1.hpp"

#include <cstdint>

namespace dc {
namespace detail {

namespace {

// Hold one bound as written: the schema, not the manifest, says the key's
// dtype, so neither form is converted here.
void holdBound(const rapidjson::Value& v, bool& isText, bool& isInt, double& num,
               std::int64_t& i, std::string& text) {
  isText = v.IsString();
  isInt = !isText && v.IsInt64();  // an integer literal, held exactly
  if (isText) {
    text = v.GetString();
    return;
  }
  num = v.GetDouble();
  if (isInt) i = v.GetInt64();
}

}  // namespace

void registerDiscoverStartV1(InstructionRegistry& r) {
  InstructionDef d;
  d.name = "discover.start";
  d.major = 1;
  d.category = InstructionCategory::Discover;
  d.params = discoverParams({
      ParamSpec::of("lo", kParamNumber | kParamString,
                    "The first value of the starting range, inclusive, in the units "
                    "of the axis the source is discovered along: a bar ordinal on "
                    "the [x][fields] layout; on a KEYED source, a value of the key "
                    "its marks place x by. An INT64 key's value is an integer literal or "
                    "a decimal string, both exact.")
          .req(),
      ParamSpec::of("hi", kParamNumber | kParamString,
                    "The last value of the starting range, inclusive, in the same "
                    "units as `lo`.")
          .req(),
  });
  d.references = {{"source", InstructionCategory::Data}};
  d.doc =
      "Declare where the source's space starts: as soon as the stream's schema is "
      "known — at load, before any data — the engine queues region requests "
      "{source, stream, x0, x1} for the bars (on a KEYED source, the steps of the "
      "key its marks place x by) whose values lie in [lo, hi], less any space "
      "already discovered or in flight, for the host to take "
      "(takeRegionRequests) and answer (ingestRegion; on a KEYED source each "
      "request also carries `ranges` and is answered with ingestRegionRanges). "
      "The range is asked once per manifest load: what a reply does not cover is "
      "not asked again by this unit (discover.onEnter@1 asks for what the view "
      "enters). It does not move the view: what the view shows is the X scale's, "
      "the fit's and the follow's. lo and hi are data values, never a time "
      "relative to now.";
  d.example = R"JSON({"version":"dc-manifest/1","id":"ex-discover-start",
"data":{"sources":[{"id":"bars","type":"stream","stream":"bars",
  "fields":["o","h","l","c"],"consume":"latestPerBucket"}]},
"scales":[{"id":"sx","type":"linear","domain":[0,100],"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"candles","type":"candle","from":"bars","pipeline":"instancedCandle@1",
  "encoding":{"x":{"scale":"sx","field":"x"},
    "yOpen":{"scale":"sy","field":"o"},"yClose":{"scale":"sy","field":"c"},
    "yHigh":{"scale":"sy","field":"h"},"yLow":{"scale":"sy","field":"l"},
    "width":{"value":0.4}}}],
"fit":[{"type":"fit.visibleX@1","scale":"sy"}],
"follow":{"type":"follow.live@1"},
"discover":[{"type":"discover.start@1","source":"bars","lo":0,"hi":99},
  {"type":"discover.onEnter@1","source":"bars"}]})JSON";
  d.apply = [](const InstructionNode& n, ManifestModel& m) -> ManifestResult {
    ManifestModel::DiscoverEntry* e = nullptr;
    if (ManifestResult r = discoverSource(n, m, &e); !r.ok()) return r;
    if (e->started) {
      return {ManifestStatus::DuplicateId,
              n.where + ": source '" + e->sourceId + "' already has " + n.def.key() +
                  " (" + e->startPath + ")",
              e->sourceId, "source"};
    }
    e->started = true;
    e->startPath = n.where;
    holdBound(n.json["lo"], e->startLoIsText, e->startLoIsInt, e->startLoNum, e->startLoInt,
              e->startLoText);
    holdBound(n.json["hi"], e->startHiIsText, e->startHiIsInt, e->startHiNum, e->startHiInt,
              e->startHiText);
    return {};
  };
  mustAdd(r, std::move(d));
}

}  // namespace detail
}  // namespace dc
