// ============================================================================
// ProcessRouter Implementation
// ============================================================================
// Chrome-Level Star-Topology process routing via Named Pipe + Named Mutex.
// See ProcessRouter.h for architecture overview.
// ============================================================================

#include "pch.h"
#include "ProcessRouter.h"
#include <vector>
#include <mutex>
#include <thread>
#include <atomic>
#include <algorithm>
#include <shellapi.h>
#include <shlwapi.h>
#pragma comment(lib, "Shlwapi.lib")

namespace QuickView::ProcessRouter {

// ─── Constants ───────────────────────────────────────────────────────────────

static constexpr wchar_t kMutexName[]     = L"Local\\QuickView_Master_v1";
static constexpr wchar_t kViewerChildArg[] = L"--viewer-child";
static constexpr DWORD   kPipeBufferSize  = 8192;   // bytes
static constexpr DWORD   kRouteTimeoutMs  = 2000;   // max wait for pipe connect
static constexpr int     kRouteRetryCount = 3;
static constexpr DWORD   kRouteRetryMs    = 150;

// Pipe name includes session ID for Terminal Services isolation.
static std::wstring BuildPipeName() {
    DWORD sessionId = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &sessionId);
    return L"\\\\.\\pipe\\QuickView_Route_S" + std::to_wstring(sessionId);
}

// ─── Module State ────────────────────────────────────────────────────────────

static HANDLE               s_mutex          = nullptr;
static std::wstring          s_pipeName;
static std::jthread          s_serverThread;
static HANDLE               s_connectEvent   = nullptr;  // manual-reset for cancel
static PathCallback          s_onNewPath      = nullptr;
static void*                s_onNewPathContext = nullptr;

static std::mutex            s_childMutex;
static std::vector<HANDLE>   s_childHandles;        // owned process handles
static std::jthread          s_childWatcher;
static std::atomic<bool>     s_masterExiting{false};
static DWORD                 s_masterThreadId = 0;

// ─── Pipe Server ─────────────────────────────────────────────────────────────

static void PurgeDeadChildren() {
    // Caller must hold s_childMutex.
    std::erase_if(s_childHandles, [](HANDLE h) {
        if (WaitForSingleObject(h, 0) == WAIT_OBJECT_0) {
            CloseHandle(h);
            return true;
        }
        return false;
    });
}

static void ServerLoop(std::stop_token st) {
    SetThreadDescription(GetCurrentThread(), L"QuickView::PipeServer");

    while (!st.stop_requested()) {
        // Create one pipe instance, wait for a client.
        HANDLE hPipe = CreateNamedPipeW(
            s_pipeName.c_str(),
            PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT,
            PIPE_UNLIMITED_INSTANCES,
            0, kPipeBufferSize,
            0, nullptr);

        if (hPipe == INVALID_HANDLE_VALUE) {
            Sleep(100);
            continue;
        }

        // Overlapped connect — cancellable via s_connectEvent.
        OVERLAPPED ov{};
        ov.hEvent = s_connectEvent;
        ResetEvent(s_connectEvent);

        BOOL connected = ConnectNamedPipe(hPipe, &ov);
        if (!connected) {
            DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING) {
                // Wait for either: client connects OR stop requested.
                HANDLE waits[] = { s_connectEvent }; (void)waits; (void)waits;
                while (!st.stop_requested()) {
                    DWORD w = WaitForSingleObject(s_connectEvent, 200); (void)w; (void)w;
                    if (w == WAIT_OBJECT_0) break;
                }
                if (st.stop_requested()) {
                    CancelIoEx(hPipe, &ov);
                    CloseHandle(hPipe);
                    break;
                }
                // Check overlapped result.
                DWORD dummy = 0;
                if (!GetOverlappedResult(hPipe, &ov, &dummy, FALSE)) {
                    CloseHandle(hPipe);
                    continue;
                }
            } else if (err == ERROR_PIPE_CONNECTED) {
                // Client already connected before ConnectNamedPipe returned.
            } else {
                CloseHandle(hPipe);
                Sleep(50);
                continue;
            }
        }

        // Read binary payload: [uint64_t hwndVal][wchar_t path...]
        alignas(8) char buf[4096]{};
        DWORD bytesRead = 0;
        BOOL ok = ReadFile(hPipe, buf, sizeof(buf), &bytesRead, nullptr);
        DisconnectNamedPipe(hPipe);
        CloseHandle(hPipe);

        if (ok && bytesRead >= sizeof(uint64_t) + sizeof(wchar_t)) {
            uint64_t rawHwnd = 0;
            memcpy(&rawHwnd, buf, sizeof(uint64_t));

            RoutePayload payload;
            payload.hFgCaller = reinterpret_cast<HWND>(static_cast<uintptr_t>(rawHwnd));

            const wchar_t* pathStart = reinterpret_cast<const wchar_t*>(buf + sizeof(uint64_t));
            size_t maxWChars = (bytesRead - sizeof(uint64_t)) / sizeof(wchar_t);

            size_t wlen = 0;
            while (wlen < maxWChars && pathStart[wlen] != L'\0') {
                wlen++;
            }
            payload.path.assign(pathStart, wlen);

            // 空 path 也回调:多实例模式下裸启动(无参数)由回调决定开欢迎窗;
            // 单实例模式下回调内自行忽略空 path。
            if (s_onNewPath) {
                s_onNewPath(std::move(payload), s_onNewPathContext);
            }
        }
    }
}

