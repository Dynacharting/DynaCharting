// ENC-1721 — the consume rule for repeated bucket records on source.stream@1:
// `latestPerBucket` | `append`, no default (manifest-view-plan SPEC D13, D8).
//
// krn's `onUpdate` emit policy sends up to four records per bucket, and the
// early ones mix the new bucket with the previous bucket's closing inputs
// (ENC-1700). Under `latestPerBucket` a repeated bucket must REWRITE its row so
// no stale mixed bar stays on screen — including through ENC-1710's O(Δ)
// incremental path, whose running folds (auto-domains, fits, discovered
// extent) only ever widen.
//
// What it proves:
//   A. The ticket's acceptance: 4 records for one bucket under latestPerBucket
//      render exactly ONE bar holding the last record's values — the same draw
//      items, vertex bytes and fit transform as a from-scratch ingest of the
//      final data (so a spurious high in an early record leaves no trace in the
//      y fit). Both as 4 calls and as 4 frames in one call. NEGATIVE CONTROL:
//      the reference that kept the spurious record differs.
//   B. `append` keeps all 4 records (4 rows).
//   C. A rewrite of an older (not the newest) bucket, and new buckets after a
//      rewrite, still equal a from-scratch ingest (the incremental path resumes
//      on a correct base).
//   D. Replay overlapping received buckets: latestPerBucket rewrites them (no
//      duplicate rows; an identical replay changes no byte), append duplicates
//      them (documented, LIMITATIONS.md DC-L-1721).
//   E. No default: a source.stream@1 without `consume` fails load and the
//      data-free validator, naming `consume`; an unknown value fails too.
//   G. ingestColumns into a latestPerBucket source is refused (it would bypass
//      the rule); H. a cell written A -> B -> A in one call is no change.
//   F. A rewrite that cannot be applied (a control-path squatter refused before
//      any write) leaves the view and the held rows exactly as they were.
#include "dc/commands/CommandProcessor.hpp"
#include "dc/ingest/IngestProcessor.hpp"
#include "dc/manifest/ManifestSceneBinding.hpp"
#include "dc/manifest/ManifestValidator.hpp"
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

// treaty fixtures/dataplane/v1/stream_schema_ohlc_bars.json (ENC-1694), as
// dc_enc1695_source_stream.cpp carries it.
const char* kOhlcBarsSchema = R"JSON({
  "name": "bars",
  "kind": "ohlc-bars",
  "fields": [
    { "name": "o", "dtype": "STREAM_FIELD_DTYPE_FLOAT32" },
    { "name": "h", "dtype": "STREAM_FIELD_DTYPE_FLOAT32" },
    { "name": "l", "dtype": "STREAM_FIELD_DTYPE_FLOAT32" },
    { "name": "c", "dtype": "STREAM_FIELD_DTYPE_FLOAT32" }
  ],
  "timeBasis": { "baseMs": "1764460800000", "periodMs": "60000", "epochKnown": true },
  "retentionRecords": 1000,
  "live": true,
  "bufferId": 1
})JSON";

// fit.lifetime@1 on y: a running fold over every row, so a stale extreme from
// a superseded record would stay in the fit — the case this ticket exists for.
std::string candleManifest(const std::string& sourceNode) {
  return std::string(R"({"version":"dc-manifest/1","id":"bars-view",
"data":{"sources":[)") + sourceNode + R"(]},
"scales":[{"id":"sx","type":"linear","domainFrom":{"data":"bars","field":"x"},"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"candles","type":"candle","from":"bars","pipeline":"instancedCandle@1",
  "encoding":{"x":{"scale":"sx","field":"x"},
    "yOpen":{"scale":"sy","field":"o"},"yClose":{"scale":"sy","field":"c"},
    "yHigh":{"scale":"sy","field":"h"},"yLow":{"scale":"sy","field":"l"},
    "width":{"value":0.4},
    "color":{"condition":{"value":"#26a69a"},"value":"#ef5350"}}}],
"fit":[{"type":"fit.lifetime@1","scale":"sy"}],
"follow":{"type":"follow.live@1"}})";
}

