import { test } from "node:test";
import assert from "node:assert/strict";
import { load, parseFrames, buildFrames, fixture, pixel, assertNear } from "./texconv.js";

const { convert } = await load();

// tests/fixtures/make_vtf.py (written from the VTF spec): red, green / blue, white at alpha 128
const QUAD = [255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 128];

test("decodes an RGBA8888 VTF 7.2", async () => {
  const image = parseFrames(convert(await fixture("quad_rgba8888.vtf"), { format: "frames" }));
  assert.equal(image.width, 2);
  assert.equal(image.height, 2);
  assert.equal(image.frames.length, 1);
  assert.deepEqual([...image.frames[0].pixels], QUAD);
});

test("decodes a BGRA8888 VTF into RGBA", async () => {
  const image = parseFrames(convert(await fixture("quad_bgra8888.vtf"), { format: "frames" }));
  assert.deepEqual([...image.frames[0].pixels], QUAD);
});

test("decodes a VTF 7.4 through its resource dictionary", async () => {
  const image = parseFrames(convert(await fixture("quad_v74.vtf"), { format: "frames" }));
  assert.deepEqual([...image.frames[0].pixels], QUAD);
});

test("decodes every frame of an animated VTF", async () => {
  const image = parseFrames(convert(await fixture("anim_rgba8888.vtf"), { format: "frames" }));
  assert.deepEqual(image.frames.map((f) => [...f.pixels.subarray(0, 4)]), [[255, 0, 0, 255], [0, 255, 0, 255], [0, 0, 255, 255]]);
});

test("decodes the largest mipmap of a mipmapped VTF", async () => {
  const image = parseFrames(convert(await fixture("mips_rgba8888.vtf"), { format: "frames" }));
  assert.equal(image.width, 4);
  assert.deepEqual([...image.frames[0].pixels], Array(16).fill([255, 0, 0, 255]).flat(), "only the red 4x4 level");
});

const rows = (image) => [0, 1, 2, 3].map((y) => pixel(image, 0, 0, y));

test("decodes a DXT1 VTF", async () => {
  const image = parseFrames(convert(await fixture("rows_dxt1.vtf"), { format: "frames" }));
  const expected = [[255, 0, 0, 255], [0, 0, 255, 255], [170, 0, 85, 255], [85, 0, 170, 255]]; // make_vtf.py docstring
  rows(image).forEach((actual, y) => assertNear(actual, expected[y], 1, `row ${y}`));
});

test("decodes a DXT5 VTF with interpolated alpha", async () => {
  const image = parseFrames(convert(await fixture("rows_dxt5.vtf"), { format: "frames" }));
  const expected = [[255, 0, 0, 255], [0, 0, 255, 0], [170, 0, 85, 218], [85, 0, 170, 36]]; // make_vtf.py docstring
  rows(image).forEach((actual, y) => assertNear(actual, expected[y], 1, `row ${y}`));
});

for (const [name, alpha] of [["abgr8888", 128], ["argb8888", 128], ["rgb888", 255], ["bgr888", 255], ["bgrx8888", 255]]) {
  test(`decodes a ${name.toUpperCase()} VTF into RGBA`, async () => {
    const image = parseFrames(convert(await fixture(`quad_${name}.vtf`), { format: "frames" }));
    assert.deepEqual([...image.frames[0].pixels], [...QUAD.slice(0, 15), alpha]);
  });
}

test("decodes a VTF 7.1 (no depth field)", async () => {
  const image = parseFrames(convert(await fixture("quad_v71.vtf"), { format: "frames" }));
  assert.deepEqual([...image.frames[0].pixels], QUAD);
});

/** Header fields at their VTF 7.2 offsets (developer.valvesoftware.com/wiki/VTF). */
function header(vtf) {
  const v = new DataView(vtf.buffer, vtf.byteOffset, vtf.byteLength);
  return {
    signature: new TextDecoder().decode(vtf.subarray(0, 4)),
    version: [v.getUint32(4, true), v.getUint32(8, true)],
    headerSize: v.getUint32(12, true),
    width: v.getUint16(16, true), height: v.getUint16(18, true),
    flags: v.getUint32(20, true),
    frames: v.getUint16(24, true),
    format: v.getUint32(52, true),
    mipmaps: v.getUint8(56),
  };
}