// ─── Child Watcher ───────────────────────────────────────────────────────────

static void ChildWatcherLoop(std::stop_token st) {
    SetThreadDescription(GetCurrentThread(), L"QuickView::ChildWatcher");

    while (!st.stop_requested()) {
        std::vector<HANDLE> snapshot;
        {
            std::lock_guard lk(s_childMutex);
            PurgeDeadChildren();
            snapshot = s_childHandles;
        }

        if (snapshot.empty()) {
            // No children to watch.
            if (s_masterExiting.load(std::memory_order_acquire)) {
                // Master window closed + no children → signal quit.
                PostThreadMessageW(s_masterThreadId, WM_QUIT, 0, 0);
                return;
            }
            Sleep(200);
            continue;
        }

        // Wait on up to MAXIMUM_WAIT_OBJECTS handles (or chunk).
        DWORD count = static_cast<DWORD>(std::min<size_t>(snapshot.size(), MAXIMUM_WAIT_OBJECTS));
        DWORD w = WaitForMultipleObjects(count, snapshot.data(), FALSE, 500); (void)w; (void)w;
        // Any child exiting triggers re-check; loop back to PurgeDeadChildren.
    }
}

// ─── Public API ──────────────────────────────────────────────────────────────

RouteResult TryRoute(bool singleInstanceEnabled) {
    // Thumbnail extraction workers are spawned by the Explorer shell extension
    // (ThumbnailProvider.dll) and must run independently. If they take part in
    // single-instance routing, an existing Master window would "capture" the
    // request and the thumbnail would never be produced — Explorer shows nothing
    // for .cdr/.pdf/... This covers both --thumbnail and --thumbnail-server
    // (the latter is a prefix of the former).
    if (::wcsstr(::GetCommandLineW(), L"--thumbnail")) {
        return RouteResult::Independent;
    }

    if (!singleInstanceEnabled) {
        return RouteResult::Independent;
    }

    s_pipeName = BuildPipeName();

    // Attempt to claim the Master mutex.
    s_mutex = CreateMutexW(nullptr, TRUE, kMutexName);
    if (!s_mutex) {
        return RouteResult::Independent; // OS error, fallback
    }

    if (GetLastError() != ERROR_ALREADY_EXISTS) {
        // WE are the first instance → Master.
        return RouteResult::BecameMaster;
    }

    // Master already exists. Route our path to it via Named Pipe.
    CloseHandle(s_mutex);
    s_mutex = nullptr;

    std::wstring path = ParseImagePath();

    HWND hFgCaller = GetForegroundWindow();
    if (!hFgCaller) hFgCaller = GetShellWindow();

    // Struct-aligned binary payload buffer: [uint64_t hwndVal (8 bytes)][wchar_t path...]
    const uint64_t hwndVal = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hFgCaller));
    const size_t pathBytes = (path.length() + 1) * sizeof(wchar_t);
    std::vector<uint8_t> payloadBuf(sizeof(uint64_t) + pathBytes);
    memcpy(payloadBuf.data(), &hwndVal, sizeof(uint64_t));
    memcpy(payloadBuf.data() + sizeof(uint64_t), path.c_str(), pathBytes);

    for (int attempt = 0; attempt < kRouteRetryCount; ++attempt) {
        if (!WaitNamedPipeW(s_pipeName.c_str(), kRouteTimeoutMs)) {
            Sleep(kRouteRetryMs);
            continue;
        }

        HANDLE hPipe = CreateFileW(
            s_pipeName.c_str(),
            GENERIC_WRITE,
            0, nullptr,
            OPEN_EXISTING,
            0, nullptr);

        if (hPipe == INVALID_HANDLE_VALUE) {
            Sleep(kRouteRetryMs);
            continue;
        }

        DWORD bytesToWrite = static_cast<DWORD>(payloadBuf.size());
        DWORD written = 0;
        WriteFile(hPipe, payloadBuf.data(), bytesToWrite, &written, nullptr);
        FlushFileBuffers(hPipe);
        CloseHandle(hPipe);

        // Core fix: The router process currently still holds the foreground focus permission granted by Explorer
        // Before exiting, delegate it to all processes that are about to request foreground permissions (e.g. main process or newly spawned child processes)
        AllowSetForegroundWindow(ASFW_ANY);

        return RouteResult::RoutedToMaster;
    }

    // Pipe unreachable after retries. Become independent (orphan protection).
    return RouteResult::Independent;
}

