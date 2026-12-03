// ENC-1795 — play.frames@1 end to end in a browser (chart-fill SPEC D-z).
//
// A KEYED stream keyed by (time at the frame rate, price, depth level), one
// field `size`. The manifest declares `play.frames@1` along `time`, so the view
// draws one frame — the per-key merged state of one time step — at a time.
// keyed by (time, price, level). Frames 100..299 arrive as one LIVE frame; a moment later a REGION reply fills
// the earlier frames 0..99 through the one region form (ingestRegionRanges), as
// chart fill would. The engine reads no clock: this page is the host, and it
// plays by stepping once per 100 ms of animation frames and scrubs by seeking.
//
// Served by the showcase dev server at /manifest-play.html. `?region=0` skips
// the region reply; `?play=1` starts playing; `?mark=point` draws dots
// (ENC-1830); `?mark=rect` draws one bar per price (ENC-1881: a click reports
// the bar's row); `?mark=line2d` draws the line at 1 px on line2d@1 (ENC-1859);
// `?play=0&rewrite=<ms>` rewrites the one frame held, with no play. State for a driver:
// window.__manifestPlay; the host is window.__engine.
import { EngineHost, canvasLayoutBox, type ManifestOutcome, type PickResult } from '@repo/dc-wasm';
import type { DcEngineHostInstance } from '@repo/dc-wasm';

const params = new URLSearchParams(location.search);
const FONT_URL = new URL('../../../third_party/test_font.ttf', import.meta.url).href;
const BUFFER_ID = 9;
const BASE_NS = 1764581400000000000n; // 2026-12-01 09:30:00 UTC
const STEP_NS = 100000000n; // one frame = 100 ms of event time (10 frames/s)
// A book ladder: 10 bid levels below 100.025 and 10 ask levels above it, one
// level per price (so a line through a frame's rows, in tuple order, is clean).
const PRICES = 20; // 99.55 .. 100.50 by 0.05
const priceOf = (p: number) => 99.55 + 0.05 * p;
const levelOf = (p: number) => (p < 10 ? 9 - p : p - 10);
const LIVE_FROM = 100;
const LIVE_TO = 300; // exclusive
const REGION_TO = 100; // the region reply fills frames [0, 100)
const bars = params.get('mark') === 'rect'; // ENC-1881, see the manifest below
const BAR_HALF = 0.02;
const FIELDS = bars ? ['size', 'x0', 'x1', 'base'] : ['size'];
const RECORD_BYTES = 20 + 4 * FIELDS.length + 8; // keys, f32 fields, watermark

const schema = {
  name: 'depth',
  kind: 'depth-frames',
  fields: FIELDS.map((name) => ({ name, dtype: 'STREAM_FIELD_DTYPE_FLOAT32' })),
  live: true,
  bufferId: BUFFER_ID,
  recordLayout: 'STREAM_RECORD_LAYOUT_KEYED',
  keys: [
    {
      name: 'time', dtype: 'STREAM_KEY_DTYPE_INT64', kind: 'STREAM_KEY_KIND_ORDERED',
      grid: { int64Value: STEP_NS.toString() }, eventTime: true,
      encoding: {
        form: 'STREAM_KEY_ENCODING_FORM_COMPACT',
        compact: { base: { int64Value: BASE_NS.toString() }, step: { int64Value: STEP_NS.toString() },
          countDtype: 'STREAM_KEY_COUNT_DTYPE_INT32' },
      },
    },
    { name: 'price', dtype: 'STREAM_KEY_DTYPE_FLOAT64', kind: 'STREAM_KEY_KIND_ORDERED',
      grid: { float64Value: 0.05 }, encoding: {} },
    { name: 'level', dtype: 'STREAM_KEY_DTYPE_INT64', kind: 'STREAM_KEY_KIND_ORDERED', encoding: {} },
  ],
};

