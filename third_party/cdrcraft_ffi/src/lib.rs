use std::ffi::c_void;
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::slice;

use tracedraw_core::Document;

pub struct CdrCraftDoc {
    doc: Document,
    version: u16,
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
        let bytes = slice::from_raw_parts(data, len);
        match tracedraw_cdr::open_bytes(bytes, "QuickView") {
            Ok((doc, report)) => {
                if doc.pages.is_empty() {
                    return -2;
                }
                let ver = report.version.map_or(0, |v| v.0);
                let boxed = Box::new(CdrCraftDoc { doc, version: ver });
                *out_doc = Box::into_raw(boxed);
                0
            }
            Err(_) => -3,
        }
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
        let svg = tracedraw_io::svg::page_to_svg(d, page_index);
        if svg.is_empty() {
            return -3;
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
        let (ptr, _) = alloc_boxed_bytes(rgba);
        *out_rgba = ptr;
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
