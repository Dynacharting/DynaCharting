/* packages/dc-wasm/src/wasm.ts
 *
 * Typed loader for the ENC-506 dc_engine_host Emscripten module. The module is
 * an ES6 factory (EXPORT_NAME=createDcEngineHost) emitted by the WASM build
 * (core/wasm/dc_engine_host.cpp). It exposes one Embind class, DcEngineHost,
 * whose methods the TS EngineHost wrapper routes to.
 *
 * The .js + .wasm artifacts live in packages/dc-wasm/wasm/. They are built from
 * the C++ core by scripts/build-wasm.sh (documented there). We load the factory
 * lazily so importing @repo/dc-wasm has no side effects until init().
 */

/** Result of DcEngineHost.applyControl — mirrors the C++ value_object. */
export interface DcControlResult {
  ok: boolean;
  error: string;
}

/** Per-frame stats from DcEngineHost.stats() — mirrors the C++ value_object. */
export interface DcEngineStatsRaw {
  /** CPU wall-clock inside DawnSceneRenderer::render — scene walk + draw encode
   *  + submit. NOT a GPU time and NOT a frame budget. ENC-1265; it replaces
   *  `frameMs`, which was assigned by nothing in core/ and read 0.0 forever. */
  renderCpuMs: number;
  /** CPU wall-clock of readFramebufferRGBA — the full-target RGBA8 copy back to
   *  the heap that precedes the canvas blit. ENC-1265. */
  readbackMs: number;
  drawCalls: number;
  culledDrawCalls: number;
  ingestedBytesThisFrame: number;
  uploadedBytesThisFrame: number;
  activeBuffers: number;
}

/**
 * The Embind DcEngineHost instance surface (the C++ class mirrored to JS). All
 * methods are synchronous from JS's view EXCEPT render()/pick(), which SUSPEND
 * via ASYNCIFY (device acquisition + GPU readback) and therefore return a
 * thenable — we `await` them in the TS wrapper.
 */
