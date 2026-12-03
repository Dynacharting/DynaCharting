/* packages/dc-wasm/src/EngineHost.ts — ENC-506 (P6.5)
 *
 * The WASM-backed EngineHost. Presents the SAME public API as
 * @repo/engine-host's EngineHost (the WebGL2 prototype) so customer-layer can
 * swap `import { EngineHost } from "@repo/engine-host"` for
 * `from "@repo/dc-wasm"` with near-zero change (ENC-507).
 *
 * Internally it loads the dc_engine_host WASM module (DcCore + the full Dawn
 * renderer on emdawnwebgpu) and routes:
 *   init(canvas)            -> load + instantiate WASM, bind the canvas (JS-side)
 *   applyControl(jsonOrObj) -> DcEngineHost.applyControl(jsonText)
 *   applyDataBatch(buffer)  -> DcEngineHost.applyDataBatch(bytes)
 *   enqueueData(buffer)     -> queue, drained into applyDataBatch on render
 *   render frame            -> DcEngineHost.render(w,h) + blit framebuffer -> canvas
 *   pick(x,y)               -> DcEngineHost.pick(w,h,x,y, + the pointer's cell, ENC-1859)
 *                              -> { drawItemId, instanceIndex, rowId } | null
 *   getStats()              -> DcEngineHost.stats() + JS-queue counters
 *
 * CANVAS BINDING: the WASM renderer renders OFFSCREEN and reads the framebuffer
 * back; this class blits those bytes onto the caller-provided <canvas>'s 2D
 * context via putImageData (the proven dc_webgpu_all path). The external canvas
 * is owned by JS — the WASM module never creates its own.
 *
 * ASYNC NOTE: init(), render and pick are ASYNC under the hood (WASM device
 * acquisition + GPU readback SUSPEND via ASYNCIFY). The engine-host TS API is
 * synchronous, so we keep the SAME synchronous SIGNATURES (init/start/pick
 * return synchronously) and drive the async WASM work on an internal queue:
 *   - init(canvas) kicks off async module load; the render loop and queued
 *     commands wait for it (commands are buffered until ready).
 *   - pick(x,y) returns the LAST KNOWN pick synchronously and refreshes
 *     asynchronously (documented divergence — see pick()).
 * Where a method has no WASM equivalent yet it is a documented stub that keeps
 * the contract (it never throws).
 */

import { PIPELINES, PipelineId, PipelineSpec } from "./pipelines";
import {
  loadDcEngineHost,
  type DcEngineHostFactory,
  type DcEngineHostInstance,
  type DcEngineHostModule,
  type DcRegionResult,
} from "./wasm";
import {
  DEFAULT_THUMB_W,
  DEFAULT_THUMB_H,
  framebufferToThumbnailDataURL,
  type ThumbnailCanvasFactory,
} from "./thumbnail";
import { EventSurface, type EventSurfaceOptions } from "./interaction/EventSurface";
import { canvasLayoutBox } from "./interaction/layoutBox";

// ---- Public types: re-exported to match @repo/engine-host (retired), except ----
// ---- PickResult, which since ENC-1881 also carries the row ------------------
/**
 * A hit, or null for a miss. Mirrors the C++ `dc::DawnPickResult` (ENC-1881):
 *   - `drawItemId` — the hit DrawItem's full id (a manifest mark's id included).
 *   - `instanceIndex` — the hit instance within that DrawItem; for a manifest mark
 *     it is the hit ROW, in the source's shown rows in their sorted order. null
 *     (C++ -1) where the pick has no per-instance pass: line, candle and
 *     points@1 marks resolve the mark but not the row.
 *   - `rowId` — the durable source row id from the PickInstanceTable; null (C++
 *     -1) when none is registered, which is always the case for a manifest mark.
 */
export type PickResult = {
  drawItemId: number;
  instanceIndex: number | null;
  rowId: number | null;
} | null;

/**
 * ENC-1859: the canvas pixels, along one axis, that the CSS pixel holding
 * backing coordinate `v` covers — inclusive `[lo, hi]`, clamped to
 * `[0, size-1]`, always containing `floor(v)`. `size` is the canvas's backing
 * size and `cssSize` its layout size; with no layout size (0, or a canvas not
 * in a document) the ratio is 1 and the cell is the one pixel. At ratio 2 a
 * CSS pixel is two canvas pixels, at 1.5 one or two.
 */
export function pointerCell(v: number, size: number, cssSize: number): { lo: number; hi: number } {
  const p = Math.min(Math.max(Math.floor(v), 0), size - 1);
  if (!(cssSize > 0) || !(size > 0) || !Number.isFinite(size / cssSize)) return { lo: p, hi: p };
  // The CSS pixel holding v. A caller's v is (cssX * size) / cssSize in floating
  // point, which can land a hair below cssX (cssX 19 at 704 / 640 -> v / r =
  // 18.999999999999996) and name the previous CSS pixel, leaving canvas pixels
  // no CSS pixel reaches. A real pointer is never within 1e-6 CSS px of a
  // boundary short of it, so that much slack only undoes the rounding.
  const c = Math.floor((v * cssSize) / size + 1e-6);
  // Its canvas pixels: [c, c+1) CSS px is [c*size/cssSize, (c+1)*size/cssSize)
  // canvas px. Products first, so an integer boundary divides exactly; with a
  // fractional cssSize (ENC-1887: 1282.4 at DPR 1.25) a boundary can land a hair
  // either side of a whole canvas px, so the same 1e-6 slack keeps the cell from
  // taking in the neighbouring CSS pixel's canvas pixel.
  const lo = Math.max(0, Math.min(p, Math.floor((c * size) / cssSize + 1e-6)));
  const hi = Math.min(size - 1, Math.max(p, Math.ceil(((c + 1) * size) / cssSize - 1e-6) - 1));
  return { lo, hi };
}

export type EngineStats = {
  /** CPU wall-clock inside DawnSceneRenderer::render — the scene walk, the
   *  per-pipeline draw encoding and the render-pass submit. It is NOT the frame
   *  time, NOT a GPU time and NOT a frame budget: it excludes GPU execution,
   *  the framebuffer readback (see `readbackMs`) and the canvas blit.
   *
   *  ENC-1265 renamed this from `frameMs`. `frameMs` was assigned by nothing in
   *  core/, so it was 0.0 on every frame; the showcase HUD substituted
   *  `1000 / fps` for it and printed one measurement twice under two unit
   *  labels. Any display of this number must name which quantity it is. */
  renderCpuMs: number;
  /** p95 of `renderCpuMs` over the last {@link EngineHost.FRAME_WINDOW_MAX}
   *  RENDERED frames (not rAF ticks). ENC-1265; was `frameMsP95`, a p95 over a
   *  window of zeros. */
  renderCpuMsP95: number;
  /** CPU wall-clock of the per-frame full-target framebuffer readback. On the
   *  browser path this is expected to dominate `renderCpuMs` at large canvas
   *  sizes — that decomposition is the whole point of ENC-1265. */
  readbackMs: number;
  drawCalls: number;

  ingestedBytesThisFrame: number;
  uploadedBytesThisFrame: number;

  activeBuffers: number;

  queuedBatches: number;
  droppedBatches: number;
  droppedBytesThisFrame: number;

  debug: { showBounds: boolean; wireframe: boolean };
};

export type EngineHostHudSink = {
  setFps: (fps: number) => void;
  setGl: (label: string) => void;
  setMem: (label: string) => void;
  setStats?: (s: EngineStats) => void;
  setPick?: (id: number | null) => void;
};

export type TransformParams = {
  tx: number;
  ty: number;
  sx: number;
  sy: number;
};

/**
 * Texture pixel format for setTexturePixels — mirrors the C++ dc::TextureFormat
 * codes (0 = R8 single-channel, 1 = RGBA8). RGBA8 is the default for the
 * texturedQuad@1 colormap escape hatch. (ENC-532)
 */
export const enum TextureFormat {
  R8 = 0,
  RGBA8 = 1,
}

/** A texture upload buffered until the WASM module is ready (init is async). */
type PendingTexture = {
  textureId: number;
  pixels: Uint8Array;
  w: number;
  h: number;
  format: number;
};

type EngineErrorCode =
  | "UNKNOWN_PIPELINE"
  | "VALIDATION_NO_GEOMETRY"
  | "WASM_NOT_READY"
  | "CONTROL_REJECTED"
  | "FONT_UNRESOLVED";

type EngineError = { code: EngineErrorCode; message: string; details?: unknown };

/**
 * A rejected `applyControl` command, surfaced via
 * `EngineHostOptions.onControlRejected` (ENC-701/G5b). `command` is the JSON
 * the WASM core rejected (e.g. an `ID_TAKEN` create or a bad bind).
 */
export type ControlRejection = {
  code: EngineErrorCode;
  message: string;
  command: string;
};

/**
 * Options for constructing the WASM EngineHost. `factory` injects the WASM
 * module (tests / custom bundler wiring); when omitted the built artifact is
 * imported from ../wasm/dc_engine_host.js.
 */
export type EngineHostOptions = {
  hud?: EngineHostHudSink;
  factory?: DcEngineHostFactory;
  moduleOverrides?: Record<string, unknown>;
  /**
   * Invoked whenever the WASM core REJECTS an applyControl command (e.g.
   * ID_TAKEN, an invalid bind). When omitted, rejections are `console.warn`'d
   * so they are never silently swallowed (ENC-701/G5b). Either way the rejection
   * is also recorded on `getLastErrors()`.
   */
  onControlRejected?: (rejection: ControlRejection) => void;
  /**
   * ENC-1743 — invoked with the outcome of every manifest-path call that was
   * DEFERRED (made before the module was ready or while a render was in
   * flight) and has now run. A call that ran immediately returns its outcome
   * instead and does not fire this. Without it a deferred `loadManifest`
   * refusal would have nowhere to go; when omitted, a deferred failure is
   * `console.warn`'d and recorded on `getLastErrors()`.
   */
  onManifestResult?: (outcome: ManifestOutcome) => void;
  /**
   * ENC-1796 — resolve a manifest's declared font (`"font":{"type":"resource",
   * "src":…}`, font.resource@1) to TTF/OTF bytes. Called once per newly
   * declared `src` after a `loadManifest` is accepted; the bytes go to the
   * engine's own glyph atlas through `loadFont`. Default: fetch `src` as a URL,
   * absolute or relative to the page (`document.baseURI`). The outcome — loaded,
   * or why not — arrives on `onManifestResult` as op `"manifestFont"`.
   */
  resolveFont?: (src: string) => Promise<Uint8Array | ArrayBuffer>;
};

