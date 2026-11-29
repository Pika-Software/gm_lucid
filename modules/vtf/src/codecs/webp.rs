use std::io::Cursor;

use image_webp::{LoopCount, WebPDecoder};

use crate::{Frame, Image, image::check_size};

pub fn is_webp(input: &[u8]) -> bool {
    input.len() >= 12 && &input[0..4] == b"RIFF" && &input[8..12] == b"WEBP"
}

pub fn decode(input: &[u8]) -> Result<Image, String> {
    let mut decoder = WebPDecoder::new(Cursor::new(input)).map_err(|e| format!("webp: {e}"))?;
    let (width, height) = decoder.dimensions();
    check_size(width, height, decoder.num_frames().max(1) as usize)?;
    let has_alpha = decoder.has_alpha();
    let mut buffer = vec![0; decoder.output_buffer_size().ok_or("webp: image too large")?];

    if !decoder.is_animated() {
        decoder.read_image(&mut buffer).map_err(|e| format!("webp: {e}"))?;
        return Ok(Image::still(width, height, to_rgba(buffer, has_alpha)));
    }

    let loops = match decoder.loop_count() {
        LoopCount::Forever => 0,
        LoopCount::Times(n) => n.get() as u32,
    };
    let mut frames = Vec::with_capacity(decoder.num_frames() as usize);
    for _ in 0..decoder.num_frames() {
        let delay_ms = decoder.read_frame(&mut buffer).map_err(|e| format!("webp: {e}"))?;
        frames.push(Frame { delay_ms, rgba: to_rgba(buffer.clone(), has_alpha) });
    }
    Ok(Image { width, height, loops, frames })
}

/// The decoder writes RGB when the file has no alpha.
fn to_rgba(samples: Vec<u8>, has_alpha: bool) -> Vec<u8> {
    if has_alpha { samples } else { samples.chunks_exact(3).flat_map(|p| [p[0], p[1], p[2], 255]).collect() }
}

/// Lossless only (the pure Rust encoder has no VP8 lossy mode), several frames make an animated WebP.
pub fn encode(image: &Image) -> Result<Vec<u8>, String> {
    if image.frames.len() == 1 {
        return encode_still(&image.frames[0].rgba, image.width, image.height);
    }

    // VP8X (animation + alpha), ANIM, then one ANMF per frame wrapping its VP8L chunk
    let mut body = Vec::new();
    let mut vp8x = vec![0x10 | 0x02, 0, 0, 0];
    vp8x.extend_from_slice(&u24(image.width - 1));
    vp8x.extend_from_slice(&u24(image.height - 1));
    chunk(&mut body, b"VP8X", &vp8x);

    let mut anim = vec![0, 0, 0, 0];
    anim.extend_from_slice(&u16::try_from(image.loops).unwrap_or(u16::MAX).to_le_bytes());
    chunk(&mut body, b"ANIM", &anim);

    for frame in &image.frames {
        let still = encode_still(&frame.rgba, image.width, image.height)?;
        let mut anmf = Vec::with_capacity(16 + still.len());
        anmf.extend_from_slice(&u24(0)); // x / 2
        anmf.extend_from_slice(&u24(0)); // y / 2
        anmf.extend_from_slice(&u24(image.width - 1));
        anmf.extend_from_slice(&u24(image.height - 1));
        anmf.extend_from_slice(&u24(frame.delay_ms.min(0xff_ffff)));
        anmf.push(0b10); // no blending: frames are whole, transparent pixels must not show the previous one
        anmf.extend_from_slice(&still[12..]); // the VP8L chunk after "RIFF" size "WEBP"
        chunk(&mut body, b"ANMF", &anmf);
    }

    let mut out = Vec::with_capacity(12 + body.len());
    out.extend_from_slice(b"RIFF");
    out.extend_from_slice(&(4 + body.len() as u32).to_le_bytes());
    out.extend_from_slice(b"WEBP");
    out.extend_from_slice(&body);
    Ok(out)
}

fn encode_still(rgba: &[u8], width: u32, height: u32) -> Result<Vec<u8>, String> {
    let mut out = Vec::new();
    image_webp::WebPEncoder::new(&mut out)
        .encode(rgba, width, height, image_webp::ColorType::Rgba8)
        .map_err(|e| format!("webp: {e}"))?;
    Ok(out)
}

fn chunk(out: &mut Vec<u8>, fourcc: &[u8; 4], data: &[u8]) {
    out.extend_from_slice(fourcc);
    out.extend_from_slice(&(data.len() as u32).to_le_bytes());
    out.extend_from_slice(data);
    if data.len() % 2 == 1 {
        out.push(0);
    }
}

fn u24(value: u32) -> [u8; 3] {
    let [a, b, c, _] = value.to_le_bytes();
    [a, b, c]
}
