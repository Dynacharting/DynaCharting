// ENC-1718 — the discover.* units: manifest-declared pan behaviour and
// viewport-driven rediscovery (manifest-view-plan SPEC D10, §2.3; D5, D8).
//
// The policy over ENC-1717's mechanism (ingestRegion / evictOutside /
// discoveredExtents), through ManifestSceneBinding — the same code the wasm
// host's takeRegionRequests / ingestRegion marshal (validate-node.mjs drives
// those).
//
// What it proves:
//   A. discover.onEnter@1: a pan INSIDE discovered space queues no request and
//      leaves every vertex byte as it was; a pan PAST the discovered edge
//      queues exactly one request, for exactly the uncovered bars; a request in
//      flight is not repeated; ingestRegion makes the region render (the store
//      equals one full build); an empty reply is discovered-and-empty.
//   B. follow.live@1 + discover.bound@1 is a sliding window: old space is
//      evicted, the newest bars are kept, and the view follows — with no
//      window code (there is none to call). With onEnter as well, streaming
//      queues nothing once the view is past the stream's start.
//   C. A live bar discovers its whole bar [x, x+1): live 0..99 and a region
//      [100, 110) are one discovered interval (ENC-1717's open question).
//   D. Control: without discover.onEnter@1 a pan past the edge is clamped to
//      the rows held and queues nothing.
//   E. Refusals, by name: a param absent from the catalogue, an unknown
//      discover unit, a non-stream source, a duplicate unit, a mark placing x
//      by another field, and a stream schema with no time basis.
#include "dc/commands/CommandProcessor.hpp"
#include "dc/manifest/ManifestSceneBinding.hpp"
#include "dc/render/CpuBufferStore.hpp"
#include "dc/scene/ResourceRegistry.hpp"
#include "dc/scene/Scene.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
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

std::string schema(bool timeBasis = true) {
  return std::string(R"JSON({"name":"bars","kind":"ohlc-bars","fields":[
  {"name":"o","dtype":"STREAM_FIELD_DTYPE_FLOAT32"},{"name":"h","dtype":"STREAM_FIELD_DTYPE_FLOAT32"},
  {"name":"l","dtype":"STREAM_FIELD_DTYPE_FLOAT32"},{"name":"c","dtype":"STREAM_FIELD_DTYPE_FLOAT32"}],)JSON") +
         (timeBasis ? R"("timeBasis":{"baseMs":"1764460800000","periodMs":"60000","epochKnown":true},)"
                    : "") +
         R"("live":true,"bufferId":7})";
}

// A candle chart on a literal 50-bar X domain (so a followed window is 50 bars
// wide), Y fixed, following live. `discover` is the discover section's body.
std::string manifest(const std::string& discover, const std::string& follow = "follow.live@1",
                     const std::string& xField = "x") {
  std::string m = R"({"version":"dc-manifest/1","id":"enc1718",
"data":{"sources":[{"id":"bars","type":"stream","stream":"bars","fields":["o","h","l","c"],
  "consume":"append"},
  {"id":"plain","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"scales":[{"id":"sx","type":"linear","domain":[0,50],"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"candles","type":"candle","from":"bars","pipeline":"instancedCandle@1",
  "encoding":{"x":{"scale":"sx","field":")" + xField + R"("},
    "yOpen":{"scale":"sy","field":"o"},"yClose":{"scale":"sy","field":"c"},
    "yHigh":{"scale":"sy","field":"h"},"yLow":{"scale":"sy","field":"l"},"width":{"value":0.002}}}],
"fit":[{"type":"fit.fixed@1","scale":"sy","min":0,"max":200}],
"follow":{"type":")" + follow + R"("})";
  if (!discover.empty()) m += R"(,"discover":)" + discover;
  return m + "}";
}
const std::string kOnEnter = R"([{"type":"discover.onEnter@1","source":"bars"}])";

