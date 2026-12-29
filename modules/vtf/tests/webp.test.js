import { test } from "node:test";
import assert from "node:assert/strict";
import { load, parseFrames, buildFrames, magickFrames, fixture, pixel, assertNear } from "./texconv.js";

const { convert } = await load();

// tests/fixtures/make.sh: red, green / blue, white at alpha 128
const QUAD = [255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 128];

test("decodes a lossless WebP exactly", async () => {
  const image = parseFrames(convert(await fixture("quad.webp"), { format: "frames" }));
  assert.equal(image.width, 2);
  assert.equal(image.height, 2);
  assert.equal(image.frames.length, 1);
  assert.deepEqual([...image.frames[0].pixels], QUAD);
});

test("decodes an animated WebP into frames with delays and loop count", async () => {
  const R = [255, 0, 0, 255], G = [0, 255, 0, 255], B = [0, 0, 255, 255];
  const image = parseFrames(convert(await fixture("steps.webp"), { format: "frames" }));
  assert.equal(image.loops, 0);
  assert.deepEqual(image.frames.map((f) => f.delay), [100, 200, 300]);
  // ±1: frames are alpha-blended with libwebp's integer math (BlendPixelNonPremult), which turns an opaque 255 into 254
  const expected = [[R, R, R, R], [R, R, R, B], [G, R, R, B]];
  expected.forEach((grid, f) => [[0, 0], [1, 0], [0, 1], [1, 1]].forEach(([x, y], i) => assertNear(pixel(image, f, x, y), grid[i], 1, `frame ${f} (${x},${y})`)));
});

test("encodes RGBA frames as a lossless WebP other decoders read back exactly", () => {
  const webp = convert(buildFrames({ width: 2, height: 2, frames: [{ pixels: Uint8Array.from(QUAD) }] }), { format: "webp" });
  const image = magickFrames(webp);
  assert.equal(image.width, 2);
  assert.deepEqual([...image.frames[0].pixels], QUAD);
});

test("encodes RGBA frames as an animated WebP with delays, loop count and transparency", () => {
  const R = [255, 0, 0, 255], G = [0, 255, 0, 255], B = [0, 0, 255, 255], T = [0, 0, 0, 0];
  const solid = (...px) => Uint8Array.from(px.flat());
  const webp = convert(buildFrames({
    width: 2, height: 2, loops: 3,
    frames: [
      { delay: 100, pixels: solid(R, R, R, T) },
      { delay: 200, pixels: solid(G, G, G, G) },
      { delay: 300, pixels: solid(B, T, B, B) },
    ],
  }), { format: "webp" });
  const image = magickFrames(webp);
  assert.deepEqual(image.frames.map((f) => f.delay), [100, 200, 300]);
  assert.deepEqual([...image.frames[0].pixels], [...R, ...R, ...R, ...T]);
  assert.deepEqual([...image.frames[1].pixels], [...G, ...G, ...G, ...G]);
  assert.deepEqual([...image.frames[2].pixels], [...B, ...T, ...B, ...B], "a transparent pixel doesn't show the previous frame");
  const own = parseFrames(convert(webp, { format: "frames" }));
  assert.equal(own.loops, 3);
});