// `?play=0` is the CONTROL: the same view with no `play`, fed only the newest
// frame — it must draw exactly what the played view shows at that frame.
const control = params.get('play') === '0';
// `?mark=point` (ENC-1830): a dot chart instead of a line.
const dots = params.get('mark') === 'point';
// `?mark=line2d` (ENC-1859): the line pinned to the 1 px line2d@1 pipeline
// instead of the default lineAA@1.
const line2d = params.get('mark') === 'line2d';
// `?mark=rect` (ENC-1881): one bar per row, price +/- 0.02 wide, from the
// bottom of the plot up to its size. The bar's edges and base ride the stream
// as three more fields (Manifest::build executes no transforms, so a formula
// column cannot supply them; every y of a fitted mark must bind the fitted
// scale, DC-L-1697, so the base is a field too). A frame's rows are sorted by
// (time, price, level), so within the one frame shown row p is price p:
// a click on bar p picks instanceIndex p.
const manifest: Record<string, unknown> = {
  version: 'dc-manifest/1',
  id: 'enc1795-manifest-play',
  data: {
    sources: [{ id: 'book', type: 'stream', stream: 'depth', keys: ['time', 'price', 'level'],
      fields: FIELDS, consume: 'latestPerBucket' }],
  },
  layout: { type: 'pane' },
  font: { type: 'resource', src: FONT_URL },
  scales: [
    { id: 'sx', type: 'linear', domain: [99.5, 100.55], range: [-1, 1] },
    { id: 'sy', type: 'linear', range: [-1, 1] },
  ],
  marks: bars
    ? [
        { id: 'depth', type: 'rect', from: 'book',
          encoding: { x: { scale: 'sx', field: 'x0' }, x2: { scale: 'sx', field: 'x1' },
            y: { scale: 'sy', field: 'base' }, y2: { scale: 'sy', field: 'size' }, color: { value: '#4fc3f7' } } },
      ]
    : [
        // A line by default. `?mark=point` draws the same rows as a dot chart
        // (points@1), which until ENC-1830 never re-uploaded a changed vertex
        // buffer and so showed its first frame forever.
        { id: 'depth', type: dots ? 'point' : 'line', from: 'book',
          ...(line2d ? { pipeline: 'line2d@1' } : {}),
          encoding: { x: { scale: 'sx', field: 'price' }, y: { scale: 'sy', field: 'size' },
            color: { value: '#4fc3f7' } } },
      ],
  fit: [{ type: 'fit.fixed@1', scale: 'sy', min: 0, max: 18 }],
  follow: { type: 'follow.holdOnPan@1' },
  axes: [
    { type: 'axis.x@1', scale: 'sx', title: 'Price' },
    { type: 'axis.y@1', scale: 'sy', title: 'Size' },
  ],
  ...(control ? {} : { play: { type: 'play.frames@1', source: 'book', key: 'time' } }),
};

// Depth that moves with time: one size per (frame, price, level) — deeper
// levels hold more, and a wave runs through the book.
const sizeAt = (n: number, p: number, l: number) =>
  2 + 0.9 * l + 2.5 * (1 + Math.sin(0.12 * n + 0.7 * p)) * (0.6 + 0.4 * Math.cos(0.05 * n + l));
// KEYED records: [time n int32][price f64][level i64][size f32][watermark i64] = 32 B
// (with ?mark=rect, [x0 f32][x1 f32][base f32] follow size: 44 B).
// `phase` shifts the wave, so a rewrite of the same keys carries new sizes.
function records(from: number, to: number, wm: number, phase = 0): Uint8Array {
  const out = new Uint8Array((to - from) * PRICES * RECORD_BYTES);
  const dv = new DataView(out.buffer);
  let o = 0;
  for (let n = from; n < to; n++)
    for (let p = 0; p < PRICES; p++) {
      const l = levelOf(p);
      dv.setInt32(o, n, true);
      dv.setFloat64(o + 4, priceOf(p), true);
      dv.setBigInt64(o + 12, BigInt(l), true);
      dv.setFloat32(o + 20, sizeAt(n + phase, p, l), true);
      if (bars) {
        dv.setFloat32(o + 24, priceOf(p) - BAR_HALF, true);
        dv.setFloat32(o + 28, priceOf(p) + BAR_HALF, true);
        dv.setFloat32(o + 32, 0, true);
      }
      dv.setBigInt64(o + RECORD_BYTES - 8, BigInt(wm), true);
      o += RECORD_BYTES;
    }
  return out;
}
function liveFrame(body: Uint8Array): Uint8Array {
  const out = new Uint8Array(13 + body.length);
  const dv = new DataView(out.buffer);
  dv.setUint8(0, 1);
  dv.setUint32(1, BUFFER_ID, true);
  dv.setUint32(9, body.length, true);
  out.set(body, 13);
  return out;
}

type PlayState = {
  declared: boolean; following?: boolean; hasFrame?: boolean; frame?: number; value?: string;
  rows?: number; heldRows?: number; held?: [number, number] | null;
};
type State = {
  outcomes: ManifestOutcome[];
  play?: PlayState;
  playing: boolean;
  regionIn: boolean;
  rewritten: boolean; // ENC-1830: the ?rewrite=<ms> rewrite has landed
  steps: number;
  ready: boolean;
  clicks: Array<{ x: number; y: number; hit: PickResult }>; // ENC-1881; every mark since ENC-1859
};
const state: State = { outcomes: [], playing: params.get('play') === '1', regionIn: false, rewritten: false, steps: 0, ready: false, clicks: [] };
(window as unknown as { __manifestPlay: State }).__manifestPlay = state;

const canvas = document.getElementById('c') as HTMLCanvasElement;
const dpr = window.devicePixelRatio || 1;
canvas.width = Math.round(canvas.clientWidth * dpr);
canvas.height = Math.round(canvas.clientHeight * dpr);

