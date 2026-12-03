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

  it("a throwing getComputedStyle falls back", () => {
    withComputedStyle(() => {
      throw new Error("not an element");
    });
    expect(canvasLayoutBox({ nodeType: 1, clientWidth: 8, clientHeight: 6 })).toEqual({ left: 0, top: 0, width: 8, height: 6 });
  });
});
