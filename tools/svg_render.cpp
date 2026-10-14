// Harness: render an SVG to PNG via vendored resvg, with optional viewBox
// override (to inspect off-page content).
// Usage: svg_render.exe <in.svg> <out.png> [vbX vbY vbW vbH] [outWidth]
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <fstream>

#include "resvg.h"
#include <objbase.h>
#include <wincodec.h>

static bool ReadAll(const wchar_t *p, std::vector<char> &out) {
  FILE *f = _wfopen(p, L"rb");
  if (!f) return false;
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  fseek(f, 0, SEEK_SET);
  out.resize((size_t)n);
  size_t rd = fread(out.data(), 1, (size_t)n, f);
  fclose(f);
  return rd == (size_t)n;
}

static bool WriteAll(const wchar_t *p, const void *d, size_t n) {
  FILE *f = _wfopen(p, L"wb");
  if (!f) return false;
  bool ok = fwrite(d, 1, n, f) == n;
  fclose(f);
  return ok;
}

int wmain(int argc, wchar_t **argv) {
  if (argc < 3) {
    fwprintf(stderr, L"usage: %s in.svg out.png [vbX vbY vbW vbH] [outWidth]\n", argv[0]);
    return 1;
  }
  std::vector<char> svg;
  if (!ReadAll(argv[1], svg)) { fwprintf(stderr, L"read failed\n"); return 1; }
  fwprintf(stderr, L"svg size=%zu\n", svg.size());

  resvg_options *opt = resvg_options_create();
  // 与主程序 AsyncRasterizer::WorkerMain 一致：加载系统字体后再解析。
  resvg_options_load_system_fonts(opt);
  resvg_render_tree *tree = nullptr;
  int rc = resvg_parse_tree_from_data(svg.data(), svg.size(), opt, &tree);
  resvg_options_destroy(opt);
  if (rc != RESVG_OK || !tree) {
    fwprintf(stderr, L"parse failed rc=%d\n", rc);
    return 2;
  }
  resvg_rect bbox{};
  bool hasBbox = resvg_get_image_bbox(tree, &bbox);
  resvg_size sz = resvg_get_image_size(tree);
  fwprintf(stderr, L"image size=%.1fx%.1f bbox: %s x=%.1f y=%.1f w=%.1f h=%.1f\n",
           (double)sz.width, (double)sz.height, hasBbox ? L"yes" : L"no",
           bbox.x, bbox.y, bbox.width, bbox.height);

  double vx = 0, vy = 0, vw = sz.width, vh = sz.height;
  if (argc >= 7) {
    vx = _wtof(argv[3]); vy = _wtof(argv[4]);
    vw = _wtof(argv[5]); vh = _wtof(argv[6]);
  }
  int outW = argc >= 8 ? _wtoi(argv[7]) : 1200;
  int outH = (int)(outW * vh / vw);
  if (outH < 1) outH = 1;
  if ((long long)outW * outH > 64e6) {
    outH = (int)(64e6 / outW);
    fwprintf(stderr, L"clamped height to %d\n", outH);
  }

  // transform: scale = outW / vw, translate -vx*s, -vy*s
  double s = (double)outW / vw;
  resvg_transform t{};
  t.a = s; t.b = 0; t.c = 0; t.d = s;
  t.e = -vx * s; t.f = -vy * s;

  std::vector<uint8_t> pix((size_t)outW * outH * 4, 0);
  resvg_render(tree, t, (uint32_t)outW, (uint32_t)outH,
               reinterpret_cast<char *>(pix.data()));
  resvg_tree_destroy(tree);

  // Write PNG via WIC
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  IWICImagingFactory *wic = nullptr;
  CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                   IID_PPV_ARGS(&wic));
  if (!wic) { fwprintf(stderr, L"no wic\n"); return 3; }
  IWICStream *stream = nullptr;
  wic->CreateStream(&stream);
  stream->InitializeFromFilename(argv[2], GENERIC_WRITE);
  IWICBitmapEncoder *enc = nullptr;
  wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc);
  enc->Initialize(stream, WICBitmapEncoderNoCache);
  IWICBitmapFrameEncode *fe = nullptr;
  enc->CreateNewFrame(&fe, nullptr);
  fe->Initialize(nullptr);
  fe->SetSize((UINT)outW, (UINT)outH);
  WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppRGBA;
  fe->SetPixelFormat(&fmt);
  fe->WritePixels((UINT)outH, (UINT)outW * 4, (UINT)pix.size(), pix.data());
  fe->Commit();
  enc->Commit();
  fwprintf(stderr, L"wrote %s (%dx%d)\n", argv[2], outW, outH);
  fe->Release(); enc->Release(); stream->Release(); wic->Release();
  CoUninitialize();
  return 0;
}
