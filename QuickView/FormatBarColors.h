#pragma once
// ============================================================================
// FormatBarColors.h — 每格式一色系（鲜艳档）共享颜色表
// ============================================================================
// GalleryOverlay 的顶部玻璃类型条与 ThumbnailProvider 烤入缩略图的类型条
// 共用同一张「扩展名 → 颜色」表，保证两处永远同色。
//
// 覆盖 SupportedExtensions.h 的全部可浏览扩展（STANDARD / WEB_MODERN /
// PRO_LEGACY / CAMERA_RAW / EXTENDED_RAW 五段），常见格式各占一独立色相，
// 小众格式按家族归并到相近色相 —— 无灰兜底遗漏。
//
// 色值为 0xRRGGBB 打包；D2D 端自行拆通道成 float，GDI+ 端拆通道成 Color。
// 传入的扩展名应为「无点大写」形式（两处调用方均已保证）。
// ============================================================================

#include <string_view>

namespace QuickView::FormatBarColors {

// 0xRRGGBB 打包色；未匹配返回蓝灰兜底
inline uint32_t ColorFor(std::wstring_view ext) {
    auto in = [&](std::wstring_view s) {
        return ext.size() == s.size() &&
               std::equal(ext.begin(), ext.end(), s.begin(),
                          [](wchar_t a, wchar_t b) {
                              return (a == b) || (a >= L'a' && a <= L'z' && (a - L'a') == (b - L'A'));
                          });
    };
    // 位图大类按常见格式细分
    if (in(L"JPG") || in(L"JPEG") || in(L"JPE") || in(L"JFIF")) return 0x14B8A6; // 青绿
    if (in(L"PNG") || in(L"APNG")) return 0x3B82F6;                              // 蓝
    if (in(L"WEBP")) return 0xF59E0B;                                            // 琥珀
    if (in(L"GIF")) return 0x84CC16;                                             // 青柠
    if (in(L"BMP") || in(L"DIB")) return 0x64748B;                               // 蓝灰
    if (in(L"ICO")) return 0xEAB308;                                             // 黄
    if (in(L"TIF") || in(L"TIFF")) return 0x06B6D4;                              // 青
    if (in(L"JXL")) return 0x6366F1;                                             // 靛
    if (in(L"HEIC") || in(L"HEIF") || in(L"HIF")) return 0xD946EF;               // 紫红
    if (in(L"AVIF") || in(L"AVIFS")) return 0xF43F5E;                            // 玫红
    // 矢量
    if (in(L"SVG") || in(L"SVGZ")) return 0xEC4899;                              // 品红
    if (in(L"AI") || in(L"EPS")) return 0xC026D3;                                // 洋红
    if (in(L"CDR") || in(L"CMX")) return 0xF97316;                               // 橙
    // 文档
    if (in(L"PDF")) return 0xEF4444;                                             // 红
    // HDR / 天蓝
    if (in(L"EXR") || in(L"HDR") || in(L"PIC")) return 0x0EA5E9;                 // 天蓝
    // PSD / 蓝灰
    if (in(L"PSD") || in(L"PSB")) return 0x475569;                               // 深蓝灰
    // 传统位图
    if (in(L"TGA") || in(L"ICB") || in(L"VDA") || in(L"VST")) return 0xCA8A04;   // 深黄
    if (in(L"PCX")) return 0x7C3AED;                                             // 深紫
    if (in(L"QOI")) return 0x059669;                                             // 翠绿
    if (in(L"WBMP") || in(L"PAM") || in(L"PBM") || in(L"PGM") || in(L"PPM") ||
        in(L"PNM")) return 0x6B7280;                                             // 灰
    if (in(L"WDP") || in(L"HDP") || in(L"JXR")) return 0x2563EB;                 // 深蓝
    // RAW 大类（含扩展 RAW，全部紫）
    if (in(L"ARW") || in(L"CR2") || in(L"CR3") || in(L"CRW") || in(L"DNG") ||
        in(L"NEF") || in(L"ORF") || in(L"RAF") || in(L"RW2") || in(L"SRW") ||
        in(L"X3F") || in(L"MRW") || in(L"MOS") || in(L"KDC") || in(L"DCR") ||
        in(L"SR2") || in(L"PEF") || in(L"ERF") || in(L"3FR") || in(L"MEF") ||
        in(L"NRW") || in(L"RAW") || in(L"ARI") || in(L"BAY") || in(L"BRAW") ||
        in(L"CAP") || in(L"DATA") || in(L"DCS") || in(L"DRF") || in(L"EIP") ||
        in(L"FFF") || in(L"GPR") || in(L"IIQ") || in(L"K25") || in(L"MDC") ||
        in(L"OBM") || in(L"PTX") || in(L"PXN") || in(L"R3D") || in(L"RWL") ||
        in(L"RWZ") || in(L"SRF") || in(L"STI")) return 0x8B5CF6;                 // 紫
    // CAD
    if (in(L"PLT") || in(L"DXF") || in(L"DWG")) return 0x4F46E5;                 // 深靛
    // 兜底
    return 0x64748B;
}

} // namespace QuickView::FormatBarColors
