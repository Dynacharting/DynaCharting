// ENC-1873: every browser pick trapped ("memory access out of bounds").
//
// core.pick() suspends under ASYNCIFY exactly as core.render() does, and while
// ANY suspending call is in flight nothing may enter the core: Embind hands
// every call made in that window Asyncify.whenDone(), which steals the
// suspended call's promise, and a second suspending call corrupts the rewind.
// The host's single-flight gate (`rendering`) was taken by render() only, so a
// pick let the rAF tick start a render and the page call playState() mid-pick.
// In Chrome the page's tick got a Promise back from playState() and the pick's
// rewind trapped.
//
// The fake core models that rule: every method throws if it is entered while a
// suspending call is in flight, and the test decides when each one resolves.
// It also checks the pick's row: the presented canvas is the readback
// row-flipped (DC-L05), so a pick at presented (x, y) must read row h-1-y.
//
// ENC-1881: a pick reports the rest of the C++ DawnPickResult — the hit
// instance (a manifest mark's row) and the durable row id — read from the core
// after the pick resolves, while the gate is still held.

import { describe, it, expect, vi, afterEach } from "vitest";
import { EngineHost, pointerCell } from "./EngineHost";
import { EventSurface } from "./interaction/EventSurface";
import { canvasLayoutBox } from "./interaction/layoutBox";

type Pending = { resolve: (v: number) => void; reject: (e: unknown) => void };
type PickPending = Pending & {
  /** Resolve the pick with the instance and row id the core then reports. */
  hit: (id: number, instanceIndex: number, rowId: number) => void;
};

function harness(w = 300, h = 200) {
  let inFlight = 0;
  const reentries: string[] = [];
  const picks: Array<{ args: number[] } & PickPending> = [];
  // The core's last pick result: `pick` overwrites it, a miss included.
  const last = { instanceIndex: -1, rowId: -1 };
  const renders: Pending[] = [];
  const guard = (name: string) => {
    if (inFlight > 0) reentries.push(name);
  };
  const suspend = (name: string, push: (p: Pending) => void) => {
    guard(name);
    inFlight++;
    return new Promise<number>((resolve, reject) => {
      push({
        resolve: (v) => {
          inFlight--;
          resolve(v);
        },
        reject: (e) => {
          inFlight--;
          reject(e);
        },
      });
    });
  };
  const fakeCore = {
    pick: (...args: number[]) => {
      last.instanceIndex = -1;
      last.rowId = -1;
      return suspend("pick", (p) =>
        picks.push({
          args,
          ...p,
          hit: (id, instanceIndex, rowId) => {
            last.instanceIndex = instanceIndex;
            last.rowId = rowId;
            p.resolve(id);
          },
        }),
      );
    },
    pickInstanceIndex: () => {
      guard("pickInstanceIndex");
      return last.instanceIndex;
    },
    pickRowId: () => {
      guard("pickRowId");
      return last.rowId;
    },
    render: () => suspend("render", (p) => renders.push(p)),
    playState: () => {
      guard("playState");
      return { frame: 0 };
    },
    renderMessage: () => "",
    framebufferWidth: () => 0,
    framebufferHeight: () => 0,
    framebuffer: () => new Uint8Array(0),
    stats: () => ({
      renderCpuMs: 0,
      readbackMs: 0,
      drawCalls: 0,
      ingestedBytesThisFrame: 0,
      uploadedBytesThisFrame: 0,
      activeBuffers: 0,
    }),
    dispose: () => {},
    delete: () => {},
  };
  const host = new EngineHost();
  const hp = host as unknown as Record<string, unknown>;
  hp.core = fakeCore;
  hp.ready = true;
  hp.canvas = { width: w, height: h } as HTMLCanvasElement;
  hp.ctx2d = { putImageData: () => {}, drawImage: () => {} };
  return { host, hp, picks, renders, reentries };
}

const flush = () => new Promise((r) => setTimeout(r, 0));

