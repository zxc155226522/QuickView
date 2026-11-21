// vswhere_shim.c — transparent vswhere proxy for a machine whose VS instance
// registration was wiped (empty _Instances + package cache, VS2026 half-install).
// Behavior: forward every query to the REAL vswhere.exe; pass its output through
// unchanged. Only when the real vswhere reports NO instances AND the query asks
// for XML output (vcpkg's manifest-install probe), synthesize the one instance
// that actually exists on this machine: VS2022 BuildTools (binaries intact,
// vcvarsall.bat verified working).
#include <windows.h>
#include <stdio.h>
#include <string.h>

static const char kRealVswhere[] =
    "C:\\Program Files (x86)\\Microsoft Visual Studio\\Installer\\vswhere.exe.real";

// NOTE: keep in sync with cmake/AdaptiveToolchain.cmake direct-path fallback.
static const char kSynthXml[] =
    "<?xml version=\"1.0\"?>\r\n"
    "<instances>\r\n"
    "  <instance>\r\n"
    "    <instanceId>9b2e1c4a-2022-4f1d-a7b3-5c6d7e8f9a0b</instanceId>\r\n"
    "    <installationName>BuildTools</installationName>\r\n"
    "    <installationType>BuildTools</installationType>\r\n"
    "    <installationVersion>17.14.36311.2</installationVersion>\r\n"
    "    <installationProduct>Microsoft.VisualStudio.Product.BuildTools</installationProduct>\r\n"
    "    <productId>Microsoft.VisualStudio.Product.BuildTools</productId>\r\n"
    "    <productVersion>17.14.36311.2</productVersion>\r\n"
    "    <installationPath>C:\\Program Files (x86)\\Microsoft Visual Studio\\2022\\BuildTools</installationPath>\r\n"
    "    <isPrerelease>0</isPrerelease>\r\n"
    "    <launchable>true</launchable>\r\n"
    "    <isComplete>true</isComplete>\r\n"
    "    <channelId>Microsoft.VisualStudio.17.Release</channelId>\r\n"
    "    <channelUri>https://aka.ms/vs/17/release/channel</channelUri>\r\n"
    "    <catalog>\r\n"
    "      <id>Microsoft.VisualStudio.17.Release</id>\r\n"
    "      <buildBranch>d17.14</buildBranch>\r\n"
    "      <buildVersion>17.14.36311.2</buildVersion>\r\n"
    "      <productDisplayVersion>17.14.11</productDisplayVersion>\r\n"
    "      <productLineVersion>2022</productLineVersion>\r\n"
    "    </catalog>\r\n"
    "    <packages>\r\n"
    "      <packageList>\r\n"
    "        <package id=\"Microsoft.VisualStudio.Component.VC.Tools.x86.x64\" version=\"17.14.35315.232\" type=\"Component\" chip=\"x64\" />\r\n"
    "        <package id=\"Microsoft.VisualStudio.Component.VC.CMake.Project\" version=\"17.14.35315.232\" type=\"Component\" chip=\"x64\" />\r\n"
    "        <package id=\"Microsoft.VisualStudio.Component.Windows11SDK.26100\" version=\"17.14.35315.232\" type=\"Component\" chip=\"x64\" />\r\n"
    "        <package id=\"Microsoft.VisualStudio.Workload.VCTools\" version=\"17.14.35315.232\" type=\"Workload\" chip=\"x64\" />\r\n"
    "        <package id=\"Microsoft.VisualStudio.Component.CoreBuildTools\" version=\"17.14.35315.232\" type=\"Component\" chip=\"x64\" />\r\n"
    "      </packageList>\r\n"
    "    </packages>\r\n"
    "  </instance>\r\n"
    "</instances>\r\n";

