// ENC-1814: an in-flight frame must never undo a canvas resize.
//
// core.render() is async. If the caller resizes the canvas while a frame is in
// flight, that frame's framebuffer is the OLD size, and blitFramebuffer used to
// set canvas.width/height back to it — so the chart sat at the wrong size until
// the box changed again (found by ENC-1809 on a drag-resize). The host now
// paints such a stale frame SCALED into the canvas as it is (never resizing
// it), and redraws at the canvas's present size.
//
// The fake core renders at exactly the (w, h) it is asked for, as the real one
// does, and lets the test decide when each render resolves — so "mid-frame" is
// a fact of the test, not a timing. The drag test drives the real `tick` with
// a hand-cranked requestAnimationFrame in the browser's own order (rAF
// callbacks run before ResizeObserver), which is the ordering that makes every
// frame of a moving drag stale.

import { describe, it, expect, vi, beforeAll, afterEach } from "vitest";
import { EngineHost } from "./EngineHost";

beforeAll(() => {
  if (typeof (globalThis as { ImageData?: unknown }).ImageData === "undefined") {
    (globalThis as { ImageData: unknown }).ImageData = class {
      data: Uint8ClampedArray;
      width: number;
      height: number;
      constructor(data: Uint8ClampedArray, width: number, height: number) {
        this.data = data;
        this.width = width;
        this.height = height;
      }
    };
  }
});

afterEach(() => {
  vi.unstubAllGlobals();
});

/** A stand-in OffscreenCanvas: records what was staged on it. */
function stubOffscreenCanvas() {
  const staged = vi.fn();
  class FakeOffscreen {
    width: number;
    height: number;
    constructor(w: number, h: number) {
      this.width = w;
      this.height = h;
    }
    getContext() {
      return { putImageData: staged };
    }
  }
  vi.stubGlobal("OffscreenCanvas", FakeOffscreen);
  return staged;
}

function harness(initialW: number, initialH: number) {
  let fbW = 0;
  let fbH = 0;
  const renders: Array<{ w: number; h: number; resolve: () => void }> = [];
  const fakeCore = {
    render: (w: number, h: number) =>
      new Promise<number>((resolve) => {
        renders.push({
          w,
          h,
          resolve: () => {
            fbW = w;
            fbH = h;
            resolve(1);
          },
        });
      }),
    renderMessage: () => "",
    framebufferWidth: () => fbW,
    framebufferHeight: () => fbH,
    framebuffer: () => new Uint8Array(fbW * fbH * 4),
    stats: () => ({
      renderCpuMs: 0,
      readbackMs: 0,
      drawCalls: 0,
      ingestedBytesThisFrame: 0,
      uploadedBytesThisFrame: 0,
      activeBuffers: 0,
    }),
  };
  const putImageData = vi.fn();
  const drawImage = vi.fn();
  // Assigning canvas.width/height clears a real canvas; record when it does.
  let clears = 0;
  let w = initialW;
  let h = initialH;
  const canvas = {
    get width() {
      return w;
    },
    set width(v: number) {
      w = v;
      clears++;
    },
    get height() {
      return h;
    },
    set height(v: number) {
      h = v;
      clears++;
    },
  } as HTMLCanvasElement;

  const host = new EngineHost();
  const hp = host as unknown as Record<string, unknown>;
  hp.core = fakeCore;
  hp.ctx2d = { putImageData, drawImage } as unknown as CanvasRenderingContext2D;
  hp.canvas = canvas;

  return {
    host,
    canvas,
    renders,
    putImageData,
    drawImage,
    clears: () => clears,
    frameDirty: () => hp.frameDirty as boolean,
    stale: () => hp.staleFrames as number,
  };
}

