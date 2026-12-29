// The native compiler and the WebAssembly module have to make the same bytes.
// Usage: node test/native.mjs <shader_test> <module.wasm> [directories with .hlsl files]
import fs from "node:fs";
import path from "node:path";
import { spawn } from "node:child_process";
import { WASI } from "node:wasi";

const here = new URL(".", import.meta.url).pathname;
const [native, wasm, ...extra] = process.argv.slice(2);
if (!wasm) {
  console.error("usage: native.mjs <shader_test> <module.wasm> [directories]");
  process.exit(2);
}

const module = await WebAssembly.compile(fs.readFileSync(wasm));
let e;
async function start() {
  const wasi = new WASI({ version: "preview1" });
  const instance = await WebAssembly.instantiate(module, {
    ...wasi.getImportObject(),
    env: { emscripten_notify_memory_growth() {} },
  });
  wasi.initialize(instance);
  e = instance.exports;
}
await start();

const u32 = (value) => {
  const b = Buffer.alloc(4);
  b.writeUInt32LE(value);
  return b;
};
const request = (target, profile, files, source) =>
  Buffer.concat([
    u32(target),
    Buffer.from(`${profile}\0main\0PIXELSHADER=1\nVERTEXSHADER\0`),
    u32(files.length),
    ...files.flatMap(([name, data]) => [Buffer.from(name + "\0"), u32(data.length), data]),
    u32(source.length),
    source,
  ]);

function inWasm(data) {
  const start = performance.now();
  const p = e.vkw_alloc(data.length);
  new Uint8Array(e.memory.buffer).set(data, p);
  const status = e.vkw_job(p, data.length);
  e.vkw_free(p);
  const read = (at, size) => Buffer.from(new Uint8Array(e.memory.buffer, at, size));
  return {
    failed: status < 0,
    output: status < 0 ? Buffer.alloc(0) : read(e.vkw_out(), e.vkw_out_size()),
    messages: read(e.vkw_msgs(), e.vkw_msgs_size()).toString("latin1"),
    ms: performance.now() - start,
  };
}

const child = spawn(native, ["--serve"], { stdio: ["pipe", "pipe", "inherit"] });
const stream = child.stdout[Symbol.asyncIterator]();
let pending = Buffer.alloc(0);
async function take(size) {
  while (pending.length < size) {
    const { value, done } = await stream.next();
    if (done) throw new Error("the native compiler has died");
    pending = Buffer.concat([pending, value]);
  }
  const out = pending.subarray(0, size);
  pending = pending.subarray(size);
  return out;
}
const number = async () => (await take(4)).readUInt32LE();
async function inNative(data) {
  child.stdin.write(Buffer.concat([u32(data.length), data]));
  const failed = (await number()) !== 0;
  const ms = (await number()) / 1000;
  const output = await take(await number());
  const messages = (await take(await number())).toString("latin1");
  return { failed, output, messages, ms };
}

let trapped = 0;
let same = 0, failed = 0, different = 0, native_ms = 0, wasm_ms = 0;
for (const dir of [path.join(here, "fixtures"), path.join(here, "d3d9-validate/shaders"), ...extra]) {
  const names = fs.readdirSync(dir);
  const files = names
    .filter((name) => /\.(h|fxc|hlsli)$/.test(name))
    // vkd3d rejects this cast of Valve's headers
    .map((name) => [name, Buffer.from(fs.readFileSync(path.join(dir, name), "latin1").replace(/\(\s*const\s+(float\w*)\s*\)/g, "( $1 )"), "latin1")]);
  for (const name of names.filter((name) => name.endsWith(".hlsl"))) {
    const source = fs.readFileSync(path.join(dir, name));
    for (const profile of /vs/.test(name) ? ["vs_3_0", "vs_2_0"] : ["ps_3_0", "ps_2_b", "ps_2_0"]) {
      for (const target of [0, 1]) {
        const data = request(target, profile, files, source);
        const a = await inNative(data);
        // the native build has a time limit
        if (/takes too long/.test(a.messages)) {
          console.log(`${name} ${profile} ${target}: stopped natively`);
          continue;
        }
        let b;
        try {
          b = inWasm(data);
        } catch (error) {
          // an internal error of vkd3d, natively it is a normal error
          await start();
          if (a.failed && /internal|too|memory/.test(a.messages)) {
            ++trapped;
          } else {
            ++different;
            console.log(`${name} ${profile} ${target}: only WebAssembly traps: ${error}`);
          }
          continue;
        }
        if (a.failed !== b.failed || !a.output.equals(b.output) || a.messages !== b.messages) {
          ++different;
          console.log(`${name} ${profile} ${target}: different ( ${a.output.length} and ${b.output.length} bytes )\n${a.messages.slice(0, 300)}\n---\n${b.messages.slice(0, 300)}`);
        } else if (a.failed) {
          ++failed;
        } else {
          ++same;
          native_ms += a.ms;
          wasm_ms += b.ms;
        }
      }
    }
  }
}
child.stdin.end();
console.log(`${same} equal, ${failed} equal errors, ${trapped} internal errors, ${different} different`);
console.log(`native ${(native_ms / same).toFixed(2)} ms, WebAssembly in Node ${(wasm_ms / same).toFixed(2)} ms per shader`);
process.exit(different === 0 && same > 0 ? 0 : 1);
