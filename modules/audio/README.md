# audio

The sound files of lucid as a WebAssembly module for players and servers without the binary module: decoders for **WAV, AIFF, MP3, FLAC, Ogg Vorbis and Ogg Opus**, encoders for **FLAC, Ogg Vorbis and Ogg Opus**. [Dreamwork](https://github.com/Pika-Software/dreamwork) runs it as the `audio` worklet behind `std.audio.decode` and `std.audio.encode`.

The code is `src/core/audio_decode.cpp` and `audio_encode.cpp` of lucid: [dr_libs](https://github.com/mackron/dr_libs), [libvorbis](https://github.com/xiph/vorbis), [opus](https://github.com/xiph/opus) with [opusfile](https://github.com/xiph/opusfile), and [libFLAC](https://github.com/xiph/flac) for writing. There is no encoder for MP3: the known ones are LGPL, and Vorbis and Opus sound better at the same size.

## Interface

One job at a time. Write the input at the pointer of `audio_alloc( size )`, start the job, free the input with `audio_free( pointer )`, then read `audio_output_len()` bytes at `audio_output_ptr()` and call `audio_output_free()`. A status that is not `0` means the output is the error message.

- `audio_decode( pointer, size, limit )`: `int16` samples, left and right by turns. `audio_channels()` is 1 or 2, `audio_rate()` the frames per second. More than `limit` bytes are an error.
- `audio_encode( pointer, size, codec, format, rate, channels, quality )`: codec `0` FLAC, `1` Vorbis, `2` Opus. Format `0` uint8, `1` int16, `2` int24, `3` int32, `4` float32. The quality goes from 0 to 10, FLAC ignores it. Files of Opus always have 48000 Hz.

The module has no imports and traps only without memory.

## Tests

`scripts/modules.sh audio` in the root of this repository builds `dist/audio.wasm` and `dist/audio.aot` ( x86_64 servers with gm_wasm ) and runs `tests/audio.test.js`. The formats are tested by `tests/audio_test.cpp` with the native code.

## License

MIT, see `LICENSE`. Contains dr_libs ( public domain or MIT-0 ), libogg, libvorbis, opus, opusfile and libFLAC ( BSD-3-Clause ).
