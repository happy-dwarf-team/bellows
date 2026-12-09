// save_wake: the gate's wait ends at a join, times out like the game's sleep without one, never misses a join that
// came between the read and the wait, and is skipped while a join runs.
#include "../src/modules/save_wake_core.hpp"

#include <atomic>
#include <cassert>
#include <cstdio>
#include <thread>

namespace sw = sb::save_wake;

namespace {

double NowMs() {
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    return static_cast<double>(t.QuadPart) * 1000.0 / static_cast<double>(f.QuadPart);
}

}  // namespace

int main() {
    // No join: the whole wait, as the game's Sleep(50).
    {
        sw::Gate gate;
        const double start = NowMs();
        assert(gate.Wait(gate.Generation()) == sw::WaitEnd::TimedOut);
        const double spent = NowMs() - start;
        std::printf("timeout: %.1f ms\n", spent);
        assert(spent >= 49.0);
    }
    // A join while the helper waits: the helper wakes at once, long before 50 ms.
    for (int round = 0; round < 20; ++round) {
        sw::Gate gate;
        const LONG seen = gate.Generation();
        double woke = 0;
        sw::WaitEnd end = sw::WaitEnd::Skipped;
        std::atomic<bool> started{false};
        std::thread helper([&] {
            started.store(true);
            end = gate.Wait(seen, 5000);
            woke = NowMs();
        });
        // A join that begins before the helper reaches Wait is skipped, as in the game (the last block); wait until
        // the helper runs, so a loaded machine (parallel ctest) cannot start the thread after the join.
        while (!started.load()) Sleep(1);
        Sleep(10);
        const double joined = NowMs();
        gate.BeginJoin();
        helper.join();
        gate.EndJoin();
        assert(end == sw::WaitEnd::Woken);
        assert(woke - joined < 1000.0);  // far below the 5 s timeout
    }
    // A join between the read and the wait: the generation differs, no wait.
    {
        sw::Gate gate;
        const LONG seen = gate.Generation();
        gate.BeginJoin();
        gate.EndJoin();
        const double start = NowMs();
        assert(gate.Wait(seen, 5000) == sw::WaitEnd::Woken);
        assert(NowMs() - start < 1000.0);
    }
    // A join that began before the read (the helper read the new generation): skipped while it runs.
    {
        sw::Gate gate;
        gate.BeginJoin();
        const LONG seen = gate.Generation();
        assert(gate.Wait(seen, 5000) == sw::WaitEnd::Skipped);
        gate.EndJoin();
        // After the join the gate waits again.
        assert(gate.Wait(gate.Generation(), 20) == sw::WaitEnd::TimedOut);
    }
    std::puts("save_wake ok");
    return 0;
}
