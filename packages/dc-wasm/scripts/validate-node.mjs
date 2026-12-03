// validate-node.mjs — ENC-506 (P6.5) node validation of @repo/dc-wasm's
// NON-RENDER surface: it loads the dc_engine_host WASM module and exercises the
// EngineHost-shaped API the WASM core implements — applyControl (a few JSON
// commands), applyDataBatch (a binary record batch), and stats/buffer readback —
// asserting correctness. Reuses the ENC-502 (command round-trip) + ENC-505
// (binary ingest) patterns. WebGPU render()/pick() are NOT exercised here (no
// navigator.gpu in node) — that's the browser harness (examples/engine_host_demo.html).
//
// Exits non-zero on any failed assertion.
//
// Usage: node scripts/validate-node.mjs [path/to/dc_engine_host.js]

import { fileURLToPath } from "node:url";
import { dirname, resolve } from "node:path";

const here = dirname(fileURLToPath(import.meta.url));
const modPath = process.argv[2] ?? resolve(here, "../wasm/dc_engine_host.js");

const { default: createDcEngineHost } = await import(modPath);
const Module = await createDcEngineHost();
const host = new Module.DcEngineHost();

let failures = 0;
function assert(cond, msg) {
  if (cond) {
    console.log(`  PASS: ${msg}`);
  } else {
    console.error(`  FAIL: ${msg}`);
    failures++;
  }
}

// ---------------------------------------------------------------------------
// 1. applyControl — round-trip a minimal scene through the WASM CommandProcessor
//    (the same verbs the native render tests + dc_webgpu_all use).
// ---------------------------------------------------------------------------
console.log("\n[applyControl] build a scene via JSON commands");

function control(obj) {
  const r = host.applyControl(JSON.stringify(obj));
  if (!r.ok) console.error(`    applyControl rejected: ${r.error}  cmd=${JSON.stringify(obj)}`);
  return r;
}

assert(control({ cmd: "createPane", id: 1, name: "P" }).ok, "createPane ok");
assert(control({ cmd: "createLayer", id: 2, paneId: 1 }).ok, "createLayer ok");
assert(control({ cmd: "createDrawItem", id: 3, layerId: 2 }).ok, "createDrawItem ok");
assert(
  control({ cmd: "createBuffer", id: 10, byteLength: 24 }).ok,
  "createBuffer ok",
);
assert(
  control({
    cmd: "createGeometry",
    id: 100,
    vertexBufferId: 10,
    vertexCount: 3,
    format: "pos2_clip",
  }).ok,
  "createGeometry ok",
);
assert(
  control({
    cmd: "bindDrawItem",
    drawItemId: 3,
    pipeline: "triSolid@1",
    geometryId: 100,
  }).ok,
  "bindDrawItem (triSolid@1) ok",
);
assert(
  control({ cmd: "setDrawItemColor", drawItemId: 3, r: 1, g: 0, b: 0, a: 1 }).ok,
  "setDrawItemColor ok",
);

// A bad command must be rejected (ok:false) — proves error routing works.
const bad = host.applyControl(JSON.stringify({ cmd: "thisVerbDoesNotExist" }));
assert(!bad.ok && typeof bad.error === "string", "unknown cmd rejected with error string");

// Scene readback.
assert(host.paneCount() === 1, `paneCount == 1 (got ${host.paneCount()})`);
assert(host.layerCount() === 1, `layerCount == 1 (got ${host.layerCount()})`);
assert(host.drawItemCount() === 1, `drawItemCount == 1 (got ${host.drawItemCount()})`);
assert(host.bufferCount() === 1, `bufferCount == 1 (got ${host.bufferCount()})`);
assert(host.geometryCount() === 1, `geometryCount == 1 (got ${host.geometryCount()})`);

// ---------------------------------------------------------------------------
// 2. applyDataBatch — feed a binary record batch (ENC-505 wire format) and
//    assert the buffer bytes + ingest stats round-trip.
// ---------------------------------------------------------------------------
console.log("\n[applyDataBatch] ingest a binary record batch");

const OP_APPEND = 1;
const OP_UPDATE_RANGE = 2;

function encodeBatch(records) {
  let total = 0;
  for (const r of records) total += 13 + r.payload.length;
  const buf = new Uint8Array(total);
  const dv = new DataView(buf.buffer);
  let p = 0;
  for (const r of records) {
    dv.setUint8(p, r.op);
    p += 1;
    dv.setUint32(p, r.bufferId, true);
    p += 4;
    dv.setUint32(p, r.offset, true);
    p += 4;
    dv.setUint32(p, r.payload.length, true);
    p += 4;
    buf.set(r.payload, p);
    p += r.payload.length;
  }
  return buf;
}

function readBuffer(id) {
  return Uint8Array.from(host.getBufferBytes(id));
}
function bytesEqual(a, b) {
  if (a.length !== b.length) return false;
  for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
  return true;
}
const hex = (u8) => Array.from(u8, (x) => x.toString(16).padStart(2, "0")).join(" ");

// Append 24 bytes (6 floats — the triSolid vertex buffer id 10 created above) so
// the ingested bytes land in the SAME buffer the geometry references. We write
// 3 pos2 clip-space verts.
const verts = new Float32Array([-0.9, -0.7, -0.3, -0.7, -0.6, 0.7]);
const vbytes = new Uint8Array(verts.buffer.slice(0));
const batchA = [{ op: OP_APPEND, bufferId: 10, offset: 0, payload: vbytes }];
host.applyDataBatch(encodeBatch(batchA));

assert(host.bufferSize(10) === 24, `buffer 10 size == 24 after append (got ${host.bufferSize(10)})`);
assert(bytesEqual(readBuffer(10), vbytes), `buffer 10 bytes match appended verts [${hex(vbytes)}]`);

// updateRange: overwrite the first float (offset 0, 4 bytes) and append a new
// buffer to exercise both ops + a second buffer.
const overwrite = new Uint8Array(new Float32Array([-0.8]).buffer.slice(0));
const batchB = [
  { op: OP_UPDATE_RANGE, bufferId: 10, offset: 0, payload: overwrite },
  { op: OP_APPEND, bufferId: 20, offset: 0, payload: Uint8Array.from([1, 2, 3, 4]) },
];
host.applyDataBatch(encodeBatch(batchB));

const expected10 = new Uint8Array(24);
expected10.set(vbytes, 0);
expected10.set(overwrite, 0);
assert(bytesEqual(readBuffer(10), expected10), "buffer 10 reflects updateRange overwrite");
assert(host.bufferSize(20) === 4, `buffer 20 size == 4 after append (got ${host.bufferSize(20)})`);
assert(bytesEqual(readBuffer(20), Uint8Array.from([1, 2, 3, 4])), "buffer 20 bytes match");

// ---------------------------------------------------------------------------
// 3. stats — the EngineStats-shaped counters the WASM core fills. Render-driven
//    fields (drawCalls/renderCpuMs/readbackMs) are 0 in node (no GPU render),
//    but the struct shape + activeBuffers must be correct.
//
//    ENC-1265 — this key list is the ONLY check in the repo that the committed
//    .wasm's embind struct still matches the TS type that reads it. `frameMs`
//    became `renderCpuMs` + `readbackMs`; a stale .wasm makes both `undefined`
//    here, which fails loudly rather than reaching the HUD as NaN.
// ---------------------------------------------------------------------------
console.log("\n[stats] EngineStats shape + counters");
const s = host.stats();
const statsKeys = [
  "renderCpuMs",
  "readbackMs",
  "drawCalls",
  "culledDrawCalls",
  "ingestedBytesThisFrame",
  "uploadedBytesThisFrame",
  "activeBuffers",
];
for (const k of statsKeys) {
  assert(k in s && typeof s[k] === "number", `stats has numeric '${k}' (=${s[k]})`);
}

// ---------------------------------------------------------------------------
// 3b. getSceneDocument — ENC-984. The structural half of a save/snapshot: the
//     LIVE scene exported as SceneDocument JSON, in the exact shape the engine's
//     own parseSceneDocument/SceneReconciler restore from. Before ENC-984 the
//     C++ serializeSceneDocument existed and was round-trip tested, but was
//     never bound here — `strings dc_engine_host.wasm | grep -c sceneDocument`
//     was 0 and this method did not exist on the module, so a browser could
//     build a chart and never read its structure back.
// ---------------------------------------------------------------------------
console.log("\n[getSceneDocument] export the live scene as SceneDocument JSON");

assert(typeof host.getSceneDocument === "function", "getSceneDocument() present on the module");

const docJson = host.getSceneDocument(false);
assert(typeof docJson === "string" && docJson.length > 0, "returns a non-empty string");

// A copied JS string, not a view into the WASM heap: it must survive the kind of
// call that invalidates getBufferBytes()'s typed_memory_view.
const heldDoc = docJson;
host.applyDataBatch(encodeBatch([{ op: OP_APPEND, bufferId: 20, offset: 4, payload: Uint8Array.from([9, 9]) }]));
assert(heldDoc === docJson && heldDoc.length > 0, "the returned document survives a later applyDataBatch (it is a copy)");

const doc = JSON.parse(docJson);
assert(doc.version === 1, `document version == 1 (got ${doc.version})`);

// The scene built in step 1: pane 1, layer 2, drawItem 3, buffers 10 & 20,
// geometry 100. Every id must be present, with its real properties — not just
// an id list (which is all listResources() has ever given).
assert(!!doc.panes && !!doc.panes["1"], "pane 1 present");
assert(doc.panes["1"].name === "P", `pane 1 name == "P" (got ${doc.panes?.["1"]?.name})`);
assert(!!doc.layers?.["2"] && doc.layers["2"].paneId === 1, "layer 2 present and parented to pane 1");
assert(!!doc.geometries?.["100"], "geometry 100 present");
assert(
  doc.geometries["100"].vertexBufferId === 10 && doc.geometries["100"].format === "pos2_clip",
  "geometry 100 carries vertexBufferId 10 + format pos2_clip",
);
const di = doc.drawItems?.["3"];
assert(!!di, "drawItem 3 present");
assert(di?.layerId === 2, "drawItem 3 parented to layer 2");
assert(di?.pipeline === "triSolid@1", `drawItem 3 pipeline == triSolid@1 (got ${di?.pipeline})`);
assert(di?.geometryId === 100, "drawItem 3 bound to geometry 100");
assert(
  Array.isArray(di?.color) && di.color[0] === 1 && di.color[1] === 0 && di.color[2] === 0,
  `drawItem 3 color == red (got ${JSON.stringify(di?.color)})`,
);

// Structure here, BYTES there: the document reports byteLength and the caller
// reads the contents with the existing getBufferBytes(id).
assert(!!doc.buffers?.["10"], "buffer 10 present in the document");
assert(
  doc.buffers["10"].byteLength === 24,
  `buffer 10 byteLength == 24 (got ${doc.buffers?.["10"]?.byteLength})`,
);
assert(
  doc.buffers["10"].data === undefined,
  "buffer bytes are NOT inlined (read them with getBufferBytes)",
);

// compact=true must drop defaulted fields and stay a strict subset in size.
const compactJson = host.getSceneDocument(true);
assert(compactJson.length < docJson.length, `compact document is smaller (${compactJson.length} < ${docJson.length})`);
assert(JSON.parse(compactJson).drawItems["3"].pipeline === "triSolid@1", "compact document still carries the pipeline binding");

// ---------------------------------------------------------------------------
// 3c. The manifest layer — ENC-1693 (manifest-view-plan SPEC §3 (c), D1/D8).
//     manifestCatalogue() must be the committed docs/manifest/catalogue.json
//     BYTE FOR BYTE (the engine says what it accepts, and it is what forum
//     vendors); loadManifest() accepts a v0 manifest and refuses unknown input
//     by name; ingestColumns() feeds columns and the compiled marks become draw
//     items in the SAME scene render() walks. The control-path scene built
//     above must be untouched by all of it (D7).
// ---------------------------------------------------------------------------
console.log("\n[manifest] manifestCatalogue / loadManifest / ingestColumns (ENC-1693)");

const { readFileSync } = await import("node:fs");
const committedCatalogue = readFileSync(
  resolve(here, "../../../docs/manifest/catalogue.json"),
  "utf8",
);
for (const m of ["manifestCatalogue", "loadManifest", "ingestColumns"]) {
  assert(typeof host[m] === "function", `${m}() present on the module`);
}
const liveCatalogue = host.manifestCatalogue();
assert(
  liveCatalogue === committedCatalogue,
  `manifestCatalogue() === committed docs/manifest/catalogue.json (${liveCatalogue.length} vs ${committedCatalogue.length} chars)`,
);
assert(
  JSON.parse(liveCatalogue).format === "dc-manifest-catalogue/1",
  "catalogue format is dc-manifest-catalogue/1",
);

const controlDrawItems = host.drawItemCount();
const controlBuffers = host.bufferCount();
const controlBytes10 = readBuffer(10);

const candleManifest = {
  version: "dc-manifest/1",
  id: "enc1693-candles",
  data: {
    sources: [
      {
        id: "ohlc",
        columns: {
          t: { dtype: "timestamp" },
          open: { dtype: "f32" },
          high: { dtype: "f32" },
          low: { dtype: "f32" },
          close: { dtype: "f32" },
        },
      },
    ],
  },
  scales: [
    { id: "xt", type: "time", domainFrom: { data: "ohlc", field: "t" }, range: "width" },
    { id: "yp", type: "linear", range: "height" },
  ],
  marks: [
    {
      id: "candles",
      type: "candle",
      from: "ohlc",
      pipeline: "instancedCandle@1",
      encoding: {
        x: { scale: "xt", field: "t" },
        yOpen: { scale: "yp", field: "open" },
        yClose: { scale: "yp", field: "close" },
        yHigh: { scale: "yp", field: "high" },
        yLow: { scale: "yp", field: "low" },
        width: { value: 0.4 },
      },
    },
    {
      id: "closeLine",
      type: "line",
      from: "ohlc",
      pipeline: "line2d@1",
      encoding: { x: { scale: "xt", field: "t" }, y: { scale: "yp", field: "close" } },
    },
  ],
  // ENC-1697: every continuous Y scale states its fit; there is no default.
  fit: [{ type: "fit.visibleX@1", scale: "yp" }],
};

// Unknown is an error, never ignored (D8) — and the error names it.
const badManifest = structuredClone(candleManifest);
badManifest.marks[0].encoding.strokeWidth = { value: 2 };
const bad1 = host.loadManifest(JSON.stringify(badManifest));
assert(!bad1.ok && /strokeWidth/.test(bad1.error), `unknown encoding key refused by name (${bad1.error})`);
// ENC-1697: no fit on a Y scale is refused naming fit.*, and so is a modifier alone.
const noFit = structuredClone(candleManifest);
delete noFit.fit;
const bad3 = host.loadManifest(JSON.stringify(noFit));
assert(!bad3.ok && /fit\.\*/.test(bad3.error) && /'yp'/.test(bad3.error), `a Y scale with no fit is refused naming fit.* (${bad3.error})`);
const zeroOnly = structuredClone(candleManifest);
zeroOnly.fit = [{ type: "fit.includeZero@1", scale: "yp" }];
const bad4 = host.loadManifest(JSON.stringify(zeroOnly));
assert(!bad4.ok && /fit\.includeZero@1/.test(bad4.error) && /modifier/.test(bad4.error), `fit.includeZero@1 alone is refused (${bad4.error})`);
const bad2 = host.loadManifest("{ not json");
assert(!bad2.ok && /^BadJson:/.test(bad2.error), `invalid JSON refused (${bad2.error})`);

const loaded = host.loadManifest(JSON.stringify(candleManifest));
assert(loaded.ok, `loadManifest(v0 candle + line) ok${loaded.ok ? "" : ` — ${loaded.error}`}`);

