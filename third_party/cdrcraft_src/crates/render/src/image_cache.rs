//! Decoded pictures, kept between draws: decoding a large PNG takes far
//! longer than drawing it, and a page draws its pictures again on every
//! change of the view. Pictures are found by a fingerprint of their PNG
//! bytes; past a memory budget the least recently drawn go first.
//!
//! One cache serves every thread: the canvas draws in bands on threads
//! of their own, and a cache per thread made every band decode every
//! picture it crosses again, on every render. A picture being decoded
//! is decoded once; other threads that need it wait for that result.

use std::collections::HashMap;
use std::hash::{Hash, Hasher};
use std::sync::{Arc, Mutex, OnceLock};
use tiny_skia::Pixmap;

/// Bytes of decoded pixels kept for the whole program.
#[cfg(target_arch = "wasm32")]
const BUDGET: usize = 256 << 20;
#[cfg(not(target_arch = "wasm32"))]
const BUDGET: usize = 512 << 20;

/// A picture, or why there is none, once decoded.
type Slot = Arc<OnceLock<Option<Arc<Pixmap>>>>;

struct Entry {
    slot: Slot,
    /// Decoded bytes counted in the budget; 0 while being decoded.
    size: usize,
    last_use: u64,
}

#[derive(Default)]
struct Cache {
    map: HashMap<u64, Entry>,
    bytes: usize,
    tick: u64,
}

impl Cache {
    /// The slot of `key`, a new empty one when it has none.
    fn slot(&mut self, key: u64) -> Slot {
        self.tick += 1;
        let tick = self.tick;
        let e = self.map.entry(key).or_insert_with(|| Entry {
            slot: Slot::default(),
            size: 0,
            last_use: tick,
        });
        e.last_use = tick;
        e.slot.clone()
    }

    /// Count the decoded picture of `slot` under `key`, dropping the least
    /// recently used pictures until the cache fits `budget`; a picture
    /// larger than half the budget is not kept.
    fn decoded(&mut self, key: u64, slot: &Slot, budget: usize) {
        let Some(e) = self.map.get_mut(&key) else {
            return;
        };
        if !Arc::ptr_eq(&e.slot, slot) || e.size != 0 {
            return;
        }
        let size = match slot.get() {
            Some(Some(img)) => img.data().len(),
            _ => return,
        };
        if size > budget / 2 {
            self.map.remove(&key);
            return;
        }
        e.size = size;
        self.bytes += size;
        while self.bytes > budget {
            let oldest = self
                .map
                .iter()
                .filter(|(_, e)| e.size > 0)
                .min_by_key(|(_, e)| e.last_use)
                .map(|(&k, _)| k);
            let Some(gone) = oldest.and_then(|k| self.map.remove(&k)) else {
                break;
            };
            self.bytes -= gone.size;
        }
    }
}

fn cache() -> std::sync::MutexGuard<'static, Cache> {
    static CACHE: OnceLock<Mutex<Cache>> = OnceLock::new();
    CACHE
        .get_or_init(|| Mutex::new(Cache::default()))
        .lock()
        .unwrap_or_else(|e| e.into_inner())
}

/// A fingerprint of `png`: its length and bytes taken from its start, its
/// end (the last chunks and their checksums) and evenly in between.
pub(crate) fn fingerprint(png: &[u8]) -> u64 {
    let mut h = std::collections::hash_map::DefaultHasher::new();
    let n = png.len();
    n.hash(&mut h);
    let mut take = |at: usize, len: usize| {
        png.get(at.min(n)..at.saturating_add(len).min(n))
            .hash(&mut h);
    };
    take(0, 64);
    take(n.saturating_sub(64), 64);
    for i in 1..32 {
        take(n / 32 * i, 32);
    }
    h.finish()
}

/// The picture of `png`, decoded once and then kept.
pub(crate) fn decode(png: &[u8]) -> Option<Arc<Pixmap>> {
    decode_in(png, BUDGET)
}

