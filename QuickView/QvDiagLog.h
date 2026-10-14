#pragma once

// [Diag] Temporary lightweight file logger for tracing the zoom -> tile pipeline.
#include <cstdio>
#include <cstdarg>
#include <windows.h>

inline void QvDiagLogf(const char* fmt, ...) {
    static FILE* f = nullptr;
    if (!f) {
        fopen_s(&f, "C:/qvdiag/qvdiag.log", "w");
        if (!f) return;
    }
    SYSTEMTIME st;
    GetLocalTime(&st);
    fprintf(f, "[%02d:%02d:%02d.%03d] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc(10, f);
    fflush(f);
}
