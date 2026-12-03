// ENC-1796 — the manifest path, end to end in a browser, with a DECLARED font.
//
// The manifest is the forum default's shape (stream bars with a time basis,
// candles, scale.time on x, fit.visibleX, follow, an x and a y axis with
// titles) plus `"font":{"type":"resource","src":…}`. Nothing here loads a font:
// EngineHost resolves the manifest's `src` (default resolver: fetch the URL)
// and the engine draws the tick labels through its own glyph atlas.
//
// Served by the showcase dev server at /manifest-font.html. `?font=0` drops the
// font section (the NoFont case); `?fontSrc=<url>` declares a different font.
// State for a driver: window.__manifestFont.
import { EngineHost, type ManifestOutcome } from '@repo/dc-wasm';
import type { DcEngineHostInstance } from '@repo/dc-wasm';

const params = new URLSearchParams(location.search);
// `?fontSrc=<url>` declares another font (ENC-1810 shot Liberation Sans, the
// customer-layer font, through it); the default is the repo's test font.
const FONT_URL =
  params.get('fontSrc') ?? new URL('../../../third_party/test_font.ttf', import.meta.url).href;
const withFont = params.get('font') !== '0';

// 2026-12-01 09:30 UTC, one bar a minute — clock-time ticks like 09:30, 10:00.
// `?baseMs=&periodMs=` move it (ENC-1810 shot second labels like 18:58:30).
const BASE_MS = Number(params.get('baseMs') ?? Date.UTC(2026, 11, 1, 9, 30));
const PERIOD_MS = params.get('periodMs') ?? '60000';
// `?bars=<n>` draws fewer, wider bars (ENC-1815 measured the wick at DPR 1 and 2).
const BARS = Number(params.get('bars') ?? 150);
const BUFFER_ID = 7;

const schema = {
  name: 'bars',
  kind: 'ohlc-bars',
  fields: ['o', 'h', 'l', 'c'].map((name) => ({ name, dtype: 'STREAM_FIELD_DTYPE_FLOAT32' })),
  timeBasis: { baseMs: String(BASE_MS), periodMs: PERIOD_MS, epochKnown: true },
  retentionRecords: 1000,
  live: true,
  bufferId: BUFFER_ID,
};

const manifest: Record<string, unknown> = {
  version: 'dc-manifest/1',
  id: 'enc1796-manifest-font',
  data: {
    sources: [
      { id: 'bars', type: 'stream', stream: 'bars', kind: 'ohlc-bars', fields: ['o', 'h', 'l', 'c'], consume: 'latestPerBucket' },
    ],
  },
  layout: { type: 'pane' },
  scales: [
    { id: 'x', type: 'time', domainFrom: { data: 'bars', field: 'x' }, range: [-1, 1] },
    { id: 'y', type: 'linear', range: [-1, 1] },
  ],
  marks: [
    {
      id: 'candles',
      type: 'candle',
      from: 'bars',
      encoding: {
        x: { scale: 'x', field: 'x' },
        yOpen: { scale: 'y', field: 'o' },
        yHigh: { scale: 'y', field: 'h' },
        yLow: { scale: 'y', field: 'l' },
        yClose: { scale: 'y', field: 'c' },
        width: { value: 0.03 },
        color: { condition: { value: '#26a69a' }, value: '#ef5350' },
      },
    },
  ],
  fit: [{ type: 'fit.visibleX@1', scale: 'y' }],
  follow: { type: 'follow.live@1' },
  axes: [
    { type: 'axis.x@1', scale: 'x', title: 'Time (UTC)' },
    { type: 'axis.y@1', scale: 'y', title: 'Price' },
  ],
};
// `?fontPx=<n>` sets both axes' label size (default 11; ENC-1810 shot 11 and 13).
const FONT_PX = params.get('fontPx');
if (FONT_PX) for (const a of manifest.axes as Record<string, unknown>[]) a.fontPx = Number(FONT_PX);
// `?titleInset=<n>` sets axis.y@1's title inset, layout px (ENC-1811; default 3).
const TITLE_INSET = params.get('titleInset');
if (TITLE_INSET)
  for (const a of manifest.axes as Record<string, unknown>[])
    if (a.type === 'axis.y@1') a.titleInset = Number(TITLE_INSET);
if (withFont) manifest.font = { type: 'resource', src: FONT_URL };
// `?line=1` adds a close-price line mark (lineAA@1, 1 layout px) over the
// candles — ENC-1813 shot its width at devicePixelRatio 1 and 2.
if (params.get('line') === '1') {
  (manifest.marks as Record<string, unknown>[]).push({
    id: 'close',
    type: 'line',
    from: 'bars',
    encoding: { x: { scale: 'x', field: 'x' }, y: { scale: 'y', field: 'c' }, color: { value: '#ffd54f' } },
  });
}

function barFrame(n: number): Uint8Array {
  const out = new Uint8Array(13 + n * 20);
  const dv = new DataView(out.buffer);
  dv.setUint8(0, 1);
  dv.setUint32(1, BUFFER_ID, true);
  dv.setUint32(5, 0, true);
  dv.setUint32(9, n * 20, true);
  let c = 100;
  for (let i = 0; i < n; i++) {
    const o = c;
    c = o + 1.2 * Math.sin(0.21 * i) + 0.4 * Math.cos(0.9 * i);
    const h = Math.max(o, c) + 0.6;
    const l = Math.min(o, c) - 0.6;
    [i, o, h, l, c].forEach((v, j) => dv.setFloat32(13 + i * 20 + j * 4, v, true));
  }
  return out;
}

type State = {
  outcomes: ManifestOutcome[];
  fontStatus?: ReturnType<EngineHost['manifestFontStatus']>;
  guideWarnings?: string[];
  ready: boolean;
};
const state: State = { outcomes: [], ready: false };
(window as unknown as { __manifestFont: State }).__manifestFont = state;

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
for (const r of [
  host.registerStreamSchema(JSON.stringify(schema)),
  host.loadManifest(JSON.stringify(manifest)),
  host.ingestFrame(barFrame(BARS)),
]) {
  state.outcomes.push(r);
  if (!r.ok) console.error(`[manifest-font] ${r.op} refused: ${r.error}`);
}
host.markDirty();

// Publish what the engine says, read between renders.
setInterval(() => {
  state.fontStatus = host.manifestFontStatus();
  if (!(host as unknown as { rendering: boolean }).rendering) {
    state.guideWarnings = JSON.parse(core.guideWarnings()) as string[];
    state.ready = true;
  }
}, 250);
