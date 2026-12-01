// ENC-1718 — `discover.onEnter@1` (category discover): entering undiscovered
// space requests it. See DiscoverV1.hpp.
#include "DiscoverV1.hpp"

namespace dc {
namespace detail {

void registerDiscoverOnEnterV1(InstructionRegistry& r) {
  InstructionDef d;
  d.name = "discover.onEnter";
  d.major = 1;
  d.category = InstructionCategory::Discover;
  d.params = discoverParams();
  d.references = {{"source", InstructionCategory::Data}};
  d.doc =
      "Let the view enter the source's undiscovered space, and rediscover it: "
      "whenever the view's X window (after a pan, a zoom, or a follow) covers bar "
      "ordinals the source has not discovered, the engine queues one region "
      "request {source, stream, x0, x1} per uncovered interval, in whole bars, "
      "for the host to take (takeRegionRequests) and answer (ingestRegion). A "
      "request in flight is not repeated; a reply retires every request it "
      "overlaps, so what it did not cover is asked for again. Space answered with "
      "no records is discovered-and-empty. Nothing is asked before the source has "
      "discovered anything. Under a follow policy the view pins to the newest "
      "live bar seen. Without this unit a pan only moves over the rows held. On "
      "a KEYED source the bars are the compact steps of the key the marks place "
      "x by, and each request also carries `ranges`: that key's range, inclusive, "
      "in its own units; every other key is left out, which asks for all of it. "
      "Such a request is answered with ingestRegionRanges.";
  d.example = R"JSON({"version":"dc-manifest/1","id":"ex-discover-onenter",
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
"discover":[{"type":"discover.onEnter@1","source":"bars"}]})JSON";
  d.apply = [](const InstructionNode& n, ManifestModel& m) -> ManifestResult {
    ManifestModel::DiscoverEntry* e = nullptr;
    if (ManifestResult r = discoverSource(n, m, &e); !r.ok()) return r;
    if (e->rediscover) {
      return {ManifestStatus::DuplicateId,
              n.where + ": source '" + e->sourceId + "' already has " + n.def.key() +
                  " (" + e->rediscoverPath + ")",
              e->sourceId, "source"};
    }
    e->rediscover = true;
    e->rediscoverPath = n.where;
    m.viewOpenCanvas = true;
    return {};
  };
  mustAdd(r, std::move(d));
}

}  // namespace detail
}  // namespace dc
