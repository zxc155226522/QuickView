/* -*- Mode: C++; tab-width: 2; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/*
 * This file is part of the libcdr project.
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "CDRStylesCollector.h"

#include "CDRInternalStream.h"
#include "CDRPngEncoder.h"
#include "libcdr_utils.h"
#include <cstdlib>

#ifndef DUMP_IMAGE
#define DUMP_IMAGE 0
#endif


libcdr::CDRStylesCollector::CDRStylesCollector(libcdr::CDRParserState &ps) :
  m_ps(ps), m_page(8.5, 11.0, -4.25, -5.5)
{
}

libcdr::CDRStylesCollector::~CDRStylesCollector()
{
}

namespace
{

void appendLE32(librevenge::RVNGBinaryData &out, unsigned v)
{
  unsigned char b[4] = {
    (unsigned char)(v & 0xff), (unsigned char)((v >> 8) & 0xff),
    (unsigned char)((v >> 16) & 0xff), (unsigned char)((v >> 24) & 0xff)
  };
  out.append(b, 4);
}

void appendLE16(librevenge::RVNGBinaryData &out, unsigned v)
{
  unsigned char b[2] = { (unsigned char)(v & 0xff), (unsigned char)((v >> 8) & 0xff) };
  out.append(b, 2);
}

// The 32bpp DIB header the viewer used to receive before rasters became PNG.
librevenge::RVNGBinaryData MakeDibHeader(unsigned width, unsigned height,
                                         unsigned imageSize)
{
  librevenge::RVNGBinaryData header;
  appendLE16(header, 0x4D42);         // Type
  appendLE32(header, 14 + 40 + imageSize); // Size
  appendLE16(header, 0); // Reserved1
  appendLE16(header, 0); // Reserved2
  appendLE32(header, 14 + 40); // OffsetBits
  appendLE32(header, 40);  // Size of the DIB info header
  appendLE32(header, width);
  appendLE32(header, height);
  appendLE16(header, 1);   // Planes
  appendLE16(header, 32);  // BitCount
  appendLE32(header, 0);   // Compression
  appendLE32(header, imageSize);
  appendLE32(header, 0);   // XPelsPerMeter
  appendLE32(header, 0);   // YPelsPerMeter
  appendLE32(header, 0);   // ColorsUsed
  appendLE32(header, 0);   // ColorsImportant
  return header;
}

}

void libcdr::CDRStylesCollector::collectBmp(unsigned imageId, unsigned colorModel, unsigned width, unsigned height, unsigned bpp, const std::vector<unsigned> &palette, const std::vector<unsigned char> &bitmap)
{
  librevenge::RVNGBinaryData image;
  librevenge::RVNGBinaryData dibPixels;

  if (height == 0)
    height = 1;

  auto tmpPixelSize = (unsigned)(height * width);
  if (tmpPixelSize < (unsigned)height) // overflow
    return;

  unsigned tmpDIBImageSize = tmpPixelSize * 4;
  if (tmpPixelSize > tmpDIBImageSize) // overflow !!!
    return;

  // [QuickView perf] Serialize the raster straight to PNG instead of a 32bpp
  // uncompressed DIB: the DIB cost ~930 MB of base64 text per print sheet and
  // the viewer had to decode every placement back to PNG anyway. Pixels are
  // buffered in the same bottom-up order the DIB bytes went out in, so the
  // encoder only changes the container.
  const unsigned dibWidth = width, dibHeight = height;
  const unsigned long pngStride = (((unsigned long)width * 32 + 31) / 32) * 4;
  bool pngRowsUsable = !getenv("QV_CDR_FORCE_BMP");
  std::vector<std::vector<unsigned char> > pngRows;
  if (pngRowsUsable)
  {
    try
    {
      pngRows.assign((size_t)height, std::vector<unsigned char>((size_t)pngStride, 0));
    }
    catch (...)
    {
      pngRows.clear();
      pngRowsUsable = false;  // rows are unusable; write the DIB inline instead
    }
  }

  unsigned char *pngCurRow = nullptr;
  size_t pngRowUsed = 0;
  const auto writePixel = [&](unsigned v)
  {
    if (pngCurRow)
    {
      if (pngRowUsed + 4 > pngStride)
      {
        pngCurRow = nullptr;  // never write past the row we allocated
        pngRowsUsable = false;
        return;
      }
      pngCurRow[pngRowUsed] = (unsigned char)(v & 0xff);
      pngCurRow[pngRowUsed + 1] = (unsigned char)((v >> 8) & 0xff);
      pngCurRow[pngRowUsed + 2] = (unsigned char)((v >> 16) & 0xff);
      pngCurRow[pngRowUsed + 3] = (unsigned char)((v >> 24) & 0xff);
      pngRowUsed += 4;
    }
    else
    {
      writeU32(dibPixels, v);
    }
  };
  const auto beginRow = [&](unsigned rowIndex)
  {
    pngRowUsed = 0;
    if (rowIndex < pngRows.size() && pngRows[rowIndex].size() >= pngStride)
      pngCurRow = &pngRows[rowIndex][0];
    else
      pngCurRow = nullptr;
  };

  // Cater for eventual padding
  unsigned long lineWidth = bitmap.size() / height;

  bool storeBMP = true;

  for (unsigned j = 0; j < height; ++j)
  {
    beginRow(j);
    unsigned i = 0;
    unsigned k = 0;
    if (colorModel == 6)
    {
      while (i <lineWidth && k < width)
      {
        unsigned l = 0;
        unsigned char c = bitmap[j*lineWidth+i];
        i++;
        while (k < width && l < 8)
        {
          if (c & 0x80)
            writePixel(0xffffff);
          else
            writePixel(0);
          c <<= 1;
          l++;
          k++;
        }
      }
    }
    else if (colorModel == 5)
    {
      while (i <lineWidth && i < width)
      {
        unsigned char c = bitmap[j*lineWidth+i];
        i++;
        writePixel(m_ps.getBMPColor(libcdr::CDRColor((unsigned short)colorModel, c)));
      }
    }
    else if (!palette.empty())
    {
      while (i < lineWidth && i < width)
      {
        unsigned long c = bitmap[j*lineWidth+i];
        if (c >= palette.size())
          c = palette.size() - 1;
        i++;
        writePixel(m_ps.getBMPColor(libcdr::CDRColor((unsigned short)colorModel, palette[c])));
      }
    }
    else if (bpp == 24 && lineWidth >= 3)
    {
      while (i < lineWidth -2 && k < width)
      {
        unsigned c = ((unsigned)bitmap[j*lineWidth+i+2] << 16) | ((unsigned)bitmap[j*lineWidth+i+1] << 8) | ((unsigned)bitmap[j*lineWidth+i]);
        i += 3;
        writePixel(m_ps.getBMPColor(libcdr::CDRColor((unsigned short)colorModel, c)));
        k++;
      }
    }
    else if (bpp == 32 && lineWidth >= 4)
    {
      while (i < lineWidth - 3 && k < width)
      {
        unsigned c = (bitmap[j*lineWidth+i+3] << 24) | (bitmap[j*lineWidth+i+2] << 16) | (bitmap[j*lineWidth+i+1] << 8) | (bitmap[j*lineWidth+i]);
        i += 4;
        writePixel(m_ps.getBMPColor(libcdr::CDRColor((unsigned short)colorModel, c)));
        k++;
      }
    }
    else
      storeBMP = false;
  }

  if (storeBMP)
  {
    librevenge::RVNGBinaryData encoded;
    if (pngRowsUsable)
      EncodeRgbaRowsAsPng(pngRows, dibWidth, (unsigned)pngStride, encoded);
    if (encoded.size())
    {
      image = encoded;
    }
    else if (pngRowsUsable)
    {
      // Rows were buffered but cannot be serialised (or a row ran past its
      // end): there is no complete pixel source for a DIB either. Dropping the
      // raster is what the old code did for rasters it could not decode.
      storeBMP = false;
    }
    else
    {
      // Row buffering was refused (or QV_CDR_FORCE_BMP): the pixels went into
      // dibPixels in DIB order, so only the 54-byte header is missing.
      const unsigned dibSize = 54 + tmpDIBImageSize;
      image = MakeDibHeader(dibWidth, dibHeight, tmpDIBImageSize);
      if (dibPixels.size() != tmpDIBImageSize ||
          dibPixels.size() + image.size() != dibSize)
        storeBMP = false;
      else
        image.append(dibPixels);
    }
  }

  if (storeBMP)
  {
#if DUMP_IMAGE
    librevenge::RVNGString filename;
    filename.sprintf("bitmap%.8x.bmp", imageId);
    FILE *f = fopen(filename.cstr(), "wb");
    if (f)
    {
      const unsigned char *tmpBuffer = image.getDataBuffer();
      for (unsigned long k = 0; k < image.size(); k++)
        fprintf(f, "%c",tmpBuffer[k]);
      fclose(f);
    }
#endif

    m_ps.m_bmps[imageId] = image;
  }
}

void libcdr::CDRStylesCollector::collectBmp(unsigned imageId, const std::vector<unsigned char> &bitmap)
{
  librevenge::RVNGBinaryData image(&bitmap[0], bitmap.size());
#if DUMP_IMAGE
  librevenge::RVNGString filename;
  filename.sprintf("bitmap%.8x.bmp", imageId);
  FILE *f = fopen(filename.cstr(), "wb");
  if (f)
  {
    const unsigned char *tmpBuffer = image.getDataBuffer();
    for (unsigned long k = 0; k < image.size(); k++)
      fprintf(f, "%c",tmpBuffer[k]);
    fclose(f);
  }
#endif

  m_ps.m_bmps[imageId] = image;
}

void libcdr::CDRStylesCollector::collectPageSize(double width, double height, double offsetX, double offsetY)
{
  if (m_ps.m_pages.empty())
    m_page = CDRPage(width, height, offsetX, offsetY);
  else
    m_ps.m_pages.back() = CDRPage(width, height, offsetX, offsetY);
}

void libcdr::CDRStylesCollector::collectPage(unsigned /* level */)
{
  m_ps.m_pages.push_back(m_page);
}