fn decode_in(png: &[u8], budget: usize) -> Option<Arc<Pixmap>> {
    let key = fingerprint(png);
    made_once(key, budget, || {
        #[cfg(test)]
        count_decode(key);
        if let Some((w, h, _, pixels)) = tracedraw_core::bitmap_warp::parse_tdrw(png) {
            let size = tiny_skia::IntSize::from_wh(w, h)?;
            return Pixmap::from_vec(pixels.to_vec(), size).map(Arc::new);
        }
        Pixmap::decode_png(png).ok().map(Arc::new)
    })
}

/// The picture under `key`, made by `make` once and then kept (other
/// threads asking meanwhile wait for that result).
fn made_once(
    key: u64,
    budget: usize,
    make: impl FnOnce() -> Option<Arc<Pixmap>>,
) -> Option<Arc<Pixmap>> {
    let slot = cache().slot(key);
    if let Some(done) = slot.get() {
        return done.clone();
    }
    // Made outside the lock; a thread that asks meanwhile waits here.
    let img = slot.get_or_init(make).clone();
    cache().decoded(key, &slot, budget);
    img
}

/// Deepest reduced level kept: 1/4096 of the picture's sides.
pub(crate) const MAX_LEVEL: u32 = 12;

/// The picture of `png` reduced `level` times to half its width and
/// height (each pixel the average of the four beneath it; level 0 is the
/// picture itself), made once and kept in the same budget as the
/// decoded pictures. A picture drawn much smaller than its pixels is
/// drawn from the level nearest its size: sampling the full picture
/// there picks a few scattered pixels, so it looked noisy and broken
/// up, and it reads far more memory per drawn pixel (#853). Levels a
/// view no longer uses go first when memory runs short, the full
/// picture too.
pub(crate) fn decode_level(png: &[u8], level: u32) -> Option<Arc<Pixmap>> {
    let level = level.min(MAX_LEVEL);
    if level == 0 {
        return decode(png);
    }
    let mut h = std::collections::hash_map::DefaultHasher::new();
    (fingerprint(png), level).hash(&mut h);
    made_once(h.finish(), BUDGET, || {
        // Fast zero-copy path for TDRW raw premultiplied RGBA buffers:
        // directly downsample from the source slice in a single multi-threaded
        // pass without cloning the full-resolution bitmap or intermediate levels.
        if let Some((sw, sh, _, pixels)) = tracedraw_core::bitmap_warp::parse_tdrw(png) {
            return downsample_tdrw_direct(sw, sh, pixels, level).map(Arc::new);
        }
        let above = decode_level(png, level - 1)?;
        if above.width() <= 1 && above.height() <= 1 {
            return Some(above);
        }
        halve(&above).map(Arc::new)
    })
}