const N = 20;
const t0 = 1700000000000;
const cols = { t: [], open: new Float32Array(N), high: new Float32Array(N), low: new Float32Array(N), close: new Float32Array(N) };
for (let i = 0; i < N; i++) {
  const base = 100 + 5 * Math.sin(0.4 * i);
  const c = base + (i % 3 === 0 ? 1.5 : -1.2);
  cols.t.push(t0 + 60000 * i);
  cols.open[i] = base;
  cols.close[i] = c;
  cols.high[i] = Math.max(base, c) + 1;
  cols.low[i] = Math.min(base, c) - 1;
}

const missing = host.ingestColumns("ohlc", { t: cols.t, open: cols.open });
assert(!missing.ok && /'high' is missing/.test(missing.error), `a missing column is refused by name (${missing.error})`);
const unknownSrc = host.ingestColumns("nope", cols);
assert(!unknownSrc.ok && /'nope'/.test(unknownSrc.error), `an unknown source is refused by name (${unknownSrc.error})`);

// The JS boundary refuses what convertJSArrayToNumberVector would coerce
// (ENC-1693 review): a string (one row per character), a non-number element,
// a BigInt64Array (a TypeError, not { ok:false }), a scalar.
const withCol = (name, v) => ({ ...cols, [name]: v });
const asStr = host.ingestColumns("ohlc", withCol("open", "12345678901234567890"));
assert(!asStr.ok && /'open' must be/.test(asStr.error), `a string column is refused (${asStr.error})`);
const nullEl = host.ingestColumns("ohlc", withCol("open", [...cols.open].map((x, i) => (i === 3 ? null : x))));
assert(!nullEl.ok && /row 3 is not a number/.test(nullEl.error), `a null element is refused by row (${nullEl.error})`);
let bigintRes;
try {
  bigintRes = host.ingestColumns("ohlc", withCol("t", BigInt64Array.from(cols.t.map(BigInt))));
} catch (e) {
  bigintRes = { ok: false, error: `THREW ${e}` };
}
assert(!bigintRes.ok && /BigInt64Array/.test(bigintRes.error) && !/THREW/.test(bigintRes.error), `a BigInt64Array is refused, not thrown (${bigintRes.error})`);
const scalar = host.ingestColumns("ohlc", withCol("close", 5));
assert(!scalar.ok && /'close' must be/.test(scalar.error), `a scalar column is refused (${scalar.error})`);
const nanRow = host.ingestColumns("ohlc", withCol("high", Float32Array.from(cols.high, (x, i) => (i === 0 ? NaN : x))));
assert(!nanRow.ok && /not a finite f32/.test(nanRow.error), `a NaN f32 is refused (${nanRow.error})`);
assert(host.drawItemCount() === controlDrawItems, "none of the refusals created a draw item");

const ing = host.ingestColumns("ohlc", cols);
assert(ing.ok, `ingestColumns(ohlc, ${N} rows) ok${ing.ok ? "" : ` — ${ing.error}`}`);
const manifestDrawItems = host.drawItemCount() - controlDrawItems;
assert(manifestDrawItems === 2, `drawItemCount() grew by 2 manifest draw items (got +${manifestDrawItems})`);
assert(host.drawItemCount() > 0, `drawItemCount() > 0 (${host.drawItemCount()})`);

const mdoc = JSON.parse(host.getSceneDocument(false));
const MANIFEST_BASE = 0x70000000;
const mItems = Object.entries(mdoc.drawItems ?? {}).filter(([id]) => Number(id) >= MANIFEST_BASE);
const pipelines = mItems.map(([, d]) => d.pipeline).sort();
assert(
  JSON.stringify(pipelines) === JSON.stringify(["instancedCandle@1", "line2d@1"]),
  `manifest draw items bound to instancedCandle@1 + line2d@1 (got ${JSON.stringify(pipelines)})`,
);
const candleItem = mItems.find(([, d]) => d.pipeline === "instancedCandle@1")?.[1];
const candleGeo = candleItem && mdoc.geometries[String(candleItem.geometryId)];
assert(candleGeo?.vertexCount === N && candleGeo?.format === "candle6", `candle geometry: ${N} candle6 instances (got ${candleGeo?.vertexCount} ${candleGeo?.format})`);
const lineItem = mItems.find(([, d]) => d.pipeline === "line2d@1")?.[1];
const lineGeo = lineItem && mdoc.geometries[String(lineItem.geometryId)];
assert(lineGeo?.vertexCount === 2 * (N - 1), `line geometry: ${2 * (N - 1)} vertices (got ${lineGeo?.vertexCount})`);

// ENC-1697 (D10): the fit reaches the view as a transform both manifest marks
// carry (they share the fitted scale 'yp').
const fitTid = candleItem?.transformId;
assert(
  fitTid >= MANIFEST_BASE && lineItem?.transformId === fitTid && mdoc.transforms?.[String(fitTid)],
  `both manifest draw items carry the fit transform (${fitTid})`,
);
assert(
  JSON.parse(liveCatalogue).instructions.some((u) => u.key === "fit.includeZero@1" && u.modifier === true),
  "the catalogue publishes fit.includeZero@1 as a modifier",
);

// A second ingest appends and REPLACES the draw items (no scene-object leak).
const more = host.ingestColumns("ohlc", {
  t: [t0 + 60000 * N],
  open: [100],
  high: [102],
  low: [99],
  close: [101],
});
assert(more.ok, "a second ingest (1 row) ok");
const mdoc2 = JSON.parse(host.getSceneDocument(false));
const candleGeo2 = mdoc2.geometries[String(candleItem?.geometryId)];
assert(candleGeo2?.vertexCount === N + 1, `candle geometry grew to ${N + 1} (got ${candleGeo2?.vertexCount})`);
assert(host.drawItemCount() - controlDrawItems === 2, "still exactly 2 manifest draw items after the rebuild");

// D7: the control-path scene from steps 1-3 is untouched.
assert(host.bufferCount() >= controlBuffers, "control-path buffers still present");
assert(bytesEqual(readBuffer(10), controlBytes10), "control-path buffer 10 bytes unchanged");
assert(mdoc2.drawItems["3"]?.pipeline === "triSolid@1", "control-path drawItem 3 unchanged");

// ENC-1710: on literal-domain scales an append is a pure tail encode in the
// SHIPPED module too — the same draw item, geometry and buffer ids, the buffer
// growing by exactly one candle6 record (24B) and one line2d segment (16B).
// (The byte-for-byte equality with a full build is dc_enc1710_incremental_append;
// getBufferBytes reads the ingest store and cannot see compiled bytes.)
const literal = structuredClone(candleManifest);
literal.id = "enc1710-literal";
literal.scales = [
  { id: "xt", type: "time", domain: [t0, t0 + 60000 * 1000], range: "width" },
  { id: "yp", type: "linear", range: "height" },
];
// ENC-1697: Y is fitted (mandatory); fit.fixed@1 never moves its reference.
literal.fit = [{ type: "fit.fixed@1", scale: "yp", min: 0, max: 200 }];
assert(host.loadManifest(JSON.stringify(literal)).ok, "ENC-1710: literal-domain manifest loads");
assert(host.ingestColumns("ohlc", cols).ok, `ENC-1710: ingest ${N} rows`);
const ldoc1 = JSON.parse(host.getSceneDocument(false));
const lItems1 = Object.keys(ldoc1.drawItems ?? {}).filter((id) => Number(id) >= MANIFEST_BASE).sort();
const lCandle = Object.entries(ldoc1.drawItems).find(([id, d]) => Number(id) >= MANIFEST_BASE && d.pipeline === "instancedCandle@1")?.[1];
const lGeo1 = lCandle && ldoc1.geometries[String(lCandle.geometryId)];
const lBuf1 = lGeo1 && ldoc1.buffers[String(lGeo1.vertexBufferId)];
assert(lBuf1?.byteLength === N * 24, `ENC-1710: candle buffer is ${N} x 24B (got ${lBuf1?.byteLength})`);
for (let a = 0; a < 3; a++) {
  const r = host.ingestColumns("ohlc", { t: [t0 + 60000 * (N + a)], open: [100], high: [102], low: [99], close: [101] });
  assert(r.ok, `ENC-1710: append ${a + 1} ok`);
}
const ldoc2 = JSON.parse(host.getSceneDocument(false));
const lItems2 = Object.keys(ldoc2.drawItems ?? {}).filter((id) => Number(id) >= MANIFEST_BASE).sort();
const lGeo2 = ldoc2.geometries[String(lCandle?.geometryId)];
const lBuf2 = lGeo2 && ldoc2.buffers[String(lGeo2.vertexBufferId)];
assert(JSON.stringify(lItems2) === JSON.stringify(lItems1), "ENC-1710: same manifest draw item ids after 3 appends");
assert(lGeo2?.vertexBufferId === lGeo1?.vertexBufferId && lGeo2?.vertexCount === N + 3, `ENC-1710: same candle geometry + buffer, ${N + 3} instances (got ${lGeo2?.vertexCount})`);
assert(lBuf2?.byteLength === (N + 3) * 24, `ENC-1710: candle buffer grew to ${(N + 3) * 24}B (got ${lBuf2?.byteLength})`);

// ENC-1710 review: in THIS host a control-path delete of a buffer empties its
// render-store bytes (the ENC-1680 hook). Deleting the manifest pane, then
// appending, must rebuild the marks whole. A SMOKE check only: the scene
// document's byteLength is what the binding reports, and node cannot read the
// render store, so this passed even on bf4deff, whose store was empty here. The
// discriminating test is native: dc_enc1710_incremental_append (7), on a host
// wired with the same hook, fails 10 checks against bf4deff's binding.
const MANIFEST_PANE = MANIFEST_BASE + 1;
assert(host.applyControl(JSON.stringify({ cmd: "delete", id: MANIFEST_PANE })).ok, "ENC-1710: control path deletes the manifest pane");
assert(host.ingestColumns("ohlc", { t: [t0 + 60000 * (N + 3)], open: [100], high: [102], low: [99], close: [101] }).ok, "ENC-1710: append after the pane delete ok");
const ldoc3 = JSON.parse(host.getSceneDocument(false));
const lGeo3 = ldoc3.geometries[String(lCandle?.geometryId)];
const lBuf3 = lGeo3 && ldoc3.buffers[String(lGeo3.vertexBufferId)];
assert(ldoc3.panes?.[String(MANIFEST_PANE)] !== undefined, "ENC-1710: manifest pane re-created");
assert(lGeo3?.vertexCount === N + 4 && lBuf3?.byteLength === (N + 4) * 24, `ENC-1710: candle rebuilt whole after the pane delete: ${N + 4} instances, ${(N + 4) * 24}B (got ${lGeo3?.vertexCount}, ${lBuf3?.byteLength}B)`);

// ---------------------------------------------------------------------------
// 3d. layout.pane@1 — ENC-1711 (manifest-view-plan SPEC §3 (e), D6). The unit is
//     in the shipped module's catalogue, a manifest declaring it loads, every
//     manifest mark carries the plot-box transform, and with no reservation that
//     transform is the identity and the pane is the whole canvas (plot box ==
//     pane). Gutter reservations need a size from render(), which needs WebGPU;
//     their arithmetic is ctest-covered (dc_enc1711_layout_pane).
// ---------------------------------------------------------------------------
console.log("\n[manifest] layout.pane@1 (ENC-1711)");
const catalogueKeys = JSON.parse(liveCatalogue).instructions.map((u) => u.key);
assert(catalogueKeys.includes("layout.pane@1"), "the shipped catalogue lists layout.pane@1");
const layoutManifest = structuredClone(candleManifest);
layoutManifest.id = "enc1711-layout";
layoutManifest.layout = { type: "pane" };
const badLayout = host.loadManifest(JSON.stringify({ ...layoutManifest, layout: { type: "pane", padding: 4 } }));
assert(!badLayout.ok && /padding/.test(badLayout.error), `unknown layout param refused by name (${badLayout.error})`);
const laid = host.loadManifest(JSON.stringify(layoutManifest));
assert(laid.ok, `loadManifest(candle + line + layout.pane@1) ok${laid.ok ? "" : ` — ${laid.error}`}`);
const laidIngest = host.ingestColumns("ohlc", { t: cols.t, open: cols.open, high: cols.high, low: cols.low, close: cols.close });
assert(laidIngest.ok, `ingest into the layout manifest ok${laidIngest.ok ? "" : ` — ${laidIngest.error}`}`);
const ldoc = JSON.parse(host.getSceneDocument(false));
const laidItems = Object.entries(ldoc.drawItems ?? {}).filter(([id]) => Number(id) >= MANIFEST_BASE).map(([, d]) => d);
const xfIds = new Set(laidItems.map((d) => d.transformId));
const xf = ldoc.transforms?.[String([...xfIds][0])];
// ENC-1697: both marks bind the fitted scale 'yp', so they carry its FIT
// transform — the plot-box transform composed with the fit (one per draw item).
assert(laidItems.length === 2 && xfIds.size === 1 && !xfIds.has(0) && xf, `both marks carry one (fit-composed plot-box) transform (${[...xfIds]})`);
const pbx = ldoc.transforms?.[String(MANIFEST_BASE + 3)];
assert(pbx && pbx.sx === 1 && pbx.sy === 1 && pbx.tx === 0 && pbx.ty === 0, `no reservation: the plot-box transform is the identity (${JSON.stringify(pbx)})`);
assert(xf && xf.sx === 1 && xf.tx === 0, `...so the marks' composed transform has the identity x half (${JSON.stringify(xf)})`);
const lpane = ldoc.panes?.[String(MANIFEST_BASE + 1)];
assert(
  lpane && lpane.region.clipXMin === -1 && lpane.region.clipXMax === 1 && lpane.region.clipYMin === -1 && lpane.region.clipYMax === 1,
  `no reservation: plot box == pane == the whole canvas (${JSON.stringify(lpane?.region)})`,
);
// Back to the v0 manifest: no plot-box transform left (ENC-1697: the marks keep
// only their fit transform).
assert(host.loadManifest(JSON.stringify(candleManifest)).ok, "reload the v0 manifest");
host.ingestColumns("ohlc", { t: cols.t, open: cols.open, high: cols.high, low: cols.low, close: cols.close });
const vdoc = JSON.parse(host.getSceneDocument(false));
const v0Items = Object.entries(vdoc.drawItems ?? {}).filter(([id]) => Number(id) >= MANIFEST_BASE).map(([, d]) => d);
assert(
  v0Items.length === 2 && !vdoc.transforms?.[String(MANIFEST_BASE + 3)] &&
    v0Items.every((d) => d.transformId >= MANIFEST_BASE + 0x00800000),
  "v0 manifest: no plot-box transform; its marks carry only the fit transform",
);

