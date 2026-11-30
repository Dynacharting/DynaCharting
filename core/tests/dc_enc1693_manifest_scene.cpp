// ENC-1693 — ManifestSceneBinding: the manifest layer wired into a host Scene
// (manifest-view-plan SPEC §3 (c), D1/D8).
//
// This is the native, default-build half of the wasm exports loadManifest /
// ingestColumns: dc_engine_host.cpp is a thin marshalling layer over this class,
// and dc_engine_host is EMSCRIPTEN-gated, so this is where the logic is tested
// by ctest. packages/dc-wasm/scripts/validate-node.mjs calls the same path
// through the shipped module.
//
// What it proves:
//   1. load() compiles over empty columns and wires one draw item per mark into
//      the reserved pane/layer, with the right pipeline and format.
//   2. ingestColumns() rebuilds: the scene's geometry vertex counts and the render
//      store's bytes equal what Manifest::build produced, and the encoded style
//      (candle up/down colours) reaches the scene's draw item.
//   3. A second ingest appends (rows accumulate) and replaces the draw items with
//      the same ids — no leak of scene objects across rebuilds.
//   4. Every refusal names what it refused and changes nothing: unknown source,
//      undeclared column, missing column, unequal lengths, non-integral
//      timestamp, a cat column, no manifest loaded.
//   5. A rejected load keeps the previous view; a reserved-id collision with a
//      control-path object is refused by name; control-path objects survive a
//      reload and clear() (D7: the recipe/control path is never touched).
#include "dc/commands/CommandProcessor.hpp"
#include "dc/ingest/IngestProcessor.hpp"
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
void check(bool cond, const char* msg) {
  std::printf("  %s: %s\n", cond ? "PASS" : "FAIL", msg);
  if (!cond) ++g_fail;
}

const char* kCandleSma = R"JSON(
{
  "version": "dc-manifest/1", "id": "candles-sma",
  "data": { "sources": [{
    "id": "ohlc",
    "columns": {
      "t":     {"dtype":"timestamp"},
      "open":  {"dtype":"f32"}, "high": {"dtype":"f32"},
      "low":   {"dtype":"f32"}, "close": {"dtype":"f32"},
      "sma20": {"dtype":"f32"}
    } }] },
  "scales": [
    { "id":"xt","type":"time","domainFrom":{"data":"ohlc","field":"t"},"range":"width" },
    { "id":"yp","type":"linear","range":"height" }
  ],
  "marks": [
    { "id":"candles","type":"candle","from":"ohlc","pipeline":"instancedCandle@1",
      "encoding":{ "x":{"scale":"xt","field":"t"},
        "yOpen":{"scale":"yp","field":"open"},"yClose":{"scale":"yp","field":"close"},
        "yHigh":{"scale":"yp","field":"high"},"yLow":{"scale":"yp","field":"low"},
        "width":{"value":0.4},
        "color":{"condition":{"value":"#26a69a"},"value":"#ef5350"} } },
    { "id":"smaLine","type":"line","from":"ohlc","pipeline":"line2d@1",
      "encoding":{ "x":{"scale":"xt","field":"t"},"y":{"scale":"yp","field":"sma20"},
        "color":{"value":"#ffb300"} } }
  ],
  "fit": [ { "type":"fit.lifetime@1","scale":"yp" } ]
}
)JSON";

const char* kPoints = R"JSON(
{
  "version": "dc-manifest/1", "id": "pts",
  "data": { "sources": [{ "id":"s", "columns": {
      "x": {"dtype":"f32"}, "y": {"dtype":"f32"}, "k": {"dtype":"cat"} } }] },
  "scales": [
    { "id":"sx","type":"linear","domainFrom":{"data":"s","field":"x"},"range":"width" },
    { "id":"sy","type":"linear","range":"height" }
  ],
  "marks": [
    { "id":"dots","type":"point","from":"s","pipeline":"points@1",
      "encoding":{ "x":{"scale":"sx","field":"x"},"y":{"scale":"sy","field":"y"} } }
  ],
  "fit": [ { "type":"fit.lifetime@1","scale":"sy" } ]
}
)JSON";

using Cols = std::vector<dc::ManifestSceneBinding::ColumnValues>;

Cols ohlc(int n, double t0) {
  Cols c{{"t", {}}, {"open", {}}, {"high", {}}, {"low", {}}, {"close", {}}, {"sma20", {}}};
  for (int i = 0; i < n; ++i) {
    const double base = 100.0 + 5.0 * std::sin(0.4 * i);
    const double o = base, cl = base + ((i % 3 == 0) ? 1.5 : -1.2);
    c[0].values.push_back(t0 + 60000.0 * i);
    c[1].values.push_back(o);
    c[2].values.push_back(std::max(o, cl) + 1.0);
    c[3].values.push_back(std::min(o, cl) - 1.0);
    c[4].values.push_back(cl);
    c[5].values.push_back(base);
  }
  return c;
}

