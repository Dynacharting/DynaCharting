// ENC-1795 — play frames along a declared time key (play.frames@1;
// specs/2026-12-01-chart-fill/SPEC.md D-z). A scrubbable view declares time as a
// key bucketed at the frame rate; the view draws one frame at a time: the per-key
// merged state (ENC-1784, the higher watermark wins) of that key value. One region
// form, no fill-path change.
//
// What it proves:
//   A. (acceptance) A view keyed by (time at the frame rate, price, depth level)
//      plays forward frame by frame and scrubs back; at EVERY frame the drawn
//      columns equal a reference model (per key, the highest watermark wins;
//      the frame's rows in tuple order) and the render store equals one full
//      build over them. That holds after a region reply fills EARLIER frames,
//      including one record that loses on watermark (arrival order would win it).
//      A record merged into a frame not shown leaves the drawing untouched and is
//      drawn when that frame is shown; one merged into the shown frame redraws.
//      Until the host moves it (and after `live`) the view follows the newest
//      frame as data arrives. An empty step is an empty frame.
//   B. Negative controls (the check can fail): consecutive frames differ, so a
//      wrong frame would not pass; the arrival-order-wins model disagrees with
//      what is drawn; and a binding WITHOUT play draws every frame at once.
//   C. Refusals, by name and with nothing changed.
#include "dc/commands/CommandProcessor.hpp"
#include "dc/manifest/ManifestSceneBinding.hpp"
#include "dc/manifest/ManifestValidator.hpp"
#include "dc/render/CpuBufferStore.hpp"
#include "dc/scene/ResourceRegistry.hpp"
#include "dc/scene/Scene.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <tuple>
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
std::vector<std::uint8_t> frameBytes(std::uint32_t bufferId, const std::vector<std::uint8_t>& p) {
  W w;
  w.u(1, 1);
  w.u(bufferId, 4);
  w.u(0, 4);
  w.u(p.size(), 4);
  w.b.insert(w.b.end(), p.begin(), p.end());
  return w.b;
}

// ---- the stream: time (event time, int64 ns, COMPACT on the wire, one step =
// one frame at 10 frames/s) x price (float64, FULL) x level (int64, ordered,
// FULL). One field, size.
constexpr std::int64_t kBase = 1764460800000000000LL;
constexpr std::int64_t kStep = 100000000LL;  // 100 ms: the frame rate is 10/s
std::string schema(bool levelCategorical = false, bool timeCompact = true) {
  const std::string enc =
      timeCompact ? R"JSON({"form":"STREAM_KEY_ENCODING_FORM_COMPACT","compact":{
     "base":{"int64Value":"1764460800000000000"},"step":{"int64Value":"100000000"},
     "countDtype":"STREAM_KEY_COUNT_DTYPE_INT32"}})JSON"
                  : std::string("{}");
  return R"JSON({"name":"depth","kind":"depth-frames",
 "fields":[{"name":"size","dtype":"STREAM_FIELD_DTYPE_FLOAT32"}],
 "live":true,"bufferId":11,"recordLayout":"STREAM_RECORD_LAYOUT_KEYED",
 "keys":[{"name":"time","dtype":"STREAM_KEY_DTYPE_INT64","kind":"STREAM_KEY_KIND_ORDERED",
   "grid":{"int64Value":"100000000"},"eventTime":true,"encoding":)JSON" +
         enc + R"JSON(},
  {"name":"price","dtype":"STREAM_KEY_DTYPE_FLOAT64","kind":"STREAM_KEY_KIND_ORDERED",
   "grid":{"float64Value":0.25},"encoding":{}},
  {"name":"level","dtype":"STREAM_KEY_DTYPE_INT64",)JSON" +
         (levelCategorical
              ? std::string(R"("kind":"STREAM_KEY_KIND_CATEGORICAL","labels":["l0","l1"],)")
              : std::string(R"("kind":"STREAM_KEY_KIND_ORDERED",)")) +
         R"JSON("encoding":{}}]})JSON";
}
// x = price, y = size; a point per (price, level) and a line through them.
std::string manifest(const std::string& play = R"({"type":"play.frames@1","source":"book","key":"time"})",
                     const std::string& extra = "") {
  std::string m = R"({"version":"dc-manifest/1","id":"enc1795",
"data":{"sources":[{"id":"book","type":"stream","stream":"depth",
  "keys":["time","price","level"],"fields":["size"],"consume":"latestPerBucket"}]},
"scales":[{"id":"sx","type":"linear","domain":[99,101],"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"pts","type":"point","from":"book",
   "encoding":{"x":{"scale":"sx","field":"price"},"y":{"scale":"sy","field":"size"}}},
  {"id":"ln","type":"line","from":"book",
   "encoding":{"x":{"scale":"sx","field":"price"},"y":{"scale":"sy","field":"size"}}}],
"fit":[{"type":"fit.fixed@1","scale":"sy","min":0,"max":20}],
"follow":{"type":"follow.live@1"})";
  if (!play.empty()) m += R"(,"play":)" + play;
  return m + extra + "}";
}

