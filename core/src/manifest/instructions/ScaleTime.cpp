// ENC-1691 — `scale.time@1` (category scale): the v0 time scale.
// ENC-1748 — it also maps a stream source's ordinal `x` lane, through the stream
// schema's time basis (t = baseMs + x * periodMs).
// ENC-1805 — or a KEYED stream's event-time key column, through the key's
// declared encoding (streamColumnClock, StreamSchema.hpp).
#include "ScaleV0.hpp"

namespace dc {
namespace detail {

namespace {
V0ScaleKind kind() {
  V0ScaleKind k;
  k.type = ScaleType::Time;
  k.accepts = {DType::Timestamp};
  k.acceptsStreamX = true;
  k.multiField = false;
  k.make = [] { return std::make_unique<TimeScale>(); };
  k.bind = [](Scale* s, Id tid, const std::vector<std::string>& fields,
              const ManifestModel::ScaleEntry& e) -> ScaleRefold {
    auto* ts = static_cast<TimeScale*>(s);
    // single-column by design
    if (e.ordinalStream.empty())
      ts->bindColumn(tid, fields.front());
    else
      ts->bindOrdinalColumn(tid, fields.front());
    return [ts](const TableStore& t, const BufferByteSource& src) {
      ts->updateDomain(t, src);
    };
  };
  return k;
}
}  // namespace

void registerScaleTimeV1(InstructionRegistry& r) {
  const V0ScaleKind k = kind();
  InstructionDef d;
  d.name = "scale.time";
  d.major = 1;
  d.category = InstructionCategory::Scale;
  d.params = v0ScaleParams(k);
  d.references = {{"domainFrom.data", InstructionCategory::Data}};
  d.doc =
      "A time scale over an i64 epoch-ms `timestamp` column, or over a "
      "source.stream@1 source's ordinal `x` lane (its bar number). Timestamps: domain "
      "maths runs in f64 against a CPU-held base epoch, so positions never pass "
      "through an overflowing f32 epoch-ms. A stream's x: the stream schema's "
      "timeBasis gives each bar its wall-clock time, t = baseMs + x * periodMs, and "
      "axis ticks are placed and labelled in that time; the domain, a literal "
      "`domain` and the view window stay in bars (the x lane's units). A stream "
      "whose schema has no timeBasis is refused by name. A KEYED stream's event-time "
      "key: its clock is the key's declared encoding (int64 nanoseconds of event "
      "time) — in compact form the column is the step count n and t = base + n * "
      "step; in full form it is whole grid steps (1 ns with no grid) from the first "
      "value the stream delivers, floored to the grid, and the clock carries that "
      "base; the domain and window stay in the column's units. Any other key is refused by name. One scale maps "
      "timestamps or one stream column's clock, not both. Binds the first "
      "`domainFrom` field.";
  // The stream form (ENC-1748): real clock time on a streamed bar chart. The
  // timestamp-column form is axis.x@1's example.
  d.example = R"JSON({"version":"dc-manifest/1","id":"ex-scale-time",
"data":{"sources":[{"id":"bars","type":"stream","stream":"bars",
  "fields":["o","h","l","c"],"consume":"latestPerBucket"}]},
"scales":[{"id":"xt","type":"time","domain":[0,60],"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"candles","type":"candle","from":"bars","pipeline":"instancedCandle@1",
  "encoding":{"x":{"scale":"xt","field":"x"},
    "yOpen":{"scale":"sy","field":"o"},"yClose":{"scale":"sy","field":"c"},
    "yHigh":{"scale":"sy","field":"h"},"yLow":{"scale":"sy","field":"l"},
    "width":{"value":0.4}}}],
"fit":[{"type":"fit.visibleX@1","scale":"sy"}],
"follow":{"type":"follow.live@1"}})JSON";
  d.apply = [k](const InstructionNode& n, ManifestModel& m) {
    return applyV0Scale(n, m, k);
  };
  mustAdd(r, std::move(d));
}

}  // namespace detail
}  // namespace dc