// ---------------------------------------------------------------------------
// 3d. source.stream@1 + registerStreamSchema / ingestFrame — ENC-1695 (SPEC D9).
//     Two FRESH hosts: one fed interleaved OHLC frames through a stream source
//     bound by treaty's ohlc-bars schema golden (ENC-1694), one fed the same
//     data columnar through source.columns@1. Their manifest draw items and
//     vertex bytes must be identical. A frame on an unregistered bufferId is
//     counted, not ingested; a field the schema lacks fails naming it.
// ---------------------------------------------------------------------------
console.log("\n[manifest] source.stream@1 / registerStreamSchema / ingestFrame (ENC-1695)");
assert(catalogueKeys.includes("source.stream@1"), "the shipped catalogue lists source.stream@1");
// treaty fixtures/dataplane/v1/stream_schema_ohlc_bars.json (ENC-1694), verbatim.
const ohlcBarsSchema = {
  name: "bars",
  kind: "ohlc-bars",
  fields: [
    { name: "o", dtype: "STREAM_FIELD_DTYPE_FLOAT32" },
    { name: "h", dtype: "STREAM_FIELD_DTYPE_FLOAT32" },
    { name: "l", dtype: "STREAM_FIELD_DTYPE_FLOAT32" },
    { name: "c", dtype: "STREAM_FIELD_DTYPE_FLOAT32" },
  ],
  timeBasis: { baseMs: "1764460800000", periodMs: "60000", epochKnown: true },
  retentionRecords: 1000,
  live: true,
  bufferId: 1,
};
const barsView = (source) => ({
  version: "dc-manifest/1",
  id: "enc1695-bars",
  data: { sources: [source] },
  scales: [
    { id: "sx", type: "linear", domainFrom: { data: "bars", field: "x" }, range: "width" },
    { id: "sy", type: "linear", range: "height" },
  ],
  marks: [{
    id: "candles", type: "candle", from: "bars", pipeline: "instancedCandle@1",
    encoding: {
      x: { scale: "sx", field: "x" },
      yOpen: { scale: "sy", field: "o" }, yClose: { scale: "sy", field: "c" },
      yHigh: { scale: "sy", field: "h" }, yLow: { scale: "sy", field: "l" },
      width: { value: 0.4 },
    },
  }],
  fit: [{ type: "fit.visibleX@1", scale: "sy" }],
  // ENC-1698: the golden schema is live, and a live stream needs a follow policy.
  follow: { type: "follow.live@1" },
});
const streamHost = new Module.DcEngineHost();
const colHost = new Module.DcEngineHost();
for (const m of ["registerStreamSchema", "ingestFrame"]) {
  assert(typeof streamHost[m] === "function", `${m}() present on the module`);
}
const regd = streamHost.registerStreamSchema(JSON.stringify(ohlcBarsSchema));
assert(regd.ok, `registerStreamSchema(treaty ohlc-bars golden) ok${regd.ok ? "" : ` — ${regd.error}`}`);
const sLoad = streamHost.loadManifest(JSON.stringify(barsView({ id: "bars", type: "stream", consume: "append", stream: "bars", fields: ["o", "h", "l", "c"] })));
assert(sLoad.ok, `loadManifest(source.stream@1 + mark.candle@1 + fit) ok${sLoad.ok ? "" : ` — ${sLoad.error}`}`);
assert(
  colHost.loadManifest(JSON.stringify(barsView({ id: "bars", columns: { x: {}, o: {}, h: {}, l: {}, c: {} } }))).ok,
  "columnar reference manifest loads",
);
const barRows = Array.from({ length: 12 }, (_, i) => {
  const o = 100 + 5 * Math.sin(0.4 * i);
  const c = o + (i % 3 === 0 ? 1.5 : -1.2);
  return [i, o, Math.max(o, c) + 1, Math.min(o, c) - 1, c].map(Math.fround);
});
function barFrame(bufferId, rows) {
  const out = new Uint8Array(13 + rows.length * 20);
  const dv = new DataView(out.buffer);
  dv.setUint8(0, 1);
  dv.setUint32(1, bufferId, true);
  dv.setUint32(5, 0, true);
  dv.setUint32(9, rows.length * 20, true);
  rows.forEach((r, i) => r.forEach((v, j) => dv.setFloat32(13 + i * 20 + j * 4, v, true)));
  return out;
}
for (const [a, b] of [[0, 1], [1, 8], [8, 12]]) {
  const rows = barRows.slice(a, b);
  const fr = streamHost.ingestFrame(barFrame(1, rows));
  assert(fr.ok && fr.ingestedRecords === rows.length, `ingestFrame(${rows.length} interleaved record(s)) ok${fr.ok ? "" : ` — ${fr.error}`}`);
  const colsOf = (k) => rows.map((r) => r[k]);
  assert(colHost.ingestColumns("bars", { x: colsOf(0), o: colsOf(1), h: colsOf(2), l: colsOf(3), c: colsOf(4) }).ok, "columnar reference ingest");
}
const manifestView = (h) => {
  const d = JSON.parse(h.getSceneDocument(false));
  return Object.entries(d.drawItems ?? {})
    .filter(([id]) => Number(id) >= MANIFEST_BASE)
    .map(([id, di]) => {
      const g = d.geometries[String(di.geometryId)];
      // ENC-1698: the RENDER store — getBufferBytes() reads the ingest store,
      // which never holds a manifest's compiled bytes (it returned [] here).
      return { id, di, g, t: d.transforms?.[String(di.transformId)], bytes: [...h.getRenderBufferBytes(g.vertexBufferId)] };
    });
};
const sView = manifestView(streamHost);
const cView = manifestView(colHost);
assert(sView.length === 1 && sView[0].g.vertexCount === 12, `stream host draws 1 candle item of 12 instances (got ${sView[0]?.g.vertexCount})`);
assert(sView[0]?.bytes.length === 12 * 24, `...whose render-store bytes are read (${sView[0]?.bytes.length} B)`);
assert(JSON.stringify(sView) === JSON.stringify(cView), "stream draw items, geometry, fit transform and vertex bytes === the columnar ingest's");
const unreg = streamHost.ingestFrame(barFrame(42, barRows.slice(0, 2)));
assert(
  unreg.ok && unreg.ingestedRecords === 0 && unreg.droppedFrames === 1 && unreg.droppedUnregisteredFrames === 1,
  `a frame on unregistered bufferId 42 is counted, not ingested (${JSON.stringify(unreg)})`,
);
assert(JSON.stringify(manifestView(streamHost)) === JSON.stringify(sView), "...and the view is unchanged");
const notU8 = streamHost.ingestFrame([1, 2, 3]);
assert(!notU8.ok && /Uint8Array/.test(notU8.error), `a non-Uint8Array frame is refused (${notU8.error})`);
const vHost = new Module.DcEngineHost();
assert(vHost.registerStreamSchema(JSON.stringify(ohlcBarsSchema)).ok, "schema registers on a third host");
const vLoad = vHost.loadManifest(JSON.stringify(barsView({ id: "bars", type: "stream", consume: "append", stream: "bars", fields: ["o", "h", "l", "c", "v"] })));
assert(!vLoad.ok && /'v'/.test(vLoad.error), `a manifest using field 'v' the schema lacks fails naming it (${vLoad.error})`);
for (const h of [streamHost, colHost, vHost]) {
  h.dispose?.();
  h.delete?.();
}

// ---------------------------------------------------------------------------
// 3d'. source.stream@1 `consume` — ENC-1721 (SPEC D13). The ticket's
//      acceptance on the shipped module: 4 records for one bucket render ONE
//      bar under latestPerBucket (and 4 under append), the drawn bar holds the
//      last record's values (its candle6 bytes equal a host that only ever saw
//      the final record, encoded against the same domain), and a stream source
//      without `consume` fails naming it (no default).
// ---------------------------------------------------------------------------
console.log("\n[manifest] source.stream@1 consume rule (ENC-1721)");
{
  const updates = (x) => [
    [x, 90, 250, 89, 91], [x, 95, 96, 10, 95.5], [x, 98, 140, 97, 99], barRows[x],
  ].map((r) => r.map(Math.fround));
  const drawn = (h) => manifestView(h)[0];
  const hosts = [];
  const mk = (consume) => {
    const h = new Module.DcEngineHost();
    hosts.push(h);
    assert(h.registerStreamSchema(JSON.stringify(ohlcBarsSchema)).ok, `schema registers (${consume})`);
    const l = h.loadManifest(JSON.stringify(barsView({ id: "bars", type: "stream", consume, stream: "bars", fields: ["o", "h", "l", "c"] })));
    assert(l.ok, `loadManifest(consume: "${consume}") ok${l.ok ? "" : ` — ${l.error}`}`);
    return h;
  };
  const latest = mk("latestPerBucket");
  const ref = mk("latestPerBucket");
  const app = mk("append");
  for (const h of [latest, ref, app]) assert(h.ingestFrame(barFrame(1, barRows.slice(0, 11))).ok, "11 seed buckets ingest");
  for (const u of updates(11)) {
    assert(latest.ingestFrame(barFrame(1, [u])).ok, "latestPerBucket: an update record for bucket 11 ingests");
    assert(app.ingestFrame(barFrame(1, [u])).ok, "append: an update record for bucket 11 ingests");
  }
  assert(ref.ingestFrame(barFrame(1, [barRows[11]])).ok, "reference: only the final record for bucket 11");
  assert(drawn(latest)?.g.vertexCount === 12, `latestPerBucket draws 12 candles, one for bucket 11 (got ${drawn(latest)?.g.vertexCount})`);
  assert(drawn(app)?.g.vertexCount === 15, `append draws 15 candles, all 4 records of bucket 11 (got ${drawn(app)?.g.vertexCount})`);
  const shownOf = (v) => {
    const f = new Float32Array(Uint8Array.from(v.bytes).buffer);
    const t = v.t ?? { sx: 1, sy: 1, tx: 0, ty: 0 };
    const out = [];
    for (let i = 0; i < f.length; i += 6) {
      out.push(t.sx * f[i] + t.tx);
      for (let k = 1; k <= 4; k++) out.push(t.sy * f[i + k] + t.ty);
    }
    return out;
  };
  const a = shownOf(drawn(latest)), b = shownOf(drawn(ref));
  const maxDiff = a.length === b.length ? Math.max(...a.map((v, i) => Math.abs(v - b[i]))) : Infinity;
  assert(maxDiff < 1e-4, `latestPerBucket's shown bars === a host that saw only the final record (max |Δ| ${maxDiff}); the mixed records' 250 high left no trace in the fit`);
  const noConsume = new Module.DcEngineHost();
  hosts.push(noConsume);
  const nc = noConsume.loadManifest(JSON.stringify(barsView({ id: "bars", type: "stream", stream: "bars", fields: ["o", "h", "l", "c"] })));
  assert(!nc.ok && /consume/.test(nc.error), `a stream source without consume fails naming it (${nc.error})`);
  const streamUnit = JSON.parse(liveCatalogue).instructions.find((u) => u.key === "source.stream@1");
  const consumeParam = streamUnit?.params?.find?.((p) => p.name === "consume");
  assert(
    consumeParam?.required === true && /latestPerBucket/.test(JSON.stringify(consumeParam)) && /append/.test(JSON.stringify(consumeParam)),
    `the shipped catalogue documents source.stream@1's required consume param (${JSON.stringify(consumeParam)?.slice(0, 120)})`,
  );
  for (const h of hosts) {
    h.dispose?.();
    h.delete?.();
  }
}

