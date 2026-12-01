// ENC-1717 — discovered space in the engine: per-source extents, out-of-order
// region ingest, bounded eviction (manifest-view-plan SPEC D10, §2.3).
//
// Mechanism only: ManifestSceneBinding::ingestRegion / evictOutside /
// discoveredExtents. No discover.* unit, no wasm export, no transport (ENC-1718).
//
// What it proves (the ticket's acceptance, then the edges):
//   A. A region [a,b) ingested BEFORE the current head (into a gap) yields rows
//      sorted by x and draw items + store bytes equal to ingesting the same data
//      in order (and to one full Manifest::build) — and re-encodes ONLY the rows
//      from the insertion point on (measured on the store's pending upload).
//      Also with an auto-domained X, where the insert widens the domain and the
//      marks repack.
//   B. Discovered extents report exactly the held intervals, including a gap;
//      a region with no records is discovered-and-EMPTY (no row, no error).
//   C. Evicting to a bound drops the rows and extents outside it and nothing
//      inside; the result equals ingesting only the kept rows.
//   D. Refusals change nothing: x outside the region, a non-finite value, a
//      partial record, an unknown / unbound stream, an empty span, a source
//      whose rows are not sorted, eviction on a source with no x lane.
//   E. Re-ingesting a region is idempotent (the region is authoritative for
//      the x values it carries).
//   F. The O(Δ) state that assumed append-only columns is refolded: a
//      fit.lifetime@1 and an auto-domain equal a fresh build after a region and
//      after an eviction; a region does not make follow.live@1 resume.
// The live tail append staying O(Δ) is dc_enc1710_incremental_append, unchanged.
#include "dc/commands/CommandProcessor.hpp"
#include "dc/ingest/IngestProcessor.hpp"
#include "dc/manifest/ManifestSceneBinding.hpp"
#include "dc/render/CpuBufferStore.hpp"
#include "dc/scene/ResourceRegistry.hpp"
#include "dc/scene/Scene.hpp"

#include "enc1710_probe_store.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <limits>
#include <string>
#include <vector>

namespace {

int g_fail = 0;
void check(bool cond, const std::string& msg) {
  std::printf("  %s: %s\n", cond ? "PASS" : "FAIL", msg.c_str());
  if (!cond) ++g_fail;
}
bool has(const std::string& s, const std::string& needle) {
  return s.find(needle) != std::string::npos;
}

// The ohlc-bars schema shape (treaty ENC-1694 golden), parameterised by `live`
// (a live stream needs a follow policy, SPEC D5).
std::string schema(bool live) {
  return std::string(R"JSON({"name":"bars","kind":"ohlc-bars","fields":[
  {"name":"o","dtype":"STREAM_FIELD_DTYPE_FLOAT32"},{"name":"h","dtype":"STREAM_FIELD_DTYPE_FLOAT32"},
  {"name":"l","dtype":"STREAM_FIELD_DTYPE_FLOAT32"},{"name":"c","dtype":"STREAM_FIELD_DTYPE_FLOAT32"}],
  "timeBasis":{"baseMs":"1764460800000","periodMs":"60000","epochKnown":true},
  "live":)JSON") + (live ? "true" : "false") + R"(,"bufferId":7})";
}

