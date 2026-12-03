// ENC-1743 — EngineHost's manifest-path wrapper, against the REAL shipped wasm
// (packages/dc-wasm/wasm/dc_engine_host.{js,wasm}). No GPU is needed: nothing
// here renders, and the core is constructed without a device.
//
// What it proves:
//   - schema → manifest → frame through EngineHost mounts a view
//     (drawItemCount() > 0), and clearManifest() removes it again;
//   - a call made while a render is in flight is QUEUED, not run (touching the
//     core mid-ASYNCIFY-render aborts the runtime), then applied in arrival
//     order when the render resolves, reporting through onManifestResult;
//   - a refused manifest's engine message reaches the caller, both when it ran
//     now and when it was deferred;
//   - the recipe path is untouched: a recipe draw item survives clearManifest.

import { describe, it, expect } from "vitest";
import { EngineHost, type ManifestOutcome } from "./EngineHost";
import type { DcEngineHostFactory } from "./wasm";

const realFactory: DcEngineHostFactory = async (o) => {
  const mod = (await import("../wasm/dc_engine_host.js")) as { default: DcEngineHostFactory };
  return mod.default(o);
};

const schema = {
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
  bufferId: 7,
};

const manifest = {
  version: "dc-manifest/1",
  id: "enc1743-bars",
  data: { sources: [{ id: "bars", type: "stream", consume: "append", stream: "bars", fields: ["o", "h", "l", "c"] }] },
  scales: [
    { id: "sx", type: "linear", domainFrom: { data: "bars", field: "x" }, range: "width" },
    { id: "sy", type: "linear", range: "height" },
  ],
  marks: [
    {
      id: "candles",
      type: "candle",
      from: "bars",
      pipeline: "instancedCandle@1",
      encoding: {
        x: { scale: "sx", field: "x" },
        yOpen: { scale: "sy", field: "o" },
        yClose: { scale: "sy", field: "c" },
        yHigh: { scale: "sy", field: "h" },
        yLow: { scale: "sy", field: "l" },
        width: { value: 0.4 },
      },
    },
  ],
  fit: [{ type: "fit.visibleX@1", scale: "sy" }],
  follow: { type: "follow.live@1" },
};

function barFrame(bufferId: number, n: number): Uint8Array {
  const out = new Uint8Array(13 + n * 20);
  const dv = new DataView(out.buffer);
  dv.setUint8(0, 1);
  dv.setUint32(1, bufferId, true);
  dv.setUint32(5, 0, true);
  dv.setUint32(9, n * 20, true);
  for (let i = 0; i < n; i++) {
    const o = 100 + i;
    [i, o, o + 2, o - 2, o + 1].forEach((v, j) => dv.setFloat32(13 + i * 20 + j * 4, v, true));
  }
  return out;
}

async function readyHost(onManifestResult?: (o: ManifestOutcome) => void): Promise<EngineHost> {
  const host = new EngineHost({ factory: realFactory, onManifestResult });
  host.init({ getContext: () => null } as unknown as HTMLCanvasElement);
  await host.whenReady();
  expect(host.isReady()).toBe(true);
  return host;
}

/** Simulate an async render in flight (the guard renderOnce sets). */
function setRendering(host: EngineHost, on: boolean) {
  (host as unknown as { rendering: boolean }).rendering = on;
}
function drain(host: EngineHost) {
  (host as unknown as { drainQueued(): void }).drainQueued();
}

