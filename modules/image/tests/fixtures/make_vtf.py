#!/usr/bin/env python3
"""Generate Valve Texture Format (.vtf) test fixtures (stdlib only).

Expected decoded RGBA8 values (row-major, top-left first) for each file:

1. quad_rgba8888.vtf / quad_bgra8888.vtf / quad_v74.vtf (2x2):
   row 0: (255,0,0,255), (0,255,0,255)
   row 1: (0,0,255,255), (255,255,255,128)

2. anim_rgba8888.vtf (2x2, 3 frames):
   frame 0: all (255,0,0,255)
   frame 1: all (0,255,0,255)
   frame 2: all (0,0,255,255)

3. mips_rgba8888.vtf (4x4 with 3 mip levels, stored smallest-first):
   1x1 mip: (0,0,255,255)
   2x2 mip: all (0,255,0,255)
   4x4 mip: all (255,0,0,255)

4. rows_dxt1.vtf (4x4, one BC1 block):
   RGB565 expand by bit replication: R8=(r5<<3)|(r5>>2), G8=(g6<<2)|(g6>>4),
   B8=(b5<<3)|(b5>>2).
   color0=0xF800 -> (255,0,0); color1=0x001F -> (0,0,255).
   Because color0 > color1 (opaque):
     idx0 = c0; idx1 = c1;
     idx2 = ((2*c0+c1)//3) -> (170,0,85);
     idx3 = ((c0+2*c1)//3) -> (85,0,170).
   Decoded rows (alpha 255):
     row 0: all (255,0,0,255)     # index 0
     row 1: all (0,0,255,255)     # index 1
     row 2: all (170,0,85,255)    # index 2
     row 3: all (85,0,170,255)    # index 3

5. rows_dxt5.vtf (4x4, one BC3 block):
   Same color block / RGB as rows_dxt1.
   alpha0=255 > alpha1=0, so:
     idx0=255; idx1=0;
     idx2=(6*a0+1*a1)//7 = 218;
     idx7=(1*a0+6*a1)//7 = 36.
   Decoded rows:
     row 0: all (255,0,0,255)     # alpha idx 0
     row 1: all (0,0,255,0)       # alpha idx 1
     row 2: all (170,0,85,218)    # alpha idx 2
     row 3: all (85,0,170,36)     # alpha idx 7

Implemented from the public VTF spec only:
https://developer.valvesoftware.com/wiki/VTF_(Valve_Texture_Format)
"""

from __future__ import annotations

import struct
from pathlib import Path

# Image format IDs (VTFImageFormat)
RGBA8888 = 0
BGRA8888 = 12
DXT1 = 13
DXT5 = 15

# Texture flags
TEXTUREFLAGS_NOMIP = 0x00000100
TEXTUREFLAGS_NOLOD = 0x00000200

OUT_DIR = Path(__file__).resolve().parent


def _flags(mipmap_count: int) -> int:
    return (TEXTUREFLAGS_NOMIP | TEXTUREFLAGS_NOLOD) if mipmap_count == 1 else 0


