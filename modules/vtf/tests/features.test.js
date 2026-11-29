// Feature-set gate: dist/texconv.wasm must load in GMod's CEF (Chromium 86).
import { test } from "node:test";
import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { fileURLToPath } from "node:url";

const WASM = fileURLToPath(new URL("../dist/texconv.wasm", import.meta.url));

// What Chromium 86 ships: MVP plus these post-MVP proposals. No SIMD (91), reference types (96), exceptions (95), tail calls, GC, memory64.
const CHROMIUM_86 = ["-all", "mvp", "sign-extension", "saturating-float-to-int", "bulk-memory", "mutable-global", "multi-value", "floats"];

test("texconv.wasm validates with only the Chromium 86 feature set", () => {
  const result = spawnSync("wasm-tools", ["validate", `--features=${CHROMIUM_86.join(",")}`, WASM], { encoding: "utf8" });
  assert.equal(result.status, 0, result.stderr);
});