test("encodes RGBA frames as an RGBA8888 VTF 7.2", () => {
  const vtf = convert(buildFrames({ width: 2, height: 2, frames: [{ pixels: Uint8Array.from(QUAD) }] }), { format: "vtf", pixel_format: "RGBA8888", mipmaps: false });
  const h = header(vtf);
  assert.equal(h.signature, "VTF\0");
  assert.deepEqual(h.version, [7, 2]);
  assert.equal(h.headerSize, 80);
  assert.deepEqual([h.width, h.height, h.frames, h.format, h.mipmaps], [2, 2, 1, 0, 1]);
  assert.deepEqual([...vtf.subarray(80)], QUAD, "no thumbnail, pixels right after the header");
  assert.deepEqual([...parseFrames(convert(vtf, { format: "frames" })).frames[0].pixels], QUAD);
});

/** 8x8, one 4x4 block per quadrant: red, green / blue, `last`. */
function quadrants(last) {
  const colors = [[255, 0, 0, 255], [0, 255, 0, 255], [0, 0, 255, 255], last];
  const pixels = new Uint8Array(8 * 8 * 4);
  for (let y = 0; y < 8; y++) for (let x = 0; x < 8; x++) pixels.set(colors[(y >> 2) * 2 + (x >> 2)], (y * 8 + x) * 4);
  return { colors, frames: buildFrames({ width: 8, height: 8, frames: [{ pixels }] }) };
}

for (const [pixelFormat, id, blockSize, last] of [["DXT1", 13, 8, [255, 255, 255, 255]], ["DXT5", 15, 16, [255, 255, 255, 0]]]) {
  test(`encodes RGBA frames as a ${pixelFormat} VTF`, () => {
    const { colors, frames } = quadrants(last);
    const vtf = convert(frames, { format: "vtf", pixel_format: pixelFormat, mipmaps: false });
    const h = header(vtf);
    assert.equal(h.format, id);
    assert.equal(vtf.length - 80, 4 * blockSize, "four blocks after the header");
    const image = parseFrames(convert(vtf, { format: "frames" }));
    [[1, 1], [5, 1], [1, 5], [5, 5]].forEach(([x, y], i) => assertNear(pixel(image, 0, x, y), colors[i], 8, `quadrant ${i}`));
  });
}

test("writes a full mipmap chain, smallest first, box-filtered", () => {
  const pixels = new Uint8Array(4 * 4 * 4);
  for (let i = 0; i < 16; i++) pixels.set((i % 4) < 2 ? [255, 0, 0, 255] : [0, 0, 255, 255], i * 4);
  const vtf = convert(buildFrames({ width: 4, height: 4, frames: [{ pixels }] }), { format: "vtf", pixel_format: "RGBA8888", mipmaps: true });
  const h = header(vtf);
  assert.equal(h.mipmaps, 3);
  assert.equal(h.flags & 0x100, 0, "no NOMIP flag");
  assert.equal(vtf.length, 80 + 4 + 16 + 64);
  assertNear([...vtf.subarray(80, 84)], [128, 0, 128, 255], 1, "1x1 level");
  assert.deepEqual([...vtf.subarray(84, 100)], [255, 0, 0, 255, 0, 0, 255, 255, 255, 0, 0, 255, 0, 0, 255, 255], "2x2 level");
  assert.deepEqual([...vtf.subarray(100)], [...pixels], "4x4 level last");
});

test("clamp sets CLAMPS|CLAMPT, point_sample sets POINTSAMPLE", () => {
  const pixels = Uint8Array.from([255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 128]);
  const base = { format: "vtf", pixel_format: "RGBA8888", mipmaps: false };
  const plain = header(convert(buildFrames({ width: 2, height: 2, frames: [{ pixels }] }), base));
  assert.equal(plain.flags & 0x300, 0x300, "NOMIP|NOLOD when no mipmaps");
  assert.equal(plain.flags & 0xd, 0, "no clamp/point by default");

  const clamped = header(convert(buildFrames({ width: 2, height: 2, frames: [{ pixels }] }), { ...base, clamp: true }));
  assert.equal(clamped.flags & 0xc, 0xc, "CLAMPS|CLAMPT");

  const point = header(convert(buildFrames({ width: 2, height: 2, frames: [{ pixels }] }), { ...base, point_sample: true }));
  assert.equal(point.flags & 0x1, 0x1, "POINTSAMPLE");

  const both = header(convert(buildFrames({ width: 2, height: 2, frames: [{ pixels }] }), { ...base, clamp: true, point_sample: true }));
  assert.equal(both.flags & 0x30d, 0x30d, "NOMIP|NOLOD|CLAMPS|CLAMPT|POINTSAMPLE");
});