/**
 * ENC-1796 — the default `resolveFont`: `src` is a URL, absolute or relative to
 * the page.
 */
export async function fetchFont(src: string): Promise<Uint8Array> {
  const g = globalThis as { document?: { baseURI?: string }; location?: { href?: string } };
  const base = g.document?.baseURI ?? g.location?.href;
  const url = base ? new URL(src, base) : new URL(src);
  const res = await fetch(url);
  if (!res.ok) throw new Error(`HTTP ${res.status} ${res.statusText} for ${url.href}`);
  return new Uint8Array(await res.arrayBuffer());
}

/**
 * ENC-1743 — the manifest-path calls (manifest-view-plan SPEC D1, D9, D12).
 * A separate path from applyControl/enqueueData (D7): it never touches the
 * recipe path's queue or objects. ENC-1746 adds `setViewportInput` (ENC-1698's
 * local pan/zoom/reset, SPEC D5) to the same queue, so an input never overtakes
 * the loadManifest it acts on.
 */
export type ManifestOp =
  | "registerStreamSchema"
  | "loadManifest"
  | "ingestFrame"
  | "clearManifest"
  | "setViewportInput"
  // ENC-1795 — play / scrub a play.frames@1 view, on the same queue.
  | "setPlayInput"
  | "ingestRegion"
  | "ingestRegionRanges"
  // ENC-1884 — a region reply in parts, on the same queue.
  | "addRegionRecords"
  | "answerRegion"
  // ENC-1812 — device px per layout px (ENC-1696), on the same queue.
  | "setPixelRatio"
  // ENC-1796 — the declared font was resolved and loaded (or why not). Always
  // asynchronous, so it is only ever reported through onManifestResult.
  | "manifestFont";

/**
 * ENC-1785 — one range of a region over a KEYED stream's keys: treaty
 * dataplane.v1 `KeyRange` in protojson, INCLUSIVE `[lo, hi]` in the key's own
 * units. An INT64 bound is a decimal string (exact past 2^53), a FLOAT64 one a
 * number. A key a region does not name is unbounded.
 */
export type KeyRange = {
  key: string;
  lo: { int64Value: string } | { float64Value: number };
  hi: { int64Value: string } | { float64Value: number };
};

/**
 * ENC-1718 — one region request the engine queued (SPEC D10). x in bar ordinals, [x0, x1).
 * ENC-1785 — on a KEYED source, x0/x1 are steps of its discover key and `ranges`
 * carries that key's range (every other key left out, so all of it is asked
 * for). Answer such a request with `ingestRegionRanges(stream, ranges, records)`.
 */
/**
 * ENC-1916 — the engine requests a region reply answers: `RegionRequest.id`,
 * or several when the host merged them into one ask. The wire's `req_id` is
 * the requester's own; the host maps it back to these.
 */
export type RegionRequestIds = number | readonly number[];

function idsOf(requests: RegionRequestIds | undefined): { ids?: string } {
  if (requests === undefined) return {};
  return { ids: JSON.stringify(typeof requests === "number" ? [requests] : requests) };
}

export type RegionRequest = {
  id: number;
  source: string;
  stream: string;
  x0: number;
  x1: number;
  ranges?: KeyRange[];
};

/**
 * ENC-1890 — what one ingestFrame call took in on one KEYED stream: per
 * declared key (schema order), the min and max over its records, INCLUSIVE, in
 * the key's own units and dtype. A key carried COMPACT (base + n * step) is
 * reported decoded, like a FULL one; an INT64 bound is a decimal string, exact
 * (ENC-1838). Every record counts, one that lost the per-key merge too.
 */
export type BatchExtent = {
  stream: string;
  ranges: KeyRange[];
};

/**
 * ENC-1891 — DIAGNOSTIC / TEST ONLY: one KEYED source's merged state (the
 * ENC-1784 per-key merge, chart-fill SPEC D-g, D-h), as the engine holds it.
 * Rows are one per held key tuple, in tuple order. `key` has one value per
 * declared key (schema order): a `bigint` for an INT64 key (exact, e.g. ns
 * time past 2^53, or a categorical label index), a `number` for a FLOAT64 key.
 * `fields` are the f32 values of the source's bound field columns, in
 * `fields` order. A played source reports every frame's rows. `error` is set,
 * with no rows, only if the binding's own bookkeeping disagrees with itself.
 */
export type DiagnosticKeyedSource = {
  source: string;
  keys: Array<{ name: string; dtype: "INT64" | "FLOAT64" }>;
  fields: string[];
  rows: Array<{ key: Array<bigint | number>; watermark: bigint; fields: number[] }>;
  error?: string;
};
/** ENC-1891 — DIAGNOSTIC / TEST ONLY: every KEYED source of one stream. */
export type DiagnosticKeyedState = {
  stream: string;
  sources: DiagnosticKeyedSource[];
};

/**
 * ENC-1891 — the core's diagnosticKeyedState JSON, with INT64 key values and
 * watermarks (decimal strings on the wire) as exact `bigint`s.
 */
export function parseDiagnosticKeyedState(json: string): DiagnosticKeyedState {
  type Wire = {
    stream: string;
    sources: Array<{
      source: string;
      keys: Array<{ name: string; dtype: "INT64" | "FLOAT64" }>;
      fields: string[];
      rows: Array<{ key: Array<string | number>; watermark: string; fields: number[] }>;
      error?: string;
    }>;
  };
  const w = JSON.parse(json) as Wire;
  return {
    stream: w.stream,
    sources: w.sources.map((s) => {
      const out: DiagnosticKeyedSource = {
        source: s.source,
        keys: s.keys,
        fields: s.fields,
        rows: s.rows.map((r) => ({
          key: r.key.map((v, i) => (s.keys[i]?.dtype === "FLOAT64" ? Number(v) : BigInt(v))),
          watermark: BigInt(r.watermark),
          fields: r.fields,
        })),
      };
      if (s.error !== undefined) out.error = s.error;
      return out;
    }),
  };
}

/** The outcome of one manifest-path call. */
export type ManifestOutcome = {
  op: ManifestOp;
  ok: boolean;
  /** The engine's message when `ok` is false; "" otherwise. */
  error: string;
  /** True when the call was queued and its real outcome comes later. */
  deferred: boolean;
  /** ingestFrame only: records appended, and frames counted-and-dropped. */
  ingestedRecords?: number;
  droppedFrames?: number;
  /**
   * ingestFrame only (ENC-1890): per KEYED stream the call took records of, the
   * per-key extent of what it took in (first-seen order). Empty when the call
   * was refused or took no keyed records; absent when it never ran (queued, or
   * dropped by a full queue) — a queued call's comes with its deferred outcome.
   * Read it even when `ok` is false: records can be in when a later step (the
   * discover step) failed, and then `extents` reports them.
   */
  extents?: BatchExtent[];
  /**
   * ingestRegion / ingestRegionRanges / addRegionRecords only: held rows the
   * region (or chunk) superseded.
   */
  replacedRows?: number;
  /**
   * ENC-1929 — ingestRegion / ingestRegionRanges / addRegionRecords /
   * answerRegion only: the records the engine parsed from this call's payload,
   * counted ONCE — before the per-source fan-out that multiplies
   * `ingestedRecords` by the sources bound to the stream. Sum it over a reply's
   * chunks to check RegionEnd's `count`; the record layout stays in the engine.
   * It counts what was merged: 0 for answerRegion, a stale call and one refused
   * before merging; a call that merged and then failed its discover step has
   * `ok` false WITH its count — so sum it whatever `ok` says.
   */
  parsedRecords?: number;
  /**
   * ENC-1916 — ingestRegionRanges / addRegionRecords / answerRegion called with
   * request ids only: true when none of them was still open, so the call was
   * ignored (nothing merged, retired or discovered). A reply that outlived its
   * request (the view reloaded, or the engine asked again) is dropped this way.
   */
  stale?: boolean;
  /** manifestFont only: the `src` it concerns. */
  font?: string;
};

type PendingManifestOp =
  | { op: "registerStreamSchema" | "loadManifest" | "setViewportInput" | "setPlayInput"; json: string }
  | { op: "ingestFrame"; bytes: Uint8Array }
  | { op: "setPixelRatio"; ratio: number }
  | { op: "ingestRegion"; stream: string; x0: number; x1: number; bytes: Uint8Array }
  | { op: "ingestRegionRanges" | "addRegionRecords"; stream: string; ranges: string; bytes: Uint8Array; ids?: string }
  | { op: "answerRegion"; stream: string; ranges: string; ids?: string }
  | { op: "clearManifest" };

export class EngineHost {
  private hud?: EngineHostHudSink;
  private factory?: DcEngineHostFactory;
  private moduleOverrides?: Record<string, unknown>;
  private onControlRejected?: (rejection: ControlRejection) => void;
  private onManifestResult?: (outcome: ManifestOutcome) => void;

  private canvas: HTMLCanvasElement | null = null;
  private ctx2d: CanvasRenderingContext2D | null = null;

  private module: DcEngineHostModule | null = null;
  private core: DcEngineHostInstance | null = null;
  private ready = false;
  private initPromise: Promise<void> | null = null;

  private running = false;
  private raf = 0;
  private frameDirty = true;
  // True while an async core.render() is in flight. The WASM/WebGPU renderer
  // permits only ONE async GPU op at a time; under a high-rate data plane the
  // rAF tick can re-enter renderOnce() before the prior render resolves, which
  // aborts the runtime ("multiple async operations in flight"). This guard
  // serializes renders — a frame that arrives mid-render just leaves frameDirty
  // set so the next tick redraws.
  //
  // ENC-1873 — it is the gate for EVERY suspending core call, not only render:
  // core.pick() suspends the same way (a pick render + readback), and while ANY
  // suspending call is in flight nothing may enter the core — not another
  // render, and not a plain sync call either (Embind routes every return through
  // Asyncify.whenDone() while an operation is suspended, which steals the
  // suspended call's promise). A pick that did not take this gate let the rAF
  // tick start core.render() and the page's tick call core.playState() mid-pick,
  // and every browser pick trapped with "memory access out of bounds".
  private rendering = false;
  // Callers waiting for the gate above to open (pickAsync). Woken, in order,
  // each time a suspending call releases it; each re-checks before taking it.
  private idleWaiters: Array<() => void> = [];
  // Bumped by shutdown(). A suspending call started under an older generation
  // that settles late must not release the gate or drain queues into the core
  // that replaced its own (ENC-1873).
  private generation = 0;
  // Frames rendered at a size the canvas no longer had when they resolved, so
  // painted scaled and redrawn (ENC-1814). A count, for tests and diagnosis.
  private staleFrames = 0;