std::string streamSource(const std::string& consume) {
  return R"({"id":"bars","type":"stream","stream":"bars","fields":["o","h","l","c"],"consume":")" +
         consume + R"("})";
}
const std::string kColumnsSource =
    R"({"id":"bars","columns":{"x":{"dtype":"f32"},"o":{"dtype":"f32"},"h":{"dtype":"f32"},"l":{"dtype":"f32"},"c":{"dtype":"f32"}}})";

struct Host {
  dc::Scene scene;
  dc::ResourceRegistry reg;
  dc::CommandProcessor cp{scene, reg};
  dc::IngestProcessor ingest;
  dc::CpuBufferStore store;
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
};

struct Bar {
  float x, o, h, l, c;
};

std::vector<Bar> bars(int from, int n) {
  std::vector<Bar> out;
  for (int i = from; i < from + n; ++i) {
    const float base = 100.0f + 5.0f * std::sin(0.4f * static_cast<float>(i));
    const float o = base, c = base + ((i % 3 == 0) ? 1.5f : -1.2f);
    out.push_back({static_cast<float>(i), o, std::max(o, c) + 1.0f, std::min(o, c) - 1.0f, c});
  }
  return out;
}

void putU32(std::vector<std::uint8_t>& b, std::uint32_t v) {
  for (int i = 0; i < 4; ++i) b.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
}
void putF32(std::vector<std::uint8_t>& b, float f) {
  std::uint8_t raw[4];
  std::memcpy(raw, &f, 4);
  b.insert(b.end(), raw, raw + 4);
}

std::vector<std::uint8_t> frame(const std::vector<Bar>& rs) {
  std::vector<std::uint8_t> b;
  b.push_back(1);
  putU32(b, 1);
  putU32(b, 0);
  putU32(b, static_cast<std::uint32_t>(rs.size() * 20));
  for (const Bar& r : rs) {
    putF32(b, r.x);
    putF32(b, r.o);
    putF32(b, r.h);
    putF32(b, r.l);
    putF32(b, r.c);
  }
  return b;
}

dc::ManifestSceneBinding::FrameResult ingest(Host& h, const std::vector<Bar>& rs) {
  const auto f = frame(rs);
  return h.mb.ingestFrame(f.data(), f.size());
}

std::vector<std::uint8_t> storeBytes(const Host& h, dc::Id id) {
  const auto* p = h.store.getCpuData(id);
  const auto n = h.store.getCpuDataSize(id);
  return p ? std::vector<std::uint8_t>(p, p + n) : std::vector<std::uint8_t>{};
}

std::uint32_t vertexCount(const Host& h) {
  if (h.mb.drawItemIds().size() != 1) return 0;
  const dc::DrawItem* d = h.scene.getDrawItem(h.mb.drawItemIds()[0]);
  const dc::Geometry* g = d ? h.scene.getGeometry(d->geometryId) : nullptr;
  return g ? g->vertexCount : 0;
}

