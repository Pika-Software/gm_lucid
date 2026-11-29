import { test } from "node:test";
import assert from "node:assert/strict";
import { load, parseFrames, buildFrames, magickFrames, fixture, pixel, assertNear } from "./texconv.js";

const { convert } = await load();

test("decodes a JPEG into one opaque RGBA frame", async () => {
  const image = parseFrames(convert(await fixture("halves.jpg"), { format: "frames" }));
  assert.equal(image.width, 16);
  assert.equal(image.height, 8);
  assert.equal(image.frames.length, 1);
  assertNear(pixel(image, 0, 3, 4), [255, 0, 0, 255], 8, "left block");
  assertNear(pixel(image, 0, 12, 4), [0, 0, 255, 255], 8, "right block");
});

test("encodes RGBA frames as a JPEG at the requested quality", () => {
  const pixels = new Uint8Array(16 * 8 * 4);
  for (let y = 0; y < 8; y++) for (let x = 0; x < 16; x++) pixels.set(x < 8 ? [255, 0, 0, 255] : [0, 0, 255, 255], (y * 16 + x) * 4);
  const jpeg = convert(buildFrames({ width: 16, height: 8, frames: [{ pixels }] }), { format: "jpeg", quality: 95 });
  const image = magickFrames(jpeg);
  assert.equal(image.width, 16);
  assert.equal(image.height, 8);
  assertNear(pixel(image, 0, 3, 4), [255, 0, 0, 255], 8, "left block");
  assertNear(pixel(image, 0, 12, 4), [0, 0, 255, 255], 8, "right block");
});
