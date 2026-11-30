// ENC-1695 — source.stream@1 + registerStreamSchema / ingestFrame: a manifest
// source bound to a LOGICAL stream, fed binary frames by bufferId and
// de-interleaved into TableStore (manifest-view-plan SPEC D2, D3, D9).
//
// The native, default-build half of the wasm exports registerStreamSchema /
// ingestFrame (dc_engine_host.cpp is a thin marshalling layer over
// ManifestSceneBinding; validate-node.mjs calls the shipped module).
//
// The schema is treaty's ohlc-bars golden (ENC-1694,
// treaty fixtures/dataplane/v1/stream_schema_ohlc_bars.json at eb5358b), copied
// verbatim below: a test of this repo cannot read a sibling checkout.
//
// What it proves (the ticket's acceptance, then the edges):
//   A. Interleaved OHLC frames through source.stream@1 + mark.candle@1 + a fit
//      give the SAME draw items, store bytes and fit transform as the same data
//      ingested columnar through source.columns@1 — chunk by chunk, with the
//      manifest's fields in a different order than the schema's lanes.
//   B. A manifest using a field the schema does not carry fails naming the
//      field, whichever of the two arrives second; so does a kind mismatch.
//   C. A frame on an unregistered bufferId is counted and NOT ingested, also
//      when it shares a call with a good frame; a stream no source uses is
//      counted separately.
//   D. Schema validation (the proto's consumer rules) and frame validation; a
//      refused call appends nothing and counts nothing.
//   E. Schema replacement: same name on a new bufferId supersedes the old one.
//   F. D7: a control-path buffer with the same id as the stream's bufferId is
//      never touched by ingestFrame.
#include "dc/commands/CommandProcessor.hpp"
#include "dc/ingest/IngestProcessor.hpp"
#include "dc/manifest/ManifestSceneBinding.hpp"
#include "dc/manifest/ManifestValidator.hpp"
#include "dc/manifest/StreamSchema.hpp"
#include "dc/render/CpuBufferStore.hpp"
#include "dc/scene/ResourceRegistry.hpp"
#include "dc/scene/Scene.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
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

// treaty fixtures/dataplane/v1/stream_schema_ohlc_bars.json (ENC-1694), verbatim.
const char* kOhlcBarsSchema = R"JSON({
  "name": "bars",
  "kind": "ohlc-bars",
  "fields": [
    { "name": "o", "dtype": "STREAM_FIELD_DTYPE_FLOAT32" },
    { "name": "h", "dtype": "STREAM_FIELD_DTYPE_FLOAT32" },
    { "name": "l", "dtype": "STREAM_FIELD_DTYPE_FLOAT32" },
    { "name": "c", "dtype": "STREAM_FIELD_DTYPE_FLOAT32" }
  ],
  "timeBasis": {
    "baseMs": "1764460800000",
    "periodMs": "60000",
    "epochKnown": true
  },
  "retentionRecords": 1000,
  "live": true,
  "bufferId": 1
})JSON";

// The view, parameterised by its source node. The candle + y fit are identical
// between the stream and the columnar manifests.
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
"fit":[{"type":"fit.visibleX@1","scale":"sy"}],
"follow":{"type":"follow.live@1"}})";
}

// Fields deliberately NOT in the schema's lane order (o,h,l,c): de-interleaving
// must go by name.
const std::string kStreamSource =
    R"({"id":"bars","type":"stream","consume":"append","stream":"bars","kind":"ohlc-bars","fields":["c","l","h","o"]})";
const std::string kColumnsSource =
    R"({"id":"bars","columns":{"x":{"dtype":"f32"},"c":{"dtype":"f32"},"l":{"dtype":"f32"},"h":{"dtype":"f32"},"o":{"dtype":"f32"}}})";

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