  // Commands/batches buffered until the WASM module is ready (init is async).
  private pendingControl: string[] = [];
  private dataQueue: ArrayBuffer[] = [];
  // Texture uploads buffered until the WASM module is ready (ENC-532).
  private pendingTextures: PendingTexture[] = [];
  // Font bytes for the SDF glyph atlas, buffered until ready (ENC-715). Only the
  // last loadFont before ready is kept — a font load replaces the atlas font.
  private pendingFont: Uint8Array | null = null;
  private pendingFontReport: ((ok: boolean | null) => void) | null = null;
  // ENC-1743 — manifest-path calls buffered while the core is not ready or a
  // render is in flight, applied in arrival order (schema → manifest → frames,
  // SPEC D12). Only ingestFrame ops count against MAX_QUEUE; a schema, a
  // manifest or a clear is never dropped (the R2 rule, client side).
  // ENC-1796 — the manifest's declared font: the `src` the loaded manifest
  // wants, the one being resolved, and the one whose bytes this host loaded.
  private resolveFont: (src: string) => Promise<Uint8Array | ArrayBuffer> = fetchFont;
  private manifestFontWanted = "";
  private manifestFontInFlight = "";
  private manifestFontLoaded = "";
  private pendingManifest: PendingManifestOp[] = [];
  private pendingManifestFrames = 0;
  // True while drainManifest runs: a call made from inside onManifestResult
  // must queue behind the ops still waiting, never jump them.
  private drainingManifest = false;
  private droppedManifestFrames = 0;
  private droppedBatches = 0;
  private readonly MAX_QUEUE = 512;

  private lastErrors: EngineError[] = [];
  private lastPick: PickResult = null;

  // The interaction event surface (ENC-634/D4), created lazily by
  // attachInteraction() and torn down on shutdown().
  private interaction: EventSurface | null = null;

  // FPS
  private frames = 0;
  private lastFpsT = 0;

  // Stats
  private stats: EngineStats = {
    renderCpuMs: 0,
    renderCpuMsP95: 0,
    readbackMs: 0,
    drawCalls: 0,
    ingestedBytesThisFrame: 0,
    uploadedBytesThisFrame: 0,
    activeBuffers: 0,
    queuedBatches: 0,
    droppedBatches: 0,
    droppedBytesThisFrame: 0,
    debug: { showBounds: false, wireframe: false },
  };
  private frameWindow: number[] = [];
  private readonly FRAME_WINDOW_MAX = 240;

  // Track attached transforms so applyControl convenience methods can compose
  // the JSON the WASM core expects (the core owns the authoritative state).
  constructor(hudOrOptions?: EngineHostHudSink | EngineHostOptions) {
    // Accept the engine-host constructor shape `new EngineHost(hud?)` AND an
    // options object (so tests can inject a WASM factory). A bare HUD sink has
    // setFps; an options object does not.
    if (hudOrOptions && "setFps" in hudOrOptions) {
      this.hud = hudOrOptions as EngineHostHudSink;
    } else if (hudOrOptions) {
      const o = hudOrOptions as EngineHostOptions;
      this.hud = o.hud;
      this.factory = o.factory;
      this.moduleOverrides = o.moduleOverrides;
      this.onControlRejected = o.onControlRejected;
      this.onManifestResult = o.onManifestResult;
      if (o.resolveFont) this.resolveFont = o.resolveFont;
    }
  }

  /**
   * Record AND surface a rejected control command. Previously rejections were
   * pushed onto lastErrors and silently dropped by callers (e.g. ID_TAKEN never
   * reached anyone — ENC-701/G5b). Now they additionally fire the
   * onControlRejected callback, or console.warn by default, so they are visible.
   */
  private recordControlRejection(json: string, error: string): void {
    this.lastErrors.push({
      code: "CONTROL_REJECTED",
      message: error,
      details: json,
    });
    if (this.onControlRejected) {
      this.onControlRejected({
        code: "CONTROL_REJECTED",
        message: error,
        command: json,
      });
      return;
    }
    const cmd = json.length > 200 ? `${json.slice(0, 200)}…` : json;
    console.warn(`[dc-wasm] applyControl rejected: ${error} :: ${cmd}`);
  }

  // -------------------- lifecycle --------------------
  /**
   * Bind the caller's canvas and begin loading the WASM module. Matches
   * EngineHost.init(canvas)'s synchronous signature; the actual WASM load is
   * async (ASYNCIFY device acquisition). Commands/batches issued before the
   * module is ready are buffered and flushed on completion. Use ready()/whenReady()
   * to await readiness if needed.
   */
  init(canvas: HTMLCanvasElement): void {
    this.canvas = canvas;
    const ctx = canvas.getContext("2d");
    this.ctx2d = ctx;
    this.hud?.setGl("dc-wasm (WebGPU/Dawn via emdawnwebgpu)");

    this.initPromise = this.loadModule();
    // Surface load failures on the error list rather than as an unhandled
    // rejection; consumers poll getLastErrors().
    this.initPromise.catch((e) => {
      this.lastErrors.push({
        code: "WASM_NOT_READY",
        message: `WASM init failed: ${(e as Error)?.message ?? String(e)}`,
      });
    });
  }

  private async loadModule(): Promise<void> {
    const mod = await loadDcEngineHost(this.factory, this.moduleOverrides);
    this.module = mod;
    this.core = new mod.DcEngineHost();
    this.ready = true;

    // Flush buffered texture uploads first so any control command / draw that
    // references a textureId finds its pixels already present (ENC-532).
    for (const t of this.pendingTextures) {
      this.core.setTexturePixels(t.textureId, t.pixels, t.w, t.h, t.format);
    }
    this.pendingTextures = [];

    // Load a buffered font into the SDF glyph atlas BEFORE any control command,
    // so a buffered setTextGeometry (or a glyph8/textSDF draw) has the atlas
    // ready (ENC-715). setTextGeometry itself is not buffered (it returns a glyph
    // count synchronously — see setTextGeometry()), so this only covers the
    // load-font-then-author-when-ready flow.
    this.flushPendingFont(this.core);

    // Flush buffered control commands + data batches in order.
    for (const json of this.pendingControl) {
      const r = this.core.applyControl(json);
      if (!r.ok) this.recordControlRejection(json, r.error);
    }
    this.pendingControl = [];
    for (const batch of this.dataQueue) {
      this.core.applyDataBatch(new Uint8Array(batch));
    }
    this.dataQueue = [];
    this.drainManifest();
    this.frameDirty = true;
  }

  /** True once the WASM module is loaded and the core exists. */
  isReady(): boolean {
    return this.ready;
  }

  /** Await module readiness (resolves immediately if already ready). */
  whenReady(): Promise<void> {
    return this.initPromise ?? Promise.resolve();
  }

  start(): void {
    if (this.running) return;
    this.running = true;
    this.frames = 0;
    this.lastFpsT = now();
    this.scheduleFrame();
  }

  shutdown(): void {
    this.running = false;
    if (this.raf) cancelAnimationFrame(this.raf);
    this.raf = 0;
    this.interaction?.detach();
    this.interaction = null;
    try {
      this.core?.dispose();
      this.core?.delete();
    } catch {
      /* core may already be gone */
    }
    this.core = null;
    this.module = null;
    this.ready = false;
    this.canvas = null;
    this.ctx2d = null;
    this.scratch = null;
    this.pendingControl = [];
    this.dataQueue = [];
    this.pendingTextures = [];
    this.pendingFont = null;
    this.pendingFontReport = null;
    this.pendingManifest = [];
    this.pendingManifestFrames = 0;
    this.manifestFontWanted = "";
    this.manifestFontInFlight = "";
    this.manifestFontLoaded = "";
    this.lastErrors = [];
    // The core is gone, so whatever held the gate no longer does: open it for a
    // re-init, and let any call still suspended in the old core settle into
    // nothing (generation). Picks waiting for the gate resolve to null rather
    // than hang (ENC-1873).
    this.generation++;
    this.rendering = false;
    const waiters = this.idleWaiters;
    this.idleWaiters = [];
    for (const wake of waiters) wake();
  }

  /** Alias matching engine-host callers that use dispose() naming. */
  dispose(): void {
    this.shutdown();
  }

  // -------------------- data plane --------------------
  /** Queue a binary batch; drained into the WASM core each frame. */
  enqueueData(batch: ArrayBuffer): void {
    // Defer while a render is in flight: the WASM core uses ASYNCIFY, which
    // permits only ONE async op at a time. core.render() suspends mid-await;
    // touching the core (applyDataBatch) during that window aborts the runtime
    // ("multiple async operations in flight"). Queued batches are drained after
    // the render resolves (see renderOnce + drainQueued).
    // Apply directly only when nothing is queued ahead of us: data must land
    // after the control commands (scene-init) that create its buffers, and
    // after earlier data, so once any control/data is pending we queue too.
    if (
      this.ready &&
      this.core &&
      !this.rendering &&
      this.pendingControl.length === 0 &&
      this.dataQueue.length === 0
    ) {
      this.core.applyDataBatch(new Uint8Array(batch));
      this.frameDirty = true;
      return;
    }
    if (this.dataQueue.length >= this.MAX_QUEUE) {
      this.droppedBatches++;
      return;
    }
    this.dataQueue.push(batch);
    this.frameDirty = true;
  }

  /** Same as enqueueData (engine-host parity). */
  applyDataBatch(batch: ArrayBuffer): void {
    this.enqueueData(batch);
  }

  // -------------------- manifest path (ENC-1743) --------------------
  // The wasm manifest API (ENC-1693/1695), behind the SAME render guard as
  // applyControl/enqueueData: touching the core while an ASYNCIFY render is
  // suspended aborts the runtime, and mutating the scene mid-frame is unsafe.
  // Each call runs now when the core is ready, no render is in flight and no
  // earlier manifest call is still queued; otherwise it is queued and runs, in
  // arrival order, when the render resolves (outcome → onManifestResult).
  // This path is separate from the recipe path's queues (SPEC D7).

  /** Register one StreamSchema (the `schema` object of a stream-schema frame, as JSON). */
  registerStreamSchema(json: string): ManifestOutcome {
    return this.manifestCall({ op: "registerStreamSchema", json });
  }

