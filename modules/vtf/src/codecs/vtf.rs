//! Valve Texture Format 7.0-7.5: the largest mipmap of every frame (first face, first slice).

use crate::{Flags, Frame, Image, Options, image::check_size};

pub const MAGIC: &[u8] = b"VTF\0";

const FORMAT_NONE: u32 = 0xFFFF_FFFF;
const RESOURCE_HIGH_RES: [u8; 3] = [0x30, 0, 0];

/// `IMAGE_FORMAT_*` ids, see `imageformat.h`.
#[derive(Clone, Copy, PartialEq, Debug)]
enum Format {
    /// 8-bit channels: bytes per pixel and the byte of R, G, B, A (`None` = opaque).
    Channels(usize, [Option<usize>; 4]),
    Dxt1,
    Dxt5,
}

const RGBA8888: Format = Format::Channels(4, [Some(0), Some(1), Some(2), Some(3)]);

impl Format {
    fn from_id(id: u32) -> Result<Self, String> {
        Ok(match id {
            0 => RGBA8888,
            1 => Self::Channels(4, [Some(3), Some(2), Some(1), Some(0)]), // ABGR8888
            2 => Self::Channels(3, [Some(0), Some(1), Some(2), None]),    // RGB888
            3 => Self::Channels(3, [Some(2), Some(1), Some(0), None]),    // BGR888
            11 => Self::Channels(4, [Some(1), Some(2), Some(3), Some(0)]), // ARGB8888
            12 => Self::Channels(4, [Some(2), Some(1), Some(0), Some(3)]), // BGRA8888
            13 => Self::Dxt1,
            15 => Self::Dxt5,
            16 => Self::Channels(4, [Some(2), Some(1), Some(0), None]), // BGRX8888
            other => return Err(format!("vtf: unsupported image format {other}")),
        })
    }

    fn from_name(name: &str) -> Result<Self, String> {
        let id = match name.to_ascii_uppercase().as_str() {
            "RGBA8888" => 0,
            "ABGR8888" => 1,
            "RGB888" => 2,
            "BGR888" => 3,
            "ARGB8888" => 11,
            "BGRA8888" => 12,
            "DXT1" => 13,
            "DXT5" => 15,
            "BGRX8888" => 16,
            other => return Err(format!("vtf: unsupported pixel format '{other}'")),
        };
        Self::from_id(id)
    }

    fn id(self) -> u32 {
        (0..=16).find(|&id| Self::from_id(id) == Ok(self)).expect("every format has an id")
    }

    fn from_rgba(self, rgba: &[u8], width: usize, height: usize) -> Vec<u8> {
        match self {
            Self::Dxt1 | Self::Dxt5 => crate::bc::compress(rgba, width, height, self == Self::Dxt5),
            Self::Channels(bytes, order) => {
                let mut out = vec![0; width * height * bytes];
                for (src, dst) in rgba.chunks_exact(4).zip(out.chunks_exact_mut(bytes)) {
                    for (channel, index) in order.iter().enumerate() {
                        if let Some(i) = index {
                            dst[*i] = src[channel];
                        }
                    }
                }
                out
            }
        }
    }

    fn size(self, width: usize, height: usize) -> usize {
        match self {
            Self::Channels(bytes, _) => width * height * bytes,
            Self::Dxt1 => texpresso::Format::Bc1.compressed_size(width, height),
            Self::Dxt5 => texpresso::Format::Bc3.compressed_size(width, height),
        }
    }

    fn to_rgba(self, data: &[u8], width: usize, height: usize) -> Vec<u8> {
        let block = |format: texpresso::Format| {
            let mut rgba = vec![0; width * height * 4];
            format.decompress(data, width, height, &mut rgba);
            rgba
        };
        match self {
            Self::Dxt1 => block(texpresso::Format::Bc1),
            Self::Dxt5 => block(texpresso::Format::Bc3),
            Self::Channels(4, [Some(0), Some(1), Some(2), Some(3)]) => data.to_vec(),
            Self::Channels(bytes, order) => data
                .chunks_exact(bytes)
                .flat_map(|p| order.map(|channel| channel.map_or(255, |i| p[i])))
                .collect(),
        }
    }
}

struct Reader<'a>(&'a [u8]);

impl Reader<'_> {
    fn bytes(&self, offset: usize, len: usize) -> Result<&[u8], String> {
        self.0.get(offset..offset + len).ok_or_else(|| "vtf: truncated file".to_string())
    }
    fn u8(&self, offset: usize) -> Result<u8, String> {
        Ok(self.bytes(offset, 1)?[0])
    }
    fn u16(&self, offset: usize) -> Result<u16, String> {
        Ok(u16::from_le_bytes(self.bytes(offset, 2)?.try_into().unwrap()))
    }
    fn u32(&self, offset: usize) -> Result<u32, String> {
        Ok(u32::from_le_bytes(self.bytes(offset, 4)?.try_into().unwrap()))
    }
}