def _pack_header(
    *,
    minor: int,
    width: int,
    height: int,
    frames: int,
    mipmap_count: int,
    image_format: int,
    num_resources: int = 0,
) -> bytes:
    """Pack a VTF 7.N header. For 7.3+, include resource dictionary slots."""
    if minor < 2:
        raise ValueError("this writer only supports 7.2+")

    # Fixed part through depth is 65 bytes; 7.2 pads to 80.
    # 7.3+: depth + 3 pad + numResources + 8 pad = 80, then 8 bytes/resource.
    if minor >= 3:
        header_size = 80 + 8 * num_resources
    else:
        header_size = 80

    parts: list[bytes] = []
    parts.append(b"VTF\0")
    parts.append(struct.pack("<II", 7, minor))
    parts.append(struct.pack("<I", header_size))
    parts.append(struct.pack("<HH", width, height))
    parts.append(struct.pack("<I", _flags(mipmap_count)))
    parts.append(struct.pack("<HH", frames, 0))  # firstFrame = 0
    parts.append(b"\x00" * 4)  # padding0
    parts.append(struct.pack("<fff", 1.0, 1.0, 1.0))  # reflectivity
    parts.append(b"\x00" * 4)  # padding1
    parts.append(struct.pack("<f", 1.0))  # bumpmapScale
    parts.append(struct.pack("<I", image_format))
    parts.append(struct.pack("<B", mipmap_count))
    parts.append(struct.pack("<I", 0xFFFFFFFF))  # lowResImageFormat = none
    parts.append(struct.pack("<BB", 0, 0))  # lowRes w/h
    parts.append(struct.pack("<H", 1))  # depth (7.2+)

    if minor >= 3:
        parts.append(b"\x00" * 3)  # padding2
        parts.append(struct.pack("<I", num_resources))
        parts.append(b"\x00" * 8)  # padding to 80
        # Resource entries filled by caller via high-res offset; placeholder here.
        # Actual entries appended after this function for clarity.
    else:
        # Pad 7.2 header from 65 -> 80
        so_far = sum(len(p) for p in parts)
        parts.append(b"\x00" * (header_size - so_far))

    header = b"".join(parts)
    if minor < 3 and len(header) != 80:
        raise RuntimeError(f"7.2 header size {len(header)} != 80")
    if minor >= 3 and len(header) != 80:
        raise RuntimeError(f"7.3+ fixed header size {len(header)} != 80")
    return header


def _high_res_resource(offset: int) -> bytes:
    # tag b'\x30\x00\x00', flags 0, offset
    return b"\x30\x00\x00" + struct.pack("<BI", 0, offset)


def write_vtf(
    path: Path,
    *,
    minor: int,
    width: int,
    height: int,
    frames: int,
    mipmap_count: int,
    image_format: int,
    image_data: bytes,
    with_resources: bool = False,
) -> None:
    if with_resources:
        if minor < 3:
            raise ValueError("resource dictionary requires 7.3+")
        # headerSize = 80 + 8*1; image starts at headerSize
        header = _pack_header(
            minor=minor,
            width=width,
            height=height,
            frames=frames,
            mipmap_count=mipmap_count,
            image_format=image_format,
            num_resources=1,
        )
        image_offset = 80 + 8  # after fixed 80 + one resource entry
        data = header + _high_res_resource(image_offset) + image_data
        # headerSize field already set to 88; verify
        assert struct.unpack_from("<I", data, 12)[0] == image_offset
    else:
        header = _pack_header(
            minor=minor,
            width=width,
            height=height,
            frames=frames,
            mipmap_count=mipmap_count,
            image_format=image_format,
        )
        data = header + image_data

    path.write_bytes(data)


def rgba_pixels(pixels: list[tuple[int, int, int, int]]) -> bytes:
    return b"".join(struct.pack("BBBB", r, g, b, a) for r, g, b, a in pixels)


def bgra_pixels(pixels: list[tuple[int, int, int, int]]) -> bytes:
    return b"".join(struct.pack("BBBB", b, g, r, a) for r, g, b, a in pixels)


def dxt1_rows_block() -> bytes:
    """One 8-byte BC1 block: red/blue rows with indices 0,1,2,3."""
    color0 = 0xF800
    color1 = 0x001F
    # Each row byte: 2 bits/pixel, pixel 0 in the low bits; all four pixels same index.
    indices = bytes(
        [
            0x00,  # row 0: index 0
            0x55,  # row 1: index 1  (0b01010101)
            0xAA,  # row 2: index 2  (0b10101010)
            0xFF,  # row 3: index 3  (0b11111111)
        ]
    )
    return struct.pack("<HH", color0, color1) + indices


def dxt5_rows_block() -> bytes:
    """One 16-byte BC3 block: alpha rows 0,1,2,7 then same color as DXT1."""
    alpha0 = 255
    alpha1 = 0
    # 16 alpha indices (3 bits each), pixel 0 in the low bits of the 48-bit LE field.
    alpha_indices = (
        [0] * 4  # row 0
        + [1] * 4  # row 1
        + [2] * 4  # row 2
        + [7] * 4  # row 3
    )
    bits = 0
    for i, idx in enumerate(alpha_indices):
        bits |= (idx & 0x7) << (i * 3)
    alpha_bytes = bits.to_bytes(6, "little")
    return struct.pack("<BB", alpha0, alpha1) + alpha_bytes + dxt1_rows_block()