void StartMasterServer(PathCallback onNewPath, void* context) {
    s_onNewPath = onNewPath;
    s_onNewPathContext = context;
    s_masterThreadId = GetCurrentThreadId();

    // Create manual-reset event for cancellable ConnectNamedPipe.
    s_connectEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);

    // Pipe server thread.
    s_serverThread = std::jthread(ServerLoop);

    // Child watcher thread.
    s_childWatcher = std::jthread(ChildWatcherLoop);
}

void ShutdownMaster() {
    // Stop pipe server.
    if (s_serverThread.joinable()) {
        s_serverThread.request_stop();
        if (s_connectEvent) SetEvent(s_connectEvent);
        s_serverThread.join();
    }
    if (s_connectEvent) {
        CloseHandle(s_connectEvent);
        s_connectEvent = nullptr;
    }

    // Stop child watcher.
    if (s_childWatcher.joinable()) {
        s_childWatcher.request_stop();
        s_childWatcher.join();
    }

    // Close remaining child handles (don't terminate — they're independent viewers).
    {
        std::lock_guard lk(s_childMutex);
        for (HANDLE h : s_childHandles) CloseHandle(h);
        s_childHandles.clear();
    }

    // Release mutex.
    if (s_mutex) {
        ReleaseMutex(s_mutex);
        CloseHandle(s_mutex);
        s_mutex = nullptr;
    }

    s_onNewPath = nullptr;
    s_onNewPathContext = nullptr;
}

