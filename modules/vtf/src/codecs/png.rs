use std::io::Cursor;

use png::{ColorType, Transformations};

use crate::{Image, image::check_size};

pub const MAGIC: &[u8] = b"\x89PNG\r\n\x1a\n";

pub fn decode(input: &[u8]) -> Result<Image, String> {
    let mut decoder = png::Decoder::new(Cursor::new(input));
    decoder.set_transformations(Transformations::normalize_to_color8());
    let mut reader = decoder.read_info().map_err(|e| format!("png: {e}"))?;
    check_size(reader.info().width, reader.info().height, 1)?;
    let mut buffer = vec![0; reader.output_buffer_size().ok_or("png: image too large")?];
    let info = reader.next_frame(&mut buffer).map_err(|e| format!("png: {e}"))?;
    buffer.truncate(info.buffer_size());
    Ok(Image::still(info.width, info.height, to_rgba(buffer, info.color_type)))
}

/// Expands 8-bit gray / gray-alpha / RGB / RGBA samples to RGBA.
fn to_rgba(samples: Vec<u8>, color: ColorType) -> Vec<u8> {
    match color {
        ColorType::Rgba => samples,
        ColorType::Rgb => samples.chunks_exact(3).flat_map(|p| [p[0], p[1], p[2], 255]).collect(),
        ColorType::GrayscaleAlpha => samples.chunks_exact(2).flat_map(|p| [p[0], p[0], p[0], p[1]]).collect(),
        ColorType::Grayscale => samples.iter().flat_map(|&g| [g, g, g, 255]).collect(),
        ColorType::Indexed => unreachable!("normalize_to_color8 expands palettes"),
    }
}

pub fn encode(image: &Image) -> Result<Vec<u8>, String> {
    let mut out = Vec::new();
    let mut encoder = png::Encoder::new(&mut out, image.width, image.height);
    encoder.set_color(ColorType::Rgba);
    encoder.set_depth(png::BitDepth::Eight);
    let mut writer = encoder.write_header().map_err(|e| format!("png: {e}"))?;
    writer.write_image_data(&image.frames[0].rgba).map_err(|e| format!("png: {e}"))?;
    writer.finish().map_err(|e| format!("png: {e}"))?;
    Ok(out)
}
