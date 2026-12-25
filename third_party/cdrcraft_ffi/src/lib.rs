use std::ffi::c_void;
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::slice;
use std::sync::Once;

use tracedraw_core::Document;

static TEXT_INIT: Once = Once::new();

fn ensure_text_installed() {
    TEXT_INIT.call_once(|| {
        tracedraw_text::install();
    });
}

pub struct CdrCraftDoc {
    doc: Document,
    version: u16,
    page_areas: std::sync::Mutex<Vec<Option<Option<tracedraw_core::geometry::Rect>>>>,
}

impl CdrCraftDoc {
    fn new(doc: Document, version: u16) -> Self {
        let pages = doc.pages.len();
        Self {
            doc,
            version,
            page_areas: std::sync::Mutex::new(vec![None; pages]),
        }
    }

    fn cached_page_area(&self, page_index: usize) -> Option<tracedraw_core::geometry::Rect> {
        if let Ok(guard) = self.page_areas.lock() {
            if let Some(Some(cached)) = guard.get(page_index) {
                return *cached;
            }
        }
        let area = page_content_area(&self.doc, page_index);
        if let Ok(mut guard) = self.page_areas.lock() {
            if let Some(slot) = guard.get_mut(page_index) {
                *slot = Some(area);
            }
        }
        area
    }
}

#[no_mangle]
pub unsafe extern "C" fn cdrcraft_warmup_fonts() {
    let _ = catch_unwind(AssertUnwindSafe(|| {
        ensure_text_installed();
        let _ = tracedraw_text::fonts();
    }));
}

fn alloc_boxed_bytes(mut bytes: Vec<u8>) -> (*mut u8, usize) {
    let len = bytes.len();
    if len == 0 {
        return (std::ptr::null_mut(), 0);
    }
    bytes.shrink_to_fit();
    let boxed = bytes.into_boxed_slice();
    let ptr = Box::into_raw(boxed) as *mut u8;
    (ptr, len)
}

#[no_mangle]
pub unsafe extern "C" fn cdrcraft_open_cdr(
    data: *const u8,
    len: usize,
    out_doc: *mut *mut CdrCraftDoc,
) -> i32 {
    if data.is_null() || len == 0 || out_doc.is_null() {
        return -1;
    }
    *out_doc = std::ptr::null_mut();

    let res = catch_unwind(AssertUnwindSafe(|| {
        ensure_text_installed();
        let bytes = slice::from_raw_parts(data, len);
        match tracedraw_cdr::open_bytes_fast(bytes, "QuickView") {
            Ok((doc, report)) => {
                if doc.pages.is_empty() {
                    return -2;
                }
                if !doc.fonts.is_empty() {
                    tracedraw_text::fonts().add_document_fonts(&doc.fonts);
                }
                let ver = report.version.map_or(0, |v| v.0);
                let boxed = Box::new(CdrCraftDoc::new(doc, ver));
                *out_doc = Box::into_raw(boxed);
                0
            }
            Err(_) => -3,
        }
    }));

    res.unwrap_or(-99)
}

#[no_mangle]
pub unsafe extern "C" fn cdrcraft_open_eps(
    data: *const u8,
    len: usize,
    out_doc: *mut *mut CdrCraftDoc,
) -> i32 {
    if data.is_null() || len == 0 || out_doc.is_null() {
        return -1;
    }
    *out_doc = std::ptr::null_mut();

    let res = catch_unwind(AssertUnwindSafe(|| {
        ensure_text_installed();
        let bytes = slice::from_raw_parts(data, len);
        let mut id_src = tracedraw_core::id::IdSource::default();
        let Ok(imported) = tracedraw_io::eps_import::parse(bytes, &mut id_src) else {
            return -2;
        };
        let pages = imported.pages();
        if pages.is_empty() {
            return -3;
        }
        let first = pages[0].1;
        let mut doc = Document::new("QuickView", first);
        let mut ids = doc.ids().clone();
        for (i, (shapes, size)) in pages.into_iter().enumerate() {
            if i == 0 {
                doc.pages[0].layers[0].shapes = shapes;
            } else {
                let mut layer = tracedraw_core::Layer::new(ids.layer(), "Layer 1");
                layer.shapes = shapes;
                let mut page = tracedraw_core::Page {
                    id: ids.page(),
                    name: format!("Page {}", i + 1),
                    size,
                    layers: vec![layer],
                    guides: Vec::new(),
                    background: None,
                };
                doc.pages.push(page);
            }
        }
        if !doc.fonts.is_empty() {
            tracedraw_text::fonts().add_document_fonts(&doc.fonts);
        }
        let boxed = Box::new(CdrCraftDoc::new(doc, 0));
        *out_doc = Box::into_raw(boxed);
        0
    }));

    res.unwrap_or(-99)
}

