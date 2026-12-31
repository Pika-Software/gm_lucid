// The ABI of dist/audio.wasm like the worklet of Dreamwork uses it. The code itself is tested by tests/audio_test.cpp.
import { test } from "node:test";
import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { readFile } from "node:fs/promises";
import { fileURLToPath } from "node:url";

const WASM = fileURLToPath(new URL("../dist/audio.wasm", import.meta.url));
const SOUNDS = new URL("../../../tests/sounds/", import.meta.url);
const module = await WebAssembly.compile(await readFile(WASM));
const CODECS = ["flac", "vorbis", "opus"];
const SAMPLES = ["uint8", "int16", "int24", "int32", "float32"];

function load() {
  const x = new WebAssembly.Instance(module, {}).exports;
  const run = (data, call) => {
    const pointer = x.audio_alloc(data.length) >>> 0;
    new Uint8Array(x.memory.buffer).set(data, pointer);
    const status = call(pointer);
    x.audio_free(pointer);
    const output = Buffer.from(new Uint8Array(x.memory.buffer, x.audio_output_ptr() >>> 0, x.audio_output_len() >>> 0));
    const result = { output, rate: x.audio_rate(), channels: x.audio_channels() };
    x.audio_output_free();
    if (status !== 0) throw new Error(output.toString());
    return result;
  };
  return {
    memory: x.memory,
    decode: (data, limit = 1 << 28) => run(data, (pointer) => x.audio_decode(pointer, data.length, limit)),
    encode: (data, { codec, samples = "int16", rate = 48000, channels = 1, quality = 5 }) =>
      run(data, (pointer) => x.audio_encode(pointer, data.length, CODECS.indexOf(codec), SAMPLES.indexOf(samples), rate, channels, quality)).output,
  };
}

function tone(rate, channels, frames) {
  const out = new Int16Array(frames * channels);
  for (let i = 0; i < frames; i++) for (let c = 0; c < channels; c++) out[i * channels + c] = Math.round(16000 * Math.sin((2 * Math.PI * (c === 0 ? 440 : 660) * i) / rate));
  return Buffer.from(out.buffer);
}

/** In dB, without the edges. */
function quality(output, rate, channels) {
  const samples = new Int16Array(output.buffer.slice(output.byteOffset, output.byteOffset + output.length));
  let signal = 0, noise = 0;
  for (let i = 1000; i + 1000 < samples.length / channels; i++) {
    for (let c = 0; c < channels; c++) {
      const expected = 16000 * Math.sin((2 * Math.PI * (c === 0 ? 440 : 660) * i) / rate);
      signal += expected ** 2;
      noise += (samples[i * channels + c] - expected) ** 2;
    }
  }
  return 10 * Math.log10(signal / noise);
}

test("module has no imports", () => assert.deepEqual(WebAssembly.Module.imports(module), []));

test("validates with only the Chromium 86 feature set", () => {
  const features = "-all,mvp,sign-extension,saturating-float-to-int,bulk-memory,mutable-global,multi-value,floats";
  const result = spawnSync("wasm-tools", ["validate", `--features=${features}`, WASM], { encoding: "utf8" });
  assert.equal(result.status, 0, result.stderr);
});

test("decodes every format", async () => {
  const { decode } = load();
  const expected = {
    "adpcm.wav": [22050, 2], "flac.ogg": [48000, 1], "float.wav": null, "mono.mp3": [48000, 1], "opus.ogg": [48000, 1],
    "pcm.aiff": [48000, 1], "pcm.wav": [22050, 1], "stereo.flac": [48000, 2], "vorbis.ogg": [48000, 2],
  };
  for (const [name, format] of Object.entries(expected)) {
    const { output, rate, channels } = decode(await readFile(new URL(name, SOUNDS)));
    if (format !== null) assert.deepEqual([rate, channels], format, name);
    const seconds = output.length / 2 / channels / rate;
    assert.ok(Math.abs(seconds - 0.1) < 0.02, `${name}: ${seconds} s`);
  }
});

test("round trips", () => {
  const { decode, encode } = load();
  const input = tone(44100, 2, 44100);
  const flac = decode(encode(input, { codec: "flac", rate: 44100, channels: 2 }));
  assert.deepEqual([flac.rate, flac.channels], [44100, 2]);
  assert.ok(flac.output.equals(input));
  for (const [codec, rate, frames] of [["vorbis", 44100, 44100], ["opus", 48000, 48000]]) {
    const result = decode(encode(input, { codec, rate: 44100, channels: 2, quality: 8 }));
    assert.deepEqual([result.rate, result.channels, result.output.length], [rate, 2, frames * 4], codec);
    assert.ok(quality(result.output, rate, 2) > 20, codec);
  }
});

test("bad input is an error and the module goes on", () => {
  const { decode, encode } = load();
  assert.throws(() => decode(Buffer.from("this is no sound")), /unknown sound format/);
  assert.throws(() => decode(Buffer.from("OggS" + "a".repeat(300))), /sound: /);
  assert.throws(() => encode(tone(48000, 1, 10), { codec: "mp3" }), /unknown codec/);
  assert.throws(() => encode(Buffer.alloc(0), { codec: "opus" }), /nothing in it/);
  assert.throws(() => encode(tone(48000, 1, 10), { codec: "opus", channels: 3 }), /channels/);
  assert.throws(() => decode(encode(tone(48000, 1, 48000), { codec: "flac" }), 1000), /too long/);
  assert.equal(decode(encode(tone(48000, 1, 48000), { codec: "flac" })).output.length, 96000);
});

test("many jobs do not take more and more memory", () => {
  const { decode, encode, memory } = load();
  const input = tone(48000, 2, 48000);
  const round = () => { for (const codec of CODECS) decode(encode(input, { codec, channels: 2 })); };
  for (let i = 0; i < 3; i++) round();
  const before = memory.buffer.byteLength;
  for (let i = 0; i < 15; i++) round();
  assert.equal(memory.buffer.byteLength, before);
});
