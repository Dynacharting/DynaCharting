// ENC-1916 — a region reply names the requests it answers, and one for a
// superseded request is ignored (specs/2026-12-01-chart-fill/SPEC.md D-q, D-s
// (iii); the race ENC-1884 left, LIMITATIONS.md DC-L-1884 (6)).
//
// The race, exactly as the ticket states it:
//   1. a request R1 is taken and its reply starts (a chunk is added);
//   2. the view reloads mid-reply;
//   3. the engine asks the same region again (R2);
//   4. the old reply's tail lands after the re-ask (its chunk, then its
//      answer), and R2's reply then fails (is never answered).
// Unnamed, step 4 marked R2's space discovered with no rows held there and
// retired R2, so the engine never asked for it again: a permanent hole.
//
// What it proves:
//   A. (acceptance) Named, the stale chunk and answer are ignored (`stale`),
//      nothing merged, retired or discovered; R2 stays open and in flight and
//      its space undiscovered, so R2's re-sent reply fills it.
//      `--unnamed` runs the same steps through the calls without ids — the
//      engine before ENC-1916 — and must FAIL, with exactly the checks the
//      race breaks (registered as dc_enc1916_region_req_id_unnamed).
//   B. A named answer retires exactly its open requests: two requests in
//      flight, an answer naming one over both their ranges discovers only the
//      named one's space and leaves the other in flight; naming both (and a
//      closed id) answers both.
//   C. What closes a request and what does not: an answer closes it; a load
//      closes every request; live data covering its space does NOT (its
//      chunks still merge).
//   D. Named ingestRegionRanges == named chunks + named answer.
//   E. Refusals, by name, with nothing changed: no id, a malformed id list.
//   F. Review findings: a named answer keeps another open request's chunks
//      held; an unnamed answer closes a request live data already covered.

#include "dc/commands/CommandProcessor.hpp"
#include "dc/manifest/KeyedRecords.hpp"
#include "dc/manifest/ManifestSceneBinding.hpp"
#include "dc/manifest/StreamSchema.hpp"
#include "dc/render/CpuBufferStore.hpp"
#include "dc/scene/ResourceRegistry.hpp"
#include "dc/scene/Scene.hpp"

#include <cstdint>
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

struct Host {
  dc::Scene scene;
  dc::ResourceRegistry reg;
  dc::CommandProcessor cp{scene, reg};
  dc::CpuBufferStore store;
  dc::ManifestSceneBinding mb{cp, scene, store};
};

struct W {
  std::vector<std::uint8_t> b;
  void u(std::uint64_t v, int n) {
    for (int i = 0; i < n; ++i) b.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
  }
  void i64(std::int64_t v) { u(static_cast<std::uint64_t>(v), 8); }
  void i32(std::int32_t v) { u(static_cast<std::uint32_t>(v), 4); }
  void f32(float f) {
    std::uint32_t x;
    std::memcpy(&x, &f, 4);
    u(x, 4);
  }
  void f64(double d) {
    std::uint64_t x;
    std::memcpy(&x, &d, 8);
    u(x, 8);
  }
};
std::vector<std::uint8_t> frame(std::uint32_t bufferId, const std::vector<std::uint8_t>& p) {
  W w;
  w.u(1, 1);
  w.u(bufferId, 4);
  w.u(0, 4);
  w.u(p.size(), 4);
  w.b.insert(w.b.end(), p.begin(), p.end());
  return w.b;
}

// ENC-1884's stream and view: time (int64 ns, COMPACT, one-minute step) x
// price (float64) x side (categorical), one field; discover.onEnter@1.
const std::string kSchema = R"JSON({"name":"tp","kind":"depth-heatmap",
 "fields":[{"name":"size","dtype":"STREAM_FIELD_DTYPE_FLOAT32"}],
 "live":true,"bufferId":9,"recordLayout":"STREAM_RECORD_LAYOUT_KEYED",
 "keys":[{"name":"time","dtype":"STREAM_KEY_DTYPE_INT64","kind":"STREAM_KEY_KIND_ORDERED",
   "grid":{"int64Value":"60000000000"},"eventTime":true,
   "encoding":{"form":"STREAM_KEY_ENCODING_FORM_COMPACT","compact":{
     "base":{"int64Value":"1764460800000000000"},"step":{"int64Value":"60000000000"},
     "countDtype":"STREAM_KEY_COUNT_DTYPE_INT32"}}},
  {"name":"price","dtype":"STREAM_KEY_DTYPE_FLOAT64","kind":"STREAM_KEY_KIND_ORDERED",
   "grid":{"float64Value":0.25},"encoding":{}},
  {"name":"side","dtype":"STREAM_KEY_DTYPE_INT64","kind":"STREAM_KEY_KIND_CATEGORICAL",
   "encoding":{},"labels":["bid","ask"]}]})JSON";
