// ENC-1718 — `discover.bound@1` (category discover): bound how much of a
// source's space stays discovered. See DiscoverV1.hpp.
#include "DiscoverV1.hpp"

namespace dc {
namespace detail {

void registerDiscoverBoundV1(InstructionRegistry& r) {
  InstructionDef d;
  d.name = "discover.bound";
  d.major = 1;
  d.category = InstructionCategory::Discover;
  d.params = discoverParams({
      ParamSpec::of("extent", kParamNumber,
                    "How many bars (x ordinals) stay discovered: the bound is "
                    "`extent` bars centred on the view's X window, widened to "
                    "cover the window when the window is wider, and never "
                    "reaching past the newest discovered bar.")
          .req()
          .intIn(1, 1e9),
  });
  d.references = {{"source", InstructionCategory::Data}};
  d.doc =
      "Bound the source's discovered space to `extent` bars around the view: "
      "centred on it, but never past the newest discovered bar, and never "
      "smaller than the view. Once rows or discovered space overrun the bound by "
      "a quarter of `extent`, everything outside it is evicted, so between "
      "`extent` and 1.25 x `extent` bars stay discovered and an eviction runs "
      "about once per `extent`/4 new bars. The view's own window is never "
      "evicted. Requires discover.onEnter@1 on the same source, so evicted space "
      "is rediscovered when the view returns to it. With follow.live@1 this keeps "
      "the newest bars and drops the oldest: a sliding window, with no window "
      "feature.";
  d.example = R"JSON({"version":"dc-manifest/1","id":"ex-discover-bound",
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
"discover":[{"type":"discover.onEnter@1","source":"bars"},
  {"type":"discover.bound@1","source":"bars","extent":500}]})JSON";
  d.apply = [](const InstructionNode& n, ManifestModel& m) -> ManifestResult {
    ManifestModel::DiscoverEntry* e = nullptr;
    if (ManifestResult r = discoverSource(n, m, &e); !r.ok()) return r;
    if (e->bounded) {
      return {ManifestStatus::DuplicateId,
              n.where + ": source '" + e->sourceId + "' already has " + n.def.key() +
                  " (" + e->boundPath + ")",
              e->sourceId, "source"};
    }
    e->bounded = true;
    e->extent = n.json["extent"].GetDouble();
    e->boundPath = n.where;
    return {};
  };
  mustAdd(r, std::move(d));
}

}  // namespace detail
}  // namespace dc
