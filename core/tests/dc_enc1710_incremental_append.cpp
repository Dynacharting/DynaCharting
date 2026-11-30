// ENC-1710 — incremental append: a manifest view encodes appended rows through
// EncodePass::compileInto (O(Δ)) instead of Manifest::build's full repack
// (manifest-view-plan SPEC §3 (d), D1/D2).
//
// The ticket's acceptance, checked here through the real ManifestSceneBinding
// (the code dc_engine_host's ingestColumns runs):
//   1. Appending k rows to an N-row table touches EXACTLY k records' bytes per
//      mark — measured on the render store's own pending-upload state (dirty
//      ranges / full-upload flag, enc1710_probe_store.hpp), at the tail offset —
//      for every v0 mark: candle, lineAA line, line2d line, point, rect.
//   2. After every append the store's bytes are byte-identical to ONE full
//      Manifest::build of the same manifest over the same columns, and the scene
//      geometry vertex counts equal that build's.
//   3. Ids are stable: the draw items, geometries and buffers are the same
//      objects before and after an append (nothing deleted and re-created).
//   4. A scale whose mapping moves forces a repack, and only then: an
//      auto-domain append inside the current domain stays incremental; one that
//      widens it repacks the marks that read it — and stays byte-identical.
//   5. NEGATIVE CONTROL: the instrument can see a full repack. After
//      resetIncremental() the same append touches the whole buffer, so a pass
//      of (1) is not the instrument being blind.
//   6. Scale::mappingKey sees every input map() reads (time base epoch, ordinal
//      codes) — a key that missed one would keep stale bytes silently.
//   7. The control path editing the manifest's scene between ingests (deleting
//      its pane, layer, a draw item or a vertex buffer; re-binding a draw item;
//      squatting on a reserved id) never leaves the store differing from a full
//      build — on a host wired like dc_engine_host, whose buffer-deleted hook
//      empties the render store.
#include "dc/commands/CommandProcessor.hpp"
#include "dc/ingest/IngestProcessor.hpp"
#include "dc/manifest/ManifestSceneBinding.hpp"
#include "dc/scene/ResourceRegistry.hpp"
#include "dc/scene/Scene.hpp"
#include "enc1710_probe_store.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace {

int g_fail = 0;
void check(bool cond, const std::string& msg) {
  std::printf("  %s: %s\n", cond ? "PASS" : "FAIL", msg.c_str());
  if (!cond) ++g_fail;
}

// Every v0 mark, X on literal domains and Y on fit.fixed@1 (ENC-1697: a fit is
// mandatory on a continuous y scale; fixed never moves its reference): the
// mapping never moves, so every append after the first must be a pure tail encode.
const char* kAllMarks = R"JSON(
{
  "version": "dc-manifest/1", "id": "enc1710-all-marks",
  "data": { "sources": [{ "id": "s", "columns": {
      "t": {"dtype":"timestamp"},
      "open": {"dtype":"f32"}, "high": {"dtype":"f32"},
      "low": {"dtype":"f32"},  "close": {"dtype":"f32"},
      "x0": {"dtype":"f32"},   "x1": {"dtype":"f32"} } }] },
  "scales": [
    { "id":"xt","type":"time","domain":[1700000000000, 1700600000000],"range":"width" },
    { "id":"yp","type":"linear","range":"height" },
    { "id":"xs","type":"linear","domain":[0, 100000],"range":"width" }
  ],
  "fit": [ {"type":"fit.fixed@1","scale":"yp","min":0,"max":200} ],
  "marks": [
    { "id":"candles","type":"candle","from":"s","pipeline":"instancedCandle@1",
      "encoding":{ "x":{"scale":"xt","field":"t"},
        "yOpen":{"scale":"yp","field":"open"},"yClose":{"scale":"yp","field":"close"},
        "yHigh":{"scale":"yp","field":"high"},"yLow":{"scale":"yp","field":"low"},
        "width":{"value":0.002},
        "color":{"condition":{"value":"#26a69a"},"value":"#ef5350"} } },
    { "id":"aa","type":"line","from":"s","pipeline":"lineAA@1",
      "encoding":{ "x":{"scale":"xt","field":"t"},"y":{"scale":"yp","field":"close"},
        "color":{"value":"#ffb300"} } },
    { "id":"hair","type":"line","from":"s","pipeline":"line2d@1",
      "encoding":{ "x":{"scale":"xt","field":"t"},"y":{"scale":"yp","field":"open"} } },
    { "id":"dots","type":"point","from":"s","pipeline":"points@1",
      "encoding":{ "x":{"scale":"xt","field":"t"},"y":{"scale":"yp","field":"high"} } },
    { "id":"bars","type":"rect","from":"s","pipeline":"instancedRect@1",
      "encoding":{ "x":{"scale":"xs","field":"x0"},"x2":{"scale":"xs","field":"x1"},
        "y":{"scale":"yp","field":"low"},"y2":{"scale":"yp","field":"high"} } }
  ]
}
)JSON";