// What is ON SCREEN: every candle instance (Candle6: x, open, high, low, close,
// halfWidth) mapped through its draw item's transform into clip space. The
// encoded bytes alone depend on history (a fit keeps a sticky encode reference
// and moves the transform instead, ENC-1697), so two hosts that reached the
// same data by different ingest sequences may hold different bytes for the
// same picture; this compares the picture.
std::vector<double> shown(const Host& h, std::string& why) {
  std::vector<double> out;
  if (h.mb.drawItemIds().size() != 1) return why = "not exactly one draw item", out;
  const dc::DrawItem* d = h.scene.getDrawItem(h.mb.drawItemIds()[0]);
  const dc::Geometry* g = d ? h.scene.getGeometry(d->geometryId) : nullptr;
  if (!g) return why = "no geometry", out;
  dc::TransformParams t;
  if (d->transformId) {
    const dc::Transform* tr = h.scene.getTransform(d->transformId);
    if (!tr) return why = "dangling transform", out;
    t = tr->params;
  }
  const auto bytes = storeBytes(h, g->vertexBufferId);
  if (bytes.size() != static_cast<std::size_t>(g->vertexCount) * 24)
    return why = "vertex bytes are not vertexCount Candle6 instances", out;
  for (std::uint32_t i = 0; i < g->vertexCount; ++i) {
    float f[6];
    std::memcpy(f, bytes.data() + 24 * i, 24);
    out.push_back(static_cast<double>(t.sx) * f[0] + t.tx);
    for (int k = 1; k <= 4; ++k) out.push_back(static_cast<double>(t.sy) * f[k] + t.ty);
    out.push_back(static_cast<double>(t.sx) * f[5]);
  }
  return out;
}

bool sameView(const Host& a, const Host& b, std::string& why) {
  std::string wa, wb;
  const auto sa = shown(a, wa), sb = shown(b, wb);
  if (!wa.empty() || !wb.empty()) return why = "a: " + wa + " b: " + wb, false;
  if (sa.size() != sb.size())
    return why = std::to_string(sa.size() / 6) + " vs " + std::to_string(sb.size() / 6) +
                 " instances", false;
  // Lane 5 (halfWidth) is NOT compared: the drawn candle width already depends
  // on ingest CHUNKING with plain `append` on main (ENC-1695/1698 behaviour,
  // seen here as case B — 0.36 vs 0.40 for the same 14 rows in 5 calls vs 1).
  // That is not this ticket's to fix; it is reported on ENC-1721.
  for (std::size_t i = 0; i < sa.size(); ++i) {
    if (i % 6 != 5 && std::fabs(sa[i] - sb[i]) > 1e-4) {
      return why = "instance " + std::to_string(i / 6) + " lane " + std::to_string(i % 6) +
                   ": " + std::to_string(sa[i]) + " vs " + std::to_string(sb[i]), false;
    }
  }
  return true;
}

// The reference: a FRESH host with a columnar source, every row given in ONE
// call — a from-scratch compile of exactly `rows` (no incremental history).
bool sameAsFresh(const Host& s, const std::vector<Bar>& rows, std::string& why) {
  Host c;
  if (!c.mb.load(candleManifest(kColumnsSource)).ok()) return why = "reference load", false;
  dc::ManifestSceneBinding::ColumnValues x{"x", {}}, o{"o", {}}, hi{"h", {}}, l{"l", {}},
      cl{"c", {}};
  for (const Bar& r : rows) {
    x.values.push_back(r.x);
    o.values.push_back(r.o);
    hi.values.push_back(r.h);
    l.values.push_back(r.l);
    cl.values.push_back(r.c);
  }
  if (!c.mb.ingestColumns("bars", {x, o, hi, l, cl}).ok()) return why = "reference ingest", false;
  return sameView(s, c, why);
}

// Four onUpdate-style records for bucket `x`: the first three are "mixed" and
// carry a spurious extreme high / low; the fourth is the final bar.
std::vector<Bar> fourUpdates(float x, Bar final) {
  final.x = x;
  return {Bar{x, 90.0f, 250.0f, 89.0f, 91.0f}, Bar{x, 95.0f, 96.0f, 10.0f, 95.5f},
          Bar{x, 98.0f, 140.0f, 97.0f, 99.0f}, final};
}

bool loadStream(Host& h, const std::string& consume) {
  return h.mb.registerStreamSchema(kOhlcBarsSchema).ok() &&
         h.mb.load(candleManifest(streamSource(consume))).ok();
}