/// Directly box-downsample a `TDRW` premultiplied RGBA slice by `2^level`
/// in one sequential-read, optionally multi-threaded pass.
/// Output dimensions match `level` consecutive `halve()` calls (`div_ceil(2^level)`).
fn downsample_tdrw_direct(sw: u32, sh: u32, pixels: &[u8], level: u32) -> Option<Pixmap> {
    let sw = sw as usize;
    let sh = sh as usize;
    if sw == 0 || sh == 0 {
        return None;
    }
    let step = 1usize << level;
    let out_w = sw.div_ceil(step).max(1);
    let out_h = sh.div_ceil(step).max(1);
    let mut out = Pixmap::new(out_w as u32, out_h as u32)?;
    let src_stride = sw * 4;
    let dst_stride = out_w * 4;
    let full_w = sw / step;
    let rem_w = sw - full_w * step;
    let shift_full = 2 * level;
    let half_full = 1u32 << (shift_full - 1);

    let process_rows = |y_start: usize, y_end: usize, dst_band: &mut [u8]| {
        let mut acc = vec![[0u32; 4]; out_w];
        for (local_y, y) in (y_start..y_end).enumerate() {
            acc.fill([0u32; 4]);
            let sy0 = y * step;
            let sy1 = (sy0 + step).min(sh);
            let bh = sy1 - sy0;
            for sy in sy0..sy1 {
                let row = &pixels[sy * src_stride..(sy + 1) * src_stride];
                for x in 0..full_w {
                    let base = x * step * 4;
                    let block = &row[base..base + step * 4];
                    let (mut r, mut g, mut b, mut a) = (0u32, 0u32, 0u32, 0u32);
                    for px in block.chunks_exact(4) {
                        r += px[0] as u32;
                        g += px[1] as u32;
                        b += px[2] as u32;
                        a += px[3] as u32;
                    }
                    let slot = &mut acc[x];
                    slot[0] += r;
                    slot[1] += g;
                    slot[2] += b;
                    slot[3] += a;
                }
                if rem_w > 0 {
                    let base = full_w * step * 4;
                    let block = &row[base..base + rem_w * 4];
                    let (mut r, mut g, mut b, mut a) = (0u32, 0u32, 0u32, 0u32);
                    for px in block.chunks_exact(4) {
                        r += px[0] as u32;
                        g += px[1] as u32;
                        b += px[2] as u32;
                        a += px[3] as u32;
                    }
                    let slot = &mut acc[full_w];
                    slot[0] += r;
                    slot[1] += g;
                    slot[2] += b;
                    slot[3] += a;
                }
            }
            let dst = &mut dst_band[local_y * dst_stride..(local_y + 1) * dst_stride];
            if bh == step {
                for x in 0..full_w {
                    let o = x * 4;
                    let s = acc[x];
                    dst[o] = ((s[0] + half_full) >> shift_full) as u8;
                    dst[o + 1] = ((s[1] + half_full) >> shift_full) as u8;
                    dst[o + 2] = ((s[2] + half_full) >> shift_full) as u8;
                    dst[o + 3] = ((s[3] + half_full) >> shift_full) as u8;
                }
            } else {
                let cnt = (step * bh) as u32;
                let half = cnt / 2;
                for x in 0..full_w {
                    let o = x * 4;
                    let s = acc[x];
                    dst[o] = ((s[0] + half) / cnt) as u8;
                    dst[o + 1] = ((s[1] + half) / cnt) as u8;
                    dst[o + 2] = ((s[2] + half) / cnt) as u8;
                    dst[o + 3] = ((s[3] + half) / cnt) as u8;
                }
            }
            if rem_w > 0 {
                let cnt = (rem_w * bh) as u32;
                let half = cnt / 2;
                let o = full_w * 4;
                let s = acc[full_w];
                dst[o] = ((s[0] + half) / cnt) as u8;
                dst[o + 1] = ((s[1] + half) / cnt) as u8;
                dst[o + 2] = ((s[2] + half) / cnt) as u8;
                dst[o + 3] = ((s[3] + half) / cnt) as u8;
            }
        }
    };

    #[cfg(not(target_arch = "wasm32"))]
    let used_parallel = if sw.saturating_mul(sh) >= 1_000_000 && out_h >= 16 {
        let threads = std::thread::available_parallelism()
            .map(|n| n.get())
            .unwrap_or(1)
            .min(12)
            .min(out_h / 4);
        if threads > 1 {
            let rows_per = out_h.div_ceil(threads);
            let mut rest = out.data_mut();
            std::thread::scope(|sc| {
                let mut y0 = 0usize;
                while y0 < out_h {
                    let y1 = (y0 + rows_per).min(out_h);
                    let take = (y1 - y0) * dst_stride;
                    let (band, tail) = rest.split_at_mut(take);
                    rest = tail;
                    let sy0 = y0;
                    let sy1 = y1;
                    sc.spawn(move || process_rows(sy0, sy1, band));
                    y0 = y1;
                }
            });
            true
        } else {
            false
        }
    } else {
        false
    };
    #[cfg(target_arch = "wasm32")]
    let used_parallel = false;

    if !used_parallel {
        process_rows(0, out_h, out.data_mut());
    }
    Some(out)
}