  /**
   * Load (replace) the manifest view. A refusal carries the engine's message,
   * which names the refused instruction / param, and leaves the previous view.
   */
  loadManifest(json: string): ManifestOutcome {
    return this.manifestCall({ op: "loadManifest", json });
  }

  /**
   * Ingest one binary dataplane frame on the manifest path. A frame whose
   * bufferId no registered schema names is counted and dropped (not an error).
   */
  ingestFrame(frame: ArrayBuffer | Uint8Array): ManifestOutcome {
    const bytes = frame instanceof Uint8Array ? frame : new Uint8Array(frame);
    return this.manifestCall({ op: "ingestFrame", bytes });
  }

  /** Remove the manifest view, its stream schemas and its scene objects. */
  clearManifest(): ManifestOutcome {
    return this.manifestCall({ op: "clearManifest" });
  }

  /**
   * ENC-1746 — one viewport input on the manifest view (ENC-1698, SPEC D5):
   * `{"op":"pan","dx":f}` (window-widths, + = later x), `{"op":"zoom",
   * "factor":k,"anchor":a}` or `{"op":"reset"}`. The engine refits the view
   * transform only (no re-encode) and decides follow/hold itself; a refusal
   * (no manifest, no X window yet, a bad param) carries the engine's message.
   */
  setViewportInput(json: string): ManifestOutcome {
    return this.manifestCall({ op: "setViewportInput", json });
  }

  /**
   * ENC-1795 — play the frames of a `play.frames@1` view (chart-fill SPEC D-z):
   * `{"op":"seek","frame":n}`, `{"op":"step","by":k}` or `{"op":"live"}`. The
   * engine reads no clock, so playing is the host stepping at its own pace
   * (e.g. once per animation frame) and scrubbing is a seek. Queued with the
   * other manifest calls, so it never overtakes the loadManifest it acts on. A
   * refusal (no `play`, a frame that is not an int32 step with |n| <= 2^24, a
   * step with no frame shown) carries the engine's message.
   */
  setPlayInput(json: string): ManifestOutcome {
    return this.manifestCall({ op: "setPlayInput", json });
  }

  /**
   * ENC-1795 — the play state as the core's JSON (`following`, `frame`,
   * `value`, `rows`, `held`), or null when the core cannot be read right now
   * (not ready, a render in flight, or manifest calls still queued ahead).
   */
  playState(): string | null {
    if (!this.ready || !this.core || this.rendering || this.pendingManifest.length > 0) return null;
    return this.core.playState();
  }

  /**
   * ENC-1891 — DIAGNOSTIC / TEST ONLY; never build a view on it. A read-only
   * copy of the merged keyed state of every KEYED source of `stream`: per held
   * key, the exact key tuple, the winning watermark and the field values
   * (chart-fill SPEC D-g; for ENC-1791's conformance sweep, SPEC D-n). It
   * changes nothing and asks for no render. Only committed state is reported,
   * so it returns null when the core cannot be read right now — not ready, a
   * render in flight, or manifest calls still queued (they have not happened
   * yet; read again once they have). `sources` is empty with no manifest or no
   * KEYED source of `stream`.
   */
  diagnosticKeyedState(stream: string): DiagnosticKeyedState | null {
    if (!this.ready || !this.core || this.rendering || this.pendingManifest.length > 0) return null;
    return parseDiagnosticKeyedState(this.core.diagnosticKeyedState(stream));
  }

  /**
   * ENC-1812 — device px per layout px for the manifest view (the core's
   * ENC-1696 `setPixelRatio`): manifest gutters, axis fonts and axis line
   * widths are layout px, so pass the canvas's `devicePixelRatio` (and again
   * whenever it changes) or a ratio-2 screen draws 13 px labels at 6.5 px.
   * Data-mark line widths are NOT scaled by it (the engine sets none on a
   * manifest mark). Queued with the other manifest calls, so it never overtakes
   * a loadManifest made before it; it holds across manifests. The engine
   * refuses a ratio outside (0, 16] by name — synchronously when the call runs
   * now, through onManifestResult when it was queued. Ratio 1 is the default
   * and changes nothing.
   */
  setPixelRatio(ratio: number): ManifestOutcome {
    return this.manifestCall({ op: "setPixelRatio", ratio });
  }

  /**
   * ENC-1746 — the manifest view's window as the core's JSON (`loaded`,
   * `following`, `x0`/`x1`, `extent`, `transform`), or null when the core
   * cannot be read right now (not ready, or a render is in flight) or would
   * answer stale (manifest calls are still queued ahead of this read).
   */
  viewportState(): string | null {
    if (!this.ready || !this.core || this.rendering || this.pendingManifest.length > 0) return null;
    return this.core.viewportState();
  }

  /**
   * ENC-1718 — take (and clear) the region requests the engine queued when the
   * view entered undiscovered space (`discover.onEnter@1`, SPEC D10). A poll:
   * the host forwards each over whatever transport it has and answers it with
   * `ingestRegion`. Null when the core cannot be read right now (not ready, a
   * render in flight, or manifest calls still queued — their requests come on
   * a later poll); an empty array when nothing is asked.
   */
  takeRegionRequests(): RegionRequest[] | null {
    if (!this.ready || !this.core || this.rendering || this.pendingManifest.length > 0) return null;
    return JSON.parse(this.core.takeRegionRequests()) as RegionRequest[];
  }

  /**
   * ENC-1718 — answer a region request: region [x0, x1) of `stream`, as whole
   * D9 records `[x][fields…]` (f32 LE, no frame header). Empty records mark the
   * region discovered-and-empty. Queued behind earlier manifest calls like any
   * other, and never dropped (an unanswered request would stay in flight).
   */
  ingestRegion(stream: string, x0: number, x1: number, records: ArrayBuffer | Uint8Array): ManifestOutcome {
    const bytes = records instanceof Uint8Array ? records : new Uint8Array(records);
    return this.manifestCall({ op: "ingestRegion", stream, x0, x1, bytes });
  }

  /**
   * ENC-1785 — answer a region request on a KEYED stream (chart-fill SPEC D-l,
   * D-s): `ranges` exactly as the request carried them (or a reply header's),
   * `records` whole KEYED records (no frame header). They merge per key, the
   * higher watermark winning. Empty records mark the region
   * discovered-and-empty, and it is not asked for again. Answer a request with
   * ONE call (covered records and never-ingested space together): a reply
   * retires every request it overlaps. Queued like any manifest call.
   *
   * ENC-1916 — pass `requests` (the `id`s of the RegionRequests this reply
   * answers) and a reply that outlived them — the view reloaded, or the engine
   * asked again — is ignored (`stale: true`); the reply then retires exactly
   * those requests and discovers only the space they still hold in flight.
   */
  ingestRegionRanges(
    stream: string,
    ranges: KeyRange[] | string,
    records: ArrayBuffer | Uint8Array,
    requests?: RegionRequestIds,
  ): ManifestOutcome {
    const bytes = records instanceof Uint8Array ? records : new Uint8Array(records);
    const json = typeof ranges === "string" ? ranges : JSON.stringify(ranges);
    return this.manifestCall({ op: "ingestRegionRanges", stream, ranges: json, bytes, ...idsOf(requests) });
  }

  /**
   * ENC-1884 — one chunk of a KEYED region reply (chart-fill SPEC D-q: the
   * region fills in as it streams). `records` merge per key, the higher
   * watermark winning, and are drawn; they are held to `ranges` (the reply
   * header's). Nothing is discovered and no request is retired: the region's
   * request stays in flight until `answerRegion`. A reply that never ends
   * leaves its space undiscovered, so it is asked again, and the records
   * already added stay. `ingestedRecords` is per bound source, as for
   * `ingestRegionRanges`. Queued like any manifest call, and never dropped.
   * ENC-1916 — with `requests`, a chunk whose requests are all closed is
   * ignored (`stale: true`), never merged.
   */
  addRegionRecords(
    stream: string,
    ranges: KeyRange[] | string,
    records: ArrayBuffer | Uint8Array,
    requests?: RegionRequestIds,
  ): ManifestOutcome {
    const bytes = records instanceof Uint8Array ? records : new Uint8Array(records);
    const json = typeof ranges === "string" ? ranges : JSON.stringify(ranges);
    return this.manifestCall({ op: "addRegionRecords", stream, ranges: json, bytes, ...idsOf(requests) });
  }

  /**
   * ENC-1884 — the region reply is complete (e.g. `region-end` arrived with a
   * matching count): `ranges` are discovered, empty wherever no record came
   * (never-ingested space inside them included), and every request they
   * overlap is retired. Adds no records. `ingestRegionRanges(s, r, records)`
   * is exactly `addRegionRecords(s, r, records)` then `answerRegion(s, r)`.
   * ENC-1916 — with `requests`, it retires exactly the open ones among them and
   * discovers only the space they hold in flight; all closed, it is ignored
   * (`stale: true`). Without, a stale answer can retire the request that
   * replaced it (LIMITATIONS.md DC-L-1916).
   */
  answerRegion(stream: string, ranges: KeyRange[] | string, requests?: RegionRequestIds): ManifestOutcome {
    const json = typeof ranges === "string" ? ranges : JSON.stringify(ranges);
    return this.manifestCall({ op: "answerRegion", stream, ranges: json, ...idsOf(requests) });
  }

  /**
   * Draw items in the core's scene (recipe + manifest), or -1 when the core
   * cannot be read right now (not ready, or a render is in flight) — which is
   * not the same as "no view".
   */
  drawItemCount(): number {
    if (!this.ready || !this.core || this.rendering) return -1;
    return this.core.drawItemCount();
  }

  /** Manifest frames queued now, and dropped because the queue was full. */
  manifestQueueStats(): { queuedOps: number; queuedFrames: number; droppedFrames: number } {
    return {
      queuedOps: this.pendingManifest.length,
      queuedFrames: this.pendingManifestFrames,
      droppedFrames: this.droppedManifestFrames,
    };
  }

  private manifestCall(op: PendingManifestOp): ManifestOutcome {
    if (
      this.ready &&
      this.core &&
      !this.rendering &&
      !this.drainingManifest &&
      this.pendingManifest.length === 0
    ) {
      const out = this.runManifestOp(this.core, op, false);
      this.frameDirty = true;
      return out;
    }
    if (op.op === "ingestFrame") {
      if (this.pendingManifestFrames >= this.MAX_QUEUE) {
        this.droppedManifestFrames++;
        return { op: op.op, ok: false, error: "manifest frame queue full: frame dropped", deferred: false };
      }
      this.pendingManifestFrames++;
      // Own the bytes: the caller may reuse or transfer its buffer (or hand a
      // view into wasm memory) before the queue drains.
      op = { op: "ingestFrame", bytes: op.bytes.slice() };
    } else if (op.op === "ingestRegion" || op.op === "ingestRegionRanges" || op.op === "addRegionRecords") {
      op = { ...op, bytes: op.bytes.slice() };  // own the bytes, like a frame
    }
    this.pendingManifest.push(op);
    this.frameDirty = true;
    return { op: op.op, ok: true, error: "", deferred: true };
  }

