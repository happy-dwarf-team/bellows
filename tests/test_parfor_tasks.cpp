// parfor_tasks (parfor_tasks_core.hpp): the task cap, and a model of the game's claim protocol (one `lock xadd` per
// index on the next index, the caller claiming too, the wait ending on the finished count) run with the game's task
// count and with the cap: every index runs exactly once either way, and the item runs show a difference.
#include "../src/modules/parfor_tasks_core.hpp"

#include <windows.h>

#include <atomic>
#include <cassert>
#include <cstdio>
#include <thread>
#include <vector>

namespace pt = sb::parfor_tasks;

namespace {

void Increment(volatile long* n) { InterlockedIncrement(n); }

// The game's loop: `tasks` threads and the caller claim indices from start to start + count; the caller waits until
// the finished count reaches the last index. Returns the runs of each index.
pt::ItemRuns::Result RunLoop(std::int32_t start, std::int32_t count, std::int32_t tasks) {
    pt::ItemRuns runs(count);
    assert(runs.ok());
    std::atomic<std::int32_t> next{start}, finished{start};
    std::atomic<bool> allClaimed{false};
    const std::int32_t last = start + count;
    auto worker = [&] {
        for (;;) {
            const std::int32_t i = next.fetch_add(1);
            if (i < start) return;
            if (i >= last) {
                allClaimed = true;
                return;
            }
            runs.Ran(i - start, Increment);
            finished.fetch_add(1);
        }
    };
    std::vector<std::thread> pool;
    for (std::int32_t t = 0; t < tasks; ++t) pool.emplace_back(worker);
    worker();  // the caller, in its wait
    while (finished.load() < last) _mm_pause();
    const pt::ItemRuns::Result r = runs.Check();
    for (auto& t : pool) t.join();  // the game never waits for them; the model does, to free the threads
    return r;
}

}  // namespace

int main() {
    // The cap: none for 0 or 1 items, else at most items - 1, never more than the game's count.
    assert(pt::TaskCap(31, 0) == 0 && pt::TaskCap(31, 1) == 0 && pt::TaskCap(31, 2) == 1);
    assert(pt::TaskCap(31, 8) == 7 && pt::TaskCap(31, 32) == 31 && pt::TaskCap(31, 5000) == 31);
    assert(pt::TaskCap(6, 3) == 2 && pt::TaskCap(6, 7) == 6 && pt::TaskCap(0, 10) == 0);

    // The check's own counts.
    pt::ItemRuns twice(3);
    twice.Ran(0, Increment);
    twice.Ran(1, Increment);
    twice.Ran(1, Increment);
    pt::ItemRuns::Result r = twice.Check();
    assert(r.missing == 1 && r.twice == 1 && !r.outside && !r.same());
    assert(!twice.Ran(3, Increment) && twice.Check().outside);
    assert(pt::ItemRuns(0).Check().same());

    // The protocol with the game's count and with the cap, small and large loops, many rounds.
    const std::int32_t native = 31;
    for (int round = 0; round < 200; ++round) {
        for (std::int32_t count : {0, 1, 2, 3, 7, 16, 40, 1000}) {
            assert(RunLoop(100, count, native).same());
            assert(RunLoop(100, count, pt::TaskCap(native, count)).same());
        }
    }

    std::printf("parfor_tasks ok\n");
    return 0;
}
