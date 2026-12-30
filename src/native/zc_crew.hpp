#pragma once
// (local zonecull wx48) Two threads that help the game thread through a loop it would do alone, while it does the same
// loop: chunks of 0..n are claimed one by one, by whoever is free, and run() returns once all are done. The loop's body
// may only read what is shared and write what belongs to its own indices, and must not throw. A thread that wakes late
// costs nothing: the game thread takes the chunks itself. They spin a moment after a job, as the next one follows soon.
#include <windows.h>
#include <intrin.h>
#include <xmmintrin.h>
#include <cstddef>
#include <cstdint>
#include "thread_end.hpp"

namespace xi12::native {
class ZcCrew {
public:
    template<class F> void run(size_t n, size_t chunk, bool helped, const F &body) {
        if (!n) return;
        const LONG chunks = LONG((n + chunk - 1) / chunk);
        if (!helped || chunks < 3 || !start()) { body(size_t(0), n); return; }
        const LONG turn = turn_ + 1;
        // No index of this turn yet, and none left of the last one's: a late thread must not take the last turn's counter
        // together with this job's length.
        InterlockedExchange64(&next_, LONG64(uint64_t(uint32_t(turn)) << 32 | 0x7fffffffu));
        call_ = [](const void *f, size_t a, size_t b) { (*static_cast<const F *>(f))(a, b); };
        body_ = &body; n_ = n; chunk_ = chunk; chunks_ = chunks; done_ = 0; csr_ = _mm_getcsr();
        InterlockedExchange64(&next_, LONG64(uint64_t(uint32_t(turn)) << 32));   // (after the job's fields: from here it can be claimed)
        InterlockedExchange(&turn_, turn);
        if (asleep_) WakeByAddressAll(const_cast<LONG *>(&turn_));
        work(turn);
        for (unsigned spins = 0; done_ != chunks; ++spins)   // (a chunk another thread is in: a few microseconds)
            if (spins < 20000) _mm_pause(); else SwitchToThread();
    }
    void stop() {
        if (!threads_[0]) return;
        InterlockedExchange(&quit_, 1); InterlockedIncrement(&turn_); WakeByAddressAll(const_cast<LONG *>(&turn_));
        const LONG running = (threads_[0] ? 1 : 0) + (threads_[1] ? 1 : 0);
        for (HANDLE &t : threads_) thread_end(t, left_, 2000, running);
    }
private:
    bool start() {
        if (threads_[0]) return true;
        if (failed_) return false;
        quit_ = left_ = 0;
        for (HANDLE &t : threads_) t = CreateThread(nullptr, 0, main, this, 0, nullptr);
        if (!threads_[0]) { threads_[0] = threads_[1]; threads_[1] = nullptr; }
        failed_ = !threads_[0];
        return !failed_;
    }
    // Claims chunks of this turn's job until none is left. The turn stands in the counter itself, so a thread that comes
    // late finds another turn there and takes nothing; while a chunk is unclaimed the job's fields are this turn's.
    void work(LONG turn) {
        for (;;) {
            const LONG64 seen = InterlockedCompareExchange64(&next_, 0, 0);
            if (LONG(uint32_t(uint64_t(seen) >> 32)) != turn) return;
            const LONG at = LONG(uint32_t(seen));
            const auto call = call_; const void *const body = body_; const size_t n = n_, chunk = chunk_; const unsigned csr = csr_;
            if (at >= chunks_) return;
            if (InterlockedCompareExchange64(&next_, seen + 1, seen) != seen) continue;
            const unsigned mine = _mm_getcsr();
            if (mine != csr) _mm_setcsr(csr);
            const size_t from = size_t(at) * chunk, to = from + chunk < n ? from + chunk : n;
            call(body, from, to);
            if (mine != csr) _mm_setcsr(mine);
            InterlockedIncrement(&done_);
        }
    }
    static DWORD WINAPI main(void *self) {
        auto &c = *static_cast<ZcCrew *>(self);
        LONG seen = c.turn_;
        for (;;) {
            LONG now;
            for (unsigned spins = 0; (now = c.turn_) == seen && spins < 4000; ++spins) _mm_pause();   // (about 0.1 ms)
            if (now == seen) {
                InterlockedIncrement(&c.asleep_);
                while ((now = c.turn_) == seen) WaitOnAddress(&c.turn_, &seen, sizeof(LONG), INFINITE);
                InterlockedDecrement(&c.asleep_);
            }
            if (c.quit_) { thread_left(c.left_); return 0; }
            seen = now;
            c.work(now);
        }
    }
    HANDLE threads_[2]{};
    bool failed_ = false;
    void (*volatile call_)(const void *, size_t, size_t) = nullptr;
    const void *volatile body_ = nullptr;
    volatile size_t n_ = 0, chunk_ = 0;
    volatile unsigned csr_ = 0;
    volatile LONG chunks_ = 0, quit_ = 0, left_ = 0;
    alignas(64) volatile LONG turn_ = 0;
    volatile LONG asleep_ = 0;
    alignas(64) volatile LONG64 next_ = 0;
    alignas(64) volatile LONG done_ = 0;
};
inline ZcCrew zc_crew;   // (the game thread's alone to run and stop)
} // namespace xi12::native