describe("EngineHost manifest path (ENC-1743) — real wasm", () => {
  it("schema → manifest → frame mounts a view; clearManifest removes it", async () => {
    const host = await readyHost();
    expect(host.drawItemCount()).toBe(0);
    const s = host.registerStreamSchema(JSON.stringify(schema));
    expect(s).toMatchObject({ op: "registerStreamSchema", ok: true, deferred: false });
    expect(host.loadManifest(JSON.stringify(manifest))).toMatchObject({ ok: true, deferred: false });
    const f = host.ingestFrame(barFrame(7, 5).buffer as ArrayBuffer);
    expect(f).toMatchObject({ ok: true, ingestedRecords: 5, droppedFrames: 0 });
    expect(host.drawItemCount()).toBeGreaterThan(0);

    expect(host.clearManifest()).toMatchObject({ ok: true });
    expect(host.drawItemCount()).toBe(0);
    // The schemas went with it: a frame on the old bufferId is now unregistered.
    const after = host.ingestFrame(barFrame(7, 1));
    expect(after).toMatchObject({ ok: true, ingestedRecords: 0, droppedFrames: 1 });
    host.shutdown();
  });

  it("a refused manifest returns the engine's message and keeps the previous view", async () => {
    const host = await readyHost();
    host.registerStreamSchema(JSON.stringify(schema));
    host.loadManifest(JSON.stringify(manifest));
    host.ingestFrame(barFrame(7, 3));
    const before = host.drawItemCount();
    const bad = { ...manifest, marks: [{ ...manifest.marks[0], type: "nope" }] };
    const r = host.loadManifest(JSON.stringify(bad));
    expect(r.ok).toBe(false);
    expect(r.error).toMatch(/nope/);
    expect(host.drawItemCount()).toBe(before);
    host.shutdown();
  });

  it("queues calls made mid-render and applies them in order afterwards", async () => {
    const outcomes: ManifestOutcome[] = [];
    const host = await readyHost((o) => outcomes.push(o));
    setRendering(host, true);
    const q = [
      host.registerStreamSchema(JSON.stringify(schema)),
      host.loadManifest(JSON.stringify(manifest)),
      host.ingestFrame(barFrame(7, 4)),
    ];
    for (const o of q) expect(o).toMatchObject({ ok: true, deferred: true });
    expect(host.drawItemCount()).toBe(-1); // unreadable mid-render, not "empty"
    expect(host.manifestQueueStats()).toMatchObject({ queuedOps: 3, queuedFrames: 1 });
    setRendering(host, false);
    expect(host.drawItemCount()).toBe(0); // nothing touched the core yet
    drain(host);
    expect(outcomes.map((o) => o.op)).toEqual(["registerStreamSchema", "loadManifest", "ingestFrame"]);
    expect(outcomes.every((o) => o.ok && o.deferred)).toBe(true);
    expect(outcomes[2].ingestedRecords).toBe(4);
    expect(host.drawItemCount()).toBeGreaterThan(0);
    host.shutdown();
  });

  it("a deferred refusal reaches onManifestResult with the engine's message", async () => {
    const outcomes: ManifestOutcome[] = [];
    const host = await readyHost((o) => outcomes.push(o));
    setRendering(host, true);
    host.loadManifest(JSON.stringify({ ...manifest, bogusKey: 1 }));
    setRendering(host, false);
    drain(host);
    expect(outcomes).toHaveLength(1);
    expect(outcomes[0]).toMatchObject({ op: "loadManifest", ok: false, deferred: true });
    expect(outcomes[0].error).toMatch(/bogusKey/);
    host.shutdown();
  });

  it("a later call queues behind an earlier queued one, even once the render is over", async () => {
    const outcomes: ManifestOutcome[] = [];
    const host = await readyHost((o) => outcomes.push(o));
    setRendering(host, true);
    host.registerStreamSchema(JSON.stringify(schema));
    setRendering(host, false);
    // Not drained yet: this must not jump the queued schema.
    const m = host.loadManifest(JSON.stringify(manifest));
    expect(m.deferred).toBe(true);
    drain(host);
    expect(outcomes.map((o) => o.op)).toEqual(["registerStreamSchema", "loadManifest"]);
    expect(outcomes.every((o) => o.ok)).toBe(true);
    host.shutdown();
  });

  it("calls made before the module is ready run in order from loadModule's flush", async () => {
    const outcomes: ManifestOutcome[] = [];
    const host = new EngineHost({ factory: realFactory, onManifestResult: (o) => outcomes.push(o) });
    host.init({ getContext: () => null } as unknown as HTMLCanvasElement);
    expect(host.isReady()).toBe(false);
    host.registerStreamSchema(JSON.stringify(schema));
    host.loadManifest(JSON.stringify(manifest));
    host.ingestFrame(barFrame(7, 6));
    await host.whenReady();
    expect(outcomes.map((o) => `${o.op}:${o.ok}`)).toEqual([
      "registerStreamSchema:true",
      "loadManifest:true",
      "ingestFrame:true",
    ]);
    expect(outcomes[2].ingestedRecords).toBe(6);
    expect(host.drawItemCount()).toBeGreaterThan(0);
    host.shutdown();
  });

  it("calls made during a real renderOnce run after it resolves, via its finally", async () => {
    const outcomes: ManifestOutcome[] = [];
    const host = await readyHost((o) => outcomes.push(o));
    const core = (host as unknown as { core: Record<string, unknown> }).core;
    let finish!: (status: number) => void;
    // Stand in for the GPU: a render that stays suspended until we say so.
    core.render = () => new Promise<number>((r) => (finish = r));
    (host as unknown as { canvas: unknown }).canvas = { width: 4, height: 4 };
    const rendered = host.renderOnce();
    host.registerStreamSchema(JSON.stringify(schema));
    host.loadManifest(JSON.stringify(manifest));
    host.ingestFrame(barFrame(7, 2));
    expect(outcomes).toHaveLength(0);
    finish(0); // status 0: no blit, the finally still drains
    await rendered;
    expect(outcomes.map((o) => o.op)).toEqual(["registerStreamSchema", "loadManifest", "ingestFrame"]);
    expect(outcomes[2].ingestedRecords).toBe(2);
    host.shutdown();
  });

  it("a call made from inside onManifestResult queues behind the ops still waiting", async () => {
    const outcomes: ManifestOutcome[] = [];
    let host!: EngineHost;
    host = await readyHost((o) => {
      outcomes.push(o);
      // Answering the schema with a frame must NOT overtake the queued manifest.
      if (o.op === "registerStreamSchema") host.ingestFrame(barFrame(7, 3));
    });
    setRendering(host, true);
    host.registerStreamSchema(JSON.stringify(schema));
    host.loadManifest(JSON.stringify(manifest));
    setRendering(host, false);
    drain(host);
    expect(outcomes.map((o) => o.op)).toEqual(["registerStreamSchema", "loadManifest", "ingestFrame"]);
    expect(outcomes[2]).toMatchObject({ ok: true, ingestedRecords: 3, droppedFrames: 0 });
    host.shutdown();
  });

  it("a shutdown from inside onManifestResult stops the drain without throwing", async () => {
    let host!: EngineHost;
    const seen: string[] = [];
    host = await readyHost((o) => {
      seen.push(o.op);
      host.shutdown();
    });
    setRendering(host, true);
    host.registerStreamSchema(JSON.stringify(schema));
    host.loadManifest(JSON.stringify(manifest));
    setRendering(host, false);
    expect(() => drain(host)).not.toThrow();
    expect(seen).toEqual(["registerStreamSchema"]);
  });

  it("drops frames past MAX_QUEUE (counted) but never a schema or manifest", async () => {
    const outcomes: ManifestOutcome[] = [];
    const host = await readyHost((o) => outcomes.push(o));
    setRendering(host, true);
    host.registerStreamSchema(JSON.stringify(schema));
    for (let i = 0; i < 512; i++) expect(host.ingestFrame(barFrame(7, 1)).deferred).toBe(true);
    const over = host.ingestFrame(barFrame(7, 1));
    expect(over).toMatchObject({ ok: false, deferred: false });
    expect(host.loadManifest(JSON.stringify(manifest)).deferred).toBe(true);
    expect(host.manifestQueueStats()).toEqual({ queuedOps: 514, queuedFrames: 512, droppedFrames: 1 });
    setRendering(host, false);
    drain(host);
    expect(host.manifestQueueStats()).toEqual({ queuedOps: 0, queuedFrames: 0, droppedFrames: 1 });
    expect(outcomes[outcomes.length - 1]).toMatchObject({ op: "loadManifest", ok: true });
    host.shutdown();
  });

  it("a queued frame owns its bytes (the caller's buffer may be reused)", async () => {
    const outcomes: ManifestOutcome[] = [];
    const host = await readyHost((o) => outcomes.push(o));
    host.registerStreamSchema(JSON.stringify(schema));
    host.loadManifest(JSON.stringify(manifest));
    setRendering(host, true);
    const buf = barFrame(7, 2);
    host.ingestFrame(buf);
    buf.fill(0xff); // a bad op byte: ingest would refuse the whole frame
    setRendering(host, false);
    drain(host);
    expect(outcomes[outcomes.length - 1]).toMatchObject({ op: "ingestFrame", ok: true, ingestedRecords: 2 });
    host.shutdown();
  });

  it("clearManifest is refused, changing nothing, inside a beginFrame transaction", async () => {
    const host = await readyHost();
    host.registerStreamSchema(JSON.stringify(schema));
    host.loadManifest(JSON.stringify(manifest));
    host.ingestFrame(barFrame(7, 3));
    const n = host.drawItemCount();
    expect(n).toBeGreaterThan(0);
    expect(host.applyControl({ cmd: "beginFrame" })).toMatchObject({ ok: true });
    const r = host.clearManifest();
    expect(r.ok).toBe(false);
    expect(r.error).toMatch(/beginFrame/);
    expect(host.applyControl({ cmd: "commitFrame" })).toMatchObject({ ok: true });
    expect(host.drawItemCount()).toBe(n);
    expect(host.clearManifest().ok).toBe(true);
    expect(host.drawItemCount()).toBe(0);
    host.shutdown();
  });

  it("clearManifest leaves recipe-path objects alone (D7)", async () => {
    const host = await readyHost();
    const cmds = [
      { cmd: "createPane", id: 1 },
      { cmd: "createLayer", id: 2, paneId: 1 },
      { cmd: "createBuffer", id: 3, byteLength: 0 },
      { cmd: "createGeometry", id: 4, vertexBufferId: 3, format: "pos2_clip", vertexCount: 3 },
      { cmd: "createDrawItem", id: 5, layerId: 2 },
      { cmd: "bindDrawItem", drawItemId: 5, pipeline: "triSolid@1", geometryId: 4 },
    ];
    for (const c of cmds) expect(host.applyControl(c)).toMatchObject({ ok: true });
    const recipeItems = host.drawItemCount();
    expect(recipeItems).toBe(1);
    host.registerStreamSchema(JSON.stringify(schema));
    host.loadManifest(JSON.stringify(manifest));
    host.ingestFrame(barFrame(7, 3));
    expect(host.drawItemCount()).toBeGreaterThan(recipeItems);
    host.clearManifest();
    expect(host.drawItemCount()).toBe(recipeItems);
    host.shutdown();
  });
});

