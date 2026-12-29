/// One frame of an [`Image`]: RGBA8 pixels, row-major, `width * height * 4` bytes.
#[derive(Debug, Clone, PartialEq)]
pub struct Frame {
    /// How long the frame stays on screen, in milliseconds (0 for still images).
    pub delay_ms: u32,
    pub rgba: Vec<u8>,
}

/// A decoded image: one frame for still images, several for animations.
#[derive(Debug, Clone, PartialEq)]
pub struct Image {
    pub width: u32,
    pub height: u32,
    /// How many times the animation plays, 0 = forever.
    pub loops: u32,
    pub frames: Vec<Frame>,
}

impl Image {
    pub fn still(width: u32, height: u32, rgba: Vec<u8>) -> Self {
        Self { width, height, loops: 0, frames: vec![Frame { delay_ms: 0, rgba }] }
    }
}

/// Longest side accepted from a header.
pub const MAX_SIDE: u32 = 16384;
/// RGBA bytes of all decoded frames together (Chromium 86 caps a page's wasm memory at 2 GiB).
pub const MAX_BYTES: u64 = 512 << 20;

/// Errors before anything is allocated for `frames` frames of `width` x `height`.
pub fn check_size(width: u32, height: u32, frames: usize) -> Result<(), String> {
    let bytes = width as u64 * height as u64 * 4 * frames as u64;
    if width == 0 || height == 0 {
        Err("image has no pixels".into())
    } else if width > MAX_SIDE || height > MAX_SIDE || bytes > MAX_BYTES {
        Err(format!("image too large: {width}x{height}, {frames} frame(s)"))
    } else {
        Ok(())
    }
}