struct Rec {
  std::int32_t n;  // time step = frame
  double price;
  std::int64_t level;
  float size;
  std::int64_t wm;
};
std::vector<std::uint8_t> recs(const std::vector<Rec>& rs) {
  W w;
  for (const auto& r : rs) {
    w.i32(r.n);
    w.f64(r.price);
    w.i64(r.level);
    w.f32(r.size);
    w.i64(r.wm);
  }
  return w.b;
}
std::string live(Host& h, const std::vector<Rec>& rs) {
  const auto f = frameBytes(11, recs(rs));
  return h.mb.ingestFrame(f.data(), f.size()).result.message;
}
// Frame n: 3 prices x 2 levels, sizes distinct per frame (so frames differ).
std::vector<Rec> frameRecs(int n, std::int64_t wm, float bump = 0.0f) {
  std::vector<Rec> out;
  for (int p = 0; p < 3; ++p)
    for (int l = 0; l < 2; ++l)
      out.push_back({n, 99.5 + 0.5 * p, l,
                     1.0f + static_cast<float>((n * 7 + p * 3 + l) % 13) + bump, wm});
  return out;
}

// The reference model: per key tuple, the record with the HIGHEST watermark
// (the first on a tie). `arrival`: the falsified rule, the latest arrival wins.
struct Ref {
  bool arrival{false};
  std::map<std::tuple<std::int32_t, double, std::int64_t>, std::pair<std::int64_t, float>> m;
  void add(const std::vector<Rec>& rs) {
    for (const auto& r : rs) {
      const auto k = std::make_tuple(r.n, r.price, r.level);
      auto it = m.find(k);
      if (it == m.end() || arrival || r.wm > it->second.first) m[k] = {r.wm, r.size};
    }
  }
  // The frame's columns: time (the step), price, level, size — tuple order.
  std::vector<std::vector<float>> frame(std::int32_t f) const {
    std::vector<std::vector<float>> c(4);
    for (const auto& [k, v] : m) {
      if (std::get<0>(k) != f) continue;
      c[0].push_back(static_cast<float>(std::get<0>(k)));
      c[1].push_back(static_cast<float>(std::get<1>(k)));
      c[2].push_back(static_cast<float>(std::get<2>(k)));
      c[3].push_back(v.second);
    }
    return c;
  }
};

std::vector<float> column(const Host& h, const char* col) {
  const auto id = h.mb.manifest()->columnBufferId("book", col);
  if (!id) return {};
  const auto cs = h.mb.columnSource();
  const std::size_t n = cs.size(*id) / 4;
  std::vector<float> out(n);
  if (n) std::memcpy(out.data(), cs.data(*id), 4 * n);
  return out;
}
std::vector<std::vector<float>> drawn(const Host& h) {
  return {column(h, "time"), column(h, "price"), column(h, "level"), column(h, "size")};
}

// The store equals ONE full build over the binding's (drawn) columns.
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

// The drawn frame is frame `f` of `ref`, and the store is its full build.
std::string isFrame(const Host& h, const Ref& ref, std::int32_t f) {
  const auto want = ref.frame(f);
  const auto got = drawn(h);
  if (got != want)
    return "drawn columns are not frame " + std::to_string(f) + " (" +
           std::to_string(got[0].size()) + " rows drawn, " + std::to_string(want[0].size()) +
           " expected)";
  if (h.mb.rowCount("book") != want[0].size()) return "rowCount is not the frame's";
  return sameAsFullBuild(h);
}

dc::ManifestResult play(Host& h, const std::string& json) { return h.mb.setPlayInput(json); }
std::string seek(int n) { return R"({"op":"seek","frame":)" + std::to_string(n) + "}"; }
std::string step(int k) { return R"({"op":"step","by":)" + std::to_string(k) + "}"; }