// ENC-1746 — setViewportInput / viewportState behind the same render guard.
describe("EngineHost viewport input (ENC-1746) — real wasm", () => {
  const holdManifest = { ...manifest, follow: { type: "follow.holdOnPan@1" } };
  type View = { loaded: boolean; following: boolean; x0: number; x1: number };
  const view = (host: EngineHost): View => JSON.parse(host.viewportState()!) as View;

  async function mounted(m: object, onManifestResult?: (o: ManifestOutcome) => void) {
    const host = await readyHost(onManifestResult);
    host.registerStreamSchema(JSON.stringify(schema));
    expect(host.loadManifest(JSON.stringify(m)).ok).toBe(true);
    host.ingestFrame(barFrame(7, 20));
    return host;
  }

  it("pan stops follow, reset resumes it; data and draw items are untouched", async () => {
    const host = await mounted(holdManifest);
    expect(view(host)).toMatchObject({ loaded: true, following: true });
    // The window starts over all of discovered space, and a pan cannot leave
    // it; zoom in on the newest edge (follow survives a zoom) to make room.
    expect(host.setViewportInput(JSON.stringify({ op: "zoom", factor: 4, anchor: 1 })).ok).toBe(true);
    const v0 = view(host);
    expect(v0.following).toBe(true);
    const items = host.drawItemCount();
    const pan = host.setViewportInput(JSON.stringify({ op: "pan", dx: -0.5 }));
    expect(pan).toMatchObject({ op: "setViewportInput", ok: true, deferred: false });
    const v1 = view(host);
    expect(v1.following).toBe(false);
    expect(v1.x0).toBeLessThan(v0.x0);
    expect(v1.x1 - v1.x0).toBeCloseTo(v0.x1 - v0.x0);
    expect(host.drawItemCount()).toBe(items);
    // holdOnPan: a new bar does not resume follow.
    host.ingestFrame(barFrame(7, 1));
    expect(view(host).following).toBe(false);
    expect(host.setViewportInput(JSON.stringify({ op: "reset" })).ok).toBe(true);
    expect(view(host).following).toBe(true);
    host.shutdown();
  });

  it("zoom narrows the window about its anchor", async () => {
    const host = await mounted(holdManifest);
    const v0 = view(host);
    expect(host.setViewportInput(JSON.stringify({ op: "zoom", factor: 2, anchor: 1 })).ok).toBe(true);
    const v1 = view(host);
    expect(v1.x1 - v1.x0).toBeCloseTo((v0.x1 - v0.x0) / 2);
    expect(v1.x1).toBeCloseTo(v0.x1);
    host.shutdown();
  });

  it("a refusal carries the engine's message", async () => {
    const host = await readyHost();
    const r = host.setViewportInput(JSON.stringify({ op: "pan", dx: -0.5 }));
    expect(r).toMatchObject({ ok: false, deferred: false });
    expect(r.error).toMatch(/no manifest is loaded/);
    host.shutdown();
    const loaded = await mounted(holdManifest);
    const bad = loaded.setViewportInput(JSON.stringify({ op: "spin" }));
    expect(bad.ok).toBe(false);
    expect(bad.error).toMatch(/unknown op 'spin'/);
    loaded.shutdown();
  });

  it("mid-render: input is deferred and runs in order after a queued manifest; viewportState is null", async () => {
    const outcomes: ManifestOutcome[] = [];
    const host = await readyHost((o) => outcomes.push(o));
    setRendering(host, true);
    host.registerStreamSchema(JSON.stringify(schema));
    host.loadManifest(JSON.stringify(holdManifest));
    host.ingestFrame(barFrame(7, 20));
    // Zoom first so the pan has room to move (a pan cannot leave discovered space).
    host.setViewportInput(JSON.stringify({ op: "zoom", factor: 4, anchor: 1 }));
    const pan = host.setViewportInput(JSON.stringify({ op: "pan", dx: -0.5 }));
    expect(pan).toMatchObject({ op: "setViewportInput", ok: true, deferred: true });
    expect(host.viewportState()).toBeNull();
    setRendering(host, false);
    // Render over, ops still queued: a read now would be stale.
    expect(host.viewportState()).toBeNull();
    drain(host);
    expect(outcomes.map((o) => `${o.op}:${o.ok}`)).toEqual([
      "registerStreamSchema:true",
      "loadManifest:true",
      "ingestFrame:true",
      "setViewportInput:true",
      "setViewportInput:true",
    ]);
    const v = view(host);
    expect(v.following).toBe(false);
    // The pan really moved the zoomed window back: its right edge is no longer
    // the newest bar (x = 19), and its width is a quarter of the 20-bar span.
    expect(v.x1).toBeLessThan(19);
    expect(v.x1 - v.x0).toBeCloseTo(19 / 4);
    host.shutdown();
  });

  it("viewportState is null before the module is ready", () => {
    const host = new EngineHost({ factory: realFactory });
    expect(host.viewportState()).toBeNull();
  });
});

