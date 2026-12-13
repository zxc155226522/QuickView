#include <cmath>
#include <cstdio>

#include "CdrViewportGeometry.h"

namespace {
using QuickView::CdrViewportGeometry::Compute;
using QuickView::CdrViewportGeometry::RasterTranslate;
using QuickView::CdrViewportGeometry::Request;
using QuickView::CdrViewportGeometry::Result;
using QuickView::CdrViewportGeometry::SurfacePan;

bool Near(double actual, double expected) {
  return std::fabs(actual - expected) < 1e-9;
}

bool Fail(const char* test, const char* field) {
  std::fprintf(stderr, "%s failed: %s\n", test, field);
  return false;
}

bool TestNegativeViewBoxOrigin() {
  Request request;
  request.viewBox = {-1000.0, -500.0, 2000.0, 1000.0};
  request.extent = request.viewBox;
  request.windowWidth = 400.0;
  request.windowHeight = 200.0;
  request.viewportWidth = 400.0;
  request.viewportHeight = 200.0;
  request.scale = 1.0;
  request.margin = 0.5;

  Result result;
  if (!Compute(request, result)) return Fail("negative-origin", "compute");
  if (!Near(result.visible.x, -200.0)) return Fail("negative-origin", "visible.x");
  if (!Near(result.visible.y, -100.0)) return Fail("negative-origin", "visible.y");
  if (!Near(result.crop.x, -400.0)) return Fail("negative-origin", "crop.x");
  if (!Near(result.crop.y, -200.0)) return Fail("negative-origin", "crop.y");
  if (!Near(result.crop.width, 800.0)) return Fail("negative-origin", "crop.width");
  if (!Near(result.crop.height, 400.0)) return Fail("negative-origin", "crop.height");
  return true;
}

bool TestCropClampsToDrawableExtent() {
  Request request;
  request.viewBox = {0.0, 0.0, 1000.0, 800.0};
  request.extent = {-100.0, -50.0, 1200.0, 900.0};
  request.windowWidth = 400.0;
  request.windowHeight = 200.0;
  request.viewportWidth = 400.0;
  request.viewportHeight = 200.0;
  request.scale = 1.0;
  request.margin = 2.0;

  Result result;
  if (!Compute(request, result)) return Fail("extent-clamp", "compute");
  if (!Near(result.crop.x, -100.0)) return Fail("extent-clamp", "crop.x");
  if (!Near(result.crop.y, -50.0)) return Fail("extent-clamp", "crop.y");
  if (!Near(result.crop.x + result.crop.width, 1100.0))
    return Fail("extent-clamp", "crop.right");
  if (!Near(result.crop.y + result.crop.height, 850.0))
    return Fail("extent-clamp", "crop.bottom");
  return true;
}

bool TestOriginAwareTransforms() {
  if (!Near(RasterTranslate(-800.0, -1000.0, 1.5), -300.0))
    return Fail("origin-transform", "raster-translate");
  if (!Near(SurfacePan(10.0, -100.0, 200.0, -200.0, 800.0, 2.0), -390.0))
    return Fail("origin-transform", "surface-pan");
  return true;
}
}  // namespace

int main() {
  if (!TestNegativeViewBoxOrigin()) return 1;
  if (!TestCropClampsToDrawableExtent()) return 1;
  if (!TestOriginAwareTransforms()) return 1;
  return 0;
}
