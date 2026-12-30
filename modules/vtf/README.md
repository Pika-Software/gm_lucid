# vtf

Texture converter for Garry's Mod: **VTF, PNG, JPEG, GIF and WebP** to each other, animated GIF / WebP / VTF frames included,
with its own BC1 (DXT1) / BC3 (DXT5) encoder. Built as `texconv.wasm` for GMod's CEF (Chromium 86 feature set) and used by
[DreamWork](https://github.com/Pika-Software/dreamwork) as the `vtf` worklet behind `std.Image`.

The code is `src/core/image*.cpp` of lucid, the native module runs the same. PNG, GIF and JPEG are read by [Wuffs](https://github.com/google/wuffs),
JPEG is written by [stb](https://github.com/nothings/stb), WebP is [libwebp](https://chromium.googlesource.com/webm/libwebp), VTF, DXT blocks and the writers of PNG and GIF are its own.

| Format | Decode                                                                                     | Encode                                                    |
| ------ | ------------------------------------------------------------------------------------------ | --------------------------------------------------------- |
| VTF    | 7.0 - 7.5, RGBA/BGRA/ABGR/ARGB/RGB/BGR/BGRX, DXT1/3/5, I8, IA88 and the 16-bit formats, every frame (largest mip, first face) | 7.2, those formats, mipmaps, every frame                  |
| PNG    | every color type and depth (16-bit is reduced to 8)                                        | RGBA8                                                     |
| JPEG   | baseline / progressive                                                                     | quality 1-100, alpha dropped                              |
| GIF    | composited frames, delays, loop count                                                      | per-frame 256 colour palette, transparency, delays, loops |
| WebP   | lossy / lossless, animated                                                                 | lossless, animated                                        |

## Using it from Lua (DreamWork)

```lua
futures.run( function()
    local image = std.Image.decodeAsync( gif_data )           -- Canvas frames + delays
    local vtf = image:encodeAsync( "vtf", { pixelFormat = "DXT5", clamp = true } )
    local png = std.Image.convertAsync( vtf_data, "png" )     -- bytes to bytes, no Canvas in Lua
end )
```

Without WebAssembly the worklet falls back to Lua: VTF only, DXT written as BGRA8888.

## ABI

One call per conversion, see [`glue/texconv.js`](glue/texconv.js) (the exact code the worklet evaluates in the page):

- `tc_alloc(len) -> ptr`, `tc_free(ptr, len)`
- `tc_convert(input, input_len, options, options_len) -> 0 | 1`: input is any supported file (format detected from its signature),
  options are JSON; on `0` the output is the converted file, on `1` it is the UTF-8 error message
- `tc_output_ptr()`, `tc_output_len()`, `tc_output_free()`

Options: `format` (`"png" | "jpeg" | "gif" | "webp" | "vtf" | "frames"`), `quality` (JPEG, 90), `pixel_format` (VTF, `"DXT5"`),
`mipmaps` (VTF, `true`), `clamp` (VTF, `false` — set for HUD/sprites so edges do not wrap-bleed),
`point_sample` (VTF, `false`), `flags` (VTF, extra `TEXTUREFLAGS_*` ORed with the above: engine names such as
`["ssbump", "TEXTUREFLAGS_ANISOTROPIC"]`, case-insensitive, or a bit mask; every Source SDK 2013 flag is known, `NOMIP|NOLOD`
are added without mipmaps), `delay` (ms for every frame, VTF frames have none).

`"frames"` is the raw container DreamWork reads into Canvases: `"TCFR"`, u32 width, height, frame count, loop count
(plays, 0 = forever), then per frame u32 delay ms + RGBA8 pixels, little-endian. It is accepted as input too.

Headers claiming more than 16384 px per side or 512 MiB of frames are rejected before allocating.

## Build and test

```sh
../../scripts/modules.sh vtf   # build and test
# or in the shell of `nix develop .#wasm` ( root of this repository ):
npm test                 # builds dist/texconv.wasm, then the Node tests (ABI through the glue, Chromium 86 feature gate)
tests/fixtures/make.sh   # regenerates fixtures (ImageMagick + make_vtf.py, written from the VTF spec)
```

Live tests of `std.Image` in a running game live in DreamWork: `tests/image/run.py menu --wasm dist/texconv.wasm --gmod <garrysmod dir>`.

Releases of lucid contain `texconv.wasm`.