/// `src` at half its width and height (rounded up), each pixel the
/// average of the (up to) four beneath it. Premultiplied colours average
/// to premultiplied colours.
pub(crate) fn halve(src: &Pixmap) -> Option<Pixmap> {
    let (sw, sh) = (src.width() as usize, src.height() as usize);
    let (w, h) = (sw.div_ceil(2).max(1), sh.div_ceil(2).max(1));
    let mut out = Pixmap::new(w as u32, h as u32)?;
    let from = src.data();
    let to = out.data_mut();
    let row_bytes = sw * 4;
    let out_row_bytes = w * 4;
    let even_w = sw / 2;
    let odd_x = sw & 1 == 1;
    for y in 0..h {
        let r0 = &from[(2 * y) * row_bytes..(2 * y + 1) * row_bytes];
        let y1 = (2 * y + 1).min(sh - 1);
        let r1 = &from[y1 * row_bytes..(y1 + 1) * row_bytes];
        let dst = &mut to[y * out_row_bytes..(y + 1) * out_row_bytes];
        for x in 0..even_w {
            let s0 = x * 8;
            let o = x * 4;
            dst[o] = ((r0[s0] as u32 + r0[s0 + 4] as u32 + r1[s0] as u32 + r1[s0 + 4] as u32 + 2) >> 2) as u8;
            dst[o + 1] = ((r0[s0 + 1] as u32 + r0[s0 + 5] as u32 + r1[s0 + 1] as u32 + r1[s0 + 5] as u32 + 2) >> 2) as u8;
            dst[o + 2] = ((r0[s0 + 2] as u32 + r0[s0 + 6] as u32 + r1[s0 + 2] as u32 + r1[s0 + 6] as u32 + 2) >> 2) as u8;
            dst[o + 3] = ((r0[s0 + 3] as u32 + r0[s0 + 7] as u32 + r1[s0 + 3] as u32 + r1[s0 + 7] as u32 + 2) >> 2) as u8;
        }
        if odd_x {
            let s = even_w * 8;
            let o = even_w * 4;
            dst[o] = ((r0[s] as u32 + r1[s] as u32 + 1) >> 1) as u8;
            dst[o + 1] = ((r0[s + 1] as u32 + r1[s + 1] as u32 + 1) >> 1) as u8;
            dst[o + 2] = ((r0[s + 2] as u32 + r1[s + 2] as u32 + 1) >> 1) as u8;
            dst[o + 3] = ((r0[s + 3] as u32 + r1[s + 3] as u32 + 1) >> 1) as u8;
        }
    }
    Some(out)
}

#[cfg(test)]
static DECODES: Mutex<Option<HashMap<u64, usize>>> = Mutex::new(None);

#[cfg(test)]
fn count_decode(key: u64) {
    if let Ok(mut d) = DECODES.lock() {
        *d.get_or_insert_with(HashMap::new).entry(key).or_default() += 1;
    }
}