#[no_mangle]
pub unsafe extern "C" fn cdrcraft_get_page_count(doc: *const CdrCraftDoc) -> usize {
    if doc.is_null() {
        return 0;
    }
    catch_unwind(AssertUnwindSafe(|| (&*doc).doc.pages.len())).unwrap_or(0)
}

#[no_mangle]
pub unsafe extern "C" fn cdrcraft_get_cdr_version(doc: *const CdrCraftDoc) -> i32 {
    if doc.is_null() {
        return 0;
    }
    catch_unwind(AssertUnwindSafe(|| i32::from((&*doc).version))).unwrap_or(0)
}

fn ensure_png_shape(shape: &mut tracedraw_core::Shape) {
    match &mut shape.kind {
        tracedraw_core::ShapeKind::Bitmap { png, .. } => {
            if let Some((w, h, rgba)) = tracedraw_core::bitmap_warp::decode_rgba(png) {
                if png.starts_with(tracedraw_core::bitmap_warp::TDRW_MAGIC) {
                    if let Some(encoded) = tracedraw_core::bitmap_warp::encode_rgba(w, h, &rgba) {
                        *png = encoded.into();
                    }
                }
            }
        }
        tracedraw_core::ShapeKind::Group { children } => {
            for c in children.iter_mut() {
                ensure_png_shape(c);
            }
        }
        tracedraw_core::ShapeKind::ClipFrame { frame, contents } => {
            ensure_png_shape(frame);
            for c in contents.iter_mut() {
                ensure_png_shape(c);
            }
        }
        _ => {}
    }
}

fn page_has_tdrw(page: &tracedraw_core::Page) -> bool {
    fn shape_has(s: &tracedraw_core::Shape) -> bool {
        match &s.kind {
            tracedraw_core::ShapeKind::Bitmap { png, .. } => {
                png.starts_with(tracedraw_core::bitmap_warp::TDRW_MAGIC)
            }
            tracedraw_core::ShapeKind::Group { children } => children.iter().any(shape_has),
            tracedraw_core::ShapeKind::ClipFrame { frame, contents } => {
                shape_has(frame) || contents.iter().any(shape_has)
            }
            _ => false,
        }
    }
    page.layers.iter().any(|l| l.shapes.iter().any(shape_has))
}

#[no_mangle]
pub unsafe extern "C" fn cdrcraft_export_page_svg(
    doc: *const CdrCraftDoc,
    page_index: usize,
    out_utf8: *mut *mut i8,
    out_len: *mut usize,
) -> i32 {
    if doc.is_null() || out_utf8.is_null() || out_len.is_null() {
        return -1;
    }
    *out_utf8 = std::ptr::null_mut();
    *out_len = 0;

    let res = catch_unwind(AssertUnwindSafe(|| {
        let d = &(&*doc).doc;
        if page_index >= d.pages.len() {
            return -2;
        }
        let mut svg = if page_has_tdrw(&d.pages[page_index]) {
            let mut cloned = d.clone();
            for layer in &mut cloned.pages[page_index].layers {
                for s in &mut layer.shapes {
                    ensure_png_shape(s);
                }
            }
            tracedraw_io::svg::page_to_svg(&cloned, page_index)
        } else {
            tracedraw_io::svg::page_to_svg(d, page_index)
        };
        if svg.is_empty() {
            return -3;
        }
        // Normalize tracedraw's mm-unit <svg width="Wmm" height="Hmm" viewBox="0 0 W H">
        // into 96-DPI pixel coordinates so resvg/D2D/crop-box all share an exact 1:1
        // unitless pixel coordinate space without mm-vs-px distortion or missed crops.
        if let Some(tag_end) = svg.find('>') {
            let page = &d.pages[page_index];
            const MM_TO_PX: f64 = 96.0 / 25.4;
            let px_w = (page.size.width * MM_TO_PX).max(1.0);
            let px_h = (page.size.height * MM_TO_PX).max(1.0);
            if let Some(close_pos) = svg.rfind("</svg>") {
                let body = &svg[tag_end + 1..close_pos];
                let mut normalized = String::with_capacity(svg.len() + 128);
                use std::fmt::Write as _;
                let _ = write!(
                    normalized,
                    "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"{px_w:.3}\" height=\"{px_h:.3}\" viewBox=\"0 0 {px_w:.3} {px_h:.3}\"><g transform=\"scale({MM_TO_PX:.12})\">"
                );
                normalized.push_str(body);
                normalized.push_str("</g></svg>");
                svg = normalized;
            }
        }
        let (ptr, len) = alloc_boxed_bytes(svg.into_bytes());
        *out_utf8 = ptr as *mut i8;
        *out_len = len;
        0
    }));

    res.unwrap_or(-99)
}