  private runManifestOp(core: DcEngineHostInstance, op: PendingManifestOp, deferred: boolean): ManifestOutcome {
    let out: ManifestOutcome;
    switch (op.op) {
      case "registerStreamSchema":
      case "loadManifest":
      case "setViewportInput":
      case "setPlayInput": {
        const r = core[op.op](op.json);
        out = { op: op.op, ok: r.ok, error: r.ok ? "" : r.error, deferred };
        if (op.op === "loadManifest" && r.ok) this.requestManifestFont(core);
        break;
      }
      case "setPixelRatio": {
        const r = core.setPixelRatio(op.ratio);
        out = { op: op.op, ok: r.ok, error: r.ok ? "" : r.error, deferred };
        break;
      }
      case "ingestFrame": {
        const r = core.ingestFrame(op.bytes);
        out = {
          op: op.op,
          ok: r.ok,
          error: r.ok ? "" : r.error,
          deferred,
          ingestedRecords: r.ingestedRecords,
          droppedFrames: r.droppedFrames,
          extents: JSON.parse(r.extents || "[]") as BatchExtent[],
        };
        break;
      }
      case "ingestRegion": {
        const r = core.ingestRegion(op.stream, op.x0, op.x1, op.bytes);
        out = {
          op: op.op,
          ok: r.ok,
          error: r.ok ? "" : r.error,
          deferred,
          ingestedRecords: r.ingestedRecords,
          parsedRecords: r.parsedRecords,
          replacedRows: r.replacedRows,
        };
        break;
      }
      case "ingestRegionRanges":
      case "addRegionRecords":
      case "answerRegion": {
        // ENC-1916: with ids, the overload that names its requests.
        const r: DcRegionResult & { stale?: boolean } =
          op.op === "answerRegion"
            ? op.ids === undefined
              ? core.answerRegion(op.stream, op.ranges)
              : core.answerRegion(op.stream, op.ranges, op.ids)
            : op.ids === undefined
              ? core[op.op](op.stream, op.ranges, op.bytes)
              : core[op.op](op.stream, op.ranges, op.bytes, op.ids);
        out = {
          op: op.op,
          ok: r.ok,
          error: r.ok ? "" : r.error,
          deferred,
          ingestedRecords: r.ingestedRecords,
          parsedRecords: r.parsedRecords,
          replacedRows: r.replacedRows,
          ...(op.ids === undefined ? {} : { stale: r.stale }),
        };
        break;
      }
      case "clearManifest": {
        const r = core.clearManifest();
        out = { op: op.op, ok: r.ok, error: r.ok ? "" : r.error, deferred };
        if (r.ok) this.manifestFontWanted = "";
        break;
      }
    }
    if (deferred) {
      if (this.onManifestResult) {
        // A throwing callback must not lose the ops still queued behind it.
        try {
          this.onManifestResult(out);
        } catch (e) {
          console.warn(`[dc-wasm] onManifestResult threw: ${(e as Error)?.message ?? String(e)}`);
        }
      } else if (!out.ok) {
        this.lastErrors.push({ code: "CONTROL_REJECTED", message: out.error, details: out.op });
        console.warn(`[dc-wasm] ${out.op} rejected: ${out.error}`);
      }
    }
    return out;
  }

  // One op at a time off the FRONT of the queue, so a call made from inside
  // onManifestResult (which queues while draining) lands behind the ops still
  // waiting, and a shutdown() from the callback (core gone) stops the drain.
  private drainManifest(): void {
    if (this.drainingManifest) return;
    this.drainingManifest = true;
    try {
      while (this.pendingManifest.length > 0) {
        const core = this.core;
        if (!core || this.rendering) break;
        const op = this.pendingManifest.shift()!;
        if (op.op === "ingestFrame") this.pendingManifestFrames--;
        this.runManifestOp(core, op, true);
      }
    } finally {
      this.drainingManifest = false;
    }
  }

  // -------------------- textures (ENC-532) --------------------
  /**
   * Upload CPU pixels for a logical textureId so the texturedQuad@1 pipeline can
   * sample them — the escape hatch that lets heatmap/spectrogram/weather views
   * render a producer-rasterized colormap texture. Bind a DrawItem to the
   * textureId via the `setDrawItemTexture` control command. The pixels are
   * tightly packed (RGBA8 = 4 B/px, R8 = 1 B/px), row-major from row 0.
   *
   * Buffered until the WASM module is ready, then replayed (init is async).
   *
   * @param id      logical textureId referenced by setDrawItemTexture
   * @param bytes   tightly-packed pixel bytes
   * @param w       width in pixels
   * @param h       height in pixels
   * @param format  TextureFormat (default RGBA8)
   */
  setTexturePixels(
    id: number,
    bytes: Uint8Array,
    w: number,
    h: number,
    format: TextureFormat = TextureFormat.RGBA8,
  ): void {
    this.frameDirty = true;
    // Apply immediately only when the core is ready AND no render is in flight.
    // The WASM core uses ASYNCIFY (one async op at a time); core.render()
    // suspends mid-await, and touching the core during that window aborts the
    // runtime ("multiple async operations in flight"). When a render is in
    // flight we buffer + drain after it resolves — the same single-flight
    // discipline as enqueueData/applyControl. This is what makes an ANIMATED
    // texture track (setTexturePixels per replay frame, ENC-568) safe.
    if (this.ready && this.core && !this.rendering) {
      this.core.setTexturePixels(id, bytes, w, h, format);
      return;
    }
    // Copy the bytes so a caller-reused buffer can't mutate the buffered upload.
    this.pendingTextures.push({
      textureId: id,
      pixels: bytes.slice(),
      w,
      h,
      format,
    });
  }

  // -------------------- GPU text (textSDF@1, ENC-715) --------------------
  /**
   * Load a TTF/OTF font into the core's SDF glyph atlas so textSDF@1 text can be
   * laid out (`setTextGeometry` / the `drawText` helper). Call once before
   * authoring any GPU text. The atlas is core-owned (stb_truetype → shelf pack →
   * distance-transform SDF, uploaded as an R8 texture by the Dawn textSDF
   * backend) — there is deliberately no JS-side atlas.
   *
   * Buffered until the WASM module is ready (init is async), then applied before
   * any replayed control commands. Returns the core's load result when applied
   * immediately, or `true` optimistically while buffering (the load is retried on
   * ready). A malformed font makes the core return `false`.
   *
   * @param fontBytes the raw TTF/OTF file bytes.
   */
  loadFont(fontBytes: Uint8Array): boolean {
    // The atlas no longer holds the manifest's font (ENC-1796): a manifest that
    // declares it again resolves it again.
    this.manifestFontLoaded = "";
    return this.loadFontThen(fontBytes, null);
  }

  // loadFont, plus `report` called with the core's REAL load result — at once
  // when the core takes it now, or when a buffered font is finally applied (the
  // optimistic `true` a buffered loadFont returns says nothing about the bytes).
  // A later loadFont supersedes a still-buffered one: that one is never applied
  // (it would land on top of the newer font), and its report gets `null`.
  private loadFontThen(fontBytes: Uint8Array, report: ((ok: boolean | null) => void) | null): boolean {
    this.frameDirty = true;
    const superseded = this.pendingFontReport;
    this.pendingFontReport = null;
    // Apply immediately only when ready AND no render is in flight (the WASM core
    // is single-async-op; touching it mid-render aborts the runtime — the same
    // guard as setTexturePixels/enqueueData).
    if (this.ready && this.core && !this.rendering) {
      this.pendingFont = null;
      superseded?.(null);
      const ok = this.core.loadFont(fontBytes);
      report?.(ok);
      return ok;
    }
    // Copy so a caller-reused buffer can't mutate the buffered font.
    this.pendingFont = fontBytes.slice();
    this.pendingFontReport = report;
    superseded?.(null);
    return true;
  }

  private flushPendingFont(core: DcEngineHostInstance): void {
    if (!this.pendingFont) return;
    const ok = core.loadFont(this.pendingFont);
    this.pendingFont = null;
    const report = this.pendingFontReport;
    this.pendingFontReport = null;
    report?.(ok);
  }

  // ENC-1796 — after an accepted loadManifest: resolve the font it declares
  // (once per new `src`) and load it into the core's atlas. The engine redraws
  // its guides with text on the first render after the font arrives. Outcome →
  // onManifestResult (op "manifestFont"), or, without one, console.warn +
  // getLastErrors() on a failure — never silently label-less.
  private requestManifestFont(core: DcEngineHostInstance): void {
    const src = typeof core.manifestFont === "function" ? core.manifestFont() : "";
    this.manifestFontWanted = src;
    if (!src || src === this.manifestFontLoaded || src === this.manifestFontInFlight) return;
    this.manifestFontInFlight = src;
    const settle = (ok: boolean, error: string) => {
      if (this.manifestFontInFlight === src) this.manifestFontInFlight = "";
      // The atlas now holds these bytes (or kept its font) either way, so a
      // later manifest naming `src` can skip the fetch only when `ok`.
      if (ok) this.manifestFontLoaded = src;
      else if (this.manifestFontLoaded === src) this.manifestFontLoaded = "";
      // Superseded while buffered behind a render (another manifest, a clear):
      // nobody is waiting on this outcome any more.
      if (this.manifestFontWanted !== src) return;
      this.reportManifestFont({ op: "manifestFont", ok, error, deferred: true, font: src });
    };
    // A resolver that throws synchronously is a rejection like any other.
    Promise.resolve()
      .then(() => this.resolveFont(src))
      .then(
        (bytes) => {
          // Superseded (another manifest, a clear) or shut down: drop it.
          if (this.manifestFontWanted !== src || !this.core) {
            if (this.manifestFontInFlight === src) this.manifestFontInFlight = "";
            return;
          }
          const u8 = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
          this.loadFontThen(u8, (ok) => {
            if (ok === null) {
              // A later loadFont replaced it before it was applied.
              settle(false, `FontSuperseded: font '${src}' was replaced by a later loadFont before it was applied`);
            } else {
              settle(ok, ok ? "" : `FontRejected: font '${src}' is not a single TTF/OTF the glyph atlas can parse`);
            }
          });
        },
        (e: unknown) => {
          if (this.manifestFontWanted !== src) {
            if (this.manifestFontInFlight === src) this.manifestFontInFlight = "";
            return;
          }
          settle(false, `FontUnresolved: font '${src}' could not be resolved: ${(e as Error)?.message ?? String(e)}`);
        },
      );
  }

