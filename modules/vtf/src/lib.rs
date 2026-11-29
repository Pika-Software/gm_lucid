//! Texture converter for Garry's Mod: VTF, PNG, JPEG, GIF and WebP to each other.
//!
//! Every input is decoded into an [`Image`] (RGBA8 frames), then encoded into the requested format.

mod abi;
mod bc;
mod codecs;
pub mod image;

pub use image::{Frame, Image};

use serde::Deserialize;

/// What `convert` produces, deserialized from the JSON options passed through the ABI.
#[derive(Debug, Deserialize)]
pub struct Options {
    /// Target format: "frames", "png", ...
    pub format: String,
    /// Lossy quality, 1-100.
    #[serde(default = "default_quality")]
    pub quality: u8,
    /// VTF pixel format name ("DXT5", "RGBA8888", ...).
    #[serde(default)]
    pub pixel_format: Option<String>,
    /// Write a VTF mipmap chain.
    #[serde(default = "yes")]
    pub mipmaps: bool,
    /// Overrides the delay of every frame, in milliseconds (VTF frames have none).
    #[serde(default)]
    pub delay: Option<u32>,
}

fn yes() -> bool {
    true
}

fn default_quality() -> u8 {
    90
}

/// Decodes `input` (format detected from its signature) and encodes it as `options.format`.
pub fn convert(input: &[u8], options: &Options) -> Result<Vec<u8>, String> {
    let mut image = codecs::decode(input)?;
    if let Some(delay) = options.delay {
        image.frames.iter_mut().for_each(|frame| frame.delay_ms = delay);
    }
    codecs::encode(&image, options)
}