// ENC-1718 — takeRegionRequests / ingestRegion behind the same render guard.
describe("EngineHost rediscovery (ENC-1718) — real wasm", () => {
  const discoverManifest = {
    ...manifest,
    scales: [{ id: "sx", type: "linear", domain: [0, 10], range: "width" }, manifest.scales[1]],
    discover: [{ type: "discover.onEnter@1", source: "bars" }],
  };
  function records(from: number, to: number): Uint8Array {
    const f = new Uint8Array((to - from) * 20);
    const dv = new DataView(f.buffer);
    for (let i = from; i < to; i++) {
      const o = 100 + i;
      [i, o, o + 2, o - 2, o + 1].forEach((v, j) => dv.setFloat32((i - from) * 20 + j * 4, v, true));
    }
    return f;
  }

  it("a pan past the discovered edge is requested, and the answer renders", async () => {
    const host = await readyHost();
    host.registerStreamSchema(JSON.stringify(schema));
    expect(host.loadManifest(JSON.stringify(discoverManifest)).ok).toBe(true);
    host.ingestFrame(barFrame(7, 20)); // bars 0..19, following [9, 19]
    host.takeRegionRequests(); // the empty start-up view's request
    expect(host.setViewportInput(JSON.stringify({ op: "pan", dx: -0.5 })).ok).toBe(true);
    expect(host.takeRegionRequests()).toEqual([]); // [4, 14]: inside
    expect(host.setViewportInput(JSON.stringify({ op: "pan", dx: -1 })).ok).toBe(true);
    const q = host.takeRegionRequests()!; // [-6, 4]
    expect(q).toHaveLength(1);
    expect(q[0]).toMatchObject({ source: "bars", stream: "bars", x0: -6, x1: 0 });
    const r = host.ingestRegion(q[0].stream, q[0].x0, q[0].x1, records(-6, 0));
    expect(r).toMatchObject({ op: "ingestRegion", ok: true, deferred: false, ingestedRecords: 6 });
    expect(JSON.parse(host.viewportState()!).extent).toEqual([-6, 19]);
    host.shutdown();
  });

  it("mid-render: takeRegionRequests is null and a region queues (owning its bytes)", async () => {
    const outcomes: ManifestOutcome[] = [];
    const host = await readyHost((o) => outcomes.push(o));
    host.registerStreamSchema(JSON.stringify(schema));
    host.loadManifest(JSON.stringify(discoverManifest));
    setRendering(host, true);
    expect(host.takeRegionRequests()).toBeNull();
    const buf = records(-3, 0);
    expect(host.ingestRegion("bars", -3, 0, buf)).toMatchObject({ ok: true, deferred: true });
    buf.fill(0xff); // NaN everywhere: ingest would refuse it
    setRendering(host, false);
    drain(host);
    expect(outcomes[outcomes.length - 1]).toMatchObject({ op: "ingestRegion", ok: true, ingestedRecords: 3 });
    host.shutdown();
  });
});