#[no_mangle]
pub unsafe extern "C" fn cdrcraft_render_page_rgba(
    doc: *const CdrCraftDoc,
    page_index: usize,
    max_long_px: u32,
    out_rgba: *mut *mut u8,
    out_w: *mut u32,
    out_h: *mut u32,
) -> i32 {
    if doc.is_null() || out_rgba.is_null() || out_w.is_null() || out_h.is_null() || max_long_px == 0 {
        return -1;
    }
    *out_rgba = std::ptr::null_mut();
    *out_w = 0;
    *out_h = 0;

    let res = catch_unwind(AssertUnwindSafe(|| {
        let d = &(&*doc).doc;
        let Some(page) = d.pages.get(page_index) else {
            return -2;
        };
        let Some(pixmap) = tracedraw_render::render_whole_page_image(d, page.id, f64::from(max_long_px)) else {
            return -3;
        };
        let w = pixmap.width();
        let h = pixmap.height();
        let mut rgba = pixmap.take();
        // tiny-skia Pixmap stores premultiplied RGBA; convert to straight RGBA8888.
        for px in rgba.chunks_exact_mut(4) {
            let a = px[3];
            if a == 0 {
                px[0] = 0;
                px[1] = 0;
                px[2] = 0;
            } else if a < 255 {
                let a_u16 = u16::from(a);
                px[0] = ((u16::from(px[0]) * 255 + a_u16 / 2) / a_u16).min(255) as u8;
                px[1] = ((u16::from(px[1]) * 255 + a_u16 / 2) / a_u16).min(255) as u8;
                px[2] = ((u16::from(px[2]) * 255 + a_u16 / 2) / a_u16).min(255) as u8;
            }
        }

        // Auto-crop surrounding white/transparent margins so artwork centers & fills view.
        let mut min_x = w;
        let mut min_y = h;
        let mut max_x = 0u32;
        let mut max_y = 0u32;
        for y in 0..h {
            let row = (y as usize) * (w as usize) * 4;
            for x in 0..w {
                let idx = row + (x as usize) * 4;
                let a = rgba[idx + 3];
                let is_bg = a <= 8 || (rgba[idx] >= 250 && rgba[idx + 1] >= 250 && rgba[idx + 2] >= 250);
                if !is_bg {
                    if x < min_x { min_x = x; }
                    if x > max_x { max_x = x; }
                    if y < min_y { min_y = y; }
                    if y > max_y { max_y = y; }
                }
            }
        }

        if max_x >= min_x && max_y >= min_y {
            let cw = max_x - min_x + 1;
            let ch = max_y - min_y + 1;
            if cw < w.saturating_mul(92) / 100 || ch < h.saturating_mul(92) / 100 {
                let pad = (cw.max(ch) / 33).max(4);
                let cx0 = min_x.saturating_sub(pad);
                let cy0 = min_y.saturating_sub(pad);
                let cx1 = (max_x + 1 + pad).min(w);
                let cy1 = (max_y + 1 + pad).min(h);
                let out_cw = cx1 - cx0;
                let out_ch = cy1 - cy0;
                let mut cropped = Vec::with_capacity((out_cw as usize) * (out_ch as usize) * 4);
                for y in cy0..cy1 {
                    let start = ((y as usize) * (w as usize) + (cx0 as usize)) * 4;
                    let end = start + (out_cw as usize) * 4;
                    cropped.extend_from_slice(&rgba[start..end]);
                }
                let (ptr, _) = alloc_boxed_bytes(cropped);
                *out_rgba = ptr;
                *out_w = out_cw;
                *out_h = out_ch;
                return 0;
            }
        }

        let (ptr, _) = alloc_boxed_bytes(rgba);
        *out_rgba = ptr;
        *out_w = w;
        *out_h = h;
        0
    }));

    res.unwrap_or(-99)
}

fn page_content_area(d: &Document, page_index: usize) -> Option<tracedraw_core::geometry::Rect> {
    let page = d.pages.get(page_index)?;
    d.content_bounds(page.id)
        .ok()
        .flatten()
        .filter(|b| {
            [b.x0, b.y0, b.x1, b.y1].iter().all(|v| v.is_finite())
                && b.width() > 0.0
                && b.height() > 0.0
        })
        .map(|b| {
            let pad = b.width().max(b.height()) * 0.03;
            b.inflate(pad, pad)
        })
        .or_else(|| tracedraw_render::whole_page_area(d, page.id))
}

