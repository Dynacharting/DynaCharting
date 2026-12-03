// ENC-1887: canvasLayoutBox — the canvas's fractional content box, in the frame
// a pointer's offsetX/Y is measured in.
import { describe, it, expect, vi, afterEach } from "vitest";
import { canvasLayoutBox } from "./layoutBox";

type Style = Record<string, string>;

function withComputedStyle(style: Style | ((el: unknown) => Style)) {
  const fn = vi.fn((el: unknown) => (typeof style === "function" ? style(el) : style));
  vi.stubGlobal("getComputedStyle", fn);
  return fn;
}

afterEach(() => {
  vi.unstubAllGlobals();
});

describe("canvasLayoutBox (ENC-1887)", () => {
  it("reads the fractional content width, not the integer clientWidth", () => {
    withComputedStyle({ width: "1282.41px", height: "711.2px", boxSizing: "content-box" });
    const el = { nodeType: 1, clientWidth: 1282, clientHeight: 711 };
    expect(canvasLayoutBox(el)).toEqual({ left: 0, top: 0, width: 1282.41, height: 711.2 });
  });

  it("offsets by the padding, and takes padding and border out of a border-box width", () => {
    withComputedStyle({
      width: "130.5px",
      height: "90px",
      boxSizing: "border-box",
      paddingLeft: "10px",
      paddingRight: "6px",
      paddingTop: "4px",
      paddingBottom: "2px",
      borderLeftWidth: "1.5px",
      borderRightWidth: "1px",
      borderTopWidth: "1px",
      borderBottomWidth: "1px",
    });
    const box = canvasLayoutBox({ nodeType: 1 });
    expect(box).toEqual({ left: 10, top: 4, width: 112, height: 82 });
  });

  it("a content-box width is used as is, padding only offsets it", () => {
    withComputedStyle({ width: "100.25px", height: "50px", paddingLeft: "3px", paddingTop: "2px" });
    expect(canvasLayoutBox({ nodeType: 1 })).toEqual({ left: 3, top: 2, width: 100.25, height: 50 });
  });

  it("falls back to clientWidth/Height with no usable computed style", () => {
    // A canvas not in a document computes `auto` / "".
    withComputedStyle({ width: "auto", height: "" });
    expect(canvasLayoutBox({ nodeType: 1, clientWidth: 300, clientHeight: 200 })).toEqual({
      left: 0,
      top: 0,
      width: 300,
      height: 200,
    });
  });

  it("a non-DOM target never touches getComputedStyle", () => {
    const fn = withComputedStyle({ width: "999px", height: "999px" });
    expect(canvasLayoutBox({ clientWidth: 40, clientHeight: 30 })).toEqual({ left: 0, top: 0, width: 40, height: 30 });
    expect(fn).not.toHaveBeenCalled();
  });

  it("null when nothing gives a positive size", () => {
    withComputedStyle({ width: "0px", height: "0px" });
    expect(canvasLayoutBox({ nodeType: 1, clientWidth: 0, clientHeight: 0 })).toBeNull();
    expect(canvasLayoutBox({})).toBeNull();
    expect(canvasLayoutBox(null)).toBeNull();
  });

  it("untransformed, the width is the whole device pixels it is painted over", () => {
    // Measured in Chrome 158 at DPR 1.25: computed "1283.2px", rect 1283.2000732
    // (float32) — the painted span is 1604 device px, i.e. exactly 1283.2.
    vi.stubGlobal("devicePixelRatio", 1.25);
    withComputedStyle({ width: "1283.2px", height: "571.2px" });
    const el = { nodeType: 1, getBoundingClientRect: () => ({ left: 0, top: 0, width: 1283.2000732421875, height: 571.2000122070312 }) };
    expect(canvasLayoutBox(el)).toEqual({ left: 0, top: 0, width: 1604 / 1.25, height: 714 / 1.25 });
    // The serialized string is rounded: a 1000.203125 px box reads "1000.2px"
    // and is painted over round(1250.25) = 1250 device px.
    withComputedStyle({ width: "1000.2px", height: "100px" });
    const el2 = { nodeType: 1, getBoundingClientRect: () => ({ left: 0, top: 0, width: 1000.203125, height: 100 }) };
    expect(canvasLayoutBox(el2)!.width).toBe(1250 / 1.25);
  });

  it("snaps the content box's edges where they fall, origin as well as size", () => {
    // Content from viewport x 0.3 to 10.3 at DPR 1.25: device px round(0.375)=0
    // to round(12.875)=13, so 13 device px = 10.4 CSS px are painted, starting
    // at device 0 = CSS 0 — 0.3 before the layout edge offsetX counts from.
    vi.stubGlobal("devicePixelRatio", 1.25);
    withComputedStyle({ width: "10px", height: "8px", paddingLeft: "0.3px" });
    const el = { nodeType: 1, getBoundingClientRect: () => ({ left: 0, top: 0, width: 10.3, height: 8 }) };
    const box = canvasLayoutBox(el)!;
    expect(box.left).toBeCloseTo(0, 12);
    expect(box).toEqual({ left: box.left, top: 0, width: 13 / 1.25, height: 8 });
    // A canvas whose border edge is at viewport (0.6, 41): device 0.75 -> 1 and
    // 51.25 -> 51, so the image starts 0.2 CSS px right of / 0.2 up from it.
    withComputedStyle({ width: "100px", height: "20px" });
    const el2 = { nodeType: 1, getBoundingClientRect: () => ({ left: 0.6, top: 41, width: 100, height: 20 }) };
    const b2 = canvasLayoutBox(el2)!;
    expect(b2.left).toBeCloseTo(0.2, 12);
    expect(b2.top).toBeCloseTo(-0.2, 12);
    expect(b2.width).toBe(125 / 1.25);
  });

  it("an element transform of its own keeps the computed box, even at equal size", () => {
    // scaleX(-1) leaves the rect's size unchanged; comparing sizes cannot see it.
    vi.stubGlobal("devicePixelRatio", 1.25);
    withComputedStyle({ width: "1000.2px", height: "100px", transform: "matrix(-1, 0, 0, 1, 0, 0)" });
    const el = { nodeType: 1, getBoundingClientRect: () => ({ left: 0.6, top: 0, width: 1000.2, height: 100 }) };
    expect(canvasLayoutBox(el)).toEqual({ left: 0, top: 0, width: 1000.2, height: 100 });
  });

  it("under a CSS transform the rect disagrees and the computed size is kept", () => {
    vi.stubGlobal("devicePixelRatio", 1.25);
    withComputedStyle({ width: "1000.2px", height: "100px" });
    const el = { nodeType: 1, getBoundingClientRect: () => ({ left: 0, top: 0, width: 500.1015625, height: 50 }) };
    expect(canvasLayoutBox(el)).toEqual({ left: 0, top: 0, width: 1000.2, height: 100 });
  });

  it("a throwing getComputedStyle falls back", () => {
    withComputedStyle(() => {
      throw new Error("not an element");
    });
    expect(canvasLayoutBox({ nodeType: 1, clientWidth: 8, clientHeight: 6 })).toEqual({ left: 0, top: 0, width: 8, height: 6 });
  });
});