  private reportManifestFont(out: ManifestOutcome): void {
    if (this.onManifestResult) {
      try {
        this.onManifestResult(out);
      } catch (e) {
        console.warn(`[dc-wasm] onManifestResult threw: ${(e as Error)?.message ?? String(e)}`);
      }
    } else if (!out.ok) {
      this.lastErrors.push({ code: "FONT_UNRESOLVED", message: out.error, details: out.font });
      console.warn(`[dc-wasm] manifest font: ${out.error}`);
    }
  }

  /**
   * ENC-1796 — the loaded manifest's declared font: `src` ("" when it declares
   * none), whether this host has loaded its bytes, and whether it is still being
   * resolved.
   */
  manifestFontStatus(): { src: string; loaded: boolean; pending: boolean } {
    const src = this.manifestFontWanted;
    return {
      src,
      loaded: src !== "" && src === this.manifestFontLoaded,
      pending: src !== "" && src === this.manifestFontInFlight,
    };
  }

  /**
   * Lay `text` out at clip-space baseline (clipX, clipY) at `fontSize` pixels
   * into the glyph8 instance buffer `bufferId`, and set geometry `geometryId`'s
   * vertexCount to the glyph count — so a textSDF@1 DrawItem bound to that
   * geometry renders the positioned text. The buffer/geometry(glyph8) scaffolding
   * must already exist (create them via applyControl first); bind the DrawItem
   * AFTER this call so its vertexCount is ≥ 1. Prefer the `drawText` helper
   * (chart/text.ts), which emits the whole ordered sequence for you.
   *
   * Returns the glyph instance count written (0 for empty/all-whitespace text),
   * -1 if no font has been loaded, or -1 if the core is not ready / a render is
   * in flight / control commands are still buffered (unlike control commands
   * this is NOT buffered — it must run against a ready core to return a count and
   * set vertexCount, and must NOT jump ahead of still-buffered create commands
   * for its buffer/geometry; author text after `whenReady()` and not mid-render).
   *
   * @returns glyph count, or -1 (no font, or not-ready/rendering/controls queued).
   */
  setTextGeometry(
    bufferId: number,
    geometryId: number,
    text: string,
    clipX: number,
    clipY: number,
    fontSize: number,
  ): number {
    // Refuse if not ready, mid-render, OR controls are still buffered: running
    // now would execute against the core BEFORE those buffered createBuffer/
    // createGeometry commands, so the target buffer/geometry may not exist yet.
    // This mirrors applyControl's `pendingControl.length > 0` ordering gate.
    if (!this.ready || !this.core || this.rendering || this.pendingControl.length > 0) {
      return -1;
    }
    this.frameDirty = true;
    return this.core.setTextGeometry(
      bufferId,
      geometryId,
      text,
      clipX,
      clipY,
      fontSize,
    );
  }

  /**
   * `setTextGeometry` with an explicit horizontal scale (ENC-1253).
   *
   * Clip space is not square: one clip unit is `width/2` pixels across and
   * `height/2` pixels down, so a layout that scales X and Y by the same number —
   * all `setTextGeometry` can express — renders every string stretched by the
   * canvas's aspect ratio (1.5x on a 1800x1200 target). Nothing downstream
   * compensated: the glyph quads go straight to NDC in the textSDF@1 vertex
   * shader. Pass `xScale = canvas.height / canvas.width` for glyphs with the
   * font's own proportions.
   *
   * Same readiness gate and same return contract as `setTextGeometry`.
   */
  setTextGeometryX(
    bufferId: number,
    geometryId: number,
    text: string,
    clipX: number,
    clipY: number,
    fontSize: number,
    xScale: number,
  ): number {
    if (!this.ready || !this.core || this.rendering || this.pendingControl.length > 0) {
      return -1;
    }
    this.frameDirty = true;
    return this.core.setTextGeometryX(
      bufferId,
      geometryId,
      text,
      clipX,
      clipY,
      fontSize,
      xScale,
    );
  }

  /**
   * Measure `text` as the engine will lay it out, without drawing it (ENC-1253).
   *
   * Every field is in CLIP units relative to a baseline-left origin, from the
   * same `dc::layoutText` loop `setTextGeometry` runs — so a label's reported
   * box is where its glyphs will land. This is the only way JS can learn a
   * string's width: `setTextGeometry` returns a glyph COUNT, and the quads it
   * writes go into the render store, which `getBufferBytes` (an ingest-store
   * reader) does not see.
   *
   * Returns `glyphCount: -1` when no font is loaded OR when the core is not
   * ready / mid-render — the same gate as `setTextGeometry`, because a
   * measurement taken against a core that has not applied its buffered
   * `loadFont` would be silently wrong rather than absent.
   */
  measureText(
    text: string,
    fontSize: number,
    xScale = 1,
  ): {
    advanceWidth: number;
    inkMinX: number;
    inkMaxX: number;
    inkMinY: number;
    inkMaxY: number;
    glyphCount: number;
    glyphPx: number;
  } {
    if (!this.ready || !this.core || this.rendering) {
      return {
        advanceWidth: 0,
        inkMinX: 0,
        inkMaxX: 0,
        inkMinY: 0,
        inkMaxY: 0,
        glyphCount: -1,
        glyphPx: 0,
      };
    }
    return this.core.measureText(text, fontSize, xScale);
  }

  // -------------------- control plane --------------------
  /**
   * Apply one control command. Accepts a JSON string OR an object (engine-host
   * parity); objects are stringified and routed to the WASM core's applyControl
   * (CommandProcessor). Returns { ok } | { ok:false, error }. When the module is
   * still loading the command is buffered (returns ok:true optimistically) and
   * replayed on ready.
   */
  applyControl(
    jsonTextOrObj: string | unknown,
  ): { ok: true } | { ok: false; error: string } {
    let json: string;
    try {
      json =
        typeof jsonTextOrObj === "string"
          ? jsonTextOrObj
          : JSON.stringify(jsonTextOrObj);
    } catch {
      return { ok: false, error: "Control: invalid JSON" };
    }

    this.frameDirty = true;

    // Buffer until ready, or while a render is in flight (ASYNCIFY single-op
    // constraint — see enqueueData). Also buffer whenever controls are already
    // pending: applying directly would jump ahead of the queued commands and
    // break FIFO order (e.g. a runtime setTransform executing before the
    // still-buffered scene-init createTransform → "transform not found").
    // Buffered control replays in order after the render resolves (drainQueued).
    if (!this.ready || !this.core || this.rendering || this.pendingControl.length > 0) {
      this.pendingControl.push(json);
      return { ok: true };
    }

    const r = this.core.applyControl(json);
    if (!r.ok) {
      this.recordControlRejection(json, r.error);
      return { ok: false, error: r.error };
    }
    return { ok: true };
  }

  /** Mark the frame as needing a re-render (after external pan/zoom). */
  markDirty(): void {
    this.frameDirty = true;
  }

  // -------------------- transform convenience (engine-host parity) ----------
  // These compose the JSON the WASM core's CommandProcessor accepts. The core
  // owns the authoritative transform state.
  createTransform(transformId: number): void {
    this.applyControl({ cmd: "createTransform", id: transformId });
  }

  setTransform(transformId: number, params: Partial<TransformParams>): void {
    this.applyControl({ cmd: "setTransform", id: transformId, ...params });
  }

  attachTransform(targetId: number, transformId: number): void {
    // The core's cmdAttachTransform reads `drawItemId` (matching bindDrawItem/
    // setDrawItemColor); emitting `targetId` silently failed to attach, leaving
    // the draw item on the identity transform (geometry rendered off-screen).
    this.applyControl({ cmd: "attachTransform", drawItemId: targetId, transformId });
  }

  // -------------------- buffer/resource convenience (engine-host parity) -----
  createBuffer(bufferId: number): void {
    this.applyControl({ cmd: "createBuffer", id: bufferId });
  }

  deleteDrawItem(id: number): void {
    this.applyControl({ cmd: "delete", kind: "drawItem", id });
  }
  deleteGeometry(id: number): void {
    this.applyControl({ cmd: "delete", kind: "geometry", id });
  }
  deleteTransform(id: number): void {
    this.applyControl({ cmd: "delete", kind: "transform", id });
  }
  deleteBuffer(id: number): void {
    this.applyControl({ cmd: "delete", kind: "buffer", id });
  }

  /** Read back a buffer's CPU bytes (engine-host parity; reads WASM ingest). */
  getBufferBytes(bufferId: number): Uint8Array {
    // Never touch the core while a render is in flight — the ASYNCIFY runtime is
    // parked mid-await and any WASM entry aborts it ("multiple async operations
    // in flight"). Callers just retry (returns empty meanwhile).
    if (!this.core || this.rendering) return new Uint8Array(0);
    // getBufferBytes returns a typed_memory_view into the WASM heap; copy it.
    return Uint8Array.from(this.core.getBufferBytes(bufferId));
  }

  /**
   * Export the live scene as a **SceneDocument JSON string** (ENC-984) — the
   * structural half of a save/snapshot: panes, layers, transforms, geometries,
   * draw items and every style field, in the exact JSON shape the engine's own
   * `parseSceneDocument` + `SceneReconciler` restore from.
   *
   * Pairs with {@link getBufferBytes}: this gives you the STRUCTURE (including
   * each buffer's `byteLength`), that gives you the BYTES. The document does
   * not inline vertex data.
   *
   * Returns `""` when there is no core yet or a render is in flight — the same
   * rule getBufferBytes follows, because any WASM entry during an ASYNCIFY
   * render aborts it. Callers retry.
   *
   * @param compact omit fields sitting at their default value (default false)
   */
  getSceneDocument(compact = false): string {
    if (!this.core || this.rendering) return "";
    return this.core.getSceneDocument(compact);
  }