pub fn decode(input: &[u8]) -> Result<Image, String> {
    let r = Reader(input);
    let (major, minor) = (r.u32(4)?, r.u32(8)?);
    if major != 7 || minor > 5 {
        return Err(format!("vtf: unsupported version {major}.{minor}"));
    }
    let header_size = r.u32(12)? as usize;
    let (width, height) = (r.u16(16)? as usize, r.u16(18)? as usize);
    let frame_count = r.u16(24)?.max(1) as usize;
    let format = Format::from_id(r.u32(52)?)?;
    let mip_count = r.u8(56)?.max(1) as usize;
    let low_format = r.u32(57)?;
    let (low_width, low_height) = (r.u8(61)? as usize, r.u8(62)? as usize);
    let depth = if minor >= 2 { r.u16(63)?.max(1) as usize } else { 1 };
    check_size(width as u32, height as u32, frame_count)?;
    let faces = 1; // TODO cubemaps (flag ENVMAP) store 6 or 7 faces

    let mut data_offset = header_size;
    if low_format != FORMAT_NONE {
        data_offset += low_resolution_size(low_format, low_width, low_height)?;
    }
    if minor >= 3 {
        let count = r.u32(68)? as usize;
        data_offset = (0..count)
            .map(|i| 80 + i * 8)
            .find(|&o| r.bytes(o, 3).is_ok_and(|tag| tag == RESOURCE_HIGH_RES))
            .map(|o| r.u32(o + 4))
            .ok_or("vtf: no high resolution image resource")?? as usize;
    }

    // mipmaps are stored smallest first, the largest (level 0) is the last one
    let mip_size = |level: usize| format.size((width >> level).max(1), (height >> level).max(1)) * ((depth >> level).max(1));
    let smaller: usize = (1..mip_count).map(|level| mip_size(level) * frame_count * faces).sum();
    let frame_size = mip_size(0) * faces;
    let base = data_offset + smaller;

    let frames = (0..frame_count)
        .map(|i| {
            let data = r.bytes(base + i * frame_size, format.size(width, height))?;
            Ok(Frame { delay_ms: 0, rgba: format.to_rgba(data, width, height) })
        })
        .collect::<Result<Vec<_>, String>>()?;

    Ok(Image { width: width as u32, height: height as u32, loops: 0, frames })
}

fn low_resolution_size(format: u32, width: usize, height: usize) -> Result<usize, String> {
    Ok(Format::from_id(format)?.size(width, height))
}

/// `TEXTUREFLAGS_*` from the Source SDK 2013 `public/vtf/vtf.h`, the ones GMod's engine reads.
const ENGINE_FLAGS: [(&str, u32); 27] = [
    ("POINTSAMPLE", 0x0000_0001),
    ("TRILINEAR", 0x0000_0002),
    ("CLAMPS", 0x0000_0004),
    ("CLAMPT", 0x0000_0008),
    ("ANISOTROPIC", 0x0000_0010),
    ("HINT_DXT5", 0x0000_0020),
    ("SRGB", 0x0000_0040),
    ("NORMAL", 0x0000_0080),
    ("NOMIP", 0x0000_0100),
    ("NOLOD", 0x0000_0200),
    ("ALL_MIPS", 0x0000_0400),
    ("PROCEDURAL", 0x0000_0800),
    ("ONEBITALPHA", 0x0000_1000),
    ("EIGHTBITALPHA", 0x0000_2000),
    ("ENVMAP", 0x0000_4000),
    ("RENDERTARGET", 0x0000_8000),
    ("DEPTHRENDERTARGET", 0x0001_0000),
    ("NODEBUGOVERRIDE", 0x0002_0000),
    ("SINGLECOPY", 0x0004_0000),
    ("STAGING_MEMORY", 0x0008_0000),
    ("IMMEDIATE_CLEANUP", 0x0010_0000),
    ("IGNORE_PICMIP", 0x0020_0000),
    ("NODEPTHBUFFER", 0x0080_0000),
    ("CLAMPU", 0x0200_0000),
    ("VERTEXTEXTURE", 0x0400_0000),
    ("SSBUMP", 0x0800_0000),
    ("BORDER", 0x2000_0000),
];

const FLAG_POINTSAMPLE: u32 = 0x0001;
const FLAG_CLAMPS: u32 = 0x0004;
const FLAG_CLAMPT: u32 = 0x0008;
const FLAG_NOMIP: u32 = 0x0100;
const FLAG_NOLOD: u32 = 0x0200;

