use gif::{ColorOutput, DecodeOptions, DisposalMethod, Repeat};

use crate::{Frame, Image, image::check_size};

pub const MAGIC: &[u8] = b"GIF8";

/// Decodes every frame composited over the previous ones (GIF frames are partial rects with disposal methods).
pub fn decode(input: &[u8]) -> Result<Image, String> {
    let mut options = DecodeOptions::new();
    options.set_color_output(ColorOutput::RGBA);
    let mut decoder = options.read_info(input).map_err(|e| format!("gif: {e}"))?;
    let (width, height) = (decoder.width() as usize, decoder.height() as usize);
    check_size(width as u32, height as u32, 1)?;

    let mut canvas = vec![0u8; width * height * 4];
    let mut frames = Vec::new();

    while let Some(frame) = decoder.read_next_frame().map_err(|e| format!("gif: {e}"))? {
        check_size(width as u32, height as u32, frames.len() + 1)?;
        let saved = (frame.dispose == DisposalMethod::Previous).then(|| canvas.clone());
        let (left, top) = (frame.left as usize, frame.top as usize);
        let (fw, fh) = (frame.width as usize, frame.height as usize);

        for y in 0..fh.min(height.saturating_sub(top)) {
            for x in 0..fw.min(width.saturating_sub(left)) {
                let src = &frame.buffer[(y * fw + x) * 4..][..4];
                if src[3] != 0 {
                    canvas[((top + y) * width + left + x) * 4..][..4].copy_from_slice(src);
                }
            }
        }

        frames.push(Frame { delay_ms: frame.delay as u32 * 10, rgba: canvas.clone() });

        match frame.dispose {
            DisposalMethod::Background => {
                for y in top..(top + fh).min(height) {
                    canvas[(y * width + left.min(width)) * 4..(y * width + (left + fw).min(width)) * 4].fill(0);
                }
            }
            DisposalMethod::Previous => canvas = saved.unwrap(),
            _ => {}
        }
    }

    if frames.is_empty() {
        return Err("gif: no frames".into());
    }

    // GIF counts repeats after the first play, `Image::loops` counts plays
    let loops = match decoder.repeat() {
        Repeat::Infinite => 0,
        Repeat::Finite(n) => n as u32 + 1,
    };

    Ok(Image { width: width as u32, height: height as u32, loops, frames })
}

/// Every frame is written whole and quantized to its own 256-color palette, alpha 0 becomes the transparent index.
pub fn encode(image: &Image) -> Result<Vec<u8>, String> {
    let (Ok(width), Ok(height)) = (u16::try_from(image.width), u16::try_from(image.height)) else {
        return Err("gif: images are limited to 65535x65535".into());
    };
    let mut out = Vec::new();
    {
        let mut encoder = gif::Encoder::new(&mut out, width, height, &[]).map_err(|e| format!("gif: {e}"))?;
        if image.frames.len() > 1 {
            let repeat = match image.loops {
                0 => Repeat::Infinite,
                n => Repeat::Finite(u16::try_from(n - 1).unwrap_or(u16::MAX)),
            };
            encoder.set_repeat(repeat).map_err(|e| format!("gif: {e}"))?;
        }
        for source in &image.frames {
            let mut rgba = source.rgba.clone();
            let mut frame = gif::Frame::from_rgba_speed(width, height, &mut rgba, 10);
            frame.delay = u16::try_from(source.delay_ms.div_ceil(10)).unwrap_or(u16::MAX);
            frame.dispose = DisposalMethod::Background;
            encoder.write_frame(&frame).map_err(|e| format!("gif: {e}"))?;
        }
    }
    Ok(out)
}
