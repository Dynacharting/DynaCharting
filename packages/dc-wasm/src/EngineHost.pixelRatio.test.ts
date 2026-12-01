// ENC-1812 — EngineHost.setPixelRatio forwards to the core's ENC-1696 pixel
// ratio, queued on the manifest path. Against the REAL shipped wasm (no GPU:
// `render` resolves -2 but records the surface size, so the layout and the
// guides resolve — the trick EngineHost.font.test.ts and validate-node.mjs use).
//
// What it proves, on an 800x600 device-px surface:
//   - at ratio 2 the axis gutter is 128 device px (64 layout px) and every
//     tick-label glyph is twice as tall as at ratio 1 — text and furniture at
//     their physical size;
//   - at ratio 1 the render bytes are identical to a host that never called it;
//   - a call made while a render is in flight is queued, applied after the
//     loadManifest queued before it, and reported through onManifestResult;
//   - a ratio outside (0, 16] is refused by name and changes nothing.

import { describe, it, expect } from "vitest";
import { readFileSync } from "node:fs";
import { resolve, dirname } from "node:path";
import { fileURLToPath } from "node:url";
import { EngineHost, type ManifestOutcome } from "./EngineHost";
import type { DcEngineHostFactory, DcEngineHostInstance } from "./wasm";

const here = dirname(fileURLToPath(import.meta.url));
const fontBytes = new Uint8Array(readFileSync(resolve(here, "../../../third_party/test_font.ttf")));

const realFactory: DcEngineHostFactory = async (o) => {
  const mod = (await import("../wasm/dc_engine_host.js")) as { default: DcEngineHostFactory };
  return mod.default(o);
};

const W = 800;
const H = 600;
const BASE = 0x70000000;
const GUIDE_BASE = BASE + 0x00400000;
const GUIDE_END = BASE + 0x00800000;
const FONT_SRC = "fonts/test_font.ttf";

const MANIFEST = JSON.stringify({
  version: "dc-manifest/1",
  id: "enc1812",
  data: { sources: [{ id: "s", columns: { t: { dtype: "f32" }, v: { dtype: "f32" } } }] },
  layout: { type: "pane" },
  scales: [
    { id: "x", type: "linear", domainFrom: { data: "s", field: "t" }, range: [-1, 1] },
    { id: "y", type: "linear", range: [-1, 1] },
  ],
  marks: [
    { id: "ln", type: "line", from: "s", encoding: { x: { scale: "x", field: "t" }, y: { scale: "y", field: "v" } } },
  ],
  fit: [{ type: "lifetime", scale: "y" }],
  axes: [{ type: "axis.y@1", scale: "y" }],
  font: { type: "resource", src: FONT_SRC },
});

const cols = {
  t: Array.from({ length: 60 }, (_, i) => i),
  v: Array.from({ length: 60 }, (_, i) => 100 + 5 * Math.sin(0.3 * i)),
};

type Rig = { host: EngineHost; core: DcEngineHostInstance; outcomes: ManifestOutcome[] };

async function rig(): Promise<Rig> {
  const outcomes: ManifestOutcome[] = [];
  const host = new EngineHost({
    factory: realFactory,
    onManifestResult: (o) => outcomes.push(o),
    resolveFont: async () => fontBytes,
  });
  host.init({ getContext: () => null } as unknown as HTMLCanvasElement);
  await host.whenReady();
  const core = (host as unknown as { core: DcEngineHostInstance }).core;
  return { host, core, outcomes };
}

function setRendering(host: EngineHost, on: boolean) {
  (host as unknown as { rendering: boolean }).rendering = on;
}

function drain(host: EngineHost) {
  (host as unknown as { drainManifest: () => void }).drainManifest();
}

async function fontLoaded(r: Rig) {
  for (let i = 0; i < 50 && !r.outcomes.some((o) => o.op === "manifestFont"); i++) {
    await new Promise((res) => setTimeout(res, 0));
  }
  expect(r.outcomes.find((o) => o.op === "manifestFont")).toMatchObject({ ok: true });
}

type Drawn = {
  paneXMin: number;
  labels: Float32Array;
  lines: Float32Array;
  markLineWidth: number;  // ENC-1813: the DATA line's draw-item lineWidth, device px
  warnings: string[];
  scene: string;
};