// ---------------------------------------------------------------------------
// 3d''. The KEYED record layout — ENC-1783 (chart-fill SPEC D-m, treaty ENC-1758).
//      The shipped module parses a KEYED schema under treaty's key rules, refuses
//      the rejected golden, and refuses a source over a KEYED stream that names
//      no `keys`. ENC-1784: with `keys`, records merge per key, higher watermark
//      wins (below).
// ---------------------------------------------------------------------------
console.log("\n[manifest] KEYED StreamSchema (ENC-1783)");
{
  // treaty fixtures/dataplane/v1/stream_schema_keyed_depth.json (ENC-1758), verbatim.
  const keyedDepth = {
    name: "depth", kind: "depth-heatmap",
    fields: [{ name: "size", dtype: "STREAM_FIELD_DTYPE_FLOAT32" }],
    live: true, bufferId: 2,
    keys: [
      { name: "time", dtype: "STREAM_KEY_DTYPE_INT64", kind: "STREAM_KEY_KIND_ORDERED",
        grid: { int64Value: "60000000000" }, eventTime: true,
        encoding: { form: "STREAM_KEY_ENCODING_FORM_COMPACT",
          compact: { base: { int64Value: "1764460800000000000" }, step: { int64Value: "60000000000" },
            countDtype: "STREAM_KEY_COUNT_DTYPE_INT32" } } },
      { name: "price", dtype: "STREAM_KEY_DTYPE_FLOAT64", kind: "STREAM_KEY_KIND_ORDERED",
        grid: { float64Value: 0.01 }, encoding: {} },
      { name: "side", dtype: "STREAM_KEY_DTYPE_INT64", kind: "STREAM_KEY_KIND_CATEGORICAL",
        encoding: { form: "STREAM_KEY_ENCODING_FORM_FULL" }, labels: ["bid", "ask"] },
    ],
    recordLayout: "STREAM_RECORD_LAYOUT_KEYED",
  };
  const h = new Module.DcEngineHost();
  const r = h.registerStreamSchema(JSON.stringify(keyedDepth));
  assert(r.ok, `registerStreamSchema(treaty keyed-depth golden) ok${r.ok ? "" : ` — ${r.error}`}`);
  const twoEt = { ...keyedDepth, bufferId: 3, keys: [keyedDepth.keys[0], { ...keyedDepth.keys[0], name: "t2" }] };
  const r2 = h.registerStreamSchema(JSON.stringify(twoEt));
  assert(!r2.ok && /at most one/.test(r2.error), `two event-time keys refused (${r2.error})`);
  const view = {
    version: "dc-manifest/1", id: "enc1783-keyed",
    data: { sources: [{ id: "d", type: "stream", consume: "append", stream: "depth", fields: ["size"] }] },
    scales: [
      { id: "sx", type: "linear", domainFrom: { data: "d", field: "x" }, range: "width" },
      { id: "sy", type: "linear", range: "height" },
    ],
    marks: [{ id: "m", type: "line", from: "d", pipeline: "line2d@1",
      encoding: { x: { scale: "sx", field: "x" }, y: { scale: "sy", field: "size" } } }],
    fit: [{ type: "fit.lifetime@1", scale: "sy" }],
    follow: { type: "follow.live@1" },
  };
  const l = h.loadManifest(JSON.stringify(view));
  assert(!l.ok && /KEYED/.test(l.error) && /`keys`/.test(l.error),
    `a source over the KEYED stream with no \`keys\` is refused by name (${l.error})`);
  h.dispose?.();
  h.delete?.();

  // ENC-1784 — the per-key merge, on the shipped module (chart-fill SPEC D-g,
  // D-h): a keyed source binds with `keys`; per key the HIGHER watermark wins,
  // for live frames and region replies alike, never arrival order. Host A gets
  // the records scrambled (later, lower watermarks; a region between live keys;
  // an equal-watermark overlap); host B only the winners, in order, in one frame.
  // Their draw items, geometry and render-store vertex bytes must be identical.
  console.log("\n[manifest] per-key merge, higher watermark wins (ENC-1784)");
  const notLive = { ...keyedDepth, live: false };
  const keyedView = {
    version: "dc-manifest/1", id: "enc1784-merge",
    data: { sources: [{ id: "d", type: "stream", consume: "latestPerBucket", stream: "depth",
      keys: ["time", "price", "side"], fields: ["size"] }] },
    scales: [
      { id: "sx", type: "linear", domainFrom: { data: "d", field: "time" }, range: "width" },
      { id: "sy", type: "linear", range: "height" },
    ],
    marks: [{ id: "m", type: "line", from: "d", pipeline: "line2d@1",
      encoding: { x: { scale: "sx", field: "time" }, y: { scale: "sy", field: "size" } } }],
    fit: [{ type: "fit.fixed@1", scale: "sy", min: 0, max: 100 }],
  };
  // [n (int32), price (f64), side (i64), size (f32), watermark (i64)] -> 32 bytes.
  const keyed = (rows) => {
    const out = new Uint8Array(rows.length * 32);
    const dv = new DataView(out.buffer);
    rows.forEach(([n, p, sd, z, wm], i) => {
      const o = i * 32;
      dv.setInt32(o, n, true);
      dv.setFloat64(o + 4, p, true);
      dv.setBigInt64(o + 12, BigInt(sd), true);
      dv.setFloat32(o + 20, z, true);
      dv.setBigInt64(o + 24, BigInt(wm), true);
    });
    return out;
  };
  const keyedFrame = (rows) => {
    const body = keyed(rows);
    const out = new Uint8Array(13 + body.length);
    const dv = new DataView(out.buffer);
    dv.setUint8(0, 1);
    dv.setUint32(1, 2, true);
    dv.setUint32(9, body.length, true);
    out.set(body, 13);
    return out;
  };
  const mk = () => {
    const x = new Module.DcEngineHost();
    assert(x.registerStreamSchema(JSON.stringify(notLive)).ok, "keyed schema registers");
    const ld = x.loadManifest(JSON.stringify(keyedView));
    assert(ld.ok, `keyed manifest (source with keys) loads${ld.ok ? "" : ` — ${ld.error}`}`);
    return x;
  };
  const A = mk();
  const B = mk();
  let fr = A.ingestFrame(keyedFrame([[1, 100.5, 0, 10, 50], [4, 100.5, 0, 40, 50]]));
  assert(fr.ok && fr.ingestedRecords === 2, `A: live keys 1 and 4 (${fr.error ?? "ok"})`);
  fr = A.ingestFrame(keyedFrame([[1, 100.5, 0, 99, 49]]));
  assert(fr.ok, "A: a later, LOWER watermark for key 1 is consumed without error");
  fr = A.ingestFrame(keyedFrame([[4, 100.5, 0, 40, 50]]));
  assert(fr.ok, "A: an equal-watermark overlap of key 4 is consumed without error");
  let rg = A.ingestRegionRanges("depth", "[]", keyed([[2, 100.5, 0, 20, 10], [3, 100.5, 0, 30, 10], [4, 100.5, 0, 77, 20]]));
  assert(rg.ok && rg.ingestedRecords === 3 && rg.replacedRows === 0,
    `A: a region fills keys 2, 3 between live keys; its lower-watermark key 4 replaces nothing (${JSON.stringify(rg)})`);
  rg = A.ingestRegionRanges("depth", "[]", keyed([[1, 100.5, 0, 11, 60]]));
  assert(rg.ok && rg.replacedRows === 1, "A: a region with a HIGHER watermark replaces key 1");
  const xr = A.ingestRegion("depth", 0, 1, keyed([[1, 100.5, 0, 11, 70]]));
  assert(!xr.ok && xr.error.includes("ingestRegionRanges"),
    `ENC-1785: [x0, x1) on a KEYED stream is refused, naming the ranges form (${xr.error})`);

  // ENC-1785 — discovered space over N keys (chart-fill SPEC D-s (i), (ii)), on
  // the shipped module: the 3-key depth view (time x price x side) discovered
  // along time asks for a time range ONLY — price and side are asked for whole
  // — and an empty answer is discovered-and-empty, never asked for again.
  console.log("\n[manifest] keyed discovered space + region requests (ENC-1785)");
  assert(typeof A.ingestRegionRanges === "function", "ingestRegionRanges() present on the module");
  const C = new Module.DcEngineHost();
  assert(C.registerStreamSchema(JSON.stringify(keyedDepth)).ok, "live keyed depth schema registers");
  const discView = {
    ...keyedView, id: "enc1785-discover",
    scales: [{ id: "sx", type: "linear", domain: [0, 10], range: "width" }, keyedView.scales[1]],
    follow: { type: "follow.live@1" },
    discover: [{ type: "discover.onEnter@1", source: "d" }],
  };
  const cl = C.loadManifest(JSON.stringify(discView));
  assert(cl.ok, `a keyed view with discover.onEnter@1 loads${cl.ok ? "" : ` — ${cl.error}`}`);
  const rows = [];
  for (let n = 100; n < 120; n++) rows.push([n, 100.5, 0, 5, 1], [n, 100.75, 1, 6, 1]);
  assert(C.ingestFrame(keyedFrame(rows)).ok, "live steps 100..119 ingest");
  for (const q of JSON.parse(C.takeRegionRequests()))
    C.ingestRegionRanges(q.stream, JSON.stringify(q.ranges), new Uint8Array(0));
  C.setViewportInput(JSON.stringify({ op: "pan", dx: -1 }));
  const reqs = JSON.parse(C.takeRegionRequests());
  const B0 = 1764460800000000000n, ST = 60000000000n;
  assert(reqs.length === 1 && reqs[0].ranges?.length === 1 && reqs[0].ranges[0].key === "time",
    `a pan into undiscovered time asks for ONE range, over time (${JSON.stringify(reqs)})`);
  if (reqs.length === 1) {
    const q = reqs[0];
    assert(q.ranges[0].lo.int64Value === (B0 + BigInt(q.x0) * ST).toString() &&
      q.ranges[0].hi.int64Value === (B0 + BigInt(q.x1 - 1) * ST).toString(),
      `its bounds are the steps' times, inclusive, exact int64 ns strings (${JSON.stringify(q.ranges[0])})`);
    const er = C.ingestRegionRanges(q.stream, JSON.stringify(q.ranges), new Uint8Array(0));
    assert(er.ok && er.ingestedRecords === 0, "the empty answer is accepted");
  }
  C.setViewportInput(JSON.stringify({ op: "pan", dx: 0.4 }));
  C.setViewportInput(JSON.stringify({ op: "pan", dx: -0.4 }));
  C.setViewportInput(JSON.stringify({ op: "reset" }));
  C.setViewportInput(JSON.stringify({ op: "pan", dx: -1 }));
  assert(JSON.parse(C.takeRegionRequests()).length === 0,
    "discovered-and-empty: panning over it again, away and back, asks for nothing");
  C.dispose?.();
  C.delete?.();

  // ENC-1884 — a region reply in parts (chart-fill SPEC D-q: the region fills in
  // as it streams), on the shipped module: each chunk is DRAWN as it is added,
  // its request stays in flight (nothing re-asked) until answerRegion, and
  // ingestRegionRanges(records) is addRegionRecords(records) then answerRegion.
  console.log("\n[manifest] a region reply in parts: chunks drawn before the answer (ENC-1884)");
  {
    const mkAsked = () => {
      const h = new Module.DcEngineHost();
      assert(h.registerStreamSchema(JSON.stringify(keyedDepth)).ok, "live keyed depth schema registers");
      assert(h.loadManifest(JSON.stringify(discView)).ok, "the discover view loads");
      assert(h.ingestFrame(keyedFrame(rows)).ok, "live steps 100..119 ingest");
      for (const q of JSON.parse(h.takeRegionRequests()))
        h.ingestRegionRanges(q.stream, JSON.stringify(q.ranges), new Uint8Array(0));
      h.setViewportInput(JSON.stringify({ op: "pan", dx: -3 }));
      const q = JSON.parse(h.takeRegionRequests());
      assert(q.length === 1 && q[0].x1 - q[0].x0 >= 4,
        `one request in flight, several steps wide (${JSON.stringify(q)})`);
      return { h, q: q[0] };
    };
    const D = mkAsked();
    const E = mkAsked();
    assert(typeof D.h.addRegionRecords === "function" && typeof D.h.answerRegion === "function",
      "addRegionRecords() and answerRegion() present on the module");
    const { x0, x1 } = D.q;
    const ranges = JSON.stringify(D.q.ranges);
    const region = [];
    for (let n = x0; n < x1; n++) region.push([n, 100.5, 0, 7, 3], [n, 100.75, 1, 8, 3]);
    const half = 2 * Math.floor((x1 - x0) / 2);
    const drawn = (h) => manifestView(h).reduce((a, v) => a + v.g.vertexCount, 0);
    const d0 = drawn(D.h);
    let r = D.h.addRegionRecords("depth", ranges, keyed(region.slice(0, half)));
    assert(r.ok && r.ingestedRecords === half, `the first chunk merges (${r.error || r.ingestedRecords})`);
    const d1 = drawn(D.h);
    assert(d1 > d0, `and is DRAWN before any answer (${d0} -> ${d1} vertices)`);
    D.h.setViewportInput(JSON.stringify({ op: "pan", dx: 0.4 }));
    D.h.setViewportInput(JSON.stringify({ op: "pan", dx: -0.4 }));
    const reasked = JSON.parse(D.h.takeRegionRequests());
    assert(!reasked.some((q) => q.x0 < x1 && x0 < q.x1),
      `its request stays in flight: panning away and back re-asks none of its steps (${JSON.stringify(reasked)})`);
    r = D.h.addRegionRecords("depth", ranges, keyed(region.slice(half)));
    assert(r.ok && drawn(D.h) > d1, `the last chunk merges and is drawn (${drawn(D.h)} vertices)`);
    r = D.h.answerRegion("depth", ranges);
    assert(r.ok && r.ingestedRecords === 0, `the answer is accepted and adds nothing (${r.error || "ok"})`);
    D.h.setViewportInput(JSON.stringify({ op: "pan", dx: 0.4 }));
    D.h.setViewportInput(JSON.stringify({ op: "pan", dx: -0.4 }));
    assert(JSON.parse(D.h.takeRegionRequests()).length === 0, "answered, it is not asked again");
    r = E.h.ingestRegionRanges("depth", ranges, keyed(region));
    assert(r.ok, "the twin takes the same reply whole");
    E.h.setViewportInput(JSON.stringify({ op: "pan", dx: 0.4 }));
    E.h.setViewportInput(JSON.stringify({ op: "pan", dx: -0.4 }));
    assert(JSON.stringify(manifestView(D.h)) === JSON.stringify(manifestView(E.h)) &&
      D.h.diagnosticKeyedState("depth") === E.h.diagnosticKeyedState("depth"),
      "chunks + answer draw exactly what ingestRegionRanges draws (scene, bytes, merged state)");
    const bad = D.h.answerRegion("depth", "not json");
    assert(!bad.ok && bad.error.includes("answerRegion"), `malformed ranges are refused by name (${bad.error})`);
    for (const x of [D.h, E.h]) {
      x.dispose?.();
      x.delete?.();
    }

    // ENC-1916 — the reply names its requests, on the shipped module: the
    // four-step race (a chunk of R1, the view reloads, the engine re-asks the
    // space as R2, R1's late chunk and answer land) leaves R2's space
    // undiscovered and R2 in flight, so its own reply still fills it.
    console.log("\n[manifest] a region reply names its requests; a stale one is ignored (ENC-1916)");
    const F = mkAsked();
    const r1 = F.q;
    const r1ranges = JSON.stringify(r1.ranges);
    const ids = (q) => JSON.stringify([q.id]);
    const reg = (a, b, wm) => {
      const out = [];
      for (let n = a; n < b; n++) out.push([n, 100.5, 0, 7, 9], [n, 100.75, 1, 8, wm]);
      return out;
    };
    const mid = Math.floor((r1.x0 + r1.x1) / 2);
    let s = F.h.addRegionRecords("depth", r1ranges, keyed(reg(r1.x0, mid, 3)), ids(r1));
    assert(s.ok && !s.stale && s.ingestedRecords > 0, `1. R1's first chunk, named, merges (${s.error || s.ingestedRecords})`);
    assert(F.h.loadManifest(JSON.stringify(discView)).ok && F.h.ingestFrame(keyedFrame(rows)).ok,
      "2. the view reloads mid-reply");
    for (const q of JSON.parse(F.h.takeRegionRequests()))
      F.h.ingestRegionRanges(q.stream, JSON.stringify(q.ranges), new Uint8Array(0), ids(q));
    F.h.setViewportInput(JSON.stringify({ op: "pan", dx: -3 }));
    const r2s = JSON.parse(F.h.takeRegionRequests());
    const r2 = r2s.find((q) => q.x0 < r1.x1 && r1.x0 < q.x1);
    assert(r2 && r2.id !== r1.id, `3. the engine re-asks R1's space as a new request (${JSON.stringify(r2s)})`);
    s = F.h.addRegionRecords("depth", r1ranges, keyed(reg(mid, r1.x1, 3)), ids(r1));
    assert(s.ok && s.stale === true && s.ingestedRecords === 0, `4. R1's late chunk is ignored: stale (${JSON.stringify(s)})`);
    s = F.h.answerRegion("depth", r1ranges, ids(r1));
    assert(s.ok && s.stale === true, `4. R1's late answer is ignored: stale (${JSON.stringify(s)})`);
    F.h.setViewportInput(JSON.stringify({ op: "pan", dx: 0.4 }));
    F.h.setViewportInput(JSON.stringify({ op: "pan", dx: -0.4 }));
    const again = JSON.parse(F.h.takeRegionRequests());
    assert(r2 && !again.some((q) => q.x0 < r2.x1 && r2.x0 < q.x1),
      `R2 is still in flight: none of its space is asked again (the host's ledger re-sends it) (${JSON.stringify(again)})`);
    if (r2) {
      s = F.h.ingestRegionRanges("depth", JSON.stringify(r2.ranges), keyed(reg(r2.x0, r2.x1, 4)), ids(r2));
      assert(s.ok && !s.stale && s.ingestedRecords > 0, `R2's re-sent reply is applied (${s.error || s.ingestedRecords})`);
      s = F.h.answerRegion("depth", JSON.stringify(r2.ranges), ids(r2));
      assert(s.ok && s.stale === true, "and a second answer to R2 is stale");
    }
    const nb = F.h.answerRegion("depth", r1ranges, "[]");
    assert(!nb.ok && nb.error.includes("answerRegion"), `an empty id list is refused by name (${nb.error})`);
    F.h.dispose?.();
    F.h.delete?.();

    // ENC-1929 — every region call reports parsedRecords: the records on the
    // wire, counted once, before the per-source fan-out. Two sources bound to
    // one stream double ingestedRecords; summed over a reply's chunks,
    // parsedRecords is the reply's own count (what RegionEnd.count checks).
    console.log("\n[manifest] region calls report records parsed, before the fan-out (ENC-1929)");
    const twoView = {
      ...discView, id: "enc1929-two",
      data: { sources: [...discView.data.sources, { ...discView.data.sources[0], id: "e" }] },
    };
    const G = new Module.DcEngineHost();
    assert(G.registerStreamSchema(JSON.stringify(keyedDepth)).ok, "live keyed depth schema registers");
    const gl = G.loadManifest(JSON.stringify(twoView));
    assert(gl.ok, `a view with two sources of one stream loads${gl.ok ? "" : ` — ${gl.error}`}`);
    assert(G.ingestFrame(keyedFrame(rows)).ok, "live steps 100..119 ingest");
    for (const q of JSON.parse(G.takeRegionRequests()))
      G.ingestRegionRanges(q.stream, JSON.stringify(q.ranges), new Uint8Array(0), ids(q));
    G.setViewportInput(JSON.stringify({ op: "pan", dx: -3 }));
    const gq = JSON.parse(G.takeRegionRequests());
    assert(gq.length === 1, `one request in flight (${JSON.stringify(gq)})`);
    if (gq.length === 1) {
      const q = gq[0];
      const gr = JSON.stringify(q.ranges);
      const gmid = Math.floor((q.x0 + q.x1) / 2);
      const c1 = reg(q.x0, gmid, 3), c2 = reg(gmid, q.x1, 3);
      let sum = 0;
      for (const [c, wire] of [[c1, c1.length], [c2, c2.length]]) {
        const g = G.addRegionRecords("depth", gr, keyed(c), ids(q));
        assert(g.ok && g.parsedRecords === wire && g.ingestedRecords === 2 * wire,
          `a chunk of ${wire} wire records: parsedRecords ${g.parsedRecords}, ingestedRecords ${g.ingestedRecords} (2 sources)`);
        sum += g.parsedRecords;
      }
      const ga = G.answerRegion("depth", gr, ids(q));
      assert(ga.ok && ga.parsedRecords === 0, "the answer parses nothing");
      sum += ga.parsedRecords;
      assert(sum === c1.length + c2.length,
        `summed over the reply, parsedRecords is the wire count (${sum} === ${c1.length + c2.length})`);
      const gs = G.addRegionRecords("depth", gr, keyed(c1), ids(q));
      assert(gs.ok && gs.stale === true && gs.parsedRecords === 0, "a stale chunk reports 0 parsed");
      const gu = G.addRegionRecords("depth", gr, keyed(c1));
      assert(gu.ok && gu.parsedRecords === c1.length && gu.ingestedRecords === 2 * c1.length,
        "the form without ids reports the same");
    }
    G.dispose?.();
    G.delete?.();
  }

  // ENC-1786 — discover.start@1 (chart-fill SPEC D-s (iv)): a view loaded with
  // NO live data asks for its declared starting range, on the shipped module.
  console.log("\n[manifest] discover.start@1: a starting range asked before data (ENC-1786)");
  const S = new Module.DcEngineHost();
  assert(S.registerStreamSchema(JSON.stringify(keyedDepth)).ok, "keyed depth schema registers");
  const startView = {
    ...discView, id: "enc1786-start",
    discover: [{ type: "discover.start@1", source: "d",
      lo: (B0 + 100n * ST).toString(), hi: (B0 + 149n * ST + 1n).toString() }],
  };
  const sl = S.loadManifest(JSON.stringify(startView));
  assert(sl.ok, `a keyed view with discover.start@1 loads${sl.ok ? "" : ` — ${sl.error}`}`);
  const sq = JSON.parse(S.takeRegionRequests());
  assert(sq.length === 1 && sq[0].x0 === 100 && sq[0].x1 === 150 && sq[0].ranges?.length === 1 &&
    sq[0].ranges[0].key === "time" &&
    sq[0].ranges[0].lo.int64Value === (B0 + 100n * ST).toString() &&
    sq[0].ranges[0].hi.int64Value === (B0 + 149n * ST).toString(),
    `with no live data, ONE request for exactly steps 100..149 of time (${JSON.stringify(sq)})`);
  const sr = S.ingestRegionRanges(sq[0]?.stream ?? "", JSON.stringify(sq[0]?.ranges ?? []), new Uint8Array(0));
  assert(sr.ok && JSON.parse(S.takeRegionRequests()).length === 0,
    "answered empty, it is discovered-and-empty and nothing is asked again");
  const bad = S.loadManifest(JSON.stringify({ ...startView, discover: [{ type: "discover.start@1",
    source: "d", lo: (B0 + 200n * ST).toString(), hi: (B0 + 100n * ST).toString() }] }));
  assert(!bad.ok && /discover\.start@1/.test(bad.error) && /lo is greater than hi/.test(bad.error),
    `lo > hi is refused by name (${bad.error})`);
  S.dispose?.();
  S.delete?.();

  // ENC-1795 — play.frames@1 (chart-fill SPEC D-z), on the shipped module: the
  // time x price x side depth view plays ONE frame (time step) at a time,
  // follows the newest frame as data arrives, steps forward, scrubs back, and a
  // region reply that fills EARLIER frames is drawn when they are shown.
  console.log("\n[manifest] play.frames@1: play and scrub frames along time (ENC-1795)");
  assert(typeof A.setPlayInput === "function" && typeof A.playState === "function",
    "setPlayInput() and playState() present on the module");
  const P = new Module.DcEngineHost();
  assert(P.registerStreamSchema(JSON.stringify(keyedDepth)).ok, "keyed depth schema registers");
  const playView = {
    ...keyedView, id: "enc1795-play",
    scales: [{ id: "sx", type: "linear", domain: [100, 101], range: "width" }, keyedView.scales[1]],
    marks: [{ id: "m", type: "point", from: "d",
      encoding: { x: { scale: "sx", field: "price" }, y: { scale: "sy", field: "size" } } }],
    follow: { type: "follow.live@1" },
    play: { type: "play.frames@1", source: "d", key: "time" },
  };
  const pl = P.loadManifest(JSON.stringify(playView));
  assert(pl.ok, `a keyed view with play.frames@1 loads${pl.ok ? "" : ` — ${pl.error}`}`);
  // Frame n holds n - 99 prices (so its row count names it), size = n.
  const frameRows = (n, wm) => {
    const out = [];
    for (let i = 0; i < n - 99; i++) out.push([n, 100 + 0.01 * i, i % 2, n % 100, wm]);
    return out;
  };
  const ps = () => JSON.parse(P.playState());
  const drawnRows = () => manifestView(P).reduce((a, v) => a + v.g.vertexCount, 0);
  for (let n = 100; n < 105; n++) {
    assert(P.ingestFrame(keyedFrame(frameRows(n, 10))).ok, `live frame ${n}`);
    assert(ps().frame === n && drawnRows() === n - 99,
      `following: frame ${n} drawn as it arrives (${n - 99} points; got ${drawnRows()})`);
  }
  assert(P.setPlayInput(JSON.stringify({ op: "seek", frame: 100 })).ok && drawnRows() === 1,
    "seek to frame 100: 1 point");
  for (let n = 101; n < 105; n++) {
    assert(P.setPlayInput(JSON.stringify({ op: "step", by: 1 })).ok && ps().frame === n &&
      drawnRows() === n - 99, `play forward: step to frame ${n} (${n - 99} points)`);
  }
  assert(P.setPlayInput(JSON.stringify({ op: "seek", frame: 102 })).ok && drawnRows() === 3,
    "scrub back to frame 102: 3 points");
  const before = JSON.stringify(manifestView(P));
  const regionRecs = [[95, 100.5, 0, 3, 5], [95, 100.6, 1, 4, 5], [95, 100.7, 0, 5, 5], [96, 100.5, 0, 7, 5], [96, 100.6, 1, 8, 5]];
  const rr = P.ingestRegionRanges("depth", JSON.stringify([{ key: "time",
    lo: { int64Value: (B0 + 95n * ST).toString() }, hi: { int64Value: (B0 + 99n * ST).toString() } }]),
    keyed(regionRecs));
  assert(rr.ok, `a region reply fills earlier frames 95..99 (${rr.error || "ok"})`);
  assert(JSON.stringify(manifestView(P)) === before, "the shown frame 102 is untouched by it");
  assert(P.setPlayInput(JSON.stringify({ op: "seek", frame: 96 })).ok && drawnRows() === 2,
    "scrub to frame 96: the region's 2 points");
  const st = ps();
  assert(st.following === false && st.held[0] === 95 && st.held[1] === 104 &&
    st.value === (B0 + 96n * ST).toString(),
    `playState: held 95..104, frame 96 = base + 96 * step (${P.playState()})`);
  assert(P.setPlayInput(JSON.stringify({ op: "live" })).ok && ps().frame === 104 && drawnRows() === 5,
    "live: back to the newest frame, 104");
  const badSeek = P.setPlayInput(JSON.stringify({ op: "seek", frame: 1.5 }));
  assert(!badSeek.ok && /integer step count/.test(badSeek.error), `a fractional frame is refused (${badSeek.error})`);
  P.dispose?.();
  P.delete?.();
  console.log("\n[manifest] keyed per-key merge, continued (ENC-1784)");
  fr = B.ingestFrame(keyedFrame([[1, 100.5, 0, 11, 60], [2, 100.5, 0, 20, 10], [3, 100.5, 0, 30, 10], [4, 100.5, 0, 40, 50]]));
  assert(fr.ok, "B: the winners, in order, in one frame");
  const vA = manifestView(A);
  const vB = manifestView(B);
  assert(vA.length === 1 && vA[0].g.vertexCount === 6,
    `A draws 4 keys: 3 line2d segments, 6 vertices (got ${vA[0]?.g.vertexCount})`);
  assert(JSON.stringify(vA) === JSON.stringify(vB),
    "scrambled live + region ingest (lower watermarks later) === the winners in order: draw items, geometry, vertex bytes");
  for (const x of [A, B]) {
    x.dispose?.();
    x.delete?.();
  }
}