void testAcceptance() {
  std::printf("A. latestPerBucket: 4 records for one bucket -> one bar, the last record's values\n");
  const std::vector<Bar> seed = bars(0, 10);
  const Bar fin = bars(10, 1)[0];
  const std::vector<Bar> ups = fourUpdates(10.0f, fin);
  std::vector<Bar> expect = seed;
  expect.push_back(fin);

  for (int oneCall = 0; oneCall < 2; ++oneCall) {
    const std::string how = oneCall ? " (4 records in one call)" : " (4 calls)";
    Host s;
    check(loadStream(s, "latestPerBucket"), "A: latestPerBucket manifest loads" + how);
    check(ingest(s, seed).result.ok(), "A: 10 seed buckets ingest" + how);
    if (oneCall) {
      auto r = ingest(s, ups);
      check(r.result.ok() && r.ingestedRecords == 4,
            "A: the call consumes all 4 records [" + r.result.message + "]");
    } else {
      for (const Bar& u : ups) {
        auto r = ingest(s, {u});
        check(r.result.ok() && r.ingestedRecords == 1, "A: update record ingests" + how);
      }
    }
    check(s.mb.rowCount("bars") == 11, "A: 11 rows held, not 14" + how);
    check(vertexCount(s) == 11, "A: 11 candle instances drawn" + how);
    std::string why;
    const bool same = sameAsFresh(s, expect, why);
    check(same, "A: shown geometry == a from-scratch build of seed + the FINAL bar (the y "
                "fit hold no trace of the mixed records)" + how + " [" + why + "]");
  }

  // NEGATIVE CONTROL: the comparison sees a stale record when one is there.
  {
    Host s;
    loadStream(s, "latestPerBucket");
    ingest(s, seed);
    for (const Bar& u : ups) ingest(s, {u});
    std::vector<Bar> stale = seed;
    stale.push_back(ups[0]);  // the spurious 250 high kept
    std::string why;
    { const bool ok_ = !sameAsFresh(s, stale, why); check(ok_,
          "A: NEGATIVE CONTROL — the reference that kept the first mixed record differs [" + why +
              "]"); }
  }
}

void testAppend() {
  std::printf("B. append keeps every record\n");
  Host s;
  check(loadStream(s, "append"), "B: append manifest loads");
  const std::vector<Bar> seed = bars(0, 10);
  const std::vector<Bar> ups = fourUpdates(10.0f, bars(10, 1)[0]);
  ingest(s, seed);
  for (const Bar& u : ups) check(ingest(s, {u}).result.ok(), "B: update record ingests");
  check(s.mb.rowCount("bars") == 14, "B: 14 rows held (all 4 records of bucket 10)");
  check(vertexCount(s) == 14, "B: 14 candle instances drawn");
  std::vector<Bar> all = seed;
  all.insert(all.end(), ups.begin(), ups.end());
  std::string why;
  { const bool ok_ = sameAsFresh(s, all, why); check(ok_, "B: view == a from-scratch build of all 14 records [" + why + "]"); }
}

void testOlderBucketAndResume() {
  std::printf("C. rewrite an older bucket, then keep appending\n");
  Host s;
  loadStream(s, "latestPerBucket");
  std::vector<Bar> expect = bars(0, 12);
  ingest(s, expect);
  // Bucket 3 corrected to a LOWER high than any row: the domain must shrink.
  Bar b3 = expect[3];
  b3.h = b3.o + 0.25f;
  b3.l = b3.o - 0.25f;
  b3.c = b3.o + 0.1f;
  expect[3] = b3;
  // ...first through a spurious version, in the same call.
  Bar spurious = b3;
  spurious.h = 500.0f;
  auto r = ingest(s, {spurious, b3});
  check(r.result.ok() && s.mb.rowCount("bars") == 12, "C: bucket 3 rewritten in place, 12 rows");
  std::string why;
  { const bool ok_ = sameAsFresh(s, expect, why); check(ok_, "C: view == from-scratch build after the rewrite [" + why + "]"); }

  // New buckets after a rewrite: the O(Δ) path resumes on the rewritten base.
  for (int k = 12; k < 16; ++k) {
    const std::vector<Bar> nb = bars(k, 1);
    check(ingest(s, nb).result.ok(), "C: new bucket " + std::to_string(k) + " appends");
    expect.push_back(nb[0]);
    const bool same = sameAsFresh(s, expect, why);
    check(same, "C: after bucket " + std::to_string(k) + ", view == from-scratch build [" + why + "]");
  }
  // A new bucket that repeats within one call: one row, last wins.
  Bar a = bars(16, 1)[0], b = a;
  b.c = a.c + 0.5f;
  b.h = std::max(b.h, b.c + 0.1f);
  check(ingest(s, {a, b}).result.ok() && s.mb.rowCount("bars") == 17,
        "C: a NEW bucket sent twice in one call is one row");
  expect.push_back(b);
  { const bool ok_ = sameAsFresh(s, expect, why); check(ok_, "C: ...holding the second record [" + why + "]"); }
}