// Lay out at W x H device px, feed the view, and read what the renderer draws.
async function drawn(r: Rig): Promise<Drawn> {
  await r.core.render(W, H);
  const ing = r.core.ingestColumns("s", cols);
  expect(ing.ok, ing.error).toBe(true);
  await r.core.render(W, H);
  const doc = JSON.parse(r.core.getSceneDocument(false)) as {
    panes?: Record<string, { region: { clipXMin: number } }>;
    drawItems?: Record<string, { pipeline: string; geometryId: number; lineWidth?: number }>;
    geometries?: Record<string, { vertexBufferId: number }>;
  };
  const bytesOf = (pipeline: string) => {
    const e = Object.entries(doc.drawItems ?? {}).find(
      ([id, d]) => Number(id) >= GUIDE_BASE && Number(id) < GUIDE_END && d.pipeline === pipeline,
    );
    expect(e, `a ${pipeline} guide item`).toBeDefined();
    const geo = doc.geometries![String(e![1].geometryId)];
    // A live heap view: copy it before the next call.
    return new Float32Array(Uint8Array.from(r.core.getRenderBufferBytes(geo.vertexBufferId)).buffer);
  };
  // ENC-1813: the data mark lives below the guide range.
  const mark = Object.entries(doc.drawItems ?? {}).find(
    ([id, d]) => Number(id) >= BASE && Number(id) < GUIDE_BASE && d.pipeline === "lineAA@1",
  );
  expect(mark, "the data line's draw item").toBeDefined();
  return {
    markLineWidth: mark![1].lineWidth ?? 1,
    paneXMin: doc.panes![String(BASE + 1)].region.clipXMin,
    labels: bytesOf("textSDF@1"),
    lines: bytesOf("lineAA@1"),
    warnings: JSON.parse(r.core.guideWarnings()) as string[],
    // The whole scene (panes, transforms, draw items + styles, buffer sizes)
    // plus every render buffer's bytes — data marks included.
    scene:
      r.core.getSceneDocument(false) +
      Object.values(doc.geometries ?? {})
        .map((g) => Array.from(r.core.getRenderBufferBytes(g.vertexBufferId)).join(","))
        .join("|"),
  };
}

// Tallest glyph quad (glyph8: x0 y0 x1 y1 u0 v0 u1 v1), in device px.
function tallestGlyphPx(f: Float32Array): number {
  let h = 0;
  for (let i = 0; i + 7 < f.length; i += 8) h = Math.max(h, Math.abs(f[i + 3] - f[i + 1]));
  return (h * H) / 2;
}

async function viewAt(ratio: number | null): Promise<Drawn> {
  const r = await rig();
  if (ratio !== null) expect(r.host.setPixelRatio(ratio)).toMatchObject({ op: "setPixelRatio", ok: true, deferred: false });
  expect(r.host.loadManifest(MANIFEST)).toMatchObject({ ok: true });
  await fontLoaded(r);
  const d = await drawn(r);
  r.host.shutdown();
  return d;
}