// ENC-1785 — a two-key (time x price) view on the real wasm: the request names
// the time range only (all prices), and an empty answer is never re-asked.
describe("EngineHost keyed rediscovery (ENC-1785) — real wasm", () => {
  const BASE = 1764460800000000000n;
  const STEP = 60000000000n;
  const tpSchema = {
    name: "tp",
    fields: [{ name: "size", dtype: "STREAM_FIELD_DTYPE_FLOAT32" }],
    live: true,
    bufferId: 9,
    recordLayout: "STREAM_RECORD_LAYOUT_KEYED",
    keys: [
      {
        name: "time",
        dtype: "STREAM_KEY_DTYPE_INT64",
        kind: "STREAM_KEY_KIND_ORDERED",
        eventTime: true,
        encoding: {
          form: "STREAM_KEY_ENCODING_FORM_COMPACT",
          compact: {
            base: { int64Value: BASE.toString() },
            step: { int64Value: STEP.toString() },
            countDtype: "STREAM_KEY_COUNT_DTYPE_INT32",
          },
        },
      },
      { name: "price", dtype: "STREAM_KEY_DTYPE_FLOAT64", kind: "STREAM_KEY_KIND_ORDERED", encoding: {} },
    ],
  };
  const tpManifest = {
    version: "dc-manifest/1",
    id: "enc1785",
    data: {
      sources: [
        { id: "d", type: "stream", stream: "tp", keys: ["time", "price"], fields: ["size"], consume: "latestPerBucket" },
      ],
    },
    scales: [
      { id: "sx", type: "linear", domain: [0, 10], range: "width" },
      { id: "sy", type: "linear", range: "height" },
    ],
    marks: [
      {
        id: "m",
        type: "line",
        from: "d",
        pipeline: "line2d@1",
        encoding: { x: { scale: "sx", field: "time" }, y: { scale: "sy", field: "price" } },
      },
    ],
    fit: [{ type: "fit.fixed@1", scale: "sy", min: 90, max: 110 }],
    follow: { type: "follow.live@1" },
    discover: [{ type: "discover.onEnter@1", source: "d" }],
  };
  // KEYED records: [time i32 step][price f64][size f32][watermark i64].
  function keyedFrame(from: number, to: number): Uint8Array {
    const stride = 4 + 8 + 4 + 8;
    const f = new Uint8Array(13 + (to - from) * stride);
    const dv = new DataView(f.buffer);
    dv.setUint8(0, 1);
    dv.setUint32(1, 9, true);
    dv.setUint32(5, 0, true);
    dv.setUint32(9, (to - from) * stride, true);
    for (let n = from; n < to; n++) {
      const o = 13 + (n - from) * stride;
      dv.setInt32(o, n, true);
      dv.setFloat64(o + 4, 100 + (n % 4) * 0.25, true);
      dv.setFloat32(o + 12, 1 + (n % 3), true);
      dv.setBigInt64(o + 16, 1n, true);
    }
    return f;
  }

  it("requests a time range with the full price range; an empty answer is not re-asked", async () => {
    const host = await readyHost();
    expect(host.registerStreamSchema(JSON.stringify(tpSchema)).ok).toBe(true);
    const lr = host.loadManifest(JSON.stringify(tpManifest));
    expect(lr.error).toBe("");
    expect(host.ingestFrame(keyedFrame(100, 120)).ok).toBe(true);
    // The follow window's first look (the space just before the data): answer it empty.
    for (const q of host.takeRegionRequests()!) {
      expect(host.ingestRegionRanges(q.stream, q.ranges!, new Uint8Array(0)).ok).toBe(true);
    }
    expect(host.setViewportInput(JSON.stringify({ op: "pan", dx: -1 })).ok).toBe(true);
    const q = host.takeRegionRequests()!;
    expect(q).toHaveLength(1);
    expect(q[0]).toMatchObject({ source: "d", stream: "tp" });
    // One range, over time, inclusive, exact int64 ns as strings; price not named.
    expect(q[0].ranges).toEqual([
      {
        key: "time",
        lo: { int64Value: (BASE + BigInt(q[0].x0) * STEP).toString() },
        hi: { int64Value: (BASE + BigInt(q[0].x1 - 1) * STEP).toString() },
      },
    ]);
    const r = host.ingestRegionRanges("tp", q[0].ranges!, new Uint8Array(0));
    expect(r).toMatchObject({ op: "ingestRegionRanges", ok: true, deferred: false, ingestedRecords: 0 });
    // Discovered-and-empty: panning over it again, and away and back, asks nothing.
    expect(host.setViewportInput(JSON.stringify({ op: "pan", dx: 0.4 })).ok).toBe(true);
    expect(host.setViewportInput(JSON.stringify({ op: "pan", dx: -0.4 })).ok).toBe(true);
    expect(host.takeRegionRequests()).toEqual([]);
    expect(host.setViewportInput(JSON.stringify({ op: "reset" })).ok).toBe(true);
    expect(host.setViewportInput(JSON.stringify({ op: "pan", dx: -1 })).ok).toBe(true);
    expect(host.takeRegionRequests()).toEqual([]);
    // [x0, x1) on a keyed stream is refused, naming the ranges form.
    const bad = host.ingestRegion("tp", 0, 1, new Uint8Array(0));
    expect(bad.ok).toBe(false);
    expect(bad.error).toContain("ingestRegionRanges");
    host.shutdown();
  });

  // ENC-1884 — a region reply in parts (chart-fill SPEC D-q). Chunks are drawn
  // as they are added and the request stays in flight; only the answer retires
  // it. Chunks + answer equal one ingestRegionRanges.
  it("addRegionRecords draws a chunk before the answer; answerRegion retires the request (ENC-1884)", async () => {
    // The region's records, no frame header: [time step][price][size][wm].
    const regionRecords = (from: number, to: number) => keyedFrame(from, to).slice(13);
    const asked = async () => {
      const host = await readyHost();
      expect(host.registerStreamSchema(JSON.stringify(tpSchema)).ok).toBe(true);
      expect(host.loadManifest(JSON.stringify(tpManifest)).error).toBe("");
      expect(host.ingestFrame(keyedFrame(100, 120)).ok).toBe(true);
      for (const q of host.takeRegionRequests()!) {
        expect(host.answerRegion(q.stream, q.ranges!).ok).toBe(true); // empty: answer only
      }
      expect(host.setViewportInput(JSON.stringify({ op: "pan", dx: -3 })).ok).toBe(true);
      const q = host.takeRegionRequests()!;
      expect(q).toHaveLength(1);
      expect(q[0].x1 - q[0].x0).toBeGreaterThanOrEqual(4); // several steps, so chunks are real
      return { host, q: q[0] };
    };
    const rowsHeld = (host: EngineHost) => host.diagnosticKeyedState("tp")!.sources[0].rows.length;
    const panAwayAndBack = (host: EngineHost) => {
      expect(host.setViewportInput(JSON.stringify({ op: "pan", dx: 0.4 })).ok).toBe(true);
      expect(host.setViewportInput(JSON.stringify({ op: "pan", dx: -0.4 })).ok).toBe(true);
    };

    const { host, q } = await asked();
    const mid = Math.floor((q.x0 + q.x1) / 2);
    const items = host.drawItemCount();
    const core = (host as unknown as { core: { getSceneDocument(c: boolean): string } }).core;
    const scene0 = core.getSceneDocument(true);
    expect(rowsHeld(host)).toBe(20);

    let r = host.addRegionRecords("tp", q.ranges!, regionRecords(q.x0, mid));
    expect(r).toMatchObject({ op: "addRegionRecords", ok: true, deferred: false, ingestedRecords: mid - q.x0 });
    expect(rowsHeld(host)).toBe(20 + mid - q.x0);
    expect(host.drawItemCount()).toBe(items);
    expect(core.getSceneDocument(true)).not.toBe(scene0); // the line's geometry grew: drawn
    panAwayAndBack(host);
    // Still in flight: none of its steps is asked again (a neighbouring gap may be).
    expect(host.takeRegionRequests()!.filter((r) => r.x0 < q.x1 && q.x0 < r.x1)).toEqual([]);

    // Queued behind a render like any manifest call, in order, then applied.
    setRendering(host, true);
    expect(host.addRegionRecords("tp", q.ranges!, regionRecords(mid, q.x1))).toMatchObject({ ok: true, deferred: true });
    expect(host.answerRegion("tp", q.ranges!)).toMatchObject({ op: "answerRegion", ok: true, deferred: true });
    setRendering(host, false);
    drain(host);
    expect(rowsHeld(host)).toBe(20 + q.x1 - q.x0);
    panAwayAndBack(host);
    expect(host.takeRegionRequests()).toEqual([]); // answered: discovered, not asked again

    // The same reply whole, on a twin: the same merged state and scene.
    const twin = await asked();
    expect(twin.host.ingestRegionRanges("tp", twin.q.ranges!, regionRecords(q.x0, q.x1)).ok).toBe(true);
    panAwayAndBack(twin.host);
    expect(twin.host.diagnosticKeyedState("tp")).toEqual(host.diagnosticKeyedState("tp"));
    const twinCore = (twin.host as unknown as { core: { getSceneDocument(c: boolean): string } }).core;
    expect(twinCore.getSceneDocument(true)).toBe(core.getSceneDocument(true));

    // Refused by name.
    const bad = host.answerRegion("tp", "not json");
    expect(bad.ok).toBe(false);
    expect(bad.error).toContain("answerRegion");
    host.shutdown();
    twin.host.shutdown();
  });

  it("records added and never answered leave the request in flight; a refused chunk retires nothing (ENC-1884)", async () => {
    const host = await readyHost();
    expect(host.registerStreamSchema(JSON.stringify(tpSchema)).ok).toBe(true);
    expect(host.loadManifest(JSON.stringify(tpManifest)).error).toBe("");
    expect(host.ingestFrame(keyedFrame(100, 120)).ok).toBe(true);
    for (const q of host.takeRegionRequests()!) expect(host.answerRegion(q.stream, q.ranges!).ok).toBe(true);
    expect(host.setViewportInput(JSON.stringify({ op: "pan", dx: -3 })).ok).toBe(true);
    const [q] = host.takeRegionRequests()!;
    expect(q.x1 - q.x0).toBeGreaterThanOrEqual(4);
    // A chunk with a record one step past the region: refused by name, nothing merged.
    const bad = host.addRegionRecords("tp", q.ranges!, keyedFrame(q.x0, q.x1 + 1).slice(13));
    expect(bad.ok).toBe(false);
    expect(bad.error).toContain("addRegionRecords");
    expect(host.diagnosticKeyedState("tp")!.sources[0].rows).toHaveLength(20);
    // A good chunk, then the reply fails: no answer. The request is not
    // re-queued by the engine (it is in flight — the host's ledger re-sends it),
    // and the re-sent reply is taken and answered.
    const overlapping = () => host.takeRegionRequests()!.filter((r) => r.x0 < q.x1 && q.x0 < r.x1);
    expect(host.addRegionRecords("tp", q.ranges!, keyedFrame(q.x0, q.x0 + 2).slice(13)).ok).toBe(true);
    expect(overlapping()).toEqual([]);
    expect(host.addRegionRecords("tp", q.ranges!, keyedFrame(q.x0, q.x1).slice(13)).ok).toBe(true);
    expect(host.diagnosticKeyedState("tp")!.sources[0].rows).toHaveLength(20 + q.x1 - q.x0); // per key: no doubles
    expect(host.answerRegion("tp", q.ranges!).ok).toBe(true);
    expect(host.setViewportInput(JSON.stringify({ op: "pan", dx: 0.4 })).ok).toBe(true);
    expect(host.setViewportInput(JSON.stringify({ op: "pan", dx: -0.4 })).ok).toBe(true);
    expect(overlapping()).toEqual([]);
    host.shutdown();
  });

  // ENC-1916 — a reply names the requests it answers; one that outlived them
  // (the view reloaded mid-reply and the engine asked the space again) is
  // ignored, queued or not, and cannot retire or discover the new request.
  it("a stale chunk and answer are ignored after a reload re-asks the space (ENC-1916)", async () => {
    const regionRecords = (from: number, to: number) => keyedFrame(from, to).slice(13);
    const outcomes: ManifestOutcome[] = [];
    const host = await readyHost((o) => outcomes.push(o));
    const look = () => {
      expect(host.ingestFrame(keyedFrame(100, 120)).ok).toBe(true);
      for (const q of host.takeRegionRequests()!) expect(host.answerRegion(q.stream, q.ranges!, q.id).ok).toBe(true);
      expect(host.setViewportInput(JSON.stringify({ op: "pan", dx: -3 })).ok).toBe(true);
      const q = host.takeRegionRequests()!;
      expect(q).toHaveLength(1);
      return q[0];
    };
    expect(host.registerStreamSchema(JSON.stringify(tpSchema)).ok).toBe(true);
    expect(host.loadManifest(JSON.stringify(tpManifest)).error).toBe("");
    const r1 = look();
    const mid = Math.floor((r1.x0 + r1.x1) / 2);
    expect(host.addRegionRecords("tp", r1.ranges!, regionRecords(r1.x0, mid), r1.id)).toMatchObject({
      ok: true,
      stale: false,
      ingestedRecords: mid - r1.x0,
    });
    expect(host.loadManifest(JSON.stringify(tpManifest)).error).toBe(""); // reload mid-reply
    const r2 = look(); // the engine asks the same space again
    expect(r2.id).not.toBe(r1.id);
    expect(r2.x0 < r1.x1 && r1.x0 < r2.x1).toBe(true);
    const rows = host.diagnosticKeyedState("tp")!.sources[0].rows.length;
    // R1's tail lands queued behind a render, then runs.
    setRendering(host, true);
    expect(host.addRegionRecords("tp", r1.ranges!, regionRecords(mid, r1.x1), [r1.id])).toMatchObject({ deferred: true });
    expect(host.answerRegion("tp", r1.ranges!, [r1.id])).toMatchObject({ deferred: true });
    setRendering(host, false);
    outcomes.length = 0;
    drain(host);
    expect(outcomes.filter((o) => o.op !== "manifestFont").map((o) => [o.op, o.ok, o.stale])).toEqual([
      ["addRegionRecords", true, true],
      ["answerRegion", true, true],
    ]);
    expect(host.diagnosticKeyedState("tp")!.sources[0].rows).toHaveLength(rows); // nothing merged
    // R2 is untouched: still in flight, so none of its space is asked again...
    expect(host.setViewportInput(JSON.stringify({ op: "pan", dx: 0.4 })).ok).toBe(true);
    expect(host.setViewportInput(JSON.stringify({ op: "pan", dx: -0.4 })).ok).toBe(true);
    expect(host.takeRegionRequests()!.filter((q) => q.x0 < r2.x1 && r2.x0 < q.x1)).toEqual([]);
    // ...and its own reply (re-sent after R2's first one failed) fills it.
    expect(host.ingestRegionRanges("tp", r2.ranges!, regionRecords(r2.x0, r2.x1), r2.id)).toMatchObject({
      ok: true,
      stale: false,
      ingestedRecords: r2.x1 - r2.x0,
    });
    // An outcome without ids carries no `stale`; an empty id list is refused.
    expect(host.answerRegion("tp", r2.ranges!)).not.toHaveProperty("stale");
    const bad = host.answerRegion("tp", r2.ranges!, []);
    expect(bad.ok).toBe(false);
    expect(bad.error).toContain("answerRegion");
    host.shutdown();
  });

  // ENC-1890 — each ingestFrame reports, per keyed stream, every declared key's
  // [min, max] over the batch: decoded (the compact time as base + n * step),
  // int64 exact as a string, float64 as a number. ENC-1889 clears its
  // remembered-empty memo from it.
  it("ingestFrame reports the batch's per-key extent, immediate and deferred (ENC-1890)", async () => {
    const outcomes: ManifestOutcome[] = [];
    const host = await readyHost((o) => outcomes.push(o));
    expect(host.registerStreamSchema(JSON.stringify(tpSchema)).ok).toBe(true);
    expect(host.loadManifest(JSON.stringify(tpManifest)).error).toBe("");
    const r = host.ingestFrame(keyedFrame(100, 120));
    expect(r).toMatchObject({ ok: true, deferred: false, ingestedRecords: 20 });
    expect(r.extents).toEqual([
      {
        stream: "tp",
        ranges: [
          { key: "time", lo: { int64Value: (BASE + 100n * STEP).toString() }, hi: { int64Value: (BASE + 119n * STEP).toString() } },
          { key: "price", lo: { float64Value: 100 }, hi: { float64Value: 100.75 } },
        ],
      },
    ]);
    // Queued mid-render: no extent yet; the deferred outcome carries it.
    setRendering(host, true);
    const q = host.ingestFrame(keyedFrame(130, 131));
    expect(q).toMatchObject({ ok: true, deferred: true });
    expect(q.extents).toBeUndefined();
    setRendering(host, false);
    drain(host);
    const d = outcomes.find((o) => o.op === "ingestFrame");
    expect(d?.extents).toEqual([
      {
        stream: "tp",
        ranges: [
          { key: "time", lo: { int64Value: (BASE + 130n * STEP).toString() }, hi: { int64Value: (BASE + 130n * STEP).toString() } },
          { key: "price", lo: { float64Value: 100.5 }, hi: { float64Value: 100.5 } },
        ],
      },
    ]);
    // A frame on a buffer no schema names reports nothing.
    const none = new Uint8Array(13);
    new DataView(none.buffer).setUint32(1, 42, true);
    none[0] = 1;
    expect(host.ingestFrame(none)).toMatchObject({ ok: true, droppedFrames: 1, extents: [] });
    host.shutdown();
  });

  it("a time-only FULL int64 key is reported exact past 2^53 (ENC-1890)", async () => {
    const host = await readyHost();
    const tSchema = {
      name: "t",
      fields: [{ name: "v", dtype: "STREAM_FIELD_DTYPE_FLOAT32" }],
      bufferId: 5,
      recordLayout: "STREAM_RECORD_LAYOUT_KEYED",
      keys: [{ name: "time", dtype: "STREAM_KEY_DTYPE_INT64", kind: "STREAM_KEY_KIND_ORDERED", eventTime: true, encoding: {} }],
    };
    const tManifest = {
      version: "dc-manifest/1",
      id: "enc1890-t",
      data: { sources: [{ id: "d", type: "stream", stream: "t", keys: ["time"], fields: ["v"], consume: "latestPerBucket" }] },
      scales: [
        { id: "sx", type: "linear", domainFrom: { data: "d", field: "time" }, range: "width" },
        { id: "sy", type: "linear", range: "height" },
      ],
      marks: [{ id: "m", type: "line", from: "d", pipeline: "line2d@1", encoding: { x: { scale: "sx", field: "time" }, y: { scale: "sy", field: "v" } } }],
      fit: [{ type: "fit.fixed@1", scale: "sy", min: 0, max: 10 }],
    };
    expect(host.registerStreamSchema(JSON.stringify(tSchema)).ok).toBe(true);
    expect(host.loadManifest(JSON.stringify(tManifest)).error).toBe("");
    // [time i64][v f32][watermark i64]; odd nanoseconds, out of order.
    const ts = [BASE + 7n * STEP + 3n, BASE + 1n, BASE + 2n * STEP + 999n];
    const stride = 8 + 4 + 8;
    const f = new Uint8Array(13 + ts.length * stride);
    const dv = new DataView(f.buffer);
    dv.setUint8(0, 1);
    dv.setUint32(1, 5, true);
    dv.setUint32(9, ts.length * stride, true);
    ts.forEach((t, i) => {
      dv.setBigInt64(13 + i * stride, t, true);
      dv.setFloat32(13 + i * stride + 8, 1, true);
      dv.setBigInt64(13 + i * stride + 12, 1n, true);
    });
    const r = host.ingestFrame(f);
    expect(r).toMatchObject({ ok: true, ingestedRecords: 3 });
    expect(r.extents).toEqual([
      { stream: "t", ranges: [{ key: "time", lo: { int64Value: (BASE + 1n).toString() }, hi: { int64Value: (BASE + 7n * STEP + 3n).toString() } }] },
    ]);
    // Control: the bound is not exact as a JS number.
    expect(BigInt(Number(BASE + 1n))).not.toBe(BASE + 1n);
    host.shutdown();
  });
});