describe("EngineHost: a pick holds the single-flight gate (ENC-1873)", () => {
  it("nothing enters the core while a pick is suspended", async () => {
    const t = harness();
    const p = t.host.pickAsync(10, 20);
    await flush();
    expect(t.picks).toHaveLength(1);

    // The rAF tick's render and the page's sync reads must all stay out.
    await t.host.renderOnce();
    expect(t.renders).toHaveLength(0);
    expect(t.hp.frameDirty).toBe(true);
    expect(t.host.playState()).toBeNull();
    expect(t.reentries).toEqual([]);

    t.picks[0].resolve(1879048209);
    await expect(p).resolves.toEqual({ drawItemId: 1879048209, instanceIndex: null, rowId: null });
    // The gate is open again.
    expect(t.host.playState()).toEqual({ frame: 0 });
    void t.host.renderOnce();
    expect(t.renders).toHaveLength(1);
    expect(t.reentries).toEqual([]);
  });

  it("a pick asked for mid-render waits for the render", async () => {
    const t = harness();
    const r = t.host.renderOnce();
    expect(t.renders).toHaveLength(1);
    const p = t.host.pickAsync(10, 20);
    await flush();
    expect(t.picks).toHaveLength(0);

    t.renders[0].resolve(1);
    await r;
    await flush();
    expect(t.picks).toHaveLength(1);
    t.picks[0].resolve(0);
    await expect(p).resolves.toBeNull();
    expect(t.reentries).toEqual([]);
  });

  it("concurrent picks run one at a time, each with its own answer", async () => {
    const t = harness();
    const ps = [1, 2, 3].map((i) => t.host.pickAsync(i, i));
    for (let i = 0; i < 3; i++) {
      await flush();
      expect(t.picks).toHaveLength(i + 1);
      t.picks[i].resolve(100 + i);
    }
    const got = await Promise.all(ps);
    expect(got).toEqual([100, 101, 102].map((drawItemId) => ({ drawItemId, instanceIndex: null, rowId: null })));
    expect(t.picks.map((p) => p.args[2])).toEqual([1, 2, 3]);
    expect(t.reentries).toEqual([]);
  });

  it("a failed pick releases the gate", async () => {
    const t = harness();
    const p = t.host.pickAsync(1, 1);
    await flush();
    t.picks[0].reject(new Error("boom"));
    await expect(p).rejects.toThrow("boom");
    expect(t.host.playState()).toEqual({ frame: 0 });
  });

  it("a pick waiting for the gate resolves null on shutdown", async () => {
    const t = harness();
    void t.host.renderOnce();
    const p = t.host.pickAsync(1, 1);
    await flush();
    t.host.shutdown();
    await expect(p).resolves.toBeNull();
    expect(t.picks).toHaveLength(0);
  });
});

describe("EngineHost: picks do not starve the chart's frames (ENC-1873)", () => {
  it("a due frame renders after a pick, before the next waiting pick", async () => {
    const t = harness();
    t.hp.running = true;
    const a = t.host.pickAsync(1, 1);
    await flush();
    const b = t.host.pickAsync(2, 2); // waits behind a
    t.hp.frameDirty = true; // data arrived while a was suspended
    t.picks[0].resolve(0);
    await a;
    await flush();
    // The frame took the gate first; b is still waiting.
    expect(t.renders).toHaveLength(1);
    expect(t.picks).toHaveLength(1);
    t.renders[0].resolve(1);
    await flush();
    expect(t.picks).toHaveLength(2);
    t.picks[1].resolve(0);
    await b;
    expect(t.reentries).toEqual([]);
  });

  it("a pick suspended across shutdown settles into nothing", async () => {
    const t = harness();
    const p = t.host.pickAsync(1, 1);
    await flush();
    t.host.shutdown();
    // The gate is open for a re-init at once, not held by the orphaned pick.
    expect(t.hp.rendering).toBe(false);
    t.hp.ready = true;
    t.hp.core = { pick: () => Promise.resolve(5), pickInstanceIndex: () => 2, pickRowId: () => -1 };
    t.hp.canvas = { width: 300, height: 200 };
    const fresh = { drawItemId: 5, instanceIndex: 2, rowId: null };
    await expect(t.host.pickAsync(1, 1)).resolves.toEqual(fresh);
    // The old pick settles late: it neither answers nor overwrites lastPick.
    t.picks[0].resolve(99);
    await expect(p).resolves.toBeNull();
    expect(t.hp.lastPick).toEqual(fresh);
  });
});

