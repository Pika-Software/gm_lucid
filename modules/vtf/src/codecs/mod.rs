//! Container codecs, every one converts between its bytes and [`Image`].

mod frames;
mod gif;
mod jpeg;
mod png;
mod vtf;
mod webp;

use crate::{Image, Options};

pub fn decode(input: &[u8]) -> Result<Image, String> {
    if input.starts_with(frames::MAGIC) {
        frames::decode(input)
    } else if input.starts_with(png::MAGIC) {
        png::decode(input)
    } else if input.starts_with(gif::MAGIC) {
        gif::decode(input)
    } else if input.starts_with(jpeg::MAGIC) {
        jpeg::decode(input)
    } else if input.starts_with(vtf::MAGIC) {
        vtf::decode(input)
    } else if webp::is_webp(input) {
        webp::decode(input)
    } else {
        Err("unknown image format".into())
    }
}

pub fn encode(image: &Image, options: &Options) -> Result<Vec<u8>, String> {
    match options.format.as_str() {
        "frames" => Ok(frames::encode(image)),
        "png" => png::encode(image),
        "gif" => gif::encode(image),
        "webp" => webp::encode(image),
        "vtf" => vtf::encode(image, options.pixel_format.as_deref().unwrap_or("DXT5"), options.mipmaps, vtf::flags(options)?),
        "jpeg" | "jpg" => jpeg::encode(image, options.quality),
        other => Err(format!("unsupported target format '{other}'")),
    }
}