// One frame: [1B op][4B bufferId][4B offset][4B payloadBytes][records], each
// record laid out as the schema says — [x][o][h][l][c].
std::vector<std::uint8_t> frame(std::uint32_t bufferId, const std::vector<Bar>& rs,
                                std::uint8_t op = 1, std::uint32_t offset = 0) {
  std::vector<std::uint8_t> b;
  b.push_back(op);
  putU32(b, bufferId);
  putU32(b, offset);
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

dc::ManifestSceneBinding::FrameResult ingest(Host& h, const std::vector<std::uint8_t>& f) {
  return h.mb.ingestFrame(f.data(), f.size());
}

dc::ManifestResult ingestColumnar(Host& h, const std::vector<Bar>& rs) {
  dc::ManifestSceneBinding::ColumnValues x{"x", {}}, o{"o", {}}, hi{"h", {}}, l{"l", {}},
      c{"c", {}};
  for (const Bar& r : rs) {
    x.values.push_back(r.x);
    o.values.push_back(r.o);
    hi.values.push_back(r.h);
    l.values.push_back(r.l);
    c.values.push_back(r.c);
  }
  return h.mb.ingestColumns("bars", {x, c, l, hi, o});
}

std::vector<std::uint8_t> storeBytes(const Host& h, dc::Id id) {
  const auto* p = h.store.getCpuData(id);
  const auto n = h.store.getCpuDataSize(id);
  return p ? std::vector<std::uint8_t>(p, p + n) : std::vector<std::uint8_t>{};
}

// Everything a renderer reads from the manifest's part of the scene.
bool sameView(const Host& a, const Host& b, std::string& why) {
  if (a.mb.drawItemIds() != b.mb.drawItemIds()) return why = "draw item ids differ", false;
  for (dc::Id di : a.mb.drawItemIds()) {
    const dc::DrawItem* da = a.scene.getDrawItem(di);
    const dc::DrawItem* db = b.scene.getDrawItem(di);
    if (!da || !db) return why = "a draw item is missing", false;
    if (da->pipeline != db->pipeline || da->geometryId != db->geometryId ||
        da->transformId != db->transformId)
      return why = "draw item binding differs", false;
    if (std::memcmp(da->colorUp, db->colorUp, sizeof da->colorUp) != 0 ||
        std::memcmp(da->colorDown, db->colorDown, sizeof da->colorDown) != 0)
      return why = "draw item style differs", false;
    const dc::Geometry* ga = a.scene.getGeometry(da->geometryId);
    const dc::Geometry* gb = b.scene.getGeometry(db->geometryId);
    if (!ga || !gb || ga->vertexCount != gb->vertexCount || ga->format != gb->format)
      return why = "geometry differs", false;
    if (storeBytes(a, ga->vertexBufferId) != storeBytes(b, gb->vertexBufferId))
      return why = "vertex bytes differ", false;
    if (storeBytes(a, ga->vertexBufferId).empty()) return why = "no vertex bytes", false;
  }
  const dc::Id ta = a.mb.fitTransformId("sy"), tb = b.mb.fitTransformId("sy");
  if (ta == 0 || ta != tb) return why = "fit transform missing or differs", false;
  const dc::Transform* xa = a.scene.getTransform(ta);
  const dc::Transform* xb = b.scene.getTransform(tb);
  if (!xa || !xb || std::memcmp(&xa->params, &xb->params, sizeof xa->params) != 0)
    return why = "fit transform params differ", false;
  return true;
}

void testEquivalence() {
  std::printf("A. interleaved frames == the same data ingested columnar\n");
  Host s, c;
  const std::string streamJson = candleManifest(kStreamSource);
  const std::string colsJson = candleManifest(kColumnsSource);

  check(dc::ManifestValidator().validate(streamJson).valid(),
        "A: the data-free validator accepts the source.stream@1 manifest");
  auto rs = s.mb.registerStreamSchema(kOhlcBarsSchema);
  check(rs.ok(), "A: treaty's ohlc-bars golden registers [" + rs.message + "]");
  const dc::StreamSchema* sch = s.mb.streamSchema(1);
  check(sch && sch->name == "bars" && sch->kind == "ohlc-bars" && sch->fields.size() == 4 &&
            sch->strideBytes() == 20 && sch->hasTimeBasis &&
            sch->baseMs == 1764460800000LL && sch->periodMs == 60000 && sch->epochKnown &&
            sch->hasRetention && sch->retentionRecords == 1000 && sch->live,
        "A: every golden field parsed (int64 strings included)");
  auto ls = s.mb.load(streamJson);
  check(ls.ok(), "A: the stream manifest loads after its schema [" + ls.message + "]");
  check(c.mb.load(colsJson).ok(), "A: the columnar reference manifest loads");

  // Chunks: one record, a batch, and one call carrying two frames.
  const std::vector<std::vector<Bar>> chunks = {bars(0, 1), bars(1, 7), bars(8, 3), bars(11, 5)};
  std::size_t total = 0;
  for (std::size_t k = 0; k < chunks.size(); ++k) {
    std::vector<std::uint8_t> f;
    std::size_t recs = chunks[k].size();
    if (k == 2) {  // two frames in one call
      f = frame(1, chunks[2]);
      auto f2 = frame(1, chunks[3]);
      f.insert(f.end(), f2.begin(), f2.end());
      recs += chunks[3].size();
      auto r = ingest(s, f);
      check(r.result.ok() && r.ingestedRecords == recs && r.droppedFrames == 0,
            "A: two concatenated frames ingest in one call [" + r.result.message + "]");
      std::vector<Bar> both = chunks[2];
      both.insert(both.end(), chunks[3].begin(), chunks[3].end());
      check(ingestColumnar(c, both).ok(), "A: columnar reference ingest");
      total += recs;
      std::string why;
      { const bool same = sameView(s, c, why); check(same, "A: after 2 frames in one call, same view [" + why + "]"); }
      break;
    }
    auto r = ingest(s, frame(1, chunks[k]));
    check(r.result.ok() && r.ingestedRecords == recs,
          "A: frame of " + std::to_string(recs) + " record(s) ingests [" + r.result.message + "]");
    check(ingestColumnar(c, chunks[k]).ok(), "A: columnar reference ingest");
    total += recs;
    std::string why;
    const bool same = sameView(s, c, why);
    check(same,
          "A: after " + std::to_string(total) + " rows, stream view == columnar view [" + why +
              "]");
  }
  check(s.mb.rowCount("bars") == total && total == 16, "A: 16 rows held");

  // NEGATIVE CONTROL: the comparison can fail. Same frames, but a schema that
  // declares the lanes in the wrong order (c,h,l,o — open and close swapped) must
  // give a DIFFERENT view: the lanes are bound by the schema's order.
  {
    Host neg;
    std::string lying = kOhlcBarsSchema;
    const std::string o = R"({ "name": "o", "dtype": "STREAM_FIELD_DTYPE_FLOAT32" })";
    const std::string cl = R"({ "name": "c", "dtype": "STREAM_FIELD_DTYPE_FLOAT32" })";
    lying.replace(lying.find(o), o.size(), "@@");
    lying.replace(lying.find(cl), cl.size(), o);
    lying.replace(lying.find("@@"), 2, cl);
    check(neg.mb.registerStreamSchema(lying).ok() && neg.mb.load(streamJson).ok(),
          "A(neg): a schema with o/c swapped registers");
    for (const auto& ch : chunks) ingest(neg, frame(1, ch));
    std::string nwhy;
    const bool same = sameView(neg, c, nwhy);
    check(!same,
          "A(neg): swapped lanes give a different view, so the comparison can fail [" + nwhy +
              "]");
  }

  // The fit is visibleX: moving the window refits both identically.
  check(s.mb.setVisibleXWindow(4, 9).ok() && c.mb.setVisibleXWindow(4, 9).ok(),
        "A: a visible-X window applies to both");
  std::string why;
  { const bool same = sameView(s, c, why); check(same, "A: after a window change, same view [" + why + "]"); }

  // A source using a SUBSET of the stream's fields reads only those lanes.
  Host sub;
  const std::string subJson = R"({"version":"dc-manifest/1","id":"close-line",
"data":{"sources":[{"id":"bars","type":"stream","consume":"append","stream":"bars","fields":["c"]}]},
"scales":[{"id":"sx","type":"linear","domainFrom":{"data":"bars","field":"x"},"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"close","type":"line","from":"bars","pipeline":"line2d@1",
  "encoding":{"x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"c"}}}],
"fit":[{"type":"fit.lifetime@1","scale":"sy"}],
"follow":{"type":"follow.live@1"}})";
  check(sub.mb.load(subJson).ok(), "A: a subset manifest loads before its schema");
  check(sub.mb.registerStreamSchema(kOhlcBarsSchema).ok(),
        "A: the schema registers after the manifest");
  auto rsub = ingest(sub, frame(1, bars(0, 4)));
  check(rsub.result.ok() && sub.mb.rowCount("bars") == 4, "A: subset source ingests 4 rows");
  const auto cbuf = sub.mb.manifest()->columnBufferId("bars", "c");
  const auto xbuf = sub.mb.manifest()->columnBufferId("bars", "x");
  bool lanesRight = cbuf && xbuf;
  if (lanesRight) {
    const auto src = sub.mb.columnSource();
    const auto want = bars(0, 4);
    for (int i = 0; i < 4; ++i) {
      float cv, xv;
      std::memcpy(&cv, src.data(*cbuf) + 4 * i, 4);
      std::memcpy(&xv, src.data(*xbuf) + 4 * i, 4);
      lanesRight = lanesRight && cv == want[i].c && xv == want[i].x;
    }
  }
  check(lanesRight, "A: column 'c' holds lane c and column 'x' lane x, record by record");
}

void testFieldAbsent() {
  std::printf("B. a field the schema does not carry fails naming it\n");
  const std::string badSource =
      R"({"id":"bars","type":"stream","consume":"append","stream":"bars","fields":["o","h","l","c","v"]})";
  const std::string json = std::string(R"({"version":"dc-manifest/1","id":"v",
"data":{"sources":[)") + badSource + R"(]},
"scales":[{"id":"sx","type":"linear","domainFrom":{"data":"bars","field":"x"},"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"vol","type":"line","from":"bars","pipeline":"line2d@1",
  "encoding":{"x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"v"}}}],
"fit":[{"type":"fit.lifetime@1","scale":"sy"}],
"follow":{"type":"follow.live@1"}})";

  {  // schema first, then the manifest
    Host h;
    check(h.mb.registerStreamSchema(kOhlcBarsSchema).ok(), "B: schema registers");
    auto r = h.mb.load(json);
    check(!r.ok() && r.status == dc::ManifestStatus::UnknownColumn && has(r.message, "'v'") &&
              has(r.message, "'bars'"),
          "B: loadManifest after the schema fails naming field 'v' [" + r.message + "]");
    check(!h.mb.loaded(), "B: ... and nothing was loaded");
  }
  {  // manifest first, then the schema
    Host h;
    check(h.mb.load(json).ok(), "B: the manifest loads with no schema yet");
    auto r = h.mb.registerStreamSchema(kOhlcBarsSchema);
    check(!r.ok() && r.status == dc::ManifestStatus::UnknownColumn && has(r.message, "'v'"),
          "B: registerStreamSchema after the manifest fails naming field 'v' [" + r.message +
              "]");
    check(h.mb.streamSchemaCount() == 0, "B: ... and the schema is not registered");
    auto f = ingest(h, frame(1, bars(0, 2)));
    check(f.result.ok() && f.droppedFrames == 1 && h.mb.droppedUnregisteredFrames() == 1 &&
              h.mb.rowCount("bars") == 0,
          "B: ... so its frames are counted as unregistered, not ingested");
  }
  {  // kind mismatch
    Host h;
    check(h.mb.registerStreamSchema(kOhlcBarsSchema).ok(), "B: schema registers");
    auto r = h.mb.load(candleManifest(
        R"({"id":"bars","type":"stream","consume":"append","stream":"bars","kind":"trades","fields":["o","h","l","c"]})"));
    check(!r.ok() && has(r.message, "'trades'") && has(r.message, "'ohlc-bars'"),
          "B: a kind mismatch fails naming both kinds [" + r.message + "]");
  }
  {  // manifest-level errors of the unit itself
    Host h;
    auto r = h.mb.load(candleManifest(
        R"({"id":"bars","type":"stream","consume":"append","stream":"bars","fields":["x","o","h","l","c"]})"));
    check(!r.ok() && has(r.message, "'x' is reserved"), "B: listing 'x' is refused [" +
                                                            r.message + "]");
    r = h.mb.load(candleManifest(R"({"id":"bars","type":"stream","consume":"append","stream":"bars","fields":[]})"));
    check(!r.ok() && has(r.message, "'fields' is empty"), "B: empty fields refused");
    r = h.mb.load(candleManifest(
        R"({"id":"bars","type":"stream","consume":"append","stream":"bars","fields":["o","o","h","l","c"]})"));
    check(!r.ok() && has(r.message, "listed twice"), "B: a duplicate field refused");
    r = h.mb.load(candleManifest(
        R"({"id":"bars","type":"stream","consume":"append","stream":"bars","bufferId":1,"fields":["o","h","l","c"]})"));
    check(!r.ok() && r.status == dc::ManifestStatus::UnknownParam && has(r.message, "bufferId"),
          "B: a manifest naming a bufferId is refused (D3) [" + r.message + "]");
    r = h.mb.load(candleManifest(
        R"({"id":"bars","type":"stream","consume":"append","stream":"bars","kind":"","fields":["o","h","l","c"]})"));
    check(!r.ok() && has(r.message, "kind"), "B: an empty 'kind' is refused, not read as no check");
    r = h.mb.load(candleManifest(R"({"id":"bars","type":"stream","consume":"append","fields":["o","h","l","c"]})"));
    check(!r.ok() && has(r.message, "stream"), "B: 'stream' is required");
  }
}

void testUnregistered() {
  std::printf("C. frames on an unregistered bufferId are counted, not ingested\n");
  Host h;
  check(h.mb.registerStreamSchema(kOhlcBarsSchema).ok(), "C: schema on bufferId 1");
  check(h.mb.load(candleManifest(kStreamSource)).ok(), "C: manifest loads");
  check(ingest(h, frame(1, bars(0, 3))).result.ok(), "C: 3 rows on bufferId 1");
  const auto before = storeBytes(h, dc::ManifestSceneBinding::kIdBase + 16 + 2);

  auto r = ingest(h, frame(7, bars(3, 4)));
  check(r.result.ok() && r.ingestedRecords == 0 && r.droppedFrames == 1,
        "C: a frame on bufferId 7 is dropped, not an error");
  check(h.mb.droppedUnregisteredFrames() == 1 && h.mb.droppedUnregisteredBytes() == 80,
        "C: ... and counted (1 frame, 80 payload bytes)");
  check(h.mb.rowCount("bars") == 3 &&
            storeBytes(h, dc::ManifestSceneBinding::kIdBase + 16 + 2) == before,
        "C: ... and nothing was ingested (rows and vertex bytes unchanged)");

  // Mixed call: unregistered + good frame.
  auto mixed = frame(9, bars(3, 2));
  auto good = frame(1, bars(3, 2));
  mixed.insert(mixed.end(), good.begin(), good.end());
  r = ingest(h, mixed);
  check(r.result.ok() && r.ingestedRecords == 2 && r.droppedFrames == 1 &&
            h.mb.rowCount("bars") == 5 && h.mb.droppedUnregisteredFrames() == 2,
        "C: a call mixing an unregistered and a bound frame ingests only the bound one");

  // A registered stream no loaded source uses: counted separately.
  check(h.mb.registerStreamSchema(R"({"name":"trades","fields":[{"name":"p","dtype":1}],"bufferId":2})")
            .ok(),
        "C: a second schema (dtype by number) registers");
  std::vector<std::uint8_t> t;
  t.push_back(1);
  putU32(t, 2);
  putU32(t, 0);
  putU32(t, 8);
  putF32(t, 0.0f);
  putF32(t, 1.0f);
  r = ingest(h, t);
  check(r.result.ok() && r.droppedFrames == 1 && h.mb.droppedUnboundFrames() == 1 &&
            h.mb.droppedUnregisteredFrames() == 2,
        "C: a frame on a stream no source uses is counted as unbound");

  // Review fix: a MALFORMED frame on that unused stream is dropped too, and does
  // not block a good frame on the drawn stream in the same call.
  {
    auto call = frame(1, bars(5, 2));
    auto junk = frame(2, bars(0, 1), 2);  // op 2, wrong stride for 'trades'
    call.insert(call.end(), junk.begin(), junk.end());
    r = ingest(h, call);
    check(r.result.ok() && r.ingestedRecords == 2 && r.droppedFrames == 1 &&
              h.mb.rowCount("bars") == 7 && h.mb.droppedUnboundFrames() == 2 &&
              r.ingestedBytes == 40,
          "C: a malformed frame on an unused stream is counted unbound and does not block "
          "the drawn stream [" +
              r.result.message + "]");
  }

  // No manifest at all: still counted, never an error.
  Host none;
  check(none.mb.registerStreamSchema(kOhlcBarsSchema).ok(), "C: schema with no manifest");
  r = ingest(none, frame(1, bars(0, 1)));
  check(r.result.ok() && none.mb.droppedUnboundFrames() == 1, "C: no manifest -> unbound count");
}

void testValidation() {
  std::printf("D. schema + frame validation; a refused call changes nothing\n");
  Host h;
  auto reg = [&](const std::string& j) { return h.mb.registerStreamSchema(j); };
  struct Case {
    const char* json;
    const char* needle;
    const char* what;
  };
  const Case cases[] = {
      {R"({"name":"s","fields":[]})", "'bufferId' is absent", "bufferId absent"},
      {R"({"name":"s","bufferId":0})", "'bufferId' is 0", "bufferId 0"},
      {R"({"name":"s","bufferId":-1})", "uint32", "bufferId negative"},
      {R"({"bufferId":3})", "'name'", "name absent"},
      {R"({"name":"","bufferId":3})", "'name'", "name empty"},
      {R"({"name":"s","bufferId":3,"fields":[{"name":"x","dtype":1}]})", "'x' is reserved",
       "field x"},
      {R"({"name":"s","bufferId":3,"fields":[{"name":"a","dtype":1},{"name":"a","dtype":1}]})",
       "declared twice", "duplicate field"},
      {R"({"name":"s","bufferId":3,"fields":[{"name":"a"}]})", "UNSPECIFIED",
       "dtype absent (UNSPECIFIED)"},
      {R"({"name":"s","bufferId":3,"fields":[{"name":"a","dtype":"STREAM_FIELD_DTYPE_UNSPECIFIED"}]})",
       "UNSPECIFIED", "dtype UNSPECIFIED"},
      {R"({"name":"s","bufferId":3,"fields":[{"name":"","dtype":1}]})", "non-empty",
       "empty field name"},
      {R"({"name":"s","bufferId":3,"colour":"red"})", "unknown field 'colour'", "unknown key"},
      {R"({"name":"s","bufferId":3,"timeBasis":{"baseMs":"0","periodMs":"0"}})", "periodMs",
       "period 0"},
      {R"({"name":"s","bufferId":3,"timeBasis":{"baseMs":"1.5","periodMs":"60000"}})",
       "baseMs", "int64 not integral"},
      {R"({"name":"s","bufferId":3,"buffer_id":3})", "given twice", "both spellings"},
      {R"({"type":"stream-schema","schema":{"name":"s","bufferId":3}})", "`schema` object",
       "the whole frame"},
      // Review fixes: duplicate keys NESTED in a field or the time basis (first-wins
      // would let the reserved 'x' or periodMs 0 through), and strtoll leniency.
      {R"({"name":"s","bufferId":3,"fields":[{"name":"a","name":"x","dtype":1}]})",
       "duplicate key 'fields[0].name'", "duplicate key inside a field"},
      {R"({"name":"s","bufferId":3,"timeBasis":{"periodMs":"60000","periodMs":"0"}})",
       "duplicate key 'timeBasis.periodMs'", "duplicate key inside timeBasis"},
      {R"({"name":"s","bufferId":" +3"})", "uint32", "bufferId with whitespace and '+'"},
      {R"([1,2])", "JSON object", "not an object"},
      {R"({"name":"s",)", "not JSON", "not JSON"},
  };
  for (const Case& c : cases) {
    auto r = reg(c.json);
    check(!r.ok() && has(r.message, c.needle),
          std::string("D: schema refused: ") + c.what + " [" + r.message + "]");
  }
  check(h.mb.streamSchemaCount() == 0, "D: none of them registered");
  auto ok = reg(R"({"name":"s","bufferId":"3","fields":[{"name":"a","dtype":"STREAM_FIELD_DTYPE_FLOAT32"}],
    "time_basis":{"base_ms":1764460800000,"period_ms":60000},"retention_records":0,"live":null})");
  check(ok.ok() && h.mb.streamSchema(3) && h.mb.streamSchema(3)->baseMs == 1764460800000LL &&
            h.mb.streamSchema(3)->hasRetention && h.mb.streamSchema(3)->retentionRecords == 0,
        "D: proto field names, int64 as numbers, uint32 as a string and null are accepted "
        "(protojson) [" +
            ok.message + "]");

  // Frames.
  Host f;
  check(f.mb.registerStreamSchema(kOhlcBarsSchema).ok() &&
            f.mb.load(candleManifest(kStreamSource)).ok(),
        "D: frame host ready");
  auto goodFrame = frame(1, bars(0, 2));
  struct FCase {
    std::vector<std::uint8_t> bytes;
    const char* needle;
    const char* what;
  };
  std::vector<FCase> fcases;
  {
    auto b = goodFrame;
    b.resize(10);
    fcases.push_back({b, "13-byte record header", "truncated header"});
  }
  {
    auto b = goodFrame;
    b.pop_back();
    fcases.push_back({b, "runs past the end", "payload overrun"});
  }
  {
    std::vector<std::uint8_t> b;
    b.push_back(1);
    putU32(b, 1);
    putU32(b, 0);
    putU32(b, 16);
    for (int i = 0; i < 4; ++i) putF32(b, 1.0f);
    fcases.push_back({b, "not whole records of 20 bytes", "stride mismatch"});
  }
  fcases.push_back({frame(1, bars(0, 1), 2), "updateRange", "op 2"});
  fcases.push_back({frame(1, bars(0, 1), 9), "unknown op 9", "op 9"});
  {
    auto rs = bars(0, 2);
    rs[1].h = std::numeric_limits<float>::quiet_NaN();
    fcases.push_back({frame(1, rs), "lane 'h' is not finite", "NaN lane"});
  }
  {  // an unregistered frame + a bad frame in one call: nothing counted
    auto b = frame(9, bars(0, 1));
    auto bad = frame(1, bars(0, 1), 2);
    b.insert(b.end(), bad.begin(), bad.end());
    fcases.push_back({b, "updateRange", "unregistered + bad in one call"});
  }
  {  // a good frame + a bad frame in one call: nothing appended
    auto b = goodFrame;
    auto bad = frame(1, bars(2, 1), 9);
    b.insert(b.end(), bad.begin(), bad.end());
    fcases.push_back({b, "unknown op", "good + bad in one call"});
  }
  for (const FCase& c : fcases) {
    auto r = f.mb.ingestFrame(c.bytes.data(), c.bytes.size());
    check(!r.result.ok() && has(r.result.message, c.needle) && r.ingestedRecords == 0,
          std::string("D: frame refused: ") + c.what + " [" + r.result.message + "]");
  }
  check(f.mb.rowCount("bars") == 0 && f.mb.droppedUnregisteredFrames() == 0 &&
            f.mb.drawItemIds().empty(),
        "D: after every refusal: no rows, nothing counted, nothing drawn");
  auto empty = f.mb.ingestFrame(nullptr, 0);
  check(empty.result.ok() && empty.ingestedRecords == 0, "D: an empty call is a no-op");
  auto zero = f.mb.ingestFrame(goodFrame.data(), 0);
  check(zero.result.ok(), "D: a zero-length call is a no-op");
  auto r = f.mb.ingestFrame(goodFrame.data(), goodFrame.size());
  check(r.result.ok() && f.mb.rowCount("bars") == 2, "D: the good frame alone then ingests");
}

void testReplace() {
  std::printf("E. schema replacement\n");
  Host h;
  check(h.mb.registerStreamSchema(kOhlcBarsSchema).ok() &&
            h.mb.load(candleManifest(kStreamSource)).ok(),
        "E: ready");
  check(h.mb.registerStreamSchema(kOhlcBarsSchema).ok() && h.mb.streamSchemaCount() == 1,
        "E: re-registering the identical schema is a no-op");
  std::string moved = kOhlcBarsSchema;
  moved.replace(moved.find("\"bufferId\": 1"), 13, "\"bufferId\": 5");
  check(h.mb.registerStreamSchema(moved).ok() && h.mb.streamSchemaCount() == 1 &&
            h.mb.streamSchema(5) && !h.mb.streamSchema(1) &&
            h.mb.streamSchemaByName("bars") == h.mb.streamSchema(5),
        "E: the same name on bufferId 5 supersedes bufferId 1");
  auto r = ingest(h, frame(1, bars(0, 2)));
  check(r.result.ok() && r.droppedFrames == 1 && h.mb.rowCount("bars") == 0,
        "E: a late record on the superseded bufferId is dropped as unregistered");
  r = ingest(h, frame(5, bars(0, 2)));
  check(r.result.ok() && h.mb.rowCount("bars") == 2, "E: the new bufferId ingests");
  check(h.mb.registerStreamSchema(
                R"({"name":"other","fields":[{"name":"q","dtype":1}],"bufferId":5})")
                .ok() &&
            !h.mb.streamSchemaByName("bars") && h.mb.streamSchemaByName("other"),
        "E: a different name on the same bufferId supersedes the old binding");
  h.mb.clear();
  check(h.mb.streamSchemaCount() == 0 && h.mb.droppedUnregisteredFrames() == 0,
        "E: clear() forgets schemas and counters");
}

void testControlPathUntouched() {
  std::printf("F. D7: the control path's buffer with the same id is never touched\n");
  Host h;
  check(h.cp.applyJsonText(R"({"cmd":"createBuffer","id":1,"byteLength":0})").ok,
        "F: control-path buffer 1 exists");
  const std::uint8_t ctl[] = {1, 1, 0, 0, 0, 0, 0, 0, 0, 4, 0, 0, 0, 0xAA, 0xBB, 0xCC, 0xDD};
  h.ingest.processBatch(ctl, sizeof ctl);
  check(h.mb.registerStreamSchema(kOhlcBarsSchema).ok() &&
            h.mb.load(candleManifest(kStreamSource)).ok(),
        "F: manifest + schema on bufferId 1");
  auto r = ingest(h, frame(1, bars(0, 5)));
  check(r.result.ok() && h.mb.rowCount("bars") == 5, "F: 5 rows ingested by the manifest");
  check(h.ingest.getBufferSize(1) == 4 && h.ingest.getBufferData(1)[0] == 0xAA &&
            h.scene.getBuffer(1) != nullptr,
        "F: the control path's buffer 1 still holds its 4 bytes");
}

}  // namespace

int main() {
  std::printf("=== ENC-1695: source.stream@1 + registerStreamSchema / ingestFrame ===\n");
  testEquivalence();
  testFieldAbsent();
  testUnregistered();
  testValidation();
  testReplace();
  testControlPathUntouched();
  std::printf("%s (%d failure%s)\n", g_fail == 0 ? "ALL PASS" : "FAILED", g_fail,
              g_fail == 1 ? "" : "s");
  return g_fail == 0 ? 0 : 1;
}