export interface DcEngineHostInstance {
  applyControl(jsonText: string): DcControlResult;
  applyDataBatch(bytes: Uint8Array): void;
  /**
   * Upload CPU pixels for a logical textureId so the texturedQuad@1 pipeline can
   * sample them (heatmap/spectrogram/weather colormaps). `format` is a
   * dc::TextureFormat code: 0 = R8, 1 = RGBA8. (ENC-532)
   */
  setTexturePixels(
    textureId: number,
    pixels: Uint8Array,
    w: number,
    h: number,
    format: number,
  ): void;
  /**
   * Load a TTF/OTF font into the SDF glyph atlas (textSDF@1). Must be called
   * once before setTextGeometry. Returns true on a successful load. (ENC-589)
   */
  loadFont(fontBytes: Uint8Array): boolean;
  /**
   * Lay out `text` at clip-space (clipX, clipY) baseline into the Glyph8 instance
   * buffer `bufferId` and set geometry `geometryId`'s vertexCount to the glyph
   * count, so a textSDF@1 DrawItem bound to it renders positioned text. The
   * pane/layer/drawItem/buffer/geometry(glyph8)/bind(textSDF@1)/color scaffolding
   * is created via applyControl first. Returns the glyph instance count written,
   * or -1 if no font has been loaded. (ENC-589)
   */
  setTextGeometry(
    bufferId: number,
    geometryId: number,
    text: string,
    clipX: number,
    clipY: number,
    fontSize: number,
  ): number;
  /**
   * `setTextGeometry` with an explicit horizontal scale (ENC-1253). Clip space
   * is not square — one clip unit is `w/2` pixels across and `h/2` down — so the
   * single isotropic scale `setTextGeometry` can express renders every string
   * stretched by the canvas's aspect ratio. Pass `xScale = height/width` for
   * glyphs with the font's own proportions; `setTextGeometry` is this with
   * `xScale = 1`, so no existing caller's output moves.
   */
  setTextGeometryX(
    bufferId: number,
    geometryId: number,
    text: string,
    clipX: number,
    clipY: number,
    fontSize: number,
    xScale: number,
  ): number;
  /**
   * Measure `text` WITHOUT drawing it, running the same `dc::layoutText` loop
   * `setTextGeometry` runs (ENC-1253). Every field is in CLIP units, relative to
   * a baseline-left origin; `glyphCount` is -1 with no font loaded. This is what
   * makes right-aligning a price label, centring a time label, and asserting
   * that label boxes are disjoint possible from JS — the glyph quads themselves
   * go into the RENDER store, which `getBufferBytes` (an ingest reader) cannot
   * see.
   */
  measureText(
    text: string,
    fontSize: number,
    xScale: number,
  ): {
    advanceWidth: number;
    inkMinX: number;
    inkMaxX: number;
    inkMinY: number;
    inkMaxY: number;
    glyphCount: number;
    glyphPx: number;
  };
  render(w: number, h: number): number | Promise<number>;
  /** ENC-1859: (x0, y0)-(x1, y1) is the pointer's cell, inclusive, in the same
   *  (readback) pixels as (x, y): a 1 px mark (points@1 / line2d@1) lit anywhere
   *  in it is hit; every other mark only at (x, y). */
  pick(
    w: number, h: number, x: number, y: number,
    x0: number, y0: number, x1: number, y1: number,
  ): number | Promise<number>;
  /** ENC-1881: the last pick's DawnPickResult::instanceIndex (-1 == none). For a
   *  manifest mark it is the hit row, in the source's shown, sorted rows. Does not
   *  suspend; read it right after `pick` resolves. */
  pickInstanceIndex(): number;
  /** ENC-1881: the last pick's DawnPickResult::rowId — the durable row id from the
   *  PickInstanceTable (-1 == none; always -1 for a manifest mark today). */
  pickRowId(): number;
  dispose(): void;
  framebuffer(): Uint8Array;
  framebufferWidth(): number;
  framebufferHeight(): number;
  renderMessage(): string;
  backend(): string;
  stats(): DcEngineStatsRaw;
  paneCount(): number;
  layerCount(): number;
  drawItemCount(): number;
  bufferCount(): number;
  geometryCount(): number;
  listResources(): string;
  getBufferBytes(bufferId: number): Uint8Array;
  /**
   * ENC-1698 — a RENDER-store buffer (what the renderer draws: manifest marks
   * and axes, setTextGeometry glyphs); `getBufferBytes` reads the ingest store,
   * which never holds compiled bytes. A live heap view: copy it before the next
   * call. Declared here by ENC-1812 (the export shipped untyped).
   */
  getRenderBufferBytes(bufferId: number): Uint8Array;
  /** ENC-1698 — that buffer's content version; it moves on every write. */
  renderBufferVersion(bufferId: number): number;
  bufferSize(bufferId: number): number;
  /**
   * Export the LIVE scene as SceneDocument JSON — the structural half of a
   * save/snapshot (ENC-984). Returns a COPIED JS string, unlike
   * getBufferBytes()/framebuffer() which hand back a live view into the WASM
   * heap that the next call can invalidate; a document is meant to be held, so
   * it is copied at the boundary and is safe to keep across renders.
   *
   * Buffer BYTES are not inlined — the document carries each buffer's
   * byteLength and you read the contents with getBufferBytes(id).
   */
  getSceneDocument(compact: boolean): string;
  /**
   * The manifest instruction catalogue (ENC-1693, SPEC D8), generated from the
   * registry the engine dispatches through — byte-identical to the committed
   * `docs/manifest/catalogue.json`.
   */
  manifestCatalogue(): string;
  /**
   * Load a `dc-manifest/1` view (ENC-1693). `{ ok:false, error }` names the
   * refused instruction / param / key; a rejected manifest changes nothing.
   */
  loadManifest(json: string): { ok: boolean; error: string };
  /**
   * ENC-1796 — the font the loaded manifest declares (`font.resource@1`'s
   * `src`), "" when it declares none or no manifest is loaded. The engine never
   * fetches it: EngineHost resolves it and loads the bytes with `loadFont`.
   */
  manifestFont(): string;
  /**
   * ENC-1696 — device px per layout px (pass `devicePixelRatio`): manifest
   * gutters, axis fonts and line widths are layout px. Refused outside (0, 16].
   */
  setPixelRatio(ratio: number): { ok: boolean; error: string };
  /**
   * ENC-1696 — what the last manifest guide (axis) redraw reported, as a JSON
   * array of strings: a label that did not fit its gutter, `NoFont` (the
   * manifest declares no font, ENC-1796), or a declared font not loaded yet.
   */
  guideWarnings(): string;
  /**
   * Append rows to the loaded manifest's data source `sourceId` (ENC-1693).
   * `columns` names EVERY declared column of the source, all the same length,
   * each a numeric typed array (not BigInt) or an array of numbers; `timestamp`
   * values are integral epoch-ms, `f32` values finite. The view is recompiled
   * into the scene `render()` draws. Refused while a beginFrame is open.
   * LIMITATIONS.md DC-L-1693.
   */
  ingestColumns(
    sourceId: string,
    columns: Record<string, ArrayLike<number>>,
  ): { ok: boolean; error: string };
  /**
   * Register one StreamSchema (ENC-1695, SPEC D9): the `schema` object of the
   * agent's `{"type":"stream-schema","schema":…}` text frame, as a JSON string
   * (treaty dataplane.v1 StreamSchema protojson). Binds its `bufferId` to its
   * logical `name`; a `source.stream@1` in the manifest binds that name. Fails
   * naming the field when the loaded manifest uses one the schema lacks.
   */
  registerStreamSchema(json: string): { ok: boolean; error: string };
  /**
   * Ingest one binary dataplane frame (ENC-1695): one or more 13-byte-header
   * records. Records on a registered bufferId are de-interleaved into the
   * manifest's `source.stream@1` columns; a frame on an unregistered bufferId is
   * counted and dropped, never guessed (and is not an error).
   */
  ingestFrame(frame: Uint8Array): {
    ok: boolean;
    error: string;
    ingestedRecords: number;
    droppedFrames: number;
    droppedUnregisteredFrames: number;
    droppedUnboundFrames: number;
    /**
     * ENC-1890 — JSON `[{"stream","ranges":[KeyRange…]}…]`: per KEYED stream,
     * each declared key's min and max over the records this call took in.
     */
    extents: string;
  };
  /**
   * Remove the manifest view (ENC-1743): its scene objects, the manifest, the
   * registered stream schemas and the drop counters. Recipe/control-path
   * objects are untouched. Called on a `{"type":"view-manifest-cleared"}` frame.
   * Refused (nothing changed) while a beginFrame transaction is open.
   */
  clearManifest(): { ok: boolean; error: string };
  /**
   * One viewport input on the loaded manifest view (ENC-1698, SPEC D5):
   * `{"op":"pan","dx":f}` (dx in window-widths, + = later x),
   * `{"op":"zoom","factor":k,"anchor":a}` (k > 1 zooms in; a in [0,1] stays put)
   * or `{"op":"reset"}`. A pan/zoom only refits the view transform; it never
   * re-encodes data. A pan back in time stops follow (holdOnPan until reset).
   */
  setViewportInput(json: string): { ok: boolean; error: string };
  /** The view's window as JSON: loaded, following, x0/x1, extent, transform (ENC-1698). */
  viewportState(): string;
  /**
   * ENC-1795 — play the frames of a `play.frames@1` view (chart-fill SPEC D-z):
   * `{"op":"seek","frame":n}` (an int32 step count of the played key),
   * `{"op":"step","by":k}` or `{"op":"live"}` (follow the newest frame held).
   * The engine reads no clock: step at your own pace to play, seek to scrub.
   */
  setPlayInput(json: string): { ok: boolean; error: string };
  /**
   * The play state as JSON: `{declared:false}`, or `{declared, source, key,
   * following, hasFrame, frame?, value?, rows, heldRows, held: [lo, hi] | null}`.
   */
  playState(): string;
  /**
   * ENC-1891 — DIAGNOSTIC / TEST ONLY. The merged keyed state of every KEYED
   * source of `stream`, read-only, as JSON `{"stream","sources":[{"source",
   * "keys":[{"name","dtype"}],"fields":[…],"rows":[{"key":[…],"watermark":"…",
   * "fields":[…]}],"error"?}]}` — INT64 key values and watermarks as decimal
   * strings. Changes nothing and renders nothing.
   */
  diagnosticKeyedState(stream: string): string;
  /**
   * Take (and clear) the queued region requests (ENC-1718, SPEC D10), as a JSON
   * array `[{"id","source","stream","x0","x1"}]`, x in bar ordinals, half-open.
   * Queued when the view enters undiscovered space under `discover.onEnter@1`.
   */
  takeRegionRequests(): string;
  /**
   * Ingest region [x0, x1) of `stream` (ENC-1717/1718): whole D9 records
   * `[x][fields…]` (f32 LE, no frame header). An empty array marks the region
   * discovered-and-empty.
   */
  ingestRegion(
    stream: string,
    x0: number,
    x1: number,
    records: Uint8Array,
  ): DcRegionResult;
  /**
   * ENC-1785 — ingest the reply to a region of a KEYED stream: `rangesJson` is
   * a JSON array of protojson KeyRange (treaty dataplane.v1), exactly the
   * `ranges` the request carried; `records` whole KEYED records (no frame
   * header). An empty array marks the region discovered-and-empty.
   */
  ingestRegionRanges(
    stream: string,
    rangesJson: string,
    records: Uint8Array,
  ): DcRegionResult;
  /**
   * ENC-1916 — the same, naming the requests it answers: `idsJson` a JSON array
   * of RegionRequest ids. All of them closed: ignored, `stale` true.
   */
  ingestRegionRanges(
    stream: string,
    rangesJson: string,
    records: Uint8Array,
    idsJson: string,
  ): DcRegionNamedResult;
  /**
   * ENC-1884 — one chunk of a KEYED region reply: merged per key and drawn,
   * held to `rangesJson` (the reply header's ranges). Discovers nothing and
   * retires no request; `answerRegion` does that at the reply's end.
   */
  addRegionRecords(
    stream: string,
    rangesJson: string,
    records: Uint8Array,
  ): DcRegionResult;
  /** ENC-1916 — the same, naming its requests (a chunk of a closed one is ignored). */
  addRegionRecords(
    stream: string,
    rangesJson: string,
    records: Uint8Array,
    idsJson: string,
  ): DcRegionNamedResult;
  /**
   * ENC-1884 — the reply is complete: its ranges are discovered (empty where no
   * record came) and every request they overlap is retired. Adds no records.
   */
  answerRegion(
    stream: string,
    rangesJson: string,
  ): DcRegionResult;
  /**
   * ENC-1916 — the same, naming its requests: it retires exactly the open ones
   * and discovers only the space they hold in flight; all closed: ignored.
   */
  answerRegion(stream: string, rangesJson: string, idsJson: string): DcRegionNamedResult;
  delete(): void;
}