// ---------------------------------------------------------------------------
// 3e. follow.live@1 / follow.holdOnPan@1 + setViewportInput — ENC-1698
//     (manifest-view-plan SPEC D5, D10, §5 Q8). The ticket's acceptance, run
//     against the shipped module: a live-stream manifest without follow.* fails
//     naming follow.* (the schema says the stream is live, whichever of schema
//     and manifest arrives second); with follow.live@1 an appended bucket moves
//     the X window; with follow.holdOnPan@1 a pan freezes it and appends do not
//     move it until reset; a pan does not re-encode (render-store vertex bytes
//     and their version unchanged).
// ---------------------------------------------------------------------------
console.log("\n[manifest] follow.* + setViewportInput (ENC-1698)");
{
  const noFollow = barsView({ id: "bars", type: "stream", consume: "append", stream: "bars", fields: ["o", "h", "l", "c"] });
  delete noFollow.follow;
  const h1 = new Module.DcEngineHost();
  assert(h1.registerStreamSchema(JSON.stringify(ohlcBarsSchema)).ok, "live schema registers first");
  const l1 = h1.loadManifest(JSON.stringify(noFollow));
  assert(
    !l1.ok && /follow\.\*/.test(l1.error) && /follow\.live@1/.test(l1.error) && /follow\.holdOnPan@1/.test(l1.error),
    `a live-stream manifest without follow.* fails naming follow.* (${l1.error})`,
  );
  const h2 = new Module.DcEngineHost();
  assert(h2.loadManifest(JSON.stringify(noFollow)).ok, "the same manifest loads while no schema says the stream is live");
  const r2 = h2.registerStreamSchema(JSON.stringify(ohlcBarsSchema));
  assert(!r2.ok && /follow\.\*/.test(r2.error), `...and the live schema arriving second is refused naming follow.* (${r2.error})`);
  const r3 = h2.registerStreamSchema(JSON.stringify({ ...ohlcBarsSchema, live: false }));
  assert(r3.ok, "a non-live schema for it registers (follow.* is required only when live)");
  for (const h of [h1, h2]) {
    h.dispose?.();
    h.delete?.();
  }
}
for (const m of ["setViewportInput", "viewportState", "getRenderBufferBytes", "renderBufferVersion"]) {
  assert(typeof host[m] === "function", `${m}() present`);
}
assert(
  ["follow.live@1", "follow.holdOnPan@1"].every((k) => catalogueKeys.includes(k)),
  "the shipped catalogue lists follow.live@1 and follow.holdOnPan@1",
);
const MIN = 60000;
// The x scale's literal domain is 10 minutes wide: the window follow pins.
const followManifest = (policy) => {
  const m = structuredClone(candleManifest);
  m.id = `enc1698-${policy}`;
  m.scales[0] = { id: "xt", type: "time", domain: [t0, t0 + 10 * MIN], range: "width" };
  m.follow = { type: policy };
  return m;
};
const bars = (from, n) => {
  const c = { t: [], open: [], high: [], low: [], close: [] };
  for (let i = from; i < from + n; i++) {
    c.t.push(t0 + i * MIN);
    c.open.push(100 + i);
    c.high.push(102 + i);
    c.low.push(99 + i);
    c.close.push(101 + i);
  }
  return c;
};
const view = () => JSON.parse(host.viewportState());
// The candle mark's compiled vertex buffer, read from the RENDER store (what
// the renderer draws), with its content version.
const candleBuffer = () => {
  const d = JSON.parse(host.getSceneDocument(false));
  const item = Object.entries(d.drawItems ?? {}).find(([id, x]) => Number(id) >= MANIFEST_BASE && x.pipeline === "instancedCandle@1")?.[1];
  const geo = item && d.geometries[String(item.geometryId)];
  if (!geo) return { bytes: new Uint8Array(0), version: -1 };
  return { bytes: Uint8Array.from(host.getRenderBufferBytes(geo.vertexBufferId)), version: host.renderBufferVersion(geo.vertexBufferId) };
};
const candleBytes = () => candleBuffer().bytes;

// follow.live@1: appending a bucket moves the X window.
assert(host.loadManifest(JSON.stringify(followManifest("follow.live@1"))).ok, "load follow.live@1");
assert(host.ingestColumns("ohlc", bars(0, 21)).ok, "ingest 21 one-minute bars");
let vs = view();
assert(vs.active && vs.following && vs.x1 === t0 + 20 * MIN && vs.x0 === t0 + 10 * MIN, `live: the window is pinned to the newest bar (${vs.x0}..${vs.x1})`);
const liveX1 = vs.x1;
assert(host.ingestColumns("ohlc", bars(21, 1)).ok, "append one bar");
vs = view();
assert(vs.x1 === liveX1 + MIN && vs.x0 === t0 + 11 * MIN, `live: appending a bucket moves the X window by one bucket (x1 ${liveX1} -> ${vs.x1})`);

// A pan does not re-encode: buffer bytes unchanged, the transform moves.
const beforePanBuf = candleBuffer();
const beforePan = beforePanBuf.bytes;
const txBefore = JSON.parse(host.getSceneDocument(false)).transforms?.[String(MANIFEST_BASE + 0x00800000)]?.tx;
const pan = host.setViewportInput(JSON.stringify({ op: "pan", dx: -0.5 }));
vs = view();
assert(pan.ok && !vs.following && vs.x0 === t0 + 6 * MIN, `a pan moves the window to ${vs.x0}..${vs.x1} and stops following${pan.ok ? "" : ` — ${pan.error}`}`);
const afterPanBuf = candleBuffer();
const afterPan = afterPanBuf.bytes;
assert(
  beforePan.length > 0 && bytesEqual(beforePan, afterPan) && afterPanBuf.version === beforePanBuf.version,
  `a pan does not re-encode (candle buffer bytes unchanged, ${afterPan.length} B; version ${beforePanBuf.version} -> ${afterPanBuf.version})`,
);
const txAfter = JSON.parse(host.getSceneDocument(false)).transforms?.[String(MANIFEST_BASE + 0x00800000)]?.tx;
assert(txBefore !== undefined && txAfter !== txBefore, `...the fit transform's x offset moved (${txBefore} -> ${txAfter})`);
assert(host.ingestColumns("ohlc", bars(22, 1)).ok && view().following && view().x1 === t0 + 22 * MIN, "live: the next append re-pins to the newest bar");
assert(candleBuffer().version !== afterPanBuf.version, "(instrument) an append DOES re-encode: the render-buffer version moves");

// follow.holdOnPan@1: a pan freezes the window; appends do not move it until reset.
assert(host.loadManifest(JSON.stringify(followManifest("follow.holdOnPan@1"))).ok, "load follow.holdOnPan@1");
assert(host.ingestColumns("ohlc", bars(0, 22)).ok, "ingest 22 bars");
assert(host.setViewportInput(JSON.stringify({ op: "pan", dx: -0.5 })).ok, "pan -0.5");
const held = view();
assert(host.ingestColumns("ohlc", bars(22, 3)).ok, "append 3 more bars");
vs = view();
assert(!vs.following && vs.x0 === held.x0 && vs.x1 === held.x1, `holdOnPan: appends after a pan do not move the window (${vs.x0}..${vs.x1})`);
const beforeReset = candleBytes();
assert(host.setViewportInput(JSON.stringify({ op: "reset" })).ok, "reset");
vs = view();
assert(vs.following && vs.x1 === t0 + 24 * MIN, `holdOnPan: reset resumes following (x1 = newest bar ${vs.x1})`);
assert(bytesEqual(beforeReset, candleBytes()), "reset does not re-encode either");

// Clamped to discovered space; unknown input refused by name.
assert(host.setViewportInput(JSON.stringify({ op: "pan", dx: -100 })).ok && view().x0 === t0, "a pan past the oldest bar stops at discovered space");
const badOp = host.setViewportInput(JSON.stringify({ op: "spin" }));
assert(!badOp.ok && /spin/.test(badOp.error), `an unknown op is refused by name (${badOp.error})`);
const badParam = host.setViewportInput(JSON.stringify({ op: "pan", dx: 1, dy: 1 }));
assert(!badParam.ok && /dy/.test(badParam.error), `an unknown param is refused by name (${badParam.error})`);
const badFollow = host.loadManifest(JSON.stringify({ ...followManifest("follow.live@1"), follow: { type: "follow.drift@1" } }));
assert(!badFollow.ok && /follow\.drift/.test(badFollow.error), `an unknown follow unit is refused by name (${badFollow.error})`);
assert(bytesEqual(readBuffer(10), controlBytes10), "D7: control-path buffer 10 still unchanged");

