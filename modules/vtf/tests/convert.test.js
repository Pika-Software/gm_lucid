// Format-to-format conversions, the way games use the converter.
import { test } from "node:test";
import assert from "node:assert/strict";
import { load, parseFrames, magickFrames, fixture, pixel, assertNear } from "./texconv.js";

const { convert } = await load();
const QUAD_PNG = await fixture("quad.png");

test("an animated GIF survives GIF -> BGRA8888 VTF -> GIF, VTF frames get the requested delay", async () => {
  const vtf = convert(await fixture("steps.gif"), { format: "vtf", pixel_format: "BGRA8888" });
  assert.equal(parseFrames(convert(vtf, { format: "frames" })).frames.length, 3);

  const gif = magickFrames(convert(vtf, { format: "gif", delay: 50 }));
  assert.deepEqual(gif.frames.map((f) => f.delay), [50, 50, 50]);
  assertNear(pixel(gif, 2, 0, 0), [0, 255, 0, 255], 8, "frame 2 green corner");
  assertNear(pixel(gif, 2, 1, 1), [0, 0, 255, 255], 8, "frame 2 blue corner");
});

test("reports unknown input as an error instead of trapping", () => {
  assert.throws(() => convert(Uint8Array.from([1, 2, 3, 4]), { format: "png" }), /unknown image format/);
});

test("rejects images whose header claims more pixels than the limit, without trapping", () => {
  // GIF89a, logical screen 65535x65535, no color table, then one 1x1 image and the trailer
  const gif = Uint8Array.from([
    ...new TextEncoder().encode("GIF89a"), 0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00,
    0x2c, 0, 0, 0, 0, 1, 0, 1, 0, 0x80, 0, 0, 0, 255, 255, 255, 0x02, 0x02, 0x44, 0x01, 0x00, 0x3b,
  ]);
  assert.throws(() => convert(gif, { format: "png" }), /too large/);
  assert.deepEqual([...parseFrames(convert(Uint8Array.from(QUAD_PNG), { format: "frames" })).frames[0].pixels].length, 16, "module still usable");
});
