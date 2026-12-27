#pragma once
// The helper's crash line: when it is about to crash (an exception nothing handled), one line in its log names the fault and
// where it happened, and the crash goes on as it would have. No heap and none of the C library's file locks: the crash may
// have come while either was held. (tests/crash-record-test.cpp runs it.)
#include <windows.h>
#include <cstdio>
#include <cwchar>

namespace xi12::look {
inline HANDLE crash_log = nullptr;
inline LPTOP_LEVEL_EXCEPTION_FILTER crash_previous = nullptr;

inline LONG WINAPI crash_filter(EXCEPTION_POINTERS *e) {
    static volatile LONG once = 0;
    if (!InterlockedExchange(&once, 1)) {
        static wchar_t path[MAX_PATH];
        static char line[MAX_PATH + 128];
        const void *const address = e->ExceptionRecord->ExceptionAddress;
        HMODULE module = nullptr;
        int length;
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               static_cast<LPCWSTR>(address), &module) && GetModuleFileNameW(module, path, MAX_PATH)) {
            const wchar_t *name = wcsrchr(path, L'\\');
            length = snprintf(line, sizeof line, "CRASH: exception 0x%08lX in %ls+0x%llx\r\n", e->ExceptionRecord->ExceptionCode,
                              name ? name + 1 : path, static_cast<unsigned long long>(ULONG_PTR(address) - ULONG_PTR(module)));
        } else {
            length = snprintf(line, sizeof line, "CRASH: exception 0x%08lX at %p, in no loaded file\r\n", e->ExceptionRecord->ExceptionCode, address);
        }
        OVERLAPPED end{};   // (at the file's end, wherever the C library left off)
        end.Offset = end.OffsetHigh = 0xFFFFFFFF;
        DWORD written = 0;
        if (length > 0) WriteFile(crash_log, line, DWORD(length < int(sizeof line) ? length : int(sizeof line) - 1), &written, &end);
    }
    return crash_previous ? crash_previous(e) : EXCEPTION_CONTINUE_SEARCH;
}
inline void crash_line_to(HANDLE log) {
    crash_log = log;
    crash_previous = SetUnhandledExceptionFilter(crash_filter);
}
}
