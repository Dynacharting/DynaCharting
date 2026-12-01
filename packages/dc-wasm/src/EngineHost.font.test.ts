// ENC-1796 — a manifest declares its font (`font.resource@1`); EngineHost
// resolves it and loads it into the core's glyph atlas, and the manifest's axis
// labels draw. Against the REAL shipped wasm (no GPU: `render` resolves -2 but
// records the surface size, so the layout and the guides resolve — the same
// trick validate-node.mjs uses).
//
// What it proves:
//   - an accepted loadManifest hands the declared `src` to resolveFont exactly
//     once, loads the bytes, reports op "manifestFont" ok, and the axes then
//     carry textSDF@1 label draw items with no guide warning;
//   - reloading the same manifest does not resolve the font again;
//   - a resolver failure / unparseable bytes are reported by name
//     (FontUnresolved / FontRejected), and the engine says it is waiting on
//     THAT font — never silently label-less;
//   - a manifest with axes and no font never calls the resolver, and the
//     engine names NoFont;
//   - a superseded resolution (another manifest loaded meanwhile) is dropped.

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

const FONT_SRC = "fonts/FiraSans-Regular.ttf";
const GUIDE_BASE = 0x70000000 + 0x00400000;
const GUIDE_END = 0x70000000 + 0x00800000;

function manifestWith(font: unknown, id = "enc1796") {
  const m: Record<string, unknown> = {
    version: "dc-manifest/1",
    id,
    data: { sources: [{ id: "s", columns: { t: { dtype: "timestamp" }, v: { dtype: "f32" } } }] },
    layout: { type: "pane" },
    scales: [
      { id: "x", type: "time", domainFrom: { data: "s", field: "t" }, range: [-1, 1] },
      { id: "y", type: "linear", range: [-1, 1] },
    ],
    marks: [
      { id: "ln", type: "line", from: "s", encoding: { x: { scale: "x", field: "t" }, y: { scale: "y", field: "v" } } },
    ],
    fit: [{ type: "lifetime", scale: "y" }],
    axes: [
      { type: "axis.x@1", scale: "x", title: "Time (UTC)" },
      { type: "axis.y@1", scale: "y" },
    ],
  };
  if (font) m.font = font;
  return JSON.stringify(m);
}

// 60 one-minute rows from 2026-12-01 09:30 UTC.
const t0 = Date.UTC(2026, 11, 1, 9, 30);
const cols = {
  t: Array.from({ length: 60 }, (_, i) => t0 + 60000 * i),
  v: Array.from({ length: 60 }, (_, i) => 100 + 5 * Math.sin(0.3 * i)),
};

type Rig = { host: EngineHost; core: DcEngineHostInstance; outcomes: ManifestOutcome[]; calls: string[] };

async function rig(resolveFont?: (src: string) => Promise<Uint8Array | ArrayBuffer>): Promise<Rig> {
  const outcomes: ManifestOutcome[] = [];
  const calls: string[] = [];
  const host = new EngineHost({
    factory: realFactory,
    onManifestResult: (o) => outcomes.push(o),
    resolveFont: resolveFont
      ? (src) => {
          calls.push(src);
          return resolveFont(src);
        }
      : undefined,
  });
  host.init({ getContext: () => null } as unknown as HTMLCanvasElement);
  await host.whenReady();
  const core = (host as unknown as { core: DcEngineHostInstance }).core;
  return { host, core, outcomes, calls };
}

/** Simulate an async render in flight (the guard renderOnce sets). */
function setRendering(host: EngineHost, on: boolean) {
  (host as unknown as { rendering: boolean }).rendering = on;
}

async function settle(r: Rig, n = 1) {
  for (let i = 0; i < 50 && r.outcomes.filter((o) => o.op === "manifestFont").length < n; i++) {
    await new Promise((res) => setTimeout(res, 0));
  }
}

