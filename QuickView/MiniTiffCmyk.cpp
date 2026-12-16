/*
 * QuickView Mini TIFF Decoder - CMYK conversion implementation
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

#include "pch.h"
#include "MiniTiff.h"
#include <array>
#include <cstring>
#include <mutex>
#include <vector>
#include <windows.h>
#include <icm.h>

namespace QuickView::MiniTiff {

struct CmykLut {
    static constexpr int kGrid = 17;
    static constexpr int kStrideK = 1;
    static constexpr int kStrideY = kGrid;
    static constexpr int kStrideM = kGrid * kGrid;
    static constexpr int kStrideC = kGrid * kGrid * kGrid;
    static constexpr size_t kTableSize = static_cast<size_t>(kGrid) * kGrid * kGrid * kGrid;

    std::vector<uint32_t> table; // Packed BGRA (little-endian: B=byte0, G=byte1, R=byte2, A=byte3)
};

namespace {

struct LutCoordTable {
    std::array<uint8_t, 256> idx{};
    std::array<uint16_t, 256> frac{}; // 0..256 fixed point
    constexpr LutCoordTable() {
        for (int v = 0; v < 256; ++v) {
            if (v < 240) {
                idx[v] = static_cast<uint8_t>(v >> 4);
                frac[v] = static_cast<uint16_t>((v & 15) * 16);
            } else {
                idx[v] = 15;
                frac[v] = static_cast<uint16_t>(((v - 240) * 256 + 7) / 15);
            }
        }
    }
};

constexpr LutCoordTable kLutCoord{};

uint64_t HashIccBytes(const uint8_t* data, size_t len) {
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < len; ++i) {
        h ^= data[i];
        h *= 1099511628211ULL;
    }
    return h;
}

struct CachedLutEntry {
    uint64_t hash = 0;
    size_t len = 0;
    std::shared_ptr<const CmykLut> lut;
};

std::mutex g_lutCacheMutex;
std::vector<CachedLutEntry> g_lutCache;

std::shared_ptr<const CmykLut> BuildLutFromTransform(cmsHTRANSFORM xform) {
    if (!xform) return nullptr;
    constexpr int G = CmykLut::kGrid;
    std::vector<uint8_t> cmykGrid(CmykLut::kTableSize * 4);
    size_t pos = 0;
    for (int c = 0; c < G; ++c) {
        uint8_t vc = (c == G - 1) ? 255 : static_cast<uint8_t>(c * 16);
        for (int m = 0; m < G; ++m) {
            uint8_t vm = (m == G - 1) ? 255 : static_cast<uint8_t>(m * 16);
            for (int y = 0; y < G; ++y) {
                uint8_t vy = (y == G - 1) ? 255 : static_cast<uint8_t>(y * 16);
                for (int k = 0; k < G; ++k) {
                    uint8_t vk = (k == G - 1) ? 255 : static_cast<uint8_t>(k * 16);
                    cmykGrid[pos++] = vc;
                    cmykGrid[pos++] = vm;
                    cmykGrid[pos++] = vy;
                    cmykGrid[pos++] = vk;
                }
            }
        }
    }

    auto lut = std::make_shared<CmykLut>();
    lut->table.resize(CmykLut::kTableSize);
    cmsDoTransform(xform, cmykGrid.data(), lut->table.data(), static_cast<cmsUInt32Number>(CmykLut::kTableSize));
    return lut;
}

inline void LerpBgr(uint32_t p0, uint32_t p1, int32_t f, int32_t& b, int32_t& g, int32_t& r) {
    int32_t b0 = static_cast<int32_t>(p0 & 0xFF);
    int32_t g0 = static_cast<int32_t>((p0 >> 8) & 0xFF);
    int32_t r0 = static_cast<int32_t>((p0 >> 16) & 0xFF);
    int32_t b1 = static_cast<int32_t>(p1 & 0xFF);
    int32_t g1 = static_cast<int32_t>((p1 >> 8) & 0xFF);
    int32_t r1 = static_cast<int32_t>((p1 >> 16) & 0xFF);
    b = (b0 << 8) + (b1 - b0) * f;
    g = (g0 << 8) + (g1 - g0) * f;
    r = (r0 << 8) + (r1 - r0) * f;
}

inline void LerpRgbFixed(int32_t b0, int32_t g0, int32_t r0,
                         int32_t b1, int32_t g1, int32_t r1, int32_t f,
                         int32_t& b, int32_t& g, int32_t& r) {
    b = b0 + (((b1 - b0) * f + 128) >> 8);
    g = g0 + (((g1 - g0) * f + 128) >> 8);
    r = r0 + (((r1 - r0) * f + 128) >> 8);
}

inline void SampleCmykLutRgb(const CmykLut& lut, uint8_t c, uint8_t m, uint8_t y, uint8_t k,
                             uint8_t& outB, uint8_t& outG, uint8_t& outR) {
    const size_t base = static_cast<size_t>(kLutCoord.idx[c]) * CmykLut::kStrideC +
                        static_cast<size_t>(kLutCoord.idx[m]) * CmykLut::kStrideM +
                        static_cast<size_t>(kLutCoord.idx[y]) * CmykLut::kStrideY +
                        static_cast<size_t>(kLutCoord.idx[k]);
    const int32_t fc = kLutCoord.frac[c];
    const int32_t fm = kLutCoord.frac[m];
    const int32_t fy = kLutCoord.frac[y];
    const int32_t fk = kLutCoord.frac[k];
    const uint32_t* t = lut.table.data() + base;

    int32_t b000, g000, r000, b001, g001, r001;
    int32_t b010, g010, r010, b011, g011, r011;
    int32_t b100, g100, r100, b101, g101, r101;
    int32_t b110, g110, r110, b111, g111, r111;

    LerpBgr(t[0], t[1], fk, b000, g000, r000);
    LerpBgr(t[CmykLut::kStrideY], t[CmykLut::kStrideY + 1], fk, b001, g001, r001);
    LerpBgr(t[CmykLut::kStrideM], t[CmykLut::kStrideM + 1], fk, b010, g010, r010);
    LerpBgr(t[CmykLut::kStrideM + CmykLut::kStrideY], t[CmykLut::kStrideM + CmykLut::kStrideY + 1], fk, b011, g011, r011);

    const size_t sc = CmykLut::kStrideC;
    LerpBgr(t[sc], t[sc + 1], fk, b100, g100, r100);
    LerpBgr(t[sc + CmykLut::kStrideY], t[sc + CmykLut::kStrideY + 1], fk, b101, g101, r101);
    LerpBgr(t[sc + CmykLut::kStrideM], t[sc + CmykLut::kStrideM + 1], fk, b110, g110, r110);
    LerpBgr(t[sc + CmykLut::kStrideM + CmykLut::kStrideY], t[sc + CmykLut::kStrideM + CmykLut::kStrideY + 1], fk, b111, g111, r111);

    int32_t b00, g00, r00, b01, g01, r01, b10, g10, r10, b11, g11, r11;
    LerpRgbFixed(b000, g000, r000, b001, g001, r001, fy, b00, g00, r00);
    LerpRgbFixed(b010, g010, r010, b011, g011, r011, fy, b01, g01, r01);
    LerpRgbFixed(b100, g100, r100, b101, g101, r101, fy, b10, g10, r10);
    LerpRgbFixed(b110, g110, r110, b111, g111, r111, fy, b11, g11, r11);

    int32_t b0, g0, r0, b1, g1, r1;
    LerpRgbFixed(b00, g00, r00, b01, g01, r01, fm, b0, g0, r0);
    LerpRgbFixed(b10, g10, r10, b11, g11, r11, fm, b1, g1, r1);

    int32_t bf, gf, rf;
    LerpRgbFixed(b0, g0, r0, b1, g1, r1, fc, bf, gf, rf);

    auto clamp8 = [](int32_t v) -> uint8_t {
        v = (v + 128) >> 8;
        if (v < 0) return 0;
        if (v > 255) return 255;
        return static_cast<uint8_t>(v);
    };
    outB = clamp8(bf);
    outG = clamp8(gf);
    outR = clamp8(rf);
}

inline void NaiveCmykToRgb(uint8_t c, uint8_t m, uint8_t y, uint8_t k,
                           uint8_t& outB, uint8_t& outG, uint8_t& outR) {
    uint32_t invK = 255 - k;
    uint32_t rTemp = (255 - c) * invK;
    uint32_t gTemp = (255 - m) * invK;
    uint32_t bTemp = (255 - y) * invK;
    outR = static_cast<uint8_t>((rTemp + 128 + (rTemp >> 8)) >> 8);
    outG = static_cast<uint8_t>((gTemp + 128 + (gTemp >> 8)) >> 8);
    outB = static_cast<uint8_t>((bTemp + 128 + (bTemp >> 8)) >> 8);
}

} // namespace

// Helper to locate and open standard Adobe CMYK ICC profile from Windows color directory
static cmsHPROFILE OpenDefaultAdobeCmykProfile() {
    static const wchar_t* const kColorDir = L"C:\\Windows\\System32\\spool\\drivers\\color";

    // Common standard Adobe CMYK profile candidates in order of preference:
    // 1. Japan Color 2001 Coated (standard across Asia / domestic prepress)
    // 2. US Web Coated (SWOP) v2 (standard Adobe default in US/global)
    // 3. RSWOP.icm (Windows default SWOP)
    const wchar_t* candidates[] = {
        L"JapanColor2001Coated.icc",
        L"USWebCoatedSWOP.icc",
        L"RSWOP.icm"
    };

    for (const wchar_t* name : candidates) {
        wchar_t fullPath[MAX_PATH] = {};
        swprintf_s(fullPath, L"%s\\%s", kColorDir, name);
        HANDLE hFile = CreateFileW(fullPath, GENERIC_READ, FILE_SHARE_READ, nullptr,
                                   OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hFile != INVALID_HANDLE_VALUE) {
            DWORD sizeHigh = 0;
            DWORD sizeLow = GetFileSize(hFile, &sizeHigh);
            if (sizeHigh == 0 && sizeLow >= 128 && sizeLow <= 64 * 1024 * 1024) {
                std::vector<uint8_t> buf(sizeLow);
                DWORD readBytes = 0;
                if (ReadFile(hFile, buf.data(), sizeLow, &readBytes, nullptr) && readBytes == sizeLow) {
                    CloseHandle(hFile);
                    cmsHPROFILE hProf = cmsOpenProfileFromMem(buf.data(), static_cast<cmsUInt32Number>(buf.size()));
                    if (hProf) {
                        if (cmsGetColorSpace(hProf) == cmsSigCmykData) {
                            return hProf;
                        }
                        cmsCloseProfile(hProf);
                    }
                    continue;
                }
            }
            CloseHandle(hFile);
        }
    }
    return nullptr;
}

bool CmykIccXform::Build(const uint8_t* icc, size_t iccLen) {
    const bool hasCustomIcc = (icc && iccLen >= 128);
    const uint64_t cacheHash = hasCustomIcc ? HashIccBytes(icc, iccLen) : 0ULL;
    const size_t cacheLen = hasCustomIcc ? iccLen : 0ULL;

    {
        std::lock_guard<std::mutex> lock(g_lutCacheMutex);
        for (const auto& entry : g_lutCache) {
            if (entry.hash == cacheHash && entry.len == cacheLen && entry.lut) {
                lut = entry.lut;
                return true;
            }
        }
    }

    if (hasCustomIcc) {
        hIn = cmsOpenProfileFromMem(icc, static_cast<cmsUInt32Number>(iccLen));
        if (hIn && cmsGetColorSpace(hIn) != cmsSigCmykData) {
            cmsCloseProfile(hIn);
            hIn = nullptr;
        }
    }

    // When the TIFF has no embedded CMYK ICC profile (or it was invalid),
    // fall back to the standard Adobe CMYK profile (Japan Color 2001 Coated / US Web Coated SWOP)
    // instead of degrading to inaccurate naive formulas.
    if (!hIn) {
        hIn = OpenDefaultAdobeCmykProfile();
    }

    if (!hIn) return false;

    hOut = cmsCreate_sRGBProfile();
    if (!hOut) { cmsCloseProfile(hIn); hIn = nullptr; return false; }
    xform = cmsCreateTransform(hIn, TYPE_CMYK_8, hOut, TYPE_BGRA_8,
                               INTENT_RELATIVE_COLORIMETRIC,
                               cmsFLAGS_BLACKPOINTCOMPENSATION | cmsFLAGS_NOCACHE);
    if (!xform) { cmsCloseProfile(hOut); cmsCloseProfile(hIn); hOut = nullptr; hIn = nullptr; return false; }

    // Build and cache 17^4 4D LUT once per ICC profile so all worker threads
    // run lock-free without calling cmsDoTransform per row.
    auto builtLut = BuildLutFromTransform(xform);
    if (builtLut) {
        std::lock_guard<std::mutex> lock(g_lutCacheMutex);
        bool exists = false;
        for (const auto& entry : g_lutCache) {
            if (entry.hash == cacheHash && entry.len == cacheLen) {
                lut = entry.lut;
                exists = true;
                break;
            }
        }
        if (!exists) {
            if (g_lutCache.size() >= 8) g_lutCache.erase(g_lutCache.begin());
            g_lutCache.push_back({ cacheHash, cacheLen, builtLut });
            lut = std::move(builtLut);
        }
        // Release lcms handles early since LUT handles all conversions
        cmsDeleteTransform(xform); xform = nullptr;
        cmsCloseProfile(hOut); hOut = nullptr;
        cmsCloseProfile(hIn); hIn = nullptr;
    }
    return true;
}

CmykIccXform::~CmykIccXform() {
    if (xform) cmsDeleteTransform(xform);   // must delete before closing profiles
    if (hOut)  cmsCloseProfile(hOut);
    if (hIn)   cmsCloseProfile(hIn);
}

void SampleCmykPixelToBgra(const CmykLut* lut, cmsHTRANSFORM xform, const uint8_t* sp, int samples, bool hasAlpha,
                           uint8_t& outB, uint8_t& outG, uint8_t& outR, uint8_t& outA) {
    uint8_t b = 0, g = 0, r = 0;
    if (lut != nullptr) {
        SampleCmykLutRgb(*lut, sp[0], sp[1], sp[2], sp[3], b, g, r);
    } else if (xform != nullptr) {
        uint8_t bgra[4] = {};
        cmsDoTransform(xform, const_cast<uint8_t*>(sp), bgra, 1);
        b = bgra[0]; g = bgra[1]; r = bgra[2];
    } else {
        NaiveCmykToRgb(sp[0], sp[1], sp[2], sp[3], b, g, r);
    }

    if (hasAlpha && samples >= 5) {
        uint8_t a = sp[4];
        if (a == 0) {
            outB = 0; outG = 0; outR = 0; outA = 0;
        } else if (a < 255) {
            outB = static_cast<uint8_t>((b * a + 127) / 255);
            outG = static_cast<uint8_t>((g * a + 127) / 255);
            outR = static_cast<uint8_t>((r * a + 127) / 255);
            outA = a;
        } else {
            outB = b; outG = g; outR = r; outA = 255;
        }
    } else {
        outB = b; outG = g; outR = r; outA = 255;
    }
}

void ConvertCmykToBgra(const uint8_t* src, uint8_t* dst, int width, int samples, bool hasAlpha, bool premultiply, cmsHTRANSFORM xform, const CmykLut* lut) {
    (void)premultiply;
    if (lut != nullptr) {
        for (int x = 0; x < width; ++x) {
            const uint8_t* sp = src + static_cast<size_t>(x) * samples;
            uint8_t b = 0, g = 0, r = 0;
            SampleCmykLutRgb(*lut, sp[0], sp[1], sp[2], sp[3], b, g, r);
            if (hasAlpha && samples >= 5) {
                uint8_t a = sp[4];
                if (a == 0) {
                    dst[x * 4 + 0] = 0;
                    dst[x * 4 + 1] = 0;
                    dst[x * 4 + 2] = 0;
                    dst[x * 4 + 3] = 0;
                } else if (a < 255) {
                    dst[x * 4 + 0] = static_cast<uint8_t>((b * a + 127) / 255);
                    dst[x * 4 + 1] = static_cast<uint8_t>((g * a + 127) / 255);
                    dst[x * 4 + 2] = static_cast<uint8_t>((r * a + 127) / 255);
                    dst[x * 4 + 3] = a;
                } else {
                    dst[x * 4 + 0] = b;
                    dst[x * 4 + 1] = g;
                    dst[x * 4 + 2] = r;
                    dst[x * 4 + 3] = 255;
                }
            } else {
                dst[x * 4 + 0] = b;
                dst[x * 4 + 1] = g;
                dst[x * 4 + 2] = r;
                dst[x * 4 + 3] = 255;
            }
        }
        return;
    }

    if (xform != nullptr) {
        // Accurate CMYK -> sRGB via ICC profile (either embedded or Adobe standard fallback).
        // lcms expects tightly packed 4-channel CMYK input (TYPE_CMYK_8).
        if (samples == 4) {
            cmsDoTransform(xform, const_cast<uint8_t*>(src), dst, width);
            for (int x = 0; x < width; ++x) dst[x * 4 + 3] = 255;   // opaque
            return;
        }

        // samples > 4 (e.g. CMYK + Alpha or CMYK + Spot channels):
        // Reuse thread_local buffer to eliminate per-row heap allocations.
        thread_local std::vector<uint8_t> tlsCmyk;
        const size_t needed = static_cast<size_t>(width) * 4;
        if (tlsCmyk.size() < needed) tlsCmyk.resize(needed);
        for (int x = 0; x < width; ++x) {
            tlsCmyk[x * 4 + 0] = src[x * samples + 0];
            tlsCmyk[x * 4 + 1] = src[x * samples + 1];
            tlsCmyk[x * 4 + 2] = src[x * samples + 2];
            tlsCmyk[x * 4 + 3] = src[x * samples + 3];
        }
        cmsDoTransform(xform, tlsCmyk.data(), dst, width);

        if (hasAlpha) {
            for (int x = 0; x < width; ++x) {
                uint8_t a = src[x * samples + 4];
                if (a == 0) {
                    dst[x * 4 + 0] = 0;
                    dst[x * 4 + 1] = 0;
                    dst[x * 4 + 2] = 0;
                    dst[x * 4 + 3] = 0;
                } else if (a < 255) {
                    dst[x * 4 + 0] = static_cast<uint8_t>((dst[x * 4 + 0] * a + 127) / 255);
                    dst[x * 4 + 1] = static_cast<uint8_t>((dst[x * 4 + 1] * a + 127) / 255);
                    dst[x * 4 + 2] = static_cast<uint8_t>((dst[x * 4 + 2] * a + 127) / 255);
                    dst[x * 4 + 3] = a;
                } else {
                    dst[x * 4 + 3] = 255;
                }
            }
        } else {
            for (int x = 0; x < width; ++x) {
                dst[x * 4 + 3] = 255;
            }
        }
        return;
    }

    // ---- Fallback: naive formula (only if no ICC and default profile unavailable) ----
    for (int x = 0; x < width; ++x) {
        uint8_t c = src[x * samples + 0];
        uint8_t m = src[x * samples + 1];
        uint8_t y = src[x * samples + 2];
        uint8_t k = src[x * samples + 3];

        uint32_t invK = 255 - k;
        uint32_t rTemp = (255 - c) * invK;
        uint32_t gTemp = (255 - m) * invK;
        uint32_t bTemp = (255 - y) * invK;

        // Mathematical fixed-point division by 255 with 100% precision: (val + 128 + (val >> 8)) >> 8
        uint8_t r = static_cast<uint8_t>((rTemp + 128 + (rTemp >> 8)) >> 8);
        uint8_t g = static_cast<uint8_t>((gTemp + 128 + (gTemp >> 8)) >> 8);
        uint8_t b = static_cast<uint8_t>((bTemp + 128 + (bTemp >> 8)) >> 8);

        if (hasAlpha && samples >= 5) {
            uint8_t a = src[x * samples + 4];
            if (a == 0) {
                dst[x * 4 + 0] = 0;
                dst[x * 4 + 1] = 0;
                dst[x * 4 + 2] = 0;
                dst[x * 4 + 3] = 0;
            } else if (a < 255) {
                r = static_cast<uint8_t>((r * a + 127) / 255);
                g = static_cast<uint8_t>((g * a + 127) / 255);
                b = static_cast<uint8_t>((b * a + 127) / 255);
                dst[x * 4 + 0] = b;
                dst[x * 4 + 1] = g;
                dst[x * 4 + 2] = r;
                dst[x * 4 + 3] = a;
            } else {
                dst[x * 4 + 0] = b;
                dst[x * 4 + 1] = g;
                dst[x * 4 + 2] = r;
                dst[x * 4 + 3] = 255;
            }
        } else {
            dst[x * 4 + 0] = b;
            dst[x * 4 + 1] = g;
            dst[x * 4 + 2] = r;
            dst[x * 4 + 3] = 255;
        }
    }
}

} // namespace QuickView::MiniTiff
