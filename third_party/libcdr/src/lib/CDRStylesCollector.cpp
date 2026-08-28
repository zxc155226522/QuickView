/* -*- Mode: C++; tab-width: 2; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/*
 * This file is part of the libcdr project.
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "CDRStylesCollector.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <thread>

#include "CDRInternalStream.h"
#include "libcdr_utils.h"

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

namespace libcdr {

namespace {

// 将一张 Corel 私有裸像素转换为标准 BGRA DIB。失败（不支持的像素格式）时返回 false。
bool convertRawToDIB(CDRParserState &ps, const CDRPendingBitmap &pb, librevenge::RVNGBinaryData &out)
{
  unsigned height = pb.height;
  unsigned width = pb.width;
  if (height == 0)
    height = 1;

  unsigned tmpPixelSize = (unsigned)(height * width);
  if (tmpPixelSize < (unsigned)height) // overflow
    return false;

  unsigned tmpDIBImageSize = tmpPixelSize * 4;
  if (tmpPixelSize > tmpDIBImageSize) // overflow
    return false;

  unsigned tmpDIBOffsetBits = 14 + 40;
  unsigned tmpDIBFileSize = tmpDIBOffsetBits + tmpDIBImageSize;
  if (tmpDIBImageSize > tmpDIBFileSize) // overflow
    return false;

  librevenge::RVNGBinaryData image;
  writeU16(image, 0x4D42);  // Type
  writeU32(image, tmpDIBFileSize); // Size
  writeU16(image, 0); // Reserved1
  writeU16(image, 0); // Reserved2
  writeU32(image, tmpDIBOffsetBits); // OffsetBits
  writeU32(image, 40); // DIB Info header size
  writeU32(image, width);  // Width
  writeU32(image, height); // Height
  writeU16(image, 1); // Planes
  writeU16(image, 32); // BitCount
  writeU32(image, 0); // Compression
  writeU32(image, tmpDIBImageSize); // SizeImage
  writeU32(image, 0); // XPelsPerMeter
  writeU32(image, 0); // YPelsPerMeter
  writeU32(image, 0); // ColorsUsed
  writeU32(image, 0); // ColorsImportant

  unsigned long lineWidth = pb.bitmap.size() / height;

  bool storeBMP = true;
  for (unsigned j = 0; j < height; ++j)
  {
    unsigned i = 0;
    unsigned k = 0;
    if (pb.colorModel == 6)
    {
      while (i < lineWidth && k < width)
      {
        unsigned l = 0;
        unsigned char c = pb.bitmap[j*lineWidth+i];
        i++;
        while (k < width && l < 8)
        {
          if (c & 0x80)
            writeU32(image, 0xffffff);
          else
            writeU32(image, 0);
          c <<= 1;
          l++;
          k++;
        }
      }
    }
    else if (pb.colorModel == 5)
    {
      while (i < lineWidth && i < width)
      {
        unsigned char c = pb.bitmap[j*lineWidth+i];
        i++;
        writeU32(image, ps.getBMPColor(libcdr::CDRColor((unsigned short)pb.colorModel, c)));
      }
    }
    else if (!pb.palette.empty())
    {
      while (i < lineWidth && i < width)
      {
        unsigned long c = pb.bitmap[j*lineWidth+i];
        if (c >= pb.palette.size())
          c = pb.palette.size() - 1;
        i++;
        writeU32(image, ps.getBMPColor(libcdr::CDRColor((unsigned short)pb.colorModel, pb.palette[c])));
      }
    }
    else if (pb.bpp == 24 && lineWidth >= 3)
    {
      while (i < lineWidth - 2 && k < width)
      {
        unsigned c = ((unsigned)pb.bitmap[j*lineWidth+i+2] << 16) | ((unsigned)pb.bitmap[j*lineWidth+i+1] << 8) | ((unsigned)pb.bitmap[j*lineWidth+i]);
        i += 3;
        writeU32(image, ps.getBMPColor(libcdr::CDRColor((unsigned short)pb.colorModel, c)));
        k++;
      }
    }
    else if (pb.bpp == 32 && lineWidth >= 4)
    {
      while (i < lineWidth - 3 && k < width)
      {
        unsigned c = (pb.bitmap[j*lineWidth+i+3] << 24) | (pb.bitmap[j*lineWidth+i+2] << 16) | (pb.bitmap[j*lineWidth+i+1] << 8) | (pb.bitmap[j*lineWidth+i]);
        i += 4;
        writeU32(image, ps.getBMPColor(libcdr::CDRColor((unsigned short)pb.colorModel, c)));
        k++;
      }
    }
    else
      storeBMP = false;
  }

  if (!storeBMP)
    return false;
  out = image;
  return true;
}

}

void libcdr::CDRStylesCollector::finalizeBitmaps()
{
  const size_t n = m_pendingBitmaps.size();
  if (n == 0)
    return;
  const bool profile = (std::getenv("CDR_PROFILE") != nullptr);
  unsigned hc = std::thread::hardware_concurrency();
  if (hc == 0)
    hc = 1;
  unsigned threads = (unsigned)std::min<size_t>(hc, n);
  std::vector<std::map<unsigned, librevenge::RVNGBinaryData>> results(threads);
  // 每线程记录各自处理的位图耗时
  std::vector<std::vector<CDRBmpTiming>> timings(threads);
  std::vector<std::thread> pool;
  for (unsigned t = 0; t < threads; ++t)
  {
    const size_t start = n * t / threads;
    const size_t end = n * (t + 1) / threads;
    pool.emplace_back([this, start, end, &results, &timings, t, profile]() {
      for (size_t i = start; i < end; ++i)
      {
        auto t0 = std::chrono::steady_clock::now();
        librevenge::RVNGBinaryData img;
        bool ok = convertRawToDIB(m_ps, m_pendingBitmaps[i], img);
        auto t1 = std::chrono::steady_clock::now();
        if (ok)
        {
          results[t][m_pendingBitmaps[i].imageId] = std::move(img);
          if (profile)
          {
            CDRBmpTiming bt;
            bt.imageId = m_pendingBitmaps[i].imageId;
            bt.width = m_pendingBitmaps[i].width;
            bt.height = m_pendingBitmaps[i].height;
            bt.ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
            timings[t].push_back(bt);
          }
        }
      }
    });
  }
  for (auto &th : pool)
    th.join();
  for (auto &m : results)
    for (auto &kv : m)
      m_ps.m_bmps[kv.first] = std::move(kv.second);
  // 输出每张位图耗时分布（仅 CDR_PROFILE 模式）
  if (profile)
  {
    size_t totalCount = 0;
    double totalMs = 0;
    double maxMs = 0;
    unsigned maxId = 0;
    for (auto &tv : timings)
      for (auto &bt : tv)
      {
        totalCount++;
        totalMs += bt.ms;
        if (bt.ms > maxMs)
        {
          maxMs = bt.ms;
          maxId = bt.imageId;
        }
      }
    fprintf(stderr, "[CDR_PROFILE] finalize: %zu bmps, %zu px pending, threads=%u, sum=%f ms, max=%f ms (id=%u)\n",
            n, m_pendingPixels, threads, totalMs, maxMs, maxId);
    // 输出耗时前 5 的位图
    std::vector<CDRBmpTiming> all;
    for (auto &tv : timings)
      for (auto &bt : tv)
        all.push_back(bt);
    std::sort(all.begin(), all.end(), [](const CDRBmpTiming &a, const CDRBmpTiming &b) { return a.ms > b.ms; });
    size_t show = std::min<size_t>(all.size(), 5);
    for (size_t i = 0; i < show; ++i)
      fprintf(stderr, "[CDR_PROFILE]   top%zu: id=%u %ux%u = %.1f ms\n",
              i + 1, all[i].imageId, all[i].width, all[i].height, all[i].ms);
  }
}

void libcdr::CDRStylesCollector::collectBmp(unsigned imageId, unsigned colorModel, unsigned width, unsigned height, unsigned bpp, const std::vector<unsigned> &palette, const std::vector<unsigned char> &bitmap)
{
  // 暂存原始像素，延后到 styles 遍结束后由 finalizeBitmaps() 并行转换
  CDRPendingBitmap pb;
  pb.imageId = imageId;
  pb.colorModel = colorModel;
  pb.width = width;
  pb.height = height;
  pb.bpp = bpp;
  pb.palette = palette;
  pb.bitmap = bitmap;
  m_pendingPixels += (size_t)width * (size_t)(height ? height : 1);
  m_pendingBitmaps.push_back(std::move(pb));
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

} // namespace libcdr

/* vim:set shiftwidth=2 softtabstop=2 expandtab: */