bool setup(Host& h) {
  return h.mb.load(manifest()).ok() && h.mb.registerStreamSchema(schema()).ok();
}

}  // namespace


int main() {
  std::printf("ENC-1795 play.frames@1 — frames along a declared time key\n");

  // ===== A. acceptance ======================================================
  {
    std::printf("A. play forward, scrub back, a region fills earlier frames\n");
    Host h;
    check(setup(h), "manifest + schema accepted");
    check(has(h.mb.playJson(), R"("declared":true)") &&
              has(h.mb.playJson(), R"("hasFrame":false)"),
          "before data: play declared, no frame shown — " + h.mb.playJson());
    Ref ref;
    // Live frames 10..19 arrive, one frame per call: the view follows them.
    for (int n = 10; n < 20; ++n) {
      const auto rs = frameRecs(n, 100 + n);
      ref.add(rs);
      const std::string err = live(h, rs);
      check(err.empty(), "live frame " + std::to_string(n) + " ingested " + err);
      const std::string e = isFrame(h, ref, n);
      check(e.empty(), "following: frame " + std::to_string(n) + " drawn as it arrives " + e);
    }
    check(has(h.mb.playJson(), R"("following":true)") &&
              has(h.mb.playJson(), R"("frame":19)") &&
              has(h.mb.playJson(), R"("held":[10,19])") &&
              has(h.mb.playJson(), R"("rows":6,"heldRows":60)") &&
              has(h.mb.playJson(),
                  "\"value\":\"" + std::to_string(kBase + 19 * kStep) + "\""),
          "playState: following frame 19 = base + 19 * step, 6 rows of 60 held — " +
              h.mb.playJson());

    // Play forward from 10, one step at a time.
    check(play(h, seek(10)).ok(), "seek 10");
    check(isFrame(h, ref, 10).empty(), "frame 10 " + isFrame(h, ref, 10));
    for (int n = 11; n < 20; ++n) {
      check(play(h, step(1)).ok(), "step +1 to " + std::to_string(n));
      const std::string e = isFrame(h, ref, n);
      check(e.empty(), "play forward: frame " + std::to_string(n) + " " + e);
    }
    // Scrub back, and around.
    for (int n : {18, 15, 12, 11, 16, 10}) {
      check(play(h, seek(n)).ok(), "scrub to " + std::to_string(n));
      const std::string e = isFrame(h, ref, n);
      check(e.empty(), "scrub back: frame " + std::to_string(n) + " " + e);
    }
    check(play(h, step(-1)).ok() && isFrame(h, ref, 9).empty() && h.mb.rowCount("book") == 0,
          "step back past the held frames: frame 9 is empty (no data, no rows)");
    check(sameAsFullBuild(h).empty(), "an empty frame's store is the full build of no rows");

    // A region reply fills EARLIER frames 0..9 and overlaps 10..12: a higher
    // watermark at 10 wins, a LOWER one at 12 loses (arrival order would win it).
    check(play(h, seek(15)).ok(), "hold at frame 15 while the region arrives");
    const dc::Id ptsBuf = h.mb.manifest()->compiledMarks()[0].result.geometry.vertexBufferId;
    const std::uint64_t vBefore = h.store.getCpuDataVersion(ptsBuf);
    std::vector<Rec> region;
    for (int n = 0; n < 10; ++n) {
      const auto rs = frameRecs(n, 50 + n);
      region.insert(region.end(), rs.begin(), rs.end());
    }
    const auto hi10 = frameRecs(10, 500, 3.0f);  // higher watermark: wins
    const auto lo12 = frameRecs(12, 1, 5.0f);    // lower watermark: loses
    region.insert(region.end(), hi10.begin(), hi10.end());
    region.insert(region.end(), lo12.begin(), lo12.end());
    ref.add(region);
    const auto rb = recs(region);
    const std::string ranges =
        R"([{"key":"time","lo":{"int64Value":")" + std::to_string(kBase) +
        R"("},"hi":{"int64Value":")" + std::to_string(kBase + 12 * kStep) + R"("}}])";
    const auto rr = h.mb.ingestRegionRanges("depth", ranges, rb.data(), rb.size());
    check(rr.result.ok(), "region reply over frames 0..12 merged " + rr.result.message);
    check(isFrame(h, ref, 15).empty(), "frame 15 (not in the region) is still drawn");
    check(h.store.getCpuDataVersion(ptsBuf) ==
              vBefore,
          "a region that does not touch the shown frame writes no vertex byte");
    check(has(h.mb.playJson(), R"("held":[0,19])"), "held frames now 0..19 — " + h.mb.playJson());
    for (int n = 0; n <= 19; ++n) {
      check(play(h, seek(n)).ok(), "seek " + std::to_string(n));
      const std::string e = isFrame(h, ref, n);
      check(e.empty(), "after the region: frame " + std::to_string(n) + " " + e);
    }
    {
      Ref arrival;
      arrival.arrival = true;
      for (int n = 10; n < 20; ++n) arrival.add(frameRecs(n, 100 + n));
      arrival.add(region);
      check(play(h, seek(12)).ok() && drawn(h) != arrival.frame(12) &&
                drawn(h) == ref.frame(12),
            "B: frame 12 is the higher watermark's; arrival-order-wins disagrees (the "
            "check can see the rule)");
    }

    // A live record into the SHOWN frame redraws it; into another frame it is
    // held and drawn when that frame is shown.
    check(play(h, seek(11)).ok(), "hold at 11");
    const auto up11 = std::vector<Rec>{{11, 100.0, 1, 19.0f, 900}};
    const auto up17 = std::vector<Rec>{{17, 99.5, 0, 18.0f, 900}};
    ref.add(up11);
    check(live(h, up11).empty() && isFrame(h, ref, 11).empty(),
          "a higher-watermark record for the shown frame redraws it");
    ref.add(up17);
    check(live(h, up17).empty() && isFrame(h, ref, 11).empty(),
          "a record for another frame leaves the shown frame as it was");
    check(has(h.mb.playJson(), R"("following":false,"hasFrame":true,"frame":11)"),
          "held at 11: a live record does not move a held frame — " + h.mb.playJson());
    check(play(h, seek(17)).ok() && isFrame(h, ref, 17).empty(),
          "frame 17 shows the record merged while it was not shown");

    // live: follow the newest frame again, and keep following as data arrives.
    check(play(h, R"({"op":"live"})").ok() && isFrame(h, ref, 19).empty(),
          "live: back to the newest frame (19)");
    const auto f20 = frameRecs(20, 120);
    ref.add(f20);
    check(live(h, f20).empty() && isFrame(h, ref, 20).empty(),
          "following: a new frame 20 is drawn as it arrives");
    // An empty step.
    check(play(h, seek(100)).ok() && h.mb.rowCount("book") == 0 &&
              has(h.mb.playJson(), R"("frame":100)") && sameAsFullBuild(h).empty(),
          "seek to a step with no data: an empty frame");
  }

  // ===== B. negative controls ==============================================
  {
    std::printf("B. negative controls\n");
    Ref ref;
    for (int n = 10; n < 20; ++n) ref.add(frameRecs(n, 1));
    bool allDiffer = true;
    for (int n = 10; n < 19; ++n) allDiffer = allDiffer && ref.frame(n) != ref.frame(n + 1);
    check(allDiffer, "consecutive frames differ, so a wrong frame cannot pass");
    // Without play, the same view draws every frame at once.
    Host h;
    check(h.mb.load(manifest("")).ok() && h.mb.registerStreamSchema(schema()).ok(),
          "the same view with no `play`");
    std::vector<Rec> all;
    for (int n = 10; n < 20; ++n) {
      const auto rs = frameRecs(n, 1);
      all.insert(all.end(), rs.begin(), rs.end());
    }
    check(live(h, all).empty() && h.mb.rowCount("book") == 60 && drawn(h) != ref.frame(19),
          "no play: 60 rows drawn, not one frame (the frame filter is what play adds)");
    check(h.mb.playJson() == R"({"declared":false})", "no play: playState says so");
    check(!h.mb.setPlayInput(R"({"op":"live"})").ok() &&
              has(h.mb.setPlayInput(R"({"op":"live"})").message, "plays nothing"),
          "C: setPlayInput without play is refused by name");
  }

  // ===== D. a played frame is drawn exactly as a view holding only it ========
  // The control: the same view with no `play`, fed only the shown frame. Every
  // frame a played view draws is a refold on a fresh load with the follow window
  // in force, which re-anchors the X reference to the window; the x axis must
  // still land on the data (Guide.cpp viewOf — found in Chrome, ENC-1795).
  {
    std::printf("D. a played frame draws as a view holding only that frame (axis included)\n");
    const std::string axis = R"(,"layout":{"type":"pane"},"axes":[{"type":"axis.x@1","scale":"sx"}])";
    Host P, C;
    check(P.mb.load(manifest(R"({"type":"play.frames@1","source":"book","key":"time"})", axis))
                  .ok() &&
              C.mb.load(manifest("", axis)).ok(),
          "played and control views (with an x axis) load");
    for (Host* h : {&P, &C}) {
      check(h->mb.registerStreamSchema(schema()).ok() && h->mb.setSurfaceSize(800, 600).ok(),
            "schema + surface");
    }
    for (int n = 10; n <= 12; ++n) check(live(P, frameRecs(n, 1)).empty(), "played: frame in");
    check(live(C, frameRecs(12, 1)).empty(), "control: frame 12 only");
    check(drawn(P) == drawn(C), "the played view draws frame 12's rows, as the control does");
    // Each data vertex where it is SHOWN: encoded x through the mark's transform.
    auto shownX = [](const Host& h) {
      std::vector<double> xs;
      const dc::Id di = h.mb.drawItemIds().empty() ? 0 : h.mb.drawItemIds()[0];
      const dc::DrawItem* item = h.scene.getDrawItem(di);
      const dc::Geometry* g = item ? h.scene.getGeometry(item->geometryId) : nullptr;
      if (!g) return xs;
      double sx = 1.0, tx = 0.0;
      if (const dc::Transform* t = h.scene.getTransform(item->transformId)) {
        sx = t->params.sx;
        tx = t->params.tx;
      }
      const auto n = h.store.getCpuDataSize(g->vertexBufferId) / 4;
      const float* f = reinterpret_cast<const float*>(h.store.getCpuData(g->vertexBufferId));
      for (std::size_t i = 0; i + 1 < n; i += 2) xs.push_back(sx * f[i] + tx);
      return xs;
    };
    const auto px = shownX(P), cx = shownX(C);
    bool same = !px.empty() && px.size() == cx.size();
    for (std::size_t i = 0; same && i < px.size(); ++i) same = std::fabs(px[i] - cx[i]) < 1e-5;
    check(same, "every point is shown at the same x (" + std::to_string(px.size()) + " values)");
    auto guideBytes = [](const Host& h) {
      const dc::Id buf = dc::ManifestSceneBinding::kIdBase + dc::ManifestSceneBinding::kGuideOffset;
      const auto n = h.store.getCpuDataSize(buf);
      const float* f = reinterpret_cast<const float*>(h.store.getCpuData(buf));
      return std::vector<float>(f, f + n / 4);
    };
    const auto pg = guideBytes(P), cg = guideBytes(C);
    bool gsame = !pg.empty() && pg.size() == cg.size();
    for (std::size_t i = 0; gsame && i < pg.size(); ++i) gsame = std::fabs(pg[i] - cg[i]) < 1e-5f;
    check(gsame, "the x axis spine and ticks are where the control draws them (" +
                     std::to_string(pg.size() / 4) + " segments)");
    check(has(P.mb.viewportJson(), R"("x1":100.5)"),
          "the follow window ends at the newest price, not the domain — " + P.mb.viewportJson());
  }

  // ===== C. refusals ========================================================
  {
    std::printf("C. refusals\n");
    {
      dc::Manifest m;
      const std::string bad = R"({"version":"dc-manifest/1","id":"x",
"data":{"sources":[{"id":"d","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"scales":[{"id":"sx","type":"linear","domain":[0,1],"range":"width"},
  {"id":"sy","type":"linear","range":"height"}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"y"}}}],
"fit":[{"type":"fit.fixed@1","scale":"sy","min":0,"max":1}],
"play":{"type":"play.frames@1","source":"d","key":"t"}})";
      const auto r = m.load(bad);
      check(!r.ok() && has(r.message, "not KEYED"), "a source that is not keyed: " + r.message);
      const auto r2 = m.load(manifest(R"({"type":"play.frames@1","source":"nope","key":"time"})"));
      check(!r2.ok() && r2.status == dc::ManifestStatus::DanglingRef,
            "an undeclared source: " + r2.message);
      const auto r3 = m.load(manifest(R"({"type":"play.frames@1","source":"book","key":"time","x":1})"));
      check(!r3.ok() && r3.status == dc::ManifestStatus::UnknownParam,
            "an unknown param: " + r3.message);
      const auto r4 = m.load(manifest(R"({"type":"play.frames@1","source":"book"})"));
      check(!r4.ok(), "a missing key: " + r4.message);
      const auto r5 = m.load(manifest(
          R"({"type":"play.frames@1","source":"book","key":"time"})",
          R"(,"discover":[{"type":"discover.onEnter@1","source":"book"},
            {"type":"discover.bound@1","source":"book","extent":50}])"));
      check(!r5.ok() && has(r5.message, "evicts rows"), "a bound on the played source: " +
                                                            r5.message);
      dc::ManifestValidator v;
      check(v.validate(manifest()).valid(), "the validator accepts the play manifest");
    }
    {
      Host h;
      check(h.mb.load(manifest(R"({"type":"play.frames@1","source":"book","key":"tick"})"))
                .ok(),
            "a key the schema has not been seen for yet loads");
      const auto r = h.mb.registerStreamSchema(schema());
      check(!r.ok() && has(r.message, "plays key 'tick'"),
            "…and the schema that lacks it is refused by name: " + r.message);
    }
    {
      Host h;
      check(h.mb.registerStreamSchema(schema(/*levelCategorical=*/true)).ok(),
            "schema with a categorical level");
      const auto r = h.mb.load(manifest(R"({"type":"play.frames@1","source":"book","key":"level"})"));
      check(!r.ok() && has(r.message, "CATEGORICAL"), "a categorical key: " + r.message);
    }
    {
      Host h;
      check(h.mb.registerStreamSchema(schema(false, /*timeCompact=*/false)).ok(),
            "schema with no compact form for time");
      const auto r = h.mb.load(manifest());
      check(!r.ok() && has(r.message, "no compact form"), "a key with no step: " + r.message);
    }
    {
      Host h;
      check(setup(h), "setup");
      auto r = play(h, step(1));
      check(!r.ok() && has(r.message, "none is shown"), "step with nothing held: " + r.message);
      check(live(h, frameRecs(10, 1)).empty(), "frame 10 in");
      const std::string before = h.mb.playJson();
      for (const char* bad : {R"({"op":"seek","frame":1.5})", R"({"op":"seek","frame":16777217})",
                              R"({"op":"step","by":0.5})", R"({"op":"jump"})",
                              R"({"op":"seek"})", R"({"op":"seek","frame":3,"by":1})",
                              R"({"op":"seek","frame":"3"})", R"(nope)"}) {
        const auto rr = play(h, bad);
        check(!rr.ok() && h.mb.playJson() == before,
              std::string("refused, nothing changed: ") + bad + " — " + rr.message);
      }
      // Review findings: a frame whose key value would wrap int64 is refused;
      // playState is valid JSON for any source id.
      {
        Host w;
        std::string s = schema();
        const std::string b = "1764460800000000000";
        s.replace(s.find(b), b.size(), "9223372036854775000");
        check(w.mb.load(manifest()).ok() && w.mb.registerStreamSchema(s).ok(),
              "a time key based 807 ns below INT64_MAX");
        const auto r1 = play(w, seek(100));
        check(!r1.ok() && has(r1.message, "without overflow") &&
                  w.mb.playJson().find("\"frame\"") == std::string::npos,
              "seek to a frame whose value wraps int64 is refused: " + r1.message);
        check(play(w, seek(0)).ok(), "frame 0 (value = base) is accepted");
        Host q;
        std::string m = manifest();
        for (std::size_t at; (at = m.find("\"book\"")) != std::string::npos;)
          m.replace(at, 6, R"("bo\"ok")");
        check(q.mb.load(m).ok(), "a source id holding a quote loads");
        check(has(q.mb.playJson(), R"("source":"bo\"ok")"),
              "playState escapes it — " + q.mb.playJson());
      }
      const auto ev = h.mb.evictOutside("book", 0, 5);
      check(!ev.result.ok() && has(ev.result.message, "is played"),
            "evictOutside on the played source: " + ev.result.message);
      // A record off the declared grid is refused like any keyed refusal.
      check(h.mb.rowCount("book") == 6, "still one frame drawn");
    }
  }

  std::printf("%s (%d failure%s)\n", g_fail ? "FAIL" : "PASS", g_fail, g_fail == 1 ? "" : "s");
  return g_fail ? 1 : 0;
}