void SpawnViewer(const std::wstring& imagePath, HWND hFgCaller, HWND hCascadeBase) {
    wchar_t exePath[MAX_PATH]{};
    if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) == 0) return;

    // Cascade index: how many live children already exist (before this one).
    int cascadeIndex = 0;
    {
        std::lock_guard lk(s_childMutex);
        PurgeDeadChildren();
        cascadeIndex = static_cast<int>(s_childHandles.size());
    }

    // Build: "QuickView.exe" --viewer-child "C:\path\to\image.jpg" [--fg-caller <HWND>] [--win-pos "x,y"] [--win-size "w,h"]
    std::wstring cmdLine;
    cmdLine.reserve(MAX_PATH * 3);
    cmdLine += L'"';
    cmdLine += exePath;
    cmdLine += L"\" ";
    cmdLine += kViewerChildArg;
    cmdLine += L" \"";
    cmdLine += imagePath;
    cmdLine += L'"';

    if (hFgCaller && IsWindow(hFgCaller)) {
        cmdLine += L" --fg-caller 0x";
        wchar_t hexBuf[32]{};
        swprintf_s(hexBuf, L"%IX", reinterpret_cast<uintptr_t>(hFgCaller));
        cmdLine += hexBuf;
    }

    // 级联定位:新窗口基于母窗位置向右下偏移,避免多窗口完全重叠。
    // 母窗已隐藏/最小化时跳过级联,避免最小化幽灵坐标(-32000,-32000 / 160x28)被夹取到左上角(0,0)。
    // 母窗最大化/铺满显示器时不传尺寸(子窗沿用自身保存尺寸),只传位置。
    if (hCascadeBase && IsWindow(hCascadeBase) && IsWindowVisible(hCascadeBase) && !IsIconic(hCascadeBase)) {
        RECT rc{};
        if (GetWindowRect(hCascadeBase, &rc)) {
            UINT dpi = GetDpiForWindow(hCascadeBase);
            if (dpi == 0) dpi = 96;
            const int step = MulDiv(28, static_cast<int>(dpi), 96);

            MONITORINFO mi{};
            mi.cbSize = sizeof(mi);
            HMONITOR hMon = MonitorFromRect(&rc, MONITOR_DEFAULTTONEAREST);
            const bool haveWork = hMon && GetMonitorInfoW(hMon, &mi);

            const bool masterMaximized = IsZoomed(hCascadeBase) != FALSE;
            const bool monitorSized = haveWork &&
                (rc.right - rc.left) >= (mi.rcMonitor.right - mi.rcMonitor.left) &&
                (rc.bottom - rc.top) >= (mi.rcMonitor.bottom - mi.rcMonitor.top);

            // 子窗尺寸:正常母窗传自身尺寸;否则用保守值参与工作区夹取(不传给子窗)。
            int cw, ch;
            bool passSize;
            if (!masterMaximized && !monitorSized) {
                cw = rc.right - rc.left;
                ch = rc.bottom - rc.top;
                passSize = (cw >= 200 && ch >= 200);
                if (!passSize) {
                    cw = 800;
                    ch = 600;
                }
            } else {
                cw = 800;
                ch = 600;
                passSize = false;
            }

            // +1:首个子窗也偏移一步,避免与母窗完全重叠。
            const int idx = (cascadeIndex + 1) % 12;
            int x = rc.left + idx * step;
            int y = rc.top + idx * step;

            if (haveWork) {
                if (x + cw > mi.rcWork.right)  x = mi.rcWork.right - cw;
                if (y + ch > mi.rcWork.bottom) y = mi.rcWork.bottom - ch;
                if (x < mi.rcWork.left)  x = mi.rcWork.left;
                if (y < mi.rcWork.top)   y = mi.rcWork.top;
            }

            wchar_t numBuf[48]{};
            swprintf_s(numBuf, L"%d,%d", x, y);
            cmdLine += L" --win-pos \"";
            cmdLine += numBuf;
            cmdLine += L'"';

            if (passSize) {
                swprintf_s(numBuf, L"%d,%d", cw, ch);
                cmdLine += L" --win-size \"";
                cmdLine += numBuf;
                cmdLine += L'"';
            }
        }
    }

    std::vector<wchar_t> buf(cmdLine.begin(), cmdLine.end());
    buf.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_SHOWNORMAL;

    PROCESS_INFORMATION pi{};
    if (CreateProcessW(
            nullptr, buf.data(),
            nullptr, nullptr, FALSE,
            0, nullptr, nullptr,
            &si, &pi))
    {
        CloseHandle(pi.hThread);

        // Allow child to SetForegroundWindow.
        AllowSetForegroundWindow(pi.dwProcessId);

        std::lock_guard lk(s_childMutex);
        PurgeDeadChildren();
        s_childHandles.push_back(pi.hProcess);
    }
}