// ---------------------------------------------------------------------------
// 3e'. discover.onEnter@1 / discover.bound@1 + takeRegionRequests / ingestRegion
//      — ENC-1718 (manifest-view-plan SPEC D10, §2.3). The ticket's acceptance
//      on the shipped module: panning inside discovered space queues no request
//      and leaves the render-store bytes unchanged; panning past the discovered
//      edge queues exactly one request for the uncovered interval, and
//      ingestRegion makes it render; follow.live@1 + discover.bound@1 shows
//      sliding-window behaviour (old space evicted, newest kept); a discover.*
//      param absent from the catalogue fails loadManifest naming it.
// ---------------------------------------------------------------------------
console.log("\n[manifest] discover.* + takeRegionRequests / ingestRegion (ENC-1718)");
{
  for (const m of ["takeRegionRequests", "ingestRegion"]) {
    assert(typeof host[m] === "function", `${m}() present on the module`);
  }
  assert(
    ["discover.onEnter@1", "discover.bound@1"].every((k) => catalogueKeys.includes(k)),
    "the shipped catalogue lists discover.onEnter@1 and discover.bound@1",
  );
  // A 50-bar literal X domain: the followed window is 50 bars wide.
  const discoverView = (discover) => {
    const v = barsView({ id: "bars", type: "stream", consume: "append", stream: "bars", fields: ["o", "h", "l", "c"] });
    v.id = "enc1718";
    v.scales[0] = { id: "sx", type: "linear", domain: [0, 50], range: "width" };
    v.discover = discover;
    return v;
  };
  const rows = (from, to) =>
    Array.from({ length: to - from }, (_, k) => {
      const i = from + k;
      const o = 100 + 5 * Math.sin(0.4 * i);
      const c = o + (i % 3 === 0 ? 1.5 : -1.2);
      return [i, o, Math.max(o, c) + 1, Math.min(o, c) - 1, c].map(Math.fround);
    });
  const records = (rs) => barFrame(1, rs).slice(13); // D9 records, no frame header
  const hosts = [];
  const mk = (discover) => {
    const h = new Module.DcEngineHost();
    hosts.push(h);
    assert(h.registerStreamSchema(JSON.stringify(ohlcBarsSchema)).ok, "schema registers");
    const l = h.loadManifest(JSON.stringify(discoverView(discover)));
    assert(l.ok, `loadManifest(${discover.map((d) => d.type).join(" + ")}) ok${l.ok ? "" : ` — ${l.error}`}`);
    return h;
  };
  const vbOf = (h) => manifestView(h)[0]?.g.vertexBufferId;
  const take = (h) => JSON.parse(h.takeRegionRequests());

  // Rediscovery.
  const d = mk([{ type: "discover.onEnter@1", source: "bars" }]);
  assert(d.ingestFrame(barFrame(1, rows(0, 100))).ok, "live bars 0..99 ingest");
  assert(take(d).length === 0, "no request: nothing before data, and the first frame's view is discovered");
  let vw = JSON.parse(d.viewportState());
  assert(vw.following && vw.x0 === 49 && vw.x1 === 99, `following the newest bar: [${vw.x0}, ${vw.x1}]`);
  const vb = vbOf(d);
  const before = Uint8Array.from(d.getRenderBufferBytes(vb));
  const ver = d.renderBufferVersion(vb);
  assert(d.setViewportInput(JSON.stringify({ op: "pan", dx: -0.4 })).ok, "pan dx -0.4, inside discovered space");
  assert(take(d).length === 0, "inside discovered space: takeRegionRequests() is empty");
  assert(
    before.length > 0 && bytesEqual(before, Uint8Array.from(d.getRenderBufferBytes(vb))) && d.renderBufferVersion(vb) === ver,
    `...and the render-store bytes are unchanged (${before.length} B, version ${ver})`,
  );
  assert(d.setViewportInput(JSON.stringify({ op: "pan", dx: -1.5 })).ok, "pan dx -1.5, past the discovered edge");
  vw = JSON.parse(d.viewportState());
  const q = take(d);
  assert(
    q.length === 1 && q[0].source === "bars" && q[0].stream === "bars" && q[0].x0 === -46 && q[0].x1 === 0,
    `exactly one request, for the uncovered bars [-46, 0) of the window [${vw.x0}, ${vw.x1}] (${JSON.stringify(q)})`,
  );
  assert(take(d).length === 0, "the request was taken: the queue is empty");
  const rr = d.ingestRegion(q[0].stream, q[0].x0, q[0].x1, records(rows(-46, 0)));
  assert(rr.ok && rr.ingestedRecords === 46, `ingestRegion(bars, -46, 0, 46 records) ok${rr.ok ? "" : ` — ${rr.error}`}`);
  const after = manifestView(d)[0];
  assert(after?.g.vertexCount === 146, `the region renders: 146 candle instances (got ${after?.g.vertexCount})`);
  const xs = new Float32Array(Uint8Array.from(after.bytes).buffer).filter((_, i) => i % 6 === 0);
  const t = after.t ?? { sx: 1, tx: 0 };
  // range "width" is [0, 1]: the window [-46, 4] shows bar -46 at 0 and bar 4 at 1.
  const shown0 = t.sx * xs[0] + t.tx;
  const shown50 = t.sx * xs[50] + t.tx;
  assert(
    Math.abs(shown0 - 0) < 1e-4 && Math.abs(shown50 - 1) < 1e-4,
    `...bar -46 is drawn at the window's left edge and bar 4 at its right (shown x ${shown0}, ${shown50})`,
  );
  const empty = d.ingestRegion("bars", -60, -46, new Uint8Array(0));
  assert(empty.ok && empty.ingestedRecords === 0, "an empty reply is accepted: discovered-and-empty");
  const notU8 = d.ingestRegion("bars", 0, 1, [1, 2, 3]);
  assert(!notU8.ok && /Uint8Array/.test(notU8.error), `non-Uint8Array records are refused (${notU8.error})`);

  // Sliding window: follow.live@1 + discover.bound@1 (+ onEnter), no window code.
  const s = mk([{ type: "discover.onEnter@1", source: "bars" }, { type: "discover.bound@1", source: "bars", extent: 100 }]);
  let evictions = 0, prevCount = 0, maxCount = 0, frameErrors = 0;
  for (let i = 0; i < 300; i++) {
    if (!s.ingestFrame(barFrame(1, rows(i, i + 1))).ok) frameErrors++;
    const n = manifestView(s)[0]?.g.vertexCount ?? 0;
    if (n < prevCount) evictions++;
    prevCount = n;
    maxCount = Math.max(maxCount, n);
  }
  assert(frameErrors === 0, `300 live bars, one per frame, ingest (${frameErrors} refused)`);
  const sv = manifestView(s)[0];
  vw = JSON.parse(s.viewportState());
  assert(sv.g.vertexCount >= 100 && sv.g.vertexCount <= 125 && maxCount <= 126,
    `sliding window: the newest ${sv.g.vertexCount} of 300 bars held (100..125; max ${maxCount})`);
  assert(vw.following && vw.x1 === 299 && vw.extent[1] === 299 && vw.extent[0] >= 175,
    `...the newest (299) kept, the oldest evicted: held [${vw.extent}], window [${vw.x0}, ${vw.x1}]`);
  assert(evictions >= 7 && evictions <= 9, `...evicting about once per 25 bars, not per bar (${evictions} evictions)`);
  const noOnEnter = new Module.DcEngineHost();
  hosts.push(noOnEnter);
  assert(noOnEnter.registerStreamSchema(JSON.stringify(ohlcBarsSchema)).ok, "schema registers");
  const nb = noOnEnter.loadManifest(JSON.stringify(discoverView([{ type: "discover.bound@1", source: "bars", extent: 100 }])));
  assert(!nb.ok && /discover\.onEnter@1/.test(nb.error), `discover.bound@1 without discover.onEnter@1 is refused naming it (${nb.error})`);

  // Refused by name.
  const bad = new Module.DcEngineHost();
  hosts.push(bad);
  const br = bad.loadManifest(JSON.stringify(discoverView([{ type: "discover.bound@1", source: "bars", extnt: 5 }])));
  assert(!br.ok && /extnt/.test(br.error), `a discover.* param absent from the catalogue fails loadManifest naming it (${br.error})`);
  const bw = bad.loadManifest(JSON.stringify(discoverView([{ type: "discover.window@1", source: "bars" }])));
  assert(!bw.ok && /discover\.window@1/.test(bw.error), `there is no window unit (${bw.error})`);
  for (const h of hosts) {
    h.dispose?.();
    h.delete?.();
  }
}

// ---------------------------------------------------------------------------
// 3f. axis.x@1 / axis.y@1 — ENC-1696 (manifest-view-plan SPEC D6, D3), the
//     ticket's acceptance against THIS module: with axis.y@1, lineAA@1 tick and
//     textSDF@1 label draw items lie inside the left gutter and the plot box is
//     inset by it; without it, zero axis draw items and plot box == pane.
//     render(w, h) records the surface size before it needs WebGPU (ENC-1696),
//     so the layout resolves here even though the render itself returns -2.
// ---------------------------------------------------------------------------
console.log("\n[manifest] axis.x@1 / axis.y@1 (ENC-1696)");
const keys1696 = JSON.parse(liveCatalogue).instructions.map((u) => u.key);
assert(keys1696.includes("axis.x@1") && keys1696.includes("axis.y@1"), "the shipped catalogue lists axis.x@1 and axis.y@1");
for (const m of ["setPixelRatio", "guideWarnings", "getRenderBufferBytes"]) assert(typeof host[m] === "function", `${m}() present on the module`);
const fontBytes = readFileSync(resolve(here, "../../../third_party/test_font.ttf"));
assert(host.loadFont(new Uint8Array(fontBytes)) === true, "loadFont(test_font.ttf)");
const AW = 800, AH = 600;
const GUIDE_BASE = MANIFEST_BASE + 0x00400000;
const axisManifest = structuredClone(candleManifest);
axisManifest.id = "enc1696-axes";
axisManifest.layout = { type: "pane" };
axisManifest.axes = [{ type: "y", scale: "yp", title: "Price" }];
const noAxisManifest = structuredClone(axisManifest);
delete noAxisManifest.axes;
const badAxis = host.loadManifest(JSON.stringify({ ...axisManifest, layout: undefined }));
assert(!badAxis.ok && /layout\.pane@1/.test(badAxis.error), `an axis without layout.pane@1 is refused naming it (${badAxis.error})`);

async function axisView(manifest) {
  const ok = host.loadManifest(JSON.stringify(manifest));
  assert(ok.ok, `loadManifest(${manifest.id}${manifest.axes ? " + axes" : ""}) ok${ok.ok ? "" : ` — ${ok.error}`}`);
  await host.render(AW, AH); // records the surface size (resolves -2: no WebGPU in node; ASYNCIFY makes it a promise)
  const ing = host.ingestColumns("ohlc", { t: cols.t, open: cols.open, high: cols.high, low: cols.low, close: cols.close });
  assert(ing.ok, `ingest ok${ing.ok ? "" : ` — ${ing.error}`}`);
  const doc = JSON.parse(host.getSceneDocument(false));
  const guides = Object.entries(doc.drawItems ?? {})
    .filter(([id]) => Number(id) >= GUIDE_BASE && Number(id) < MANIFEST_BASE + 0x00800000)
    .map(([, d]) => {
      const geo = doc.geometries[String(d.geometryId)];
      // The RENDER store's bytes: compiled output never enters the ingest store
      // getBufferBytes reads (ENC-1696 getRenderBufferBytes).
      // ENC-1698's export is a live heap view: copy it before the next call.
      const bytes = Uint8Array.from(host.getRenderBufferBytes(geo?.vertexBufferId));
      return { pipeline: d.pipeline, count: geo?.vertexCount, f: new Float32Array(bytes.buffer) };
    });
  return { doc, guides, pane: doc.panes?.[String(MANIFEST_BASE + 1)]?.region };
}
const inside = (f, stride, r) => {
  for (let i = 0; i + 3 < f.length; i += stride) {
    for (const [x, y] of [[f[i], f[i + 1]], [f[i + 2], f[i + 3]]]) {
      if (x < r.xMin - 1e-5 || x > r.xMax + 1e-5 || y < r.yMin - 1e-5 || y > r.yMax + 1e-5) return `(${x}, ${y})`;
    }
  }
  return "";
};

const withAxis = await axisView(axisManifest);
const gutterW = (64 * 2) / AW; // 64 layout px at pixel ratio 1
const titleH = ((Math.ceil(11 * 1.3) + 3) * 2) / AH; // the y title's top band
assert(
  withAxis.pane && Math.abs(withAxis.pane.clipXMin - (-1 + gutterW)) < 1e-6 && withAxis.pane.clipXMax === 1 &&
    withAxis.pane.clipYMin === -1 && Math.abs(withAxis.pane.clipYMax - (1 - titleH)) < 1e-6,
  `axis.y@1: the plot box (data pane region) is inset by the 64px left gutter + the title band (${JSON.stringify(withAxis.pane)})`,
);
const leftGutter = { xMin: -1, xMax: -1 + gutterW, yMin: -1, yMax: 1 };
const axLines = withAxis.guides.find((g) => g.pipeline === "lineAA@1");
const axText = withAxis.guides.filter((g) => g.pipeline === "textSDF@1");
assert(axLines && axLines.count >= 3 && axLines.f.length === axLines.count * 4, `axis.y@1: a lineAA@1 spine + tick item (${axLines?.count} segments)`);
assert(axText.length === 1 && axText[0].count >= 2, `axis.y@1: a textSDF@1 label item (${axText[0]?.count} glyphs)`);
// Non-vacuous: the bytes checked below are the ones the renderer draws.
assert(axText[0]?.f.length === axText[0]?.count * 8, `axis.y@1: the label item's render bytes are ${axText[0]?.count} glyph8 quads (${axText[0]?.f.length} floats)`);
const lineOut = axLines ? inside(axLines.f, 4, leftGutter) : "missing";
assert(lineOut === "", `axis.y@1: every tick/spine segment is inside the left gutter ${lineOut}`);
// Labels are in the left gutter; the title's glyphs are in its top band.
let labelOut = "", titleGlyphs = 0;
const plotTop = 1 - titleH;
for (let i = 0; axText[0] && i + 7 < axText[0].f.length; i += 8) {
  const q = axText[0].f.subarray(i, i + 4);
  if (q[1] >= plotTop - 1e-6) { titleGlyphs++; continue; }
  const o = inside(q, 4, leftGutter);
  if (o) labelOut = o;
}
assert(labelOut === "", `axis.y@1: every tick-label glyph is inside the left gutter ${labelOut}`);
assert(titleGlyphs === "Price".length, `axis.y@1: the title's ${titleGlyphs} glyphs sit in the top gutter`);
// Not vacuous via the title: the TICK labels themselves are drawn, several of
// them (the candle manifest's y range is "height" = [1, 0], the inverted case).
const tickGlyphs = (axText[0]?.count ?? 0) - titleGlyphs;
assert(tickGlyphs >= 4, `axis.y@1: ${tickGlyphs} tick-label glyphs drawn on an inverted ("height") range`);
assert(host.guideWarnings() === "[]", `axis.y@1: no guide warnings (${host.guideWarnings()})`);

const noAxis = await axisView(noAxisManifest);
assert(noAxis.guides.length === 0, `without axis.y@1: zero axis draw items (got ${noAxis.guides.length})`);
assert(
  noAxis.pane && noAxis.pane.clipXMin === -1 && noAxis.pane.clipXMax === 1 && noAxis.pane.clipYMin === -1 && noAxis.pane.clipYMax === 1,
  `without axis.y@1: plot box == pane (${JSON.stringify(noAxis.pane)})`,
);
assert(!noAxis.doc.panes?.[String(MANIFEST_BASE + 4)], "without axis.y@1: no guide pane");

