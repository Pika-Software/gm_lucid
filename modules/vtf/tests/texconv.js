// Test-side client of texconv.wasm through glue/texconv.js, exactly what the dreamwork worklet runs in the page.
import { readFile } from "node:fs/promises";

const WASM = new URL("../dist/texconv.wasm", import.meta.url);
const encoder = new TextEncoder();
const decoder = new TextDecoder();

const GLUE = new URL("../glue/texconv.js", import.meta.url);

export async function load() {
  const { instance } = await WebAssembly.instantiate(await readFile(WASM), {});
  // the same glue the dreamwork worklet evaluates in the page
  const glue = new Function("exports", "return " + (await readFile(GLUE, "utf8")))(instance.exports);

  /** Converts `input` (any supported container) to `options.format`, throws the module's error message. */
  function convert(input, options) {
    const result = glue(Buffer.from(input).toString("base64"), JSON.stringify(options));
    if (!result.ok) throw new Error(result.error);
    return new Uint8Array(Buffer.from(result.data, "base64"));
  }

  return { convert, exports: instance.exports };
}

/** Reads the "frames" container: "TCFR", u32 width, height, frame count, loop count, then per frame u32 delay ms + RGBA8 pixels. */
export function parseFrames(bytes) {
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const magic = decoder.decode(bytes.subarray(0, 4));
  if (magic !== "TCFR") throw new Error(`not a frames container: ${magic}`);
  const width = view.getUint32(4, true), height = view.getUint32(8, true);
  const count = view.getUint32(12, true), loops = view.getUint32(16, true);
  const size = width * height * 4;
  const frames = [];
  for (let i = 0, o = 20; i < count; i++, o += 4 + size) {
    frames.push({ delay: view.getUint32(o, true), pixels: bytes.slice(o + 4, o + 4 + size) });
  }
  return { width, height, loops, frames };
}

export function buildFrames({ width, height, loops = 0, frames }) {
  const size = width * height * 4;
  const out = new Uint8Array(20 + frames.length * (4 + size));
  const view = new DataView(out.buffer);
  out.set(encoder.encode("TCFR"), 0);
  view.setUint32(4, width, true); view.setUint32(8, height, true);
  view.setUint32(12, frames.length, true); view.setUint32(16, loops, true);
  frames.forEach((f, i) => {
    const o = 20 + i * (4 + size);
    view.setUint32(o, f.delay ?? 0, true);
    out.set(f.pixels, o + 4);
  });
  return out;
}

export const fixture = async (name) => new Uint8Array(await readFile(new URL(`fixtures/${name}`, import.meta.url)));

import { spawnSync } from "node:child_process";

/** Independent oracle: ImageMagick decodes `bytes` into RGBA8 pixels per frame (`-coalesce` for animations). */
export function magickFrames(bytes) {
  const info = spawnSync("magick", ["-", "-coalesce", "-format", "%w %h\\n", "info:"], { input: bytes, encoding: "utf8" });
  if (info.status !== 0) throw new Error(`magick: ${info.stderr}`);
  const lines = info.stdout.trim().split("\n").map((l) => l.split(" ").map(Number));
  // "Delay: 10x100" = 10 ticks at 100 ticks per second (GIF), WebP uses 1000
  const verbose = spawnSync("magick", ["-", "-verbose", "info:"], { input: bytes, encoding: "utf8", maxBuffer: 1 << 30 });
  const delays = [...verbose.stdout.matchAll(/Delay: (\d+)x(\d+)/g)].map(([, t, tps]) => Math.round((Number(t) * 1000) / Number(tps)));
  const raw = spawnSync("magick", ["-", "-coalesce", "-depth", "8", "rgba:-"], { input: bytes, maxBuffer: 1 << 30 });
  if (raw.status !== 0) throw new Error(`magick: ${raw.stderr}`);
  const [width, height] = lines[0];
  const size = width * height * 4;
  return {
    width, height,
    frames: lines.map((_, i) => ({ delay: delays[i] ?? 0, pixels: new Uint8Array(raw.stdout.subarray(i * size, (i + 1) * size)) })),
  };
}

/** RGBA of pixel (x, y) of a frame. */
export const pixel = (image, frame, x, y) => [...image.frames[frame].pixels.subarray((y * image.width + x) * 4, (y * image.width + x) * 4 + 4)];

/** Each channel within `tolerance` of the expected one. */
export function assertNear(actual, expected, tolerance, message) {
  if (!actual.every((v, i) => Math.abs(v - expected[i]) <= tolerance)) {
    throw new Error(`${message}: [${actual}] not within ${tolerance} of [${expected}]`);
  }
}
