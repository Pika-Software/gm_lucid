// The exported functions and the Chromium 86 feature gate. What the light has to be is in tests/light_test.cpp.
import { test } from "node:test";
import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { readFileSync } from "node:fs";
import { fileURLToPath } from "node:url";

const WASM = fileURLToPath(new URL("../dist/lightcompiler.wasm", import.meta.url));
const module = new WebAssembly.Module(readFileSync(WASM));

function open() {
  const api = new WebAssembly.Instance(module).exports;
  const call = (name, input) => {
    const pointer = api.lc_alloc(input.length);
    new Uint8Array(api.memory.buffer).set(input, pointer);
    const status = api[name](pointer, input.length);
    api.lc_free(pointer);
    return status;
  };
  return {
    change: (input) => call("lc_change", input),
    bake: (places) => {
      const status = call("lc_bake", join(integers(0, 1), bytes(places)));
      return status === 0 ? new Float32Array(api.memory.buffer.slice(api.lc_output_ptr(), api.lc_output_ptr() + api.lc_output_len())) : null;
    },
  };
}

const bytes = (list) => new Uint8Array(new Float32Array(list).buffer);
const join = (...parts) => Buffer.concat(parts.map((part) => Buffer.from(part.buffer, part.byteOffset, part.byteLength)));
const integers = (...list) => new Uint8Array(new Uint32Array(list).buffer);

const wall = [50, -100, 20, 50, 100, 20, 50, 100, 80, 50, -100, 20, 50, 100, 80, 50, -100, 80];
const lamp = join(integers(2, 1), integers(0), bytes([0, 0, 100, 0, 0, 0, 1e4, 1e4, 5e3, 0, 0, 1, 0, 0, 0, 0]), integers(0));

test("module has no imports", () => assert.deepEqual(WebAssembly.Module.imports(module), []));

test("only Chromium 86 wasm features", (t) => {
  const probe = spawnSync("wasm-tools", ["--version"]);
  if (probe.error) return t.skip("wasm-tools not installed");
  const features = ["-all", "mvp", "sign-extension", "saturating-float-to-int", "bulk-memory", "mutable-global", "multi-value", "floats"];
  const r = spawnSync("wasm-tools", ["validate", `--features=${features.join(",")}`, WASM], { encoding: "utf8" });
  assert.equal(r.status, 0, r.stderr);
});

test("a lamp and a wall that is put there and taken away", () => {
  const scene = open();
  assert.equal(scene.change(lamp), 0);
  const places = [0, 0, 0, 0, 0, 1, 100, 0, 0, 0, 0, 1];
  let light = scene.bake(places);
  assert.ok(Math.abs(light[0] - 1) < 0.002 && Math.abs(light[2] - 0.5) < 0.001 && light[3] > 0.3);
  assert.equal(scene.change(join(integers(1, 4, 2, 0), bytes(wall), bytes([0, 0, 0, 0, 0, 0]))), 0);
  light = scene.bake(places);
  assert.ok(light[0] > 0.99 && light[3] === 0);
  assert.equal(scene.change(integers(1, 4, 0, 0)), 0);
  assert.ok(scene.bake(places)[3] > 0.3);
});

test("broken input is refused and changes nothing", () => {
  const scene = open();
  assert.equal(scene.change(lamp), 0);
  assert.equal(scene.change(lamp.subarray(0, 30)), 1);
  assert.equal(scene.change(integers(1, 1, 0xffffffff, 0xffffffff)), 1);
  assert.equal(scene.bake([NaN, 0, 0, 0, 0, 1]), null);
  assert.ok(scene.bake([0, 0, 0, 0, 0, 1])[0] > 0.99);
});