// ENC-1748 — scale.time@1 over the stream's ordinal x, through the schema's
// timeBasis, via EngineHost on the real wasm.
describe("EngineHost stream time axis (ENC-1748) — real wasm", () => {
  const timeManifest = {
    ...manifest,
    scales: [{ id: "xt", type: "time", domain: [0, 10], range: [-1, 1] }, manifest.scales[1]],
    marks: [{ ...manifest.marks[0], encoding: { ...manifest.marks[0].encoding, x: { scale: "xt", field: "x" } } }],
  };

  it("ingests frames and reports the window in wall-clock time from baseMs / periodMs", async () => {
    const host = await readyHost();
    expect(host.registerStreamSchema(JSON.stringify(schema)).ok).toBe(true);
    const l = host.loadManifest(JSON.stringify(timeManifest));
    expect(l.error ?? "").toBe("");
    expect(l.ok).toBe(true);
    expect(host.ingestFrame(barFrame(7, 20))).toMatchObject({ ok: true, ingestedRecords: 20, droppedFrames: 0 });
    expect(host.drawItemCount()).toBeGreaterThan(0);
    const v = JSON.parse(host.viewportState()!) as { x0: number; x1: number; time: { t0: number; t1: number } };
    expect(v.x1).toBe(19);
    expect(v.time).toEqual({ t0: 1764460800000 + v.x0 * 60000, t1: 1764460800000 + 19 * 60000 });
    host.shutdown();
  });

  it("a schema with no timeBasis is refused by name, in either order", async () => {
    const { timeBasis: _drop, ...noBasis } = schema;
    const first = await readyHost();
    expect(first.registerStreamSchema(JSON.stringify(noBasis)).ok).toBe(true);
    const l = first.loadManifest(JSON.stringify(timeManifest));
    expect(l.ok).toBe(false);
    expect(l.error).toMatch(/scale 'xt' \(scale\.time@1\).*no timeBasis/);
    first.shutdown();
    const second = await readyHost();
    expect(second.loadManifest(JSON.stringify(timeManifest)).ok).toBe(true);
    const s = second.registerStreamSchema(JSON.stringify(noBasis));
    expect(s.ok).toBe(false);
    expect(s.error).toMatch(/no timeBasis/);
    second.shutdown();
  });
});