  // -------------------- thumbnail capture (ENC-778) --------------------
  /**
   * Capture the CURRENT framebuffer as a downscaled PNG **data URL** (Canvas &
   * Tabs Redesign — thumbnails captured at save time, ADR-0003). Reads whatever
   * is already rendered: it needs NO live pipeline or data at call time (a view
   * that has rendered once has a full frame in memory). The rows are flipped with
   * the SAME ENC-696 logic the on-canvas blit uses, so the thumbnail matches the
   * visible chart and is never double-flipped. Returns "" when there is nothing
   * to capture (no core, or a render is in flight, or a zero-sized framebuffer).
   *
   * @param w  thumbnail width  (default 320)
   * @param h  thumbnail height (default 200)
   * @param canvasFactory  optional encode-surface factory (test injection)
   */
  captureThumbnail(
    w: number = DEFAULT_THUMB_W,
    h: number = DEFAULT_THUMB_H,
    canvasFactory?: ThumbnailCanvasFactory,
  ): string {
    const core = this.core;
    // Never touch the core mid-render (ASYNCIFY runtime is parked) — same guard
    // as getBufferBytes/pick. Caller can retry; "" signals "nothing captured".
    if (!core || this.rendering) return "";
    const fbW = core.framebufferWidth();
    const fbH = core.framebufferHeight();
    if (fbW <= 0 || fbH <= 0) return "";
    // framebuffer() is a typed_memory_view into the WASM heap; copy it before the
    // next render can invalidate it (same precaution as blitFramebuffer).
    const view = core.framebuffer();
    const src = view.slice(0, fbW * fbH * 4);
    return framebufferToThumbnailDataURL(src, fbW, fbH, w, h, canvasFactory);
  }

  // -------------------- picking --------------------
  /**
   * Pick the DrawItem under the pixel (x,y). DIVERGENCE FROM engine-host: the
   * WASM GPU pick is ASYNC (renders the pick buffer + reads it back via
   * ASYNCIFY), but the engine-host signature is synchronous. We therefore return
   * the LAST KNOWN pick result synchronously and kick off an async refresh
   * (the result lands on the next call + via the HUD setPick sink). Most pick
   * UIs poll on pointer-move, so the one-frame staleness is invisible. Returns
   * null until the first async pick completes or when not ready.
   */
  pick(x: number, y: number): PickResult {
    if (this.ready && this.core && this.canvas) {
      // Fire-and-forget async refresh through the single-flight gate
      // (ENC-1873); pickAsync updates lastPick when it resolves.
      this.pickAsync(x, y)
        .then(() => this.hud?.setPick?.(this.lastPick?.drawItemId ?? null))
        .catch(() => {
          /* ignore transient pick failures */
        });
    }
    // A copy: the caller may keep or change it without touching lastPick.
    return this.lastPick ? { ...this.lastPick } : null;
  }

  // -------------------- interaction event surface (ENC-634/D4) --------------
  /**
   * Attach a browser pointer/keyboard event surface to a DOM element (defaults to
   * the bound canvas) and route those events into interaction SIGNALS. This is the
   * browser entry point for the interaction layer (SPEC phase-D item 4): DOM
   * pointer/keyboard events → pick() → a JS-side `SignalStore` that mirrors the C++
   * HoverManager / SelectionState / BrushGesture the prebuilt wasm does not expose.
   *
   *   - pointermove → async pick → `hover` signal (+ enter/exit callbacks)
   *   - click       → pick → `selection` signal (single/toggle, shift/ctrl = union)
   *   - drag        → `brush` signal (x-interval | y-interval | rect)
   *   - Escape/arrows → clear / navigate the selection
   *
   * Returns the `EventSurface`; read `.store` for the live signals and call
   * `.detach()` (or the host's `detachInteraction()` / `shutdown()`) to remove the
   * listeners. Pass `options.store` to SHARE one store across several hosts for
   * cross-view linked brushing (ENC-639); per-instance consumers (ENC-640) read the
   * `hover`/`selection` predicates on that store.
   *
   * Idempotent per host: a second call detaches the previous surface first. Throws
   * only if no target is available (no canvas bound and none passed).
   */
  attachInteraction(
    targetOrOptions?: EventTarget | EventSurfaceOptions,
    maybeOptions?: EventSurfaceOptions,
  ): EventSurface {
    // Overloads: attachInteraction(options?) uses the bound canvas;
    // attachInteraction(target, options?) listens on an explicit element.
    let target: EventTarget | null;
    let options: EventSurfaceOptions | undefined;
    if (
      targetOrOptions &&
      typeof (targetOrOptions as EventTarget).addEventListener === "function"
    ) {
      target = targetOrOptions as EventTarget;
      options = maybeOptions;
    } else {
      target = this.canvas;
      options = targetOrOptions as EventSurfaceOptions | undefined;
    }
    if (!target) {
      throw new Error(
        "attachInteraction: no target element (call init(canvas) first or pass a target)",
      );
    }
    this.interaction?.detach();
    // EventSurface only needs pickAsync; `this` satisfies PickEngine.
    this.interaction = new EventSurface(
      target as unknown as import("./interaction/EventSurface").ListenTarget,
      this,
      options,
    );
    return this.interaction;
  }

  /** Remove the interaction event surface's DOM listeners (no-op if none). The
   *  signal store is left intact for any remaining subscribers. */
  detachInteraction(): void {
    this.interaction?.detach();
    this.interaction = null;
  }

  /** The live interaction surface, or null if `attachInteraction` was never called. */
  interactionSurface(): EventSurface | null {
    return this.interaction;
  }

  /** Async pick that resolves to the fresh result (no staleness). */
  async pickAsync(x: number, y: number): Promise<PickResult> {
    if (!this.ready || !this.core || !this.canvas) return null;
    // core.pick() suspends (ASYNCIFY), so it takes the same single-flight gate
    // as core.render() (ENC-1873): wait out whatever suspending call is in
    // flight, then hold the gate so nothing else enters the core until the
    // pick resolves. Re-checked after every wake — another waiter may win.
    while (this.rendering && this.core) {
      await new Promise<void>((resolve) => this.idleWaiters.push(resolve));
    }
    const core = this.core;
    const canvas = this.canvas;
    if (!this.ready || !core || !canvas) return null; // shut down while waiting
    const w = canvas.width || 1;
    const h = canvas.height || 1;
    // (x, y) is a pixel of the PRESENTED canvas. The pick reads a row of the
    // raw readback, which blitFramebuffer row-flips on every frame (DC-L05), so
    // the row under a presented pixel is h-1-y: pick there, or every click
    // lands on the vertical mirror of the mark under the cursor (ENC-1873).
    // Floor, not round: pixel x covers [x, x+1), so a point in the last half
    // pixel of the canvas is still that pixel, never one past the edge.
    const px = Math.floor(x);
    const row = h - 1 - Math.floor(y);
    // ENC-1859: the pointer's cell — the canvas pixels the CSS pixel holding
    // (x, y) covers (a 2x2 block at devicePixelRatio 2). A pointer cannot name
    // one canvas pixel inside it, so a 1 px mark (points@1 / line2d@1) lit
    // anywhere in the cell is hit; every other mark still needs (px, row).
    // ENC-1887: the canvas's fractional content-box size, the same one
    // EventSurface.pickPx scales by — never the integer clientWidth, which at a
    // fractional devicePixelRatio drifts the cell up to half a CSS px.
    const box = canvasLayoutBox(canvas);
    const cx = pointerCell(x, w, box ? box.width : 0);
    const cy = pointerCell(y, h, box ? box.height : 0);
    const generation = this.generation;
    this.rendering = true;
    let id: number;
    let instanceIndex = -1;
    let rowId = -1;
    try {
      // Presented rows [cy.lo, cy.hi] are readback rows [h-1-cy.hi, h-1-cy.lo].
      id = await core.pick(w, h, px, row, cx.lo, h - 1 - cy.hi, cx.hi, h - 1 - cy.lo);
      // ENC-1881: the rest of the result, read while the gate is still held so
      // no other pick can overwrite it. Neither call suspends.
      if (generation === this.generation && id > 0) {
        instanceIndex = core.pickInstanceIndex();
        rowId = core.pickRowId();
      }
    } finally {
      // A pick that outlived a shutdown releases nothing: the gate, the queues
      // and lastPick now belong to whatever core came after it.
      if (generation === this.generation) this.releaseAsync(true);
    }
    if (generation !== this.generation) return null;
    this.lastPick =
      id > 0
        ? {
            drawItemId: id,
            instanceIndex: instanceIndex >= 0 ? instanceIndex : null,
            rowId: rowId >= 0 ? rowId : null,
          }
        : null;
    return this.lastPick;
  }

  /** Release the single-flight gate a suspending core call held (render or
   *  pick): apply what was queued while it was suspended, then wake the callers
   *  waiting for the gate (ENC-1873).
   *
   *  After a PICK, a frame that is due renders before any waiting pick: the
   *  woken waiters run in a microtask, ahead of the next animation frame, so
   *  with picks queued back to back (a pointer moving over the chart) the tick
   *  would find the gate held every time and the chart would freeze until the
   *  pointer stopped. The render takes the gate here, synchronously, and the
   *  waiters wake to find it held and wait their turn. */
  private releaseAsync(afterPick = false): void {
    this.rendering = false;
    // Drain any control/data that arrived while the call was suspended.
    this.drainQueued();
    if (afterPick && this.running && this.frameDirty && this.ready && !this.rendering) {
      this.frameDirty = false;
      void this.renderOnce();
    }
    const waiters = this.idleWaiters;
    this.idleWaiters = [];
    for (const wake of waiters) wake();
  }

  // -------------------- stats / debug --------------------
  getStats(): EngineStats {
    return {
      renderCpuMs: this.stats.renderCpuMs,
      renderCpuMsP95: this.stats.renderCpuMsP95,
      readbackMs: this.stats.readbackMs,
      drawCalls: this.stats.drawCalls,
      ingestedBytesThisFrame: this.stats.ingestedBytesThisFrame,
      uploadedBytesThisFrame: this.stats.uploadedBytesThisFrame,
      activeBuffers: this.stats.activeBuffers,
      queuedBatches: this.stats.queuedBatches,
      droppedBatches: this.stats.droppedBatches,
      droppedBytesThisFrame: this.stats.droppedBytesThisFrame,
      debug: { ...this.stats.debug },
    };
  }

  getLastErrors(): EngineError[] {
    return [...this.lastErrors];
  }

  setDebugToggles(toggles: Partial<EngineStats["debug"]>): void {
    this.stats.debug = { ...this.stats.debug, ...toggles };
    // Forward to the core if it understands a debug command (best-effort).
    this.applyControl({ cmd: "setDebug", ...toggles });
  }

