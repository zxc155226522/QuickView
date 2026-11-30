// 提供器 DLL 玻璃类型条验证工具：
//   test_glassbar_provider.exe <input> <outPrefix> <size> [size...]
// 同一进程内对同一文件依次请求多个尺寸，打印各自耗时 —— 用于验证
// 「跨尺寸母版复用」：首个请求走解码，后续尺寸应明显快（命中内存母版）。
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <stdio.h>
#include <stdlib.h>

// 与提供器源码一致
#include <initguid.h>
#include <propsys.h>
#include <thumbcache.h>
#include <shobjidl.h>

static const CLSID kProviderClsid = {
    0x4F8C2A6E, 0x3B5D, 0x4E7F, {0x9A, 0x1C, 0x2D, 0x3E, 0x4F, 0x5A, 0x6B, 0x7C}};

int wmain(int argc, wchar_t **argv) {
    if (argc < 4) {
        wprintf(L"usage: test_glassbar_provider.exe <input> <outPrefix> <size> [size...]\n");
        return 1;
    }
    const wchar_t *input = argv[1];
    const wchar_t *outPrefix = argv[2];
    const UINT firstSize = (UINT)wcstoul(argv[3], nullptr, 10);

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
            }
            if (SUCCEEDED(hr) && thumb) {
                // 依次请求多个尺寸：同一实例 + 同一进程，观察首个解码与后续复用耗时
                ret = 0;
                for (int a = 3; a < argc; ++a) {
                    const UINT size = (UINT)wcstoul(argv[a], nullptr, 10);
                    const UINT cur = size ? size : firstSize;
                    DWORD t0 = GetTickCount();
                    HBITMAP hbmp = nullptr;
                    WTS_ALPHATYPE alpha = WTSAT_UNKNOWN;
                    hr = thumb->GetThumbnail(cur, &hbmp, &alpha);
                    DWORD ms = GetTickCount() - t0;
                    if (FAILED(hr) || !hbmp) {
                        wprintf(L"cx=%-5u FAILED 0x%08X (%lums)\n", cur, (unsigned)hr, ms);
                        ret = 1;
                        continue;
                    }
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
                        wchar_t outPath[MAX_PATH] = {};
                        swprintf_s(outPath, L"%s_%u.bmp", outPrefix, cur);
                        FILE *f = _wfopen(outPath, L"wb");
                        if (f) {
                            fwrite(&fh, 1, sizeof(fh), f);
                            fwrite(&ih, 1, sizeof(ih), f);
                            fwrite(bm.bmBits, 1, imgSize, f);
                            fclose(f);
                            wprintf(L"cx=%-5u OK %dx%d %lums -> %s\n", cur, bm.bmWidth, bm.bmHeight, ms, outPath);
                        }
                    }
                    DeleteObject(hbmp);
                }
            } else {
                wprintf(L"QueryInterface(IThumbnailProvider) failed 0x%08X\n", (unsigned)hr);
            }
        } else {
            wprintf(L"Load failed 0x%08X\n", (unsigned)hr);
        }
    if (thumb) thumb->Release();
    if (init) init->Release();
    fac->Release();
    FreeLibrary(dll);
    CoUninitialize();
    return ret;
}