struct Host {
  dc::Scene scene;
  dc::ResourceRegistry reg;
  dc::CommandProcessor cp{scene, reg};
  dc::CpuBufferStore store;
  dc::ManifestSceneBinding mb{cp, scene, store};
  dc::ManifestResult setup(const std::string& m) {
    dc::ManifestResult r = mb.registerStreamSchema(schema());
    if (!r.ok()) return r;
    return mb.load(m);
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
std::vector<Bar> bars(int from, int to) {
  std::vector<Bar> out;
  for (int i = from; i < to; ++i) out.push_back(bar(i));
  return out;
}
void putF32(std::vector<std::uint8_t>& b, float f) {
  std::uint8_t raw[4];
  std::memcpy(raw, &f, 4);
  b.insert(b.end(), raw, raw + 4);
}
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
bool live(Host& h, const std::vector<Bar>& bs) {
  const auto rec = records(bs);
  std::vector<std::uint8_t> f{1};
  for (std::uint32_t v : {7u, 0u, static_cast<std::uint32_t>(rec.size())})
    for (int i = 0; i < 4; ++i) f.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
  f.insert(f.end(), rec.begin(), rec.end());
  return h.mb.ingestFrame(f.data(), f.size()).result.ok();
}
dc::ManifestSceneBinding::RegionResult region(Host& h, double x0, double x1,
                                              const std::vector<Bar>& bs) {
  const auto r = records(bs);
  return h.mb.ingestRegion("bars", x0, x1, r.data(), r.size());
}
dc::ManifestResult pan(Host& h, double dx) {
  dc::ViewportInput in;
  in.op = dc::ViewportInput::Op::Pan;
  in.dx = dx;
  return h.mb.setViewportInput(in);
}

const dc::Id kVb = dc::ManifestSceneBinding::kIdBase + 16 + 2;  // the candles' vertex buffer
std::vector<std::uint8_t> vbytes(const Host& h) {
  const auto n = h.store.getCpuDataSize(kVb);
  const auto* p = h.store.getCpuData(kVb);
  return p ? std::vector<std::uint8_t>(p, p + n) : std::vector<std::uint8_t>{};
}
// The candles DRAW what one full build over the binding's columns, with the
// same view, draws. Byte equality is not the oracle here: a followed or panned
// view encodes x against a sticky X reference (ENC-1698) that a fresh build
// anchors elsewhere, and the view transform makes up the difference. So compare
// what is SHOWN: each candle6 instance [x, o, h, l, c, halfWidth] with x taken
// through its manifest's view transform (shown = sx * encoded + tx).
std::string sameAsFullBuild(const Host& h) {
  dc::Manifest ref;
  if (!ref.load(h.mb.manifestJson()).ok()) return "reference load";
  ref.setViewInput(h.mb.manifest()->viewInput());
  if (!ref.build(h.mb.columnSource(), dc::ManifestSceneBinding::kIdBase + 16).ok())
    return "reference build";
  const dc::CompiledMark* cm = ref.compiledMark("candles");
  if (!cm) return "no reference candles";
  const auto& bytes = cm->result.bytes;
  const auto size = h.store.getCpuDataSize(kVb);
  if (size != bytes.size())
    return "size " + std::to_string(size) + " vs the full build's " + std::to_string(bytes.size());
  const auto ta = h.mb.manifest()->view().transform, tb = ref.view().transform;
  const float* a = reinterpret_cast<const float*>(h.store.getCpuData(kVb));
  const float* b = reinterpret_cast<const float*>(bytes.data());
  for (std::size_t i = 0; i < size / 24; ++i) {
    const double xa = ta.sx * a[6 * i] + ta.tx, xb = tb.sx * b[6 * i] + tb.tx;
    if (std::fabs(xa - xb) > 1e-4) return "instance " + std::to_string(i) + ": shown x differs";
    for (int l = 1; l < 6; ++l)
      if (std::fabs(a[6 * i + l] - b[6 * i + l]) > 1e-5)
        return "instance " + std::to_string(i) + ": lane " + std::to_string(l) + " differs";
  }
  return "";
}
std::vector<float> heldX(const Host& h) {
  const auto id = *h.mb.manifest()->columnBufferId("bars", "x");
  const auto src = h.mb.columnSource();
  const std::size_t n = src.size(id) / 4;
  std::vector<float> out(n);
  if (n) std::memcpy(out.data(), src.data(id), 4 * n);
  return out;
}
std::string fmt(const std::vector<dc::ManifestSceneBinding::XInterval>& e) {
  std::string s;
  for (const auto& iv : e) {
    char buf[96];
    std::snprintf(buf, sizeof buf, "[%g,%g)", iv.x0, iv.x1);
    s += buf;
  }
  return s.empty() ? "(none)" : s;
}
std::string fmtq(const std::vector<dc::ManifestSceneBinding::RegionRequest>& q) {
  std::string s;
  for (const auto& r : q) {
    char buf[160];
    std::snprintf(buf, sizeof buf, "{%s/%s [%g,%g)}", r.source.c_str(), r.stream.c_str(), r.x0,
                  r.x1);
    s += buf;
  }
  return s.empty() ? "(none)" : s;
}

// ---------------------------------------------------------------------------
void testRediscover() {
  std::printf("A. discover.onEnter@1: pan inside / past the discovered edge\n");
  Host h;
  const auto lr = h.setup(manifest(kOnEnter));
  check(lr.ok(), "loads with discover.onEnter@1 [" + lr.message + "]");
  check(live(h, bars(0, 100)), "live bars 0..99 ingest");
  check(fmt(h.mb.discoveredExtents("bars")) == "[0,100)",
        "discovered [0,100) [" + fmt(h.mb.discoveredExtents("bars")) + "]");
  check(h.mb.queuedRegionRequests() == 0 && h.mb.regionsInFlight("bars").empty(),
        "nothing asked: no request before data (the window was a placeholder domain), and "
        "the first frame's view is all discovered");
  const auto& v0 = h.mb.manifest()->view();
  check(v0.following && v0.x0 == 49 && v0.x1 == 99,
        "following: window [49,99] [" + h.mb.viewportJson() + "]");

  // Inside discovered space: transform only.
  const auto before = vbytes(h);
  const auto ver = h.store.getCpuDataVersion(kVb);
  check(!before.empty(), "candles have vertex bytes");
  check(pan(h, -0.4).ok(), "pan dx -0.4 (inside discovered space)");
  check(h.mb.manifest()->view().x0 == 29, "window moved to [29,79]");
  check(h.mb.queuedRegionRequests() == 0, "inside discovered space: NO region request");
  check(vbytes(h) == before && h.store.getCpuDataVersion(kVb) == ver,
        "inside discovered space: vertex bytes unchanged (store version unchanged)");

  // Past the edge: exactly one request for exactly the uncovered bars.
  check(pan(h, -1.5).ok(), "pan dx -1.5 (past the left edge)");
  const auto& v1 = h.mb.manifest()->view();
  check(v1.x0 == -46 && v1.x1 == 4,
        "the window is NOT clamped to held rows: [-46,4] [" + h.mb.viewportJson() + "]");
  auto q = h.mb.takeRegionRequests();
  check(q.size() == 1 && q[0].source == "bars" && q[0].stream == "bars" && q[0].x0 == -46 &&
            q[0].x1 == 0,
        "exactly one request: bars [-46,0) [" + fmtq(q) + "]");
  check(h.mb.queuedRegionRequests() == 0, "takeRegionRequests drains the queue");

  // In flight is not repeated; only the newly uncovered bars are asked for.
  check(pan(h, -0.1).ok(), "pan dx -0.1 further left");
  q = h.mb.takeRegionRequests();
  check(q.size() == 1 && q[0].x0 == -51 && q[0].x1 == -46,
        "only the newly uncovered [-51,-46) is requested, not [-46,0) again [" + fmtq(q) + "]");
  check(q.size() == 1 && q[0].id > 1, "request ids increase");
  check(pan(h, 0.0).ok() && h.mb.queuedRegionRequests() == 0, "no move: no request");

  // The reply renders.
  const std::size_t rows0 = h.mb.rowCount("bars");
  const auto rr = region(h, -46, 0, bars(-46, 0));
  check(rr.result.ok() && h.mb.rowCount("bars") == rows0 + 46,
        "ingestRegion [-46,0) adds its 46 bars [" + rr.result.message + "]");
  const std::string full = sameAsFullBuild(h);
  check(full.empty(), "the region renders: store == one full build [" + full + "]");
  const dc::Geometry* g = h.scene.getGeometry(kVb - 2);
  check(g && g->vertexCount == h.mb.rowCount("bars"),
        "one candle instance per held row (" + std::to_string(g ? g->vertexCount : 0) + ")");
  check(fmt(h.mb.regionsInFlight("bars")) == "[-51,-46)",
        "the answered request left the in-flight set [" + fmt(h.mb.regionsInFlight("bars")) + "]");

  // An empty reply: discovered-and-empty — no rows, no error, no re-request.
  const auto er = region(h, -51, -46, {});
  check(er.result.ok() && er.ingestedRecords == 0, "an empty reply is accepted");
  check(fmt(h.mb.discoveredExtents("bars")) == "[-51,100)",
        "and discovered: [-51,100) [" + fmt(h.mb.discoveredExtents("bars")) + "]");
  check(pan(h, 0.02).ok() && h.mb.queuedRegionRequests() == 0,
        "panning over discovered-and-empty space queues nothing");
  check(h.mb.regionsInFlight("bars").empty(), "nothing in flight");

  // The JSON form the wasm export returns.
  check(pan(h, -0.5).ok(), "pan further left again");
  const std::string js = h.mb.takeRegionRequestsJson();
  check(has(js, R"("source":"bars","stream":"bars","x0":)") && js.front() == '[' &&
            js.back() == ']',
        "takeRegionRequestsJson: [{id,source,stream,x0,x1}] [" + js + "]");
  check(h.mb.takeRegionRequestsJson() == "[]", "and it drains the queue");

  // A reset resumes following at the newest bar (inside discovered space).
  dc::ViewportInput reset;
  check(h.mb.setViewportInput(reset).ok() && h.mb.manifest()->view().x1 == 99 &&
            h.mb.queuedRegionRequests() == 0,
        "reset: back to [49,99], nothing to request");
}

void testSlidingWindow() {
  std::printf("B. follow.live@1 + discover.bound@1 (+ onEnter) = a sliding window\n");
  const std::string disc = R"([{"type":"discover.onEnter@1","source":"bars"},
                              {"type":"discover.bound@1","source":"bars","extent":100}])";
  Host h;
  const auto lr = h.setup(manifest(disc));
  check(lr.ok(), "loads [" + lr.message + "]");
  std::size_t maxRows = 0, evictions = 0, requests = 0, prev = 0;
  for (int i = 0; i < 300; ++i) {  // one bar per frame, like a live stream
    if (!live(h, bars(i, i + 1))) check(false, "live frame at " + std::to_string(i));
    const std::size_t n = h.mb.rowCount("bars");
    if (n < prev) ++evictions;
    prev = n;
    maxRows = std::max(maxRows, n);
    const auto q = h.mb.takeRegionRequests();
    if (i == 0)
      check(q.size() == 1 && q[0].x0 == -50 && q[0].x1 == 0,
            "the first bar asks for the backfill in view, [-50,0) [" + fmtq(q) + "]");
    else
      requests += q.size();
  }
  const auto xs = heldX(h);
  check(!xs.empty() && xs.back() == 299.0f, "the newest bar (299) is kept");
  check(xs.size() >= 100 && xs.size() <= 125,
        "the newest 100..125 bars are held, not half the bound (" + std::to_string(xs.size()) + ")");
  check(!xs.empty() && xs.front() >= 175.0f, "old bars are evicted (oldest held " +
                                                 std::to_string(xs.empty() ? -1.0f : xs.front()) + ")");
  check(maxRows <= 126, "rows never exceed 1.25 x the bound (max " + std::to_string(maxRows) + ")");
  check(evictions >= 7 && evictions <= 9,
        "hysteresis: ~one eviction per 25 bars, not one per bar (" + std::to_string(evictions) +
            " evictions over 300 bars)");
  const auto ext = h.mb.discoveredExtents("bars");
  check(ext.size() == 1 && ext[0].x1 == 300 && ext[0].x0 == xs.front(),
        "discovered = exactly the held bars [" + fmt(ext) + "]");
  const auto& v = h.mb.manifest()->view();
  check(v.following && v.x1 == 299, "still following the newest bar");
  const std::string full = sameAsFullBuild(h);
  check(full.empty(), "draws what one full build of the kept rows draws [" + full + "]");
  check(requests == 0, "after that, following the stream asks for nothing (" +
                           std::to_string(requests) + ")");

