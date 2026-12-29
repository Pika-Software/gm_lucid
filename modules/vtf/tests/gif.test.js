import { test } from "node:test";
import assert from "node:assert/strict";
import { load, parseFrames, buildFrames, magickFrames, fixture, pixel } from "./texconv.js";

const { convert } = await load();

const R = [255, 0, 0, 255], G = [0, 255, 0, 255], B = [0, 0, 255, 255];

test("decodes an animated GIF into full composited frames with delays and loop count", async () => {
  const image = parseFrames(convert(await fixture("steps.gif"), { format: "frames" }));
  assert.equal(image.width, 2);
  assert.equal(image.height, 2);
  assert.equal(image.loops, 0);
  assert.deepEqual(image.frames.map((f) => f.delay), [100, 200, 300]);
  const grid = (f) => [pixel(image, f, 0, 0), pixel(image, f, 1, 0), pixel(image, f, 0, 1), pixel(image, f, 1, 1)];
  assert.deepEqual(grid(0), [R, R, R, R]);
  assert.deepEqual(grid(1), [R, R, R, B]);
  assert.deepEqual(grid(2), [G, R, R, B]);
});

test("encodes RGBA frames as a looping animated GIF with delays and transparency", () => {
  const T = [0, 0, 0, 0];
  const solid = (...px) => Uint8Array.from(px.flat());
  const gif = convert(buildFrames({
    width: 2, height: 2, loops: 0,
    frames: [
      { delay: 100, pixels: solid(R, R, R, T) },
      { delay: 200, pixels: solid(G, G, G, G) },
      { delay: 300, pixels: solid(B, B, B, B) },
    ],
  }), { format: "gif" });
  const image = magickFrames(gif);
  assert.deepEqual(image.frames.map((f) => f.delay), [100, 200, 300]);
  assert.deepEqual([...image.frames[0].pixels.subarray(0, 12)], [...R, ...R, ...R]);
  assert.equal(image.frames[0].pixels[15], 0, "transparent pixel keeps alpha 0");
  assert.deepEqual(pixel(image, 1, 1, 1), G);
  assert.deepEqual(pixel(image, 2, 0, 1), B);
});
