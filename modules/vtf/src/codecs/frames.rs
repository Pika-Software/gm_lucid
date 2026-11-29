//! The raw "frames" container the Lua side reads into Canvases:
//! "TCFR", u32 width, height, frame count, loop count (little-endian), then per frame u32 delay ms + RGBA8 pixels.

use crate::{Frame, Image, image::check_size};

pub const MAGIC: &[u8] = b"TCFR";
const HEADER: usize = 20;

pub fn encode(image: &Image) -> Vec<u8> {
    let size = image.width as usize * image.height as usize * 4;
    let mut out = Vec::with_capacity(HEADER + image.frames.len() * (4 + size));
    out.extend_from_slice(MAGIC);
    for value in [image.width, image.height, image.frames.len() as u32, image.loops] {
        out.extend_from_slice(&value.to_le_bytes());
    }
    for frame in &image.frames {
        out.extend_from_slice(&frame.delay_ms.to_le_bytes());
        out.extend_from_slice(&frame.rgba);
    }
    out
}

pub fn decode(input: &[u8]) -> Result<Image, String> {
    let u32_at = |o: usize| -> Result<u32, String> {
        input.get(o..o + 4).map(|b| u32::from_le_bytes(b.try_into().unwrap())).ok_or_else(|| "truncated frames container".to_string())
    };
    let (width, height, count, loops) = (u32_at(4)?, u32_at(8)?, u32_at(12)? as usize, u32_at(16)?);
    check_size(width, height, count)?;
    let size = (width as usize).checked_mul(height as usize).and_then(|n| n.checked_mul(4)).ok_or("frames container too large")?;
    let mut frames = Vec::with_capacity(count.min(4096));
    let mut offset = HEADER;
    for _ in 0..count {
        let delay_ms = u32_at(offset)?;
        let rgba = input.get(offset + 4..offset + 4 + size).ok_or("truncated frames container")?.to_vec();
        frames.push(Frame { delay_ms, rgba });
        offset += 4 + size;
    }
    if frames.is_empty() {
        return Err("frames container has no frames".into());
    }
    Ok(Image { width, height, loops, frames })
}