// ENC-1891 — DIAGNOSTIC / TEST ONLY: the merged keyed state, read back through
// the real wasm, equals an independent model of the per-key merge (the higher
// watermark wins; arrival order never decides) after an insert, a replace by a
// higher watermark, a lower-watermark no-op and a region. Keys stay exact
// (bigint) past 2^53; reading renders nothing and changes nothing.
describe("EngineHost diagnosticKeyedState (ENC-1891) — real wasm", () => {
  const BASE = 1764460800000000000n;
  const STEP = 100000000n;
  const BIG = (1n << 60n) + 1n; // odd: not representable as a double
  const kSchema = {
    name: "depth",
    fields: [{ name: "size", dtype: "STREAM_FIELD_DTYPE_FLOAT32" }],
    live: true,
    bufferId: 11,
    recordLayout: "STREAM_RECORD_LAYOUT_KEYED",
    keys: [
      {
        name: "time",
        dtype: "STREAM_KEY_DTYPE_INT64",
        kind: "STREAM_KEY_KIND_ORDERED",
        eventTime: true,
        encoding: {
          form: "STREAM_KEY_ENCODING_FORM_COMPACT",
          compact: { base: { int64Value: BASE.toString() }, step: { int64Value: STEP.toString() }, countDtype: "STREAM_KEY_COUNT_DTYPE_INT32" },
        },
      },
      { name: "price", dtype: "STREAM_KEY_DTYPE_FLOAT64", kind: "STREAM_KEY_KIND_ORDERED", encoding: {} },
      { name: "level", dtype: "STREAM_KEY_DTYPE_INT64", kind: "STREAM_KEY_KIND_ORDERED", encoding: {} },
    ],
  };
  const kManifest = {
    version: "dc-manifest/1",
    id: "enc1891",
    data: {
      sources: [
        { id: "book", type: "stream", stream: "depth", keys: ["time", "price", "level"], fields: ["size"], consume: "latestPerBucket" },
      ],
    },
    scales: [
      { id: "sx", type: "linear", domain: [99, 101], range: "width" },
      { id: "sy", type: "linear", range: "height" },
    ],
    marks: [{ id: "pts", type: "point", from: "book", encoding: { x: { scale: "sx", field: "price" }, y: { scale: "sy", field: "size" } } }],
    fit: [{ type: "fit.fixed@1", scale: "sy", min: 0, max: 20 }],
    follow: { type: "follow.live@1" },
  };
  type Rec = { n: number; price: number; level: bigint; size: number; wm: bigint };
  // KEYED records: [time i32 step][price f64][level i64][size f32][watermark i64].
  function records(rs: Rec[]): Uint8Array {
    const stride = 4 + 8 + 8 + 4 + 8;
    const b = new Uint8Array(rs.length * stride);
    const dv = new DataView(b.buffer);
    rs.forEach((r, i) => {
      const o = i * stride;
      dv.setInt32(o, r.n, true);
      dv.setFloat64(o + 4, r.price, true);
      dv.setBigInt64(o + 12, r.level, true);
      dv.setFloat32(o + 20, r.size, true);
      dv.setBigInt64(o + 24, r.wm, true);
    });
    return b;
  }
  function frame(rs: Rec[]): Uint8Array {
    const p = records(rs);
    const f = new Uint8Array(13 + p.length);
    const dv = new DataView(f.buffer);
    dv.setUint8(0, 1);
    dv.setUint32(1, 11, true);
    dv.setUint32(5, 0, true);
    dv.setUint32(9, p.length, true);
    f.set(p, 13);
    return f;
  }
  // The reference: per (time ns, price, level) the record with the HIGHEST
  // watermark (the first on a tie); `arrival` is the falsified rule.
  class Ref {
    m = new Map<string, { t: bigint; price: number; level: bigint; wm: bigint; size: number }>();
    constructor(private arrival = false) {}
    add(rs: Rec[]) {
      for (const r of rs) {
        const t = BASE + BigInt(r.n) * STEP;
        const k = `${t}|${r.price}|${r.level}`;
        const held = this.m.get(k);
        if (!held || this.arrival || r.wm > held.wm) this.m.set(k, { t, price: r.price, level: r.level, wm: r.wm, size: Math.fround(r.size) });
      }
    }
    // Tuple order: time, then price, then level.
    rows() {
      const cmp = (a: bigint, b: bigint) => (a < b ? -1 : a > b ? 1 : 0);
      return [...this.m.values()]
        .sort((a, b) => cmp(a.t, b.t) || a.price - b.price || cmp(a.level, b.level))
        .map((v) => ({ key: [v.t, v.price, v.level], watermark: v.wm, fields: [v.size] }));
    }
  }
  function rowsOf(host: EngineHost) {
    const s = host.diagnosticKeyedState("depth");
    expect(s).not.toBeNull();
    expect(s!.sources).toHaveLength(1);
    expect(s!.sources[0].error).toBeUndefined();
    return s!.sources[0].rows;
  }

  it("matches the merge after insert, higher replace, lower no-op and region", async () => {
    const host = await readyHost();
    expect(host.registerStreamSchema(JSON.stringify(kSchema)).ok).toBe(true);
    expect(host.loadManifest(JSON.stringify(kManifest)).error).toBe("");
    const ref = new Ref();
    const arrival = new Ref(true);
    const empty = host.diagnosticKeyedState("depth")!;
    expect(empty.sources[0]).toMatchObject({
      source: "book",
      keys: [{ name: "time", dtype: "INT64" }, { name: "price", dtype: "FLOAT64" }, { name: "level", dtype: "INT64" }],
      fields: ["size"],
      rows: [],
    });

    // Insert.
    const a: Rec[] = [
      { n: 2, price: 100.25, level: 7n, size: 3.5, wm: 10n },
      { n: 1, price: 99.5, level: BIG, size: 1.1, wm: 10n },
      { n: 1, price: 99.5, level: -BIG, size: 2, wm: 11n },
    ];
    expect(host.ingestFrame(frame(a)).ok).toBe(true);
    ref.add(a);
    arrival.add(a);
    expect(rowsOf(host)).toEqual(ref.rows());
    expect(rowsOf(host)[1].key[2]).toBe(BIG); // exact past 2^53
    expect(typeof rowsOf(host)[0].watermark).toBe("bigint");

    // Replace by a higher watermark.
    const b: Rec[] = [{ n: 2, price: 100.25, level: 7n, size: 9, wm: 20n }];
    expect(host.ingestFrame(frame(b)).ok).toBe(true);
    ref.add(b);
    arrival.add(b);
    expect(rowsOf(host)).toEqual(ref.rows());

    // A lower and an equal watermark change nothing.
    const before = rowsOf(host);
    const c: Rec[] = [
      { n: 2, price: 100.25, level: 7n, size: 1, wm: 19n },
      { n: 1, price: 99.5, level: BIG, size: 6, wm: 10n },
    ];
    expect(host.ingestFrame(frame(c)).ok).toBe(true);
    ref.add(c);
    arrival.add(c);
    expect(rowsOf(host)).toEqual(before);
    expect(rowsOf(host)).toEqual(ref.rows());
    expect(rowsOf(host)).not.toEqual(arrival.rows()); // the comparison can fail

    // A region merges the same way: new keys, a higher replace, a lower loser.
    const d: Rec[] = [
      { n: 0, price: 101, level: 1n, size: 8, wm: 5n },
      { n: 1, price: 99.5, level: -BIG, size: 12, wm: 30n },
      { n: 2, price: 100.25, level: 7n, size: 0.5, wm: 9n },
      { n: 3, price: 99.75, level: 2n, size: 6.5, wm: 1n },
    ];
    expect(host.ingestRegionRanges("depth", [], records(d)).ok).toBe(true);
    ref.add(d);
    expect(rowsOf(host)).toEqual(ref.rows());
    host.shutdown();
  });

  it("is read-only: renders nothing, changes nothing, and waits for queued calls", async () => {
    const host = await readyHost();
    expect(host.registerStreamSchema(JSON.stringify(kSchema)).ok).toBe(true);
    expect(host.loadManifest(JSON.stringify(kManifest)).error).toBe("");
    expect(host.ingestFrame(frame([{ n: 1, price: 100, level: 3n, size: 4, wm: 1n }])).ok).toBe(true);
    const core = (host as unknown as { core: { render: (...a: unknown[]) => unknown } }).core;
    let renders = 0;
    const realRender = core.render.bind(core);
    core.render = (...args: unknown[]) => {
      renders++;
      return realRender(...args);
    };
    const s1 = JSON.stringify(host.diagnosticKeyedState("depth"), (_k, v) => (typeof v === "bigint" ? v.toString() : v));
    const s2 = JSON.stringify(host.diagnosticKeyedState("depth"), (_k, v) => (typeof v === "bigint" ? v.toString() : v));
    expect(s1).toBe(s2);
    expect(renders).toBe(0);
    // Mid-render it cannot read, and a queued call is not yet state.
    setRendering(host, true);
    expect(host.diagnosticKeyedState("depth")).toBeNull();
    expect(host.ingestFrame(frame([{ n: 2, price: 100, level: 3n, size: 5, wm: 1n }])).deferred).toBe(true);
    setRendering(host, false);
    expect(host.diagnosticKeyedState("depth")).toBeNull(); // still queued
    drain(host);
    expect(host.diagnosticKeyedState("depth")!.sources[0].rows).toHaveLength(2);
    expect(host.diagnosticKeyedState("nope")).toEqual({ stream: "nope", sources: [] });
    host.shutdown();
  });
});