  // Back to live after the newest bars were evicted: the pin is the live edge.
  for (int k = 0; k < 6; ++k) {
    check(pan(h, -1.0).ok(), "pan back one window");
    for (const auto& q : h.mb.takeRegionRequests())
      region(h, q.x0, q.x1, bars(static_cast<int>(q.x0), static_cast<int>(q.x1)));
  }
  check(heldX(h).empty() || heldX(h).back() < 299.0f, "(setup) the newest bars were evicted");
  dc::ViewportInput reset;
  check(h.mb.setViewportInput(reset).ok(), "reset");
  const auto& vr = h.mb.manifest()->view();
  check(vr.following && vr.x1 == 299, "reset pins to the live edge (299), not the newest held bar [" +
                                          h.mb.viewportJson() + "]");
  const auto q = h.mb.takeRegionRequests();
  check(q.size() == 1 && q[0].x1 == 300, "and rediscovers it [" + fmtq(q) + "]");
}

void testReplies() {
  std::printf("F. a reply retires what it answers; the rest is asked again\n");
  Host h;
  check(h.setup(manifest(kOnEnter)).ok(), "loads");
  check(live(h, bars(0, 100)), "live 0..99");
  check(pan(h, -1.5).ok(), "pan to [-26,24]");
  auto q = h.mb.takeRegionRequests();
  check(q.size() == 1 && q[0].x0 == -26 && q[0].x1 == 0, "request [-26,0) [" + fmtq(q) + "]");
  // A partial reply: [-20,0) of [-26,0).
  check(region(h, -20, 0, bars(-20, 0)).result.ok(), "partial reply [-20,0)");
  q = h.mb.takeRegionRequests();
  check(q.size() == 1 && q[0].x0 == -26 && q[0].x1 == -20,
        "the unanswered [-26,-20) is asked again at once [" + fmtq(q) + "]");
  // A refused reply (a record outside its region).
  const auto bad = region(h, -26, -20, bars(-20, -19));
  check(!bad.result.ok(), "a reply with x outside its region is refused");
  check(h.mb.regionsInFlight("bars").empty(), "...and retires the request it answered");
  check(pan(h, 0.0).ok(), "the next view change");
  q = h.mb.takeRegionRequests();
  check(q.size() == 1 && q[0].x0 == -26 && q[0].x1 == -20, "asks again [" + fmtq(q) + "]");
  // Bound without onEnter is refused: evicted space could never come back.
  Host b;
  const auto r = b.setup(manifest(R"([{"type":"discover.bound@1","source":"bars","extent":100}])"));
  check(!r.ok() && has(r.message, "discover.onEnter@1"),
        "discover.bound@1 without discover.onEnter@1 is refused naming it [" + r.message + "]");
}