// ENC-1710: wired like dc_engine_host (an IngestProcessor and the ENC-1680
// buffer-deleted hook that empties the render store), so the control-path
// cases below run against the browser's real wiring.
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

// The scene must hold exactly what the manifest compiled, byte for byte.
// ENC-1710: the binding now encodes appends incrementally, so the last update's
// `result.bytes` may be only a tail. The reference is therefore a FULL
// Manifest::build of the same manifest over the binding's own columns — the
// store must equal it byte for byte.
bool sceneMatchesCompile(Host& h) {
  dc::Manifest ref;
  if (!ref.load(h.mb.manifestJson()).ok()) return false;
  if (!ref.build(h.mb.columnSource(), dc::ManifestSceneBinding::kIdBase + 16).ok())
    return false;
  const auto& marks = ref.compiledMarks();
  if (marks.size() != h.mb.manifest()->compiledMarks().size()) return false;
  std::size_t drawable = 0;
  for (const auto& cm : marks)
    if (cm.result.geometry.vertexCount > 0) ++drawable;
  if (h.mb.drawItemIds().size() != drawable) return false;
  for (const auto& cm : marks) {
    if (cm.result.geometry.vertexCount == 0) {
      // No rows yet: the binding must have created nothing for this mark.
      if (h.scene.getDrawItem(cm.result.drawItem.id)) return false;
      continue;
    }
    const dc::DrawItem* di = h.scene.getDrawItem(cm.result.drawItem.id);
    const dc::Geometry* g = h.scene.getGeometry(cm.result.geometry.id);
    if (!di || !g) return false;
    if (di->layerId != h.mb.layerId() || di->pipeline != cm.pipeline ||
        di->geometryId != g->id)
      return false;
    if (g->vertexCount != cm.result.geometry.vertexCount ||
        g->format != cm.result.geometry.format)
      return false;
    const auto* bytes = h.store.getCpuData(g->vertexBufferId);
    const auto size = h.store.getCpuDataSize(g->vertexBufferId);
    if (size != cm.result.bytes.size()) return false;
    if (size && std::memcmp(bytes, cm.result.bytes.data(), size) != 0) return false;
  }
  return true;
}

}  // namespace