const std::string kManifest = R"({"version":"dc-manifest/1","id":"enc1916",
"data":{"sources":[{"id":"d","type":"stream","stream":"tp","keys":["time","price","side"],
  "fields":["size"],"consume":"latestPerBucket"}]},
"scales":[{"id":"sx","type":"linear","domain":[0,50],"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"m","type":"line","from":"d","pipeline":"line2d@1",
  "encoding":{"x":{"scale":"sx","field":"time"},"y":{"scale":"sy","field":"price"}}}],
"fit":[{"type":"fit.fixed@1","scale":"sy","min":90,"max":110}],
"follow":{"type":"follow.live@1"},
"discover":[{"type":"discover.onEnter@1","source":"d"}]})";

struct Rec {
  std::int32_t n;  // time step
  double price;
  std::int64_t side;
  float size;
  std::int64_t wm;
};
std::vector<std::uint8_t> recs(const std::vector<Rec>& rs) {
  W w;
  for (const auto& r : rs) {
    w.i32(r.n);
    w.f64(r.price);
    w.i64(r.side);
    w.f32(r.size);
    w.i64(r.wm);
  }
  return w.b;
}
// Steps [from, to), two price levels each.
std::vector<Rec> grid(int from, int to, std::int64_t wm = 10) {
  std::vector<Rec> out;
  for (int n = from; n < to; ++n) {
    out.push_back({n, 100.0, 0, 1.0f + static_cast<float>(n % 7), wm});
    out.push_back({n, 100.25, 1, 2.0f + static_cast<float>(n % 5), wm});
  }
  return out;
}
bool live(Host& h, const std::vector<Rec>& rs) {
  const auto f = frame(9, recs(rs));
  return h.mb.ingestFrame(f.data(), f.size()).result.ok();
}
dc::ManifestResult pan(Host& h, double dx) {
  dc::ViewportInput in;
  in.op = dc::ViewportInput::Op::Pan;
  in.dx = dx;
  return h.mb.setViewportInput(in);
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
std::string ids(std::uint64_t a) { return "[" + std::to_string(a) + "]"; }
std::string ids(std::uint64_t a, std::uint64_t b) {
  return "[" + std::to_string(a) + "," + std::to_string(b) + "]";
}
// Any discovered step in [n0, n1)?
bool anyDiscovered(const Host& h, double n0, double n1) {
  for (const auto& e : h.mb.discoveredExtents("d"))
    if (e.x0 < n1 && n0 < e.x1) return true;
  return false;
}
bool allDiscovered(const Host& h, double n0, double n1) {
  for (const auto& e : h.mb.discoveredExtents("d"))
    if (e.x0 <= n0 && e.x1 >= n1) return true;
  return false;
}
bool inFlight(const Host& h, double n0, double n1) {
  for (const auto& e : h.mb.regionsInFlight("d"))
    if (e.x0 < n1 && n0 < e.x1) return true;
  return false;
}
// Answer every queued request EMPTY, naming it.
void drainEmpty(Host& h) {
  for (const auto& q : h.mb.takeRegionRequests())
    (void)h.mb.ingestRegionRanges("tp", dc::keyRangesJson(q.ranges), nullptr, 0, ids(q.id));
}

// Live steps 100..119, the first look answered, then one window back: exactly
// one request in flight.
struct Asked {
  std::uint64_t id{0};
  int n0{0}, n1{0};
  std::string ranges;
  bool ok{false};
};
Asked takeOne(Host& h) {
  Asked a;
  const auto q = h.mb.takeRegionRequests();
  if (q.size() != 1 || q[0].ranges.size() != 1) return a;
  a.id = q[0].id;
  a.n0 = static_cast<int>(q[0].x0);
  a.n1 = static_cast<int>(q[0].x1);
  a.ranges = dc::keyRangesJson(q[0].ranges);
  a.ok = a.n1 - a.n0 >= 4;
  return a;
}
Asked setupAsked(Host& h) {
  if (!h.mb.registerStreamSchema(kSchema).ok() || !h.mb.load(kManifest).ok()) return {};
  if (!live(h, grid(100, 120))) return {};
  drainEmpty(h);
  if (!pan(h, -1.0).ok()) return {};
  return takeOne(h);
}

// ===========================================================================
// A. The four-step race. `named`: through the calls naming their requests.
void testRace(bool named) {
  std::printf("A. the four-step race (%s)\n", named ? "named" : "UNNAMED: the engine before ENC-1916");
  Host h;
  const Asked r1 = setupAsked(h);
  check(r1.ok, "R1 is taken");
  if (!r1.ok) return;
  const int mid = (r1.n0 + r1.n1) / 2;
  auto chunk = [&](const Asked& q, int from, int to, std::int64_t wm) {
    const auto p = recs(grid(from, to, wm));
    return named ? h.mb.addRegionRecords("tp", q.ranges, p.data(), p.size(), ids(q.id))
                 : h.mb.addRegionRecords("tp", q.ranges, p.data(), p.size());
  };
  auto answer = [&](const Asked& q) {
    return named ? h.mb.answerRegion("tp", q.ranges, ids(q.id)) : h.mb.answerRegion("tp", q.ranges);
  };

  // 1. R1's reply starts.
  check(chunk(r1, r1.n0, mid, 5).result.ok(), "1. R1's first chunk is merged");
  // 2. The view reloads mid-reply.
  check(h.mb.load(kManifest).ok() && live(h, grid(100, 120)), "2. the view reloads mid-reply");
  drainEmpty(h);  // the reloaded view's first look
  // 3. The engine asks the same region again.
  check(pan(h, -1.0).ok(), "3. pan back into R1's space");
  const Asked r2 = takeOne(h);
  check(r2.ok && r2.id != r1.id && r2.n0 <= r1.n0 && r2.n1 >= mid,
        "3. the engine re-asks it as R2 (" + std::to_string(r2.n0) + ".." + std::to_string(r2.n1) +
            ")");
  if (!r2.ok) return;
  const std::size_t rows = h.mb.rowCount("d");
  // 4. The old reply's tail lands after the re-ask: its last chunk, its answer.
  const auto late = chunk(r1, mid, r1.n1, 5);
  check(late.result.ok(), "4. R1's late chunk is accepted (not an error)");
  check(h.mb.rowCount("d") == rows, "4. R1's late chunk is NOT merged (rows " +
                                        std::to_string(rows) + " -> " +
                                        std::to_string(h.mb.rowCount("d")) + ")");
  const auto stale = answer(r1);
  check(stale.result.ok(), "4. R1's late answer is accepted (not an error)");
  check(!anyDiscovered(h, r2.n0, r2.n1),
        "4. R1's late answer discovers none of R2's space: " + fmt(h.mb.discoveredExtents("d")));
  check(inFlight(h, r2.n0, r2.n1) && h.mb.regionRequestOpen(r2.id),
        "4. and does not retire R2: in flight " + fmt(h.mb.regionsInFlight("d")));
  if (named) check(late.stale && stale.stale, "4. both are reported stale");
  // ... and R2's reply fails: nothing arrives. The space is still undiscovered
  // and R2 still open, so the host's re-send is answered and fills it.
  const auto p = recs(grid(r2.n0, r2.n1, 7));
  const auto resent = named ? h.mb.ingestRegionRanges("tp", r2.ranges, p.data(), p.size(), ids(r2.id))
                            : h.mb.ingestRegionRanges("tp", r2.ranges, p.data(), p.size());
  check(resent.result.ok() && !resent.stale, "R2's re-sent reply is applied");
  check(allDiscovered(h, r2.n0, r2.n1) && !inFlight(h, r2.n0, r2.n1),
        "R2's space is discovered and retired: " + fmt(h.mb.discoveredExtents("d")));
}

// B. A named answer retires exactly its open requests.
void testExactRetire() {
  std::printf("B. a named answer retires exactly the requests it names\n");
  Host h;
  const Asked r1 = setupAsked(h);
  check(r1.ok, "R1 is taken");
  if (!r1.ok) return;
  check(pan(h, -1.0).ok(), "pan further back");
  const Asked r2 = takeOne(h);
  check(r2.ok && r2.n1 <= r1.n0, "R2 is taken, left of R1");
  if (!r2.ok) return;
  // One answer over both ranges, naming R1 only.
  std::vector<dc::KeyRange> both;
  {
    dc::KeyRange lo, hi;
    std::vector<dc::KeyRange> a, b;
    const auto* sch = h.mb.streamSchemaByName("tp");
    check(sch && dc::parseKeyRanges(r1.ranges, *sch, a).ok() &&
              dc::parseKeyRanges(r2.ranges, *sch, b).ok() && a.size() == 1 && b.size() == 1,
          "the two requests' ranges parse");
    if (a.size() != 1 || b.size() != 1) return;
    both.push_back(a[0]);
    both[0].lo = b[0].lo;  // R2 lies left of R1: [R2.lo, R1.hi]
  }
  auto r = h.mb.answerRegion("tp", both, dc::ManifestSceneBinding::RequestIds{r1.id});
  check(r.result.ok() && !r.stale, "an answer over both, naming R1, is applied");
  check(allDiscovered(h, r1.n0, r1.n1), "R1's space is discovered");
  check(!anyDiscovered(h, r2.n0, r2.n1) && inFlight(h, r2.n0, r2.n1) &&
            h.mb.regionRequestOpen(r2.id),
        "R2's is NOT, and R2 stays in flight: discovered " + fmt(h.mb.discoveredExtents("d")) +
            ", in flight " + fmt(h.mb.regionsInFlight("d")));
  check(!h.mb.regionRequestOpen(r1.id), "R1 is closed");
  // Naming a closed id and R2: applied for R2.
  r = h.mb.answerRegion("tp", both, dc::ManifestSceneBinding::RequestIds{r1.id, r2.id});
  check(r.result.ok() && !r.stale, "an answer naming R1 (closed) and R2 is applied");
  check(allDiscovered(h, r2.n0, r1.n1) && h.mb.regionsInFlight("d").empty(),
        "both spaces are discovered, nothing in flight: " + fmt(h.mb.discoveredExtents("d")));
  r = h.mb.answerRegion("tp", both, dc::ManifestSceneBinding::RequestIds{r1.id, r2.id});
  check(r.result.ok() && r.stale, "the same answer again is stale");
  check(h.mb.takeRegionRequests().empty(), "and nothing is asked again");
}

// C. What closes a request.
void testOpen() {
  std::printf("C. what closes a request, and what does not\n");
  {
    Host h;
    const Asked r1 = setupAsked(h);
    check(r1.ok && h.mb.regionRequestOpen(r1.id), "a taken request is open");
    if (!r1.ok) return;
    // Live data over all of R1's space: discovered, no longer in flight, but
    // still open — its region's records still merge.
    check(live(h, grid(r1.n0, r1.n1, 3)), "live data covers R1's space");
    check(allDiscovered(h, r1.n0, r1.n1) && !inFlight(h, r1.n0, r1.n1),
          "R1's space is discovered by it, nothing in flight");
    check(h.mb.regionRequestOpen(r1.id), "R1 is still open");
    const auto p = recs(grid(r1.n0, r1.n1, 9));
    const auto c = h.mb.addRegionRecords("tp", r1.ranges, p.data(), p.size(), ids(r1.id));
    check(c.result.ok() && !c.stale && c.replacedRows > 0,
          "R1's chunk still merges (higher watermarks replace " + std::to_string(c.replacedRows) +
              " rows)");
    const auto a = h.mb.answerRegion("tp", r1.ranges, ids(r1.id));
    check(a.result.ok() && !a.stale && !h.mb.regionRequestOpen(r1.id), "its answer closes R1");
  }
  {
    Host h;
    const Asked r1 = setupAsked(h);
    check(r1.ok, "R1 is taken");
    if (!r1.ok) return;
    check(h.mb.load(kManifest).ok() && !h.mb.regionRequestOpen(r1.id), "a load closes R1");
    const auto a = h.mb.answerRegion("tp", r1.ranges, ids(r1.id));
    check(a.result.ok() && a.stale, "R1's answer is then stale");
    check(h.mb.load(kManifest).ok() && live(h, grid(100, 120)), "reload, live data");
    drainEmpty(h);
    check(pan(h, -1.0).ok(), "pan back");
    const Asked r2 = takeOne(h);
    check(r2.ok && h.mb.regionRequestOpen(r2.id), "R2 is open");
    h.mb.clear();
    check(!h.mb.regionRequestOpen(r2.id), "clear closes it");
  }
}

// F. Review findings. (1) A named answer must not forget ANOTHER open
// request's chunks in its range: R1 (live-covered, still open) is answered
// while R4, re-asked over part of its space, holds a chunk; R4's rows are then
// dropped and R4 answered — the dropped steps must be asked again, not marked
// discovered with no rows. (2) An unnamed answer over a request live data had
// already covered closes it.
void testReview() {
  std::printf("F. review findings\n");
  {
    Host h;
    const Asked r1 = setupAsked(h);
    check(r1.ok, "R1 is taken");
    if (!r1.ok) return;
    check(live(h, grid(r1.n0, r1.n1, 3)) && h.mb.regionRequestOpen(r1.id),
          "live data covers R1; R1 stays open with nothing in flight");
    check(h.mb.evictOutside("d", 100, 200).result.ok(), "the host evicts everything before 100");
    check(pan(h, -0.3).ok(), "pan: the view re-enters R1's space");
    const auto qs = h.mb.takeRegionRequests();
    check(qs.size() == 1 && qs[0].x0 < r1.n1 && r1.n0 < qs[0].x1, "R4 re-asks part of it");
    if (qs.size() != 1) return;
    Asked r4;
    r4.id = qs[0].id;
    r4.n0 = static_cast<int>(qs[0].x0);
    r4.n1 = static_cast<int>(qs[0].x1);
    r4.ranges = dc::keyRangesJson(qs[0].ranges);
    const auto p = recs(grid(r4.n0, r4.n1, 5));
    check(h.mb.addRegionRecords("tp", r4.ranges, p.data(), p.size(), ids(r4.id)).result.ok(),
          "R4's chunk merges");
    const auto a1 = h.mb.answerRegion("tp", r1.ranges, ids(r1.id));
    check(a1.result.ok() && !a1.stale, "R1's answer is applied (R1 was open)");
    check(h.mb.evictOutside("d", 100, 200).result.ok(), "the host evicts R4's rows");
    check(h.mb.answerRegion("tp", r4.ranges, ids(r4.id)).result.ok(), "R4's answer");
    check(!anyDiscovered(h, r4.n0, r4.n1),
          "R4's dropped steps are NOT discovered: " + fmt(h.mb.discoveredExtents("d")));
    bool reasked = false;
    for (const auto& q : h.mb.takeRegionRequests()) reasked = reasked || (q.x0 <= r4.n0 && q.x1 >= r4.n1);
    check(reasked, "they are asked again");
  }
  {
    Host h;
    const Asked r1 = setupAsked(h);
    check(r1.ok && live(h, grid(r1.n0, r1.n1, 3)), "R1 taken, live data covers it");
    if (!r1.ok) return;
    check(h.mb.answerRegion("tp", r1.ranges).result.ok(), "an unnamed answer over it");
    check(!h.mb.regionRequestOpen(r1.id), "closes R1");
    const auto again = h.mb.answerRegion("tp", r1.ranges, ids(r1.id));
    check(again.result.ok() && again.stale, "so a named duplicate is stale");
  }
}

// D. Named ingestRegionRanges == named chunks + named answer.
void testEquivalence() {
  std::printf("D. named ingestRegionRanges == named chunks + named answer\n");
  Host a, b;
  const Asked qa = setupAsked(a), qb = setupAsked(b);
  check(qa.ok && qb.ok && qa.n0 == qb.n0 && qa.n1 == qb.n1, "the same request in two hosts");
  if (!qa.ok || !qb.ok) return;
  const auto all = recs(grid(qa.n0, qa.n1, 5));
  check(a.mb.ingestRegionRanges("tp", qa.ranges, all.data(), all.size(), ids(qa.id)).result.ok(),
        "whole reply");
  const int mid = (qb.n0 + qb.n1) / 2;
  const auto p1 = recs(grid(qb.n0, mid, 5)), p2 = recs(grid(mid, qb.n1, 5));
  check(b.mb.addRegionRecords("tp", qb.ranges, p1.data(), p1.size(), ids(qb.id)).result.ok() &&
            b.mb.addRegionRecords("tp", qb.ranges, p2.data(), p2.size(), ids(qb.id)).result.ok() &&
            b.mb.answerRegion("tp", qb.ranges, ids(qb.id)).result.ok(),
        "two chunks and the answer");
  check(a.mb.rowCount("d") == b.mb.rowCount("d"), "same rows");
  check(fmt(a.mb.discoveredExtents("d")) == fmt(b.mb.discoveredExtents("d")),
        "same discovered space: " + fmt(a.mb.discoveredExtents("d")));
  check(fmt(a.mb.regionsInFlight("d")) == fmt(b.mb.regionsInFlight("d")), "same space in flight");
  check(dc::ManifestSceneBinding::diagnosticKeyedStateJson(a.mb.diagnosticKeyedState("tp")) ==
            dc::ManifestSceneBinding::diagnosticKeyedStateJson(b.mb.diagnosticKeyedState("tp")),
        "same merged state");
}

// E. Refusals.
void testRefusals() {
  std::printf("E. refusals, by name, nothing changed\n");
  Host h;
  const Asked r1 = setupAsked(h);
  check(r1.ok, "R1 is taken");
  if (!r1.ok) return;
  const auto p = recs(grid(r1.n0, r1.n1, 5));
  const std::size_t rows = h.mb.rowCount("d");
  struct Case {
    const char* ids;
    const char* why;
  };
  for (const Case& c : {Case{"[]", "name at least one"}, Case{"not json", "not a JSON array"},
                        Case{"[-1]", "non-negative integer"}, Case{"[1.5]", "non-negative integer"},
                        Case{"{\"id\":1}", "not a JSON array"}}) {
    const auto a = h.mb.answerRegion("tp", r1.ranges, c.ids);
    check(!a.result.ok() && has(a.result.message, "answerRegion") && has(a.result.message, c.why),
          std::string("answerRegion ids ") + c.ids + ": " + a.result.message);
    const auto b = h.mb.addRegionRecords("tp", r1.ranges, p.data(), p.size(), c.ids);
    check(!b.result.ok() && has(b.result.message, "addRegionRecords"),
          std::string("addRegionRecords ids ") + c.ids + ": " + b.result.message);
    const auto w = h.mb.ingestRegionRanges("tp", r1.ranges, p.data(), p.size(), c.ids);
    check(!w.result.ok() && has(w.result.message, "ingestRegion"),
          std::string("ingestRegionRanges ids ") + c.ids + ": " + w.result.message);
  }
  check(h.mb.rowCount("d") == rows && inFlight(h, r1.n0, r1.n1) &&
            h.mb.regionRequestOpen(r1.id) && !anyDiscovered(h, r1.n0, r1.n1),
        "nothing merged, retired or discovered");
}

}  // namespace

int main(int argc, char** argv) {
  const bool unnamed = argc > 1 && std::string(argv[1]) == "--unnamed";
  if (unnamed) {
    // The race through the calls without ids: the engine before ENC-1916.
    // Registered with the exact failure count it must produce.
    testRace(false);
    std::printf("RACE %s (%d failure%s)\n", g_fail ? "FAILED" : "OK", g_fail,
                g_fail == 1 ? "" : "s");
    return g_fail ? 1 : 0;
  }
  testRace(true);
  testExactRetire();
  testOpen();
  testEquivalence();
  testRefusals();
  testReview();
  std::printf("%s (%d failure%s)\n", g_fail ? "FAILED" : "OK", g_fail, g_fail == 1 ? "" : "s");
  return g_fail ? 1 : 0;
}
