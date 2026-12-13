#pragma once

#include <algorithm>

namespace QuickView::CdrViewportGeometry {

struct Rect {
  double x = 0.0;
  double y = 0.0;
  double width = 0.0;
  double height = 0.0;
};

struct Request {
  Rect viewBox;
  Rect extent;
  double windowWidth = 0.0;
  double windowHeight = 0.0;
  double viewportLeft = 0.0;
  double viewportTop = 0.0;
  double viewportWidth = 0.0;
  double viewportHeight = 0.0;
  double panX = 0.0;
  double panY = 0.0;
  double scale = 0.0;
  double margin = 0.0;
};

struct Result {
  Rect visible;
  Rect crop;
  double pixelsPerUnit = 0.0;
};

inline bool Compute(const Request& request, Result& out) noexcept {
  const Rect& box = request.viewBox;
  const Rect& extent = request.extent;
  if (box.width <= 0.0 || box.height <= 0.0 || extent.width <= 0.0 ||
      extent.height <= 0.0 || request.windowWidth <= 0.0 ||
      request.windowHeight <= 0.0 || request.viewportWidth <= 0.0 ||
      request.viewportHeight <= 0.0 || request.scale <= 0.0 ||
      request.margin < 0.0) {
    return false;
  }

  const double centerX = box.x + box.width * 0.5;
  const double centerY = box.y + box.height * 0.5;
  double visibleX = centerX +
      (request.viewportLeft - request.windowWidth * 0.5 - request.panX) /
          request.scale;
  double visibleY = centerY +
      (request.viewportTop - request.windowHeight * 0.5 - request.panY) /
          request.scale;
  const double visibleWidth = request.viewportWidth / request.scale;
  const double visibleHeight = request.viewportHeight / request.scale;

  const double clippedX = (std::max)(visibleX, extent.x);
  const double clippedY = (std::max)(visibleY, extent.y);
  const double clippedRight =
      (std::min)(visibleX + visibleWidth, extent.x + extent.width);
  const double clippedBottom =
      (std::min)(visibleY + visibleHeight, extent.y + extent.height);
  if (clippedRight <= clippedX || clippedBottom <= clippedY) return false;
  visibleX = clippedX;
  visibleY = clippedY;
  const double clippedWidth = clippedRight - clippedX;
  const double clippedHeight = clippedBottom - clippedY;

  double cropX = visibleX - clippedWidth * request.margin;
  double cropY = visibleY - clippedHeight * request.margin;
  const double cropRight = (std::min)(
      visibleX + clippedWidth * (1.0 + request.margin),
      extent.x + extent.width);
  const double cropBottom = (std::min)(
      visibleY + clippedHeight * (1.0 + request.margin),
      extent.y + extent.height);
  cropX = (std::max)(cropX, extent.x);
  cropY = (std::max)(cropY, extent.y);
  if (cropRight <= cropX || cropBottom <= cropY) return false;

  out.visible = {visibleX, visibleY, clippedWidth, clippedHeight};
  out.crop = {cropX, cropY, cropRight - cropX, cropBottom - cropY};
  out.pixelsPerUnit = request.scale;
  return true;
}

inline double RasterTranslate(double viewOrigin, double viewBoxOrigin,
                              double scale) noexcept {
  return -(viewOrigin - viewBoxOrigin) * scale;
}

inline double SurfacePan(double svgPan, double cropOrigin, double cropSize,
                         double viewBoxOrigin, double viewBoxSize,
                         double scale) noexcept {
  return svgPan +
         ((cropOrigin + cropSize * 0.5) -
          (viewBoxOrigin + viewBoxSize * 0.5)) *
             scale;
}

}  // namespace QuickView::CdrViewportGeometry