// Lay the view out (surface size), feed it, and redraw the guides.
async function drawn(r: Rig) {
  await r.core.render(800, 600);
  const ing = r.core.ingestColumns("s", cols);
  expect(ing.ok, ing.error).toBe(true);
  await r.core.render(800, 600);
  const doc = JSON.parse(r.core.getSceneDocument(false)) as { drawItems?: Record<string, { pipeline: string }> };
  const guides = Object.entries(doc.drawItems ?? {})
    .filter(([id]) => Number(id) >= GUIDE_BASE && Number(id) < GUIDE_END)
    .map(([, d]) => d.pipeline);
  return { guides, warnings: JSON.parse(r.core.guideWarnings()) as string[] };
}

describe("EngineHost manifest font (ENC-1796) — real wasm", () => {
  it("resolves the declared font once, loads it, and the axes draw labels", async () => {
    const r = await rig(async () => fontBytes);
    expect(r.core.manifestFont()).toBe("");
    const out = r.host.loadManifest(manifestWith({ type: "resource", src: FONT_SRC }));
    expect(out).toMatchObject({ op: "loadManifest", ok: true });
    expect(r.core.manifestFont()).toBe(FONT_SRC);
    await settle(r);
    expect(r.calls).toEqual([FONT_SRC]);
    expect(r.outcomes.filter((o) => o.op === "manifestFont")).toEqual([
      { op: "manifestFont", ok: true, error: "", deferred: true, font: FONT_SRC },
    ]);
    expect(r.host.manifestFontStatus()).toEqual({ src: FONT_SRC, loaded: true, pending: false });

    const { guides, warnings } = await drawn(r);
    expect(guides).toContain("lineAA@1");
    expect(guides).toContain("textSDF@1");
    expect(warnings).toEqual([]);

    // The same manifest again: the font is already loaded, nothing is fetched.
    r.host.loadManifest(manifestWith({ type: "resource", src: FONT_SRC }));
    await new Promise((res) => setTimeout(res, 0));
    expect(r.calls).toEqual([FONT_SRC]);
    r.host.shutdown();
  });

  it("a resolver failure is reported by name and the engine says what it waits on", async () => {
    const r = await rig(async () => {
      throw new Error("404 Not Found");
    });
    r.host.loadManifest(manifestWith({ type: "resource", src: "nope.ttf" }));
    await settle(r);
    const f = r.outcomes.find((o) => o.op === "manifestFont")!;
    expect(f).toMatchObject({ ok: false, font: "nope.ttf" });
    expect(f.error).toMatch(/^FontUnresolved: font 'nope\.ttf' could not be resolved: 404 Not Found/);
    const { guides, warnings } = await drawn(r);
    expect(guides).toContain("lineAA@1");
    expect(guides).not.toContain("textSDF@1");
    expect(warnings).toHaveLength(2);
    for (const w of warnings) expect(w).toMatch(/no font is loaded yet.*'nope\.ttf'/);
    r.host.shutdown();
  });

  it("bytes the atlas cannot parse are FontRejected", async () => {
    const r = await rig(async () => new Uint8Array([1, 2, 3, 4]));
    r.host.loadManifest(manifestWith({ type: "resource", src: "junk.ttf" }));
    await settle(r);
    const f = r.outcomes.find((o) => o.op === "manifestFont")!;
    expect(f).toMatchObject({ ok: false, font: "junk.ttf" });
    expect(f.error).toMatch(/^FontRejected: font 'junk\.ttf'/);
    expect(r.host.manifestFontStatus()).toEqual({ src: "junk.ttf", loaded: false, pending: false });
    r.host.shutdown();
  });

  it("a failure with no onManifestResult lands on getLastErrors", async () => {
    const host = new EngineHost({ factory: realFactory, resolveFont: async () => Promise.reject(new Error("offline")) });
    host.init({ getContext: () => null } as unknown as HTMLCanvasElement);
    await host.whenReady();
    host.loadManifest(manifestWith({ type: "resource", src: "x.ttf" }));
    for (let i = 0; i < 50 && host.getLastErrors().length === 0; i++) await new Promise((res) => setTimeout(res, 0));
    expect(host.getLastErrors()).toContainEqual(
      expect.objectContaining({ code: "FONT_UNRESOLVED", message: expect.stringMatching(/FontUnresolved.*offline/) }),
    );
    host.shutdown();
  });

  it("axes and no declared font: no resolve, and the engine names NoFont", async () => {
    const r = await rig(async () => fontBytes);
    r.host.loadManifest(manifestWith(null));
    await new Promise((res) => setTimeout(res, 0));
    expect(r.calls).toEqual([]);
    expect(r.host.manifestFontStatus()).toEqual({ src: "", loaded: false, pending: false });
    const { guides, warnings } = await drawn(r);
    expect(guides).not.toContain("textSDF@1");
    expect(warnings).toHaveLength(2);
    for (const w of warnings) expect(w).toMatch(/NoFont/);
    r.host.shutdown();
  });

  it("a manifest font buffered behind a render and superseded by a manual loadFont is reported, not stranded", async () => {
    let release!: (b: Uint8Array) => void;
    const r = await rig(
      () =>
        new Promise<Uint8Array>((res) => {
          release = res;
        }),
    );
    r.host.loadManifest(manifestWith({ type: "resource", src: FONT_SRC }));
    await new Promise((res) => setTimeout(res, 0));
    setRendering(r.host, true);
    release(fontBytes);  // resolves mid-render: buffered
    await new Promise((res) => setTimeout(res, 0));
    r.host.loadFont(fontBytes);  // the app's own font, before the flush
    await settle(r);
    const f = r.outcomes.filter((o) => o.op === "manifestFont");
    expect(f).toHaveLength(1);
    expect(f[0]).toMatchObject({ ok: false, font: FONT_SRC });
    expect(f[0].error).toMatch(/^FontSuperseded/);
    setRendering(r.host, false);
    expect(r.host.manifestFontStatus()).toEqual({ src: FONT_SRC, loaded: false, pending: false });
    // Not stranded: the same manifest again resolves its font again.
    r.host.loadManifest(manifestWith({ type: "resource", src: FONT_SRC }));
    await new Promise((res) => setTimeout(res, 0));
    release(fontBytes);  // the second resolve
    await settle(r, 2);
    expect(r.calls).toEqual([FONT_SRC, FONT_SRC]);
    expect(r.host.manifestFontStatus()).toEqual({ src: FONT_SRC, loaded: true, pending: false });
    r.host.shutdown();
  });

  it("a rejected manifest font leaves the host's own text path working", async () => {
    const r = await rig(async () => new Uint8Array([1, 2, 3, 4]));
    expect(r.host.loadFont(fontBytes)).toBe(true);
    const before = r.core.measureText("10:30", 0.05, 1);
    expect(before.glyphCount).toBe(5);
    r.host.loadManifest(manifestWith({ type: "resource", src: "junk.ttf" }));
    await settle(r);
    expect(r.outcomes.find((o) => o.op === "manifestFont")?.error).toMatch(/^FontRejected/);
    expect(r.core.measureText("10:30", 0.05, 1).glyphCount).toBe(5);
    r.host.shutdown();
  });

  it("a resolution superseded by another manifest is dropped", async () => {
    let release!: (b: Uint8Array) => void;
    const r = await rig(
      (src) =>
        src === "slow.ttf"
          ? new Promise<Uint8Array>((res) => {
              release = res;
            })
          : Promise.resolve(fontBytes),
    );
    r.host.loadManifest(manifestWith({ type: "resource", src: "slow.ttf" }, "a"));
    r.host.loadManifest(manifestWith({ type: "resource", src: FONT_SRC }, "b"));
    await settle(r);
    release(new Uint8Array([9, 9, 9]));  // would be FontRejected — but it is stale
    await new Promise((res) => setTimeout(res, 0));
    const fonts = r.outcomes.filter((o) => o.op === "manifestFont");
    expect(fonts).toEqual([{ op: "manifestFont", ok: true, error: "", deferred: true, font: FONT_SRC }]);
    expect(r.host.manifestFontStatus()).toMatchObject({ src: FONT_SRC, loaded: true });
    r.host.shutdown();
  });
});
