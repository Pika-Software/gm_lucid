//! BC1 (DXT1) and BC3 (DXT5) block encoder.
//!
//! Endpoints come from the principal axis of the block's colours, seeded with the covariance row of the
//! largest variance (texpresso seeds it with (1,1,1), which never finds axes like red-blue), then two
//! least-squares passes move them closer to the pixels. BC1 blocks always use the opaque 4-colour mode.

type Rgb = [f32; 3];

/// Compresses RGBA8 pixels, blocks row by row; edge blocks repeat the last row / column.
pub fn compress(rgba: &[u8], width: usize, height: usize, bc3: bool) -> Vec<u8> {
    let (blocks_wide, blocks_high) = (width.div_ceil(4), height.div_ceil(4));
    let mut out = Vec::with_capacity(blocks_wide * blocks_high * if bc3 { 16 } else { 8 });
    let mut block = [[0u8; 4]; 16];

    for by in 0..blocks_high {
        for bx in 0..blocks_wide {
            for (i, pixel) in block.iter_mut().enumerate() {
                let x = (bx * 4 + i % 4).min(width - 1);
                let y = (by * 4 + i / 4).min(height - 1);
                pixel.copy_from_slice(&rgba[(y * width + x) * 4..][..4]);
            }
            if bc3 {
                out.extend_from_slice(&alpha_block(&block));
            }
            out.extend_from_slice(&colour_block(&block));
        }
    }
    out
}

fn alpha_block(block: &[[u8; 4]; 16]) -> [u8; 8] {
    let max = block.iter().map(|p| p[3]).max().unwrap();
    let min = block.iter().map(|p| p[3]).min().unwrap();
    let mut out = [max, min, 0, 0, 0, 0, 0, 0];
    if max == min {
        return out; // every index 0
    }

    // 8-alpha mode (a0 > a1): index 0 = a0, 1 = a1, 2..7 interpolate from a0 towards a1
    let palette: [f32; 8] = std::array::from_fn(|i| match i {
        0 => max as f32,
        1 => min as f32,
        k => ((8 - k) as f32 * max as f32 + (k - 1) as f32 * min as f32) / 7.0,
    });
    let mut bits = 0u64;
    for (i, pixel) in block.iter().enumerate() {
        let index = nearest(&palette.map(|a| (a - pixel[3] as f32).powi(2)));
        bits |= (index as u64) << (3 * i);
    }
    out[2..].copy_from_slice(&bits.to_le_bytes()[..6]);
    out
}

fn colour_block(block: &[[u8; 4]; 16]) -> [u8; 8] {
    let pixels: [Rgb; 16] = block.map(|p| [p[0] as f32, p[1] as f32, p[2] as f32]);
    let (mut c0, mut c1) = principal_endpoints(&pixels);
    let (mut best, mut best_error) = encode_endpoints(&pixels, c0, c1);

    for _ in 0..2 {
        let Some((a, b)) = least_squares(&pixels, &best) else { break };
        (c0, c1) = (a, b);
        let (candidate, error) = encode_endpoints(&pixels, c0, c1);
        if error >= best_error {
            break;
        }
        (best, best_error) = (candidate, error);
    }
    best.bytes
}

struct Encoded {
    bytes: [u8; 8],
    /// Weight of endpoint 0 per pixel.
    weights: [f32; 16],
}

/// The pixels at both ends of the principal axis.
fn principal_endpoints(pixels: &[Rgb; 16]) -> (Rgb, Rgb) {
    let mean = pixels.iter().fold([0.0; 3], |m, p| add(m, *p)).map(|v| v / 16.0);
    let mut cov = [[0.0f32; 3]; 3];
    for p in pixels {
        let d = sub(*p, mean);
        for (row, cov_row) in cov.iter_mut().enumerate() {
            for (col, value) in cov_row.iter_mut().enumerate() {
                *value += d[row] * d[col];
            }
        }
    }

    let seed = *cov.iter().max_by(|a, b| dot(**a, **a).total_cmp(&dot(**b, **b))).unwrap();
    let mut axis = seed;
    for _ in 0..8 {
        let next = [dot(cov[0], axis), dot(cov[1], axis), dot(cov[2], axis)];
        let length = dot(next, next).sqrt();
        if length < 1e-6 {
            break;
        }
        axis = next.map(|v| v / length);
    }
    if dot(axis, axis) < 1e-12 {
        return (pixels[0], pixels[0]); // one colour
    }

    let projection = |p: &Rgb| dot(*p, axis);
    let max = pixels.iter().max_by(|a, b| projection(a).total_cmp(&projection(b))).unwrap();
    let min = pixels.iter().min_by(|a, b| projection(a).total_cmp(&projection(b))).unwrap();
    (*max, *min)
}