describe("EngineHost: a pick reads the row under the presented pixel (ENC-1873)", () => {
  it("presented (x, y) picks readback row h-1-y (DC-L05), flooring to the pixel", async () => {
    const t = harness(300, 200);
    const p = t.host.pickAsync(10.4, 0);
    await flush();
    // ENC-1859: then the cell, x0 y0 x1 y1 — one pixel here (no layout size).
    expect(t.picks[0].args).toEqual([300, 200, 10, 199, 10, 199, 10, 199]);
    t.picks[0].resolve(7);
    await p;

    const q = t.host.pickAsync(299.7, 199.6); // the last half-pixel is still the last pixel
    await flush();
    expect(t.picks[1].args).toEqual([300, 200, 299, 0, 299, 0, 299, 0]);
    t.picks[1].resolve(0);
    await q;
  });
});

describe("EngineHost: a pick reports the row, not just the mark (ENC-1881)", () => {
  it("a hit carries the core's instance index and row id", async () => {
    const t = harness();
    const p = t.host.pickAsync(10, 20);
    await flush();
    t.picks[0].hit(1879048209, 7, 42);
    await expect(p).resolves.toEqual({ drawItemId: 1879048209, instanceIndex: 7, rowId: 42 });
    expect(t.reentries).toEqual([]);
    // The sync pick() hands back the same last-known result.
    expect(t.host.pick(10, 20)).toEqual({ drawItemId: 1879048209, instanceIndex: 7, rowId: 42 });
  });

  it("a manifest mark's row: instance index set, no durable row id (-1 -> null)", async () => {
    const t = harness();
    const p = t.host.pickAsync(10, 20);
    await flush();
    t.picks[0].hit(1879048209, 0, -1);
    await expect(p).resolves.toEqual({ drawItemId: 1879048209, instanceIndex: 0, rowId: null });
  });

  it("a mark with no per-instance pass reports the mark and no row", async () => {
    const t = harness();
    const p = t.host.pickAsync(10, 20);
    await flush();
    t.picks[0].hit(1879048209, -1, -1);
    await expect(p).resolves.toEqual({ drawItemId: 1879048209, instanceIndex: null, rowId: null });
  });

  it("concurrent picks each report their own row", async () => {
    const t = harness();
    const ps = [1, 2, 3].map((i) => t.host.pickAsync(i, i));
    for (let i = 0; i < 3; i++) {
      await flush();
      t.picks[i].hit(100 + i, 10 + i, -1);
    }
    expect(await Promise.all(ps)).toEqual(
      [0, 1, 2].map((i) => ({ drawItemId: 100 + i, instanceIndex: 10 + i, rowId: null })),
    );
    expect(t.reentries).toEqual([]);
  });

  it("the row is read before the gate opens, not under the frame that takes it", async () => {
    // Releasing a pick starts a due frame at once (ENC-1873), and core.render()
    // suspends: a read of the row after the release would enter the core
    // mid-render, the corruption the gate exists to prevent.
    const t = harness();
    t.hp.running = true;
    const p = t.host.pickAsync(10, 20);
    await flush();
    t.hp.frameDirty = true; // data arrived while the pick was suspended
    t.picks[0].hit(1879048209, 5, -1);
    await expect(p).resolves.toEqual({ drawItemId: 1879048209, instanceIndex: 5, rowId: null });
    expect(t.renders).toHaveLength(1); // the frame did take the gate on release
    expect(t.reentries).toEqual([]);
  });

  it("the sync pick() hands out a copy, not the host's own result", async () => {
    const t = harness();
    const p = t.host.pickAsync(10, 20);
    await flush();
    t.picks[0].hit(9, 3, -1);
    await p;
    const a = t.host.pick(10, 20)!;
    a.instanceIndex = 99;
    expect(t.host.pick(10, 20)).toEqual({ drawItemId: 9, instanceIndex: 3, rowId: null });
  });

  it("a miss is null, whatever the core held from an earlier hit", async () => {
    const t = harness();
    const a = t.host.pickAsync(1, 1);
    await flush();
    t.picks[0].hit(9, 4, 4);
    await a;
    const b = t.host.pickAsync(2, 2);
    await flush();
    t.picks[1].resolve(0);
    await expect(b).resolves.toBeNull();
    expect(t.host.pick(2, 2)).toBeNull();
  });
});