def main() -> None:
    quad = [
        (255, 0, 0, 255),
        (0, 255, 0, 255),
        (0, 0, 255, 255),
        (255, 255, 255, 128),
    ]

    # 1. quad_rgba8888.vtf
    write_vtf(
        OUT_DIR / "quad_rgba8888.vtf",
        minor=2,
        width=2,
        height=2,
        frames=1,
        mipmap_count=1,
        image_format=RGBA8888,
        image_data=rgba_pixels(quad),
    )

    # 2. quad_bgra8888.vtf
    write_vtf(
        OUT_DIR / "quad_bgra8888.vtf",
        minor=2,
        width=2,
        height=2,
        frames=1,
        mipmap_count=1,
        image_format=BGRA8888,
        image_data=bgra_pixels(quad),
    )

    # 3. quad_v74.vtf — 7.4 with high-res resource only
    write_vtf(
        OUT_DIR / "quad_v74.vtf",
        minor=4,
        width=2,
        height=2,
        frames=1,
        mipmap_count=1,
        image_format=RGBA8888,
        image_data=rgba_pixels(quad),
        with_resources=True,
    )

    # 4. anim_rgba8888.vtf — 3 frames, layout: mip(only one) -> frames
    anim = (
        rgba_pixels([(255, 0, 0, 255)] * 4)
        + rgba_pixels([(0, 255, 0, 255)] * 4)
        + rgba_pixels([(0, 0, 255, 255)] * 4)
    )
    write_vtf(
        OUT_DIR / "anim_rgba8888.vtf",
        minor=2,
        width=2,
        height=2,
        frames=3,
        mipmap_count=1,
        image_format=RGBA8888,
        image_data=anim,
    )

    # 5. mips_rgba8888.vtf — smallest to largest: 1x1, 2x2, 4x4
    mips = (
        rgba_pixels([(0, 0, 255, 255)])  # 1x1
        + rgba_pixels([(0, 255, 0, 255)] * 4)  # 2x2
        + rgba_pixels([(255, 0, 0, 255)] * 16)  # 4x4
    )
    write_vtf(
        OUT_DIR / "mips_rgba8888.vtf",
        minor=2,
        width=4,
        height=4,
        frames=1,
        mipmap_count=3,
        image_format=RGBA8888,
        image_data=mips,
    )

    # 6. rows_dxt1.vtf
    write_vtf(
        OUT_DIR / "rows_dxt1.vtf",
        minor=2,
        width=4,
        height=4,
        frames=1,
        mipmap_count=1,
        image_format=DXT1,
        image_data=dxt1_rows_block(),
    )

    # 7. rows_dxt5.vtf
    write_vtf(
        OUT_DIR / "rows_dxt5.vtf",
        minor=2,
        width=4,
        height=4,
        frames=1,
        mipmap_count=1,
        image_format=DXT5,
        image_data=dxt5_rows_block(),
    )

    # 8. the quad in every 8-bit channel order (byte order as named, X = unused byte, expected alpha 255 without A)
    orders = {"abgr8888": (1, "ABGR"), "rgb888": (2, "RGB"), "bgr888": (3, "BGR"), "argb8888": (11, "ARGB"), "bgrx8888": (16, "BGRX")}
    for name, (fmt, order) in orders.items():
        data = b"".join(bytes({"R": r, "G": g, "B": b, "A": a, "X": 0}[c] for c in order) for r, g, b, a in quad)
        write_vtf(OUT_DIR / f"quad_{name}.vtf", minor=2, width=2, height=2, frames=1, mipmap_count=1, image_format=fmt, image_data=data)

    # 9. quad_v71.vtf: version 7.1 has no depth field, its header is 64 bytes
    v72 = (OUT_DIR / "quad_rgba8888.vtf").read_bytes()
    header = bytearray(v72[:63]) + b"\0"
    struct.pack_into("<I", header, 8, 1)
    struct.pack_into("<I", header, 12, 64)
    (OUT_DIR / "quad_v71.vtf").write_bytes(bytes(header) + v72[80:])

    print(__doc__)


if __name__ == "__main__":
    main()
