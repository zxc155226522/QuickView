/* -*- Mode: C++; tab-width: 2; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/*
 * This file is part of the libcdr project.
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "CDRPngEncoder.h"

#include <cstring>
#include <string>

#include <zlib.h>

namespace
{

const unsigned char kPngSignature[8] = { 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a };

void writeBE32(std::string &out, uint32_t v)
{
  out.push_back((char)((v >> 24) & 0xff));
  out.push_back((char)((v >> 16) & 0xff));
  out.push_back((char)((v >> 8) & 0xff));
  out.push_back((char)(v & 0xff));
}

void appendBE32(librevenge::RVNGBinaryData &out, uint32_t v)
{
  unsigned char b[4] = {
    (unsigned char)((v >> 24) & 0xff), (unsigned char)((v >> 16) & 0xff),
    (unsigned char)((v >> 8) & 0xff), (unsigned char)(v & 0xff)
  };
  out.append(b, 4);
}

void appendBytes(librevenge::RVNGBinaryData &out, const char *p, size_t n)
{
  if (n)
    out.append((const unsigned char *)p, (unsigned long)n);
}

void appendChunk(librevenge::RVNGBinaryData &out, const char *type, const std::string &payload)
{
  appendBE32(out, (uint32_t)payload.size());
  const unsigned long typeLen = 4;
  out.append((const unsigned char *)type, typeLen);
  appendBytes(out, payload.data(), payload.size());
  uint32_t crc = crc32(0L, Z_NULL, 0);
  crc = crc32(crc, (const unsigned char *)type, 4);
  if (!payload.empty())
    crc = crc32(crc, (const unsigned char *)payload.data(), (uInt)payload.size());
  appendBE32(out, crc);
}

}

bool libcdr::EncodeRgbaRowsAsPng(const std::vector<std::vector<unsigned char> > &rows,
                                 unsigned width, unsigned rowStride,
                                 librevenge::RVNGBinaryData &png)
{
  if (width == 0 || rows.empty() || rowStride < width * 4)
    return false;

  const size_t rowBytes = (size_t)width * 4;
  for (size_t r = 0; r < rows.size(); ++r)
  {
    if (rows[r].size() < rowBytes)
      return false;
  }

  // The collector packs each pixel B,G,R,pad (little-endian DWORD, the DIB
  // order it always used) and hands the rows bottom-up, as its DIB header
  // declared; PNG colour type 6 is top-down R,G,B,A.
  std::string raw;
  raw.assign((rowBytes + 1) * rows.size(), '\0');
  for (size_t r = 0; r < rows.size(); ++r)
  {
    const unsigned char *src = rows[rows.size() - 1 - r].data();
    char *dst = &raw[(rowBytes + 1) * r + 1];
    dst[0] = 0;                                   // filter type: None
    for (size_t p = 0; p < rowBytes; p += 4)
    {
      dst[p + 0] = (char)src[p + 2];  // R
      dst[p + 1] = (char)src[p + 1];  // G
      dst[p + 2] = (char)src[p + 0];  // B
      dst[p + 3] = (char)src[p + 3];  // A
    }
  }

  uLong bound = compressBound((uLong)raw.size());
  std::string deflated((size_t)bound, '\0');
  if (compress2((Bytef *)&deflated[0], &bound, (const Bytef *)raw.data(), (uLong)raw.size(), 6) != Z_OK)
    return false;
  deflated.resize((size_t)bound);

  std::string ihdr;
  writeBE32(ihdr, width);
  writeBE32(ihdr, (uint32_t)rows.size());
  ihdr.push_back((char)8);   // bit depth
  ihdr.push_back((char)6);   // colour type: RGBA
  ihdr.push_back((char)0);   // compression
  ihdr.push_back((char)0);   // filter
  ihdr.push_back((char)0);   // interlace

  png.append(kPngSignature, sizeof(kPngSignature));
  appendChunk(png, "IHDR", ihdr);
  appendChunk(png, "IDAT", deflated);
  appendChunk(png, "IEND", std::string());
  return png.size() != 0;
}

const char *libcdr::MimeTypeForBinaryData(const librevenge::RVNGBinaryData &data)
{
  static const unsigned char kPngHeader[] = { 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a };
  if (data.size() >= sizeof(kPngHeader) &&
      memcmp(data.getDataBuffer(), kPngHeader, sizeof(kPngHeader)) == 0)
  {
    return "image/png";
  }
  return "image/bmp";
}