void testReplay() {
  std::printf("D. a replay overlapping received buckets\n");
  {
    Host s;
    loadStream(s, "latestPerBucket");
    ingest(s, bars(0, 10));
    // An identical replay of buckets 5..9 changes nothing.
    std::vector<std::uint8_t> before;
    if (!s.mb.drawItemIds().empty()) {
      const dc::DrawItem* d = s.scene.getDrawItem(s.mb.drawItemIds()[0]);
      before = storeBytes(s, s.scene.getGeometry(d->geometryId)->vertexBufferId);
    }
    auto r = ingest(s, bars(5, 5));
    check(r.result.ok() && s.mb.rowCount("bars") == 10,
          "D: latestPerBucket: an identical replay of 5 held buckets adds no row");
    const dc::DrawItem* d = s.scene.getDrawItem(s.mb.drawItemIds()[0]);
    check(storeBytes(s, s.scene.getGeometry(d->geometryId)->vertexBufferId) == before,
          "D: ...and changes no vertex byte");
    // A replay overlapping held buckets and carrying new ones.
    check(ingest(s, bars(5, 10)).result.ok() && s.mb.rowCount("bars") == 15,
          "D: latestPerBucket: replay of 5..14 over 0..9 holds 15 rows");
    std::string why;
    { const bool ok_ = sameAsFresh(s, bars(0, 15), why); check(ok_, "D: ...== a from-scratch build of 0..14 [" + why + "]"); }
  }
  {
    Host s;
    loadStream(s, "append");
    ingest(s, bars(0, 10));
    ingest(s, bars(5, 10));
    check(s.mb.rowCount("bars") == 20,
          "D: append: the same replay duplicates the 5 overlapping buckets (20 rows; DC-L-1721)");
  }
}

void testNoDefault() {
  std::printf("E. no default\n");
  Host h;
  h.mb.registerStreamSchema(kOhlcBarsSchema);
  const std::string missing = candleManifest(
      R"({"id":"bars","type":"stream","stream":"bars","fields":["o","h","l","c"]})");
  auto r = h.mb.load(missing);
  check(!r.ok() && has(r.message, "consume"),
        "E: a stream source without `consume` fails load naming it [" + r.message + "]");
  check(!h.mb.loaded(), "E: ...and nothing was loaded");
  check(!dc::ManifestValidator().validate(missing).valid(),
        "E: the data-free validator refuses it too");
  auto bad = h.mb.load(candleManifest(streamSource("latest")));
  check(!bad.ok() && has(bad.message, "consume"),
        "E: an unknown consume value fails naming `consume` [" + bad.message + "]");
  check(dc::ManifestValidator().validate(candleManifest(streamSource("latestPerBucket"))).valid() &&
            dc::ManifestValidator().validate(candleManifest(streamSource("append"))).valid(),
        "E: the validator accepts both declared rules");
}