// Bytes per emitted record, per mark (points: one 8B vertex per row; line2d:
// two 8B vertices per segment; lineAA/rect: one 16B record; candle: 24B).
const std::map<std::string, std::uint32_t> kStride = {
    {"candles", 24}, {"aa", 16}, {"hair", 16}, {"dots", 8}, {"bars", 16}};
// Records for an n-row table (a line has n-1 segments).
std::uint32_t recordsFor(const std::string& mark, std::size_t n) {
  if (mark == "aa" || mark == "hair") return n >= 2 ? static_cast<std::uint32_t>(n - 1) : 0;
  return static_cast<std::uint32_t>(n);
}

// (4): an auto-domained X ("auto" plots column y on x, so the y values below
// drive the X domain) next to a literal-domain X; both Y on fit.fixed@1.
const char* kAutoY = R"JSON(
{
  "version": "dc-manifest/1", "id": "enc1710-auto-x",
  "data": { "sources": [{ "id": "s", "columns": {
      "x": {"dtype":"f32"}, "y": {"dtype":"f32"}, "z": {"dtype":"f32"} } }] },
  "scales": [
    { "id":"sx","type":"linear","domain":[0, 100000],"range":"width" },
    { "id":"sa","type":"linear","domainFrom":{"data":"s","field":"y"},"range":"width" },
    { "id":"sz","type":"linear","range":"height" }
  ],
  "marks": [
    { "id":"auto","type":"point","from":"s","pipeline":"points@1",
      "encoding":{ "x":{"scale":"sa","field":"y"},"y":{"scale":"sz","field":"z"} } },
    { "id":"fixed","type":"point","from":"s","pipeline":"points@1",
      "encoding":{ "x":{"scale":"sx","field":"x"},"y":{"scale":"sz","field":"z"} } }
  ],
  "fit": [ {"type":"fit.fixed@1","scale":"sz","min":0,"max":10} ]
}
)JSON";

// ENC-1697 interaction: a fit.lifetime@1 Y. Its scale encodes against a sticky
// reference, so a fit that drifts stays an O(delta) append (the fit is a
// transform); only a re-anchor past kFitMaxRatio repacks.
const char* kLifetimeY = R"JSON(
{
  "version": "dc-manifest/1", "id": "enc1710-lifetime",
  "data": { "sources": [{ "id": "s", "columns": {
      "x": {"dtype":"f32"}, "y": {"dtype":"f32"}, "z": {"dtype":"f32"} } }] },
  "scales": [
    { "id":"sx","type":"linear","domain":[0, 100000],"range":"width" },
    { "id":"sy","type":"linear","range":"height" }
  ],
  "marks": [
    { "id":"life","type":"point","from":"s","pipeline":"points@1",
      "encoding":{ "x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"y"} } }
  ],
  "fit": [ {"type":"fit.lifetime@1","scale":"sy"} ]
}
)JSON";

using Cols = std::vector<dc::ManifestSceneBinding::ColumnValues>;

// Rows [from, from+n) of a deterministic series, inside every literal domain.
Cols rowsAll(std::size_t from, std::size_t n) {
  Cols c{{"t", {}}, {"open", {}}, {"high", {}}, {"low", {}}, {"close", {}},
         {"x0", {}}, {"x1", {}}};
  for (std::size_t k = 0; k < n; ++k) {
    const double i = static_cast<double>(from + k);
    const double base = 100.0 + 40.0 * std::sin(0.013 * i) + 7.0 * std::sin(0.7 * i);
    const double o = base, cl = base + 3.0 * std::cos(1.3 * i);
    c[0].values.push_back(1700000000000.0 + 1000.0 * i);
    c[1].values.push_back(o);
    c[2].values.push_back(std::max(o, cl) + 1.5);
    c[3].values.push_back(std::min(o, cl) - 1.5);
    c[4].values.push_back(cl);
    c[5].values.push_back(i);
    c[6].values.push_back(i + 0.8);
  }
  return c;
}

Cols rowsXYZ(std::size_t from, const std::vector<double>& ys) {
  Cols c{{"x", {}}, {"y", {}}, {"z", {}}};
  for (std::size_t k = 0; k < ys.size(); ++k) {
    c[0].values.push_back(static_cast<double>(from + k));
    c[1].values.push_back(ys[k]);
    c[2].values.push_back(static_cast<double>((from + k) % 10));
  }
  return c;
}

// Wired the way core/wasm/dc_engine_host.cpp wires its CommandProcessor: an
// IngestProcessor, and the ENC-1680 hook that re-mirrors a buffer into the
// render store whenever a command changes its ingest bytes — so a control-path
// `delete` of a buffer EMPTIES its render-store bytes, exactly as in the browser.
// (Without the hook a review-found regression passed here and failed in wasm.)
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
};