// Every mark kind that can read a stream (candle, lineAA, line2d, points), Y on
// fit.fixed@1 so the Y mapping never moves. `xScale` is the X scale node.
// `consume` is source.stream@1's ENC-1721 rule (required, no default).
std::string manifest(const std::string& xScale, const std::string& fit,
                     const std::string& extra = "", const std::string& consume = "append") {
  return R"({"version":"dc-manifest/1","id":"enc1717",
"data":{"sources":[{"id":"bars","type":"stream","stream":"bars","fields":["o","h","l","c"],
  "consume":")" + consume + R"("}]},
"scales":[)" + xScale + R"(,{"id":"sy","type":"linear","range":"height"}],
"marks":[
 {"id":"candles","type":"candle","from":"bars","pipeline":"instancedCandle@1",
  "encoding":{"x":{"scale":"sx","field":"x"},
    "yOpen":{"scale":"sy","field":"o"},"yClose":{"scale":"sy","field":"c"},
    "yHigh":{"scale":"sy","field":"h"},"yLow":{"scale":"sy","field":"l"},"width":{"value":0.002}}},
 {"id":"aa","type":"line","from":"bars","pipeline":"lineAA@1",
  "encoding":{"x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"c"}}},
 {"id":"hair","type":"line","from":"bars","pipeline":"line2d@1",
  "encoding":{"x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"o"}}},
 {"id":"dots","type":"point","from":"bars","pipeline":"points@1",
  "encoding":{"x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"h"}}}],
"fit":[)" + fit + "]" + extra + "}";
}
const std::string kLiteralX =
    R"({"id":"sx","type":"linear","domain":[0,1000],"range":"width"})";
const std::string kAutoX =
    R"({"id":"sx","type":"linear","domainFrom":{"data":"bars","field":"x"},"range":"width"})";
const std::string kFixedY = R"({"type":"fit.fixed@1","scale":"sy","min":0,"max":200})";
const std::string kLifetimeY = R"({"type":"fit.lifetime@1","scale":"sy"})";

// Per-mark record stride (bytes) and records for an n-row table.
struct MarkInfo {
  const char* id;
  std::uint32_t stride;
  bool line;
};
const MarkInfo kMarks[] = {{"candles", 24, false}, {"aa", 16, true}, {"hair", 16, true},
                           {"dots", 8, false}};

struct Host {
  dc::Scene scene;
  dc::ResourceRegistry reg;
  dc::CommandProcessor cp{scene, reg};
  dc::IngestProcessor ingest;
  enc1710::ProbeStore store;
  dc::ManifestSceneBinding mb{cp, scene, store};
  Host() {
    cp.setIngestProcessor(&ingest);
    cp.setBufferBytesChangedHook([this](dc::Id id) {
      const auto* data = ingest.getBufferData(id);
      const auto size = ingest.getBufferSize(id);
      if (data && size > 0)
        store.setCpuData(id, data, size);
      else
        store.setCpuData(id, nullptr, 0);
    });
  }
  bool setup(const std::string& m, bool live = false) {
    return mb.registerStreamSchema(schema(live)).ok() && mb.load(m).ok();
  }
};

struct Bar {
  float x, o, h, l, c;
};
Bar bar(int i) {
  const float base = 100.0f + 30.0f * std::sin(0.11f * static_cast<float>(i));
  const float o = base, c = base + ((i % 3 == 0) ? 2.5f : -1.75f);
  return {static_cast<float>(i), o, std::max(o, c) + 1.0f, std::min(o, c) - 1.0f, c};
}
std::vector<Bar> bars(int from, int to) {  // [from, to)
  std::vector<Bar> out;
  for (int i = from; i < to; ++i) out.push_back(bar(i));
  return out;
}
void putF32(std::vector<std::uint8_t>& b, float f) {
  std::uint8_t raw[4];
  std::memcpy(raw, &f, 4);
  b.insert(b.end(), raw, raw + 4);
}
void putU32(std::vector<std::uint8_t>& b, std::uint32_t v) {
  for (int i = 0; i < 4; ++i) b.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
}
// D9 records [x][o][h][l][c] — no frame header.
std::vector<std::uint8_t> records(const std::vector<Bar>& bs) {
  std::vector<std::uint8_t> b;
  for (const Bar& r : bs) {
    putF32(b, r.x);
    putF32(b, r.o);
    putF32(b, r.h);
    putF32(b, r.l);
    putF32(b, r.c);
  }
  return b;
}
// One live frame (13-byte header + records) on bufferId 7.
std::vector<std::uint8_t> frame(const std::vector<Bar>& bs) {
  const auto rec = records(bs);
  std::vector<std::uint8_t> f;
  f.push_back(1);
  putU32(f, 7);
  putU32(f, 0);
  putU32(f, static_cast<std::uint32_t>(rec.size()));
  f.insert(f.end(), rec.begin(), rec.end());
  return f;
}
bool live(Host& h, const std::vector<Bar>& bs) {
  const auto f = frame(bs);
  return h.mb.ingestFrame(f.data(), f.size()).result.ok();
}
dc::ManifestSceneBinding::RegionResult region(Host& h, double x0, double x1,
                                              const std::vector<Bar>& bs) {
  const auto r = records(bs);
  return h.mb.ingestRegion("bars", x0, x1, r.data(), r.size());
}

std::vector<float> heldX(const Host& h) {
  const auto id = *h.mb.manifest()->columnBufferId("bars", "x");
  const auto src = h.mb.columnSource();
  const std::size_t n = src.size(id) / 4;
  std::vector<float> out(n);
  if (n) std::memcpy(out.data(), src.data(id), 4 * n);
  return out;
}
std::vector<float> xs(int from, int to) {
  std::vector<float> out;
  for (int i = from; i < to; ++i) out.push_back(static_cast<float>(i));
  return out;
}

dc::Id vb(std::size_t markIndex) {
  return dc::ManifestSceneBinding::kIdBase + 16 + 3 * markIndex + 2;
}

// The store bytes + scene vertex counts of every mark in `a` equal `b`'s.
std::string sameDrawItems(const Host& a, const Host& b) {
  for (std::size_t i = 0; i < std::size(kMarks); ++i) {
    const dc::Id id = vb(i);
    const auto sa = a.store.getCpuDataSize(id), sb = b.store.getCpuDataSize(id);
    if (sa != sb)
      return std::string(kMarks[i].id) + ": " + std::to_string(sa) + "B vs " +
             std::to_string(sb) + "B";
    if (sa && std::memcmp(a.store.getCpuData(id), b.store.getCpuData(id), sa) != 0)
      return std::string(kMarks[i].id) + ": store bytes differ";
    const dc::Geometry* ga = a.scene.getGeometry(id - 2);
    const dc::Geometry* gb = b.scene.getGeometry(id - 2);
    if (!ga != !gb || (ga && ga->vertexCount != gb->vertexCount))
      return std::string(kMarks[i].id) + ": geometry / vertexCount differs";
    const dc::DrawItem* da = a.scene.getDrawItem(id - 1);
    const dc::DrawItem* db = b.scene.getDrawItem(id - 1);
    if (!da != !db || (da && (da->pipeline != db->pipeline || da->transformId != db->transformId)))
      return std::string(kMarks[i].id) + ": draw item differs";
  }
  return "";
}

// The store equals ONE full build over the binding's columns.
std::string sameAsFullBuild(const Host& h) {
  dc::Manifest ref;
  if (!ref.load(h.mb.manifestJson()).ok()) return "reference load";
  if (!ref.build(h.mb.columnSource(), dc::ManifestSceneBinding::kIdBase + 16).ok())
    return "reference build";
  for (const auto& cm : ref.compiledMarks()) {
    const dc::Id id = cm.result.geometry.vertexBufferId;
    const auto size = h.store.getCpuDataSize(id);
    if (size != cm.result.bytes.size()) return cm.id + ": size differs from the full build";
    if (size && std::memcmp(h.store.getCpuData(id), cm.result.bytes.data(), size) != 0)
      return cm.id + ": bytes differ from the full build";
  }
  return "";
}

std::string fmt(const std::vector<dc::ManifestSceneBinding::XInterval>& e) {
  std::string s;
  for (const auto& iv : e) {
    char buf[96];
    std::snprintf(buf, sizeof buf, "[%.17g,%.17g)", iv.x0, iv.x1);
    s += buf;
  }
  return s.empty() ? "(none)" : s;
}
// The exclusive end of live data whose newest bar is `v`. ENC-1718: a live
// record discovers its whole bar [x, x + 1) (it was [x, nextafter(x)) here).
double after(float v) { return static_cast<double>(v) + 1.0; }

// ---------------------------------------------------------------------------
void testRegionBeforeHead(const std::string& xScale, const char* label, bool expectTail) {
  std::printf("A. region before the head, %s\n", label);
  const std::string m = manifest(xScale, kFixedY);
  Host inOrder, ooo;
  check(inOrder.setup(m) && ooo.setup(m), "both bindings load");

  // In order: 0..99 live.
  check(live(inOrder, bars(0, 100)), "in-order: 0..99 ingested live");

  // Out of order: region [0,20) first, then the live head 60..99, then the gap.
  auto r0 = region(ooo, 0, 20, bars(0, 20));
  check(r0.result.ok() && r0.ingestedRecords == 20, "region [0,20) ingested");
  check(live(ooo, bars(60, 100)), "live head 60..99 ingested");
  check(heldX(ooo) == [] {
    auto v = xs(0, 20);
    auto t = xs(60, 100);
    v.insert(v.end(), t.begin(), t.end());
    return v;
  }(), "held x before the gap fills: 0..19, 60..99");
  ooo.store.settle();

  // The gap [20,60), records shuffled: it lands between row 19 and row 20.
  auto gap = bars(20, 60);
  std::reverse(gap.begin(), gap.end());
  std::swap(gap[3], gap[17]);
  auto rg = region(ooo, 20, 60, gap);
  check(rg.result.ok(), "region [20,60) ingested before the head: " + rg.result.message);
  check(rg.firstChangedRow == 20, "first changed row is 20 (got " +
                                      std::to_string(rg.firstChangedRow) + ")");
  check(heldX(ooo) == xs(0, 100), "rows are sorted by x: 0..99");
  check(ooo.mb.rowCount("bars") == 100, "100 rows held");

  const std::string d = sameDrawItems(inOrder, ooo);
  check(d.empty(), "draw items + store bytes == ingesting the same data in order" +
                       (d.empty() ? "" : ": " + d));
  const std::string f = sameAsFullBuild(ooo);
  check(f.empty(), "store == one full Manifest::build" + (f.empty() ? "" : ": " + f));

  // Only the rows from the insertion point on were re-encoded.
  for (std::size_t i = 0; i < std::size(kMarks); ++i) {
    const auto& mk = kMarks[i];
    const std::uint32_t total = ooo.store.getCpuDataSize(vb(i));
    const std::uint32_t pack = mk.line ? 19u : 20u;  // a line re-emits the joining segment
    const std::uint32_t from = pack * mk.stride;  // stride is per row / per segment
    if (expectTail) {
      check(!ooo.store.fullPending(vb(i)) && ooo.store.firstDirty(vb(i)) == from &&
                ooo.store.touched(vb(i)) == total - from,
            std::string(mk.id) + ": re-encoded only from byte " + std::to_string(from) +
                " (touched " + std::to_string(ooo.store.touched(vb(i))) + " of " +
                std::to_string(total) + ", first dirty " +
                std::to_string(ooo.store.firstDirty(vb(i))) + ")");
    } else {
      check(ooo.store.fullPending(vb(i)),
            std::string(mk.id) + ": the X domain widened, so the mark repacked (DC-L-1710)");
    }
  }
}

// A region before the FIRST held row under an auto-domained X widens the
// domain: the mapping moved, so every mark repacks — still equal to in order.
void testRegionWidens() {
  std::printf("A2. region before the first row, auto-domained X\n");
  const std::string m = manifest(kAutoX, kFixedY);
  Host inOrder, ooo;
  check(inOrder.setup(m) && ooo.setup(m), "both bindings load");
  check(live(inOrder, bars(0, 100)), "in-order: 0..99");
  check(live(ooo, bars(50, 100)), "out of order: live 50..99 first");
  ooo.store.settle();
  auto r = region(ooo, 0, 50, bars(0, 50));
  check(r.result.ok() && r.firstChangedRow == 0, "region [0,50) lands at row 0");
  check(heldX(ooo) == xs(0, 100), "rows sorted 0..99");
  for (std::size_t i = 0; i < std::size(kMarks); ++i)
    check(ooo.store.fullPending(vb(i)),
          std::string(kMarks[i].id) + ": the X domain widened, so it repacked (DC-L-1710)");
  const std::string d = sameDrawItems(inOrder, ooo);
  check(d.empty(), "draw items == in order" + (d.empty() ? "" : ": " + d));
  const std::string f = sameAsFullBuild(ooo);
  check(f.empty(), "store == full build" + (f.empty() ? "" : ": " + f));
}

void testExtents() {
  std::printf("B. discovered extents\n");
  Host h;
  check(h.setup(manifest(kLiteralX, kFixedY)), "loads");
  check(h.mb.discoveredExtents("bars").empty(), "nothing discovered before any ingest");
  check(region(h, 0, 20, bars(0, 20)).result.ok(), "region [0,20)");
  check(live(h, bars(60, 80)), "live 60..79");
  check(live(h, bars(80, 100)), "live 80..99 (contiguous with the live before it)");
  auto e = h.mb.discoveredExtents("bars");
  const std::vector<dc::ManifestSceneBinding::XInterval> want1{{0, 20}, {60, after(99.0f)}};
  check(e == want1, "extents are [0,20) and [60,99] with the gap [20,60): " + fmt(e));

  // Discovered-and-empty: a region with no records.
  const std::size_t before = h.mb.rowCount("bars");
  h.store.settle();
  auto empty = h.mb.ingestRegion("bars", 200, 300, nullptr, 0);
  check(empty.result.ok() && empty.ingestedRecords == 0,
        "an empty region is accepted (discovered-and-empty, never an error)");
  check(h.mb.rowCount("bars") == before, "it adds no row and guesses no value");
  check(h.store.touched(vb(0)) == 0, "it re-encodes nothing");
  e = h.mb.discoveredExtents("bars");
  const std::vector<dc::ManifestSceneBinding::XInterval> want2{
      {0, 20}, {60, after(99.0f)}, {200, 300}};
  check(e == want2, "extents gain [200,300): " + fmt(e));

  // Filling the gap merges.
  check(region(h, 20, 60, bars(20, 60)).result.ok(), "region [20,60)");
  e = h.mb.discoveredExtents("bars");
  const std::vector<dc::ManifestSceneBinding::XInterval> want3{{0, after(99.0f)}, {200, 300}};
  check(e == want3, "the gap closes: " + fmt(e));

  // An empty region over held rows deletes nothing.
  check(h.mb.ingestRegion("bars", 0, 50, nullptr, 0).result.ok() &&
            h.mb.rowCount("bars") == 100,
        "an empty region over held rows keeps them");

  // A columns source has no x lane, so no extents.
  check(h.mb.discoveredExtents("nope").empty(), "an unknown source reports none");
}

void testEviction() {
  std::printf("C. bounded eviction\n");
  const std::string m = manifest(kLiteralX, kFixedY);
  Host h, kept;
  check(h.setup(m) && kept.setup(m), "both bindings load");
  check(region(h, 0, 50, bars(0, 50)).result.ok() && live(h, bars(50, 100)), "0..99 held");
  check(live(kept, bars(30, 80)), "reference: only 30..79");

  auto ev = h.mb.evictOutside("bars", 30, 80);
  check(ev.result.ok() && ev.evictedRows == 50,
        "evict outside [30,80): 50 rows dropped (" + std::to_string(ev.evictedRows) + ")");
  check(heldX(h) == xs(30, 80), "exactly the rows inside are kept: 30..79");
  auto e = h.mb.discoveredExtents("bars");
  const std::vector<dc::ManifestSceneBinding::XInterval> want{{30, 80}};
  check(e == want, "extents clipped to [30,80): " + fmt(e));
  const std::string d = sameDrawItems(kept, h);
  check(d.empty(), "draw items == ingesting only the kept rows" + (d.empty() ? "" : ": " + d));
  const std::string f = sameAsFullBuild(h);
  check(f.empty(), "store == one full build" + (f.empty() ? "" : ": " + f));

  // A bound that drops nothing changes nothing.
  h.store.settle();
  ev = h.mb.evictOutside("bars", -1000, 1000);
  check(ev.result.ok() && ev.evictedRows == 0 && h.store.touched(vb(0)) == 0,
        "a bound around everything evicts nothing and re-encodes nothing");

  // The live end survives eviction: live data after it stays contiguous with it,
  // and the evicted space between stays undiscovered.
  ev = h.mb.evictOutside("bars", 30, 40);
  check(ev.result.ok() && h.mb.rowCount("bars") == 10, "evict to [30,40)");
  check(live(h, bars(100, 110)), "live 100..109");
  e = h.mb.discoveredExtents("bars");
  const std::vector<dc::ManifestSceneBinding::XInterval> want2{{30, 40},
                                                               {after(99.0f), after(109.0f)}};
  check(e == want2, "the evicted space [40,99] stays undiscovered: " + fmt(e));
  check(heldX(h) == [] {
    auto v = xs(30, 40);
    auto t = xs(100, 110);
    v.insert(v.end(), t.begin(), t.end());
    return v;
  }(), "rows: 30..39, 100..109");

  // Evict everything: the marks have no rows.
  ev = h.mb.evictOutside("bars", 5000, 6000);
  check(ev.result.ok() && h.mb.rowCount("bars") == 0 && h.mb.discoveredExtents("bars").empty(),
        "evicting everything leaves no rows and no extents");
  check(h.mb.drawItemIds().empty() && h.store.getCpuDataSize(vb(0)) == 0,
        "no mark is drawn and no store byte is left");
  check(region(h, 0, 10, bars(0, 10)).result.ok() && h.mb.rowCount("bars") == 10,
        "a region after a full eviction draws again");
  const std::string f2 = sameAsFullBuild(h);
  check(f2.empty(), "and equals a full build" + (f2.empty() ? "" : ": " + f2));
}

void testRefusals() {
  std::printf("D. refusals change nothing\n");
  Host h;
  check(h.setup(manifest(kLiteralX, kFixedY)), "loads");
  check(live(h, bars(50, 60)), "live 50..59");
  h.store.settle();
  const auto ext = h.mb.discoveredExtents("bars");
  auto unchanged = [&]() {
    return h.mb.rowCount("bars") == 10 && heldX(h) == xs(50, 60) &&
           h.mb.discoveredExtents("bars") == ext && h.store.touched(vb(0)) == 0;
  };

  auto r = region(h, 0, 10, bars(5, 15));
  check(!r.result.ok() && has(r.result.message, "outside the region") && unchanged(),
        "a record outside [x0,x1) is refused: " + r.result.message);
  auto bad = bars(0, 3);
  bad[1].h = std::numeric_limits<float>::quiet_NaN();
  r = region(h, 0, 10, bad);
  check(!r.result.ok() && has(r.result.message, "lane 'h'") && unchanged(),
        "a non-finite value is refused naming the lane: " + r.result.message);
  auto rec = records(bars(0, 2));
  rec.pop_back();
  r = h.mb.ingestRegion("bars", 0, 10, rec.data(), rec.size());
  check(!r.result.ok() && has(r.result.message, "whole records") && unchanged(),
        "a partial record is refused");
  rec = records(bars(0, 2));
  r = h.mb.ingestRegion("other", 0, 10, rec.data(), rec.size());
  check(!r.result.ok() && has(r.result.message, "'other'") && unchanged(),
        "an unregistered stream is refused");
  r = h.mb.ingestRegion("bars", 10, 10, rec.data(), rec.size());
  check(!r.result.ok() && has(r.result.message, "non-empty span") && unchanged(),
        "an empty span is refused");
  r = h.mb.ingestRegion("bars", 0, std::numeric_limits<double>::infinity(), rec.data(),
                        rec.size());
  check(!r.result.ok() && unchanged(), "a non-finite span is refused");
  auto ev = h.mb.evictOutside("bars", 3, 2);
  check(!ev.result.ok() && unchanged(), "an inverted bound is refused");
  ev = h.mb.evictOutside("nope", 0, 1);
  check(!ev.result.ok() && has(ev.result.message, "'nope'") && unchanged(),
        "eviction on an unknown source is refused");

  // A live append behind the head is merged by x, not tail-appended, so the
  // rows stay sorted and a later region still has a place to go.
  check(live(h, bars(40, 45)), "a live append behind the head (40..44) is accepted");
  check(heldX(h) == [] {
    auto v = xs(40, 45);
    auto t = xs(50, 60);
    v.insert(v.end(), t.begin(), t.end());
    return v;
  }(), "it is merged by x: 40..44, 50..59");
  check(region(h, 0, 10, bars(0, 10)).result.ok() && h.mb.rowCount("bars") == 25,
        "and a region is still accepted");

  // No manifest: refused, naming loadManifest.
  Host none;
  check(none.mb.registerStreamSchema(schema(false)).ok(), "schema without a manifest");
  r = region(none, 0, 10, bars(0, 2));
  check(!r.result.ok() && has(r.result.message, "loadManifest"), "no manifest is refused");

  // A schema with no source on it.
  Host unbound;
  check(unbound.mb.registerStreamSchema(schema(false)).ok(), "schema");
  const std::string other = R"({"version":"dc-manifest/1","id":"x",
"data":{"sources":[{"id":"cols","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"scales":[{"id":"sx","type":"linear","domain":[0,10],"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"p","type":"point","from":"cols","pipeline":"points@1",
  "encoding":{"x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"y"}}}],
"fit":[{"type":"fit.fixed@1","scale":"sy","min":0,"max":1}]})";
  check(unbound.mb.load(other).ok(), "a manifest with only a columns source");
  r = region(unbound, 0, 10, bars(0, 2));
  check(!r.result.ok() && has(r.result.message, "no source"), "an unbound stream is refused");
  ev = unbound.mb.evictOutside("cols", 0, 1);
  check(!ev.result.ok() && has(ev.result.message, "no x lane"),
        "a columns source has no x lane to evict by");
}

void testIdempotent() {
  std::printf("E. a region is authoritative for its x values\n");
  const std::string m = manifest(kLiteralX, kFixedY);
  Host h, ref;
  check(h.setup(m) && ref.setup(m), "loads");
  check(live(h, bars(0, 40)) && live(ref, bars(0, 40)), "0..39 live");
  h.store.settle();
  auto r = region(h, 10, 20, bars(10, 20));
  check(r.result.ok() && r.replacedRows == 10 && h.mb.rowCount("bars") == 40,
        "re-ingesting [10,20) replaces 10 rows and adds none");
  const std::string d = sameDrawItems(ref, h);
  check(d.empty(), "draw items unchanged" + (d.empty() ? "" : ": " + d));
  // A corrected bar replaces the held one at its x.
  auto fix = bars(15, 16);
  fix[0].c = fix[0].o + 9.0f;
  fix[0].h = std::max(fix[0].h, fix[0].c);
  r = region(h, 15, 16, fix);
  check(r.result.ok() && r.firstChangedRow == 15 && h.mb.rowCount("bars") == 40,
        "a corrected bar at x=15 replaces row 15 only");
  const std::string f = sameAsFullBuild(h);
  check(f.empty(), "store == full build" + (f.empty() ? "" : ": " + f));
}

// Review regressions (ENC-1717): a region PAST the head, then live frames that
// land behind it; and a region refused by reconcile() leaving the view as it was.
void testReviewRegressions() {
  std::printf("G. a region past the head, then live behind it\n");
  const std::string m = manifest(kLiteralX, kFixedY);
  Host h, ref;
  check(h.setup(m) && ref.setup(m), "loads");
  check(live(h, bars(0, 10)), "live 0..9");
  check(region(h, 50, 60, bars(50, 60)).result.ok(), "region [50,60) past the head");
  h.store.settle();
  check(live(h, bars(10, 12)), "live 10..11 (behind the region)");
  check(heldX(h) == [] {
    auto v = xs(0, 12);
    auto t = xs(50, 60);
    v.insert(v.end(), t.begin(), t.end());
    return v;
  }(), "rows stay sorted: 0..11, 50..59");
  check(!h.store.fullPending(vb(0)) && h.store.firstDirty(vb(0)) == 10u * 24u,
        "the merge re-encodes candles only from row 10 (first dirty " +
            std::to_string(h.store.firstDirty(vb(0))) + ")");
  check(live(ref, bars(0, 12)) && live(ref, bars(50, 60)), "reference in x order");
  std::string d = sameDrawItems(ref, h);
  check(d.empty(), "draw items == in x order" + (d.empty() ? "" : ": " + d));
  check(region(h, 20, 30, bars(20, 30)).result.ok(), "a later region is still accepted");
  // A frame whose own records are out of order is merged too.
  Host o, oref;
  check(o.setup(m) && oref.setup(m), "loads");
  auto shuffled = bars(0, 10);
  std::swap(shuffled[2], shuffled[7]);
  check(live(o, shuffled) && live(oref, bars(0, 10)), "a frame with records 7 and 2 swapped");
  check(heldX(o) == xs(0, 10), "is held sorted");
  d = sameDrawItems(oref, o);
  check(d.empty(), "and draws as in order" + (d.empty() ? "" : ": " + d));

  std::printf("G2. a refused region changes nothing (reconcile before rowsChanged)\n");
  Host q;
  check(q.setup(manifest(kAutoX, kFixedY)), "loads");
  check(live(q, bars(50, 51)), "one row: the line marks have no segment, so are unwired");
  const std::string view0 = q.mb.viewportJson();
  const auto dom0 = q.mb.manifest()->scale("sx")->domain();
  // Squat the lineAA mark's vertex buffer id with a control-path buffer.
  check(q.cp.applyJsonText(R"({"cmd":"createBuffer","id":)" + std::to_string(vb(1)) +
                           R"(,"byteLength":0})")
            .ok,
        "a control-path buffer squats the lineAA mark's reserved id");
  auto r = region(q, 0, 10, bars(0, 10));
  check(!r.result.ok() && has(r.result.message, "reserved manifest range"),
        "the region is refused by name: " + r.result.message);
  const auto dom1 = q.mb.manifest()->scale("sx")->domain();
  check(q.mb.viewportJson() == view0, "the view is unchanged: " + q.mb.viewportJson());
  check(dom1.empty == dom0.empty && dom1.min == dom0.min && dom1.max == dom0.max,
        "the X auto-domain is unchanged");
  check(heldX(q) == xs(50, 51) && q.mb.discoveredExtents("bars").size() == 1,
        "rows and extents are unchanged");
}

// ENC-1721 interplay: latestPerBucket rewrites a held bucket's row BY ROW INDEX
// (a lazily built x -> row index). A region moves rows, so the index must not
// survive it; and a late frame that both rewrites a held bucket and lands behind
// the tail goes through the merge, which must apply the rewrite.
void testLatestPerBucket() {
  std::printf("H. consume latestPerBucket + regions\n");
  const std::string m = manifest(kLiteralX, kFixedY, "", "latestPerBucket");
  Host h, ref;
  check(h.setup(m) && ref.setup(m), "loads with consume latestPerBucket");
  check(live(h, bars(50, 60)), "live 50..59");
  check(live(h, bars(60, 61)), "live 60 (its call indexes x -> row over rows 0..9)");
  check(region(h, 0, 10, bars(0, 10)).result.ok(), "region [0,10): rows 50..60 move to 10..20");
  Bar fix = bar(55);
  fix.c = fix.o + 7.0f;
  fix.h = std::max(fix.h, fix.c);
  check(live(h, {fix}), "a corrected bar for the held bucket x=55");
  check(h.mb.rowCount("bars") == 21, "it rewrote a row, appended none");
  Bar fix5 = bar(5);
  fix5.c = fix5.o - 6.0f;
  fix5.l = std::min(fix5.l, fix5.c);
  check(live(h, {fix5}), "a corrected bar for x=5, a bucket the REGION brought");
  check(h.mb.rowCount("bars") == 21,
        "it rewrote that row too, appended none (" + std::to_string(h.mb.rowCount("bars")) + ")");
  auto want = bars(0, 10);
  want[5] = fix5;
  for (const Bar& b : bars(50, 61)) want.push_back(b.x == 55.0f ? fix : b);
  check(live(ref, want), "reference: the final bars in x order");
  std::string d = sameDrawItems(ref, h);
  check(d.empty(), "x=55 was rewritten at its row after the move (not row 5)" +
                       (d.empty() ? "" : ": " + d));

  // One frame that rewrites a held bucket AND brings a new one behind the tail.
  Host g, gref;
  check(g.setup(m) && gref.setup(m), "loads");
  check(live(g, bars(0, 10)) && region(g, 50, 60, bars(50, 60)).result.ok(),
        "live 0..9, region [50,60) past the head");
  Bar fix3 = bar(3);
  fix3.o = fix3.l;  // a different open
  check(live(g, {fix3, bar(10), bar(11)}), "a frame: rewrite x=3, new x=10,11 (behind 50..59)");
  auto want2 = bars(0, 12);
  want2[3] = fix3;
  for (const Bar& b : bars(50, 60)) want2.push_back(b);
  check(live(gref, want2), "reference in x order");
  check(heldX(g) == [] {
    auto v = xs(0, 12);
    auto t = xs(50, 60);
    v.insert(v.end(), t.begin(), t.end());
    return v;
  }(), "rows sorted 0..11, 50..59");
  d = sameDrawItems(gref, g);
  check(d.empty(), "the merge applied the rewrite" + (d.empty() ? "" : ": " + d));
}

void testStreamingStateRefolds() {
  std::printf("F. O(delta) state refolds on a non-append change\n");
  // Lifetime fit + auto-domained X: after a region before the head and after an
  // eviction, the fit and the X domain equal a fresh build over the same rows.
  const std::string m = manifest(kAutoX, kLifetimeY);
  Host h;
  check(h.setup(m), "loads");
  check(live(h, bars(60, 100)), "live 60..99");
  check(region(h, 0, 60, bars(0, 60)).result.ok(), "region [0,60) before the head");
  auto same = [&](const char* when) {
    dc::Manifest ref;
    ref.load(h.mb.manifestJson());
    ref.build(h.mb.columnSource());
    const auto* a = h.mb.manifest()->fit("sy");
    const auto* b = ref.fit("sy");
    check(a && b && a->lo == b->lo && a->hi == b->hi,
          std::string(when) + ": fit.lifetime@1 [lo,hi] == a fresh build's");
    const auto& da = h.mb.manifest()->scale("sx")->domain();
    const auto& db = ref.scale("sx")->domain();
    check(da.min == db.min && da.max == db.max && !da.empty,
          std::string(when) + ": the auto-domain X == a fresh build's [" +
              std::to_string(da.min) + "," + std::to_string(da.max) + "]");
  };
  same("after the region");
  check(h.mb.evictOutside("bars", 70, 80).result.ok(), "evict to [70,80)");
  same("after the eviction (extremes outside the bound are forgotten)");

  // follow.live@1: a region is not an append, so it does not resume following.
  std::printf("F2. follow.live@1 and a region\n");
  Host f;
  check(f.setup(manifest(kLiteralX, kFixedY, R"(,"follow":{"type":"follow.live@1"})"),
                /*live=*/true),
        "a live stream with follow.live@1 loads");
  check(live(f, bars(100, 200)), "live 100..199");
  check(f.mb.setViewportInput(R"({"op":"zoom","factor":4})").ok() &&
            f.mb.setViewportInput(R"({"op":"pan","dx":-1})").ok(),
        "zoom + pan back");
  check(!has(f.mb.viewportJson(), R"("following":true)"), "panned: not following");
  check(region(f, 0, 100, bars(0, 100)).result.ok(), "region [0,100) before the head");
  check(!has(f.mb.viewportJson(), R"("following":true)"),
        "still not following after the region: " + f.mb.viewportJson());
  check(has(f.mb.viewportJson(), R"("extent":[0,199])"),
        "the view's discovered extent covers the region: " + f.mb.viewportJson());
  check(live(f, bars(200, 201)), "a live append");
  check(has(f.mb.viewportJson(), R"("following":true)"), "follow.live@1 resumes on the append");
}

}  // namespace

int main() {
  testRegionBeforeHead(kLiteralX, "literal X (tail-only re-encode)", /*expectTail=*/true);
  testRegionBeforeHead(kAutoX, "auto-domained X (already spanning the gap)",
                       /*expectTail=*/true);
  testRegionWidens();
  testExtents();
  testEviction();
  testRefusals();
  testIdempotent();
  testStreamingStateRefolds();
  testReviewRegressions();
  testLatestPerBucket();
  std::printf("%s (%d failure%s)\n", g_fail ? "FAILED" : "OK", g_fail, g_fail == 1 ? "" : "s");
  return g_fail ? 1 : 0;
}
