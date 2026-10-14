/* -*- Mode: C++; tab-width: 2; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/*
 * QuickView local patch: emit embedded rasters as PNG instead of a 32bpp
 * uncompressed DIB. The collector buffers rows in exactly the order it used to
 * append them to the DIB, so the serialisation is the only thing that changes
 * -- pixel values and their placement stay identical.
 */

#ifndef __CDRPNGENERATOR_H__
#define __CDRPNGENERATOR_H__

#include <vector>

#include <librevenge/librevenge.h>

namespace libcdr
{

// rows are in DIB order (bottom-up, rowStride >= width*4), each pixel stored as
// B,G,R,pad -- the little-endian DWORD layout the DIB path used. PNG is
// top-down, so the rows are written back to front; the encoder swaps B and R to
// PNG's order and copies the 4th byte into alpha unchanged, so a consumer that
// treats "alpha all zero" as "no alpha information" keeps seeing exactly what
// it saw in the DIB.
bool EncodeRgbaRowsAsPng(const std::vector<std::vector<unsigned char> > &rows,
                         unsigned width, unsigned rowStride,
                         librevenge::RVNGBinaryData &png);

// "image/png" once the collector emitted a real PNG, otherwise the historical
// "image/bmp" label so unconverted blobs keep their existing (mis)handling.
const char *MimeTypeForBinaryData(const librevenge::RVNGBinaryData &data);

}

#endif /* __CDRPNGENERATOR_H__ */