describe("EngineHost.setPixelRatio (ENC-1812) — real wasm", () => {
  it("ratio 2 draws the gutter and the labels at twice the device px; ratio 1 is unchanged", async () => {
    const never = await viewAt(null);
    const one = await viewAt(1);
    const two = await viewAt(2);

    for (const d of [never, one, two]) {
      expect(d.warnings).toEqual([]);
      expect(d.labels.length).toBeGreaterThanOrEqual(8 * 4);  // several glyphs: not vacuous
    }

    // Ratio 1 changes nothing: the same bytes the renderer would draw.
    expect(one.paneXMin).toBe(never.paneXMin);
    expect(Array.from(one.labels)).toEqual(Array.from(never.labels));
    expect(Array.from(one.lines)).toEqual(Array.from(never.lines));
    expect(one.scene).toBe(never.scene);
    expect(two.scene).not.toBe(never.scene);  // the comparison can tell

    // The y axis gutter: 64 layout px = 64 device px at 1, 128 at 2.
    const gutterPx = (d: Drawn) => ((d.paneXMin + 1) * W) / 2;
    expect(gutterPx(one)).toBeCloseTo(64, 4);
    expect(gutterPx(two)).toBeCloseTo(128, 4);

    // Label glyphs are twice as tall in device px — the same physical size.
    const g1 = tallestGlyphPx(one.labels);
    const g2 = tallestGlyphPx(two.labels);
    expect(g1).toBeGreaterThan(4);
    expect(g2 / g1).toBeCloseTo(2, 2);

    // ENC-1813: the DATA line keeps its physical width too — 1 layout px is
    // 1 device px at ratio 1 and 2 at ratio 2 (the axes beside it already did).
    expect(never.markLineWidth).toBe(1);
    expect(one.markLineWidth).toBe(1);
    expect(two.markLineWidth).toBe(2 * one.markLineWidth);
  });

  it("a live ratio change restyles the data line without re-encoding it (ENC-1813)", async () => {
    const r = await rig();
    expect(r.host.loadManifest(MANIFEST)).toMatchObject({ ok: true });
    await fontLoaded(r);
    const before = await drawn(r);
    expect(before.markLineWidth).toBe(1);
    const markBytes = () => {
      const doc = JSON.parse(r.core.getSceneDocument(false)) as {
        drawItems: Record<string, { pipeline: string; geometryId: number; lineWidth?: number }>;
        geometries: Record<string, { vertexBufferId: number }>;
      };
      const [, d] = Object.entries(doc.drawItems).find(
        ([id, d]) => Number(id) >= BASE && Number(id) < GUIDE_BASE && d.pipeline === "lineAA@1",
      )!;
      const buf = doc.geometries[String(d.geometryId)].vertexBufferId;
      return { lineWidth: d.lineWidth ?? 1, bytes: Array.from(r.core.getRenderBufferBytes(buf)).join(",") };
    };
    const a = markBytes();
    expect(r.host.setPixelRatio(2)).toMatchObject({ op: "setPixelRatio", ok: true, deferred: false });
    await r.core.render(W, H);
    const b = markBytes();
    expect(b.lineWidth).toBe(2);
    expect(b.bytes).toBe(a.bytes);  // restyled, not re-encoded
    r.host.shutdown();
  });

  it("queued mid-render, it is applied after the loadManifest queued before it", async () => {
    const r = await rig();
    setRendering(r.host, true);
    expect(r.host.loadManifest(MANIFEST)).toMatchObject({ op: "loadManifest", ok: true, deferred: true });
    expect(r.host.setPixelRatio(2)).toEqual({ op: "setPixelRatio", ok: true, error: "", deferred: true });
    expect(r.host.manifestQueueStats().queuedOps).toBe(2);
    setRendering(r.host, false);
    drain(r.host);
    expect(r.outcomes.filter((o) => o.op !== "manifestFont").map((o) => [o.op, o.ok])).toEqual([
      ["loadManifest", true],
      ["setPixelRatio", true],
    ]);
    await fontLoaded(r);
    const d = await drawn(r);
    expect(((d.paneXMin + 1) * W) / 2).toBeCloseTo(128, 4);
    r.host.shutdown();
  });

  it("called before the module is ready, it is buffered and applied on ready", async () => {
    const outcomes: ManifestOutcome[] = [];
    const host = new EngineHost({
      factory: realFactory,
      onManifestResult: (o) => outcomes.push(o),
      resolveFont: async () => fontBytes,
    });
    expect(host.setPixelRatio(2)).toEqual({ op: "setPixelRatio", ok: true, error: "", deferred: true });
    expect(host.loadManifest(MANIFEST)).toMatchObject({ op: "loadManifest", deferred: true });
    host.init({ getContext: () => null } as unknown as HTMLCanvasElement);
    await host.whenReady();
    const r: Rig = { host, core: (host as unknown as { core: DcEngineHostInstance }).core, outcomes };
    expect(outcomes.filter((o) => o.op !== "manifestFont").map((o) => [o.op, o.ok])).toEqual([
      ["setPixelRatio", true],
      ["loadManifest", true],
    ]);
    await fontLoaded(r);
    const d = await drawn(r);
    expect(((d.paneXMin + 1) * W) / 2).toBeCloseTo(128, 4);
    host.shutdown();
  });

  it("a ratio outside (0, 16] is refused by name and changes nothing", async () => {
    const r = await rig();
    for (const bad of [0, -1, 17, Number.NaN, Number.POSITIVE_INFINITY]) {
      const out = r.host.setPixelRatio(bad);
      expect(out).toMatchObject({ op: "setPixelRatio", ok: false, deferred: false });
      expect(out.error).toMatch(/setPixelRatio: the ratio must be a finite number in \(0, 16\]/);
    }
    r.host.loadManifest(MANIFEST);
    await fontLoaded(r);
    const d = await drawn(r);
    expect(((d.paneXMin + 1) * W) / 2).toBeCloseTo(64, 4);
    r.host.shutdown();
  });
});
