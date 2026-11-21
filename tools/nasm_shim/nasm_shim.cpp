// nasm_shim.cpp — proxy for NASM on a machine whose build tree lives under a
// non-ASCII directory. nasm 2.16.01 cannot open files under Chinese directories
// (ANSI/UTF-8 argv mismatch). This shim rewrites any argument containing
// non-ASCII characters to the ASCII `T:` alias drive (subst T: E:\xm\看图软件,
// same physical directory) and forwards everything to the real nasm.
//
// Keep in sync:
//   - the project prefix below matches the physical project path;
//   - `subst T: E:\xm\看图软件` must exist before building (created once per boot);
//   - cmake/AdaptiveToolchain.cmake points ADAPTIVE_NASM at this shim.
#include <windows.h>
#include <shlwapi.h>
#include <string>
#include <vector>
#include <cstdio>

#pragma comment(lib, "shlwapi.lib")

static const wchar_t kRealNasm[] = L"C:\\Program Files\\LLVM\\bin\\nasm.exe";
static const wchar_t kProjectPrefix[] = L"E:\\xm\\看图软件";
static const wchar_t kAliasPrefix[] = L"T:";

static bool HasNonAscii(const std::wstring& s) {
    for (wchar_t c : s)
        if (static_cast<unsigned>(c) > 0x7F) return true;
    return false;
}

static std::wstring MapToAscii(const std::wstring& arg) {
    if (!HasNonAscii(arg)) return arg;

    // Normalize forward slashes for any non-ASCII arg (covers "E:\..." and
    // "-IE:\..." style flags alike).
    std::wstring norm = arg;
    for (wchar_t& c : norm)
        if (c == L'/') c = L'\\';

    // 1) project dir alias: E:\xm\看图软件\... -> T:\...
    {
        std::wstring upper = norm;
        std::wstring prefixUpper = kProjectPrefix;
        CharUpperBuffW(&upper[0], (DWORD)upper.size());
        CharUpperBuffW(&prefixUpper[0], (DWORD)prefixUpper.size());
        size_t pos = upper.find(prefixUpper);
        if (pos != std::wstring::npos) {
            std::wstring out = norm;
            out.replace(pos, prefixUpper.size(), kAliasPrefix);
            if (!HasNonAscii(out)) return out;
        }
    }

    // 2) fallback: 8.3 short path (works for volumes/dirs that have one)
    wchar_t shortBuf[MAX_PATH]{};
    DWORD n = GetShortPathNameW(arg.c_str(), shortBuf, MAX_PATH);
    if (n > 0 && n < MAX_PATH && !HasNonAscii(shortBuf)) return shortBuf;

    // 3) give up — let real nasm report the failure.
    return norm;
}

int main() {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return 2;

    std::wstring cmd;
    cmd += L'"';
    cmd += kRealNasm;
    cmd += L'"';
    for (int i = 1; i < argc; ++i) {
        std::wstring a = MapToAscii(argv[i]);
        if (a.find(L' ') != std::wstring::npos) {
            cmd += L" \"";
            cmd += a;
            cmd += L'"';
        } else {
            cmd += L' ';
            cmd += a;
        }
    }
    LocalFree(argv);

    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(kRealNasm, buf.data(), nullptr, nullptr, TRUE, 0,
                        nullptr, nullptr, &si, &pi)) {
        fprintf(stderr, "nasm_shim: failed to launch real nasm\n");
        return 2;
    }
    CloseHandle(pi.hThread);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exitCode = 1;
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hProcess);
    return (int)exitCode;
}