// ENC-1811: axis.y@1's `titleInset` keeps the title N layout px off the canvas
// edge and leaves the plot box (data pane region) exactly as it was.
const yUnit1811 = JSON.parse(liveCatalogue).instructions.find((u) => u.key === "axis.y@1");
assert(yUnit1811?.params?.some((p) => p.name === "titleInset"), "the shipped catalogue lists axis.y@1's titleInset");
const titleInkLeft = (v) => {
  // The title glyphs are the ones in the top band; return their leftmost x.
  let lo = Infinity;
  const t = v.guides.find((g) => g.pipeline === "textSDF@1");
  for (let i = 0; t && i + 7 < t.f.length; i += 8) if (t.f[i + 1] >= plotTop - 1e-6) lo = Math.min(lo, t.f[i]);
  return lo;
};
const inset1811 = structuredClone(axisManifest);
inset1811.id = "enc1811-title-inset";
inset1811.axes = [{ type: "y", scale: "yp", title: "Price", titleInset: 40 }];
const inset = await axisView(inset1811);
assert(JSON.stringify(inset.pane) === JSON.stringify(withAxis.pane), `titleInset 40: the plot box is unchanged (${JSON.stringify(inset.pane)})`);
const insetPx = ((titleInkLeft(inset) + 1) * AW) / 2, basePx = ((titleInkLeft(withAxis) + 1) * AW) / 2;
assert(insetPx >= 40 - 3 && insetPx - basePx > 36.9 && insetPx - basePx < 37.1,
  `titleInset 40: the title's quads start ${insetPx.toFixed(2)} px from the canvas edge (default ${basePx.toFixed(2)} px; moved by 37)`);

// High-DPI: at pixel ratio 2 the same 64 layout px are 128 device px.
const pr = host.setPixelRatio(2);
assert(pr.ok, `setPixelRatio(2) ok${pr.ok ? "" : ` — ${pr.error}`}`);
const hidpi = await axisView(axisManifest);
assert(hidpi.pane && Math.abs(hidpi.pane.clipXMin - (-1 + 2 * gutterW)) < 1e-6, `pixel ratio 2: the gutter is 128 device px (${hidpi.pane?.clipXMin})`);
assert(!host.setPixelRatio(0).ok, "setPixelRatio(0) refused");
host.setPixelRatio(1);
host.loadManifest(JSON.stringify(candleManifest)); // leave the v0 view for what follows

// ---------------------------------------------------------------------------
// 3g. scale.time@1 over a stream's ordinal x — ENC-1748 (manifest-view-plan
//     SPEC D4, D9, D10). The ticket's acceptance on THIS module: loaded after a
//     schema with a timeBasis, source.stream@1 + scale.time@1 on x ingests
//     frames (none dropped, draw items > 0); the x axis's tick segments sit at
//     wall-clock times — each at bar (T - baseMs) / periodMs with T on a clock
//     grid and NOT on a round bar number (the basis starts at 00:03), and the
//     01:15 tick is pinned at bar 72; with no timeBasis it fails by name.
// ---------------------------------------------------------------------------
console.log("\n[manifest] scale.time@1 over a stream's ordinal x (ENC-1748)");
{
  const baseMs = 1764460800000 + 3 * 60000; // 2025-11-30 00:03 UTC
  const periodMs = 60000;
  const timeSchema = (withBasis) => {
    const s = structuredClone(ohlcBarsSchema);
    if (withBasis) s.timeBasis = { baseMs: String(baseMs), periodMs: String(periodMs), epochKnown: true };
    else delete s.timeBasis;
    return JSON.stringify(s);
  };
  const timeView = {
    version: "dc-manifest/1",
    id: "enc1748-stream-time",
    data: { sources: [{ id: "bars", type: "stream", stream: "bars", fields: ["o", "h", "l", "c"], consume: "latestPerBucket" }] },
    layout: { type: "pane" },
    scales: [
      { id: "xt", type: "time", domain: [0, 60], range: [-1, 1] },
      { id: "sy", type: "linear", range: "height" },
    ],
    marks: [{
      id: "candles", type: "candle", from: "bars", pipeline: "instancedCandle@1",
      encoding: {
        x: { scale: "xt", field: "x" },
        yOpen: { scale: "sy", field: "o" }, yClose: { scale: "sy", field: "c" },
        yHigh: { scale: "sy", field: "h" }, yLow: { scale: "sy", field: "l" },
        width: { value: 0.004 },
      },
    }],
    fit: [{ type: "fit.visibleX@1", scale: "sy" }],
    follow: { type: "follow.live@1" },
    axes: [{ type: "x", scale: "xt" }],
  };
  const rows = (from, to) =>
    Array.from({ length: to - from }, (_, k) => {
      const i = from + k;
      const o = 100 + 20 * Math.sin(0.13 * i);
      const c = o + (i % 2 ? 1.5 : -1.25);
      return [i, o, Math.max(o, c) + 1, Math.min(o, c) - 1, c].map(Math.fround);
    });
  const hosts = [];
  const mk = () => {
    const h = new Module.DcEngineHost();
    hosts.push(h);
    assert(h.loadFont(new Uint8Array(fontBytes)) === true, "loadFont(test_font.ttf)");
    return h;
  };

  // Acceptance 1: loaded after a schema WITH a timeBasis, frames ingest.
  const h = mk();
  assert(h.registerStreamSchema(timeSchema(true)).ok, "a schema with a timeBasis (base 00:03, 1 min) registers");
  const l = h.loadManifest(JSON.stringify(timeView));
  assert(l.ok, `source.stream@1 + scale.time@1 on x loads${l.ok ? "" : ` — ${l.error}`}`);
  await h.render(AW, AH); // records the surface size (no WebGPU in node)
  const fr = h.ingestFrame(barFrame(1, rows(0, 120)));
  assert(
    fr.ok && fr.ingestedRecords === 120 && fr.droppedFrames === 0 && fr.droppedUnboundFrames === 0,
    `120 bars ingest, nothing dropped (${JSON.stringify(fr)})`,
  );
  const items = manifestView(h).filter(({ id }) => Number(id) < GUIDE_BASE);
  assert(items.length > 0 && items[0].g.vertexCount === 120, `draw items > 0: ${items.length} candle item of ${items[0]?.g.vertexCount} instances`);
  assert(h.guideWarnings() === "[]", `no guide warnings (${h.guideWarnings()})`);

  // Acceptance 2: the tick values are wall-clock times from baseMs / periodMs.
  const vs = JSON.parse(h.viewportState());
  assert(vs.time && vs.time.t0 === baseMs + vs.x0 * periodMs && vs.time.t1 === baseMs + vs.x1 * periodMs,
    `viewportState's time window is baseMs + x * periodMs (${JSON.stringify(vs.time)} for bars [${vs.x0}, ${vs.x1}])`);
  const doc = JSON.parse(h.getSceneDocument(false));
  const plot = doc.panes?.[String(MANIFEST_BASE + 1)]?.region;
  const lineItem = Object.entries(doc.drawItems ?? {}).find(([id, d]) => Number(id) >= GUIDE_BASE && d.pipeline === "lineAA@1")?.[1];
  const seg = lineItem && new Float32Array(Uint8Array.from(h.getRenderBufferBytes(doc.geometries[String(lineItem.geometryId)].vertexBufferId)).buffer);
  // Vertical segments are the x ticks (the spine is horizontal). Each clip x
  // back through the plot box and the view window [x0, x1] gives its bar.
  const tickBars = [];
  for (let i = 0; seg && i + 3 < seg.length; i += 4) {
    if (seg[i] !== seg[i + 2]) continue;
    const u = (seg[i] - plot.clipXMin) / (plot.clipXMax - plot.clipXMin);
    tickBars.push(vs.x0 + u * (vs.x1 - vs.x0));
  }
  const tickMs = tickBars.map((b) => baseMs + b * periodMs);
  const step = tickMs.length >= 2 ? Math.round((tickMs[1] - tickMs[0]) / 60000) * 60000 : 0;
  const offClock = tickMs.map((t) => Math.abs(t - Math.round(t / step) * step)).reduce((a, b) => Math.max(a, b), 0);
  assert(tickMs.length >= 3 && step > 0 && offClock < 1000,
    `${tickMs.length} x ticks, each on the ${step / 60000}-minute CLOCK grid (worst ${offClock.toFixed(1)} ms off): ${tickMs.map((t) => new Date(Math.round(t)).toISOString().slice(11, 16)).join(" ")}`);
  const stepBars = step / periodMs;
  const onBarGrid = tickBars.filter((b) => Math.abs(b - Math.round(b / stepBars) * stepBars) < 0.05).length;
  assert(onBarGrid === 0, `...and none on a round bar number (bars ${tickBars.map((b) => b.toFixed(2)).join(", ")})`);
  const t0115 = Date.UTC(2025, 10, 30, 1, 15);
  assert((t0115 - baseMs) / periodMs === 72 && tickBars.some((b) => Math.abs(b - 72) < 0.01),
    "pinned: the 01:15 UTC tick is at bar 72 = (01:15 - 00:03) / 1 min");

  // Acceptance 3: no timeBasis fails by name, in either order.
  const n1 = mk();
  assert(n1.registerStreamSchema(timeSchema(false)).ok, "a schema WITHOUT a timeBasis registers on its own");
  const nl = n1.loadManifest(JSON.stringify(timeView));
  assert(!nl.ok && /no timeBasis/.test(nl.error) && /scale 'xt'/.test(nl.error), `...then the manifest fails to load by name (${nl.error})`);
  const n2 = mk();
  assert(n2.loadManifest(JSON.stringify(timeView)).ok, "the manifest alone loads");
  const nr = n2.registerStreamSchema(timeSchema(false));
  assert(!nr.ok && /no timeBasis/.test(nr.error) && /scale 'xt'/.test(nr.error), `...then the schema without a timeBasis is refused by name (${nr.error})`);
  for (const x of hosts) {
    x.dispose?.();
    x.delete?.();
  }
}