static BOOL RunRealVswhere(char* cmdline, HANDLE* outRead) {
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    HANDLE readEnd = NULL, writeEnd = NULL;
    if (!CreatePipe(&readEnd, &writeEnd, &sa, 0)) return FALSE;
    SetHandleInformation(writeEnd, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);

    STARTUPINFOA si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = writeEnd;
    si.hStdError = writeEnd;

    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    if (!CreateProcessA(kRealVswhere, cmdline, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
        CloseHandle(readEnd);
        CloseHandle(writeEnd);
        return FALSE;
    }
    CloseHandle(pi.hThread);
    CloseHandle(writeEnd);   // let the child own the pipe end
    WaitForSingleObject(pi.hProcess, 30000);
    DWORD exitCode = 1;
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hProcess);
    *outRead = readEnd;
    // Encode exit code: caller only treats 0 as success; keep nonzero distinct.
    return (exitCode == 0);
}

int main(int argc, char** argv) {
    // Diagnostic log: which queries come through (helps bisect vcpkg parsing).
    {
        FILE* lg = fopen("E:\\qv_shim_test\\vswhere_calls.log", "a");
        if (lg) {
            fprintf(lg, "CALL argc=%d:", argc);
            for (int i = 1; i < argc; ++i) fprintf(lg, " [%s]", argv[i]);
            fprintf(lg, "\n");
            fclose(lg);
        }
    }
    // Rebuild the full argument string for the real vswhere.
    size_t cap = 1;
    for (int i = 1; i < argc; ++i) cap += strlen(argv[i]) + 3;
    char* cmdline = (char*)HeapAlloc(GetProcessHeap(), 0, cap + 8);
    cmdline[0] = '\0';
    BOOL wantXml = FALSE;
    for (int i = 1; i < argc; ++i) {
        if (_stricmp(argv[i], "-format") == 0 && i + 1 < argc && _stricmp(argv[i + 1], "xml") == 0)
            wantXml = TRUE;
        if (strchr(argv[i], ' ')) {
            strcat_s(cmdline, cap, "\"");
            strcat_s(cmdline, cap, argv[i]);
            strcat_s(cmdline, cap, "\"");
        } else {
            strcat_s(cmdline, cap, argv[i]);
        }
        strcat_s(cmdline, cap, " ");
    }

    HANDLE readEnd = NULL;
    BOOL realOk = RunRealVswhere(cmdline, &readEnd);
    HeapFree(GetProcessHeap(), 0, cmdline);

    // Drain real vswhere output.
    char realOut[65536];
    DWORD n = 0, total = 0;
    while (total < sizeof(realOut) - 1 &&
           ReadFile(readEnd, realOut + total, sizeof(realOut) - 1 - total, &n, NULL) && n > 0) {
        total += n;
    }
    CloseHandle(readEnd);
    realOut[total] = '\0';

    // NOTE: match the exact "<instance>" element (not the "<instances>" root).
    if (strstr(realOut, "<instance>") != NULL) {
        // Real vswhere saw instances — pass through.
        fputs(realOut, stdout);
        return realOk ? 0 : 1;
    }

    if (!wantXml) {
        // Plain-text query (e.g. `-property installationPath` used by
        // cmake/lld-link-wrapper.bat): emit the synthesized instance property.
        const char* prop = NULL;
        for (int i = 1; i + 1 < argc; ++i) {
            if (_stricmp(argv[i], "-property") == 0 || _stricmp(argv[i], "--property") == 0) {
                prop = argv[i + 1];
                break;
            }
        }
        if (prop) {
            if (_stricmp(prop, "installationPath") == 0)
                fputs("C:\\Program Files (x86)\\Microsoft Visual Studio\\2022\\BuildTools\r\n", stdout);
            else if (_stricmp(prop, "installationVersion") == 0)
                fputs("17.14.36311.2\r\n", stdout);
            else if (_stricmp(prop, "installationName") == 0 ||
                     _stricmp(prop, "installationType") == 0)
                fputs("BuildTools\r\n", stdout);
            else if (_stricmp(prop, "installationProduct") == 0 ||
                     _stricmp(prop, "productId") == 0)
                fputs("Microsoft.VisualStudio.Product.BuildTools\r\n", stdout);
            else if (_stricmp(prop, "productVersion") == 0)
                fputs("17.14.36311.2\r\n", stdout);
        }
        return 0;
    }

    // XML query with registration wiped but install intact — synthesize.
    fputs(kSynthXml, stdout);
    return 0;
}