const host = new EngineHost({ onManifestResult: (o) => state.outcomes.push(o) });
(window as unknown as { __engine: EngineHost }).__engine = host;
host.init(canvas);
host.start();
await host.whenReady();
const core = (host as unknown as { core: DcEngineHostInstance }).core;
core.setPixelRatio(dpr);
const note = (r: ManifestOutcome) => {
  state.outcomes.push(r);
  if (!r.ok) console.error(`[manifest-play] ${r.op} refused: ${r.error}`);
  return r;
};
note(host.registerStreamSchema(JSON.stringify(schema)));
note(host.loadManifest(JSON.stringify(manifest)));
note(host.ingestFrame(liveFrame(records(control ? LIVE_TO - 1 : LIVE_FROM, LIVE_TO, 1))));
host.markDirty();

// `?play=0&rewrite=<ms>` (ENC-1830): with no play, rewrite the one frame held
// in place — the same keys, a higher watermark, new sizes — <ms> after load.
// The per-key merge (higher watermark wins) replaces every row; nothing is
// appended. (A delay, not a clock in the engine: this page is the host.)
const rewriteMs = Number(params.get('rewrite') ?? 0);
if (control && rewriteMs > 0) {
  setTimeout(() => {
    note(host.ingestFrame(liveFrame(records(LIVE_TO - 1, LIVE_TO, 2, 40))));
    state.rewritten = true;
    host.markDirty();
  }, rewriteMs);
}

if (params.get('region') !== '0' && !control) {
  setTimeout(() => {
    const ranges = [{ key: 'time', lo: { int64Value: BASE_NS.toString() },
      hi: { int64Value: (BASE_NS + BigInt(REGION_TO - 1) * STEP_NS).toString() } }];
    note(host.ingestRegionRanges('depth', ranges, records(0, REGION_TO, 1)));
    state.regionIn = true;
    host.markDirty();
  }, 1500);
}

// ENC-1881: every click on the canvas is picked and its result kept in
// state.clicks — the mark's id and the row under the cursor. (Rect-only until
// ENC-1859, which clicks dots and a 1 px line2d@1 line the same way.)
// ENC-1887: a click is taken at its POINTERUP, not the `click` event. Chrome
// reports a MouseEvent's (click, mousedown) offsetX/Y ROUNDED to whole CSS px —
// measured at DPR 1.25: a pointer at x 467.5 gives click offsetX 468 (and
// clientX 467), naming the neighbouring CSS pixel — while a PointerEvent carries
// the exact fractional position (467.5). EventSurface listens to pointer events
// for the same reason.
canvas.addEventListener('pointerup', (e) => {
  if (e.button !== 0) return;
  // ENC-1887: through the canvas's fractional content box, the size pickAsync's
  // pointer cell divides back by — never the integer clientWidth, which at a
  // fractional devicePixelRatio drifts by up to half a CSS px.
  const box = canvasLayoutBox(canvas);
  if (!box) return;
  const x = ((e.offsetX - box.left) * canvas.width) / box.width;
  const y = ((e.offsetY - box.top) * canvas.height) / box.height;
  void host.pickAsync(x, y).then((hit) => state.clicks.push({ x, y, hit }));
});

const $ = (id: string) => document.getElementById(id) as HTMLElement;
const scrub = $('scrub') as HTMLInputElement;
const playBtn = $('play') as HTMLButtonElement;
const input = (o: object) => {
  note(host.setPlayInput(JSON.stringify(o)));
  host.markDirty();
};
playBtn.onclick = () => {
  state.playing = !state.playing;
};
$('live').onclick = () => {
  state.playing = false;
  input({ op: 'live' });
};
scrub.oninput = () => {
  state.playing = false;
  input({ op: 'seek', frame: Number(scrub.value) });
};
(window as unknown as { __play: (o: object) => void }).__play = input;

function readout(s: PlayState) {
  if (!s.declared || !s.hasFrame) return 'frame —';
  const ns = BigInt(s.value ?? '0');
  const ms = Number(ns / 1000000n);
  const t = new Date(ms).toISOString().slice(11, 23);
  return `frame ${s.frame}  ${t}  ${s.rows} rows${s.following ? '  (live)' : ''}`;
}

// The host's pacing: one step per 100 ms of animation frames while playing,
// looping over the frames held. The engine itself never reads a clock.
let last = 0;
function tick(ts: number) {
  const raw = (host as unknown as { rendering: boolean }).rendering ? null : host.playState();
  if (raw) {
    const s = JSON.parse(raw) as PlayState;
    state.play = s;
    state.ready = true;
    if (s.held) {
      scrub.min = String(s.held[0]);
      scrub.max = String(s.held[1]);
    }
    if (s.hasFrame && document.activeElement !== scrub) scrub.value = String(s.frame);
    $('readout').textContent = readout(s);
    if (state.playing && ts - last >= 100 && s.held && s.hasFrame) {
      last = ts;
      if ((s.frame ?? 0) >= s.held[1]) input({ op: 'seek', frame: s.held[0] });
      else input({ op: 'step', by: 1 });
      state.steps++;
    }
  }
  playBtn.textContent = state.playing ? 'Pause' : 'Play';
  requestAnimationFrame(tick);
}
requestAnimationFrame(tick);