void testBarRule() {
  std::printf("C. a live bar discovers its whole bar [x, x+1)\n");
  Host h;
  check(h.setup(manifest(kOnEnter)).ok(), "loads");
  check(live(h, bars(0, 100)), "live 0..99");
  check(region(h, 100, 110, {}).result.ok(), "region [100,110) (empty)");
  check(fmt(h.mb.discoveredExtents("bars")) == "[0,110)",
        "one interval, no sliver at (99,100) [" + fmt(h.mb.discoveredExtents("bars")) + "]");
}

void testClampWithoutOnEnter() {
  std::printf("D. control: no discover.onEnter@1 -> clamped, no request\n");
  Host h;
  check(h.setup(manifest("")).ok(), "loads with no discover section");
  check(live(h, bars(0, 100)), "live 0..99");
  check(pan(h, -1.9).ok(), "pan dx -1.9");
  check(h.mb.manifest()->view().x0 == 0, "clamped to the rows held (x0 = 0) [" +
                                             h.mb.viewportJson() + "]");
  check(h.mb.queuedRegionRequests() == 0 && h.mb.takeRegionRequests().empty(),
        "and no region request");
}

void testRefusals() {
  std::printf("E. refusals name what they refuse\n");
  {
    Host h;
    const auto r = h.setup(manifest(R"([{"type":"discover.bound@1","source":"bars","extnt":5}])"));
    check(!r.ok() && has(r.message, "extnt"),
          "a discover param absent from the catalogue fails loadManifest naming it [" +
              r.message + "]");
  }
  {
    Host h;
    const auto r = h.setup(manifest(R"([{"type":"discover.bound@1","source":"bars"}])"));
    check(!r.ok() && has(r.message, "extent"), "a missing required param is named [" +
                                                    r.message + "]");
  }
  {
    Host h;
    const auto r = h.setup(manifest(R"([{"type":"discover.window@1","source":"bars"}])"));
    check(!r.ok() && has(r.message, "discover.window@1") && has(r.message, "discover.onEnter@1"),
          "there is no window unit: discover.window@1 is unknown [" + r.message + "]");
  }
  {
    Host h;
    const auto r = h.setup(manifest(R"([{"type":"discover.onEnter@1","source":"plain"}])"));
    check(!r.ok() && has(r.message, "plain") && has(r.message, "source.stream@1"),
          "a non-stream source is refused [" + r.message + "]");
  }
  {
    Host h;
    const auto r = h.setup(manifest(R"([{"type":"discover.onEnter@1","source":"nope"}])"));
    check(!r.ok() && has(r.message, "nope"), "an unknown source is refused [" + r.message + "]");
  }
  {
    Host h;
    const auto r = h.setup(manifest(R"([{"type":"discover.onEnter@1","source":"bars"},
                                        {"type":"discover.onEnter@1","source":"bars"}])"));
    check(!r.ok() && has(r.message, "already has"), "a duplicate unit is refused [" +
                                                        r.message + "]");
  }
  {
    Host h;
    const auto r = h.setup(manifest(kOnEnter, "follow.live@1", "o"));
    check(!r.ok() && has(r.message, "field 'o'"),
          "a mark placing x by another field is refused [" + r.message + "]");
  }
  {
    Host h;  // schema with no time basis, registered first
    check(h.mb.registerStreamSchema(schema(false)).ok(), "an unbucketed schema registers alone");
    const auto r = h.mb.load(manifest(kOnEnter));
    check(!r.ok() && has(r.message, "timeBasis") && has(r.message, "discover"),
          "a stream with no time basis cannot be discovered (load) [" + r.message + "]");
  }
  {
    Host h;  // manifest first, then a schema with no time basis
    check(h.mb.load(manifest(kOnEnter)).ok(), "loads before any schema");
    const auto r = h.mb.registerStreamSchema(schema(false));
    check(!r.ok() && has(r.message, "timeBasis"),
          "a stream with no time basis cannot be discovered (schema) [" + r.message + "]");
  }
  {
    Host h;  // no schema: nothing can answer, so nothing is asked
    check(h.mb.load(manifest(kOnEnter)).ok() && h.mb.queuedRegionRequests() == 0,
          "no request before the stream's schema is registered");
    check(h.mb.registerStreamSchema(schema()).ok() && h.mb.queuedRegionRequests() == 0,
          "nor after it, before any data: the window is still a placeholder");
    check(live(h, bars(1000, 1001)), "the first live bar arrives at 1000");
    const auto q = h.mb.takeRegionRequests();
    check(q.size() == 1 && q[0].x0 == 950 && q[0].x1 == 1000,
          "it asks for the backfill in view, [950,1000) [" + fmtq(q) + "]");
  }
}

}  // namespace

int main() {
  std::printf("=== ENC-1718: discover.* units ===\n");
  testRediscover();
  testSlidingWindow();
  testReplies();
  testBarRule();
  testClampWithoutOnEnter();
  testRefusals();
  std::printf("=== ENC-1718 Results: %s (%d failed) ===\n", g_fail ? "FAIL" : "PASS", g_fail);
  return g_fail ? 1 : 0;
}
