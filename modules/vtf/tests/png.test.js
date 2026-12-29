import { test } from "node:test";
import assert from "node:assert/strict";
import { load, parseFrames, buildFrames, magickFrames, fixture } from "./texconv.js";

const { convert } = await load();

// tests/fixtures/make.sh: red, green / blue, white at alpha 128
const QUAD = [255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 128];

test("decodes a PNG into one RGBA frame", async () => {
  const image = parseFrames(convert(await fixture("quad.png"), { format: "frames" }));
  assert.equal(image.width, 2);
  assert.equal(image.height, 2);
  assert.equal(image.frames.length, 1);
  assert.deepEqual([...image.frames[0].pixels], QUAD);
});

test("encodes RGBA frames as a PNG other decoders read back exactly", () => {
  const png = convert(buildFrames({ width: 2, height: 2, frames: [{ pixels: Uint8Array.from(QUAD) }] }), { format: "png" });
  const image = magickFrames(png);
  assert.equal(image.width, 2);
  assert.equal(image.height, 2);
  assert.deepEqual([...image.frames[0].pixels], QUAD);
});