bool HasActiveChildren() {
    std::lock_guard lk(s_childMutex);
    PurgeDeadChildren();
    return !s_childHandles.empty();
}

void WaitForAllChildren() {
    for (;;) {
        std::vector<HANDLE> snapshot;
        {
            std::lock_guard lk(s_childMutex);
            PurgeDeadChildren();
            snapshot = s_childHandles;
        }
        if (snapshot.empty()) break;

        DWORD count = static_cast<DWORD>(std::min<size_t>(snapshot.size(), MAXIMUM_WAIT_OBJECTS));
        WaitForMultipleObjects(count, snapshot.data(), TRUE, 2000);
    }
}

void SetMasterWindowClosed(DWORD masterThreadId) {
    s_masterThreadId = masterThreadId;
    s_masterExiting.store(true, std::memory_order_release);
}

bool IsViewerChild() {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return false;

    bool found = false;
    for (int i = 1; i < argc; ++i) {
        if (argv[i] && _wcsicmp(argv[i], kViewerChildArg) == 0) {
            found = true;
            break;
        }
    }
    LocalFree(argv);
    return found;
}

HWND ParseFgCaller() {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return nullptr;

    HWND hResult = nullptr;
    for (int i = 1; i + 1 < argc; ++i) {
        if (argv[i] && _wcsicmp(argv[i], L"--fg-caller") == 0) {
            if (argv[i + 1]) {
                uintptr_t val = 0;
                if (swscanf_s(argv[i + 1], L"0x%IX", &val) == 1 || swscanf_s(argv[i + 1], L"%IX", &val) == 1) {
                    HWND h = reinterpret_cast<HWND>(val);
                    if (h && IsWindow(h)) {
                        hResult = h;
                    }
                }
            }
            break;
        }
    }
    LocalFree(argv);
    return hResult;
}

// Shared helper: read "x,y" integer pair following |flag| on the command line.
static bool ParseFlagCoordPair(const wchar_t* flag, int* a, int* b) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return false;

    bool ok = false;
    for (int i = 1; i + 1 < argc; ++i) {
        if (argv[i] && _wcsicmp(argv[i], flag) == 0) {
            if (argv[i + 1]) {
                int v1 = 0, v2 = 0;
                if (swscanf_s(argv[i + 1], L"%d,%d", &v1, &v2) == 2) {
                    *a = v1;
                    *b = v2;
                    ok = true;
                }
            }
            break;
        }
    }
    LocalFree(argv);
    return ok;
}

bool ParseCascadePos(POINT* posOut) {
    int x = 0, y = 0;
    if (!ParseFlagCoordPair(L"--win-pos", &x, &y)) return false;
    if (posOut) {
        posOut->x = x;
        posOut->y = y;
    }
    return true;
}

bool ParseCascadeSize(SIZE* sizeOut) {
    int w = 0, h = 0;
    if (!ParseFlagCoordPair(L"--win-size", &w, &h)) return false;
    if (w <= 0 || h <= 0) return false;
    if (sizeOut) {
        sizeOut->cx = w;
        sizeOut->cy = h;
    }
    return true;
}

std::wstring ParseImagePath() {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return {};

    std::wstring result;

    // Pattern 1: --viewer-child "path"
    for (int i = 1; i + 1 < argc; ++i) {
        if (argv[i] && _wcsicmp(argv[i], kViewerChildArg) == 0) {
            if (argv[i + 1]) result = argv[i + 1];
            LocalFree(argv);
            return result;
        }
    }

    // Pattern 2: Normal launch — first non-flag argument is the image path.
    for (int i = 1; i < argc; ++i) {
        if (argv[i] && argv[i][0] != L'-') {
            result = argv[i];
            break;
        }
    }
    LocalFree(argv);
    return result;
}

} // namespace QuickView::ProcessRouter
