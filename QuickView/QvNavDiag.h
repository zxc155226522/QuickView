#pragma once
// [NAV-DIAG] 翻页卡顿探针：环境变量 QV_NAV_DEBUG=1 时启用，把
//   - WndProc 每条消息的处理耗时（>=40ms 才记录，能定位"整个窗口冻住"发生在哪条消息里）
//   - 翻页链路分段耗时（目录枚举 / 注册表 / 头探测 / Shell 缓存占位 / 派发）
//   - 画廊胶卷面板刷新耗时
// 写到 E:\qv_nav_diag.log（UTF-8）。未设置环境变量时每个调用点只有一次静态布尔读取。
#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace QvNavDiag {

inline bool On() {
    static const bool enabled = [] {
        char buf[16] = {};
        DWORD n = GetEnvironmentVariableA("QV_NAV_DEBUG", buf, (DWORD)(sizeof(buf) - 1));
        return n > 0 && buf[0] != '0';
    }();
    return enabled;
}

inline double Ms() {
    static const LARGE_INTEGER freq = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return f;
    }();
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart * 1000.0 / (double)freq.QuadPart;
}

inline void LogW(const wchar_t* fmt, ...) {
    if (!On()) return;
    wchar_t wide[1024];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(wide, _TRUNCATE, fmt, ap);
    va_end(ap);

    SYSTEMTIME st;
    GetLocalTime(&st);

    static CRITICAL_SECTION cs;
    static bool csInit = [] { InitializeCriticalSection(&cs); return true; }();
    (void)csInit;

    EnterCriticalSection(&cs);
    FILE* f = nullptr;
    if (fopen_s(&f, "E:\\qv_nav_diag.log", "ab") == 0 && f) {
        char head[64];
        sprintf_s(head, "[%02d:%02d:%02d.%03d] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
        fwrite(head, 1, strlen(head), f);

        int need = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
        if (need > 1) {
            char stackBuf[2048];
            char* bufLocal = need <= (int)sizeof(stackBuf) ? stackBuf : (char*)malloc((size_t)need);
            if (bufLocal && WideCharToMultiByte(CP_UTF8, 0, wide, -1, bufLocal, need, nullptr, nullptr) > 0) {
                fwrite(bufLocal, 1, (size_t)need - 1, f);
                fputc('\n', f);
            }
            if (bufLocal != stackBuf) free(bufLocal);
        }
        fclose(f);
    }
    LeaveCriticalSection(&cs);
}

// 作用域计时：离开作用域时打一条 "tag done Xms"
struct Scope {
    double t0 = 0.0;
    bool active = false;
    const wchar_t* tag = nullptr;
    explicit Scope(const wchar_t* t) : tag(t) {
        if (On()) {
            active = true;
            t0 = Ms();
        }
    }
    ~Scope() {
        if (active) LogW(L"%ls done %.1fms", tag, Ms() - t0);
    }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
};

inline const char* MsgName(UINT m) {
    switch (m) {
        // 系统消息
        case 0x0002: return "WM_DESTROY";
        case 0x0003: return "WM_MOVE";
        case 0x0005: return "WM_SIZE";
        case 0x0006: return "WM_ACTIVATE";
        case 0x000F: return "WM_PAINT";
        case 0x0010: return "WM_CLOSE";
        case 0x0011: return "WM_QUERYENDSESSION";
        case 0x0113: return "WM_TIMER";
        case 0x0014: return "WM_ERASEBKGND";
        case 0x001A: return "WM_SETTINGCHANGE";
        case 0x0046: return "WM_WINDOWPOSCHANGING";
        case 0x0047: return "WM_WINDOWPOSCHANGED";
        case 0x004A: return "WM_COPYDATA";
        case 0x007E: return "WM_DISPLAYCHANGE";
        case 0x0083: return "WM_NCCALCSIZE";
        case 0x0084: return "WM_NCHITTEST";
        case 0x0086: return "WM_NCACTIVATE";
        case 0x0100: return "WM_KEYDOWN";
        case 0x0101: return "WM_KEYUP";
        case 0x0102: return "WM_CHAR";
        case 0x0110: return "WM_CAPTURECHANGED";
        case 0x0112: return "WM_SYSCOMMAND";
        case 0x0200: return "WM_MOUSEMOVE";
        case 0x0201: return "WM_LBUTTONDOWN";
        case 0x0202: return "WM_LBUTTONUP";
        case 0x020A: return "WM_MOUSEWHEEL";
        case 0x0232: return "WM_EXITSIZEMOVE";
        case 0x031E: return "WM_DWMCOMPOSITIONCHANGED";
        // 应用自定义消息（WM_APP = 0x8000, WM_USER = 0x0400）
        case 0x8001: return "WM_APP+1(CoroutineResume)";
        case 0x8002: return "WM_UPDATE_FOUND";
        case 0x8003: return "WM_ENGINE_EVENT";
        case 0x8004: return "WM_DEFERRED_REPAINT";
        case 0x800A: return "WM_ROUTED_OPEN";
        case 0x8015: return "WM_GAMUT_WARNING_READY";
        case 0x8016: return "WM_ANIM_SEEK_READY";
        case 0x8018: return "WM_DOCRENDER_RESULT";
        case 0x8019: return "WM_DOCRENDER_THUMB";
        case 0x801A: return "WM_APP_ASYNC_RASTERIZE";
        case 0x8032: return "WM_NAVIGATOR_DIR_CHANGED";
        case 0x8062: return "WM_PRINT_FINISHED";
        case 0x8063: return "WM_APP+99";
        case 0x0465: return "WM_THUMB_KEY_READY";
        case 0x046F: return "WM_IMAGE_THUMB_READY";
        default: return "";
    }
}

} // namespace QvNavDiag
