use std::io::Cursor;

use zune_core::{colorspace::ColorSpace, options::DecoderOptions};
use zune_jpeg::JpegDecoder;

use crate::{Image, image::check_size};

pub const MAGIC: &[u8] = b"\xff\xd8\xff";

pub fn decode(input: &[u8]) -> Result<Image, String> {
    let options = DecoderOptions::default().jpeg_set_out_colorspace(ColorSpace::RGBA);
    let mut decoder = JpegDecoder::new_with_options(Cursor::new(input), options);
    decoder.decode_headers().map_err(|e| format!("jpeg: {e:?}"))?;
    let (width, height) = decoder.dimensions().ok_or("jpeg: no dimensions")?;
    check_size(width as u32, height as u32, 1)?;
    let rgba = decoder.decode().map_err(|e| format!("jpeg: {e:?}"))?;
    Ok(Image::still(width as u32, height as u32, rgba))
}

/// Alpha is dropped, JPEG has none.
pub fn encode(image: &Image, quality: u8) -> Result<Vec<u8>, String> {
    let (width, height) = (u16::try_from(image.width), u16::try_from(image.height));
    let (Ok(width), Ok(height)) = (width, height) else {
        return Err("jpeg: images are limited to 65535x65535".into());
    };
    let mut out = Vec::new();
    jpeg_encoder::Encoder::new(&mut out, quality)
        .encode(&image.frames[0].rgba, width, height, jpeg_encoder::ColorType::Rgba)
        .map_err(|e| format!("jpeg: {e}"))?;
    Ok(out)
}