int main() {
  std::printf("=== ENC-1693 ManifestSceneBinding ===\n");

  {
    Host h;
    // A control-path object that must survive everything the binding does (D7).
    check(h.cp.applyJsonText(R"({"cmd":"createPane","id":1,"name":"recipe"})").ok,
          "control path: pane 1 created");

    auto none = h.mb.ingestColumns("ohlc", ohlc(1, 0));
    check(!none.ok() && none.message.find("no manifest") != std::string::npos,
          "ingest before load is refused by name");

    // 1) load
    auto r = h.mb.load(kCandleSma);
    if (!r.ok()) std::printf("    load: %s\n", r.message.c_str());
    check(r.ok(), "load: candle + SMA manifest accepted");
    check(h.scene.getPane(h.mb.paneId()) && h.scene.getLayer(h.mb.layerId()),
          "load: reserved pane + layer exist");
    check(h.mb.manifest()->compiledMarks().size() == 2 && h.mb.drawItemIds().empty(),
          "load: 2 marks compiled over empty columns, no draw items until rows arrive");
    check(sceneMatchesCompile(h), "load: scene == compile output (empty columns)");

    // 2) ingest 25 rows
    const double t0 = 1700000000000.0;
    r = h.mb.ingestColumns("ohlc", ohlc(25, t0));
    if (!r.ok()) std::printf("    ingest: %s\n", r.message.c_str());
    check(r.ok(), "ingest: 25 rows accepted");
    check(h.mb.rowCount("ohlc") == 25, "ingest: rowCount == 25");
    check(sceneMatchesCompile(h), "ingest: scene geometry + store bytes == compile output");
    const auto* candle = h.mb.manifest()->compiledMark("candles");
    const auto* line = h.mb.manifest()->compiledMark("smaLine");
    check(candle && candle->result.geometry.vertexCount == 25,
          "ingest: 25 candle instances");
    check(line && line->result.geometry.vertexCount == 48,
          "ingest: SMA line 24 segments -> 48 vertices");
    {
      const dc::DrawItem* di = h.scene.getDrawItem(candle->result.drawItem.id);
      check(di && std::fabs(di->colorUp[1] - 0xa6 / 255.0f) < 1e-6f &&
                std::fabs(di->colorDown[0] - 0xef / 255.0f) < 1e-6f,
            "ingest: encoded up/down colours reach the scene draw item");
    }
    const std::size_t drawItemsBefore = h.scene.drawItemIds().size();
    const std::size_t buffersBefore = h.scene.bufferIds().size();

    // 3) a second ingest appends, and replaces (not adds) the scene objects
    r = h.mb.ingestColumns("ohlc", ohlc(5, t0 + 25 * 60000.0));
    check(r.ok() && h.mb.rowCount("ohlc") == 30, "append: rowCount == 30");
    check(h.mb.drawItemIds().size() == 2 &&
              h.mb.manifest()->compiledMark("candles")->result.geometry.vertexCount == 30,
          "append: 30 candle instances after rebuild");
    check(sceneMatchesCompile(h), "append: scene == compile output");
    check(h.scene.drawItemIds().size() == drawItemsBefore &&
              h.scene.bufferIds().size() == buffersBefore,
          "append: no scene objects leaked across the rebuild");

    // 4) refusals — each names its subject and changes nothing
    auto refused = [&](const char* what, const dc::ManifestResult& rr,
                       const char* needle) {
      const bool ok = !rr.ok() && rr.message.find(needle) != std::string::npos &&
                      h.mb.rowCount("ohlc") == 30 && sceneMatchesCompile(h);
      if (!ok) std::printf("    %s -> %s\n", what, rr.message.c_str());
      check(ok, what);
    };
    refused("unknown source refused by name", h.mb.ingestColumns("nope", ohlc(2, t0)),
            "'nope'");
    {
      Cols c = ohlc(2, t0);
      c.push_back({"bogus", {1, 2}});
      refused("undeclared column refused by name", h.mb.ingestColumns("ohlc", c),
              "'bogus'");
    }
    {
      Cols c = ohlc(2, t0);
      c.pop_back();
      refused("missing column refused by name", h.mb.ingestColumns("ohlc", c),
              "'sma20' is missing");
    }
    {
      Cols c = ohlc(2, t0);
      c[2].values.push_back(1.0);
      refused("unequal column lengths refused", h.mb.ingestColumns("ohlc", c),
              "equal length");
    }
    {
      Cols c = ohlc(2, t0);
      c[0].values[1] = t0 + 0.5;
      refused("non-integral timestamp refused", h.mb.ingestColumns("ohlc", c),
              "not an integral epoch-ms");
    }

    // 5a) a rejected load keeps the previous view
    r = h.mb.load(R"({"version":"dc-manifest/1","data":{"sources":[{"id":"a","columns":{"x":{"dtype":"f32"}}}]},"scales":[{"id":"sx","type":"linear","domain":[0,1],"range":"width"}],"marks":[{"id":"m","type":"bogus","from":"a"}]})");
    if (r.ok() || r.message.find("bogus") == std::string::npos)
      std::printf("    bad load -> %s\n", r.message.c_str());
    check(!r.ok() && r.message.find("bogus") != std::string::npos,
          "bad load: unknown mark type refused by name");
    check(h.mb.rowCount("ohlc") == 30 && sceneMatchesCompile(h),
          "bad load: previous view + data untouched");

    // 5b) reload a different manifest: old objects gone, rows reset
    r = h.mb.load(kPoints);
    check(r.ok() && h.mb.drawItemIds().empty() && h.mb.rowCount("ohlc") == 0,
          "reload: new view loaded, old rows forgotten");
    check(h.scene.drawItemIds().empty() && h.scene.bufferIds().empty(),
          "reload: the 2 old draw items and their buffers were removed");
    auto cat = h.mb.ingestColumns("s", Cols{{"x", {1}}, {"y", {2}}, {"k", {0}}});
    check(!cat.ok() && cat.message.find("'k' (cat)") != std::string::npos &&
              h.mb.rowCount("s") == 0,
          "cat column refused by name (DC-L-1693), nothing appended");

    // D7: the control-path pane survived all of it, and survives clear().
    h.mb.clear();
    check(h.scene.getPane(1) != nullptr && h.scene.paneIds().size() == 1,
          "clear: only the control-path pane remains");
    check(h.scene.drawItemIds().empty() && h.scene.bufferIds().empty() &&
              h.scene.geometryIds().empty(),
          "clear: every binding-owned object removed");
  }

  // 6) review findings (ENC-1693): each was reproduced before the fix.
  {
    Host h;
    check(h.mb.load(kCandleSma).ok(), "review: load");
    // (a) NaN / out-of-range f32 refused — NaN would poison the auto-domain.
    {
      Cols c = ohlc(2, 1700000000000.0);
      c[1].values[0] = std::nan("");
      auto r = h.mb.ingestColumns("ohlc", c);
      check(!r.ok() && r.message.find("not a finite f32") != std::string::npos &&
                h.mb.rowCount("ohlc") == 0,
            "review: NaN f32 refused, nothing appended");
      c[1].values[0] = 1e40;
      r = h.mb.ingestColumns("ohlc", c);
      check(!r.ok() && h.mb.rowCount("ohlc") == 0, "review: 1e40 f32 refused");
    }
    // (b) the control path deletes the manifest pane: the next ingest recreates it.
    check(h.mb.ingestColumns("ohlc", ohlc(5, 1700000000000.0)).ok(), "review: ingest 5 rows");
    const std::string del =
        R"({"cmd":"delete","id":)" + std::to_string(h.mb.paneId()) + "}";
    check(h.cp.applyJsonText(del).ok && !h.scene.getPane(h.mb.paneId()),
          "review: control path deleted the manifest pane");
    auto r = h.mb.ingestColumns("ohlc", ohlc(2, 1700000000000.0 + 5 * 60000.0));
    if (!r.ok()) std::printf("    after pane delete -> %s\n", r.message.c_str());
    check(r.ok() && h.scene.getPane(h.mb.paneId()) && h.scene.getLayer(h.mb.layerId()) &&
              h.mb.drawItemIds().size() == 2 && sceneMatchesCompile(h),
          "review: binding recovers — pane/layer recreated, marks rewired");
    // (c) an open beginFrame transaction is refused, not joined.
    check(h.cp.applyJsonText(R"({"cmd":"beginFrame"})").ok, "review: beginFrame");
    r = h.mb.ingestColumns("ohlc", ohlc(1, 1800000000000.0));
    check(!r.ok() && r.message.find("beginFrame") != std::string::npos &&
              h.mb.rowCount("ohlc") == 7,
          "review: ingest inside an open frame refused by name");
    r = h.mb.load(kPoints);
    check(!r.ok() && r.message.find("beginFrame") != std::string::npos,
          "review: load inside an open frame refused by name");
    check(h.cp.applyJsonText(R"({"cmd":"commitFrame"})").ok, "review: commitFrame");
    check(h.mb.ingestColumns("ohlc", ohlc(1, 1800000000000.0)).ok() &&
              h.mb.rowCount("ohlc") == 8,
          "review: after commitFrame the ingest goes through");
    // (d) an i32 column bound to a channel can never be read: refused at load.
    r = h.mb.load(R"({"version":"dc-manifest/1",
      "data":{"sources":[{"id":"s","columns":{"x":{"dtype":"f32"},"y":{"dtype":"i32"}}}]},
      "scales":[{"id":"sx","type":"linear","domain":[0,1],"range":"width"}],
      "marks":[{"id":"dots","type":"point","from":"s","pipeline":"points@1",
        "encoding":{"x":{"scale":"sx","field":"x"},"y":{"field":"y"}}}]})");
    if (r.ok() || r.message.find("i32 column 'y'") == std::string::npos)
      std::printf("    i32 channel -> %s\n", r.message.c_str());
    check(!r.ok() && r.message.find("i32 column 'y'") != std::string::npos &&
              h.mb.rowCount("ohlc") == 8,
          "review: i32 channel refused at load by name; previous view kept");
    r = h.mb.load(R"({"version":"dc-manifest/1",
      "data":{"sources":[{"id":"s","columns":{"x":{"dtype":"f32"},"y":{"dtype":"i32"}}}]},
      "scales":[{"id":"sx","type":"linear","domainFrom":{"data":"s","field":"y"},"range":"width"}],
      "marks":[{"id":"dots","type":"point","from":"s","pipeline":"points@1",
        "encoding":{"x":{"field":"x","scale":"sx"},"y":{"field":"x"}}}]})");
    if (r.ok() || r.message.find("auto-domains over i32") == std::string::npos)
      std::printf("    i32 domain -> %s\n", r.message.c_str());
    check(!r.ok() && r.message.find("auto-domains over i32") != std::string::npos,
          "review: auto-domain over an i32 column refused at load by name");
  }

  // 5c) a control-path object holding a reserved id is refused, by name
  {
    Host h;
    const std::string cmd = R"({"cmd":"createPane","id":)" +
                            std::to_string(dc::ManifestSceneBinding::kIdBase + 1) +
                            R"(,"name":"squatter"})";
    check(h.cp.applyJsonText(cmd).ok, "collision: control path took the reserved pane id");
    auto r = h.mb.load(kPoints);
    check(!r.ok() && r.message.find("manifest pane") != std::string::npos,
          "collision: load refused, naming the manifest pane");
    check(h.scene.getPane(dc::ManifestSceneBinding::kIdBase + 1)->name == "squatter",
          "collision: the squatter's pane is untouched");
  }

  if (g_fail) {
    std::printf("ENC-1693 FAILED (%d)\n", g_fail);
    return 1;
  }
  std::printf("ENC-1693 PASS\n");
  return 0;
}