#[no_mangle]
pub unsafe extern "C" fn cdrcraft_render_page_bgra(
    doc: *const CdrCraftDoc,
    page_index: usize,
    max_long_px: u32,
    out_bgra: *mut *mut u8,
    out_w: *mut u32,
    out_h: *mut u32,
) -> i32 {
    if doc.is_null() || out_bgra.is_null() || out_w.is_null() || out_h.is_null() || max_long_px == 0 {
        return -1;
    }
    *out_bgra = std::ptr::null_mut();
    *out_w = 0;
    *out_h = 0;

    let res = catch_unwind(AssertUnwindSafe(|| {
        let holder = &*doc;
        let d = &holder.doc;
        let Some(page) = d.pages.get(page_index) else {
            return -2;
        };
        let Some(area) = holder.cached_page_area(page_index) else {
            return -3;
        };
        let longest = area.width().max(area.height());
        if !(longest.is_finite() && longest > 0.0) {
            return -3;
        }
        let dpi = f64::from(max_long_px) * 25.4 / longest;
        let Some((w, h, buf)) = tracedraw_render::render_area_bgra(d, page.id, area, dpi) else {
            return -4;
        };
        let (ptr, _) = alloc_boxed_bytes(buf);
        *out_bgra = ptr;
        *out_w = w;
        *out_h = h;
        0
    }));

    res.unwrap_or(-99)
}

#[no_mangle]
pub unsafe extern "C" fn cdrcraft_render_region_bgra(
    doc: *const CdrCraftDoc,
    page_index: usize,
    u0: f64,
    v0: f64,
    u1: f64,
    v1: f64,
    target_w: u32,
    target_h: u32,
    out_bgra: *mut *mut u8,
    out_w: *mut u32,
    out_h: *mut u32,
) -> i32 {
    if doc.is_null()
        || out_bgra.is_null()
        || out_w.is_null()
        || out_h.is_null()
        || target_w == 0
        || target_h == 0
    {
        return -1;
    }
    *out_bgra = std::ptr::null_mut();
    *out_w = 0;
    *out_h = 0;

    let res = catch_unwind(AssertUnwindSafe(|| {
        let holder = &*doc;
        let d = &holder.doc;
        let Some(page) = d.pages.get(page_index) else {
            return -2;
        };
        let Some(area) = holder.cached_page_area(page_index) else {
            return -3;
        };
        if u1 <= u0 || v1 <= v0 || !u0.is_finite() || !v0.is_finite() || !u1.is_finite() || !v1.is_finite() {
            return -3;
        }

        // Do NOT clamp [u0, v0, u1, v1] to [0, 1]: CdrViewportGeometry adds
        // margin outside the content bounds, and render_area_bgra naturally
        // fills out-of-bounds areas with white so viewX/Y/W/H match 1:1.
        // Screen/SVG Y goes top->bottom (v0..v1); TraceDraw page Y goes bottom->top.
        let sub_x0 = area.x0 + area.width() * u0;
        let sub_x1 = area.x0 + area.width() * u1;
        let sub_y0 = area.y1 - area.height() * v1;
        let sub_y1 = area.y1 - area.height() * v0;
        let sub = tracedraw_core::geometry::Rect::new(sub_x0, sub_y0, sub_x1, sub_y1);
        if !(sub.width() > 0.0 && sub.height() > 0.0) {
            return -3;
        }
        let dpi_x = f64::from(target_w) * 25.4 / sub.width();
        let dpi_y = f64::from(target_h) * 25.4 / sub.height();
        let mut dpi = 0.5 * (dpi_x + dpi_y);
        // Keep within render_area_bgra's 8192px cap uniformly so aspect ratio never skews.
        let max_zoom = (8192.0 / sub.width()).min(8192.0 / sub.height());
        if dpi / 25.4 > max_zoom {
            dpi = max_zoom * 25.4;
        }
        if !(dpi.is_finite() && dpi > 0.0) {
            return -3;
        }
        let Some((w, h, buf)) = tracedraw_render::render_area_bgra(d, page.id, sub, dpi) else {
            return -4;
        };
        let (ptr, _) = alloc_boxed_bytes(buf);
        *out_bgra = ptr;
        *out_w = w;
        *out_h = h;
        0
    }));

    res.unwrap_or(-99)
}

#[no_mangle]
pub unsafe extern "C" fn cdrcraft_free_bytes(ptr: *mut c_void, len: usize) {
    if ptr.is_null() || len == 0 {
        return;
    }
    let _ = catch_unwind(AssertUnwindSafe(|| {
        let slice_ptr = std::ptr::slice_from_raw_parts_mut(ptr as *mut u8, len);
        let _ = Box::from_raw(slice_ptr);
    }));
}

#[no_mangle]
pub unsafe extern "C" fn cdrcraft_close_doc(doc: *mut CdrCraftDoc) {
    if doc.is_null() {
        return;
    }
    let _ = catch_unwind(AssertUnwindSafe(|| {
        let _ = Box::from_raw(doc);
    }));
}