  // -------------------- render loop --------------------
  private scheduleFrame(): void {
    const raf =
      typeof requestAnimationFrame === "function"
        ? requestAnimationFrame
        : (cb: FrameRequestCallback) =>
            setTimeout(() => cb(now()), 16) as unknown as number;
    this.raf = raf(this.tick);
  }

  private readonly tick = (t: number): void => {
    if (!this.running) return;
    // Skip if a render is still in flight — re-entering core.render() while the
    // prior async GPU op is pending aborts the runtime. frameDirty stays set so
    // the next tick (after the in-flight render resolves) redraws.
    if (this.frameDirty && this.ready && !this.rendering) {
      this.frameDirty = false;
      void this.renderOnce();
    }
    this.updateHud(t);
    this.scheduleFrame();
  };

  /** Render one frame: WASM renders offscreen, then we blit to the canvas. */
  async renderOnce(): Promise<void> {
    const core = this.core;
    const canvas = this.canvas;
    if (!core || !canvas) return;
    // Single-flight guard: never start a render while one is in flight (the
    // WASM/WebGPU runtime aborts on overlapping async GPU ops).
    if (this.rendering) {
      this.frameDirty = true;
      return;
    }
    this.rendering = true;

    // The canvas's backing size as the caller left it when this frame started.
    // The render is async, so the caller may resize the canvas before it
    // resolves; see the stale-frame check below (ENC-1814).
    const startW = canvas.width;
    const startH = canvas.height;
    const w = Math.max(1, startW || canvas.clientWidth || 1);
    const h = Math.max(1, startH || canvas.clientHeight || 1);

    const generation = this.generation;
    let status: number;
    try {
      status = await core.render(w, h);
    } finally {
      if (generation === this.generation) this.releaseAsync();
    }
    // Shut down while suspended: the core is disposed, nothing to paint.
    if (generation !== this.generation) return;
    if (status !== 1) {
      this.lastErrors.push({
        code: "VALIDATION_NO_GEOMETRY",
        message: `render failed: ${core.renderMessage()}`,
      });
      return;
    }

    // A stale frame (ENC-1814). If the canvas was resized while this frame was
    // in flight, the framebuffer is the OLD size, and the plain blit would set
    // the canvas back to that size — undoing the resize until the box changed
    // again. Never resize here: paint the stale frame scaled into the canvas
    // as it is now (setting canvas.width cleared it, and in a browser the rAF
    // tick runs BEFORE ResizeObserver, so during a drag every frame is stale —
    // dropping them would leave the chart blank for the whole drag), and leave
    // the frame dirty so the next tick redraws at the present size. Data-driven:
    // the only input is the canvas's own size, at frame start and at present.
    if (canvas.width !== startW || canvas.height !== startH) {
      this.staleFrames++;
      this.frameDirty = true;
      this.blitFramebuffer(false);
      return;
    }

    this.blitFramebuffer();

    // Pull stats from the core.
    const s = core.stats();
    this.stats.renderCpuMs = s.renderCpuMs;
    this.stats.readbackMs = s.readbackMs;
    this.stats.drawCalls = s.drawCalls;
    this.stats.ingestedBytesThisFrame = s.ingestedBytesThisFrame;
    this.stats.uploadedBytesThisFrame = s.uploadedBytesThisFrame;
    this.stats.activeBuffers = s.activeBuffers;
    this.stats.queuedBatches = this.dataQueue.length;
    this.stats.droppedBatches = this.droppedBatches;

    this.frameWindow.push(s.renderCpuMs);
    if (this.frameWindow.length > this.FRAME_WINDOW_MAX) this.frameWindow.shift();
    this.stats.renderCpuMsP95 = percentile(this.frameWindow, 0.95);

    this.hud?.setStats?.(this.getStats());
  }

  /**
   * Flush textures + control commands + data batches buffered while the core was
   * busy (loading, or a render in flight). Applied in order: textures first (so a
   * drawItem that binds a textureId finds its pixels), then control before data
   * (so a geometry/buffer exists before its bytes land). Safe to call only when
   * no render is in flight (the caller guarantees this).
   */
  private drainQueued(): void {
    if (!this.ready || !this.core || this.rendering) return;
    // A font buffered by loadFont() while a render was in flight (ready but
    // rendering) is only otherwise flushed in loadModule (which runs once), so
    // it would be lost — drain it here, before any control, so a queued
    // glyph8/textSDF command finds the atlas ready (ENC-715).
    this.flushPendingFont(this.core);
    if (
      this.pendingTextures.length === 0 &&
      this.pendingControl.length === 0 &&
      this.dataQueue.length === 0 &&
      this.pendingManifest.length === 0
    )
      return;
    if (this.pendingTextures.length > 0) {
      const texs = this.pendingTextures;
      this.pendingTextures = [];
      for (const t of texs) {
        this.core.setTexturePixels(t.textureId, t.pixels, t.w, t.h, t.format);
      }
    }
    if (this.pendingControl.length > 0) {
      const ctrl = this.pendingControl;
      this.pendingControl = [];
      for (const json of ctrl) {
        const r = this.core.applyControl(json);
        if (!r.ok) this.recordControlRejection(json, r.error);
      }
    }
    if (this.dataQueue.length > 0) {
      const batches = this.dataQueue;
      this.dataQueue = [];
      for (const batch of batches) this.core.applyDataBatch(new Uint8Array(batch));
    }
    this.drainManifest();
    this.frameDirty = true;
  }

  /**
   * Blit the WASM framebuffer bytes onto the caller's canvas 2D context.
   *
   * `sizeCanvas` (the normal path) makes the canvas the framebuffer's size.
   * With `false` — a stale frame whose canvas was resized while it rendered
   * (ENC-1814) — the canvas keeps its present size and the frame is drawn
   * scaled to fill it, as a stand-in until the redraw at that size lands. If
   * the sizes already agree, both paths are the same plain putImageData.
   */
  private blitFramebuffer(sizeCanvas = true): void {
    const core = this.core;
    const ctx = this.ctx2d;
    const canvas = this.canvas;
    if (!core || !ctx || !canvas) return;

    const fbW = core.framebufferWidth();
    const fbH = core.framebufferHeight();
    if (fbW <= 0 || fbH <= 0) return;

    // framebuffer() is a typed_memory_view into the WASM heap; copy it before
    // it can be invalidated by the next render.
    const view = core.framebuffer();
    const src = view.slice(0, fbW * fbH * 4);

    // Y-orientation fix (ENC-696, confirmed by ENC-695). The Dawn scene
    // pipelines render with a clip-space Y negation in every backend shader
    // (see DawnTriSolidBackend kTriSolidWgsl: `return vec4(p.x, -p.y, ...)`,
    // added to match the legacy GL bottom-left readback baseline), while the
    // framebuffer readback (DawnDevice::readFramebufferRGBA) is faithfully
    // top-down. Net effect: an authored clip-y-up vertex lands in the BOTTOM
    // rows of framebuffer(). putImageData is also top-down, so a raw blit
    // renders the whole scene upside-down (high prices at the bottom — masked
    // until now because the only live demo was an orientation-ambiguous line).
    // This is the single place every browser frame is painted to a <canvas>,
    // so flip rows here so clip-up == image-up. (A deeper fix — normalizing the
    // shader Y-negation + readback C++-side — is a larger follow-up that needs
    // re-baselining the Dawn golden PNGs and rebuilding the WASM artifact.)
    const rowBytes = fbW * 4;
    const bytes = new Uint8ClampedArray(src.length);
    for (let y = 0; y < fbH; y++) {
      const srcStart = (fbH - 1 - y) * rowBytes;
      bytes.set(src.subarray(srcStart, srcStart + rowBytes), y * rowBytes);
    }
    const img = new ImageData(bytes, fbW, fbH);
    if (sizeCanvas || (canvas.width === fbW && canvas.height === fbH)) {
      if (canvas.width !== fbW) canvas.width = fbW;
      if (canvas.height !== fbH) canvas.height = fbH;
      ctx.putImageData(img, 0, 0);
      return;
    }
    // Stale frame: putImageData cannot scale, so stage it on a scratch canvas
    // and drawImage it over the whole present canvas. No scratch canvas (a
    // non-DOM environment) means nothing is painted; the redraw still comes.
    const scratch = this.staleScratch(fbW, fbH);
    if (!scratch) return;
    scratch.ctx.putImageData(img, 0, 0);
    ctx.drawImage(scratch.canvas, 0, 0, fbW, fbH, 0, 0, canvas.width, canvas.height);
  }

  private scratch: {
    canvas: HTMLCanvasElement | OffscreenCanvas;
    ctx: CanvasRenderingContext2D | OffscreenCanvasRenderingContext2D;
  } | null = null;

  /** A 2D scratch canvas of exactly w x h, reused across stale frames. */
  private staleScratch(w: number, h: number): typeof this.scratch {
    if (!this.scratch) {
      let c: HTMLCanvasElement | OffscreenCanvas | null = null;
      if (typeof OffscreenCanvas === "function") c = new OffscreenCanvas(w, h);
      else if (typeof document !== "undefined") c = document.createElement("canvas");
      const ctx = c?.getContext("2d") as
        | CanvasRenderingContext2D
        | OffscreenCanvasRenderingContext2D
        | null
        | undefined;
      if (!c || !ctx) return null;
      this.scratch = { canvas: c, ctx };
    }
    if (this.scratch.canvas.width !== w) this.scratch.canvas.width = w;
    if (this.scratch.canvas.height !== h) this.scratch.canvas.height = h;
    return this.scratch;
  }

  private updateHud(t: number): void {
    this.frames++;
    const dt = t - this.lastFpsT;
    if (dt >= 250) {
      const fps = (this.frames * 1000) / dt;
      this.hud?.setFps(fps);
      this.hud?.setMem("n/a");
      this.frames = 0;
      this.lastFpsT = t;
    }
  }
}

// -------------------- utils --------------------
function now(): number {
  return typeof performance !== "undefined" ? performance.now() : Date.now();
}

function percentile(values: number[], p: number): number {
  if (values.length === 0) return 0;
  const sorted = [...values].sort((a, b) => a - b);
  const idx = Math.min(
    sorted.length - 1,
    Math.max(0, Math.floor(p * (sorted.length - 1))),
  );
  return sorted[idx];
}

// Touch PIPELINES/PipelineSpec so unused-import lint stays quiet while keeping
// the same pipeline catalog available to consumers via the re-export in index.ts.
const _PIPELINES_REF: Record<PipelineId, PipelineSpec> = PIPELINES;
void _PIPELINES_REF;
