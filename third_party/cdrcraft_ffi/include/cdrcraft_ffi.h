#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CdrCraftDoc CdrCraftDoc;

/// Parse a .cdr file from an in-memory buffer.
/// Returns 0 on success, non-zero on failure.
int cdrcraft_open_cdr(const uint8_t* data, size_t len, CdrCraftDoc** out_doc);

/// Parse an EPS / PostScript / legacy .ai file from an in-memory buffer.
/// Returns 0 on success, non-zero on failure.
int cdrcraft_open_eps(const uint8_t* data, size_t len, CdrCraftDoc** out_doc);

/// Return the number of pages in the parsed document.
size_t cdrcraft_get_page_count(const CdrCraftDoc* doc);

/// Return the detected CDR version (e.g. 14, 17, 26), or 0 if unknown.
int cdrcraft_get_cdr_version(const CdrCraftDoc* doc);

/// Export a single page to UTF-8 SVG XML.
/// Caller must free *out_utf8 via cdrcraft_free_bytes(*out_utf8, *out_len).
/// Returns 0 on success, non-zero on failure.
int cdrcraft_export_page_svg(const CdrCraftDoc* doc,
                             size_t page_index,
                             char** out_utf8,
                             size_t* out_len);

/// Rasterize a single page into straight RGBA8888 pixels.
/// Caller must free *out_rgba via cdrcraft_free_bytes(*out_rgba, (size_t)(*out_w) * (*out_h) * 4).
/// Returns 0 on success, non-zero on failure.
int cdrcraft_render_page_rgba(const CdrCraftDoc* doc,
                              size_t page_index,
                              uint32_t max_long_px,
                              uint8_t** out_rgba,
                              uint32_t* out_w,
                              uint32_t* out_h);

/// Native high-speed rasterization to opaque BGRA8888 (Direct2D native),
/// auto-cropped to content bounds with comfortable padding.
/// Caller must free *out_bgra via cdrcraft_free_bytes(*out_bgra, (size_t)(*out_w) * (*out_h) * 4).
/// Returns 0 on success, non-zero on failure.
int cdrcraft_render_page_bgra(const CdrCraftDoc* doc,
                              size_t page_index,
                              uint32_t max_long_px,
                              uint8_t** out_bgra,
                              uint32_t* out_w,
                              uint32_t* out_h);

/// Render a normalized sub-region [u0, v0, u1, v1] (top-left origin, in 0..1)
/// of the page's content area into an opaque BGRA8888 buffer of target_w x target_h.
/// Returns 0 on success, non-zero on failure.
int cdrcraft_render_region_bgra(const CdrCraftDoc* doc,
                                size_t page_index,
                                double u0,
                                double v0,
                                double u1,
                                double v1,
                                uint32_t target_w,
                                uint32_t target_h,
                                uint8_t** out_bgra,
                                uint32_t* out_w,
                                uint32_t* out_h);

/// Free a byte buffer returned by cdrcraft_export_page_svg or cdrcraft_render_page_rgba.
void cdrcraft_free_bytes(void* ptr, size_t len);

/// Close and free a document returned by cdrcraft_open_cdr.
void cdrcraft_close_doc(CdrCraftDoc* doc);

/// Pre-warm the system font database on a background thread so the first
/// text-bearing CDR document does not stall waiting for font enumeration.
void cdrcraft_warmup_fonts(void);

#ifdef __cplusplus
}
#endif