/** The result of a region call (ingestRegion, ingestRegionRanges, addRegionRecords, answerRegion). */
export type DcRegionResult = {
  ok: boolean;
  error: string;
  /** Records ingested, counted once per source bound to the stream. */
  ingestedRecords: number;
  /**
   * ENC-1929 — records parsed from this call's payload, counted ONCE, before
   * the per-source fan-out (ingestedRecords = parsedRecords × bound sources).
   * Sum it over a reply's chunks to check RegionEnd's `count` without knowing
   * the record layout. It counts what was merged: 0 for answerRegion, a stale
   * call and one refused before merging; a call that merged and then failed its
   * discover step has `ok` false WITH its count — sum it whatever `ok` says.
   */
  parsedRecords: number;
  replacedRows: number;
};

/** ENC-1916 — a region call that named its requests. */
export type DcRegionNamedResult = DcRegionResult & {
  /** None of the named requests was open: the call was ignored. */
  stale: boolean;
};

/** The instantiated Emscripten Module: the Embind class + the HEAP view. */
export interface DcEngineHostModule {
  DcEngineHost: { new (): DcEngineHostInstance };
  HEAPU8: Uint8Array;
}

/** The default-exported ES6 module factory. */
export type DcEngineHostFactory = (
  overrides?: Record<string, unknown>,
) => Promise<DcEngineHostModule>;

/**
 * Load + instantiate the dc_engine_host WASM module. `factory` lets callers
 * inject the module (e.g. a test or a custom locateFile); when omitted we import
 * the built artifact from ../wasm/dc_engine_host.js relative to this file.
 *
 * `moduleOverrides` is forwarded to the Emscripten factory (e.g. locateFile to
 * point at the .wasm in a bundler, or a custom canvas — unused here since the
 * canvas is bound by the TS wrapper via putImageData, not by the module).
 */
export async function loadDcEngineHost(
  factory?: DcEngineHostFactory,
  moduleOverrides?: Record<string, unknown>,
): Promise<DcEngineHostModule> {
  let f = factory;
  if (!f) {
    // Vite/bundlers and node both resolve this relative ESM import. The .wasm
    // sits next to the .js; Emscripten's default locateFile finds it.
    const mod = (await import("../wasm/dc_engine_host.js")) as {
      default: DcEngineHostFactory;
    };
    f = mod.default;
  }
  return f(moduleOverrides);
}
