#pragma once

// save_wake: the wait of the game's helper thread that runs while the main thread saves, loads or rebuilds its
// cached data.
//
// The game runs that work on the main thread and starts a helper thread (tbb_thread) that keeps the loading screen
// alive: it calls one update function (0x5C4460) in a loop until the main thread sets the helper's stop byte, and
// the update function ends with Sleep(50). The main thread then joins the helper, so every save, load and rebuild
// ends with a wait of up to 50 ms (25 ms on average) for a thread that only sleeps.
//
// The module runs the same update and then waits on a generation counter instead of sleeping: the main thread bumps
// the counter just before it joins the helper, which wakes the helper at once; without a bump the wait ends after
// the same 50 ms. Every join in the game follows the stop byte's write (0x5CE531/0x5CE559, 0x5CDD66/0x5CDDB6,
// 0x776C93/0x776CE3, 0xD8475C/0xD848EC), so after a wake the helper's loop sees the stop byte and ends.
//
// A race: the main thread may bump the counter after the helper read it but before it waits (WaitOnAddress then
// returns at once, the value differs), or before the helper even entered the update (the helper read the new value
// and would sleep the whole 50 ms). For the second case the gate also counts the joins in progress: while one runs,
// the helper does not wait at all. The game's helper loop checks the stop byte after each update, so a skipped wait
// only means one more update before it ends, as with any short sleep.

#include <windows.h>

#include <cstdint>

#pragma comment(lib, "Synchronization.lib")

namespace sb::save_wake {

constexpr DWORD kWaitMs = 50;  // the game's Sleep(50)

enum class WaitEnd { Skipped, Woken, TimedOut };

class Gate {
public:
    // Read on the helper thread before the update.
    LONG Generation() const noexcept { return generation_; }

    // After the update: waits until the generation differs from `seen` or `ms` passed. Skipped while a join runs.
    WaitEnd Wait(LONG seen, DWORD ms = kWaitMs) noexcept {
        if (joining_ != 0) return WaitEnd::Skipped;
        const ULONGLONG start = NowMs();
        for (;;) {
            if (generation_ != seen) return WaitEnd::Woken;
            const ULONGLONG spent = NowMs() - start;
            if (spent >= ms) return WaitEnd::TimedOut;
            LONG expected = seen;
            WaitOnAddress(const_cast<LONG*>(&generation_), &expected, sizeof(expected),
                          static_cast<DWORD>(ms - spent));
            // A spurious return or a timeout: the loop decides.
        }
    }

    // On the joining thread, before the join: wakes every waiting helper.
    void BeginJoin() noexcept {
        InterlockedIncrement(&joining_);
        InterlockedIncrement(&generation_);
        WakeByAddressAll(const_cast<LONG*>(&generation_));
    }
    void EndJoin() noexcept { InterlockedDecrement(&joining_); }

private:
    static ULONGLONG NowMs() noexcept {
        LARGE_INTEGER t, f;
        QueryPerformanceCounter(&t);
        QueryPerformanceFrequency(&f);
        return static_cast<ULONGLONG>(t.QuadPart * 1000 / f.QuadPart);
    }

    volatile LONG generation_ = 0;
    volatile LONG joining_ = 0;
};

}  // namespace sb::save_wake