// ---------------------------------------------------------------------------
// 3g2. scale.time@1 over a KEYED stream's event-time key — ENC-1805 (chart-fill
//      SPEC D-m, D-h). A keyed schema has no timeBasis; the key's declared
//      encoding is its clock (int64 ns of event time). COMPACT: the column is
//      the step count n, t = base + n * step — every x tick segment sits at
//      n = (T - base) / step with T on the clock grid and not on a round n
//      (base 00:03), the 01:15 tick pinned at n = 72. FULL: the column holds
//      whole grid steps from the first value seen (ENC-1838) — ticks on the
//      clock grid, the window exact; and krn's shape (FULL, no compact form)
//      puts 120 one-minute bars on 120 distinct candle positions. A key that
//      is not the event-time key is refused by name.
// ---------------------------------------------------------------------------
console.log("\n[manifest] scale.time@1 over a keyed event-time key (ENC-1805)");
{
  const baseMs = 1764460800000 + 3 * 60000; // 2025-11-30 00:03 UTC
  const baseNs = BigInt(baseMs) * 1000000n;
  const keyedBars = ({ wire, stepNs, eventTime = true, live = true }) => JSON.stringify({
    name: "kbars", kind: "ohlc-bars", bufferId: 11, live,
    fields: ["o", "h", "l", "c"].map((name) => ({ name, dtype: "STREAM_FIELD_DTYPE_FLOAT32" })),
    recordLayout: "STREAM_RECORD_LAYOUT_KEYED",
    keys: [{
      name: "time", dtype: "STREAM_KEY_DTYPE_INT64", kind: "STREAM_KEY_KIND_ORDERED",
      ...(eventTime ? { eventTime: true } : {}), grid: { int64Value: String(stepNs) },
      encoding: {
        ...(wire === "compact" ? { form: "STREAM_KEY_ENCODING_FORM_COMPACT" } : {}),
        compact: { base: { int64Value: String(baseNs) }, step: { int64Value: String(stepNs) },
          countDtype: "STREAM_KEY_COUNT_DTYPE_INT32" },
      },
    }],
  });
  const kView = (xScale, follow) => ({
    version: "dc-manifest/1", id: "enc1805-keyed-time",
    data: { sources: [{ id: "bars", type: "stream", stream: "kbars", keys: ["time"],
      fields: ["o", "h", "l", "c"], consume: "latestPerBucket" }] },
    layout: { type: "pane" },
    scales: [xScale, { id: "sy", type: "linear", range: "height" }],
    marks: [{
      id: "candles", type: "candle", from: "bars", pipeline: "instancedCandle@1",
      encoding: {
        x: { scale: "xt", field: "time" },
        yOpen: { scale: "sy", field: "o" }, yClose: { scale: "sy", field: "c" },
        yHigh: { scale: "sy", field: "h" }, yLow: { scale: "sy", field: "l" },
        width: { value: 0.004 },
      },
    }],
    fit: [{ type: "fit.visibleX@1", scale: "sy" }],
    ...(follow ? { follow: { type: "follow.live@1" } } : {}),
    axes: [{ type: "x", scale: "xt" }],
  });
  // Records [key][o h l c][watermark]: key int32 n (compact) or int64 ns (full).
  const kFrame = (wire, from, to, stepNs) => {
    const kb = wire === "compact" ? 4 : 8, stride = kb + 16 + 8;
    const out = new Uint8Array(13 + (to - from) * stride);
    const dv = new DataView(out.buffer);
    dv.setUint8(0, 1);
    dv.setUint32(1, 11, true);
    dv.setUint32(9, (to - from) * stride, true);
    for (let i = from; i < to; ++i) {
      let o = 13 + (i - from) * stride;
      if (wire === "compact") dv.setInt32(o, i, true);
      else dv.setBigInt64(o, baseNs + BigInt(i) * BigInt(stepNs), true);
      o += kb;
      const op = 100 + 20 * Math.sin(0.13 * i), cl = op + (i % 2 ? 1.5 : -1.25);
      for (const v of [op, Math.max(op, cl) + 1, Math.min(op, cl) - 1, cl]) { dv.setFloat32(o, v, true); o += 4; }
      dv.setBigInt64(o, 1n, true);
    }
    return out;
  };
  // The x tick segments the module drew, as values of the scale's column.
  const tickValues = (h) => {
    const vs = JSON.parse(h.viewportState());
    const doc = JSON.parse(h.getSceneDocument(false));
    const plot = doc.panes?.[String(MANIFEST_BASE + 1)]?.region;
    const lineItem = Object.entries(doc.drawItems ?? {}).find(([id, d]) => Number(id) >= GUIDE_BASE && d.pipeline === "lineAA@1")?.[1];
    const seg = lineItem && new Float32Array(Uint8Array.from(h.getRenderBufferBytes(doc.geometries[String(lineItem.geometryId)].vertexBufferId)).buffer);
    const out = [], ms = [];
    for (let i = 0; seg && i + 3 < seg.length; i += 4) {
      if (seg[i] !== seg[i + 2]) continue;
      const u = (seg[i] - plot.clipXMin) / (plot.clipXMax - plot.clipXMin);
      out.push(vs.x0 + u * (vs.x1 - vs.x0));
      // Through the clock window (17 digits); x0/x1 print 9, ~5 s at ns scale.
      if (vs.time) ms.push(vs.time.t0 + u * (vs.time.t1 - vs.time.t0));
    }
    return { vs, out, ms };
  };
  const hosts = [];
  const mk = (schemaJson, view) => {
    const h = new Module.DcEngineHost();
    hosts.push(h);
    assert(h.loadFont(new Uint8Array(fontBytes)) === true, "loadFont(test_font.ttf)");
    const r = h.registerStreamSchema(schemaJson);
    assert(r.ok, `keyed bars schema registers${r.ok ? "" : ` — ${r.error}`}`);
    const l = h.loadManifest(JSON.stringify(view));
    assert(l.ok, `scale.time@1 on keyed key 'time' loads${l.ok ? "" : ` — ${l.error}`}`);
    return h;
  };
  const hhmm = (t) => new Date(Math.round(t)).toISOString().slice(11, 16);

  // COMPACT: base 00:03, 1-minute steps; a 60-step window following live.
  {
    const stepNs = 60000n * 1000000n;
    const h = mk(keyedBars({ wire: "compact", stepNs }), kView({ id: "xt", type: "time", domain: [0, 60], range: [-1, 1] }, true));
    await h.render(AW, AH);
    const fr = h.ingestFrame(kFrame("compact", 0, 120, stepNs));
    assert(fr.ok && fr.ingestedRecords === 120 && fr.droppedFrames === 0, `compact: 120 keyed bars ingest (${JSON.stringify(fr)})`);
    assert(h.guideWarnings() === "[]", `compact: no guide warnings (${h.guideWarnings()})`);
    const { vs, out: ns } = tickValues(h);
    assert(vs.time && vs.time.t0 === baseMs + vs.x0 * 60000 && vs.time.t1 === baseMs + vs.x1 * 60000,
      `compact: viewportState's time window is base + n * step (${JSON.stringify(vs.time)} for n [${vs.x0}, ${vs.x1}])`);
    const tMs = ns.map((n) => baseMs + n * 60000);
    const step = tMs.length >= 2 ? Math.round((tMs[1] - tMs[0]) / 60000) * 60000 : 0;
    const off = tMs.map((t) => Math.abs(t - Math.round(t / step) * step)).reduce((a, b) => Math.max(a, b), 0);
    assert(tMs.length >= 3 && step > 0 && off < 1000,
      `compact: ${tMs.length} x ticks on the ${step / 60000}-minute CLOCK grid (worst ${off.toFixed(1)} ms off): ${tMs.map(hhmm).join(" ")}`);
    const stepN = step / 60000;
    assert(ns.filter((n) => Math.abs(n - Math.round(n / stepN) * stepN) < 0.05).length === 0,
      `compact: ...and none on a round step count (n ${ns.map((n) => n.toFixed(2)).join(", ")})`);
    assert(ns.some((n) => Math.abs(n - 72) < 0.01), "compact: pinned — the 01:15 UTC tick is at n = 72 = (01:15 - 00:03) / 1 min");
  }

  // FULL: the key travels as int64 ns; 10-minute bars, auto-domain, not live.
  {
    const stepNs = 10n * 60000n * 1000000n;
    const h = mk(keyedBars({ wire: "full", stepNs, live: false }),
      kView({ id: "xt", type: "time", domainFrom: { data: "bars", field: "time" }, range: [-1, 1] }, false));
    await h.render(AW, AH);
    const fr = h.ingestFrame(kFrame("full", 0, 114, stepNs));
    assert(fr.ok && fr.ingestedRecords === 114, `full: 114 keyed bars ingest (${JSON.stringify(fr)})`);
    assert(h.guideWarnings() === "[]", `full: no guide warnings (${h.guideWarnings()})`);
    const { vs, ms: tMs } = tickValues(h);
    assert(vs.time && vs.time.t0 === baseMs,
      `full: viewportState's time window starts exactly at the first bar (t0 ${vs.time?.t0}, first bar ${baseMs}; ENC-1838 — was up to 68.7 s off, DC-L-1784 (1))`);
    const step = tMs.length >= 2 ? Math.round((tMs[1] - tMs[0]) / 60000) * 60000 : 0;
    // The tick positions come back through f32 clip coordinates over a ~19 h
    // window: well under a second of read-back precision, far below the step.
    const off = tMs.map((t) => Math.abs(t - Math.round(t / step) * step)).reduce((a, b) => Math.max(a, b), 0);
    assert(tMs.length >= 3 && step >= 3600000 && off < 1000,
      `full: ${tMs.length} x ticks on the ${step / 60000}-minute CLOCK grid (worst ${off.toFixed(0)} ms off): ${tMs.map(hhmm).join(" ")}`);
    assert(tMs.every((t) => t >= baseMs - 70000 && t <= baseMs + 114 * 600000), "full: every tick is inside the bars' clock span 00:03..19:03");
  }

  // ENC-1838 — krn's shape (ENC-1836): the key FULL int64 ns, grid 60 s, NO
  // compact form offered. 120 one-minute bars at 2026 epoch ns must land on 120
  // distinct, evenly spaced candle positions (the f32-narrowed ns column put
  // them on 53), and the clock must give each bar its exact minute.
  {
    const t0Ms = 1796047380000; // 2026-11-30 14:03 UTC
    const t0Ns = BigInt(t0Ms) * 1000000n, minNs = 60000000000n;
    const schema = JSON.parse(keyedBars({ wire: "full", stepNs: minNs, live: false }));
    delete schema.keys[0].encoding.compact;
    const h = mk(JSON.stringify(schema),
      kView({ id: "xt", type: "time", domainFrom: { data: "bars", field: "time" }, range: [-1, 1] }, false));
    await h.render(AW, AH);
    const f = kFrame("full", 0, 120, minNs);
    const dv = new DataView(f.buffer);
    for (let i = 0; i < 120; ++i) dv.setBigInt64(13 + i * 32, t0Ns + BigInt(i) * minNs, true);
    const fr = h.ingestFrame(f);
    assert(fr.ok && fr.ingestedRecords === 120, `ENC-1838: 120 one-minute bars at 2026 epoch ns ingest (${JSON.stringify(fr)})`);
    const doc = JSON.parse(h.getSceneDocument(false));
    const candle = Object.values(doc.drawItems ?? {}).find((d) => d.pipeline === "instancedCandle@1");
    const inst = candle && new Float32Array(Uint8Array.from(h.getRenderBufferBytes(doc.geometries[String(candle.geometryId)].vertexBufferId)).buffer);
    const xs = [];
    let hw = 0;
    for (let i = 0; inst && i + 5 < inst.length; i += 6) { xs.push(inst[i]); hw = inst[i + 5]; }
    const sorted = [...xs].sort((a, b) => a - b);
    const gaps = sorted.slice(1).map((x, i) => x - sorted[i]);
    const lo = Math.min(...gaps), hi = Math.max(...gaps);
    assert(xs.length === 120 && new Set(xs).size === 120,
      `ENC-1838: 120 distinct candle positions (${new Set(xs).size} of ${xs.length}; 53 before)`);
    assert(hi - lo <= 1e-5 * hi && lo > 2 * hw,
      `ENC-1838: evenly spaced and not overlapping (gap ${lo}..${hi}, candle width ${2 * hw})`);
    const vs = JSON.parse(h.viewportState());
    assert(vs.time && vs.time.t0 === t0Ms && vs.time.t1 === t0Ms + 119 * 60000,
      `ENC-1838: the time window is exactly the first..last bar (${JSON.stringify(vs.time)})`);
  }

  // ENC-1895 — the same krn shape (FULL, grid 60 s, no compact form), and the
  // VIEW declares the compact base: keyForm {time: {form: compact, base}}. The
  // column holds exact steps from that base, the clock is base + n * grid, and
  // panning back asks for history in ns, answered with FULL records.
  {
    const baseMs = 1795996800000; // 2026-11-30 00:00 UTC, the declared base
    const baseNsD = BigInt(baseMs) * 1000000n, minNs = 60000000000n;
    const schema = JSON.parse(keyedBars({ wire: "full", stepNs: minNs, live: true }));
    delete schema.keys[0].encoding.compact;
    const view = kView({ id: "xt", type: "time", domain: [840, 960], range: [-1, 1] }, true);
    view.id = "enc1895-declared-base";
    view.data.sources[0].keyForm = { time: { form: "compact", base: String(baseNsD) } };
    view.discover = [{ type: "discover.onEnter@1", source: "bars" }];
    const h = mk(JSON.stringify(schema), view);
    await h.render(AW, AH);
    // 120 one-minute bars from 14:00 (step 840), FULL int64 ns on the wire.
    const f = kFrame("full", 0, 120, minNs);
    const dv = new DataView(f.buffer);
    for (let i = 0; i < 120; ++i) dv.setBigInt64(13 + i * 32, baseNsD + BigInt(840 + i) * minNs, true);
    const fr = h.ingestFrame(f);
    assert(fr.ok && fr.ingestedRecords === 120, `ENC-1895: 120 one-minute bars ingest under a declared base (${JSON.stringify(fr).slice(0, 200)})`);
    const doc = JSON.parse(h.getSceneDocument(false));
    const candle = Object.values(doc.drawItems ?? {}).find((d) => d.pipeline === "instancedCandle@1");
    const inst = candle && new Float32Array(Uint8Array.from(h.getRenderBufferBytes(doc.geometries[String(candle.geometryId)].vertexBufferId)).buffer);
    const xs = [];
    for (let i = 0; inst && i + 5 < inst.length; i += 6) xs.push(inst[i]);
    assert(xs.length === 120 && new Set(xs).size === 120, `ENC-1895: 120 distinct candle positions (${new Set(xs).size} of ${xs.length})`);
    const vs = JSON.parse(h.viewportState());
    assert(vs.time && vs.time.t0 === baseMs + vs.x0 * 60000,
      `ENC-1895: the clock is the declared base + n * grid (${JSON.stringify(vs.time)} for n [${vs.x0}, ${vs.x1}])`);
    for (const q of JSON.parse(h.takeRegionRequests()))  // the follow window's first look
      h.ingestRegionRanges(q.stream, JSON.stringify(q.ranges), new Uint8Array(0));
    h.setViewportInput(JSON.stringify({ op: "pan", dx: -1 }));
    const reqs = JSON.parse(h.takeRegionRequests());
    const r = reqs[0];
    const lo = r && BigInt(r.ranges?.[0]?.lo?.int64Value ?? -1), hi = r && BigInt(r.ranges?.[0]?.hi?.int64Value ?? -1);
    assert(reqs.length === 1 && r.ranges.length === 1 && r.ranges[0].key === "time" &&
        lo === baseNsD + BigInt(r.x0) * minNs && hi === baseNsD + BigInt(r.x1 - 1) * minNs && r.x1 <= 840,
      `ENC-1895: panning back asks for history in ns, base + n * grid (${JSON.stringify(reqs)})`);
    if (r) {
      const n = r.x1 - r.x0;
      const rf = kFrame("full", 0, n, minNs);
      const rdv = new DataView(rf.buffer);
      for (let i = 0; i < n; ++i) rdv.setBigInt64(13 + i * 32, baseNsD + BigInt(r.x0 + i) * minNs, true);
      const rr = h.ingestRegionRanges(r.stream, JSON.stringify(r.ranges), rf.subarray(13));
      assert(rr.ok && rr.ingestedRecords === n, `ENC-1895: the FULL-record history reply lands (${n} bars; ${JSON.stringify(rr).slice(0, 200)})`);
    }
    const bad = new Module.DcEngineHost();
    hosts.push(bad);
    bad.registerStreamSchema(keyedBars({ wire: "full", stepNs: minNs }));  // offers its own compact form
    const bl = bad.loadManifest(JSON.stringify(view));
    assert(!bl.ok && /its own compact form/.test(bl.error), `ENC-1895: a schema's own compact form is never overridden (${bl.error})`);
  }

  // No clock: a key that is not the event-time key is refused by name.
  {
    const h = new Module.DcEngineHost();
    hosts.push(h);
    assert(h.registerStreamSchema(keyedBars({ wire: "compact", stepNs: 60000000000n, eventTime: false })).ok, "a keyed schema with no event-time key registers");
    const l = h.loadManifest(JSON.stringify(kView({ id: "xt", type: "time", domain: [0, 60], range: [-1, 1] }, true)));
    assert(!l.ok && /scale 'xt'/.test(l.error) && /not the schema's event-time key/.test(l.error), `...then scale.time@1 over it fails to load by name (${l.error})`);
  }
  for (const x of hosts) {
    x.dispose?.();
    x.delete?.();
  }
}

// ---------------------------------------------------------------------------
// 3h. font.resource@1 — ENC-1796: the manifest declares its font; THIS module
//     publishes the reference (manifestFont), waits on it by name, draws labels
//     once the bytes are loaded, refuses bytes it cannot parse, and names
//     NoFont for axes with no declared font. (EngineHost's resolve step is
//     EngineHost.font.test.ts.)
// ---------------------------------------------------------------------------
console.log("\n[manifest] font.resource@1 (ENC-1796)");
{
  assert(typeof host.manifestFont === "function", "manifestFont() present on the module");
  assert(JSON.parse(liveCatalogue).instructions.some((u) => u.key === "font.resource@1"), "the shipped catalogue lists font.resource@1");
  const withFont = { ...structuredClone(axisManifest), id: "enc1796-font", font: { type: "resource", src: "fonts/FiraSans-Regular.ttf" } };
  const guidePipes = (h) => {
    const doc = JSON.parse(h.getSceneDocument(false));
    return Object.entries(doc.drawItems ?? {})
      .filter(([id]) => Number(id) >= GUIDE_BASE && Number(id) < MANIFEST_BASE + 0x00800000)
      .map(([, d]) => d.pipeline);
  };
  const feed = async (h) => {
    await h.render(AW, AH);
    const r = h.ingestColumns("ohlc", { t: cols.t, open: cols.open, high: cols.high, low: cols.low, close: cols.close });
    assert(r.ok, `ingest ok${r.ok ? "" : ` — ${r.error}`}`);
    await h.render(AW, AH);
  };
  const a = new Module.DcEngineHost();
  const l = a.loadManifest(JSON.stringify(withFont));
  assert(l.ok, `a manifest with a font section loads${l.ok ? "" : ` — ${l.error}`}`);
  assert(a.manifestFont() === "fonts/FiraSans-Regular.ttf", `manifestFont() publishes the declared src (${a.manifestFont()})`);
  await feed(a);
  assert(!guidePipes(a).includes("textSDF@1") && /no font is loaded yet.*FiraSans/.test(a.guideWarnings()),
    `before the host loads it: no text, and guideWarnings waits on THAT font (${a.guideWarnings()})`);
  assert(a.loadFont(new Uint8Array([1, 2, 3, 4])) === false, "loadFont refuses bytes stb_truetype cannot parse");
  assert(a.loadFont(new Uint8Array(fontBytes)) === true, "loadFont(test_font.ttf)");
  await a.render(AW, AH);
  assert(guidePipes(a).includes("textSDF@1") && a.guideWarnings() === "[]", `after loadFont the labels draw, no warning (${a.guideWarnings()})`);

  const b = new Module.DcEngineHost();
  assert(b.loadManifest(JSON.stringify(axisManifest)).ok && b.manifestFont() === "", "axes and no font: loads, manifestFont() is \"\"");
  await feed(b);
  assert(/NoFont/.test(b.guideWarnings()) && !guidePipes(b).includes("textSDF@1"), `...and guideWarnings names NoFont (${b.guideWarnings()})`);
  const bad = b.loadManifest(JSON.stringify({ ...withFont, font: { type: "resource", src: "a b.ttf" } }));
  assert(!bad.ok && /src/.test(bad.error), `a src with a space is refused naming it (${bad.error})`);
  for (const x of [a, b]) {
    x.dispose?.();
    x.delete?.();
  }
}

// ---------------------------------------------------------------------------
// 4. render()/pick() are present (callable) but require WebGPU. We only assert
//    the methods exist on the surface (the browser harness validates pixels).
// ---------------------------------------------------------------------------
console.log("\n[surface] render/pick present (browser-validated, not run here)");
assert(typeof host.render === "function", "render() present");
assert(typeof host.pick === "function", "pick() present");
// ENC-1881: the rest of the last pick's result. They do not suspend; with no
// pick yet, both are the C++ "none" sentinel.
assert(host.pickInstanceIndex() === -1, "pickInstanceIndex() present, -1 before any pick");
assert(host.pickRowId() === -1, "pickRowId() present, -1 before any pick");
assert(typeof host.dispose === "function", "dispose() present");
assert(typeof host.framebuffer === "function", "framebuffer() present");

host.dispose?.();
host.delete?.();

if (failures > 0) {
  console.error(`\nENC-506 dc-wasm node validation FAILED (${failures} assertion(s))`);
  process.exit(1);
}
console.log("\nENC-506 @repo/dc-wasm node core+ingest validation PASS (incl. ENC-984 getSceneDocument, ENC-1693 manifest layer)");