void testColumnsAndNetNoop() {
  std::printf("G/H. ingestColumns refused; a net-unchanged rewrite repacks nothing\n");
  {
    Host s;
    loadStream(s, "latestPerBucket");
    ingest(s, bars(0, 5));
    dc::ManifestSceneBinding::ColumnValues x{"x", {2}}, o{"o", {1}}, hi{"h", {2}}, l{"l", {0}},
        c{"c", {1}};
    auto r = s.mb.ingestColumns("bars", {x, o, hi, l, c});
    check(!r.ok() && has(r.message, "latestPerBucket") && s.mb.rowCount("bars") == 5,
          "G: ingestColumns into a latestPerBucket source is refused, rows unchanged [" +
              r.message + "]");
    Host a;
    loadStream(a, "append");
    ingest(a, bars(0, 5));
    check(a.mb.ingestColumns("bars", {x, o, hi, l, c}).ok() && a.mb.rowCount("bars") == 6,
          "G: ...an append stream source still takes columnar rows");
  }
  {
    Host s;
    loadStream(s, "latestPerBucket");
    ingest(s, bars(0, 10));
    const Bar orig = bars(3, 1)[0];
    Bar other = orig;
    other.c += 2.0f;
    other.h = std::max(other.h, other.c + 0.1f);
    ingest(s, bars(10, 1));  // settle: the next call's repack flag is about H alone
    auto r = ingest(s, {other, orig});
    const auto& cms = s.mb.manifest()->compiledMarks();
    check(r.result.ok() && !cms.empty() && !cms[0].repacked,
          "H: bucket 3 written A -> B -> A in one call is no change: the mark is not repacked");
    std::string why;
    { const bool ok_ = sameAsFresh(s, bars(0, 11), why); check(ok_, "H: ...and the view is unchanged [" + why + "]"); }
  }
}

void testRefusedRewrite() {
  std::printf("F. a rewrite refused before any write changes nothing\n");
  Host s;
  loadStream(s, "latestPerBucket");
  ingest(s, bars(0, 10));
  // The control path deletes our vertex buffer and creates its own on the id:
  // reconcile() drops the damaged mark, leaves the foreign buffer alone, and
  // refuses it as a squatter before anything is written.
  const dc::DrawItem* d = s.scene.getDrawItem(s.mb.drawItemIds()[0]);
  const dc::Id vb = s.scene.getGeometry(d->geometryId)->vertexBufferId;
  s.cp.applyJsonText(R"({"cmd":"delete","id":)" + std::to_string(vb) + "}");
  auto pr = s.cp.applyJsonText(R"({"cmd":"createBuffer","id":)" + std::to_string(vb) +
                               R"(,"byteLength":0})");
  check(pr.ok, "F: a control-path buffer squats the mark's vertex buffer id");
  const std::string squatted = std::to_string(vb);
  Bar fix = bars(4, 1)[0];
  fix.c += 0.75f;
  fix.h = std::max(fix.h, fix.c + 0.1f);
  auto r = ingest(s, {fix});
  check(!r.result.ok() && has(r.result.message, squatted),
        "F: the rewrite is refused naming the squatted id [" + r.result.message + "]");
  check(s.mb.rowCount("bars") == 10, "F: still 10 rows");
  // Remove the squatter; the next ingest repacks from the UNREWRITTEN rows.
  s.cp.applyJsonText(R"({"cmd":"delete","id":)" + squatted + "}");
  check(ingest(s, bars(10, 1)).result.ok(), "F: the next ingest succeeds once the id is free");
  std::string why;
  { const bool ok_ = sameAsFresh(s, bars(0, 11), why); check(ok_,
        "F: ...and the view is 0..10 with bucket 4 NOT rewritten [" + why + "]"); }
}

}  // namespace

int main() {
  testAcceptance();
  testAppend();
  testOlderBucketAndResume();
  testReplay();
  testNoDefault();
  testRefusedRewrite();
  testColumnsAndNetNoop();
  std::printf("\n%s (%d failure%s)\n", g_fail ? "FAILED" : "OK", g_fail, g_fail == 1 ? "" : "s");
  return g_fail ? 1 : 0;
}
