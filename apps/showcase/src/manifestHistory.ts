// ENC-1895 — panning back for history on krn's key shape, in a browser.
//
// krn sends its event-time key FULL (int64 ns) with a grid (the bucket period)
// and no compact form. Nick's ruling (2026-12-02): the VIEW declares the
// compact base — `keyForm: {time: {form: "compact", base}}`, step = the grid —
// so discover.onEnter@1 can measure the key in steps and ask for the space the
// view enters. Region requests carry the key's own units (ns), and the reply's
// records are FULL ns, exactly as krn_fill would send them.
//
// This page is the host: 120 one-minute live bars arrive at load (14:30..16:29
// UTC, 2026-10-22); every region request the engine queues is answered on the
// next animation frame with one bar per minute of its range (`?answer=0` is the
// control: requests are counted but never answered, so no history is drawn).
// The bars are a deterministic function of the minute, so a bar answered as
// history and the same bar seen live are identical.
//
// Served by the showcase dev server at /manifest-history.html. State for a
// driver: window.__manifestHistory; the host is window.__engine;
// window.__pan(dx) pans by dx window-widths.
import { EngineHost, type ManifestOutcome, type RegionRequest } from '@repo/dc-wasm';
import type { DcEngineHostInstance } from '@repo/dc-wasm';

const params = new URLSearchParams(location.search);
const FONT_URL = new URL('../../../third_party/test_font.ttf', import.meta.url).href;
const BUFFER_ID = 11;
const BASE_NS = 1792627200000000000n; // 2026-10-22 00:00:00 UTC — the view's declared base
const MIN_NS = 60000000000n; // the stream's grid: one-minute bars
const LIVE_FROM = 870; // 14:30
const LIVE_TO = 990; // exclusive: 16:29 is the last live bar
const answer = params.get('answer') !== '0';
const RECORD_BYTES = 8 + 16 + 8; // [time i64][o h l c f32][watermark i64]

// krn's shape: no `compact` in the time key's encoding.
const schema = {
  name: 'kbars',
  kind: 'ohlc-bars',
  fields: ['o', 'h', 'l', 'c'].map((name) => ({ name, dtype: 'STREAM_FIELD_DTYPE_FLOAT32' })),
  live: true,
  bufferId: BUFFER_ID,
  recordLayout: 'STREAM_RECORD_LAYOUT_KEYED',
  keys: [{
    name: 'time', dtype: 'STREAM_KEY_DTYPE_INT64', kind: 'STREAM_KEY_KIND_ORDERED',
    grid: { int64Value: MIN_NS.toString() }, eventTime: true, encoding: {},
  }],
};

const manifest = {
  version: 'dc-manifest/1',
  id: 'enc1895-manifest-history',
  data: {
    sources: [{
      id: 'bars', type: 'stream', stream: 'kbars', keys: ['time'], fields: ['o', 'h', 'l', 'c'],
      consume: 'latestPerBucket',
      keyForm: { time: { form: 'compact', base: BASE_NS.toString() } },
    }],
  },
  layout: { type: 'pane' },
  font: { type: 'resource', src: FONT_URL },
  scales: [
    { id: 'xt', type: 'time', domain: [LIVE_TO - 120, LIVE_TO], range: [-1, 1] },
    { id: 'sy', type: 'linear', range: [-1, 1] },
  ],
  marks: [{
    id: 'candles', type: 'candle', from: 'bars', pipeline: 'instancedCandle@1',
    encoding: {
      x: { scale: 'xt', field: 'time' },
      yOpen: { scale: 'sy', field: 'o' }, yClose: { scale: 'sy', field: 'c' },
      yHigh: { scale: 'sy', field: 'h' }, yLow: { scale: 'sy', field: 'l' },
      width: { value: 0.006 },
    },
  }],
  fit: [{ type: 'fit.visibleX@1', scale: 'sy' }],
  follow: { type: 'follow.holdOnPan@1' },
  discover: [{ type: 'discover.onEnter@1', source: 'bars' }],
  axes: [
    { type: 'axis.x@1', scale: 'xt', title: 'Time (UTC)' },
    { type: 'axis.y@1', scale: 'sy', title: 'Price' },
  ],
};

