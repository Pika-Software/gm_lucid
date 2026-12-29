// The exported ABI, plus the Chromium 86 feature gate.
import { test } from "node:test";
import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { readFileSync } from "node:fs";
import { fileURLToPath } from "node:url";

const WASM = fileURLToPath(new URL("../dist/crypto.wasm", import.meta.url));
const module = new WebAssembly.Module(readFileSync(WASM));

const ABI = ["memory", "prepare", "output_ptr", "output_len"];
const JOBS = [
  "argon2", "scrypt",
  "aes_gcm_encrypt", "aes_gcm_decrypt", "aes_cbc_encrypt", "aes_cbc_decrypt",
  "x25519_public", "x25519_shared", "ed25519_public", "ed25519_sign", "ed25519_verify",
  "rsa_pkcs1_sign", "rsa_pkcs1_verify", "rsa_pss_sign", "rsa_pss_verify", "rsa_oaep_encrypt", "rsa_oaep_decrypt", "rsa_keygen",
];

test("module has no imports and exposes the ABI", () => {
  assert.deepEqual(WebAssembly.Module.imports(module), []);
  const names = WebAssembly.Module.exports(module).map((e) => e.name);
  for (const name of [...ABI, ...JOBS]) assert.ok(names.includes(name), name);
});

test("prepare wipes what the last job left behind", () => {
  const api = new WebAssembly.Instance(module).exports;
  const ptr = api.prepare(32);
  new Uint8Array(api.memory.buffer, ptr, 32).fill(7);
  assert.equal(api.x25519_public(ptr), 0);
  const out = api.output_ptr();
  api.prepare(1);
  assert.ok(new Uint8Array(api.memory.buffer, out, 32).every((b) => b === 0));
  assert.equal(api.output_len(), 0);
});

test("only Chromium 86 wasm features", (t) => {
  const probe = spawnSync("wasm-tools", ["--version"]);
  if (probe.error) return t.skip("wasm-tools not installed");
  const features = ["-all", "mvp", "sign-extension", "saturating-float-to-int", "bulk-memory", "mutable-global", "multi-value", "floats"];
  const r = spawnSync("wasm-tools", ["validate", `--features=${features.join(",")}`, WASM], { encoding: "utf8" });
  assert.equal(r.status, 0, r.stderr);
});
