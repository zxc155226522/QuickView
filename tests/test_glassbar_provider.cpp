// 提供器 DLL 玻璃类型条验证工具：
//   test_glassbar_provider.exe <input> <outBmp> [size]
// 直接 LoadLibrary 提供器 DLL，走 IInitializeWithFile + IThumbnailProvider，
// 输出 Explorer 实际收到的 32bpp BMP（含烤入的顶部类型条）。
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <stdio.h>

// 与提供器源码一致
#include <initguid.h>
#include <propsys.h>
#include <thumbcache.h>
#include <shobjidl.h>

static const CLSID kProviderClsid = {
    0x4F8C2A6E, 0x3B5D, 0x4E7F, {0x9A, 0x1C, 0x2D, 0x3E, 0x4F, 0x5A, 0x6B, 0x7C}};

int wmain(int argc, wchar_t **argv) {
    if (argc < 3) {
        wprintf(L"usage: test_glassbar_provider.exe <input> <out.bmp> [size]\n");
        return 1;
    }
    const wchar_t *input = argv[1];
    const wchar_t *outPath = argv[2];
    UINT size = (argc > 3) ? (UINT)wcstoul(argv[3], nullptr, 10) : 256u;

    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(hr)) return (int)hr;

    int ret = 1;
    HMODULE dll = LoadLibraryW(L"E:\\xm\\看图软件\\out\\build\\Release-LTO\\QuickViewThumbnailProvider.dll");
    if (!dll) {
        wprintf(L"LoadLibrary provider failed\n");
        return 1;
    }
    typedef HRESULT(STDAPICALLTYPE *PFN_GetClassObject)(REFCLSID, REFIID, void **);
    auto getClassObject = (PFN_GetClassObject)GetProcAddress(dll, "DllGetClassObject");
    if (!getClassObject) {
        wprintf(L"no DllGetClassObject\n");
        return 1;
    }

    IClassFactory *fac = nullptr;
    hr = getClassObject(kProviderClsid, __uuidof(IClassFactory), (void **)&fac);
    if (FAILED(hr) || !fac) {
        wprintf(L"GetClassObject failed 0x%08X\n", (unsigned)hr);
        return 1;
    }

    IInitializeWithFile *init = nullptr;
    IThumbnailProvider *thumb = nullptr;
    hr = fac->CreateInstance(nullptr, __uuidof(IInitializeWithFile), (void **)&init);
    if (SUCCEEDED(hr) && init) {
        hr = init->Initialize((wchar_t *)input, STGM_READ);  // 提供器自定义接口名
        if (SUCCEEDED(hr)) {
            hr = init->QueryInterface(__uuidof(IThumbnailProvider), (void **)&thumb);
            if (SUCCEEDED(hr) && thumb) {
                HBITMAP hbmp = nullptr;
                WTS_ALPHATYPE alpha = WTSAT_UNKNOWN;
                hr = thumb->GetThumbnail(size, &hbmp, &alpha);
                if (SUCCEEDED(hr) && hbmp) {
                    BITMAP bm{};
                    if (GetObjectW(hbmp, sizeof(bm), &bm) && bm.bmBits) {
                        BITMAPFILEHEADER fh{};
                        BITMAPINFOHEADER ih{};
                        ih.biSize = sizeof(ih);
                        ih.biWidth = bm.bmWidth;
                        ih.biHeight = -bm.bmHeight;
                        ih.biPlanes = 1;
                        ih.biBitCount = 32;
                        ih.biCompression = BI_RGB;
                        DWORD imgSize = (DWORD)(bm.bmWidthBytes * bm.bmHeight);
                        fh.bfType = 0x4D42;
                        fh.bfOffBits = sizeof(fh) + sizeof(ih);
                        fh.bfSize = fh.bfOffBits + imgSize;
                        FILE *f = _wfopen(outPath, L"wb");
                        if (f) {
                            fwrite(&fh, 1, sizeof(fh), f);
                            fwrite(&ih, 1, sizeof(ih), f);
                            fwrite(bm.bmBits, 1, imgSize, f);
                            fclose(f);
                            wprintf(L"OK %dx%d -> %s\n", bm.bmWidth, bm.bmHeight, outPath);
                            ret = 0;
                        }
                    }
                    DeleteObject(hbmp);
                } else {
                    wprintf(L"GetThumbnail failed 0x%08X\n", (unsigned)hr);
                }
            }
        } else {
            wprintf(L"Load failed 0x%08X\n", (unsigned)hr);
        }
    }
    if (thumb) thumb->Release();
    if (init) init->Release();
    fac->Release();
    FreeLibrary(dll);
    CoUninitialize();
    return ret;
}
