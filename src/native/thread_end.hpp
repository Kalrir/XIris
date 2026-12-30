#pragma once
// (local zonecull) The end of a thread of ours. Its handle says so once Windows has let the thread go, which it cannot while
// the thread that waits holds the loader lock (a DLL being let go, further up its calls). Then the thread's own word is
// taken instead: the last thing it does is to count itself out, and after that it touches nothing of ours.
#include <windows.h>

namespace xi12::native {
inline bool loader_lock_held = false;   // the teardown under way holds it (Device::teardown)

inline void thread_left(volatile LONG &left) { InterlockedIncrement(&left); }

// Waits for `thread`, told to end, at most `most` ms, and lets its handle go. `count`: how many threads share `left`.
inline void thread_end(HANDLE &thread, volatile LONG &left, DWORD most, LONG count = 1) {
    if (!thread) return;
    if (!loader_lock_held) WaitForSingleObject(thread, most);
    else
        for (const ULONGLONG since = GetTickCount64(); left < count && GetTickCount64() - since < most && WaitForSingleObject(thread, 0) == WAIT_TIMEOUT;)
            Sleep(1);
    CloseHandle(thread);
    thread = nullptr;
}
}
