// parfor_pool (parfor_pool_core.hpp): the pool runs every index of a loop exactly once with any worker count and
// chunk, the caller returns only after the last item (its plain writes are seen), an abort stops the claims and
// still waits for the claimed items, workers that wake late leave a closed job alone across thousands of loops in
// a row, and the way chooser's rules.
#include "../src/modules/parfor_pool_core.hpp"
#include "../src/modules/parfor_tasks_core.hpp"

#include <windows.h>

#include <cassert>
#include <cstdio>
#include <vector>

namespace pp = sb::parfor_pool;
namespace pt = sb::parfor_tasks;

namespace {

struct Loop {
    pt::ItemRuns* runs;
    std::vector<int>* plain;  // written without atomics: the caller must see every write after Run
    std::int32_t abortAt = -1;
    volatile long afterAbort = 0;  // items that started after the abort was set
    volatile long abortSeen = 0;
    int spin = 0;
};

void Item(void* context, std::int32_t index, volatile long* abort) {
    auto* l = static_cast<Loop*>(context);
    if (l->abortSeen != 0) InterlockedIncrement(&l->afterAbort);
    l->runs->Ran(index, [](volatile long* n) { InterlockedIncrement(n); });
    (*l->plain)[index] = index + 1;
    for (int i = 0; i < l->spin; ++i) _mm_pause();
    if (index == l->abortAt) {
        InterlockedExchange(abort, 1);
        InterlockedExchange(&l->abortSeen, 1);
    }
}

void RunAll(pp::Pool& pool, std::int32_t count, std::int32_t chunk, int spin) {
    pt::ItemRuns runs(count);
    std::vector<int> plain(static_cast<std::size_t>(count > 0 ? count : 0), 0);
    Loop loop{&runs, &plain};
    loop.spin = spin;
    const pp::RunResult r = pool.Run(count, chunk, &Item, &loop);
    assert(runs.Check().same());
    assert(r.claimed == (count > 0 ? count : 0) && !r.aborted);
    for (std::int32_t i = 0; i < count; ++i) assert(plain[static_cast<std::size_t>(i)] == i + 1);
    if (count > 0) assert(r.chunks >= (count + chunk - 1) / chunk && r.chunks <= count);
}

}  // namespace

int main() {
    const std::int64_t spin = pp::TicksPerSecond() / 20000;  // 50 us

    // Every index once, any worker count and chunk, small and large loops.
    for (int workers : {0, 1, 3, 6, 15}) {
        pp::Pool pool(workers, spin);
        assert(pool.workers() == workers);
        for (int round = 0; round < 40; ++round) {
            for (std::int32_t count : {0, 1, 2, 3, 7, 16, 40, 1000, 5000}) {
                for (std::int32_t chunk : {1, 4, 64}) RunAll(pool, count, chunk, round % 3 == 0 ? 200 : 0);
            }
        }
    }

    // Workers help on a loop long enough for them to wake.
    {
        pp::Pool pool(6, spin);
        pt::ItemRuns runs(2000);
        std::vector<int> plain(2000, 0);
        Loop loop{&runs, &plain};
        loop.spin = 2000;
        const pp::RunResult r = pool.Run(2000, 1, &Item, &loop);
        assert(runs.Check().same() && r.helped > 0 && r.busyTicks > 0);
    }

    // Abort: no claim after an item set it; the claimed ones finished before Run returned.
    {
        pp::Pool pool(6, spin);
        for (int round = 0; round < 200; ++round) {
            const std::int32_t count = 3000;
            pt::ItemRuns runs(count);
            std::vector<int> plain(count, 0);
            Loop loop{&runs, &plain};
            loop.abortAt = 100 + round;
            const pp::RunResult r = pool.Run(count, 1 + round % 8, &Item, &loop);
            assert(r.aborted && r.claimed < count);
            const pt::ItemRuns::Result c = runs.Check();
            assert(c.twice == 0 && !c.outside && c.missing > 0);
            // Ran indices are claimed ones: none at or past the claimed count.
            for (std::int32_t i = r.claimed; i < count; ++i) assert(plain[static_cast<std::size_t>(i)] == 0);
            // A thread checks the flag before each item: at most one item per thread may already be past it.
            assert(loop.afterAbort <= pool.workers() + 1);
        }
    }

    // Many loops back to back, with parked and spinning workers: a late worker never runs an index of a closed loop.
    {
        pp::Pool pool(6, 0);  // park at once: every loop wakes them
        for (int round = 0; round < 20000; ++round) RunAll(pool, 1 + round % 50, 1 + round % 3, 0);
        pp::Pool spinning(6, pp::TicksPerSecond());  // spin for a second: always awake
        for (int round = 0; round < 20000; ++round) RunAll(spinning, 1 + round % 50, 1, 0);
    }

    // A pool destroyed before its threads start, or after one loop, still joins them (a late thread must not park).
    for (int round = 0; round < 300; ++round) {
        pp::Pool pool(6, 0);
        if (round % 2 == 1) RunAll(pool, 5, 1, 0);
    }

    // The way chooser.
    {
        pp::Costs costs;
        pp::Costs::Site* s = costs.Find(0x424462);
        assert(s != nullptr && costs.Find(0x424462) == s && costs.used() == 1);
        assert(pp::Costs::Choose(s, 1, 6).inlined && pp::Costs::Choose(s, 100, 0).inlined);
        pp::Way w = pp::Costs::Choose(s, 1870, 6);  // not measured: the pool, one index per claim
        assert(!w.inlined && w.chunk == 1);
        pp::Costs::Record(s, 1870, 1870 * 250.0);  // 250 ns an item
        assert(s->nsPerItem == 250.0);
        w = pp::Costs::Choose(s, 1870, 6);
        assert(!w.inlined && w.chunk == 12);  // 3000 / 250
        assert(pp::Costs::Choose(s, 10, 6).inlined);  // 2.5 us in all: inline
        w = pp::Costs::Choose(s, 100, 6);              // 25 us; the chunk is held to a quarter of an even share
        assert(!w.inlined && w.chunk == 3);
        pp::Costs::Record(s, 1000, 1000 * 50.0);  // follows: a quarter of the way to 50 ns
        assert(s->nsPerItem == 200.0);
        pp::Costs::Record(s, 0, 5.0);  // nothing to learn from
        assert(s->nsPerItem == 200.0);
        pp::Costs::Site* heavy = costs.Find(0x77D9B5);
        pp::Costs::Record(heavy, 88, 88 * 2.5e6);  // the AI loop: milliseconds an item, one per claim
        w = pp::Costs::Choose(heavy, 88, 6);
        assert(!w.inlined && w.chunk == 1);
        pp::Costs::Site* tiny = costs.Find(0x10A762E);
        pp::Costs::Record(tiny, 7000, 7000 * 10.0);
        w = pp::Costs::Choose(tiny, 7000, 6);
        assert(!w.inlined && w.chunk == pp::Costs::kMaxChunk);
        // A full table answers null and the chooser falls back to the pool with one index per claim.
        pp::Costs full;
        for (std::uintptr_t i = 1; i <= pp::Costs::kSlots; ++i) assert(full.Find(i) != nullptr);
        assert(full.Find(pp::Costs::kSlots + 1) == nullptr);
        w = pp::Costs::Choose(nullptr, 100, 6);
        assert(!w.inlined && w.chunk == 1);
    }

    std::printf("parfor_pool ok\n");
    return 0;
}