// One bar per minute n (steps from the base), a deterministic random walk.
function bar(n: number): [number, number, number, number] {
  const mid = 180 + 6 * Math.sin(n / 37) + 3 * Math.sin(n / 9.3) + 1.2 * Math.sin(n * 1.7);
  const o = mid + 0.6 * Math.sin(n * 2.3);
  const c = mid + 0.6 * Math.sin(n * 2.3 + 1.9);
  return [o, Math.max(o, c) + 0.4 + 0.3 * Math.abs(Math.sin(n)), Math.min(o, c) - 0.4 - 0.3 * Math.abs(Math.cos(n)), c];
}
// FULL records for minutes [n0, n1): the key as int64 ns, base + n * grid.
function records(n0: number, n1: number, wm: bigint): Uint8Array {
  const out = new Uint8Array(Math.max(0, n1 - n0) * RECORD_BYTES);
  const dv = new DataView(out.buffer);
  let o = 0;
  for (let n = n0; n < n1; n++) {
    dv.setBigInt64(o, BASE_NS + BigInt(n) * MIN_NS, true);
    bar(n).forEach((v, i) => dv.setFloat32(o + 8 + 4 * i, v, true));
    dv.setBigInt64(o + 24, wm, true);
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
// A request's time range, inclusive, in ns -> the minutes it covers.
function minutesOf(r: RegionRequest): [number, number] {
  const k = r.ranges?.find((x) => x.key === 'time');
  const lo = BigInt((k?.lo as { int64Value: string }).int64Value);
  const hi = BigInt((k?.hi as { int64Value: string }).int64Value);
  return [Number((lo - BASE_NS) / MIN_NS), Number((hi - BASE_NS) / MIN_NS) + 1];
}

type Answered = { id: number; x0: number; x1: number; lo: string; hi: string; records: number; ok: boolean; error: string };
type State = {
  outcomes: ManifestOutcome[];
  requests: RegionRequest[];
  answered: Answered[];
  rows: number;
  firstBarNs: string | null; // the earliest bar held, exact ns
  view: unknown;
  ready: boolean;
};
const state: State = { outcomes: [], requests: [], answered: [], rows: 0, firstBarNs: null, view: null, ready: false };
(window as unknown as { __manifestHistory: State }).__manifestHistory = state;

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
  if (!r.ok) console.error(`[manifest-history] ${r.op} refused: ${r.error}`);
  return r;
};
note(host.registerStreamSchema(JSON.stringify(schema)));
note(host.loadManifest(JSON.stringify(manifest)));
note(host.ingestFrame(liveFrame(records(LIVE_FROM, LIVE_TO, 2n))));
host.markDirty();

const pan = (dx: number) => {
  note(host.setViewportInput(JSON.stringify({ op: 'pan', dx })));
  host.markDirty();
};
(window as unknown as { __pan: (dx: number) => void }).__pan = pan;
const $ = (id: string) => document.getElementById(id) as HTMLElement;
$('back').onclick = () => pan(-0.5);
$('fwd').onclick = () => pan(0.5);

const hhmm = (ns: bigint) => new Date(Number(ns / 1000000n)).toISOString().slice(11, 16);

// The host loop: forward every queued request to the "L1" (this page) and
// answer it with ONE call, over the ranges it carried; read the state back.
function tick() {
  const qs = host.takeRegionRequests();
  if (qs) {
    for (const q of qs) {
      state.requests.push(q);
      if (!answer) continue;
      const [n0, n1] = minutesOf(q);
      const r = note(host.ingestRegionRanges(q.stream, q.ranges ?? [], records(n0, n1, 1n)));
      const k = q.ranges?.[0];
      state.answered.push({ id: q.id, x0: q.x0, x1: q.x1,
        lo: (k?.lo as { int64Value: string }).int64Value, hi: (k?.hi as { int64Value: string }).int64Value,
        records: n1 - n0, ok: r.ok, error: r.error ?? '' });
      host.markDirty();
    }
  }
  const ks = host.diagnosticKeyedState('kbars');
  const v = host.viewportState();
  if (ks && v) {
    const rows = ks.sources[0]?.rows ?? [];
    state.rows = rows.length;
    state.firstBarNs = rows.length ? String(rows[0].keys[0]) : null;
    state.view = JSON.parse(v);
    state.ready = true;
    $('readout').textContent = `${state.rows} bars held` +
      (rows.length ? ` from ${hhmm(BigInt(rows[0].keys[0] as bigint))}` : '') +
      `  ·  ${state.requests.length} region requests, ${state.answered.length} answered` +
      (answer ? '' : ' (control: answer=0)');
  }
  requestAnimationFrame(tick);
}
requestAnimationFrame(tick);