/// The flags requested by `clamp`, `point_sample` and `flags`.
pub fn flags(options: &Options) -> Result<u32, String> {
    let mut bits = match &options.flags {
        Flags::Mask(mask) => *mask,
        Flags::Names(names) => names.iter().try_fold(0, |bits, name| {
            let upper = name.to_ascii_uppercase();
            let short = upper.strip_prefix("TEXTUREFLAGS_").unwrap_or(&upper);
            match ENGINE_FLAGS.iter().find(|(flag, _)| *flag == short) {
                Some((_, bit)) => Ok(bits | bit),
                None => Err(format!("unknown VTF flag '{name}'")),
            }
        })?,
    };
    if options.clamp {
        bits |= FLAG_CLAMPS | FLAG_CLAMPT;
    }
    if options.point_sample {
        bits |= FLAG_POINTSAMPLE;
    }
    Ok(bits)
}

/// Writes a VTF 7.2 without a low resolution thumbnail; NOMIP|NOLOD are added to `flags` without mipmaps.
pub fn encode(image: &Image, pixel_format: &str, mipmaps: bool, flags: u32) -> Result<Vec<u8>, String> {
    let format = Format::from_name(pixel_format)?;
    let (width, height) = (image.width as usize, image.height as usize);
    let (Ok(w16), Ok(h16), Ok(frame_count)) = (u16::try_from(width), u16::try_from(height), u16::try_from(image.frames.len())) else {
        return Err("vtf: too large".into());
    };

    let mip_count = if mipmaps { width.max(height).ilog2() as usize + 1 } else { 1 };
    let flags = if mip_count == 1 { flags | FLAG_NOMIP | FLAG_NOLOD } else { flags };

    // levels[mip][frame], level 0 = full size
    let mut levels = vec![image.frames.iter().map(|f| f.rgba.clone()).collect::<Vec<_>>()];
    for level in 1..mip_count {
        let (w, h) = ((width >> (level - 1)).max(1), (height >> (level - 1)).max(1));
        let next = levels[level - 1].iter().map(|rgba| downsample(rgba, w, h)).collect();
        levels.push(next);
    }

    let mut out = Vec::with_capacity(80 + image.frames.len() * format.size(width, height) * 2);
    out.extend_from_slice(MAGIC);
    for value in [7u32, 2, 80] {
        out.extend_from_slice(&value.to_le_bytes());
    }
    out.extend_from_slice(&w16.to_le_bytes());
    out.extend_from_slice(&h16.to_le_bytes());
    out.extend_from_slice(&flags.to_le_bytes());
    out.extend_from_slice(&frame_count.to_le_bytes());
    out.extend_from_slice(&0u16.to_le_bytes()); // first frame
    out.extend_from_slice(&[0; 4]);
    for value in reflectivity(image) {
        out.extend_from_slice(&value.to_le_bytes());
    }
    out.extend_from_slice(&[0; 4]);
    out.extend_from_slice(&1.0f32.to_le_bytes()); // bumpmap scale
    out.extend_from_slice(&format.id().to_le_bytes());
    out.push(mip_count as u8);
    out.extend_from_slice(&FORMAT_NONE.to_le_bytes());
    out.extend_from_slice(&[0, 0]); // thumbnail size
    out.extend_from_slice(&1u16.to_le_bytes()); // depth
    out.resize(80, 0);

    // smallest mipmap first
    for (level, frames) in levels.iter().enumerate().rev() {
        let (w, h) = ((width >> level).max(1), (height >> level).max(1));
        for rgba in frames {
            out.extend_from_slice(&format.from_rgba(rgba, w, h));
        }
    }
    Ok(out)
}

/// Halves each side (not below 1) with a 2x2 box filter, odd edges repeat their last pixel.
fn downsample(rgba: &[u8], width: usize, height: usize) -> Vec<u8> {
    let (w, h) = ((width / 2).max(1), (height / 2).max(1));
    let mut out = vec![0; w * h * 4];
    for y in 0..h {
        for x in 0..w {
            let (x0, y0) = ((x * 2).min(width - 1), (y * 2).min(height - 1));
            let (x1, y1) = ((x * 2 + 1).min(width - 1), (y * 2 + 1).min(height - 1));
            for c in 0..4 {
                let sum: u32 = [(x0, y0), (x1, y0), (x0, y1), (x1, y1)].iter().map(|&(sx, sy)| rgba[(sy * width + sx) * 4 + c] as u32).sum();
                out[(y * w + x) * 4 + c] = ((sum + 2) / 4) as u8;
            }
        }
    }
    out
}

/// The average color of the first frame, 0-1 per channel.
fn reflectivity(image: &Image) -> [f32; 3] {
    let mut sum = [0u64; 3];
    for pixel in image.frames[0].rgba.chunks_exact(4) {
        for (total, &value) in sum.iter_mut().zip(pixel) {
            *total += value as u64;
        }
    }
    let count = (image.width as u64 * image.height as u64).max(1) as f32 * 255.0;
    sum.map(|total| total as f32 / count)
}
