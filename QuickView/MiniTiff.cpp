/*
 * QuickView Mini TIFF Decoder - Core implementation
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
#include "ImageLoaderSimd.h"
#include <cstring>
#include <vector>
#include <span>
#include <atomic>
#include <thread>
#include <zlib.h>
#include <algorithm>
#include <memory>
#include <mutex>

// Debug aid: emits a line to the debugger (DebugView / Output window) so we can
// confirm whether a CMYK TIFF decoded via its embedded ICC or the naive fallback.
static void QvCmykDbg(const char* msg) { ::OutputDebugStringA(msg); }

namespace QuickView::MiniTiff {

struct TiffImageDesc {
    uint32_t width = 0;
    uint32_t height = 0;
    uint16_t compression = 1;
    uint16_t photometric = 2;
    uint16_t samples = 1;
    uint16_t bitsPerSample = 8;
    uint16_t planarConfig = 1;
    uint16_t predictor = 1;
    uint16_t orientation = 1;
    uint16_t extraSamples = 0;
    uint16_t newSubfileType = 0;
    uint32_t rowsPerStrip = 0;
    bool isTiled = false;
    uint32_t tileWidth = 0;
    uint32_t tileHeight = 0;
    bool isLE = true;
    bool isBigTiff = false;

    std::vector<uint64_t> offsets;
    std::vector<uint64_t> byteCounts;
    std::span<const uint8_t> iccProfile;
    std::vector<uint16_t> colorMap;
};

// PackBits decoder implementation
static bool DecompressPackBits(const uint8_t* src, size_t srcLen, uint8_t* dst, size_t dstLen) {
    size_t srcIdx = 0;
    size_t dstIdx = 0;
    while (srcIdx < srcLen && dstIdx < dstLen) {
        int8_t n = static_cast<int8_t>(src[srcIdx++]);
        if (n >= 0) {
            size_t count = static_cast<size_t>(n) + 1;
            if (srcIdx + count > srcLen || dstIdx + count > dstLen) {
                return false;
            }
            std::memcpy(dst + dstIdx, src + srcIdx, count);
            srcIdx += count;
            dstIdx += count;
        } else if (n != -128) {
            size_t count = static_cast<size_t>(-n) + 1;
            if (srcIdx >= srcLen || dstIdx + count > dstLen) {
                return false;
            }
            uint8_t val = src[srcIdx++];
            std::memset(dst + dstIdx, val, count);
            dstIdx += count;
        }
    }
    return dstIdx == dstLen;
}

static bool DecompressDeflate(const uint8_t* src, size_t srcLen, uint8_t* dst, size_t dstLen) {
    z_stream strm;
    std::memset(&strm, 0, sizeof(strm));
    strm.next_in = const_cast<Bytef*>(src);
    strm.avail_in = static_cast<uInt>(srcLen);
    strm.next_out = dst;
    strm.avail_out = static_cast<uInt>(dstLen);

    // Try standard zlib wrapper (15)
    int ret = inflateInit2(&strm, 15);
    if (ret == Z_OK) {
        ret = inflate(&strm, Z_FINISH);
        inflateEnd(&strm);
        if (ret == Z_STREAM_END && strm.total_out == dstLen) {
            return true;
        }
    }

    // Try raw deflate retry (-15)
    std::memset(&strm, 0, sizeof(strm));
    strm.next_in = const_cast<Bytef*>(src);
    strm.avail_in = static_cast<uInt>(srcLen);
    strm.next_out = dst;
    strm.avail_out = static_cast<uInt>(dstLen);

    ret = inflateInit2(&strm, -15);
    if (ret == Z_OK) {
        ret = inflate(&strm, Z_FINISH);
        inflateEnd(&strm);
        if (ret == Z_STREAM_END && strm.total_out == dstLen) {
            return true;
        }
    }

    return false;
}

static bool DetectTiffHeader(const uint8_t* data, size_t size, bool& outIsLE, bool& outIsBigTiff) {
    if (!data || size < 8) return false;
    if (data[0] == 0x49 && data[1] == 0x49) {
        outIsLE = true;
        if (data[2] == 0x2A && data[3] == 0x00) {
            outIsBigTiff = false;
            return true;
        }
        if (data[2] == 0x2B && data[3] == 0x00 && size >= 16) {
            uint16_t offBytes = static_cast<uint16_t>(data[4] | (static_cast<uint16_t>(data[5]) << 8));
            uint16_t zero = static_cast<uint16_t>(data[6] | (static_cast<uint16_t>(data[7]) << 8));
            if (offBytes == 8 && zero == 0) {
                outIsBigTiff = true;
                return true;
            }
        }
    } else if (data[0] == 0x4D && data[1] == 0x4D) {
        outIsLE = false;
        if (data[2] == 0x00 && data[3] == 0x2A) {
            outIsBigTiff = false;
            return true;
        }
        if (data[2] == 0x00 && data[3] == 0x2B && size >= 16) {
            uint16_t offBytes = static_cast<uint16_t>((static_cast<uint16_t>(data[4]) << 8) | data[5]);
            uint16_t zero = static_cast<uint16_t>((static_cast<uint16_t>(data[6]) << 8) | data[7]);
            if (offBytes == 8 && zero == 0) {
                outIsBigTiff = true;
                return true;
            }
        }
    }
    return false;
}

static Status ParseTiffIFD(const uint8_t* data, size_t size, TiffImageDesc& desc,
                           uint64_t ifdOffsetArg = 0) {
    bool isLE = false;
    bool isBigTiff = false;
    if (!DetectTiffHeader(data, size, isLE, isBigTiff)) {
        return Status::NotTiff;
    }
    desc.isLE = isLE;
    desc.isBigTiff = isBigTiff;

    auto read16 = [&](uint64_t off) -> uint16_t {
        if (off > size || size - off < 2) return 0;
        if (isLE) {
            return static_cast<uint16_t>(data[off] | (static_cast<uint16_t>(data[off + 1]) << 8));
        } else {
            return static_cast<uint16_t>((static_cast<uint16_t>(data[off]) << 8) | data[off + 1]);
        }
    };

    auto read32 = [&](uint64_t off) -> uint32_t {
        if (off > size || size - off < 4) return 0;
        if (isLE) {
            return data[off] | (static_cast<uint32_t>(data[off + 1]) << 8) |
                   (static_cast<uint32_t>(data[off + 2]) << 16) | (static_cast<uint32_t>(data[off + 3]) << 24);
        } else {
            return (static_cast<uint32_t>(data[off]) << 24) | (static_cast<uint32_t>(data[off + 1]) << 16) |
                   (static_cast<uint32_t>(data[off + 2]) << 8) | data[off + 3];
        }
    };

    auto read64 = [&](uint64_t off) -> uint64_t {
        if (off > size || size - off < 8) return 0;
        if (isLE) {
            return static_cast<uint64_t>(read32(off)) | (static_cast<uint64_t>(read32(off + 4)) << 32);
        } else {
            return (static_cast<uint64_t>(read32(off)) << 32) | static_cast<uint64_t>(read32(off + 4));
        }
    };

    const uint64_t valFieldRel = isBigTiff ? 12ULL : 8ULL;
    const uint64_t inlineMax = isBigTiff ? 8ULL : 4ULL;
    const uint64_t entrySize = isBigTiff ? 20ULL : 12ULL;

    auto getTagValue = [&](uint64_t entryOff, uint16_t type, uint64_t count) -> uint64_t {
        if (count != 1) return 0;
        uint64_t vOff = entryOff + valFieldRel;
        if (type == 3) return read16(vOff);
        if (type == 4) return read32(vOff);
        if (type == 1) return (vOff < size) ? data[vOff] : 0;
        if (type == 16 || type == 18) return read64(vOff);
        return 0;
    };

    auto resolveDataOffset = [&](uint64_t entryOff, uint64_t totalBytes) -> uint64_t {
        if (totalBytes <= inlineMax) return entryOff + valFieldRel;
        return isBigTiff ? read64(entryOff + valFieldRel) : static_cast<uint64_t>(read32(entryOff + valFieldRel));
    };

    uint64_t ifdOffset = (ifdOffsetArg == 0)
                             ? (isBigTiff ? read64(8) : static_cast<uint64_t>(read32(4)))
                             : ifdOffsetArg;
    const uint64_t countBytes = isBigTiff ? 8ULL : 2ULL;
    if (ifdOffset == 0 || ifdOffset > size || size - ifdOffset < countBytes) {
        return Status::Corrupt;
    }

    uint64_t numEntries = isBigTiff ? read64(ifdOffset) : static_cast<uint64_t>(read16(ifdOffset));
    if (numEntries > 65535ULL) return Status::Corrupt;
    uint64_t current = ifdOffset + countBytes;
    if (current > size || numEntries * entrySize > size - current) {
        return Status::Corrupt;
    }

    struct TagArrayRef {
        uint64_t entryOff = 0;
        uint64_t count = 0;
        uint16_t type = 0;
        bool present = false;
    };
    TagArrayRef stripOffsetsRef{}, stripByteCountsRef{}, tileOffsetsRef{}, tileByteCountsRef{};

    for (uint64_t i = 0; i < numEntries; ++i) {
        uint64_t entryOff = current + i * entrySize;
        uint16_t tag = read16(entryOff);
        uint16_t type = read16(entryOff + 2);
        uint64_t count = isBigTiff ? read64(entryOff + 4) : static_cast<uint64_t>(read32(entryOff + 4));

        switch (tag) {
            case 254: // NewSubfileType (bit0=reduced-res, bit1=thumbnail)
                desc.newSubfileType = static_cast<uint16_t>(getTagValue(entryOff, type, count));
                break;
            case 256: // ImageWidth
                desc.width = static_cast<uint32_t>(getTagValue(entryOff, type, count));
                break;
            case 257: // ImageHeight
                desc.height = static_cast<uint32_t>(getTagValue(entryOff, type, count));
                break;
            case 258: // BitsPerSample
                if (count == 1) {
                    desc.bitsPerSample = static_cast<uint16_t>(getTagValue(entryOff, type, count));
                } else if (count > 1 && count <= 64) {
                    if (type == 3) {
                        uint64_t arrOff = resolveDataOffset(entryOff, count * 2ULL);
                        if (arrOff > size || count * 2ULL > size - arrOff) return Status::Corrupt;
                        desc.bitsPerSample = read16(arrOff);
                        for (uint64_t j = 1; j < count; ++j) {
                            if (read16(arrOff + j * 2ULL) != desc.bitsPerSample) {
                                return Status::Unsupported; // Inconsistent bit depths
                            }
                        }
                    } else {
                        return Status::Unsupported;
                    }
                }
                break;
            case 259: // Compression
                desc.compression = static_cast<uint16_t>(getTagValue(entryOff, type, count));
                break;
            case 262: // PhotometricInterpretation
                desc.photometric = static_cast<uint16_t>(getTagValue(entryOff, type, count));
                break;
            case 273: // StripOffsets
                stripOffsetsRef = {entryOff, count, type, true};
                break;
            case 274: // Orientation
                desc.orientation = static_cast<uint16_t>(getTagValue(entryOff, type, count));
                break;
            case 277: // SamplesPerPixel
                desc.samples = static_cast<uint16_t>(getTagValue(entryOff, type, count));
                break;
            case 278: // RowsPerStrip
                desc.rowsPerStrip = static_cast<uint32_t>(getTagValue(entryOff, type, count));
                break;
            case 279: // StripByteCounts
                stripByteCountsRef = {entryOff, count, type, true};
                break;
            case 284: // PlanarConfiguration
                desc.planarConfig = static_cast<uint16_t>(getTagValue(entryOff, type, count));
                break;
            case 317: // Predictor
                desc.predictor = static_cast<uint16_t>(getTagValue(entryOff, type, count));
                break;
            case 320: // ColorMap
                if (type == 3 && count <= 65536ULL) {
                    uint64_t arrOff = resolveDataOffset(entryOff, count * 2ULL);
                    if (arrOff > size || count * 2ULL > size - arrOff) return Status::Corrupt;
                    desc.colorMap.resize(static_cast<size_t>(count));
                    for (uint64_t j = 0; j < count; ++j) {
                        desc.colorMap[static_cast<size_t>(j)] = read16(arrOff + j * 2ULL);
                    }
                }
                break;
            case 322: // TileWidth
                desc.isTiled = true;
                desc.tileWidth = static_cast<uint32_t>(getTagValue(entryOff, type, count));
                break;
            case 323: // TileLength
                desc.tileHeight = static_cast<uint32_t>(getTagValue(entryOff, type, count));
                break;
            case 324: // TileOffsets
                tileOffsetsRef = {entryOff, count, type, true};
                break;
            case 325: // TileByteCounts
                tileByteCountsRef = {entryOff, count, type, true};
                break;
            case 338: // ExtraSamples
                if (count == 1) {
                    desc.extraSamples = static_cast<uint16_t>(getTagValue(entryOff, type, count));
                } else if (count > 1 && count <= 256) {
                    uint64_t elemSize = (type == 3 ? 2ULL : (type == 4 ? 4ULL : (type == 16 ? 8ULL : 1ULL)));
                    uint64_t arrOff = resolveDataOffset(entryOff, count * elemSize);
                    if (arrOff <= size && elemSize <= size - arrOff) {
                        desc.extraSamples = (type == 3) ? read16(arrOff)
                                          : (type == 4) ? static_cast<uint16_t>(read32(arrOff))
                                          : (type == 16) ? static_cast<uint16_t>(read64(arrOff))
                                          : data[arrOff];
                    }
                }
                break;
            case 34675: // ICCProfile
                if ((type == 7 || type == 1) && count > 0 && count <= 64ULL * 1024ULL * 1024ULL) {
                    uint64_t arrOff = resolveDataOffset(entryOff, count);
                    if (arrOff <= size && count <= size - arrOff) {
                        desc.iccProfile = std::span<const uint8_t>(data + arrOff, static_cast<size_t>(count));
                    }
                }
                break;
        }
    }

    auto readOffsetVector = [&](const TagArrayRef& ref, std::vector<uint64_t>& outVec) -> Status {
        if (!ref.present || ref.count == 0 || ref.count > 16ULL * 1024ULL * 1024ULL) {
            return Status::Corrupt;
        }
        uint64_t elemSize = 0;
        if (ref.type == 3) elemSize = 2;
        else if (ref.type == 4) elemSize = 4;
        else if (ref.type == 16 || ref.type == 18) elemSize = 8;
        else return Status::Unsupported;

        if (ref.count > static_cast<uint64_t>(size) / elemSize) return Status::Corrupt;
        uint64_t totalBytes = ref.count * elemSize;
        uint64_t arrOff = resolveDataOffset(ref.entryOff, totalBytes);
        if (arrOff > size || totalBytes > size - arrOff) return Status::Corrupt;

        outVec.resize(static_cast<size_t>(ref.count));
        if (ref.type == 3) {
            for (uint64_t j = 0; j < ref.count; ++j) outVec[static_cast<size_t>(j)] = read16(arrOff + j * 2ULL);
        } else if (ref.type == 4) {
            for (uint64_t j = 0; j < ref.count; ++j) outVec[static_cast<size_t>(j)] = read32(arrOff + j * 4ULL);
        } else {
            for (uint64_t j = 0; j < ref.count; ++j) outVec[static_cast<size_t>(j)] = read64(arrOff + j * 8ULL);
        }
        return Status::Ok;
    };

    if (desc.isTiled) {
        if (!tileOffsetsRef.present || !tileByteCountsRef.present ||
            tileOffsetsRef.count == 0 || tileOffsetsRef.count != tileByteCountsRef.count) {
            return Status::Corrupt;
        }
        Status s1 = readOffsetVector(tileOffsetsRef, desc.offsets);
        if (s1 != Status::Ok) return s1;
        Status s2 = readOffsetVector(tileByteCountsRef, desc.byteCounts);
        if (s2 != Status::Ok) return s2;
    } else {
        if (!stripOffsetsRef.present || !stripByteCountsRef.present ||
            stripOffsetsRef.count == 0 || stripOffsetsRef.count != stripByteCountsRef.count) {
            return Status::Corrupt;
        }
        Status s1 = readOffsetVector(stripOffsetsRef, desc.offsets);
        if (s1 != Status::Ok) return s1;
        Status s2 = readOffsetVector(stripByteCountsRef, desc.byteCounts);
        if (s2 != Status::Ok) return s2;
    }

    return Status::Ok;
}

// Lightweight thread-safe LRU cache for primary IFD0 metadata keyed by
// (mapped pointer, file size, 64-byte header hash). Avoids re-parsing
// thousands of StripOffsets/StripByteCounts on every 512x512 Titan tile.
static Status GetCachedPrimaryIfd(const uint8_t* data, size_t size,
                                  std::shared_ptr<const TiffImageDesc>& outDesc) {
    if (!data || size < 8) return Status::NotTiff;
    uint64_t sig = 14695981039346656037ULL;
    const size_t headN = (std::min<size_t>)(size, 64);
    for (size_t i = 0; i < headN; ++i) {
        sig ^= data[i];
        sig *= 1099511628211ULL;
    }

    struct IfdCacheSlot {
        const uint8_t* ptr = nullptr;
        size_t size = 0;
        uint64_t sig = 0;
        std::shared_ptr<const TiffImageDesc> desc;
    };
    static std::mutex s_ifdCacheMutex;
    static std::vector<IfdCacheSlot> s_ifdCache;

    {
        std::lock_guard<std::mutex> lock(s_ifdCacheMutex);
        for (const auto& slot : s_ifdCache) {
            if (slot.ptr == data && slot.size == size && slot.sig == sig && slot.desc) {
                outDesc = slot.desc;
                return Status::Ok;
            }
        }
    }

    auto parsed = std::make_shared<TiffImageDesc>();
    Status st = ParseTiffIFD(data, size, *parsed, 0);
    if (st != Status::Ok) return st;

    {
        std::lock_guard<std::mutex> lock(s_ifdCacheMutex);
        for (auto& slot : s_ifdCache) {
            if (slot.ptr == data && slot.size == size && slot.sig == sig) {
                slot.desc = parsed;
                outDesc = parsed;
                return Status::Ok;
            }
        }
        if (s_ifdCache.size() >= 4) {
            s_ifdCache.erase(s_ifdCache.begin());
        }
        s_ifdCache.push_back({data, size, sig, parsed});
    }
    outDesc = std::move(parsed);
    return Status::Ok;
}

static Status CapabilityGate(const TiffImageDesc& desc) {
    if (desc.width == 0 || desc.height == 0) return Status::Corrupt;

    // Phase 1 supported compressions: 1 (Uncompressed), 32773 (PackBits), 5 (LZW), 8 (Deflate), 32946 (Deflate)
    if (desc.compression != 1 && desc.compression != 32773 &&
        desc.compression != 5 && desc.compression != 8 && desc.compression != 32946) {
        return Status::Unsupported;
    }

    // 8-bit and 16-bit supported (16-bit will be downsampled to 8-bit)
    if (desc.bitsPerSample != 8 && desc.bitsPerSample != 16) {
        return Status::Unsupported;
    }

    // Photometrics supported: 0 (WhiteIsZero), 1 (BlackIsZero), 2 (RGB), 3 (Palette), 5 (CMYK)
    if (desc.photometric > 5 || desc.photometric == 4) {
        return Status::Unsupported;
    }

    // PlanarConfiguration: only contiguous (1) supported
    if (desc.planarConfig != 1) {
        return Status::Unsupported;
    }

    // SamplesPerPixel checks
    if (desc.photometric == 2 && desc.samples < 3) return Status::Corrupt;
    if (desc.photometric == 5 && desc.samples < 4) return Status::Corrupt;
    if (desc.photometric != 2 && desc.photometric != 5 && desc.samples < 1) return Status::Corrupt;

    // Predictor: supports None (1) or Horizontal (2)
    if (desc.predictor != 1 && desc.predictor != 2) {
        return Status::Unsupported;
    }

    return Status::Ok;
}

bool GetDimensions(const uint8_t* data, size_t size, uint32_t* outWidth, uint32_t* outHeight) {
    TiffImageDesc desc;
    if (ParseTiffIFD(data, size, desc) != Status::Ok) return false;
    if (desc.width == 0 || desc.height == 0) return false;
    if (outWidth) *outWidth = desc.width;
    if (outHeight) *outHeight = desc.height;
    return true;
}

// Shared exact area-averaging row sampler for uncompressed 8-bit stripped TIFFs.
// When step <= 12 (all viewer & LOD tile scales), 100% of source pixels in each
// [sx0, sx1) x [sy0, sy1) cell are averaged. For huge thumbnails (step > 12),
// up to 8 evenly spaced rows x 100% horizontal pixels are averaged to cap SMB I/O.
static void BoxSampleUncompressedRow(
    const uint8_t* data, const TiffImageDesc& desc,
    uint64_t rowBytes, uint32_t rowsPerStrip,
    uint32_t cropX, uint32_t cropY, uint32_t cropW, uint32_t cropH,
    uint32_t oy, uint32_t outW, uint32_t step,
    const CmykIccXform& cmykXform, bool cmykHasAlpha, uint8_t* dstRow) {
    const uint32_t samples = desc.samples;
    const uint32_t pixelStride = samples;
    const uint16_t photometric = desc.photometric;
    const uint32_t maxX = cropX + cropW;
    const uint32_t maxY = cropY + cropH;
    const uint32_t sy0 = cropY + oy * step;
    if (sy0 >= maxY) return;
    const uint32_t sy1 = (std::min)(sy0 + step, maxY);
    const uint32_t rowSpan = sy1 - sy0;
    const uint32_t ySamples = (step <= 12) ? rowSpan
                            : (step <= 32) ? (std::min)(rowSpan, 4u)
                                           : 1u;

    const CmykLut* lut = cmykXform.lut.get();

    for (uint32_t ox = 0; ox < outW; ++ox) {
        const uint32_t sx0 = cropX + ox * step;
        if (sx0 >= maxX) break;
        const uint32_t sx1 = (std::min)(sx0 + step, maxX);
        const uint32_t colSpan = sx1 - sx0;

        uint64_t sumB = 0, sumG = 0, sumR = 0, sumA = 0;
        const uint32_t totalSamples = ySamples * colSpan;

        if (photometric == 5) {
            // Fast exact cell average in CMYK space, then a single 4D ICC LUT lookup
            // per output pixel instead of step^2 LUT evaluations (4x-16x faster for
            // Titan LOD tiles while preserving full color fidelity).
            uint64_t sumC = 0, sumM = 0, sumY = 0, sumK = 0;
            for (uint32_t gy = 0; gy < ySamples; ++gy) {
                uint32_t sy = (ySamples == rowSpan) ? (sy0 + gy) : (sy0 + (gy * rowSpan) / ySamples);
                if (sy >= maxY) sy = maxY - 1;
                uint32_t strip = sy / rowsPerStrip;
                uint64_t rowOff = desc.offsets[strip] + (static_cast<uint64_t>(sy) - strip * rowsPerStrip) * rowBytes;
                const uint8_t* gridRow = data + rowOff + static_cast<size_t>(sx0) * pixelStride;
                for (uint32_t gx = 0; gx < colSpan; ++gx) {
                    const uint8_t* sp = gridRow + static_cast<size_t>(gx) * pixelStride;
                    sumC += sp[0];
                    sumM += sp[1];
                    sumY += sp[2];
                    sumK += sp[3];
                    if (cmykHasAlpha) sumA += sp[4];
                }
            }
            const uint32_t half = totalSamples / 2;
            uint8_t avgCmyk[5] = {
                static_cast<uint8_t>((sumC + half) / totalSamples),
                static_cast<uint8_t>((sumM + half) / totalSamples),
                static_cast<uint8_t>((sumY + half) / totalSamples),
                static_cast<uint8_t>((sumK + half) / totalSamples),
                cmykHasAlpha ? static_cast<uint8_t>((sumA + half) / totalSamples) : static_cast<uint8_t>(255)
            };
            uint8_t pb = 0, pg = 0, pr = 0, pa = 255;
            SampleCmykPixelToBgra(lut, cmykXform.xform, avgCmyk, cmykHasAlpha ? 5u : 4u, cmykHasAlpha, pb, pg, pr, pa);
            const size_t o = static_cast<size_t>(ox) * 4;
            dstRow[o + 0] = pb;
            dstRow[o + 1] = pg;
            dstRow[o + 2] = pr;
            dstRow[o + 3] = pa;
            continue;
        }

        for (uint32_t gy = 0; gy < ySamples; ++gy) {
            uint32_t sy = (ySamples == rowSpan) ? (sy0 + gy) : (sy0 + (gy * rowSpan) / ySamples);
            if (sy >= maxY) sy = maxY - 1;
            uint32_t strip = sy / rowsPerStrip;
            uint64_t rowOff = desc.offsets[strip] + (static_cast<uint64_t>(sy) - strip * rowsPerStrip) * rowBytes;
            const uint8_t* gridRow = data + rowOff + static_cast<size_t>(sx0) * pixelStride;

            if (photometric == 2) {
                for (uint32_t gx = 0; gx < colSpan; ++gx) {
                    const uint8_t* sp = gridRow + static_cast<size_t>(gx) * pixelStride;
                    uint8_t r = sp[0], g = sp[1], b = sp[2];
                    uint8_t a = (samples >= 4) ? sp[3] : 255;
                    if (samples >= 4 && desc.extraSamples != 1) {
                        r = static_cast<uint8_t>((r * a + 127) / 255);
                        g = static_cast<uint8_t>((g * a + 127) / 255);
                        b = static_cast<uint8_t>((b * a + 127) / 255);
                    }
                    sumB += b; sumG += g; sumR += r; sumA += a;
                }
            } else {
                for (uint32_t gx = 0; gx < colSpan; ++gx) {
                    const uint8_t* sp = gridRow + static_cast<size_t>(gx) * pixelStride;
                    uint8_t v = sp[0];
                    if (photometric == 0) v = static_cast<uint8_t>(255 - v);
                    uint8_t a = (samples > 1) ? sp[1] : 255;
                    if (samples > 1 && desc.extraSamples != 1) {
                        v = static_cast<uint8_t>((v * a + 127) / 255);
                    }
                    sumB += v; sumG += v; sumR += v; sumA += a;
                }
            }
        }

        const size_t o = static_cast<size_t>(ox) * 4;
        dstRow[o + 0] = static_cast<uint8_t>((sumB + totalSamples / 2) / totalSamples);
        dstRow[o + 1] = static_cast<uint8_t>((sumG + totalSamples / 2) / totalSamples);
        dstRow[o + 2] = static_cast<uint8_t>((sumR + totalSamples / 2) / totalSamples);
        dstRow[o + 3] = static_cast<uint8_t>((sumA + totalSamples / 2) / totalSamples);
    }
}

// Fast exact area-averaged region decode for uncompressed 8-bit stripped TIFFs
// when the caller requests a downscaled output (e.g. Titan LOD > 0 tiles).
static HRESULT LoadUncompressedRegionSampled(
    const uint8_t* data, size_t size,
    const QuickView::Codec::DecodeContext& ctx,
    QuickView::Codec::DecodeResult& result,
    const TiffImageDesc& desc,
    int cropX, int cropY, int cropW, int cropH,
    uint32_t step) {
    const uint32_t outW = (static_cast<uint32_t>(cropW) + step - 1) / step;
    const uint32_t outH = (static_cast<uint32_t>(cropH) + step - 1) / step;
    if (outW == 0 || outH == 0) return E_INVALIDARG;

    const uint32_t samples = desc.samples;
    const uint32_t pixelStride = samples; // bitsPerSample == 8
    const uint64_t rowBytes = static_cast<uint64_t>(desc.width) * pixelStride;
    const uint32_t rowsPerStrip = (desc.rowsPerStrip == 0 || desc.rowsPerStrip > desc.height)
                                      ? desc.height : desc.rowsPerStrip;
    const uint64_t stripsCount = (desc.height + rowsPerStrip - 1) / rowsPerStrip;
    if (desc.offsets.size() < stripsCount) return E_FAIL;

    const uint32_t maxY = static_cast<uint32_t>(cropY + cropH);
    for (uint32_t sy = static_cast<uint32_t>(cropY); sy < maxY; ++sy) {
        uint32_t strip = sy / rowsPerStrip;
        uint64_t rowOff = desc.offsets[strip] + (static_cast<uint64_t>(sy) - strip * rowsPerStrip) * rowBytes;
        if (rowOff + rowBytes > size) return E_FAIL;
    }

    int outStride = ((outW * 4) + 63) & ~63;
    size_t totalBytes = static_cast<size_t>(outStride) * outH;
    uint8_t* pixels = ctx.allocator(totalBytes);
    if (!pixels) return E_OUTOFMEMORY;
    std::memset(pixels, 0, totalBytes);

    const uint16_t photometric = desc.photometric;
    CmykIccXform cmykXform;
    if (photometric == 5) {
        const uint8_t* profData = desc.iccProfile.empty() ? nullptr : desc.iccProfile.data();
        size_t profLen = desc.iccProfile.empty() ? 0 : desc.iccProfile.size();
        cmykXform.Build(profData, profLen);
    }

    const bool cmykHasAlpha = (desc.samples >= 5) && (desc.extraSamples == 1 || desc.extraSamples == 2);

    auto processRow = [&](uint32_t oy) {
        if (ctx.checkCancel && ctx.checkCancel()) return;
        uint8_t* dstRow = pixels + static_cast<size_t>(oy) * outStride;
        BoxSampleUncompressedRow(data, desc, rowBytes, rowsPerStrip,
                                 static_cast<uint32_t>(cropX), static_cast<uint32_t>(cropY),
                                 static_cast<uint32_t>(cropW), static_cast<uint32_t>(cropH),
                                 oy, outW, step, cmykXform, cmykHasAlpha, dstRow);
    };

    // Small tile regions (<= 640px tall) are already parallelized across HeavyLanePool
    // worker threads; spawning 8 nested threads per tile causes 64-thread thrashing.
    unsigned hw = std::thread::hardware_concurrency();
    unsigned nThreads = (outH <= 640) ? 1u : (std::min<unsigned>)(hw ? hw : 4u, 8u);
    if (outH < 16) nThreads = 1;
    if (nThreads <= 1) {
        for (uint32_t oy = 0; oy < outH; ++oy) {
            if (ctx.checkCancel && ctx.checkCancel()) return E_ABORT;
            processRow(oy);
        }
    } else {
        std::atomic<bool> cancelled{false};
        std::vector<std::thread> pool;
        pool.reserve(nThreads);
        for (unsigned t = 0; t < nThreads; ++t) {
            pool.emplace_back([&, t]() {
                for (uint32_t oy = t; oy < outH; oy += nThreads) {
                    if (cancelled.load(std::memory_order_relaxed)) break;
                    if (ctx.checkCancel && ctx.checkCancel()) {
                        cancelled.store(true, std::memory_order_relaxed);
                        break;
                    }
                    processRow(oy);
                }
            });
        }
        for (auto& th : pool) th.join();
        if (cancelled.load(std::memory_order_relaxed)) return E_ABORT;
    }

    result.pixels = pixels;
    result.width = static_cast<int>(outW);
    result.height = static_cast<int>(outH);
    result.stride = outStride;
    result.format = PixelFormat::BGRA8888;
    result.success = true;
    result.metadata.Width = desc.width;
    result.metadata.Height = desc.height;
    result.metadata.Format = L"TIFF";
    if (photometric == 2)
        result.metadata.hasAlpha = (desc.samples >= 4) || (desc.extraSamples > 0);
    else if (photometric == 0 || photometric == 1)
        result.metadata.hasAlpha = (desc.samples >= 2) || (desc.extraSamples > 0);
    else if (photometric == 5)
        result.metadata.hasAlpha = (desc.samples >= 5) && (desc.extraSamples == 1 || desc.extraSamples == 2);
    result.metadata.ExifOrientation = desc.orientation;
    result.metadata.LoaderName = L"MiniTIFF ROI Sampled";
    result.metadata.HasEmbeddedColorProfile = false;
    result.metadata.colorInfo.dataSpace = QuickView::PixelDataSpace::EncodedSdr;
    return S_OK;
}

// Fast sampled region decode for compressed multi-strip 8-bit TIFFs (LZW, PackBits,
// Deflate) when Titan requests LOD >= 1 tiles (step >= 2). Decompresses only the
// strips containing sampled rows within [cropY, cropY + cropH), averages horizontally
// across each step cell, and converts CMYK rows with a single batched LUT pass.
static HRESULT LoadCompressedRegionSampled(
    const uint8_t* data, size_t size,
    const QuickView::Codec::DecodeContext& ctx,
    QuickView::Codec::DecodeResult& result,
    const TiffImageDesc& desc,
    int cropX, int cropY, int cropW, int cropH,
    uint32_t step) {
    const uint32_t outW = (static_cast<uint32_t>(cropW) + step - 1) / step;
    const uint32_t outH = (static_cast<uint32_t>(cropH) + step - 1) / step;
    if (outW == 0 || outH == 0) return E_INVALIDARG;

    const uint32_t samples = desc.samples;
    const uint32_t pixelStride = samples; // bitsPerSample == 8
    const uint64_t rowBytes = static_cast<uint64_t>(desc.width) * pixelStride;
    const uint32_t rowsPerStrip = (desc.rowsPerStrip == 0 || desc.rowsPerStrip > desc.height)
                                      ? desc.height : desc.rowsPerStrip;
    const uint64_t stripsCount = (desc.height + rowsPerStrip - 1) / rowsPerStrip;
    if (stripsCount < 4 || desc.offsets.size() < stripsCount || desc.byteCounts.size() < stripsCount) {
        return E_FAIL;
    }

    const uint32_t maxX = static_cast<uint32_t>(cropX + cropW);
    const uint32_t maxY = static_cast<uint32_t>(cropY + cropH);

    struct StripJob { uint32_t strip; uint32_t oyBegin; uint32_t oyEnd; };
    std::vector<StripJob> jobs;
    jobs.reserve(outH);
    {
        uint32_t oy = 0;
        const uint32_t startStrip = static_cast<uint32_t>(cropY) / rowsPerStrip;
        const uint32_t endStrip = (maxY - 1) / rowsPerStrip;
        for (uint32_t s = startStrip; s <= endStrip && s < stripsCount && oy < outH; ++s) {
            const uint64_t stripStart = static_cast<uint64_t>(s) * rowsPerStrip;
            const uint32_t unitH = static_cast<uint32_t>(
                (std::min<uint64_t>)(rowsPerStrip, desc.height - stripStart));
            const uint32_t begin = oy;
            while (oy < outH) {
                uint32_t sy = static_cast<uint32_t>(cropY) + oy * step + step / 2;
                if (sy >= maxY) sy = maxY - 1;
                if (sy < stripStart || sy >= stripStart + unitH) break;
                ++oy;
            }
            if (oy > begin) jobs.push_back({s, begin, oy});
        }
        if (oy < outH || jobs.empty()) return E_FAIL;
    }

    int outStride = ((outW * 4) + 63) & ~63;
    size_t totalBytes = static_cast<size_t>(outStride) * outH;
    uint8_t* pixels = ctx.allocator(totalBytes);
    if (!pixels) return E_OUTOFMEMORY;
    std::memset(pixels, 0, totalBytes);

    const uint16_t photometric = desc.photometric;
    CmykIccXform cmykXform;
    if (photometric == 5) {
        const uint8_t* profData = desc.iccProfile.empty() ? nullptr : desc.iccProfile.data();
        size_t profLen = desc.iccProfile.empty() ? 0 : desc.iccProfile.size();
        cmykXform.Build(profData, profLen);
    }
    const bool cmykHasAlpha = (desc.samples >= 5) && (desc.extraSamples == 1 || desc.extraSamples == 2);
    const bool cmykPremultiply = (desc.extraSamples == 1);

    std::vector<uint8_t> stripBuf;
    std::vector<uint8_t> cmykRow;
    if (photometric == 5) cmykRow.resize(static_cast<size_t>(outW) * samples);

    for (const auto& job : jobs) {
        if (ctx.checkCancel && ctx.checkCancel()) return E_ABORT;
        const uint64_t stripStart = static_cast<uint64_t>(job.strip) * rowsPerStrip;
        const uint32_t unitH = static_cast<uint32_t>(
            (std::min<uint64_t>)(rowsPerStrip, desc.height - stripStart));
        const uint64_t offset = desc.offsets[job.strip];
        const uint64_t byteCount = desc.byteCounts[job.strip];
        if (offset + byteCount > size) return E_FAIL;

        stripBuf.resize(static_cast<size_t>(unitH) * rowBytes);
        bool ok = false;
        switch (desc.compression) {
            case 32773:
                ok = DecompressPackBits(data + offset, byteCount, stripBuf.data(), stripBuf.size());
                break;
            case 5:
                ok = DecompressLzw(data + offset, byteCount, stripBuf.data(), stripBuf.size());
                break;
            case 8: case 32946:
                ok = DecompressDeflate(data + offset, byteCount, stripBuf.data(), stripBuf.size());
                break;
            default:
                ok = false;
                break;
        }
        if (!ok) return E_FAIL;

        for (uint32_t oy = job.oyBegin; oy < job.oyEnd; ++oy) {
            uint32_t sy = static_cast<uint32_t>(cropY) + oy * step + step / 2;
            if (sy >= maxY) sy = maxY - 1;
            uint8_t* srcRow = stripBuf.data() + static_cast<size_t>(sy - stripStart) * rowBytes;

            if (desc.predictor == 2) {
                // Undo horizontal differencing only up to maxX (no need to decode tail past ROI).
                for (uint32_t x = 1; x < maxX; ++x) {
                    for (uint32_t c = 0; c < pixelStride; ++c) {
                        srcRow[x * pixelStride + c] += srcRow[(x - 1) * pixelStride + c];
                    }
                }
            }

            uint8_t* dstRow = pixels + static_cast<size_t>(oy) * outStride;

            if (photometric == 5) {
                for (uint32_t ox = 0; ox < outW; ++ox) {
                    const uint32_t x0 = static_cast<uint32_t>(cropX) + ox * step;
                    const uint32_t x1 = (std::min)(x0 + step, maxX);
                    const uint32_t n = (std::max)(1u, x1 - x0);
                    uint32_t sC = 0, sM = 0, sY = 0, sK = 0, sA = 0;
                    for (uint32_t x = x0; x < x1; ++x) {
                        const uint8_t* sp = srcRow + static_cast<size_t>(x) * pixelStride;
                        sC += sp[0]; sM += sp[1]; sY += sp[2]; sK += sp[3];
                        if (cmykHasAlpha) sA += sp[4];
                    }
                    uint8_t* co = cmykRow.data() + static_cast<size_t>(ox) * samples;
                    const uint32_t half = n / 2;
                    co[0] = static_cast<uint8_t>((sC + half) / n);
                    co[1] = static_cast<uint8_t>((sM + half) / n);
                    co[2] = static_cast<uint8_t>((sY + half) / n);
                    co[3] = static_cast<uint8_t>((sK + half) / n);
                    if (cmykHasAlpha) co[4] = static_cast<uint8_t>((sA + half) / n);
                }
                ConvertCmykToBgra(cmykRow.data(), dstRow, static_cast<int>(outW),
                                  samples, cmykHasAlpha, cmykPremultiply,
                                  cmykXform.xform, cmykXform.lut.get());
                continue;
            }

            for (uint32_t ox = 0; ox < outW; ++ox) {
                const uint32_t x0 = static_cast<uint32_t>(cropX) + ox * step;
                const uint32_t x1 = (std::min)(x0 + step, maxX);
                const uint32_t n = (std::max)(1u, x1 - x0);
                uint32_t sumB = 0, sumG = 0, sumR = 0, sumA = 0;
                for (uint32_t x = x0; x < x1; ++x) {
                    const uint8_t* sp = srcRow + static_cast<size_t>(x) * pixelStride;
                    if (photometric == 2) {
                        uint8_t r = sp[0], g = sp[1], b = sp[2];
                        uint8_t a = (samples >= 4) ? sp[3] : 255;
                        if (samples >= 4 && desc.extraSamples != 1) {
                            r = static_cast<uint8_t>((r * a + 127) / 255);
                            g = static_cast<uint8_t>((g * a + 127) / 255);
                            b = static_cast<uint8_t>((b * a + 127) / 255);
                        }
                        sumB += b; sumG += g; sumR += r; sumA += a;
                    } else {
                        uint8_t v = sp[0];
                        if (photometric == 0) v = static_cast<uint8_t>(255 - v);
                        uint8_t a = (samples > 1) ? sp[1] : 255;
                        if (samples > 1 && desc.extraSamples != 1) {
                            v = static_cast<uint8_t>((v * a + 127) / 255);
                        }
                        sumB += v; sumG += v; sumR += v; sumA += a;
                    }
                }
                const size_t o = static_cast<size_t>(ox) * 4;
                const uint32_t half = n / 2;
                dstRow[o + 0] = static_cast<uint8_t>((sumB + half) / n);
                dstRow[o + 1] = static_cast<uint8_t>((sumG + half) / n);
                dstRow[o + 2] = static_cast<uint8_t>((sumR + half) / n);
                dstRow[o + 3] = static_cast<uint8_t>((sumA + half) / n);
            }
        }
    }

    result.pixels = pixels;
    result.width = static_cast<int>(outW);
    result.height = static_cast<int>(outH);
    result.stride = outStride;
    result.format = PixelFormat::BGRA8888;
    result.success = true;
    result.metadata.Width = desc.width;
    result.metadata.Height = desc.height;
    result.metadata.Format = L"TIFF";
    if (photometric == 2)
        result.metadata.hasAlpha = (desc.samples >= 4) || (desc.extraSamples > 0);
    else if (photometric == 0 || photometric == 1)
        result.metadata.hasAlpha = (desc.samples >= 2) || (desc.extraSamples > 0);
    else if (photometric == 5)
        result.metadata.hasAlpha = (desc.samples >= 5) && (desc.extraSamples == 1 || desc.extraSamples == 2);
    result.metadata.ExifOrientation = desc.orientation;
    result.metadata.LoaderName = L"MiniTIFF ROI Compressed Sampled";
    result.metadata.HasEmbeddedColorProfile = false;
    result.metadata.colorInfo.dataSpace = QuickView::PixelDataSpace::EncodedSdr;
    return S_OK;
}

// Fast sampled region/preview decode for TILED 8-bit TIFFs (Uncompressed, LZW,
// PackBits, Deflate) when downscaling by step >= 2. Only decompresses tiles that
// actually contain sampled output pixels, skipping untouched tiles completely.
static HRESULT LoadTiledRegionSampled(
    const uint8_t* data, size_t size,
    const QuickView::Codec::DecodeContext& ctx,
    QuickView::Codec::DecodeResult& result,
    const TiffImageDesc& desc,
    int cropX, int cropY, int cropW, int cropH,
    uint32_t step) {
    if (!desc.isTiled || desc.tileWidth == 0 || desc.tileHeight == 0 || step < 2) {
        return E_FAIL;
    }
    const uint32_t outW = (static_cast<uint32_t>(cropW) + step - 1) / step;
    const uint32_t outH = (static_cast<uint32_t>(cropH) + step - 1) / step;
    if (outW == 0 || outH == 0) return E_INVALIDARG;

    const uint32_t samples = desc.samples;
    const uint32_t pixelStride = samples; // gated to bitsPerSample == 8
    const uint32_t tilesPerRow = (desc.width + desc.tileWidth - 1) / desc.tileWidth;
    const uint32_t tilesPerCol = (desc.height + desc.tileHeight - 1) / desc.tileHeight;
    const uint64_t tilesCount = static_cast<uint64_t>(tilesPerRow) * tilesPerCol;
    if (desc.offsets.size() < tilesCount || desc.byteCounts.size() < tilesCount) {
        return E_FAIL;
    }

    const uint32_t maxX = static_cast<uint32_t>(cropX + cropW);
    const uint32_t maxY = static_cast<uint32_t>(cropY + cropH);

    // Group output rows by tile row so each tile row writes disjoint output rows.
    struct TileRowGroup {
        uint32_t tr;
        uint32_t oyBegin;
        uint32_t oyEnd;
    };
    std::vector<TileRowGroup> rowGroups;
    rowGroups.reserve(tilesPerCol);
    {
        uint32_t oy = 0;
        const uint32_t startTr = static_cast<uint32_t>(cropY) / desc.tileHeight;
        const uint32_t endTr = (maxY - 1) / desc.tileHeight;
        for (uint32_t tr = startTr; tr <= endTr && tr < tilesPerCol && oy < outH; ++tr) {
            const uint32_t ty0 = tr * desc.tileHeight;
            const uint32_t ty1 = (std::min)(ty0 + desc.tileHeight, desc.height);
            const uint32_t begin = oy;
            while (oy < outH) {
                uint32_t sy = static_cast<uint32_t>(cropY) + oy * step + step / 2;
                if (sy >= maxY) sy = maxY - 1;
                if (sy < ty0 || sy >= ty1) break;
                ++oy;
            }
            if (oy > begin) rowGroups.push_back({tr, begin, oy});
        }
        if (oy < outH || rowGroups.empty()) return E_FAIL;
    }

    // Group output columns by tile column.
    struct TileColGroup {
        uint32_t tc;
        uint32_t oxBegin;
        uint32_t oxEnd;
    };
    std::vector<TileColGroup> colGroups;
    colGroups.reserve(tilesPerRow);
    {
        uint32_t ox = 0;
        const uint32_t startTc = static_cast<uint32_t>(cropX) / desc.tileWidth;
        const uint32_t endTc = (maxX - 1) / desc.tileWidth;
        for (uint32_t tc = startTc; tc <= endTc && tc < tilesPerRow && ox < outW; ++tc) {
            const uint32_t tx0 = tc * desc.tileWidth;
            const uint32_t tx1 = (std::min)(tx0 + desc.tileWidth, desc.width);
            const uint32_t begin = ox;
            while (ox < outW) {
                uint32_t sx = static_cast<uint32_t>(cropX) + ox * step + step / 2;
                if (sx >= maxX) sx = maxX - 1;
                if (sx < tx0 || sx >= tx1) break;
                ++ox;
            }
            if (ox > begin) colGroups.push_back({tc, begin, ox});
        }
        if (ox < outW || colGroups.empty()) return E_FAIL;
    }

    int outStride = ((static_cast<int>(outW) * 4) + 63) & ~63;
    size_t totalBytes = static_cast<size_t>(outStride) * outH;
    uint8_t* pixels = ctx.allocator(totalBytes);
    if (!pixels) return E_OUTOFMEMORY;

    const uint16_t photometric = desc.photometric;
    CmykIccXform cmykXform;
    if (photometric == 5) {
        const uint8_t* profData = desc.iccProfile.empty() ? nullptr : desc.iccProfile.data();
        size_t profLen = desc.iccProfile.empty() ? 0 : desc.iccProfile.size();
        cmykXform.Build(profData, profLen);
    }
    const bool cmykHasAlpha = (desc.samples >= 5) && (desc.extraSamples == 1 || desc.extraSamples == 2);
    const bool cmykPremultiply = (desc.extraSamples == 1);
    const size_t tileRowBytes = static_cast<size_t>(desc.tileWidth) * pixelStride;
    const size_t tileBytes = tileRowBytes * desc.tileHeight;

    std::atomic<bool> failed{false};
    std::atomic<bool> cancelled{false};

    auto processRowGroup = [&](size_t gi, std::vector<uint8_t>& tileBuf, std::vector<uint8_t>& predBuf, std::vector<uint8_t>& cmykRun) {
        if (failed.load(std::memory_order_relaxed) || cancelled.load(std::memory_order_relaxed)) return;
        const auto& rg = rowGroups[gi];
        const uint32_t ty0 = rg.tr * desc.tileHeight;

        for (const auto& cg : colGroups) {
            if (ctx.checkCancel && ctx.checkCancel()) {
                cancelled.store(true, std::memory_order_relaxed);
                return;
            }
            const uint32_t tileIdx = rg.tr * tilesPerRow + cg.tc;
            const uint64_t offset = desc.offsets[tileIdx];
            const uint64_t byteCount = desc.byteCounts[tileIdx];
            if (offset > size || byteCount > size - offset) {
                failed.store(true, std::memory_order_relaxed);
                return;
            }

            const uint8_t* tileData = nullptr;
            if (desc.compression == 1) {
                if (tileBytes > size - offset) {
                    failed.store(true, std::memory_order_relaxed);
                    return;
                }
                tileData = data + offset;
            } else {
                if (tileBuf.size() < tileBytes) tileBuf.resize(tileBytes);
                bool ok = false;
                switch (desc.compression) {
                    case 32773: ok = DecompressPackBits(data + offset, byteCount, tileBuf.data(), tileBytes); break;
                    case 5: ok = DecompressLzw(data + offset, byteCount, tileBuf.data(), tileBytes); break;
                    case 8: case 32946: ok = DecompressDeflate(data + offset, byteCount, tileBuf.data(), tileBytes); break;
                    default: ok = false; break;
                }
                if (!ok) {
                    failed.store(true, std::memory_order_relaxed);
                    return;
                }
                tileData = tileBuf.data();
            }

            const uint32_t tx0 = cg.tc * desc.tileWidth;
            const uint32_t txEnd = (std::min)(tx0 + desc.tileWidth, desc.width);
            const uint32_t colOutCount = cg.oxEnd - cg.oxBegin;
            if (photometric == 5 && cmykRun.size() < static_cast<size_t>(colOutCount) * samples) {
                cmykRun.resize(static_cast<size_t>(colOutCount) * samples);
            }

            for (uint32_t oy = rg.oyBegin; oy < rg.oyEnd; ++oy) {
                uint32_t sy = static_cast<uint32_t>(cropY) + oy * step + step / 2;
                if (sy >= maxY) sy = maxY - 1;
                const uint32_t localY = sy - ty0;
                const uint8_t* srcRow = tileData + static_cast<size_t>(localY) * tileRowBytes;

                if (desc.predictor == 2) {
                    if (predBuf.size() < tileRowBytes) predBuf.resize(tileRowBytes);
                    std::memcpy(predBuf.data(), srcRow, tileRowBytes);
                    for (uint32_t x = 1; x < desc.tileWidth; ++x) {
                        for (uint32_t c = 0; c < pixelStride; ++c) {
                            predBuf[x * pixelStride + c] = static_cast<uint8_t>(
                                predBuf[x * pixelStride + c] + predBuf[(x - 1) * pixelStride + c]);
                        }
                    }
                    srcRow = predBuf.data();
                }

                uint8_t* dstRow = pixels + static_cast<size_t>(oy) * outStride;
                if (photometric == 5) {
                    for (uint32_t i = 0; i < colOutCount; ++i) {
                        const uint32_t ox = cg.oxBegin + i;
                        uint32_t sx = static_cast<uint32_t>(cropX) + ox * step + step / 2;
                        if (sx >= maxX) sx = maxX - 1;
                        if (sx >= txEnd) sx = txEnd - 1;
                        const uint32_t lx = sx - tx0;
                        std::memcpy(cmykRun.data() + static_cast<size_t>(i) * samples,
                                    srcRow + static_cast<size_t>(lx) * pixelStride, samples);
                    }
                    ConvertCmykToBgra(cmykRun.data(), dstRow + static_cast<size_t>(cg.oxBegin) * 4,
                                      static_cast<int>(colOutCount), samples, cmykHasAlpha,
                                      cmykPremultiply, cmykXform.xform, cmykXform.lut.get());
                } else {
                    for (uint32_t ox = cg.oxBegin; ox < cg.oxEnd; ++ox) {
                        uint32_t sx = static_cast<uint32_t>(cropX) + ox * step + step / 2;
                        if (sx >= maxX) sx = maxX - 1;
                        if (sx >= txEnd) sx = txEnd - 1;
                        const uint8_t* sp = srcRow + static_cast<size_t>(sx - tx0) * pixelStride;
                        const size_t o = static_cast<size_t>(ox) * 4;
                        if (photometric == 2) {
                            uint8_t r = sp[0], g = sp[1], b = sp[2];
                            uint8_t a = (samples >= 4) ? sp[3] : 255;
                            if (samples >= 4 && desc.extraSamples != 1) {
                                r = static_cast<uint8_t>((r * a + 127) / 255);
                                g = static_cast<uint8_t>((g * a + 127) / 255);
                                b = static_cast<uint8_t>((b * a + 127) / 255);
                            }
                            dstRow[o + 0] = b; dstRow[o + 1] = g; dstRow[o + 2] = r; dstRow[o + 3] = a;
                        } else {
                            uint8_t v = sp[0];
                            if (photometric == 0) v = static_cast<uint8_t>(255 - v);
                            uint8_t a = (samples > 1) ? sp[1] : 255;
                            if (samples > 1 && desc.extraSamples != 1) {
                                v = static_cast<uint8_t>((v * a + 127) / 255);
                            }
                            dstRow[o + 0] = v; dstRow[o + 1] = v; dstRow[o + 2] = v; dstRow[o + 3] = a;
                        }
                    }
                }
            }
        }
    };

    unsigned hw = std::thread::hardware_concurrency();
    unsigned nThreads = (outH <= 640 || rowGroups.size() < 2) ? 1u : (std::min<unsigned>)(hw ? hw : 4u, 8u);
    if (nThreads > rowGroups.size()) nThreads = static_cast<unsigned>(rowGroups.size());

    if (nThreads <= 1) {
        std::vector<uint8_t> tileBuf, predBuf, cmykRun;
        for (size_t gi = 0; gi < rowGroups.size(); ++gi) {
            processRowGroup(gi, tileBuf, predBuf, cmykRun);
        }
    } else {
        std::atomic<size_t> nextIdx{0};
        std::vector<std::thread> pool;
        pool.reserve(nThreads);
        for (unsigned t = 0; t < nThreads; ++t) {
            pool.emplace_back([&]() {
                std::vector<uint8_t> tileBuf, predBuf, cmykRun;
                while (!failed.load(std::memory_order_relaxed) &&
                       !cancelled.load(std::memory_order_relaxed)) {
                    size_t gi = nextIdx.fetch_add(1, std::memory_order_relaxed);
                    if (gi >= rowGroups.size()) break;
                    processRowGroup(gi, tileBuf, predBuf, cmykRun);
                }
            });
        }
        for (auto& th : pool) th.join();
    }

    if (cancelled.load(std::memory_order_relaxed)) return E_ABORT;
    if (failed.load(std::memory_order_relaxed)) return E_FAIL;

    result.pixels = pixels;
    result.width = static_cast<int>(outW);
    result.height = static_cast<int>(outH);
    result.stride = outStride;
    result.format = PixelFormat::BGRA8888;
    result.success = true;
    result.metadata.Width = desc.width;
    result.metadata.Height = desc.height;
    result.metadata.Format = L"TIFF";
    if (photometric == 2)
        result.metadata.hasAlpha = (desc.samples >= 4) || (desc.extraSamples > 0);
    else if (photometric == 0 || photometric == 1)
        result.metadata.hasAlpha = (desc.samples >= 2) || (desc.extraSamples > 0);
    else if (photometric == 5)
        result.metadata.hasAlpha = (desc.samples >= 5) && (desc.extraSamples == 1 || desc.extraSamples == 2);
    result.metadata.ExifOrientation = desc.orientation;
    result.metadata.LoaderName = L"MiniTIFF Tiled Sampled";
    result.metadata.HasEmbeddedColorProfile = false;
    result.metadata.colorInfo.dataSpace = QuickView::PixelDataSpace::EncodedSdr;
    return S_OK;
}

HRESULT LoadRegion(const uint8_t* data, size_t size,
                   const QuickView::Codec::DecodeContext& ctx,
                   QuickView::Codec::DecodeResult& result,
                   int cropX, int cropY, int cropW, int cropH) {
    std::shared_ptr<const TiffImageDesc> cachedDesc;
    Status status = GetCachedPrimaryIfd(data, size, cachedDesc);
    if (status != Status::Ok || !cachedDesc) {
        return (status == Status::NotTiff) ? E_NOTIMPL : E_FAIL;
    }
    const TiffImageDesc& desc = *cachedDesc;

    status = CapabilityGate(desc);
    if (status != Status::Ok) {
        return (status == Status::Unsupported) ? E_NOTIMPL : E_FAIL;
    }

    // Clamp crop parameters to valid boundaries
    cropX = (std::max)(0, cropX);
    cropY = (std::max)(0, cropY);
    cropW = (std::min)(cropW, static_cast<int>(desc.width) - cropX);
    cropH = (std::min)(cropH, static_cast<int>(desc.height) - cropY);
    if (cropW <= 0 || cropH <= 0) return E_INVALIDARG;

    if (desc.bitsPerSample == 8 && desc.planarConfig == 1 &&
        (desc.photometric == 0 || desc.photometric == 1 || desc.photometric == 2 || desc.photometric == 5) &&
        ctx.targetWidth > 0 && ctx.targetHeight > 0 &&
        cropW > ctx.targetWidth && cropH > ctx.targetHeight) {
        uint32_t sx = static_cast<uint32_t>(cropW) / static_cast<uint32_t>(ctx.targetWidth);
        uint32_t sy = static_cast<uint32_t>(cropH) / static_cast<uint32_t>(ctx.targetHeight);
        uint32_t step = (std::max)(1u, (std::min)(sx, sy));
        if (step >= 2) {
            if (desc.isTiled) {
                if (desc.predictor <= 2) {
                    HRESULT hrTiled = LoadTiledRegionSampled(
                        data, size, ctx, result, desc, cropX, cropY, cropW, cropH, step);
                    if (hrTiled == S_OK || hrTiled == E_ABORT) return hrTiled;
                }
            } else {
                if (desc.compression == 1 && desc.predictor == 1) {
                    return LoadUncompressedRegionSampled(data, size, ctx, result, desc,
                                                         cropX, cropY, cropW, cropH, step);
                }
                if (desc.predictor <= 2 &&
                    (desc.compression == 5 || desc.compression == 32773 ||
                     desc.compression == 8 || desc.compression == 32946)) {
                    HRESULT hrSampled = LoadCompressedRegionSampled(
                        data, size, ctx, result, desc, cropX, cropY, cropW, cropH, step);
                    if (hrSampled == S_OK || hrSampled == E_ABORT) return hrSampled;
                }
            }
        }
    }

    uint32_t samples = desc.samples;
    uint32_t bytesPerSample = desc.bitsPerSample / 8;
    if (bytesPerSample == 0) bytesPerSample = 1;
    uint32_t highByteOffset = (bytesPerSample == 2) ? (desc.isLE ? 1 : 0) : 0;

    // Prepare Output
    int outStride = ((cropW * 4) + 63) & ~63; // 64-byte aligned
    size_t totalBytes = static_cast<size_t>(outStride) * cropH;
    uint8_t* pixels = ctx.allocator(totalBytes);
    if (!pixels) {
        return E_OUTOFMEMORY;
    }

    uint32_t pixelStride = samples * bytesPerSample;
    uint64_t rowBytes = static_cast<uint64_t>(desc.width) * pixelStride;
    uint16_t predictor = desc.predictor;
    uint16_t photometric = desc.photometric;

    // CMYK ICC transform: if an embedded CMYK profile is present, decode via
    // lcms2 for accurate color. If no embedded ICC exists, Build() automatically
    // falls back to the Adobe standard CMYK profile (Japan Color / SWOP).
    CmykIccXform cmykXform;
    if (photometric == 5) {
        const uint8_t* profData = desc.iccProfile.empty() ? nullptr : desc.iccProfile.data();
        size_t profLen = desc.iccProfile.empty() ? 0 : desc.iccProfile.size();
        if (cmykXform.Build(profData, profLen))
            QvCmykDbg(profData ? "QV: CMYK decoded via embedded ICC (lcms2)\n"
                               : "QV: CMYK decoded via Adobe standard ICC (lcms2)\n");
        else
            QvCmykDbg("QV: CMYK ICC build failed -> naive fallback\n");
    }

    std::atomic<bool> decodeFailed{false};
    std::atomic<bool> decodeCancelled{false};

    if (desc.isTiled) {
        if (desc.tileWidth == 0 || desc.tileHeight == 0) return E_FAIL;
        uint32_t tilesPerRow = (desc.width + desc.tileWidth - 1) / desc.tileWidth;
        uint32_t tilesPerCol = (desc.height + desc.tileHeight - 1) / desc.tileHeight;
        uint64_t tilesCount = static_cast<uint64_t>(tilesPerRow) * tilesPerCol;
        if (desc.offsets.size() < tilesCount || desc.byteCounts.size() < tilesCount) {
            return E_FAIL;
        }

        const uint32_t startTc = static_cast<uint32_t>(cropX) / desc.tileWidth;
        const uint32_t endTc = static_cast<uint32_t>(cropX + cropW - 1) / desc.tileWidth;
        const uint32_t startTr = static_cast<uint32_t>(cropY) / desc.tileHeight;
        const uint32_t endTr = static_cast<uint32_t>(cropY + cropH - 1) / desc.tileHeight;
        std::vector<uint32_t> activeTiles;
        activeTiles.reserve(static_cast<size_t>(endTr - startTr + 1) * (endTc - startTc + 1));
        for (uint32_t tr = startTr; tr <= endTr && tr < tilesPerCol; ++tr) {
            for (uint32_t tc = startTc; tc <= endTc && tc < tilesPerRow; ++tc) {
                activeTiles.push_back(tr * tilesPerRow + tc);
            }
        }

        const size_t tileRowBytes = static_cast<size_t>(desc.tileWidth) * pixelStride;
        const size_t tileBytes = tileRowBytes * desc.tileHeight;

        auto processTile = [&](uint32_t tileIdx, std::vector<uint8_t>& localBuf,
                               std::vector<uint8_t>& predictorBuf, std::vector<uint8_t>& rgb8Buf) {
            if (decodeFailed.load(std::memory_order_relaxed) || decodeCancelled.load(std::memory_order_relaxed)) return;
            if (ctx.checkCancel && ctx.checkCancel()) {
                decodeCancelled.store(true, std::memory_order_relaxed);
                return;
            }

            int tileX = static_cast<int>((tileIdx % tilesPerRow) * desc.tileWidth);
            int tileY = static_cast<int>((tileIdx / tilesPerRow) * desc.tileHeight);
            int unitW = (std::min)(static_cast<int>(desc.tileWidth), static_cast<int>(desc.width) - tileX);
            int unitH = (std::min)(static_cast<int>(desc.tileHeight), static_cast<int>(desc.height) - tileY);

            int intersectX = (std::max)(cropX, tileX);
            int intersectEndX = (std::min)(cropX + cropW, tileX + unitW);
            int intersectY = (std::max)(cropY, tileY);
            int intersectEndY = (std::min)(cropY + cropH, tileY + unitH);
            if (intersectX >= intersectEndX || intersectY >= intersectEndY) return;

            uint64_t offset = desc.offsets[tileIdx];
            uint64_t byteCount = desc.byteCounts[tileIdx];
            if (offset > size || byteCount > size - offset) {
                decodeFailed.store(true, std::memory_order_relaxed);
                return;
            }

            const uint8_t* tileData = nullptr;
            if (desc.compression == 1) {
                if (tileBytes > size - offset) {
                    decodeFailed.store(true, std::memory_order_relaxed);
                    return;
                }
                tileData = data + offset;
            } else {
                if (localBuf.size() < tileBytes) localBuf.resize(tileBytes);
                bool ok = false;
                if (desc.compression == 32773) ok = DecompressPackBits(data + offset, byteCount, localBuf.data(), tileBytes);
                else if (desc.compression == 5) ok = DecompressLzw(data + offset, byteCount, localBuf.data(), tileBytes);
                else if (desc.compression == 8 || desc.compression == 32946) ok = DecompressDeflate(data + offset, byteCount, localBuf.data(), tileBytes);
                if (!ok) {
                    decodeFailed.store(true, std::memory_order_relaxed);
                    return;
                }
                tileData = localBuf.data();
            }

            if (predictor == 2) {
                uint8_t* mutableData = nullptr;
                if (desc.compression == 1) {
                    if (predictorBuf.size() < tileBytes) predictorBuf.resize(tileBytes);
                    std::memcpy(predictorBuf.data(), tileData, tileBytes);
                    mutableData = predictorBuf.data();
                    tileData = mutableData;
                } else {
                    mutableData = const_cast<uint8_t*>(tileData);
                }
                const int localYStart = intersectY - tileY;
                const int localYEnd = intersectEndY - tileY;
                const int localXEnd = intersectEndX - tileX;
                for (int y = localYStart; y < localYEnd; ++y) {
                    uint8_t* rowData = mutableData + static_cast<size_t>(y) * tileRowBytes;
                    for (int x = 1; x < localXEnd; ++x) {
                        for (uint32_t c = 0; c < pixelStride; ++c) {
                            rowData[x * pixelStride + c] = static_cast<uint8_t>(
                                rowData[x * pixelStride + c] + rowData[(x - 1) * pixelStride + c]);
                        }
                    }
                }
            }

            for (int y = intersectY; y < intersectEndY; ++y) {
                int localY = y - tileY;
                int outY = y - cropY;
                const uint8_t* srcRow = tileData + static_cast<size_t>(localY) * tileRowBytes;
                uint8_t* dstRow = pixels + static_cast<size_t>(outY) * outStride;

                if (photometric == 0 || photometric == 1) {
                    for (int x = intersectX; x < intersectEndX; ++x) {
                        int localX = x - tileX;
                        int outX = x - cropX;
                        uint8_t val = srcRow[localX * pixelStride + highByteOffset];
                        if (photometric == 0) val = static_cast<uint8_t>(255 - val);
                        uint8_t a = (samples > 1) ? srcRow[localX * pixelStride + bytesPerSample + highByteOffset] : 255;
                        if (samples > 1 && desc.extraSamples != 1) {
                            val = static_cast<uint8_t>((val * a + 127) / 255);
                        }
                        dstRow[outX * 4 + 0] = val;
                        dstRow[outX * 4 + 1] = val;
                        dstRow[outX * 4 + 2] = val;
                        dstRow[outX * 4 + 3] = a;
                    }
                } else if (photometric == 2) {
                    int runWidth = intersectEndX - intersectX;
                    if (bytesPerSample == 2 && samples == 3 && highByteOffset == 1) {
                        int localXStart = intersectX - tileX;
                        int outXStart = intersectX - cropX;
                        if (rgb8Buf.size() < static_cast<size_t>(runWidth) * 3) rgb8Buf.resize(static_cast<size_t>(runWidth) * 3);
                        const uint16_t* src16 = reinterpret_cast<const uint16_t*>(srcRow + localXStart * pixelStride);
                        uint8_t* dst32 = dstRow + outXStart * 4;
                        ImageLoaderSimd::Pack16to8(src16, rgb8Buf.data(), runWidth * 3);
                        ImageLoaderSimd::ConvertRGBToBGRA(rgb8Buf.data(), dst32, runWidth, 1, runWidth * 4);
                    } else {
                        for (int x = intersectX; x < intersectEndX; ++x) {
                            int localX = x - tileX;
                            int outX = x - cropX;
                            uint8_t r = srcRow[localX * pixelStride + 0 * bytesPerSample + highByteOffset];
                            uint8_t g = srcRow[localX * pixelStride + 1 * bytesPerSample + highByteOffset];
                            uint8_t b = srcRow[localX * pixelStride + 2 * bytesPerSample + highByteOffset];
                            uint8_t a = (samples >= 4) ? srcRow[localX * pixelStride + 3 * bytesPerSample + highByteOffset] : 255;
                            if (samples >= 4 && desc.extraSamples != 1) {
                                r = static_cast<uint8_t>((r * a + 127) / 255);
                                g = static_cast<uint8_t>((g * a + 127) / 255);
                                b = static_cast<uint8_t>((b * a + 127) / 255);
                            }
                            dstRow[outX * 4 + 0] = b;
                            dstRow[outX * 4 + 1] = g;
                            dstRow[outX * 4 + 2] = r;
                            dstRow[outX * 4 + 3] = a;
                        }
                    }
                } else if (photometric == 3) {
                    if (desc.colorMap.size() >= 768) {
                        for (int x = intersectX; x < intersectEndX; ++x) {
                            int localX = x - tileX;
                            int outX = x - cropX;
                            uint8_t idx = srcRow[localX * pixelStride + highByteOffset];
                            dstRow[outX * 4 + 0] = static_cast<uint8_t>(desc.colorMap[idx + 512] / 256);
                            dstRow[outX * 4 + 1] = static_cast<uint8_t>(desc.colorMap[idx + 256] / 256);
                            dstRow[outX * 4 + 2] = static_cast<uint8_t>(desc.colorMap[idx] / 256);
                            dstRow[outX * 4 + 3] = 255;
                        }
                    } else {
                        decodeFailed.store(true, std::memory_order_relaxed);
                    }
                } else if (photometric == 5) {
                    int localXStart = intersectX - tileX;
                    int outXStart = intersectX - cropX;
                    int runWidth = intersectEndX - intersectX;
                    bool cmykHasAlpha = (desc.samples >= 5) && (desc.extraSamples == 1 || desc.extraSamples == 2);
                    bool cmykPremultiply = (desc.extraSamples == 1);
                    if (bytesPerSample == 1) {
                        ConvertCmykToBgra(srcRow + localXStart * pixelStride, dstRow + outXStart * 4, runWidth, samples, cmykHasAlpha, cmykPremultiply, cmykXform.xform, cmykXform.lut.get());
                    } else {
                        for (int dx = 0; dx < runWidth; ++dx) {
                            uint8_t c = srcRow[(localXStart + dx) * pixelStride + 0 * bytesPerSample + highByteOffset];
                            uint8_t m = srcRow[(localXStart + dx) * pixelStride + 1 * bytesPerSample + highByteOffset];
                            uint8_t ye = srcRow[(localXStart + dx) * pixelStride + 2 * bytesPerSample + highByteOffset];
                            uint8_t k = (samples >= 4) ? srcRow[(localXStart + dx) * pixelStride + 3 * bytesPerSample + highByteOffset] : 0;
                            uint8_t a = (samples >= 5) ? srcRow[(localXStart + dx) * pixelStride + 4 * bytesPerSample + highByteOffset] : 255;
                            uint8_t r = static_cast<uint8_t>((255 - c) * (255 - k) / 255);
                            uint8_t g = static_cast<uint8_t>((255 - m) * (255 - k) / 255);
                            uint8_t b = static_cast<uint8_t>((255 - ye) * (255 - k) / 255);
                            if (samples >= 5 && cmykPremultiply) {
                                r = static_cast<uint8_t>((r * a + 127) / 255);
                                g = static_cast<uint8_t>((g * a + 127) / 255);
                                b = static_cast<uint8_t>((b * a + 127) / 255);
                            }
                            dstRow[(outXStart + dx) * 4 + 0] = b;
                            dstRow[(outXStart + dx) * 4 + 1] = g;
                            dstRow[(outXStart + dx) * 4 + 2] = r;
                            dstRow[(outXStart + dx) * 4 + 3] = a;
                        }
                    }
                }
            }
        };

        // Small ROI tiles (<= 640px) are already parallelized across HeavyLanePool workers.
        unsigned hw = std::thread::hardware_concurrency();
        unsigned nThreads = (cropH > 640 && activeTiles.size() >= 4)
                                ? (std::min<unsigned>)(hw ? hw : 4u, 8u)
                                : 1u;
        if (nThreads > activeTiles.size()) nThreads = static_cast<unsigned>(activeTiles.size());

        if (nThreads <= 1) {
            std::vector<uint8_t> localBuf, predictorBuf, rgb8Buf;
            for (uint32_t tileIdx : activeTiles) {
                processTile(tileIdx, localBuf, predictorBuf, rgb8Buf);
            }
        } else {
            std::atomic<size_t> nextIdx{0};
            std::vector<std::thread> pool;
            pool.reserve(nThreads);
            for (unsigned t = 0; t < nThreads; ++t) {
                pool.emplace_back([&]() {
                    std::vector<uint8_t> localBuf, predictorBuf, rgb8Buf;
                    while (!decodeFailed.load(std::memory_order_relaxed) &&
                           !decodeCancelled.load(std::memory_order_relaxed)) {
                        size_t idx = nextIdx.fetch_add(1, std::memory_order_relaxed);
                        if (idx >= activeTiles.size()) break;
                        processTile(activeTiles[idx], localBuf, predictorBuf, rgb8Buf);
                    }
                });
            }
            for (auto& th : pool) th.join();
        }
    } else {
        // Strip layout
        uint32_t rowsPerStrip = desc.rowsPerStrip;
        if (rowsPerStrip == 0 || rowsPerStrip > desc.height) {
            rowsPerStrip = desc.height;
        }

        uint32_t stripsCount = (desc.height + rowsPerStrip - 1) / rowsPerStrip;
        if (desc.offsets.size() < stripsCount || desc.byteCounts.size() < stripsCount) {
            return E_FAIL;
        }

        const int startStrip = cropY / static_cast<int>(rowsPerStrip);
        const int endStrip = (std::min)(static_cast<int>(stripsCount) - 1,
                                        (cropY + cropH - 1) / static_cast<int>(rowsPerStrip));
        const int activeStrips = endStrip - startStrip + 1;
        const int maxX = cropX + cropW;

        auto processStrip = [&](int stripIdx, std::vector<uint8_t>& localBuf,
                                std::vector<uint8_t>& predictorBuf, std::vector<uint8_t>& rgb8Buf) {
            if (decodeFailed.load(std::memory_order_relaxed) || decodeCancelled.load(std::memory_order_relaxed)) return;
            if (ctx.checkCancel && ctx.checkCancel()) {
                decodeCancelled.store(true, std::memory_order_relaxed);
                return;
            }

            int startY = stripIdx * static_cast<int>(rowsPerStrip);
            int unitH = (std::min)(static_cast<int>(rowsPerStrip), static_cast<int>(desc.height) - startY);
            int intersectY = (std::max)(cropY, startY);
            int intersectEndY = (std::min)(cropY + cropH, startY + unitH);
            if (intersectY >= intersectEndY) return;

            uint64_t offset = desc.offsets[stripIdx];
            uint64_t byteCount = desc.byteCounts[stripIdx];
            if (offset > size || byteCount > size - offset) {
                decodeFailed.store(true, std::memory_order_relaxed);
                return;
            }

            size_t stripBytes = static_cast<size_t>(unitH) * static_cast<size_t>(rowBytes);
            const uint8_t* stripData = nullptr;

            if (desc.compression == 1) {
                if (stripBytes > size - offset) {
                    decodeFailed.store(true, std::memory_order_relaxed);
                    return;
                }
                stripData = data + offset;
            } else {
                if (localBuf.size() < stripBytes) localBuf.resize(stripBytes);
                bool ok = false;
                if (desc.compression == 32773) ok = DecompressPackBits(data + offset, byteCount, localBuf.data(), stripBytes);
                else if (desc.compression == 5) ok = DecompressLzw(data + offset, byteCount, localBuf.data(), stripBytes);
                else if (desc.compression == 8 || desc.compression == 32946) ok = DecompressDeflate(data + offset, byteCount, localBuf.data(), stripBytes);
                if (!ok) {
                    decodeFailed.store(true, std::memory_order_relaxed);
                    return;
                }
                stripData = localBuf.data();
            }

            if (predictor == 2) {
                uint8_t* mutableData = nullptr;
                if (desc.compression == 1) {
                    if (predictorBuf.size() < stripBytes) predictorBuf.resize(stripBytes);
                    std::memcpy(predictorBuf.data(), stripData, stripBytes);
                    mutableData = predictorBuf.data();
                    stripData = mutableData;
                } else {
                    mutableData = const_cast<uint8_t*>(stripData);
                }
                const int localYStart = intersectY - startY;
                const int localYEnd = intersectEndY - startY;
                for (int y = localYStart; y < localYEnd; ++y) {
                    uint8_t* rowData = mutableData + static_cast<size_t>(y) * static_cast<size_t>(rowBytes);
                    // Only reconstruct up to maxX (skip pixels to the right of ROI).
                    for (int x = 1; x < maxX; ++x) {
                        for (uint32_t c = 0; c < pixelStride; ++c) {
                            rowData[x * pixelStride + c] = static_cast<uint8_t>(
                                rowData[x * pixelStride + c] + rowData[(x - 1) * pixelStride + c]);
                        }
                    }
                }
            }

            for (int y = intersectY; y < intersectEndY; ++y) {
                int localY = y - startY;
                int outY = y - cropY;
                const uint8_t* srcRow = stripData + static_cast<size_t>(localY) * static_cast<size_t>(rowBytes);
                uint8_t* dstRow = pixels + static_cast<size_t>(outY) * outStride;

                if (photometric == 0 || photometric == 1) {
                    for (int x = cropX; x < maxX; ++x) {
                        int outX = x - cropX;
                        uint8_t val = srcRow[x * pixelStride + highByteOffset];
                        if (photometric == 0) val = static_cast<uint8_t>(255 - val);
                        uint8_t a = (samples > 1) ? srcRow[x * pixelStride + bytesPerSample + highByteOffset] : 255;
                        if (samples > 1 && desc.extraSamples != 1) {
                            val = static_cast<uint8_t>((val * a + 127) / 255);
                        }
                        dstRow[outX * 4 + 0] = val;
                        dstRow[outX * 4 + 1] = val;
                        dstRow[outX * 4 + 2] = val;
                        dstRow[outX * 4 + 3] = a;
                    }
                } else if (photometric == 2) {
                    if (bytesPerSample == 2 && samples == 3 && highByteOffset == 1) {
                        if (rgb8Buf.size() < static_cast<size_t>(cropW) * 3) rgb8Buf.resize(static_cast<size_t>(cropW) * 3);
                        const uint16_t* src16 = reinterpret_cast<const uint16_t*>(srcRow + cropX * pixelStride);
                        ImageLoaderSimd::Pack16to8(src16, rgb8Buf.data(), cropW * 3);
                        ImageLoaderSimd::ConvertRGBToBGRA(rgb8Buf.data(), dstRow, cropW, 1, cropW * 4);
                    } else {
                        for (int x = cropX; x < maxX; ++x) {
                            int outX = x - cropX;
                            uint8_t r = srcRow[x * pixelStride + 0 * bytesPerSample + highByteOffset];
                            uint8_t g = srcRow[x * pixelStride + 1 * bytesPerSample + highByteOffset];
                            uint8_t b = srcRow[x * pixelStride + 2 * bytesPerSample + highByteOffset];
                            uint8_t a = (samples >= 4) ? srcRow[x * pixelStride + 3 * bytesPerSample + highByteOffset] : 255;
                            if (samples >= 4 && desc.extraSamples != 1) {
                                r = static_cast<uint8_t>((r * a + 127) / 255);
                                g = static_cast<uint8_t>((g * a + 127) / 255);
                                b = static_cast<uint8_t>((b * a + 127) / 255);
                            }
                            dstRow[outX * 4 + 0] = b;
                            dstRow[outX * 4 + 1] = g;
                            dstRow[outX * 4 + 2] = r;
                            dstRow[outX * 4 + 3] = a;
                        }
                    }
                } else if (photometric == 3) {
                    if (desc.colorMap.size() >= 768) {
                        for (int x = cropX; x < maxX; ++x) {
                            int outX = x - cropX;
                            uint8_t idx = srcRow[x * pixelStride + highByteOffset];
                            dstRow[outX * 4 + 0] = static_cast<uint8_t>(desc.colorMap[idx + 512] / 256);
                            dstRow[outX * 4 + 1] = static_cast<uint8_t>(desc.colorMap[idx + 256] / 256);
                            dstRow[outX * 4 + 2] = static_cast<uint8_t>(desc.colorMap[idx] / 256);
                            dstRow[outX * 4 + 3] = 255;
                        }
                    } else {
                        decodeFailed.store(true, std::memory_order_relaxed);
                    }
                } else if (photometric == 5) {
                    bool cmykHasAlpha = (desc.samples >= 5) && (desc.extraSamples == 1 || desc.extraSamples == 2);
                    bool cmykPremultiply = (desc.extraSamples == 1);
                    if (bytesPerSample == 1) {
                        ConvertCmykToBgra(srcRow + cropX * pixelStride, dstRow, cropW, samples, cmykHasAlpha, cmykPremultiply, cmykXform.xform, cmykXform.lut.get());
                    } else {
                        for (int dx = 0; dx < cropW; ++dx) {
                            uint8_t c = srcRow[(cropX + dx) * pixelStride + 0 * bytesPerSample + highByteOffset];
                            uint8_t m = srcRow[(cropX + dx) * pixelStride + 1 * bytesPerSample + highByteOffset];
                            uint8_t ye = srcRow[(cropX + dx) * pixelStride + 2 * bytesPerSample + highByteOffset];
                            uint8_t k = (samples >= 4) ? srcRow[(cropX + dx) * pixelStride + 3 * bytesPerSample + highByteOffset] : 0;
                            uint8_t a = (samples >= 5) ? srcRow[(cropX + dx) * pixelStride + 4 * bytesPerSample + highByteOffset] : 255;
                            uint8_t r = static_cast<uint8_t>((255 - c) * (255 - k) / 255);
                            uint8_t g = static_cast<uint8_t>((255 - m) * (255 - k) / 255);
                            uint8_t b = static_cast<uint8_t>((255 - ye) * (255 - k) / 255);
                            if (samples >= 5 && cmykPremultiply) {
                                r = static_cast<uint8_t>((r * a + 127) / 255);
                                g = static_cast<uint8_t>((g * a + 127) / 255);
                                b = static_cast<uint8_t>((b * a + 127) / 255);
                            }
                            dstRow[dx * 4 + 0] = b;
                            dstRow[dx * 4 + 1] = g;
                            dstRow[dx * 4 + 2] = r;
                            dstRow[dx * 4 + 3] = a;
                        }
                    }
                }
            }
        };

        unsigned hw = std::thread::hardware_concurrency();
        unsigned nThreads = (cropH > 640 && activeStrips >= 4)
                                ? (std::min<unsigned>)(hw ? hw : 4u, 8u)
                                : 1u;
        if (nThreads > static_cast<unsigned>(activeStrips)) nThreads = static_cast<unsigned>(activeStrips);

        if (nThreads <= 1) {
            std::vector<uint8_t> localBuf, predictorBuf, rgb8Buf;
            for (int i = startStrip; i <= endStrip; ++i) {
                processStrip(i, localBuf, predictorBuf, rgb8Buf);
            }
        } else {
            std::atomic<int> nextStrip{startStrip};
            std::vector<std::thread> pool;
            pool.reserve(nThreads);
            for (unsigned t = 0; t < nThreads; ++t) {
                pool.emplace_back([&]() {
                    std::vector<uint8_t> localBuf, predictorBuf, rgb8Buf;
                    while (!decodeFailed.load(std::memory_order_relaxed) &&
                           !decodeCancelled.load(std::memory_order_relaxed)) {
                        int s = nextStrip.fetch_add(1, std::memory_order_relaxed);
                        if (s > endStrip) break;
                        processStrip(s, localBuf, predictorBuf, rgb8Buf);
                    }
                });
            }
            for (auto& th : pool) th.join();
        }
    }

    if (decodeCancelled.load(std::memory_order_relaxed)) {
        return E_ABORT;
    }
    if (decodeFailed.load(std::memory_order_relaxed)) {
        return E_FAIL;
    }

    // Setup DecodeResult
    result.pixels = pixels;
    result.width = cropW;
    result.height = cropH;
    result.stride = outStride;
    result.format = PixelFormat::BGRA8888;
    result.success = true;

    // Setup Metadata
    result.metadata.Width = desc.width;
    result.metadata.Height = desc.height;
    result.metadata.Format = L"TIFF";

    // Alpha detection: extra samples beyond what photometric requires
    if (photometric == 2) // RGB needs 3; 4+ means alpha
      result.metadata.hasAlpha = (desc.samples >= 4) || (desc.extraSamples > 0);
    else if (photometric == 0 || photometric == 1) // Grayscale needs 1; 2+ means alpha
      result.metadata.hasAlpha = (desc.samples >= 2) || (desc.extraSamples > 0);
    else if (photometric == 5)
      result.metadata.hasAlpha = (desc.samples >= 5) && (desc.extraSamples == 1 || desc.extraSamples == 2);
    
    wchar_t details[128];
    const wchar_t* compStr = L"";
    if (desc.compression == 1) compStr = L"Uncompressed";
    else if (desc.compression == 32773) compStr = L"PackBits";
    else if (desc.compression == 5) compStr = L"LZW";
    else if (desc.compression == 8 || desc.compression == 32946) compStr = L"Deflate";

    const wchar_t* photoStr = L"";
    if (photometric == 0 || photometric == 1) photoStr = L"Grayscale";
    else if (photometric == 2) photoStr = L"RGB";
    else if (photometric == 3) photoStr = L"Palette";
    else if (photometric == 5) photoStr = L"CMYK";

    swprintf_s(details, L"8-bit %s %s Lossless", photoStr, compStr);
    result.metadata.FormatDetails = details;
    result.metadata.ExifOrientation = desc.orientation;
    result.metadata.LoaderName = L"MiniTIFF";

    if (!desc.iccProfile.empty() && desc.photometric != 5) {
        result.metadata.iccProfileData.assign(desc.iccProfile.begin(), desc.iccProfile.end());
        result.metadata.HasEmbeddedColorProfile = true;
    } else {
        result.metadata.HasEmbeddedColorProfile = false;
        result.metadata.colorInfo.dataSpace = QuickView::PixelDataSpace::EncodedSdr;
    }

    return S_OK;
}

// ---------------------------------------------------------------------------
// Reduced-resolution IFD selection (thumbnail/preview acceleration).
// Large TIFFs often embed a pyramid of reduced-resolution sub-IFDs or an
// explicit thumbnail subfile. For a small thumbnail we only need to decode the
// smallest IFD that is still >= the target size, instead of the
// full-resolution primary IFD. This turns a multi-hundred-megapixel decode
// into a tiny one.
// ---------------------------------------------------------------------------
struct IfdInfo {
    uint64_t off = 0;
    uint64_t entryCount = 0;
    uint32_t w = 0;
    uint32_t h = 0;
    uint16_t newSubfileType = 0;
};

// Parse width/height/newSubfileType and collect SubIFD offsets from one IFD (Classic + BigTIFF).
static bool ParseIfdDims(const uint8_t* data, size_t size, bool le, bool isBigTiff, uint64_t off,
                         IfdInfo& info, std::vector<uint64_t>& subOffsets) {
    auto rd16 = [&](uint64_t o) -> uint16_t {
        if (o > size || size - o < 2) return 0;
        if (le) return static_cast<uint16_t>(data[o] | (data[o + 1] << 8));
        return static_cast<uint16_t>((data[o] << 8) | data[o + 1]);
    };
    auto rd32 = [&](uint64_t o) -> uint32_t {
        if (o > size || size - o < 4) return 0;
        if (le) return data[o] | (data[o + 1] << 8) | (data[o + 2] << 16) | (data[o + 3] << 24);
        return (data[o] << 24) | (data[o + 1] << 16) | (data[o + 2] << 8) | data[o + 3];
    };
    auto rd64 = [&](uint64_t o) -> uint64_t {
        if (o > size || size - o < 8) return 0;
        if (le) return static_cast<uint64_t>(rd32(o)) | (static_cast<uint64_t>(rd32(o + 4)) << 32);
        return (static_cast<uint64_t>(rd32(o)) << 32) | static_cast<uint64_t>(rd32(o + 4));
    };
    const uint64_t countBytes = isBigTiff ? 8ULL : 2ULL;
    const uint64_t entrySize = isBigTiff ? 20ULL : 12ULL;
    const uint64_t valRel = isBigTiff ? 12ULL : 8ULL;
    const uint64_t inlineMax = isBigTiff ? 8ULL : 4ULL;

    if (off > size || size - off < countBytes) return false;
    uint64_t n = isBigTiff ? rd64(off) : static_cast<uint64_t>(rd16(off));
    if (n > 65535ULL) return false;
    uint64_t cur = off + countBytes;
    if (cur > size || n * entrySize > size - cur) return false;

    uint64_t subEntryOff = 0, subIfdsCount = 0;
    uint16_t subIfdsType = 0;
    for (uint64_t i = 0; i < n; ++i) {
        uint64_t e = cur + i * entrySize;
        uint16_t tag = rd16(e);
        uint16_t type = rd16(e + 2);
        uint64_t cnt = isBigTiff ? rd64(e + 4) : static_cast<uint64_t>(rd32(e + 4));
        auto readScalar = [&]() -> uint32_t {
            if (type == 3) return rd16(e + valRel);
            if (type == 4) return rd32(e + valRel);
            if (type == 16 || type == 18) return static_cast<uint32_t>(rd64(e + valRel));
            return 0;
        };
        switch (tag) {
            case 256: info.w = readScalar(); break;
            case 257: info.h = readScalar(); break;
            case 254: info.newSubfileType = static_cast<uint16_t>(readScalar()); break;
            case 0x014A: // SubIFDs
                subEntryOff = e; subIfdsCount = cnt; subIfdsType = type; break;
            default: break;
        }
    }
    info.off = off;
    info.entryCount = n;
    if (subIfdsCount > 0 && subIfdsCount < 1024 &&
        (subIfdsType == 4 || subIfdsType == 13 || subIfdsType == 16 || subIfdsType == 18)) {
        const uint64_t elemSize = (subIfdsType == 16 || subIfdsType == 18) ? 8ULL : 4ULL;
        const uint64_t totalBytes = subIfdsCount * elemSize;
        const uint64_t arrOff = (totalBytes <= inlineMax)
                                    ? (subEntryOff + valRel)
                                    : (isBigTiff ? rd64(subEntryOff + valRel) : static_cast<uint64_t>(rd32(subEntryOff + valRel)));
        if (arrOff <= size && totalBytes <= size - arrOff) {
            for (uint64_t i = 0; i < subIfdsCount; ++i) {
                uint64_t subOff = (elemSize == 8ULL) ? rd64(arrOff + i * 8ULL) : static_cast<uint64_t>(rd32(arrOff + i * 4ULL));
                if (subOff > 0) subOffsets.push_back(subOff);
            }
        }
    }
    return true;
}

static std::vector<IfdInfo> EnumerateTiffIfds(const uint8_t* data, size_t size) {
    std::vector<IfdInfo> out;
    bool le = false, isBigTiff = false;
    if (!DetectTiffHeader(data, size, le, isBigTiff)) return out;
    auto rd32 = [&](uint64_t o) -> uint32_t {
        if (o > size || size - o < 4) return 0;
        if (le) return data[o] | (data[o + 1] << 8) | (data[o + 2] << 16) | (data[o + 3] << 24);
        return (data[o] << 24) | (data[o + 1] << 16) | (data[o + 2] << 8) | data[o + 3];
    };
    auto rd64 = [&](uint64_t o) -> uint64_t {
        if (o > size || size - o < 8) return 0;
        if (le) return static_cast<uint64_t>(rd32(o)) | (static_cast<uint64_t>(rd32(o + 4)) << 32);
        return (static_cast<uint64_t>(rd32(o)) << 32) | static_cast<uint64_t>(rd32(o + 4));
    };
    uint64_t off = isBigTiff ? rd64(8) : static_cast<uint64_t>(rd32(4));
    const uint64_t countBytes = isBigTiff ? 8ULL : 2ULL;
    const uint64_t entrySize = isBigTiff ? 20ULL : 12ULL;
    const uint64_t nextBytes = isBigTiff ? 8ULL : 4ULL;
    std::vector<uint64_t> visited;
    int guard = 0;
    while (off != 0 && off <= size && size - off >= countBytes && guard++ < 256) {
        bool dup = false;
        for (uint64_t v : visited) if (v == off) { dup = true; break; }
        if (dup) break;
        visited.push_back(off);
        IfdInfo info;
        std::vector<uint64_t> subs;
        if (!ParseIfdDims(data, size, le, isBigTiff, off, info, subs)) break;
        out.push_back(info);
        for (uint64_t s : subs) {
            IfdInfo sinfo;
            std::vector<uint64_t> dummy;
            if (ParseIfdDims(data, size, le, isBigTiff, s, sinfo, dummy)) out.push_back(sinfo);
        }
        uint64_t nextPos = off + countBytes + info.entryCount * entrySize;
        if (nextPos > size || size - nextPos < nextBytes) break;
        off = isBigTiff ? rd64(nextPos) : static_cast<uint64_t>(rd32(nextPos));
    }
    return out;
}

static const IfdInfo* SelectThumbIfd(const std::vector<IfdInfo>& ifds, uint32_t targetPx,
                                     uint32_t minAcceptPx = 64) {
    if (ifds.empty()) return nullptr;

    // 1) Smallest IFD whose max dimension >= targetPx (exact or larger mipmap)
    const IfdInfo* bestAdequate = nullptr;
    uint32_t bestMax = UINT32_MAX;
    for (auto& i : ifds) {
        uint32_t m = std::max(i.w, i.h);
        if (m >= targetPx && m < bestMax) {
            bestAdequate = &i;
            bestMax = m;
        }
    }
    if (bestAdequate) return bestAdequate;

    // 2) Explicit thumbnail subfile (NewSubfileType bit0/bit1), even if slightly smaller
    // than targetPx (e.g. 200x200), as long as it reaches minAcceptPx. Avoiding decoding
    // 20MP~100MP full-res for a 256px thumbnail is a 100x+ speedup.
    for (auto& i : ifds) {
        if ((i.newSubfileType & 0x1) && i.w >= 64 && i.h >= 64 &&
            std::max(i.w, i.h) >= minAcceptPx) {
            return &i;
        }
    }

    // 3) Largest sub-IFD that is still smaller than targetPx, if primary IFD is huge (> 1024px)
    const IfdInfo* primary = &ifds[0];
    if (primary->w > 1024 || primary->h > 1024) {
        const IfdInfo* bestSub = nullptr;
        uint32_t bestSubM = 0;
        for (auto& i : ifds) {
            if (&i == primary) continue;
            uint32_t m = std::max(i.w, i.h);
            if (m >= 64 && m >= minAcceptPx && m > bestSubM) {
                bestSub = &i;
                bestSubM = m;
            }
        }
        if (bestSub) return bestSub;
    }

    // 4) Fallback: largest IFD (primary full-res) — caller decodes full res
    const IfdInfo* best = &ifds[0];
    uint32_t bm = 0;
    for (auto& i : ifds) {
        uint32_t m = std::max(i.w, i.h);
        if (m > bm) { best = &i; bm = m; }
    }
    return best;
}

// ---------------------------------------------------------------------------
// Uncompressed-preview fast path (thumbnail acceleration).
// For an UNCOMPRESSED, stripped, 8-bit, chunky, no-predictor TIFF (the common
// case for flat scanned/prepress artwork), the pixel bytes are already laid out
// raw in the file. A thumbnail only needs a strided subset of them, so instead
// of reading + decoding the full image and then downscaling, we seek straight
// to each sampled row and copy only the sampled pixels. This cuts I/O and
// memory by ~step^2 (often >1000x) and needs no decode loop / threading / GPU.
// Returns S_OK if it produced the thumbnail; otherwise the caller falls through
// to the normal LoadRegion decode (so we never regress to "no thumbnail").
// ---------------------------------------------------------------------------
static HRESULT LoadUncompressedPreview(const uint8_t* data, size_t size,
                                       const QuickView::Codec::DecodeContext& ctx,
                                       QuickView::Codec::DecodeResult& result,
                                       const TiffImageDesc& desc,
                                       uint32_t targetPx) {
    const uint32_t w = desc.width, h = desc.height;
    if (w == 0 || h == 0 || targetPx == 0) return E_FAIL;

    uint32_t step = (std::max)(w, h) / targetPx;
    if (step < 1) step = 1;
    // Already small enough: no win, let the normal decoder handle it.
    if (step == 1) return E_FAIL;

    uint32_t outW = (w + step - 1) / step;
    uint32_t outH = (h + step - 1) / step;

    const uint32_t samples = desc.samples;
    const uint32_t pixelStride = samples;            // bytesPerSample == 1
    const uint64_t rowBytes = static_cast<uint64_t>(w) * pixelStride;
    const uint32_t rowsPerStrip = (desc.rowsPerStrip == 0 || desc.rowsPerStrip > h)
                                      ? h : desc.rowsPerStrip;
    const uint64_t stripsCount = (h + rowsPerStrip - 1) / rowsPerStrip;
    if (desc.offsets.size() < stripsCount) return E_FAIL;

    // Validate every sampled row's source offset BEFORE allocating.
    for (uint32_t oy = 0; oy < outH; ++oy) {
        uint32_t sy0 = oy * step;
        if (sy0 >= h) break;
        uint32_t sy1 = (std::min)(sy0 + step, h);
        uint32_t rowSpan = sy1 - sy0;
        uint32_t ySamples = (step <= 12) ? rowSpan
                          : (step <= 32) ? (std::min)(rowSpan, 4u)
                                         : 1u;
        for (uint32_t gy = 0; gy < ySamples; ++gy) {
            uint32_t sy = (ySamples == rowSpan) ? (sy0 + gy) : (sy0 + (gy * rowSpan) / ySamples);
            if (sy >= h) sy = h - 1;
            uint32_t strip = sy / rowsPerStrip;
            uint64_t rowOff = desc.offsets[strip] + (static_cast<uint64_t>(sy) - strip * rowsPerStrip) * rowBytes;
            if (rowOff + rowBytes > size) return E_FAIL;
        }
    }

    int outStride = ((outW * 4) + 63) & ~63;          // 64-byte aligned, like LoadRegion
    size_t total = static_cast<size_t>(outStride) * outH;
    uint8_t* pixels = ctx.allocator(total);
    if (!pixels) return E_OUTOFMEMORY;
    std::memset(pixels, 0, total);

    const uint16_t photometric = desc.photometric;

    // CMYK ICC transform for the preview fast path (same rationale as LoadRegion).
    // If no embedded ICC exists, Build() automatically falls back to Adobe standard CMYK ICC.
    CmykIccXform cmykXform;
    if (photometric == 5) {
        const uint8_t* profData = desc.iccProfile.empty() ? nullptr : desc.iccProfile.data();
        size_t profLen = desc.iccProfile.empty() ? 0 : desc.iccProfile.size();
        if (cmykXform.Build(profData, profLen))
            QvCmykDbg(profData ? "QV: CMYK(preview) decoded via embedded ICC LUT\n"
                               : "QV: CMYK(preview) decoded via Adobe standard ICC LUT\n");
        else
            QvCmykDbg("QV: CMYK(preview) ICC build failed -> naive fallback\n");
    }

    const bool cmykHasAlpha = (desc.samples >= 5) && (desc.extraSamples == 1 || desc.extraSamples == 2);

    auto processRow = [&](uint32_t oy) {
        uint8_t* dstRow = pixels + static_cast<size_t>(oy) * outStride;
        BoxSampleUncompressedRow(data, desc, rowBytes, rowsPerStrip,
                                 0, 0, w, h, oy, outW, step,
                                 cmykXform, cmykHasAlpha, dstRow);
    };

    {
        unsigned hw = std::thread::hardware_concurrency();
        unsigned nThreads = (std::min<unsigned>)(hw ? hw : 4u, 8u);
        if (outH < nThreads * 2) nThreads = 1;
        if (nThreads <= 1) {
            for (uint32_t oy = 0; oy < outH; ++oy) processRow(oy);
        } else {
            std::vector<std::thread> pool;
            pool.reserve(nThreads);
            for (unsigned t = 0; t < nThreads; ++t) {
                pool.emplace_back([&, t]() {
                    for (uint32_t oy = t; oy < outH; oy += nThreads) processRow(oy);
                });
            }
            for (auto& th : pool) th.join();
        }
    }

    result.pixels = pixels;
    result.width = outW;
    result.height = outH;
    result.stride = outStride;
    result.format = PixelFormat::BGRA8888;
    result.success = true;

    result.metadata.Width = w;
    result.metadata.Height = h;
    result.metadata.Format = L"TIFF";
    if (photometric == 2)
        result.metadata.hasAlpha = (samples >= 4) || (desc.extraSamples > 0);
    else if (photometric == 0 || photometric == 1)
        result.metadata.hasAlpha = (samples >= 2) || (desc.extraSamples > 0);
    else if (photometric == 5)
        result.metadata.hasAlpha = (desc.samples >= 5) && (desc.extraSamples == 1 || desc.extraSamples == 2);
    result.metadata.ExifOrientation = desc.orientation;
    result.metadata.LoaderName = L"MiniTIFF";
    result.metadata.HasEmbeddedColorProfile = false;
    result.metadata.colorInfo.dataSpace = QuickView::PixelDataSpace::EncodedSdr;

    return S_OK;
}

// ---------------------------------------------------------------------------
// Compressed multi-strip sampled preview (thumbnail acceleration).
// A large share of prepress TIFFs are LZW/PackBits/Deflate with many small
// strips (e.g. 12-13 rows per strip) and 4-6 samples per pixel (CMYK+spot).
// The full decode inflates EVERY strip, undoes the predictor on the whole
// image and converts every pixel to BGRA before the caller downscales to
// ~256px — seconds of CPU plus a w*h*4 intermediate for each file.
// A thumbnail only needs ~1 source row per `step` rows, so:
//   1. decompress ONLY the strips that contain sampled rows,
//   2. undo the horizontal predictor on just those rows,
//   3. box-average each sampled row horizontally; CMYK rows are gathered
//      into one contiguous buffer and converted with a single lcms2 call.
// I/O and decompression shrink roughly by the skipped-strips fraction, the
// conversion by step, and the giant intermediate disappears entirely.
// Returns S_OK if it produced the thumbnail; otherwise the caller falls
// through to the normal LoadRegion decode (never regress to "no thumbnail").
// ---------------------------------------------------------------------------
static HRESULT LoadCompressedSampledPreview(const uint8_t* data, size_t size,
                                            const QuickView::Codec::DecodeContext& ctx,
                                            QuickView::Codec::DecodeResult& result,
                                            const TiffImageDesc& desc,
                                            uint32_t targetPx) {
    const uint32_t w = desc.width, h = desc.height;
    if (w == 0 || h == 0 || targetPx == 0) return E_FAIL;

    uint32_t step = (std::max)(w, h) / targetPx;
    if (step < 2) return E_FAIL; // Require at least 2x downscale (covers 4096px Titan bases on 10K-16K TIFFs)

    const uint32_t outW = (w + step - 1) / step;
    const uint32_t outH = (h + step - 1) / step;
    if (outW == 0 || outH == 0) return E_FAIL;
    // Require a real reduction (at least 4x fewer pixels), otherwise full decode is fine.
    if (static_cast<uint64_t>(w) * h < static_cast<uint64_t>(outW) * outH * 4)
        return E_FAIL;

    const uint32_t samples = desc.samples;
    const uint32_t pixelStride = samples; // gated to bitsPerSample == 8
    const uint64_t rowBytes = static_cast<uint64_t>(w) * pixelStride;
    const uint32_t rowsPerStrip = (desc.rowsPerStrip == 0 || desc.rowsPerStrip > h)
                                      ? h : desc.rowsPerStrip;
    const uint64_t stripsCount = (h + rowsPerStrip - 1) / rowsPerStrip;
    if (stripsCount < 4) return E_FAIL; // single/few-strip files: nothing to skip
    if (desc.offsets.size() < stripsCount || desc.byteCounts.size() < stripsCount)
        return E_FAIL;

    // Source row sampled for each output row: vertical center of its band.
    // Monotonically nondecreasing, so the output rows mapping to one strip
    // form a contiguous range — build the per-strip work list in one pass.
    struct StripJob { uint32_t strip; uint32_t oyBegin; uint32_t oyEnd; };
    std::vector<StripJob> jobs;
    jobs.reserve(outH);
    {
        uint32_t oy = 0;
        for (uint64_t s = 0; s < stripsCount && oy < outH; ++s) {
            const uint64_t stripStart = s * rowsPerStrip;
            const uint32_t unitH = static_cast<uint32_t>(
                (std::min<uint64_t>)(rowsPerStrip, h - stripStart));
            const uint32_t begin = oy;
            while (oy < outH) {
                uint64_t sy = static_cast<uint64_t>(oy) * step + step / 2;
                if (sy >= h) sy = h - 1;
                if (sy < stripStart || sy >= stripStart + unitH) break;
                ++oy;
            }
            if (oy > begin) jobs.push_back({static_cast<uint32_t>(s), begin, oy});
        }
        if (oy < outH) return E_FAIL; // mapping gap: fall back to full decode
    }
    // Nothing skipped (every strip is needed): still worth it when the
    // conversion dominates, but bail out on tiny files where it is not.
    if (jobs.size() >= stripsCount && static_cast<uint64_t>(w) * h < 4'000'000)
        return E_FAIL;

    int outStride = ((outW * 4) + 63) & ~63;
    size_t total = static_cast<size_t>(outStride) * outH;
    uint8_t* pixels = ctx.allocator(total);
    if (!pixels) return E_OUTOFMEMORY;
    std::memset(pixels, 0, total);

    const uint16_t photometric = desc.photometric;

    CmykIccXform cmykXform;
    if (photometric == 5) {
        const uint8_t* profData = desc.iccProfile.empty() ? nullptr : desc.iccProfile.data();
        size_t profLen = desc.iccProfile.empty() ? 0 : desc.iccProfile.size();
        if (cmykXform.Build(profData, profLen))
            QvCmykDbg(profData ? "QV: CMYK(sampled) decoded via embedded ICC (lcms2)\n"
                               : "QV: CMYK(sampled) decoded via Adobe standard ICC (lcms2)\n");
        else
            QvCmykDbg("QV: CMYK(sampled) ICC build failed -> naive fallback\n");
    }
    const bool cmykHasAlpha = (desc.samples >= 5) && (desc.extraSamples == 1 || desc.extraSamples == 2);
    const bool cmykPremultiply = (desc.extraSamples == 1);

    std::atomic<bool> decodeFailed{false};
    std::atomic<bool> decodeCancelled{false};

    // Process one strip: decompress, then convert each output row mapped to it.
    // Each job writes disjoint output rows; shared state below is read-only
    // (cmykXform is thread-safe because Build() sets cmsFLAGS_NOCACHE).
    auto processJob = [&](int ji) {
        if (decodeFailed.load(std::memory_order_relaxed) ||
            decodeCancelled.load(std::memory_order_relaxed)) return;
        if (ctx.checkCancel && ctx.checkCancel()) {
            decodeCancelled.store(true, std::memory_order_relaxed);
            return;
        }
        const StripJob& job = jobs[ji];
        const uint64_t stripStart = static_cast<uint64_t>(job.strip) * rowsPerStrip;
        const uint32_t unitH = static_cast<uint32_t>(
            (std::min<uint64_t>)(rowsPerStrip, h - stripStart));
        const uint64_t offset = desc.offsets[job.strip];
        const uint64_t byteCount = desc.byteCounts[job.strip];
        if (offset + byteCount > size) {
            decodeFailed.store(true, std::memory_order_relaxed);
            return;
        }

        std::vector<uint8_t> stripBuf(static_cast<size_t>(unitH) * rowBytes);
        bool ok = false;
        switch (desc.compression) {
            case 32773:
                ok = DecompressPackBits(data + offset, byteCount,
                                        stripBuf.data(), stripBuf.size());
                break;
            case 5:
                ok = DecompressLzw(data + offset, byteCount,
                                   stripBuf.data(), stripBuf.size());
                break;
            case 8: case 32946:
                ok = DecompressDeflate(data + offset, byteCount,
                                       stripBuf.data(), stripBuf.size());
                break;
            default:
                ok = false;
                break;
        }
        if (!ok) {
            decodeFailed.store(true, std::memory_order_relaxed);
            return;
        }

        std::vector<uint8_t> cmykRow;
        if (photometric == 5) cmykRow.resize(static_cast<size_t>(outW) * samples);

        for (uint32_t oy = job.oyBegin; oy < job.oyEnd; ++oy) {
            uint64_t sy = static_cast<uint64_t>(oy) * step + step / 2;
            if (sy >= h) sy = h - 1;
            uint8_t* srcRow = stripBuf.data() +
                              static_cast<size_t>(sy - stripStart) * rowBytes;

            // Undo horizontal differencing (predictor 2) on this row only.
            if (desc.predictor == 2) {
                for (uint32_t x = 1; x < w; ++x)
                    for (uint32_t c = 0; c < pixelStride; ++c)
                        srcRow[x * pixelStride + c] +=
                            srcRow[(x - 1) * pixelStride + c];
            }

            uint8_t* dstRow = pixels + static_cast<size_t>(oy) * outStride;

            if (photometric == 5) {
                // CMYK cannot be averaged before conversion: gather the center
                // sample of each horizontal band, then convert the whole row.
                for (uint32_t ox = 0; ox < outW; ++ox) {
                    uint64_t sx = static_cast<uint64_t>(ox) * step + step / 2;
                    if (sx >= w) sx = w - 1;
                    memcpy(cmykRow.data() + static_cast<size_t>(ox) * samples,
                           srcRow + static_cast<size_t>(sx) * pixelStride,
                           samples);
                }
                ConvertCmykToBgra(cmykRow.data(), dstRow, static_cast<int>(outW),
                                  samples, cmykHasAlpha, cmykPremultiply, cmykXform.xform, cmykXform.lut.get());
                continue;
            }

            for (uint32_t ox = 0; ox < outW; ++ox) {
                const uint64_t x0 = static_cast<uint64_t>(ox) * step;
                const uint64_t x1 = (std::min<uint64_t>)(x0 + step, w);
                unsigned sum0 = 0, sum1 = 0, sum2 = 0, sum3 = 0;
                for (uint64_t x = x0; x < x1; ++x) {
                    const uint8_t* sp = srcRow + x * pixelStride;
                    if (photometric == 2) {
                        unsigned a = (samples >= 4) ? sp[3] : 255;
                        if (samples >= 4 && desc.extraSamples != 1) {
                            sum0 += sp[2] * a; sum1 += sp[1] * a; sum2 += sp[0] * a;
                            sum3 += a;
                        } else {
                            sum0 += sp[2]; sum1 += sp[1]; sum2 += sp[0]; sum3 += a;
                        }
                    } else {
                        unsigned v = sp[0];
                        if (photometric == 0) v = 255 - v;
                        unsigned a = (samples > 1) ? sp[1] : 255;
                        if (samples > 1 && desc.extraSamples != 1) {
                            sum0 += v * a; sum1 += v * a; sum2 += v * a; sum3 += a;
                        } else {
                            sum0 += v; sum1 += v; sum2 += v; sum3 += a;
                        }
                    }
                }
                const unsigned n = static_cast<unsigned>(x1 - x0);
                int o = static_cast<int>(ox) * 4;
                // Matches LoadRegion: when alpha is not flagged as straight
                // (extraSamples != 1) the output stays premultiplied, so the
                // average is taken over premultiplied components (v*a).
                dstRow[o + 0] = static_cast<uint8_t>(sum0 / n);
                dstRow[o + 1] = static_cast<uint8_t>(sum1 / n);
                dstRow[o + 2] = static_cast<uint8_t>(sum2 / n);
                dstRow[o + 3] = static_cast<uint8_t>(sum3 / n);
            }
        }
    };

    // Run jobs on a small thread pool with strided assignment (neighbouring
    // strips land on different threads, so scattered SMB reads overlap).
    // NOTE: the #pragma omp directives in this file are NO-OPS — the build
    // does not enable OpenMP — so the pool is done explicitly with std::thread.
    {
        unsigned hw = std::thread::hardware_concurrency();
        unsigned nThreads = (std::min<unsigned>)(hw ? hw : 4u, 8u);
        if (jobs.size() < nThreads * 2) nThreads = 1;
        if (nThreads <= 1) {
            for (int ji = 0; ji < static_cast<int>(jobs.size()); ++ji)
                processJob(ji);
        } else {
            std::vector<std::thread> pool;
            pool.reserve(nThreads);
            for (unsigned t = 0; t < nThreads; ++t) {
                pool.emplace_back([&, t]() {
                    for (size_t i = t; i < jobs.size(); i += nThreads)
                        processJob(static_cast<int>(i));
                });
            }
            for (auto& th : pool) th.join();
        }
    }

    if (decodeCancelled.load(std::memory_order_relaxed)) return E_ABORT;
    if (decodeFailed.load(std::memory_order_relaxed)) return E_FAIL;

    result.pixels = pixels;
    result.width = outW;
    result.height = outH;
    result.stride = outStride;
    result.format = PixelFormat::BGRA8888;
    result.success = true;

    result.metadata.Width = w;
    result.metadata.Height = h;
    result.metadata.Format = L"TIFF";
    if (photometric == 2)
        result.metadata.hasAlpha = (samples >= 4) || (desc.extraSamples > 0);
    else if (photometric == 0 || photometric == 1)
        result.metadata.hasAlpha = (samples >= 2) || (desc.extraSamples > 0);
    else if (photometric == 5)
        result.metadata.hasAlpha = (desc.samples >= 5) && (desc.extraSamples == 1 || desc.extraSamples == 2);
    result.metadata.ExifOrientation = desc.orientation;
    result.metadata.LoaderName = L"MiniTIFF Sampled";
    result.metadata.HasEmbeddedColorProfile = false;
    result.metadata.colorInfo.dataSpace = QuickView::PixelDataSpace::EncodedSdr;

    return S_OK;
}

// Choose a preview fast path (uncompressed or compressed sampled) or full decode.
static HRESULT DecodePreviewOrFull(const uint8_t* data, size_t size,
                                   const QuickView::Codec::DecodeContext& ctx,
                                   QuickView::Codec::DecodeResult& result,
                                   const TiffImageDesc& desc,
                                   uint32_t targetPx) {
    const bool wantsDownscale = ctx.forcePreview ||
        (ctx.targetWidth > 0 && ctx.targetHeight > 0 &&
         (static_cast<uint32_t>(ctx.targetWidth) < desc.width ||
          static_cast<uint32_t>(ctx.targetHeight) < desc.height));
    const uint32_t effTargetPx = (ctx.targetWidth > 0 && ctx.targetHeight > 0)
        ? (std::max)(static_cast<uint32_t>(ctx.targetWidth), static_cast<uint32_t>(ctx.targetHeight))
        : targetPx;

    if (wantsDownscale && desc.isTiled && desc.bitsPerSample == 8 &&
        desc.planarConfig == 1 && desc.predictor <= 2 &&
        (desc.photometric == 0 || desc.photometric == 1 || desc.photometric == 2
         || desc.photometric == 5)) {
        uint32_t step = (effTargetPx > 0) ? ((std::max)(desc.width, desc.height) / effTargetPx) : 1u;
        if (step >= 2) {
            HRESULT hr = LoadTiledRegionSampled(data, size, ctx, result, desc,
                                                0, 0, static_cast<int>(desc.width),
                                                static_cast<int>(desc.height), step);
            if (hr == S_OK || hr == E_ABORT) return hr;
        }
    }
    if (wantsDownscale && desc.compression == 1 && !desc.isTiled &&
        desc.bitsPerSample == 8 && desc.planarConfig == 1 && desc.predictor == 1 &&
        (desc.photometric == 0 || desc.photometric == 1 || desc.photometric == 2
         || desc.photometric == 5) &&
        (desc.samples == 1 || desc.samples == 3 || desc.samples == 4
         || desc.samples == 5 || desc.samples == 6)) {
        HRESULT hr = LoadUncompressedPreview(data, size, ctx, result, desc, effTargetPx);
        if (hr == S_OK) return hr;
    }
    // Compressed multi-strip files (LZW/PackBits/Deflate): decode only the
    // strips that contain sampled rows instead of the whole image.
    if (wantsDownscale && !desc.isTiled && desc.bitsPerSample == 8 &&
        desc.planarConfig == 1 && desc.predictor <= 2 &&
        (desc.compression == 5 || desc.compression == 32773 ||
         desc.compression == 8 || desc.compression == 32946) &&
        (desc.photometric == 0 || desc.photometric == 1 || desc.photometric == 2
         || desc.photometric == 5)) {
        HRESULT hr = LoadCompressedSampledPreview(data, size, ctx, result, desc, effTargetPx);
        if (hr == S_OK || hr == E_ABORT) return hr;
    }
    return LoadRegion(data, size, ctx, result, 0, 0, desc.width, desc.height);
}

HRESULT Load(const uint8_t* data, size_t size,
             const QuickView::Codec::DecodeContext& ctx,
             QuickView::Codec::DecodeResult& result) {
    // Preview/thumbnail request: decode only a reduced-resolution IFD when the
    // file has one, instead of the full-resolution primary IFD.
    if (ctx.forcePreview) {
        std::vector<IfdInfo> ifds = EnumerateTiffIfds(data, size);
        uint32_t targetPx = (ctx.targetWidth > 0)
                                ? static_cast<uint32_t>(ctx.targetWidth)
                                : 256;
        uint32_t minAccept = ctx.minPreviewSize > 64 ? ctx.minPreviewSize : 64;
        const IfdInfo* pick = SelectThumbIfd(ifds, targetPx, minAccept);
        if (pick) {
            TiffImageDesc desc;
            Status st = ParseTiffIFD(data, size, desc, pick->off);
            if (st == Status::Ok && CapabilityGate(desc) == Status::Ok) {
                // A sub-256px pick would be stretched to targetPx (blurry).
                // Prefer a sharp result when it is affordable: the primary IFD
                // qualifies for the cheap sampled-preview paths (fast even for
                // multi-GB scans), or the primary is small enough that a full
                // decode costs only tens of ms. Giant exotic-compression files
                // keep the small-IFD pick (old behavior) instead of stalling.
                constexpr uint64_t kThumbFullDecodeMaxPixels = 24'000'000ULL;
                bool switchedToPrimary = false;
                if (pick->off != ifds[0].off &&
                    std::max(desc.width, desc.height) < targetPx) {
                    TiffImageDesc primaryDesc;
                    if (ParseTiffIFD(data, size, primaryDesc, ifds[0].off) == Status::Ok &&
                        CapabilityGate(primaryDesc) == Status::Ok) {
                        const uint64_t primaryPx =
                            (uint64_t)primaryDesc.width * (uint64_t)primaryDesc.height;
                        const bool cheapSampled =
                            (!primaryDesc.isTiled && primaryDesc.bitsPerSample == 8 &&
                             primaryDesc.planarConfig == 1 &&
                             (primaryDesc.photometric == 0 || primaryDesc.photometric == 1 ||
                              primaryDesc.photometric == 2 || primaryDesc.photometric == 5) &&
                             ((primaryDesc.compression == 1 && primaryDesc.predictor == 1 &&
                               (primaryDesc.samples == 1 || primaryDesc.samples == 3 ||
                                primaryDesc.samples == 4 || primaryDesc.samples == 5 ||
                                primaryDesc.samples == 6)) ||
                              (primaryDesc.predictor <= 2 &&
                               (primaryDesc.compression == 5 ||
                                primaryDesc.compression == 32773 ||
                                primaryDesc.compression == 8 ||
                                primaryDesc.compression == 32946))));
                        if (cheapSampled || primaryPx <= kThumbFullDecodeMaxPixels) {
                            desc = std::move(primaryDesc);
                            switchedToPrimary = true;
                        }
                    }
                }
                // If a sub-IFD (thumbnail/reduced image) has no ICC profile of its own,
                // inherit the primary IFD0's ICC profile so colors match the main image.
                if (desc.iccProfile.empty() && !switchedToPrimary) {
                    TiffImageDesc primaryDesc;
                    if (ParseTiffIFD(data, size, primaryDesc, ifds[0].off) == Status::Ok) {
                        desc.iccProfile = primaryDesc.iccProfile;
                    }
                }
                return DecodePreviewOrFull(data, size, ctx, result, desc, targetPx);
            }
            // Chosen IFD unsupported (exotic bit depth): fall through to the
            // primary IFD below so we never regress to "no thumbnail".
        }
    }

    std::shared_ptr<const TiffImageDesc> cachedPrimary;
    Status status = GetCachedPrimaryIfd(data, size, cachedPrimary);
    if (status != Status::Ok || !cachedPrimary) {
        return (status == Status::NotTiff) ? E_NOTIMPL : E_FAIL;
    }
    TiffImageDesc desc = *cachedPrimary;

    status = CapabilityGate(desc);
    if (status != Status::Ok) {
        return (status == Status::Unsupported) ? E_NOTIMPL : E_FAIL;
    }

    // For downscaled main-viewer requests, prefer an adequate SubIFD/pyramid level
    // (width >= targetWidth && height >= targetHeight) when available, cutting I/O
    // while preserving full IFD0 dimensions in metadata.
    const uint32_t primaryW = desc.width;
    const uint32_t primaryH = desc.height;
    if (ctx.targetWidth > 0 && ctx.targetHeight > 0 &&
        (static_cast<uint32_t>(ctx.targetWidth) < primaryW ||
         static_cast<uint32_t>(ctx.targetHeight) < primaryH)) {
        std::vector<IfdInfo> ifds = EnumerateTiffIfds(data, size);
        const IfdInfo* bestSub = nullptr;
        uint64_t bestPixels = static_cast<uint64_t>(primaryW) * primaryH;
        for (size_t i = 1; i < ifds.size(); ++i) {
            if (ifds[i].w >= static_cast<uint32_t>(ctx.targetWidth) &&
                ifds[i].h >= static_cast<uint32_t>(ctx.targetHeight)) {
                uint64_t px = static_cast<uint64_t>(ifds[i].w) * ifds[i].h;
                if (px < bestPixels) {
                    bestPixels = px;
                    bestSub = &ifds[i];
                }
            }
        }
        if (bestSub) {
            TiffImageDesc subDesc;
            if (ParseTiffIFD(data, size, subDesc, bestSub->off) == Status::Ok &&
                CapabilityGate(subDesc) == Status::Ok) {
                if (subDesc.iccProfile.empty()) subDesc.iccProfile = desc.iccProfile;
                desc = std::move(subDesc);
            }
        }
    }

    HRESULT hr = DecodePreviewOrFull(data, size, ctx, result, desc, 256);
    if (SUCCEEDED(hr)) {
        result.metadata.Width = primaryW;
        result.metadata.Height = primaryH;
    }
    return hr;
}

} // namespace QuickView::MiniTiff
