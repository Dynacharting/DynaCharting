// ENC-1814: an in-flight frame must never undo a canvas resize.
//
// core.render() is async. If the caller resizes the canvas while a frame is in
// flight, that frame's framebuffer is the OLD size, and blitFramebuffer used to
// set canvas.width/height back to it — so the chart sat at the wrong size until
// the box changed again (found by ENC-1809 on a drag-resize). The host now
// discards a frame whose canvas changed size under it and redraws at the size
// the canvas has at present time.
//
// The fake core renders at exactly the (w, h) it is asked for, as the real one
// does, and lets the test decide when each render resolves — so "mid-frame" is
// a fact of the test, not a timing.

import { describe, it, expect, vi, beforeAll } from "vitest";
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
  const canvas = { width: initialW, height: initialH } as HTMLCanvasElement;

  const host = new EngineHost();
  const h = host as unknown as Record<string, unknown>;
  h.core = fakeCore;
  h.ctx2d = { putImageData } as unknown as CanvasRenderingContext2D;
  h.canvas = canvas;

  return {
    host,
    canvas,
    renders,
    putImageData,
    frameDirty: () => h.frameDirty as boolean,
    discarded: () => h.staleFramesDiscarded as number,
  };
}

describe("EngineHost: an in-flight frame does not undo a resize (ENC-1814)", () => {
  it("a resize mid-frame ends at the latest requested size", async () => {
    const t = harness(300, 200);
    const first = t.host.renderOnce();
    expect(t.renders).toHaveLength(1);
    expect(t.renders[0]).toMatchObject({ w: 300, h: 200 });

    // The caller resizes the canvas while that frame is in flight.
    t.canvas.width = 640;
    t.canvas.height = 480;

    t.renders[0].resolve();
    await first;

    // The stale 300x200 frame did not set the canvas back.
    expect(t.canvas.width).toBe(640);
    expect(t.canvas.height).toBe(480);
    expect(t.putImageData).not.toHaveBeenCalled();
    expect(t.discarded()).toBe(1);
    // ...and the host still owes a frame, so the next tick redraws.
    expect(t.frameDirty()).toBe(true);

    // The redraw renders at the canvas's present size and paints it.
    const second = t.host.renderOnce();
    expect(t.renders[1]).toMatchObject({ w: 640, h: 480 });
    t.renders[1].resolve();
    await second;
    expect(t.canvas.width).toBe(640);
    expect(t.canvas.height).toBe(480);
    expect(t.putImageData).toHaveBeenCalledTimes(1);
    const img = t.putImageData.mock.calls[0][0] as ImageData;
    expect([img.width, img.height]).toEqual([640, 480]);
  });

  it("several resizes in one frame end at the last one (a drag)", async () => {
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
    const t = harness(300, 200);
    const first = t.host.renderOnce();
    t.canvas.height = 260;
    t.renders[0].resolve();
    await first;
    expect([t.canvas.width, t.canvas.height]).toEqual([300, 260]);
    expect(t.putImageData).not.toHaveBeenCalled();
  });

  it("a frame whose canvas did not change is painted as before", async () => {
    const t = harness(300, 200);
    const first = t.host.renderOnce();
    t.renders[0].resolve();
    await first;
    expect(t.putImageData).toHaveBeenCalledTimes(1);
    expect([t.canvas.width, t.canvas.height]).toEqual([300, 200]);
    expect(t.discarded()).toBe(0);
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
});