// ENC-1859: a pointer names a CSS pixel, which at devicePixelRatio d covers d x d
// canvas pixels; the pick is handed that whole cell so a 1 px dot or line lit
// anywhere in it can be clicked. (Which marks widen is the core's rule.)
describe("EngineHost: a pick covers the pointer's CSS pixel (ENC-1859)", () => {
  it("pointerCell: the canvas pixels one CSS pixel covers", () => {
    expect(pointerCell(10, 300, 300)).toEqual({ lo: 10, hi: 10 }); // ratio 1
    expect(pointerCell(10, 300, 0)).toEqual({ lo: 10, hi: 10 }); // no layout size
    expect(pointerCell(358, 600, 300)).toEqual({ lo: 358, hi: 359 }); // ratio 2
    expect(pointerCell(359, 600, 300)).toEqual({ lo: 358, hi: 359 }); // same CSS pixel
    expect(pointerCell(360, 600, 300)).toEqual({ lo: 360, hi: 361 }); // the next one
    expect(pointerCell(599.9, 600, 300)).toEqual({ lo: 598, hi: 599 }); // clamped to the edge
    // ratio 1.5: CSS pixel 1 covers [1.5, 3) -> canvas pixels 1 and 2.
    expect(pointerCell(1.5, 450, 300)).toEqual({ lo: 1, hi: 2 });
    expect(pointerCell(3, 450, 300)).toEqual({ lo: 3, hi: 4 }); // CSS 2 covers [3, 4.5)
  });

  it("every canvas pixel is in some CSS pixel's cell, at fractional ratios too", () => {
    // [css layout px, canvas backing px]: 1.1 and 1.25 with a rounded backing
    // size were the independent review's counterexamples (25 and 14 canvas
    // pixels no CSS pixel reached), plus 1.5, 1.75, 2.5, 3 and an exact 2.
    const sizes: Array<[number, number]> = [
      [640, 704], [1001, 1251], [1000, 1500], [997, 1745], [300, 750], [333, 999], [640, 1280],
    ];
    for (const [css, size] of sizes) {
      const reached = new Uint8Array(size);
      let wrong = 0;
      for (let cssX = 0; cssX < css; cssX++) {
        const v = (cssX * size) / css; // as EventSurface.pickPx scales offsetX
        const { lo, hi } = pointerCell(v, size, css);
        // Exactly the canvas pixels k overlapping [cssX, cssX + 1) CSS px, in
        // integers: k*css < (cssX+1)*size and (k+1)*css > cssX*size.
        const want0 = Math.floor((cssX * size) / css);
        const want1 = Math.ceil(((cssX + 1) * size) / css) - 1;
        if (lo !== want0 || hi !== Math.min(want1, size - 1)) wrong++;
        for (let k = lo; k <= hi; k++) reached[k] = 1;
      }
      expect({ css, size, wrong }).toEqual({ css, size, wrong: 0 });
      expect({ css, size, unreached: reached.indexOf(0) }).toEqual({ css, size, unreached: -1 });
    }
  });

  it("at ratio 2 the cell is the 2x2 block, its rows in readback order", async () => {
    const t = harness(600, 400);
    (t.hp.canvas as { clientWidth: number; clientHeight: number }).clientWidth = 300;
    (t.hp.canvas as { clientWidth: number; clientHeight: number }).clientHeight = 200;
    // CSS (179, 50) -> canvas (358, 100): presented rows 100..101 are readback
    // rows 299..298 (h-1-y), so the exact pixel is the cell's TOP readback row.
    const p = t.host.pickAsync(358, 100);
    await flush();
    expect(t.picks[0].args).toEqual([600, 400, 358, 299, 358, 298, 359, 299]);
    t.picks[0].resolve(0);
    await p;
  });
});