/// How often the picture of `png` was decoded, for tests.
#[cfg(test)]
pub(crate) fn decodes_of(png: &[u8]) -> usize {
    DECODES
        .lock()
        .ok()
        .and_then(|d| d.as_ref()?.get(&fingerprint(png)).copied())
        .unwrap_or(0)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn png(w: u32, h: u32, shade: u8) -> Vec<u8> {
        let mut p = Pixmap::new(w, h).expect("pixmap");
        p.fill(tiny_skia::Color::from_rgba8(shade, 0, 0, 255));
        p.encode_png().expect("png")
    }

    #[test]
    fn a_picture_is_decoded_once() {
        let a = png(4, 4, 10);
        let b = png(4, 4, 200);
        let first = decode(&a).expect("decoded");
        let again = decode(&a).expect("decoded");
        assert!(Arc::ptr_eq(&first, &again));
        let other = decode(&b).expect("decoded");
        assert!(!Arc::ptr_eq(&first, &other));
        assert_eq!(other.pixel(0, 0).map(|p| p.red()), Some(200));
        assert!(decode(b"not a png").is_none());
        assert!(decode(b"not a png").is_none());
        assert_ne!(fingerprint(&a), fingerprint(&b));
        assert_ne!(fingerprint(&[]), fingerprint(&[0]));
    }

    /// Threads asking for one picture at once share a single decode.
    #[test]
    fn threads_share_one_decode() {
        let a = png(64, 64, 77);
        let all: Vec<Arc<Pixmap>> = std::thread::scope(|sc| {
            let hs: Vec<_> = (0..8).map(|_| sc.spawn(|| decode(&a))).collect();
            hs.into_iter()
                .filter_map(|h| h.join().ok().flatten())
                .collect()
        });
        assert_eq!(all.len(), 8);
        assert_eq!(decodes_of(&a), 1);
        assert!(all.iter().all(|p| Arc::ptr_eq(p, &all[0])));
    }

    /// Each level halves the sides (rounded up) and averages the pixels:
    /// a one-pixel checkerboard turns an even grey.
    #[test]
    fn reduced_levels_average_the_pixels() {
        let mut p = Pixmap::new(9, 4).expect("pixmap");
        for (i, px) in p.data_mut().chunks_mut(4).enumerate() {
            let (x, y) = (i % 9, i / 9);
            let v = if (x + y) % 2 == 0 { 255 } else { 0 };
            px.copy_from_slice(&[v, v, v, 255]);
        }
        let png = p.encode_png().expect("png");
        let one = decode_level(&png, 1).expect("level 1");
        assert_eq!((one.width(), one.height()), (5, 2));
        let c = one.pixel(1, 1).expect("pixel");
        assert!((126..=129).contains(&c.red()), "{c:?}");
        assert_eq!(c.alpha(), 255);
        let deep = decode_level(&png, 40).expect("deepest");
        assert_eq!((deep.width(), deep.height()), (1, 1));
        assert!(Arc::ptr_eq(&one, &decode_level(&png, 1).expect("kept")));
        assert!(Arc::ptr_eq(
            &decode(&png).expect("decoded"),
            &decode_level(&png, 0).expect("level 0")
        ));
    }

    #[test]
    fn the_oldest_pictures_go_past_the_budget() {
        let mut c = Cache::default();
        let put = |c: &mut Cache, key, shade| {
            let slot = c.slot(key);
            let img = Pixmap::decode_png(&png(8, 8, shade)).expect("png");
            let _ = slot.set(Some(Arc::new(img)));
            c.decoded(key, &slot, 600);
        };
        let has = |c: &mut Cache, key| c.map.get(&key).is_some_and(|e| e.size > 0);
        // 256 bytes each, a budget of 600: two fit.
        put(&mut c, 1, 1);
        put(&mut c, 2, 2);
        c.slot(1); // 1 is now newer than 2
        put(&mut c, 3, 3);
        assert!(!has(&mut c, 2));
        assert!(has(&mut c, 1) && has(&mut c, 3));
        assert_eq!(c.bytes, 512);
        // Counted once however often it is reported.
        let slot = c.slot(3);
        c.decoded(3, &slot, 600);
        assert_eq!(c.bytes, 512);
        // Too large for the budget: not kept.
        let slot = c.slot(4);
        let _ = slot.set(Some(Arc::new(
            Pixmap::decode_png(&png(16, 16, 4)).expect("png"),
        )));
        c.decoded(4, &slot, 600);
        assert!(!c.map.contains_key(&4));
        assert_eq!(c.bytes, 512);
    }
}
