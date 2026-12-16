/*
 * QuickView Mini TIFF Decoder - Public API and status definitions
 * Copyright (C) 2026-Present QuickView Contributors
 * 
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 * 
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 * 
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#pragma once

#include "ImageLoader.h"
#include <cstdint>
#include <memory>
#include <lcms2.h>

namespace QuickView::MiniTiff {

enum class Status : uint8_t {
    Ok = 0,
    NotTiff,
    Unsupported,   // Subset fallback -> WIC
    Corrupt,
    Cancelled,
    OutOfMemory
};

// Fast header-only dimension query from mapped memory.
bool GetDimensions(const uint8_t* data, size_t size, uint32_t* outWidth, uint32_t* outHeight);

// Main entry point for ImageLoader.cpp
HRESULT Load(const uint8_t* data, size_t size,
             const QuickView::Codec::DecodeContext& ctx,
             QuickView::Codec::DecodeResult& result);

// Entry point for Region ROI decoding
HRESULT LoadRegion(const uint8_t* data, size_t size,
                   const QuickView::Codec::DecodeContext& ctx,
                   QuickView::Codec::DecodeResult& result,
                   int cropX, int cropY, int cropW, int cropH);

// RAII wrapper that builds a CMYK(embedded ICC) -> sRGB transform via lcms2.
// Used by ConvertCmykToBgra so CMYK TIFFs (e.g. Corel heat-transfer exports)
// decode with accurate device color instead of the naive (255-C)*(255-K)
// approximation. Stays nullptr (naive fallback) when no suitable ICC exists.
struct CmykLut;

struct CmykIccXform {
    cmsHPROFILE   hIn   = nullptr;
    cmsHPROFILE   hOut  = nullptr;
    cmsHTRANSFORM xform = nullptr;
    std::shared_ptr<const CmykLut> lut;
    bool Build(const uint8_t* icc, size_t iccLen);
    ~CmykIccXform();
    explicit operator bool() const { return lut != nullptr || xform != nullptr; }
    CmykIccXform() = default;
    CmykIccXform(const CmykIccXform&) = delete;
    CmykIccXform& operator=(const CmykIccXform&) = delete;
};

// Internal helper for Phase 3 CMYK to BGRA conversion.
// When lut or xform != nullptr, converts via cached ICC 4D LUT or lcms2.
// Otherwise falls back to the naive formula.
void ConvertCmykToBgra(const uint8_t* src, uint8_t* dst, int width, int samples, bool hasAlpha, bool premultiply, cmsHTRANSFORM xform = nullptr, const CmykLut* lut = nullptr);

// Single-pixel helper for box-filtered downsampling of CMYK+Alpha images.
// Outputs premultiplied BGRA directly so RGB averaging stays color-accurate.
void SampleCmykPixelToBgra(const CmykLut* lut, cmsHTRANSFORM xform, const uint8_t* sp, int samples, bool hasAlpha,
                           uint8_t& outB, uint8_t& outG, uint8_t& outR, uint8_t& outA);

// Internal helper for Phase 1 LZW decompression
bool DecompressLzw(const uint8_t* src, size_t srcLen, uint8_t* dst, size_t dstLen);

} // namespace QuickView::MiniTiff
