/**
 * ENC-1887: the canvas's CONTENT box — the box its backing pixels are drawn
 * into — in untransformed CSS px, FRACTIONAL, with its offset from the padding
 * edge (the origin of a pointer's offsetX/Y).
 *
 * `clientWidth`/`clientHeight` are integers: at devicePixelRatio 1.25 the
 * showcase canvas lays out 1282.4 CSS px wide over 1603 backing px, while
 * `clientWidth` is 1282, so a CSS -> canvas map built on it drifts by up to
 * half a CSS px across the canvas and a click one CSS pixel beside a 1 px line
 * picks it (LIMITATIONS.md DC-L-1859 item 6). The computed style's `width` is
 * the used layout width, fractional and unaffected by a CSS transform — the
 * same frame offsetX/Y are measured in — and, untransformed, it is snapped to
 * the whole device pixels the canvas is painted over (see `snapped`).
 *
 * Read live on every call, not cached: a cache refreshed by a ResizeObserver is
 * stale between a layout change and its callback, and a pick in that window
 * would map with the old size. Reading a computed style on clean layout is
 * cheap, and pointer events arrive on clean layout.
 *
 * EventSurface.pickPx and EngineHost.pickAsync's `pointerCell` must both use
 * this: moving only one to a fractional size makes them disagree (DC-L-1859
 * item 6).
 *
 * Falls back to `clientWidth`/`clientHeight` (padding box, origin 0) where
 * there is no computed style (a non-DOM target, a canvas not in a document);
 * returns null when neither yields a positive size.
 */
export type LayoutBox = { left: number; top: number; width: number; height: number };

type StyleLike = {
  width?: string;
  height?: string;
  boxSizing?: string;
  paddingLeft?: string;
  paddingRight?: string;
  paddingTop?: string;
  paddingBottom?: string;
  borderLeftWidth?: string;
  borderRightWidth?: string;
  borderTopWidth?: string;
  borderBottomWidth?: string;
};

const px = (s: string | undefined): number => {
  const v = parseFloat(s ?? "");
  return Number.isFinite(v) ? v : 0;
};

/**
 * The size the canvas is PAINTED at. The computed style's width is a serialized
 * string, rounded to 6 significant digits ("1283.2px"; a 1000.203125 px box
 * reads "1000.2px"), and above 1000 px that 0.01 px can move a cell boundary
 * across a canvas pixel. The bounding rect is no better: it is float32
 * (1283.2000732 for 1283.2), which puts an exact boundary (CSS 260 -> canvas
 * 325 at 1.25) a hair short of it. But neither is what the user sees: Chrome
 * paints a canvas's content into its rect SNAPPED to device pixels, so on
 * screen its backing pixels span a whole number of device pixels, and a pointer
 * position in CSS px is a device position over devicePixelRatio. So, when no
 * CSS transform is scaling the box (the rect agrees with the computed size to
 * within the string's rounding), the size is that snapped device span over the
 * ratio — exact, and the same geometry the screen shows. Otherwise (a transform,
 * no rect, no ratio) the computed size as is.
 */
function snapped(
  v: number,
  el: unknown,
  axis: "width" | "height",
  edge: number,
  lead: number,
): number {
  const dpr = (globalThis as { devicePixelRatio?: unknown }).devicePixelRatio;
  if (typeof dpr !== "number" || !(dpr > 0) || !Number.isFinite(dpr)) return v;
  const rectOf = (el as { getBoundingClientRect?: () => Record<string, unknown> }).getBoundingClientRect;
  if (typeof rectOf !== "function") return v;
  let rect: Record<string, unknown>;
  try {
    rect = rectOf.call(el);
  } catch {
    return v;
  }
  const size = rect[axis];
  const start = rect[axis === "width" ? "left" : "top"];
  if (typeof size !== "number" || typeof start !== "number" || !Number.isFinite(size) || !Number.isFinite(start))
    return v;
  const tol = Math.pow(10, Math.floor(Math.log10(v)) - 5); // one unit in the 6th digit
  if (!(Math.abs(size - edge - v) <= tol)) return v; // a transform scales the rect
  const s0 = start + lead; // the content box's leading edge, viewport CSS px
  const devicePx = Math.round((s0 + v) * dpr) - Math.round(s0 * dpr);
  return devicePx > 0 ? devicePx / dpr : v;
}

export function canvasLayoutBox(el: unknown): LayoutBox | null {
  const gcs = (globalThis as { getComputedStyle?: (e: unknown) => StyleLike }).getComputedStyle;
  if (typeof gcs === "function" && el && typeof (el as { nodeType?: unknown }).nodeType === "number") {
    let cs: StyleLike | null = null;
    try {
      cs = gcs(el);
    } catch {
      cs = null;
    }
    if (cs) {
      let w = parseFloat(cs.width ?? "");
      let h = parseFloat(cs.height ?? "");
      const pl = px(cs.paddingLeft);
      const pt = px(cs.paddingTop);
      const edgeX = pl + px(cs.paddingRight) + px(cs.borderLeftWidth) + px(cs.borderRightWidth);
      const edgeY = pt + px(cs.paddingBottom) + px(cs.borderTopWidth) + px(cs.borderBottomWidth);
      if (cs.boxSizing === "border-box") {
        // The resolved width of a border-box element is its border box.
        w -= edgeX;
        h -= edgeY;
      }
      if (w > 0 && h > 0) {
        const bl = px(cs.borderLeftWidth);
        const bt = px(cs.borderTopWidth);
        return {
          left: pl,
          top: pt,
          width: snapped(w, el, "width", edgeX, bl + pl),
          height: snapped(h, el, "height", edgeY, bt + pt),
        };
      }
    }
  }
  const c = el as { clientWidth?: unknown; clientHeight?: unknown };
  if (
    typeof c?.clientWidth === "number" &&
    typeof c.clientHeight === "number" &&
    c.clientWidth > 0 &&
    c.clientHeight > 0
  ) {
    return { left: 0, top: 0, width: c.clientWidth, height: c.clientHeight };
  }
  return null;
}