describe("EngineHost: an in-flight frame does not undo a resize (ENC-1814)", () => {
  it("a resize mid-frame ends at the latest requested size", async () => {
    const staged = stubOffscreenCanvas();
    const t = harness(300, 200);
    const first = t.host.renderOnce();
    expect(t.renders).toHaveLength(1);
    expect(t.renders[0]).toMatchObject({ w: 300, h: 200 });

    // The caller resizes the canvas while that frame is in flight.
    t.canvas.width = 640;
    t.canvas.height = 480;
    const clearsAfterResize = t.clears();

    t.renders[0].resolve();
    await first;

    // The stale 300x200 frame did not set the canvas back...
    expect([t.canvas.width, t.canvas.height]).toEqual([640, 480]);
    expect(t.clears()).toBe(clearsAfterResize);
    expect(t.stale()).toBe(1);
    // ...it was painted scaled over the whole present canvas instead...
    expect(t.putImageData).not.toHaveBeenCalled();
    expect(staged).toHaveBeenCalledTimes(1);
    expect(t.drawImage).toHaveBeenCalledTimes(1);
    expect(t.drawImage.mock.calls[0].slice(1)).toEqual([0, 0, 300, 200, 0, 0, 640, 480]);
    // ...and the host still owes a frame, so the next tick redraws.
    expect(t.frameDirty()).toBe(true);

    // The redraw renders at the canvas's present size and paints it 1:1.
    const second = t.host.renderOnce();
    expect(t.renders[1]).toMatchObject({ w: 640, h: 480 });
    t.renders[1].resolve();
    await second;
    expect([t.canvas.width, t.canvas.height]).toEqual([640, 480]);
    expect(t.putImageData).toHaveBeenCalledTimes(1);
    const img = t.putImageData.mock.calls[0][0] as ImageData;
    expect([img.width, img.height]).toEqual([640, 480]);
    expect(t.drawImage).toHaveBeenCalledTimes(1);
  });

  it("several resizes in one frame end at the last one", async () => {
    stubOffscreenCanvas();
    const t = harness(300, 200);
    const first = t.host.renderOnce();
    for (const [w, h] of [
      [310, 205],
      [330, 215],
      [355, 230],
    ]) {
      t.canvas.width = w;
      t.canvas.height = h;
    }
    t.renders[0].resolve();
    await first;
    expect([t.canvas.width, t.canvas.height]).toEqual([355, 230]);

    const second = t.host.renderOnce();
    expect(t.renders[1]).toMatchObject({ w: 355, h: 230 });
    t.renders[1].resolve();
    await second;
    expect([t.canvas.width, t.canvas.height]).toEqual([355, 230]);
    expect(t.putImageData).toHaveBeenCalledTimes(1);
  });

  it("a resize in only one axis is still a resize", async () => {
    stubOffscreenCanvas();
    const t = harness(300, 200);
    const first = t.host.renderOnce();
    t.canvas.height = 260;
    t.renders[0].resolve();
    await first;
    expect([t.canvas.width, t.canvas.height]).toEqual([300, 260]);
    expect(t.putImageData).not.toHaveBeenCalled();
    expect(t.stale()).toBe(1);
  });

  it("with no scratch canvas a stale frame is dropped, never resized", async () => {
    vi.stubGlobal("OffscreenCanvas", undefined);
    const t = harness(300, 200);
    const first = t.host.renderOnce();
    t.canvas.width = 640;
    t.renders[0].resolve();
    await first;
    expect([t.canvas.width, t.canvas.height]).toEqual([640, 200]);
    expect(t.putImageData).not.toHaveBeenCalled();
    expect(t.drawImage).not.toHaveBeenCalled();
    expect(t.frameDirty()).toBe(true);
  });

  it("a frame whose canvas did not change is painted as before", async () => {
    const t = harness(300, 200);
    const first = t.host.renderOnce();
    t.renders[0].resolve();
    await first;
    expect(t.putImageData).toHaveBeenCalledTimes(1);
    expect(t.drawImage).not.toHaveBeenCalled();
    expect([t.canvas.width, t.canvas.height]).toEqual([300, 200]);
    expect(t.stale()).toBe(0);
  });

  it("an unsized canvas still takes its size from the first frame", async () => {
    // width/height 0: the host renders at clientWidth/clientHeight and the
    // blit sizes the canvas to the frame. Nothing resized it, so it paints.
    const t = harness(0, 0);
    Object.assign(t.canvas, { clientWidth: 120, clientHeight: 90 });
    const first = t.host.renderOnce();
    expect(t.renders[0]).toMatchObject({ w: 120, h: 90 });
    t.renders[0].resolve();
    await first;
    expect([t.canvas.width, t.canvas.height]).toEqual([120, 90]);
    expect(t.putImageData).toHaveBeenCalledTimes(1);
  });

  it("a drag through the real tick paints every frame and ends at the last size", async () => {
    stubOffscreenCanvas();
    const callbacks: FrameRequestCallback[] = [];
    vi.stubGlobal("requestAnimationFrame", (cb: FrameRequestCallback) => {
      callbacks.push(cb);
      return callbacks.length;
    });
    vi.stubGlobal("cancelAnimationFrame", () => {});
    const t = harness(300, 200);
    const hp = t.host as unknown as Record<string, unknown>;
    hp.ready = true;
    t.host.start();

    // One browser frame: rAF callbacks first, then layout/ResizeObserver,
    // which resizes the canvas and marks the host dirty (the caller pattern of
    // ShowcaseEngine and customer-layer). The previous frame's GPU work
    // resolves between frames.
    const browserFrame = async (resizeTo: [number, number] | null) => {
      const cb = callbacks.shift()!;
      cb(0);
      if (resizeTo) {
        t.canvas.width = resizeTo[0];
        t.canvas.height = resizeTo[1];
        t.host.markDirty();
      }
      const pending = t.renders.filter((r) => !(r as { done?: boolean }).done);
      for (const r of pending) {
        (r as { done?: boolean }).done = true;
        r.resolve();
      }
      // Let renderOnce's continuation run.
      await Promise.resolve();
      await Promise.resolve();
    };

    const paints = () => t.putImageData.mock.calls.length + t.drawImage.mock.calls.length;
    let lastPaints = 0;
    let framesWithoutPaint = 0;
    await browserFrame(null); // first render, no resize
    for (let i = 1; i <= 30; i++) {
      await browserFrame([300 + i * 10, 200 + i * 5]);
      // Every frame of the drag after the first paints something.
      if (paints() === lastPaints) framesWithoutPaint++;
      lastPaints = paints();
    }
    expect(framesWithoutPaint).toBe(0);
    expect(t.stale()).toBeGreaterThan(20);
    // The drag stops; a couple more frames settle it.
    for (let i = 0; i < 3; i++) await browserFrame(null);
    expect([t.canvas.width, t.canvas.height]).toEqual([600, 350]);
    const calls = t.putImageData.mock.calls;
    const last = calls[calls.length - 1][0] as ImageData;
    expect([last.width, last.height]).toEqual([600, 350]);
    t.host.shutdown();
  });
});