// (2): the store and the scene equal ONE full build over the same columns.
bool equalsFullBuild(Host& h, std::string* why, const char* only = nullptr) {
  why->clear();
  dc::Manifest ref;
  if (!ref.load(h.mb.manifestJson()).ok()) return *why = "reference load", false;
  if (!ref.build(h.mb.columnSource(), dc::ManifestSceneBinding::kIdBase + 16).ok())
    return *why = "reference build", false;
  for (const auto& cm : ref.compiledMarks()) {
    if (only && cm.id != only) continue;
    const auto& g = cm.result.geometry;
    const auto size = h.store.getCpuDataSize(g.vertexBufferId);
    if (size != cm.result.bytes.size()) {
      *why = cm.id + ": store " + std::to_string(size) + "B vs full build " +
             std::to_string(cm.result.bytes.size()) + "B";
      return false;
    }
    if (size && std::memcmp(h.store.getCpuData(g.vertexBufferId), cm.result.bytes.data(),
                            size) != 0) {
      *why = cm.id + ": store bytes differ from the full build";
      return false;
    }
    if (g.vertexCount == 0) continue;
    const dc::Geometry* live = h.scene.getGeometry(g.id);
    if (!live || live->vertexCount != g.vertexCount) {
      *why = cm.id + ": scene vertexCount differs from the full build";
      return false;
    }
    const dc::Buffer* b = h.scene.getBuffer(g.vertexBufferId);
    if (!b || b->byteLength != size) {
      *why = cm.id + ": scene buffer byteLength differs from the store";
      return false;
    }
  }
  return true;
}

// Runs the comparison and returns its verdict as a (bool, reason) pair packed so
// the reason exists before check() builds its message (argument evaluation order
// is unspecified, so `check(equalsFullBuild(h, &why), msg + why)` printed an
// empty reason).
struct Verdict {
  bool ok;
  std::string why;
};
Verdict fullBuildDiff(Host& h, std::string*) {
  std::string why;
  const bool ok = equalsFullBuild(h, &why);
  return {ok, why};
}
Verdict fullBuildDiffMark(Host& h, const char* mark) {
  std::string why;
  const bool ok = equalsFullBuild(h, &why, mark);
  return {ok, why};
}
void check(const Verdict& v, const std::string& msg) {
  check(v.ok, msg + (v.why.empty() ? "" : " [" + v.why + "]"));
}

const dc::CompiledMark* markOf(Host& h, const std::string& id) {
  return h.mb.manifest()->compiledMark(id);
}

}  // namespace

