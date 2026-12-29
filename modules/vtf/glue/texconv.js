(function (x) {
  // texconv.wasm ABI glue, an expression of `exports`: returns convert( base64 input, JSON options ) -> { ok, data (base64) | error }.
  // One call per conversion, so the Lua side pays a single page round trip. ES5 for Chromium 86 / std.WASM `evaluate`.
  function b64d(s) { var b = atob(s), n = b.length, u = new Uint8Array(n); for (var i = 0; i < n; i++) u[i] = b.charCodeAt(i); return u; }
  function b64e(u) { var s = ""; for (var i = 0; i < u.length; i += 32768) s += String.fromCharCode.apply(null, u.subarray(i, i + 32768)); return btoa(s); }
  return function (input, options) {
    var bytes = b64d(input), json = new TextEncoder().encode(options), size = bytes.length + json.length;
    var ptr = x.tc_alloc(size) >>> 0;
    var memory = new Uint8Array(x.memory.buffer); // after tc_alloc: growing the memory detaches old views
    memory.set(bytes, ptr);
    memory.set(json, ptr + bytes.length);
    var status = x.tc_convert(ptr, bytes.length, ptr + bytes.length, json.length);
    x.tc_free(ptr, size);
    var output = new Uint8Array(x.memory.buffer, x.tc_output_ptr() >>> 0, x.tc_output_len() >>> 0);
    var result = status === 0 ? { ok: true, data: b64e(output) } : { ok: false, error: new TextDecoder().decode(output) };
    x.tc_output_free();
    return result;
  };
})(exports)