/// Quantizes the endpoints, orders them for 4-colour mode and picks the nearest palette entry per pixel.
fn encode_endpoints(pixels: &[Rgb; 16], c0: Rgb, c1: Rgb) -> (Encoded, f32) {
    let (mut q0, mut q1) = (to_565(c0), to_565(c1));
    if q0 < q1 {
        std::mem::swap(&mut q0, &mut q1);
    }
    let (e0, e1) = (from_565(q0), from_565(q1));
    let palette = [e0, e1, lerp(e0, e1, 1.0 / 3.0), lerp(e0, e1, 2.0 / 3.0)];
    const WEIGHT: [f32; 4] = [1.0, 0.0, 2.0 / 3.0, 1.0 / 3.0];

    let mut indices = 0u32;
    let mut weights = [0.0; 16];
    let mut error = 0.0;
    for (i, p) in pixels.iter().enumerate() {
        let index = if q0 == q1 { 0 } else { nearest(&palette.map(|c| distance(c, *p))) };
        error += distance(palette[index], *p);
        weights[i] = WEIGHT[index];
        indices |= (index as u32) << (2 * i);
    }

    let mut bytes = [0u8; 8];
    bytes[0..2].copy_from_slice(&q0.to_le_bytes());
    bytes[2..4].copy_from_slice(&q1.to_le_bytes());
    bytes[4..8].copy_from_slice(&indices.to_le_bytes());
    (Encoded { bytes, weights }, error)
}

/// Endpoints minimizing the squared error for the current indices, `None` when they don't constrain both.
fn least_squares(pixels: &[Rgb; 16], encoded: &Encoded) -> Option<(Rgb, Rgb)> {
    let (mut aa, mut bb, mut ab) = (0.0f32, 0.0f32, 0.0f32);
    let (mut at, mut bt) = ([0.0f32; 3], [0.0f32; 3]);
    for (p, &w) in pixels.iter().zip(&encoded.weights) {
        aa += w * w;
        bb += (1.0 - w) * (1.0 - w);
        ab += w * (1.0 - w);
        at = add(at, p.map(|v| v * w));
        bt = add(bt, p.map(|v| v * (1.0 - w)));
    }
    let det = aa * bb - ab * ab;
    if det.abs() < 1e-6 {
        return None;
    }
    let a = std::array::from_fn(|c| ((at[c] * bb - bt[c] * ab) / det).clamp(0.0, 255.0));
    let b = std::array::from_fn(|c| ((bt[c] * aa - at[c] * ab) / det).clamp(0.0, 255.0));
    Some((a, b))
}

fn to_565(c: Rgb) -> u16 {
    let r = (c[0] * 31.0 / 255.0).round() as u16;
    let g = (c[1] * 63.0 / 255.0).round() as u16;
    let b = (c[2] * 31.0 / 255.0).round() as u16;
    (r << 11) | (g << 5) | b
}

fn from_565(v: u16) -> Rgb {
    let (r, g, b) = ((v >> 11) & 31, (v >> 5) & 63, v & 31);
    [((r << 3) | (r >> 2)) as f32, ((g << 2) | (g >> 4)) as f32, ((b << 3) | (b >> 2)) as f32]
}

fn nearest<const N: usize>(errors: &[f32; N]) -> usize {
    (0..N).min_by(|&a, &b| errors[a].total_cmp(&errors[b])).unwrap()
}

fn lerp(a: Rgb, b: Rgb, t: f32) -> Rgb {
    std::array::from_fn(|c| a[c] + (b[c] - a[c]) * t)
}

fn distance(a: Rgb, b: Rgb) -> f32 {
    let d = sub(a, b);
    dot(d, d)
}

fn add(a: Rgb, b: Rgb) -> Rgb {
    [a[0] + b[0], a[1] + b[1], a[2] + b[2]]
}

fn sub(a: Rgb, b: Rgb) -> Rgb {
    [a[0] - b[0], a[1] - b[1], a[2] - b[2]]
}

fn dot(a: Rgb, b: Rgb) -> f32 {
    a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
}