int main() {
  std::printf("=== ENC-1710 incremental append ===\n");

  // ------------------------------------------------------------------ (1)(2)(3)
  {
    Host h;
    auto r = h.mb.load(kAllMarks);
    if (!r.ok()) std::printf("    load: %s\n", r.message.c_str());
    check(r.ok(), "load: five-mark literal-domain manifest");

    std::size_t n = 0;
    r = h.mb.ingestColumns("s", rowsAll(0, 1000));
    n = 1000;
    check(r.ok() && h.mb.rowCount("s") == 1000, "first ingest: 1000 rows");
    std::string why;
    check(fullBuildDiff(h, &why), "first ingest: store == full build ");
    bool allRepacked = true;
    for (const auto& cm : h.mb.manifest()->compiledMarks()) allRepacked &= cm.repacked;
    check(allRepacked, "first ingest: every mark is packed whole (nothing was packed yet)");

    // Scene objects that must survive every append unchanged (3).
    std::map<std::string, const dc::DrawItem*> items;
    std::map<std::string, const dc::Geometry*> geos;
    for (const auto& cm : h.mb.manifest()->compiledMarks()) {
      items[cm.id] = h.scene.getDrawItem(cm.result.drawItem.id);
      geos[cm.id] = h.scene.getGeometry(cm.result.geometry.id);
    }
    const auto idsBefore = h.mb.drawItemIds();

    for (std::size_t k : {1u, 7u, 64u, 1u, 333u}) {
      h.store.settle();
      r = h.mb.ingestColumns("s", rowsAll(n, k));
      const std::size_t before = n;
      n += k;
      const std::string tag = "append " + std::to_string(k) + " to " +
                              std::to_string(before) + ": ";
      check(r.ok() && h.mb.rowCount("s") == n, tag + "accepted");

      for (const auto& [mark, stride] : kStride) {
        const dc::CompiledMark* cm = markOf(h, mark);
        if (!cm) { check(false, tag + mark + " compiled"); continue; }
        const dc::Id vb = cm->result.geometry.vertexBufferId;
        const std::uint64_t want =
            static_cast<std::uint64_t>(recordsFor(mark, n) - recordsFor(mark, before)) *
            stride;
        const std::uint32_t wantAt = recordsFor(mark, before) * stride;
        check(!cm->repacked && cm->packedFromRow == before,
              tag + mark + " encoded only rows [" + std::to_string(before) + ", " +
                  std::to_string(n) + ")");
        check(!h.store.fullPending(vb) && h.store.touched(vb) == want &&
                  h.store.firstDirty(vb) == wantAt,
              tag + mark + " touched " + std::to_string(h.store.touched(vb)) +
                  "B at +" + std::to_string(h.store.firstDirty(vb)) + " (want " +
                  std::to_string(want) + "B at +" + std::to_string(wantAt) + ")");
      }
      check(fullBuildDiff(h, &why), tag + "store + scene == full build ");
      bool same = h.mb.drawItemIds() == idsBefore;
      for (const auto& cm : h.mb.manifest()->compiledMarks()) {
        same &= h.scene.getDrawItem(cm.result.drawItem.id) == items[cm.id];
        same &= h.scene.getGeometry(cm.result.geometry.id) == geos[cm.id];
      }
      check(same, tag + "same draw items / geometries (ids stable, nothing re-created)");
    }

    // ------------------------------------------------------------------- (5)
    // Negative control: forget the packed state, append, and the instrument
    // must see the whole buffer go out — otherwise (1) proved nothing.
    h.store.settle();
    const_cast<dc::Manifest*>(h.mb.manifest())->resetIncremental();
    r = h.mb.ingestColumns("s", rowsAll(n, 5));
    n += 5;
    const dc::CompiledMark* c = markOf(h, "candles");
    const dc::Id vb = c->result.geometry.vertexBufferId;
    check(r.ok() && c->repacked && h.store.fullPending(vb) &&
              h.store.touched(vb) == static_cast<std::uint64_t>(n) * 24u,
          "negative control: after resetIncremental the append touches the whole "
          "candle buffer (" + std::to_string(h.store.touched(vb)) + "B)");
    check(fullBuildDiff(h, &why), "negative control: still == full build ");
  }

  // ---------------------------------------------------------------------- (4)
  {
    Host h;
    check(h.mb.load(kAutoY).ok(), "auto-x: load");
    check(h.mb.ingestColumns("s", rowsXYZ(0, {10, 50, 20, 40})).ok(), "auto-x: 4 rows");
    std::string why;

    h.store.settle();
    check(h.mb.ingestColumns("s", rowsXYZ(4, {30, 11, 49})).ok(), "auto-x: 3 rows inside [10,50]");
    check(!markOf(h, "auto")->repacked && !markOf(h, "fixed")->repacked,
          "auto-x: an append inside the domain keeps both marks incremental");
    check(h.store.touched(markOf(h, "auto")->result.geometry.vertexBufferId) == 3u * 8u,
          "auto-x: ... touching 3 points");
    check(fullBuildDiff(h, &why), "auto-x: == full build ");

    h.store.settle();
    check(h.mb.ingestColumns("s", rowsXYZ(7, {75})).ok(), "auto-x: 1 row widening to 75");
    const auto* a = markOf(h, "auto");
    const auto* f = markOf(h, "fixed");
    check(a->repacked && h.store.touched(a->result.geometry.vertexBufferId) == 8u * 8u,
          "auto-x: a widened domain repacks the mark that reads it (8 points)");
    check(!f->repacked && h.store.touched(f->result.geometry.vertexBufferId) == 8u,
          "auto-x: ... and only that one: the literal-domain mark appends 1 point");
    check(fullBuildDiff(h, &why), "auto-x: after the repack == full build ");

    h.store.settle();
    check(h.mb.ingestColumns("s", rowsXYZ(8, {60})).ok(), "auto-x: 1 row back inside");
    check(!markOf(h, "auto")->repacked, "auto-x: incremental again once the domain holds");
    check(fullBuildDiff(h, &why), "auto-x: == full build ");
  }

  // ---------------------------------------------------------------------- (4b)
  // ENC-1697 interaction: fit.lifetime@1 widens the fit on every new extreme,
  // but the scale encodes against a sticky reference, so the append stays a
  // tail and only the fit TRANSFORM moves. The drawn position (transform applied
  // to the encoded y) must equal a fresh full build's. Past kFitMaxRatio the
  // reference re-anchors: then the mark repacks, byte-identical to a fresh build.
  {
    Host h;
    std::string why;
    check(h.mb.load(kLifetimeY).ok() && h.mb.ingestColumns("s", rowsXYZ(0, {10, 50, 20, 40})).ok(),
          "lifetime: load + 4 rows (fit 10..50)");
    h.store.settle();
    check(h.mb.ingestColumns("s", rowsXYZ(4, {30, 11, 49, 75})).ok(),
          "lifetime: 4 rows widening the fit to 10..75 (ratio 1.6, no re-anchor)");
    const auto* life = markOf(h, "life");
    const dc::Id vb = life->result.geometry.vertexBufferId;
    check(!life->repacked && h.store.touched(vb) == 4u * 8u,
          "lifetime: the fit moved but the append is a 32B tail");
    // Drawn y = T.sy * encoded + T.ty, for the live binding and a fresh build.
    auto drawnMatchesFresh = [&](std::string* bad) {
      dc::Manifest ref;
      if (!ref.load(kLifetimeY).ok() ||
          !ref.build(h.mb.columnSource(), dc::ManifestSceneBinding::kIdBase + 16).ok())
        return *bad = "reference build", false;
      const auto& rb = ref.compiledMark("life")->result.bytes;
      const auto* lb = h.store.getCpuData(vb);
      if (rb.size() != h.store.getCpuDataSize(vb)) return *bad = "size", false;
      const auto lt = h.mb.manifest()->fit("sy")->transform;
      const auto rt = ref.fit("sy")->transform;
      for (std::size_t i = 0; i * 8 < rb.size(); ++i) {
        float lx, ly, rx, ry;
        std::memcpy(&lx, lb + i * 8, 4);
        std::memcpy(&ly, lb + i * 8 + 4, 4);
        std::memcpy(&rx, rb.data() + i * 8, 4);
        std::memcpy(&ry, rb.data() + i * 8 + 4, 4);
        const double dl = static_cast<double>(lt.sy) * ly + lt.ty;
        const double dr = static_cast<double>(rt.sy) * ry + rt.ty;
        if (lx != rx || std::fabs(dl - dr) > 1e-5) {
          *bad = "row " + std::to_string(i) + ": drawn y " + std::to_string(dl) + " vs " +
                 std::to_string(dr);
          return false;
        }
      }
      return true;
    };
    std::string bad;
    check(drawnMatchesFresh(&bad), "lifetime: drawn positions == a fresh full build's " + bad);
    const dc::DrawItem* di = h.scene.getDrawItem(life->result.drawItem.id);
    check(di && di->transformId != 0 && di->transformId == h.mb.fitTransformId("sy"),
          "lifetime: the draw item carries sy's fit transform");

    h.store.settle();
    check(h.mb.ingestColumns("s", rowsXYZ(8, {1000})).ok(),
          "lifetime: 1 row widening the fit to 10..1000 (ratio 24.75 > kFitMaxRatio)");
    life = markOf(h, "life");
    check(life->repacked && h.store.touched(vb) == 9u * 8u,
          "lifetime: the re-anchor repacks the mark (9 points)");
    check(fullBuildDiff(h, &why), "lifetime: after the re-anchor, byte-identical to a fresh build");
    h.store.settle();
    check(h.mb.ingestColumns("s", rowsXYZ(9, {500})).ok() && !markOf(h, "life")->repacked &&
              h.store.touched(vb) == 8u,
          "lifetime: and the next append is an 8B tail again");
  }

  // ---------------------------------------------------------------------- (7)
  // The control path edits the manifest's scene between ingests (review of
  // bf4deff). Each case: 100 rows, one control-path command, then two appends —
  // the store must equal a full build after BOTH (a corrupted prefix that an
  // incremental append keeps building on would pass the first and fail neither
  // visibly, so check every step), with the manifest's draw items rewired.
  {
    struct Case {
      const char* name;
      std::string (*cmd)(const Host&);
    };
    const std::vector<Case> cases = {
        {"delete the manifest pane",
         [](const Host& h) {
           return R"({"cmd":"delete","id":)" + std::to_string(h.mb.paneId()) + "}";
         }},
        {"delete the manifest layer",
         [](const Host& h) {
           return R"({"cmd":"delete","id":)" + std::to_string(h.mb.layerId()) + "}";
         }},
        {"delete a manifest draw item",
         [](const Host& h) {
           return R"({"cmd":"delete","id":)" +
                  std::to_string(h.mb.manifest()->compiledMark("candles")->result.drawItem.id) +
                  "}";
         }},
        {"delete a manifest vertex buffer",
         [](const Host& h) {
           return R"({"cmd":"delete","id":)" +
                  std::to_string(
                      h.mb.manifest()->compiledMark("candles")->result.geometry.vertexBufferId) +
                  "}";
         }},
    };
    for (const Case& c : cases) {
      Host h;
      std::string why;
      const std::string tag = std::string("control path: ") + c.name + ": ";
      check(h.mb.load(kAllMarks).ok() && h.mb.ingestColumns("s", rowsAll(0, 100)).ok(),
            tag + "load + 100 rows");
      const auto r0 = h.cp.applyJsonText(c.cmd(h));
      check(r0.ok, tag + "command applied");
      std::size_t n = 100;
      for (int step = 0; step < 2; ++step) {
        const auto r = h.mb.ingestColumns("s", rowsAll(n, 5));
        n += 5;
        if (!r.ok()) std::printf("    %s\n", r.message.c_str());
        check(r.ok() && h.mb.drawItemIds().size() == 5,
              tag + "append " + std::to_string(step + 1) + " ok, 5 draw items wired");
        check(fullBuildDiff(h, &why), tag + "append " + std::to_string(step + 1) + ": store == full build ");
      }
      // ... and once recovered it is incremental again.
      h.store.settle();
      check(h.mb.ingestColumns("s", rowsAll(n, 1)).ok() &&
                !h.mb.manifest()->compiledMark("candles")->repacked &&
                h.store.touched(
                    h.mb.manifest()->compiledMark("candles")->result.geometry.vertexBufferId) ==
                    24u,
            tag + "the next append is a 24B tail again");
    }

    // A control-path re-bind of a manifest draw item onto another geometry does
    // not survive the next ingest: the manifest owns its draw items.
    {
      Host h;
      std::string why;
      check(h.mb.load(kAllMarks).ok() && h.mb.ingestColumns("s", rowsAll(0, 50)).ok(),
            "rebind: load + 50 rows");
      const auto* candle = h.mb.manifest()->compiledMark("candles");
      const auto* dots = h.mb.manifest()->compiledMark("dots");
      const dc::Id di = candle->result.drawItem.id;
      const dc::Id otherGeo = dots->result.geometry.id;
      check(h.cp.applyJsonText(R"({"cmd":"bindDrawItem","drawItemId":)" + std::to_string(di) +
                               R"(,"pipeline":"points@1","geometryId":)" +
                               std::to_string(otherGeo) + "}")
                .ok,
            "rebind: control path re-binds the candle draw item to the dots geometry");
      check(h.mb.ingestColumns("s", rowsAll(50, 3)).ok(), "rebind: append 3");
      const dc::DrawItem* live = h.scene.getDrawItem(di);
      check(live && live->geometryId == candle->result.geometry.id &&
                live->pipeline == "instancedCandle@1",
            "rebind: the candle draw item is the manifest's again");
      check(fullBuildDiff(h, &why), "rebind: store == full build ");
    }

    // A control-path object squatting on a reserved id: the ingest is refused
    // by name and the squatter's render-store bytes are untouched.
    {
      Host h;
      check(h.mb.load(kAllMarks).ok(), "squatter: load");
      const dc::Id squat = dc::ManifestSceneBinding::kIdBase + 16 + 2;  // candles' buffer
      check(h.cp.applyJsonText(R"({"cmd":"createBuffer","id":)" + std::to_string(squat) +
                               R"(,"byteLength":4})")
                .ok,
            "squatter: control path creates a buffer on the candles' reserved id");
      const std::uint8_t marker[4] = {0xde, 0xad, 0xbe, 0xef};
      h.store.setCpuData(squat, marker, 4);
      const auto r = h.mb.ingestColumns("s", rowsAll(0, 10));
      check(!r.ok() && r.message.find(std::to_string(squat)) != std::string::npos &&
                h.mb.rowCount("s") == 0,
            "squatter: ingest refused, naming the id (" + r.message + ")");
      check(h.store.getCpuDataSize(squat) == 4 &&
                std::memcmp(h.store.getCpuData(squat), marker, 4) == 0,
            "squatter: its render-store bytes are untouched");
      check(h.mb.drawItemIds().empty(), "squatter: no manifest draw item was wired");
    }
  }

  // --------------------------------------------------------------------- (7b)
  // Second review pass (of 7ab2b15).
  {
    // A squatter on a mark that has NO rows (and so creates nothing) must not
    // fail an ingest into another source, nor blank the marks on screen.
    const char* kTwoSources = R"JSON(
{ "version": "dc-manifest/1", "id": "two",
  "data": { "sources": [
    { "id":"s",  "columns": { "x": {"dtype":"f32"}, "y": {"dtype":"f32"} } },
    { "id":"s2", "columns": { "x": {"dtype":"f32"}, "y": {"dtype":"f32"} } } ] },
  "scales": [ { "id":"sx","type":"linear","domain":[0,1000],"range":"width" },
              { "id":"sy","type":"linear","range":"height" } ],
  "fit": [ {"type":"fit.fixed@1","scale":"sy","min":0,"max":10} ],
  "marks": [
    { "id":"p","type":"point","from":"s","pipeline":"points@1",
      "encoding":{ "x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"y"} } },
    { "id":"q","type":"point","from":"s2","pipeline":"points@1",
      "encoding":{ "x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"y"} } } ] }
)JSON";
    auto xy = [](std::size_t from, std::size_t n) {
      Cols c{{"x", {}}, {"y", {}}};
      for (std::size_t k = 0; k < n; ++k) {
        c[0].values.push_back(static_cast<double>(from + k));
        c[1].values.push_back(static_cast<double>((from + k) % 10));
      }
      return c;
    };
    Host h;
    std::string why;
    check(h.mb.load(kTwoSources).ok() && h.mb.ingestColumns("s", xy(0, 100)).ok(),
          "squat-unwired: load + 100 rows into s");
    const dc::Id qBuf = dc::ManifestSceneBinding::kIdBase + 16 + 3 + 2;
    check(h.cp.applyJsonText(R"({"cmd":"createBuffer","id":)" + std::to_string(qBuf) +
                             R"(,"byteLength":4})")
              .ok,
          "squat-unwired: control path creates a buffer on q's reserved id");
    const std::uint8_t marker[4] = {0xde, 0xad, 0xbe, 0xef};
    h.store.setCpuData(qBuf, marker, 4);
    const auto r = h.mb.ingestColumns("s", xy(100, 5));
    check(r.ok() && h.mb.drawItemIds().size() == 1,
          "squat-unwired: ingest into s still succeeds, p still wired (" + r.message + ")");
    check(fullBuildDiffMark(h, "p"), "squat-unwired: p == full build");
    check(h.store.getCpuDataSize(qBuf) == 4 &&
              std::memcmp(h.store.getCpuData(qBuf), marker, 4) == 0,
          "squat-unwired: the squatter's bytes are untouched");
    // The squatter blocks q only once q actually needs its ids — and then the
    // refusal leaves p on screen.
    const auto rq = h.mb.ingestColumns("s2", xy(0, 3));
    check(!rq.ok() && rq.message.find(std::to_string(qBuf)) != std::string::npos &&
              h.mb.rowCount("s2") == 0,
          "squat-unwired: ingest into s2 refused by name (" + rq.message + ")");
    check(h.mb.drawItemIds().size() == 1 && fullBuildDiffMark(h, "p").ok,
          "squat-unwired: ... and p is still wired and correct");
    check(h.mb.ingestColumns("s", xy(105, 1)).ok() && fullBuildDiffMark(h, "p").ok,
          "squat-unwired: s keeps ingesting afterwards");
  }
  {
    // The control path deletes our buffer and creates ITS OWN on that id: the
    // binding must not delete or overwrite it.
    Host h;
    check(h.mb.load(kAllMarks).ok() && h.mb.ingestColumns("s", rowsAll(0, 100)).ok(),
          "recreated: load + 100 rows");
    const dc::Id vb = h.mb.manifest()->compiledMark("candles")->result.geometry.vertexBufferId;
    check(h.cp.applyJsonText(R"({"cmd":"delete","id":)" + std::to_string(vb) + "}").ok &&
              h.cp.applyJsonText(R"({"cmd":"createBuffer","id":)" + std::to_string(vb) +
                                 R"(,"byteLength":4})")
                  .ok,
          "recreated: control path deletes the candle buffer and re-creates its own");
    const std::uint8_t marker[4] = {0xde, 0xad, 0xbe, 0xef};
    h.store.setCpuData(vb, marker, 4);
    const auto r = h.mb.ingestColumns("s", rowsAll(100, 5));
    check(!r.ok() && r.message.find(std::to_string(vb)) != std::string::npos &&
              h.mb.rowCount("s") == 100,
          "recreated: the ingest is refused by name (" + r.message + ")");
    check(h.scene.getBuffer(vb) && h.store.getCpuDataSize(vb) == 4 &&
              std::memcmp(h.store.getCpuData(vb), marker, 4) == 0,
          "recreated: the control path's buffer and bytes survive");
    check(h.mb.drawItemIds().size() == 4, "recreated: the other four marks stay wired");
  }
  {
    // Our geometry re-pointed at another buffer, or our draw item moved to
    // another pipeline (even by a REJECTED bindDrawItem, which assigns the
    // pipeline before it validates): both are reclaimed on the next ingest.
    Host h;
    check(h.mb.load(kAllMarks).ok() && h.mb.ingestColumns("s", rowsAll(0, 100)).ok(),
          "reclaim: load + 100 rows");
    const auto* candle = h.mb.manifest()->compiledMark("candles");
    const dc::Id geo = candle->result.geometry.id;
    const dc::Id di = candle->result.drawItem.id;
    const dc::Id vb = candle->result.geometry.vertexBufferId;
    check(h.cp.applyJsonText(R"({"cmd":"createBuffer","id":5000,"byteLength":8})").ok &&
              h.cp.applyJsonText(R"({"cmd":"setGeometryBuffer","geometryId":)" +
                                 std::to_string(geo) + R"(,"vertexBufferId":5000})")
                  .ok,
          "reclaim: control path points the candle geometry at buffer 5000");
    (void)h.cp.applyJsonText(R"({"cmd":"bindDrawItem","drawItemId":)" + std::to_string(di) +
                             R"(,"pipeline":"instancedRect@1","geometryId":)" +
                             std::to_string(geo) + "}");
    check(h.mb.ingestColumns("s", rowsAll(100, 5)).ok(), "reclaim: append 5");
    const dc::Geometry* g = h.scene.getGeometry(geo);
    const dc::DrawItem* d = h.scene.getDrawItem(di);
    check(g && g->vertexBufferId == vb && g->vertexCount == 105,
          "reclaim: the candle geometry reads its own buffer again, 105 instances");
    check(d && d->pipeline == "instancedCandle@1" && d->geometryId == geo,
          "reclaim: the candle draw item is on instancedCandle@1 again");
    check(h.scene.getBuffer(5000) != nullptr, "reclaim: the control path's buffer 5000 survives");
    check(fullBuildDiff(h, nullptr), "reclaim: store == full build");
  }

  // ---------------------------------------------------------------------- (8)
  // With ENC-1711's layout box: appends stay incremental across a resize, every
  // draw item stays attached to the plot-box transform, and a control-path
  // delete of that transform is repaired by setSurfaceSize with a full repack.
  {
    std::string withLayout = kAllMarks;
    const std::string anchor = R"("scales": [)";
    withLayout.replace(withLayout.find(anchor), 0, R"("layout": {"type":"pane"},
  )");
    Host h;
    std::string why;
    check(h.mb.load(withLayout).ok(), "layout: load with layout.pane@1");
    check(h.mb.setSurfaceSize(800, 600).ok() && h.mb.ingestColumns("s", rowsAll(0, 100)).ok(),
          "layout: 800x600, 100 rows");
    auto attached = [&]() {
      if (h.mb.drawItemIds().size() != 5) return false;
      for (dc::Id id : h.mb.drawItemIds()) {
        const dc::DrawItem* d = h.scene.getDrawItem(id);
        // Every mark binds yp, which is fitted, so each carries yp's fit
        // transform — the plot box composed with the fit (DC-L-1697 (2)).
        if (!d || d->transformId == 0 || d->transformId != h.mb.fitTransformId("yp"))
          return false;
      }
      return true;
    };
    check(attached(), "layout: all 5 draw items attached to yp's (plot-box-composed) fit transform");
    check(fullBuildDiff(h, &why), "layout: == full build");

    check(h.mb.setSurfaceSize(400, 300).ok(), "layout: resize to 400x300");
    h.store.settle();
    check(h.mb.ingestColumns("s", rowsAll(100, 5)).ok(), "layout: append 5");
    const auto* c = markOf(h, "candles");
    check(!c->repacked && h.store.touched(c->result.geometry.vertexBufferId) == 5u * 24u,
          "layout: the append after a resize is a 120B tail");
    check(attached() && fullBuildDiff(h, &why).ok, "layout: still attached, == full build");

    check(h.cp.applyJsonText(R"({"cmd":"delete","id":)" + std::to_string(h.mb.transformId()) +
                             "}")
              .ok,
          "layout: control path deletes the plot-box transform");
    check(h.mb.setSurfaceSize(400, 300).ok() && attached(),
          "layout: setSurfaceSize repairs it, marks re-wired and attached");
    check(fullBuildDiff(h, &why), "layout: after the repair == full build");
    h.store.settle();
    check(h.mb.ingestColumns("s", rowsAll(105, 1)).ok() &&
              !markOf(h, "candles")->repacked &&
              h.store.touched(markOf(h, "candles")->result.geometry.vertexBufferId) == 24u,
          "layout: and the next append is a 24B tail again");
    check(fullBuildDiff(h, &why), "layout: == full build");
  }

  // ---------------------------------------------------------------------- (6)
  {
    auto keyOf = [](const dc::Scale& s) {
      std::vector<double> k;
      s.mappingKey(k);
      return k;
    };
    dc::TimeScale t(1000.0, 2000.0, dc::Range{-1, 1});
    const auto k0 = keyOf(t);
    t.setBaseEpochMs(1500.0);
    check(keyOf(t) != k0, "mappingKey: a TimeScale base-epoch move changes the key");

    dc::BandScale b;
    b.setRange(0, 1);
    b.setCategories({1, 2});
    const auto b0 = keyOf(b);
    b.setCategories({1, 2, 3});
    const auto b1 = keyOf(b);
    check(b1 != b0, "mappingKey: a new band category changes the key");
    b.setCategories({2, 1, 3});
    const auto b2 = keyOf(b);
    check(b2 != b1, "mappingKey: reordered categories change the key");
    b.setPaddingInner(0.2);
    check(keyOf(b) != b2, "mappingKey: padding is in the key");

    dc::LinearScale l;
    l.setDomain(0, 1);
    l.setRange(0, 1);
    const auto l0 = keyOf(l);
    l.setRange(0, 2);
    check(keyOf(l) != l0, "mappingKey: a range change changes the key");
  }

  if (g_fail) {
    std::printf("ENC-1710 FAILED (%d)\n", g_fail);
    return 1;
  }
  std::printf("ENC-1710 OK\n");
  return 0;
}