// ENC-1887: at a fractional devicePixelRatio the canvas's layout width is
// fractional (here widths in 1/64 px, e.g. 1282.40625 CSS px over 1603 canvas px
// at 1.25, so the expected cells are exact in integers) while clientWidth is an
// integer. These stub only the computed style (no rect, so no snapping). The pointer -> pick-pixel map
// (EventSurface.pickPx) and the pointer's cell (pickAsync's pointerCell) must
// both use the real width, or a click one CSS pixel beside a 1 px line picks
// it. Judged here by the REAL geometry: canvas pixel k covers CSS
// [k*css/size, (k+1)*css/size), so the cell of CSS pixel c must be exactly the
// canvas pixels overlapping [c, c+1) — computed in integers (css is a multiple
// of 1/64), never with the arithmetic under test.
describe("EngineHost + EventSurface: fractional layout width (ENC-1887)", () => {
  afterEach(() => vi.unstubAllGlobals());

  // [layout width in CSS px (a LayoutUnit), devicePixelRatio]
  const cases: Array<[number, number]> = [
    [1282.40625, 1.25], // the showcase canvas measured in ENC-1859
    [1001.59375, 1.25],
    [853.328125, 1.5], // 1280 / 1.5 as Chrome lays it out
    [640.40625, 1.5],
    [711.203125, 1.25], // the showcase canvas's height
  ];

  /** The canvas pixels CSS pixel c overlaps, in exact integers. */
  function realCell(c: number, css: number, size: number) {
    const css64 = Math.round(css * 64);
    const lo = Math.floor((c * size * 64) / css64);
    const hi = Math.min(size - 1, Math.ceil(((c + 1) * size * 64) / css64) - 1);
    return { lo, hi };
  }

  /** Map every pointer position (each CSS pixel, three sub-pixel offsets) the
   *  way the browser path does, and count cells that differ from the real one. */
  function sweep(css: number, dpr: number, model: "layout" | "clientWidth") {
    const size = Math.round(css * dpr);
    const clientW = Math.round(css);
    vi.stubGlobal("getComputedStyle", () =>
      model === "layout" ? { width: `${css}px`, height: `${css}px` } : { width: "auto", height: "auto" },
    );
    const canvas = { nodeType: 1, width: size, height: size, clientWidth: clientW, clientHeight: clientW };
    const surface = new EventSurface(
      Object.assign(canvas, { addEventListener: () => {}, removeEventListener: () => {} }) as never,
      { pickAsync: async () => null },
      {},
    );
    const pickPx = (surface as unknown as {
      pickPx: (e: object, p: { x: number; y: number }) => { x: number; y: number };
    }).pickPx.bind(surface);
    const cssSize = canvasLayoutBox(canvas)!.width; // what pickAsync passes to pointerCell
    let wrong = 0;
    let missedExact = 0;
    const reached = new Uint8Array(size);
    for (let c = 0; c < Math.ceil(css); c++) {
      for (const f of [0, 0.4, 0.8]) {
        const off = c + f;
        if (off >= css) continue;
        const { x } = pickPx({ offsetX: off, offsetY: off }, { x: off, y: off });
        const cell = pointerCell(x, size, cssSize);
        const want = realCell(c, css, size);
        if (cell.lo !== want.lo || cell.hi !== want.hi) wrong++;
        // The exact pick pixel is the canvas pixel under the pointer's point.
        if (Math.floor(x) !== Math.floor((off * size * 64) / Math.round(css * 64))) missedExact++;
        for (let k = cell.lo; k <= cell.hi; k++) reached[k] = 1;
      }
    }
    return { css, dpr, wrong, missedExact, unreached: reached.indexOf(0) };
  }

  it("every pointer cell is exactly the canvas pixels its CSS pixel covers", () => {
    for (const [css, dpr] of cases) {
      expect(sweep(css, dpr, "layout")).toEqual({ css, dpr, wrong: 0, missedExact: 0, unreached: -1 });
    }
  });

  it("control: the integer clientWidth model gets cells wrong at 1.25 and 1.5", () => {
    // The pre-ENC-1887 map. If this ever passes, the sweep above can no longer
    // tell the two models apart and proves nothing.
    // At 853.328125 / 1.5 the cells happen to coincide, but the exact pixel
    // drifts (258 positions); every case must fail on one or the other.
    const old = cases.map(([css, dpr]) => sweep(css, dpr, "clientWidth"));
    expect(old.filter((r) => r.wrong + r.missedExact === 0)).toEqual([]);
    expect(old[0].wrong).toBeGreaterThan(0); // the measured 1.25 canvas: cells too
  });

  it("snapped widths (device px / ratio): exact boundaries stay exact", () => {
    // canvasLayoutBox returns devicePx / dpr, so canvas pixel boundaries fall
    // on c * dpr — integers every 4 CSS px at 1.25 — computed in floating point
    // as c * size / (size / dpr), a hair either side. The slack in pointerCell's
    // span is what keeps the cell from taking in the neighbour's pixel: without
    // it 399 of these 7069 cells were wrong. Exact answer in integers, dpr = p/q.
    const cases: Array<[number, number, number]> = [
      [1604, 5, 4], [1603, 5, 4], [1250, 5, 4], [1280, 3, 2], [961, 3, 2], [1919, 7, 4], [1001, 11, 10],
    ];
    for (const [size, p, q] of cases) {
      const css = size / (p / q);
      let wrong = 0;
      for (let c = 0; c < Math.ceil(css); c++) {
        const cell = pointerCell(((c + 0.5) * size) / css, size, css);
        const lo = Math.floor((c * p) / q);
        const hi = Math.min(size - 1, Math.ceil(((c + 1) * p) / q) - 1);
        if (cell.lo !== lo || cell.hi !== hi) wrong++;
      }
      expect({ size, p, q, wrong }).toEqual({ size, p, q, wrong: 0 });
    }
  });

  it("snapped box at a fractional origin: the pointer picks the pixel painted under it", () => {
    // The model canvasLayoutBox implements: the image is painted from device
    // pixel round(L * dpr) over W device px, L its viewport left. A pointer at
    // device position p is over canvas pixel floor(p - d0). Judged with no
    // CSS-pixel grid at all: the exact pixel must be that one, and no pixel in
    // the cell may lie 1 CSS px (dpr device px) or more from the pointer. The
    // independent review measured size-only snapping failing this at 252 of 256
    // sub-pixel origins.
    let wrong = 0;
    let far = 0;
    let n = 0;
    for (const dpr of [1.25, 1.5]) {
      for (const L of [0, 0.3, 0.6, 0.85, 41, 41.2]) {
        const W = 400;
        const d0 = Math.round(L * dpr);
        const w = (d0 + W + 0.1) / dpr - L; // layout width: its end, device d0 + W + 0.1, rounds to d0 + W
        vi.stubGlobal("devicePixelRatio", dpr);
        vi.stubGlobal("getComputedStyle", () => ({ width: `${w}px`, height: `${w}px` }));
        const canvas = {
          nodeType: 1, width: W, height: W,
          getBoundingClientRect: () => ({ left: L, top: L, width: w, height: w }),
          addEventListener: () => {}, removeEventListener: () => {},
        };
        const surface = new EventSurface(canvas as never, { pickAsync: async () => null }, {});
        const pickPx = (surface as unknown as {
          pickPx: (e: object, p: { x: number; y: number }) => { x: number; y: number };
        }).pickPx.bind(surface);
        const box = canvasLayoutBox(canvas)!;
        expect(Math.round((L + w) * dpr) - d0).toBe(W);
        for (let j = 0; j < W; j++) {
          for (const f of [0.1, 0.5, 0.9]) {
            n++;
            const p = d0 + j + f; // device position
            const off = p / dpr - L; // offsetX: from the layout edge
            const { x } = pickPx({ offsetX: off, offsetY: off }, { x: off, y: off });
            if (Math.floor(x) !== j) wrong++;
            const cell = pointerCell(x, W, box.width);
            for (let k = cell.lo; k <= cell.hi; k++) {
              const gap = k > j ? k - (p - d0) : k < j ? p - d0 - (k + 1) : 0;
              if (gap >= dpr - 1e-9) far++;
            }
          }
        }
      }
    }
    expect({ n, wrong, far }).toEqual({ n, wrong: 0, far: 0 });
  });

  it("pickAsync hands the core the cell from the fractional width", async () => {
    // 1282.40625 x 711.203125 CSS px over 1603 x 889 at DPR 1.25. CSS pixel
    // 1279 covers canvas [1598.76, 1600.01) -> pixels 1598..1599; by the
    // clientWidth model (1282) it was [1599.25, 1600.50) -> 1599..1600, which
    // takes in pixel 1600 — CSS pixel 1280's — so a click one CSS pixel left
    // of a 1 px line at x 1600 hit it.
    vi.stubGlobal("getComputedStyle", () => ({ width: "1282.40625px", height: "711.203125px" }));
    const t = harness(1603, 889);
    Object.assign(t.hp.canvas as object, { nodeType: 1, clientWidth: 1282, clientHeight: 711 });
    const x = (1279 * 1603) / 1282.40625;
    const y = (10 * 889) / 711.203125;
    const p = t.host.pickAsync(x, y);
    await flush();
    const want = realCell(1279, 1282.40625, 1603);
    const wantY = realCell(10, 711.203125, 889);
    expect(want).toEqual({ lo: 1598, hi: 1599 });
    expect(pointerCell((1279 * 1603) / 1282, 1603, 1282)).toEqual({ lo: 1599, hi: 1600 }); // the old map
    expect(t.picks[0].args).toEqual([
      1603, 889, Math.floor(x), 889 - 1 - Math.floor(y),
      want.lo, 889 - 1 - wantY.hi, want.hi, 889 - 1 - wantY.lo,
    ]);
    t.picks[0].resolve(0);
    await p;
  });
});
