"""Compares the codecs with the zlib and lzma of Python. Usage: codec.py <codec_test>"""

import lzma
import random
import subprocess
import sys
import zlib

process = subprocess.Popen([sys.argv[1], "--serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE)


def run(name, data, option=0, flags=0, extra=b""):
    process.stdin.write(f"{name} {option} {flags} {len(extra)} {len(data)}\n".encode() + extra + data)
    process.stdin.flush()
    status, size = process.stdout.readline().split()
    out = process.stdout.read(int(size))
    assert status == b"ok", out
    return out


def inflate(data, extra):
    decoder = zlib.decompressobj(-15, zdict=extra)
    return decoder.decompress(data) + decoder.flush()


randomness = random.Random(1)
words = [b"function", b"( ", b" )", b"local ", b"end\n", bytes(range(256)), b"\0" * 300]
inputs = [b"", b"a", randomness.randbytes(100000), bytes(1000000)]
inputs += [b"".join(randomness.choices(words, k=k)) for k in (3, 50, 2000, 60000)]

for data in inputs:
    for level in range(10):
        for extra in (b"", b"local function( "):
            packed = run("deflate", data, level, level % 5, extra)
            assert inflate(packed, extra) == data
            encoder = zlib.compressobj(level, zlib.DEFLATED, -15, zdict=extra)
            assert run("inflate", encoder.compress(data) + encoder.flush(), extra=extra) == data
        if len(data) < 300000 or level in (0, 5, 9):
            packed = run("lzma_encode", data, level, 65536)
            assert packed[5:13] == len(data).to_bytes(8, "little")
            assert lzma.decompress(packed, lzma.FORMAT_ALONE) == data
    # the ones of Python have an end marker and no size, some with other properties
    for lc, lp, pb in ((3, 0, 2), (0, 2, 0), (4, 0, 4)):
        filters = [{"id": lzma.FILTER_LZMA1, "preset": 6, "lc": lc, "lp": lp, "pb": pb}]
        assert run("lzma_decode", lzma.compress(data, lzma.FORMAT_ALONE, filters=filters)) == data

process.stdin.close()
assert process.wait() == 0
print("codecs: ok")
