# shadercompiler

[vkd3d-shader](https://gitlab.winehq.org/wine/vkd3d)'s HLSL compiler as a WebAssembly module and as a native library for lucid, for compiling
HLSL to Direct3D 9 shader bytecode ( SM1-3, the bytecode inside Source engine `.vcs` files ) without a native compiler.

- MVP wasm only: no SIMD, no exception handling, no reference types, so it loads on Chromium 86 ( Garry's Mod CEF ).
- Imports are WASI ( `fd_write`, ... ) plus `env.emscripten_notify_memory_growth` ( a no-op ). No JS glue is needed.
- About 790 KB: the SPIR-V, GLSL, Metal and DXIL parts of vkd3d are left out ( `src/stubs.c` ).

## Build

```sh
../../scripts/modules.sh shadercompiler   # dist/vkd3d-shader.wasm, with its test
```

The native `lucid_shader_<platform>.dll` is part of the build of lucid, or alone: `cmake -S native -B build/native && cmake --build build/native`.
It needs `dist/c` from the script above. Everybody can replace it with an own build, the interface is `native/lucid_shader.h`.

## Native build

vkd3d has memory errors that a broken shader can reach, also in its own test shaders, and a server can send any shader to its
players. So the native library is not compiled from vkd3d directly: `wasm2c` turns the finished `.wasm` into C, which is
compiled like any other code. It stays in the sandbox of WebAssembly:

- Every job has a new instance with its own memory. Every access is compared with its size, indirect calls are checked.
- Nothing from the outside is reachable but the few WASI functions in `native/sandbox.c`, and those do nothing.
- Every function checks the stack, the time and a stop flag at its start. 100 nested `if` keep `ps_2_0` busy for many minutes.
- A trap ends the job with an error, not the game.

A shader takes about 1.9 ms, directly compiled it was 0.75 ms.
`patches/` has a fix for a crash that `shader_test --fuzz <seconds> [seed] [files]` found, for the WebAssembly module as well.

## C API ( src/vkw.c )

One call per compile, `vkw_job`, takes a packed request ( `u32` little endian, strings NUL-terminated ):

```
u32 target          0 = bytecode, 1 = Direct3D assembly text
profile\0          ps_2_0, ps_2_b, ps_3_0, vs_2_0, vs_3_0 ( SM1 profiles too )
entry\0            empty = "main"
defines\0          "NAME=VALUE\n..." ( "NAME" alone is NAME=1 )
u32 file count, { name\0, u32 size, bytes } * count     include files of this job
u32 source size, source
```

| export                                           |                                                                                                                                  |
| ------------------------------------------------ | -------------------------------------------------------------------------------------------------------------------------------- |
| `vkw_alloc(n)` / `vkw_free(p)`                   | guest memory for the request                                                                                                     |
| `vkw_job(ptr, len)`                              | compiles a request, returns a `vkd3d_result` ( `< 0` on error, `-3` ( `VKD3D_ERROR_INVALID_ARGUMENT` ) for a malformed request ) |
| `vkw_out()` / `vkw_out_size()`                   | the bytecode or assembly, valid until the next compile                                                                           |
| `vkw_msgs()` / `vkw_msgs_size()`                 | diagnostics, warnings included ( NUL-terminated )                                                                                |
| `vkw_set_file`, `vkw_clear_files`, `vkw_compile` | the same in separate calls, include files persist until cleared                                                                  |

Include files are matched by full name or by the last path segment. Jobs clear the include table before and after.
vkd3d's debug logging is disabled ( its stderr output through WASI `fd_write` hangs some hosts ).

`ps_2_b` output carries version 2.1 ( `ps_2_x` ) like fxc / d3dcompiler write it,
vkd3d itself writes 2.2, which Direct3D 9 doesn't know.

## Test

```sh
node test/job.mjs                                                   # vkw_job checks
node test/compile.mjs test/fixtures tint_ps30 ps_3_0 /tmp/tint.o
node test/native.mjs <shader_test> dist/vkd3d-shader.wasm [dirs]     # native and wasm make the same bytes
node test/compare.mjs <dir with .h/.hlsl> <dir with reference .o>   # byte comparison with vkd3d-compiler output
```

## Known differences from fxc / d3dcompiler

Output has no `mad` fusion and is 1.5-2.4x larger than `d3dcompiler_43`, the uppercase `[BRANCH]` attribute is ignored,
and `( const T )` casts used by Valve's `common_vs_fxc.h` need the `const` removed.

## License

LGPL-2.1-or-later, see `LICENSE` and `NOTICE`.