// Bit values from the Source SDK 2013 public/vtf/vtf.h CompiledVtfFlags enum
const ENGINE_FLAGS = {
  pointsample: 0x1, trilinear: 0x2, clamps: 0x4, clampt: 0x8, anisotropic: 0x10, hint_dxt5: 0x20, srgb: 0x40,
  normal: 0x80, nomip: 0x100, nolod: 0x200, all_mips: 0x400, procedural: 0x800, onebitalpha: 0x1000,
  eightbitalpha: 0x2000, envmap: 0x4000, rendertarget: 0x8000, depthrendertarget: 0x10000, nodebugoverride: 0x20000,
  singlecopy: 0x40000, staging_memory: 0x80000, immediate_cleanup: 0x100000, ignore_picmip: 0x200000,
  nodepthbuffer: 0x800000, clampu: 0x2000000, vertextexture: 0x4000000, ssbump: 0x8000000, border: 0x20000000,
};

test("flags option sets every engine flag by name", () => {
  const frames = buildFrames({ width: 2, height: 2, frames: [{ pixels: new Uint8Array(16).fill(255) }] });
  for (const [name, bit] of Object.entries(ENGINE_FLAGS)) {
    const h = header(convert(frames, { format: "vtf", pixel_format: "RGBA8888", mipmaps: true, flags: [name] }));
    assert.equal(h.flags, bit, name);
  }
});

test("flags option takes TEXTUREFLAGS_ names in any case, or a raw bit mask", () => {
  const frames = buildFrames({ width: 2, height: 2, frames: [{ pixels: new Uint8Array(16).fill(255) }] });
  const base = { format: "vtf", pixel_format: "RGBA8888", mipmaps: true };
  assert.equal(header(convert(frames, { ...base, flags: ["TEXTUREFLAGS_SSBUMP", "Trilinear"] })).flags, 0x8000002);
  assert.equal(header(convert(frames, { ...base, flags: 0x2000010 })).flags, 0x2000010);
  assert.equal(header(convert(frames, { ...base, flags: ["anisotropic"], clamp: true })).flags, 0x1c, "ORed with clamp");
});

test("flags option rejects unknown names", () => {
  const frames = buildFrames({ width: 2, height: 2, frames: [{ pixels: new Uint8Array(16).fill(255) }] });
  assert.throws(() => convert(frames, { format: "vtf", flags: ["clampz"] }), /unknown VTF flag 'clampz'/);
});

// Two colours on a line are exactly representable in BC1/BC3; red + blue is the case a (1,1,1)-seeded PCA misses
for (const pixelFormat of ["DXT1", "DXT5"]) {
  test(`${pixelFormat} keeps both colours of a two-colour block (8 red, 8 blue)`, () => {
    const R = [255, 0, 0, 255], B = [0, 0, 255, 255];
    const pixels = new Uint8Array(64);
    for (let i = 0; i < 16; i++) pixels.set(i < 8 ? R : B, i * 4);
    const vtf = convert(buildFrames({ width: 4, height: 4, frames: [{ pixels }] }), { format: "vtf", pixel_format: pixelFormat, mipmaps: false });
    const image = parseFrames(convert(vtf, { format: "frames" }));
    assertNear(pixel(image, 0, 0, 0), R, 4, "red half");
    assertNear(pixel(image, 0, 3, 3), B, 4, "blue half");
  });
}

test("DXT5 keeps a lone outlier pixel and a gradient of alpha", () => {
  const pixels = new Uint8Array(64);
  for (let i = 0; i < 16; i++) pixels.set(i === 15 ? [0, 0, 255, 255] : [255, 0, 0, i * 17], i * 4);
  const vtf = convert(buildFrames({ width: 4, height: 4, frames: [{ pixels }] }), { format: "vtf", pixel_format: "DXT5", mipmaps: false });
  const image = parseFrames(convert(vtf, { format: "frames" }));
  assertNear(pixel(image, 0, 3, 3), [0, 0, 255, 255], 4, "outlier");
  for (let i = 0; i < 15; i++) assert.ok(Math.abs(image.frames[0].pixels[i * 4 + 3] - i * 17) <= 18, `alpha ${i}`);
});