void libcdr::CDRStylesCollector::collectBmpf(unsigned patternId, unsigned width, unsigned height, const std::vector<unsigned char> &pattern)
{
  m_ps.m_patterns[patternId] = CDRPattern(width, height, pattern);
}

void libcdr::CDRStylesCollector::collectColorProfile(const std::vector<unsigned char> &profile)
{
  if (!profile.empty())
    m_ps.setColorTransform(profile);
}

void libcdr::CDRStylesCollector::collectPaletteEntry(unsigned colorId, unsigned /* userId */, const libcdr::CDRColor &color)
{
  m_ps.m_documentPalette[colorId] = color;
}

void libcdr::CDRStylesCollector::collectText(unsigned textId, unsigned styleId, const std::vector<unsigned char> &data,
                                             const std::vector<unsigned char> &charDescriptions, const std::map<unsigned, CDRStyle> &styleOverrides)
{
  if (data.empty() && styleOverrides.empty())
    return;

  unsigned char tmpCharDescription = 0;
  unsigned i = 0;
  unsigned j = 0;
  std::vector<unsigned char> tmpTextData;
  CDRStyle defaultCharStyle, tmpCharStyle;
  m_ps.getRecursedStyle(defaultCharStyle, styleId);

  CDRTextLine line;
  for (i=0, j=0; i<charDescriptions.size() && j<data.size(); ++i)
  {
    tmpCharStyle = defaultCharStyle;
    auto iter = styleOverrides.find(tmpCharDescription & 0xfe);
    if (iter != styleOverrides.end())
      tmpCharStyle.overrideStyle(iter->second);
    if (charDescriptions[i] != tmpCharDescription)
    {
      librevenge::RVNGString text;
      if (!tmpTextData.empty())
      {
        if (tmpCharDescription & 0x01)
          appendCharacters(text, tmpTextData);
        else
          appendCharacters(text, tmpTextData, tmpCharStyle.m_charSet);
      }
      line.append(CDRText(text, tmpCharStyle));
      tmpTextData.clear();
      tmpCharDescription = charDescriptions[i];

    }
    tmpTextData.push_back(data[j++]);
    if ((tmpCharDescription & 0x01) && (j < data.size()))
      tmpTextData.push_back(data[j++]);
  }
  librevenge::RVNGString text;
  if (!tmpTextData.empty())
  {
    if (tmpCharDescription & 0x01)
      appendCharacters(text, tmpTextData);
    else
      appendCharacters(text, tmpTextData, tmpCharStyle.m_charSet);
  }
  line.append(CDRText(text, tmpCharStyle));
  CDR_DEBUG_MSG(("CDRStylesCollector::collectText - Text: %s\n", text.cstr()));

  std::vector<CDRTextLine> &paragraphVector = m_ps.m_texts[textId];
  paragraphVector.push_back(line);
}

void libcdr::CDRStylesCollector::collectStld(unsigned id, const CDRStyle &style)
{
  m_ps.m_styles[id] = style;
}

void libcdr::CDRStylesCollector::collectFillStyle(unsigned id, const CDRFillStyle &fillStyle)
{
  m_ps.m_fillStyles[id] = fillStyle;
}

void libcdr::CDRStylesCollector::collectLineStyle(unsigned id, const CDRLineStyle &lineStyle)
{
  m_ps.m_lineStyles[id] = lineStyle;
}

/* vim:set shiftwidth=2 softtabstop=2 expandtab: */
